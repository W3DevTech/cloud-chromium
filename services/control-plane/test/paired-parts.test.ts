// The parts paired mode adds under the listener: Tailscale's answers, DevTools over pipes and bounded memory.
import { describe, expect, test } from "bun:test";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import process from "node:process";
import { PassThrough } from "node:stream";
import { fileURLToPath } from "node:url";
import type { CommandEnvelope } from "@cloud-chrome/contracts";
import { SpaceAuthorizationService } from "../src/authorization";
import { CdpConnection, devToolsPipeSocket } from "../src/chromium-runtime";
import { LeaseService } from "../src/leases";
import { LocalCommandTransport } from "../src/local-command-transport";
import { launchGuardedChromium } from "../src/posix-chromium-launcher";
import { SpaceRegistry } from "../src/spaces";
import { InMemoryStore } from "../src/store";
import { isOwnAddress, tailscaleAddress, tailscaleWhois } from "../src/tailscale";

describe("Tailscale's answers", () => {
  const status = (value: unknown) => async () => JSON.stringify(value);
  const running = { BackendState: "Running", TUN: true, Self: { TailscaleIPs: ["fd7a::1", "100.101.102.103"] } };
  const local = () => new Set(["127.0.0.1", "100.101.102.103"]);

  test("give an address only while there is one to listen on", async () => {
    expect(await tailscaleAddress(status(running), local)).toBe("100.101.102.103");
    for (const [value, addresses] of [
      [{ ...running, BackendState: "Stopped" }, local],
      [{ ...running, BackendState: "NeedsLogin" }, local],
      // Userspace mode has no network interface.
      [{ ...running, TUN: false }, local],
      [{ BackendState: "Running" }, local],
      [{ ...running, Self: { TailscaleIPs: ["192.168.1.5"] } }, () => new Set(["192.168.1.5"])],
      [running, () => new Set(["127.0.0.1"])]
    ] as const) {
      expect(await tailscaleAddress(status(value), addresses)).toBeUndefined();
    }
    await expect(tailscaleAddress(async () => undefined, local)).rejects.toThrow("tailscale_status_failed");
    await expect(tailscaleAddress(async () => { throw new Error("no answer"); }, local)).rejects.toThrow();
  });

  test("name a caller by login, or by tags on a tagged computer", async () => {
    const asked: string[][] = [];
    const answer = (value: unknown) => async (args: readonly string[]) => {
      asked.push([...args]);
      return JSON.stringify(value);
    };
    expect(await tailscaleWhois("100.64.0.9", answer({ UserProfile: { LoginName: "a@example.test" }, Node: {} })))
      .toEqual({ login: "a@example.test" });
    expect(await tailscaleWhois("100.64.0.9",
      answer({ UserProfile: { LoginName: "tagged-devices" }, Node: { Tags: ["tag:b", "tag:a"] } })))
      .toEqual({ login: "tag:a,tag:b" });
    expect(asked[0]).toEqual(["whois", "--json", "100.64.0.9"]);
    expect(await tailscaleWhois("100.64.0.9", answer({}))).toBeUndefined();
    expect(await tailscaleWhois("100.64.0.9", async () => undefined)).toBeUndefined();
    // Only a Tailscale address is ever asked about, so nothing else reaches the command line.
    asked.length = 0;
    for (const address of ["127.0.0.1", "192.168.1.5", "--help", "fd7a::1"]) {
      expect(await tailscaleWhois(address, answer({ UserProfile: { LoginName: "x" } }))).toBeUndefined();
    }
    expect(asked).toEqual([]);
  });

  test("know this computer's own addresses", () => {
    expect(isOwnAddress("127.0.0.1")).toBe(true);
    expect(isOwnAddress("127.9.9.9")).toBe(true);
    expect(isOwnAddress("::1")).toBe(true);
    expect(isOwnAddress("203.0.113.1")).toBe(false);
  });
});

describe("DevTools over pipes", () => {
  test("joins pieces at the zero bytes and keeps split characters whole", () => {
    const input = new PassThrough();
    const output = new PassThrough();
    const socket = devToolsPipeSocket(input, output);
    const messages: unknown[] = [];
    let closes = 0;
    socket.addEventListener("message", (event) => messages.push(event.data));
    socket.addEventListener("close", () => { closes += 1; });
    const bytes = Buffer.from('{"a":"é€🙂"}\0{"b":1}\0\0{"c":');
    for (const byte of bytes) output.write(Buffer.from([byte]));
    expect(messages).toEqual(['{"a":"é€🙂"}', '{"b":1}', ""]);
    output.write('2}\0{"d":3}\0');
    expect(messages.slice(3)).toEqual(['{"c":2}', '{"d":3}']);
    socket.send('{"id":1}');
    expect(input.read().toString()).toBe('{"id":1}\0');
    output.emit("end");
    output.emit("close");
    expect(closes).toBe(1);
    socket.send("late");
    expect(input.read()).toBeNull();
  });

  test("refuse a message at once when the browser is gone, instead of waiting for an answer", async () => {
    const input = new PassThrough();
    const output = new PassThrough();
    const connection = CdpConnection.over(devToolsPipeSocket(input, output));
    const waiting = connection.send("Browser.getVersion", {});
    connection.close();
    await expect(waiting).rejects.toThrow("chromium_devtools_connection_closed");
    const started = performance.now();
    await expect(connection.send("Target.getTargets", {})).rejects.toThrow("chromium_devtools_connection_closed");
    expect(performance.now() - started).toBeLessThan(1_000);
  });

  test.skipIf(process.platform !== "linux").each([true, false])(
    "keep the guardian out of the caller's process group when asked to: %p",
    async (ownProcessGroup) => {
      const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-group-"));
      const group = async (path: string) => (await readFile(path, "utf8")).split(") ")[1]!.split(" ")[2]!;
      // Stands for the browser: says on 4 which group its parent, the guardian, is in.
      const browser = await launchGuardedChromium(directory, false,
        ["/bin/sh", "-c", 'cut -d" " -f5 "/proc/$PPID/stat" >&4; exec cat <&3 >/dev/null'], 20_000,
        { devToolsPipe: true, ownProcessGroup });
      try {
        const guardian = await new Promise<string>((resolve) =>
          browser.devToolsPipe!.output.once("data", (chunk) => resolve(String(chunk).trim())));
        expect(guardian === await group("/proc/self/stat")).toBe(!ownProcessGroup);
      } finally {
        browser.kill();
        await browser.exited;
        await rm(directory, { recursive: true, force: true });
      }
    }, 30_000);

  test.skipIf(process.platform !== "linux")(
    "reach the browser on handles 3 and 4 through the profile guard, started by a given command",
    async () => {
      const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-pipe-"));
      const marker = join(directory, "marker");
      const fixture = fileURLToPath(new URL("./fixtures/guardian-command.ts", import.meta.url));
      // Stands for the browser: what it reads on 3 it writes on 4.
      const browser = await launchGuardedChromium(directory, false, ["/bin/sh", "-c", "exec cat <&3 >&4"], 20_000, {
        devToolsPipe: true, guardianCommand: [process.execPath, fixture, marker]
      });
      try {
        const socket = devToolsPipeSocket(browser.devToolsPipe!.input, browser.devToolsPipe!.output);
        const large = JSON.stringify({ text: "x".repeat(2_000_000) });
        const received: unknown[] = [];
        const both = new Promise<void>((resolve) => socket.addEventListener("message", (event) => {
          if (received.push(event.data) === 2) resolve();
        }));
        socket.send('{"id":1}');
        socket.send(large);
        await both;
        expect(received).toEqual(['{"id":1}', large]);
        expect(await readFile(marker, "utf8")).toBe("ran");
        // The profile is still guarded against a second writer.
        await expect(launchGuardedChromium(directory, false, ["/bin/true"], 20_000, { devToolsPipe: true }))
          .rejects.toThrow("chromium_profile_writer_already_running");
      } finally {
        browser.kill();
        await browser.exited;
        await rm(directory, { recursive: true, force: true });
      }
    }, 30_000);
});

describe("a transport that lives for weeks", () => {
  function fixture(boundedMemory: boolean) {
    const spaces = new SpaceRegistry();
    const authorization = new SpaceAuthorizationService(spaces);
    const leases = new LeaseService(new InMemoryStore(), authorization);
    const principal = { subjectId: "own:m", teamId: "own-team" };
    let now = 1_000_000;
    const space = spaces.create({
      id: "space-1", teamId: principal.teamId, ownerId: principal.subjectId,
      profileRef: "profile-1", location: "cloud"
    });
    authorization.grantOwner(space, now);
    const lease = leases.grant({
      spaceId: space.id, principalId: principal.subjectId, holder: "human",
      runtimeGeneration: space.runtimeGeneration, nowMs: now, ttlMs: 10 * 60_000
    }, principal);
    let runs = 0;
    let release: (() => void) | undefined;
    const transport = new LocalCommandTransport(leases, principal, {
      nowMs: () => now,
      boundedMemory,
      nativeRuntime: {
        apply: async (command) => {
          runs += 1;
          if (command.requestId === "slow") await new Promise<void>((resolve) => { release = resolve; });
          return { result: { echoed: command.params } };
        }
      }
    });
    const command = (requestId: string): CommandEnvelope => ({
      protocolVersion: "v1", requestId, spaceId: space.id, pageId: "page-1", method: "page.fill",
      params: { selector: "#a", text: "typed text" }, expectedEpoch: lease.epoch,
      expectedRuntimeGeneration: lease.runtimeGeneration, deadlineMs: now + 5_000
    });
    const stored = () => (transport as unknown as { receipts: Map<string, unknown> }).receipts.size;
    return {
      transport, command, stored,
      runs: () => runs,
      release: () => release!(),
      advance: (ms: number) => { now += ms; }
    };
  }

  test("keeps no commands, and no answer past its deadline", async () => {
    const { transport, command, stored, runs, advance, release } = fixture(true);
    const first = command("one");
    const slow = command("slow");
    await transport.send(first);
    const running = transport.send(slow);
    expect(transport.appliedCommands).toEqual([]);
    expect(await transport.send(first)).toMatchObject({ status: "applied" });
    expect(runs()).toBe(2);
    advance(5_001);
    await transport.send(command("two"));
    // The first answer is gone; the command still running keeps its place, so it cannot start twice.
    expect(stored()).toBe(1);
    const again = transport.send(slow);
    release();
    expect(await again).toEqual(await running);
    expect(runs()).toBe(3);
    expect(await transport.send(first)).toMatchObject({ status: "failed", errorCode: "DEADLINE_EXCEEDED" });
    advance(5_001);
    await transport.send(command("three"));
    expect(stored()).toBe(1);
    expect(transport.appliedCommands).toEqual([]);
  });

  test("keeps both as before in the other modes", async () => {
    const { transport, command, stored, advance } = fixture(false);
    await transport.send(command("one"));
    advance(5_001);
    await transport.send(command("two"));
    expect(stored()).toBe(2);
    expect(transport.appliedCommands).toHaveLength(2);
  });
});

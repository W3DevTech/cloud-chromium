import { expect, test } from "bun:test";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createStandaloneControlPlaneAsync } from "../src/standalone-server";
import type { ChromiumRuntimeConfig } from "../src/chromium-runtime";

function baseConfig(directory: string) {
  let port = 31_000;
  return {
    authToken: "registration-test-" + crypto.randomUUID(),
    runtime: "chromium" as const,
    hostname: "127.0.0.1",
    port: 0,
    spaceId: "local-source",
    teamId: "registration-team",
    principalId: "registration-owner",
    userDataRoot: join(directory, "profiles"),
    statePath: join(directory, "state.json"),
    runtimeFactory: async (config: ChromiumRuntimeConfig) => ({
      userDataDir: config.userDataDir,
      cdpPort: port++,
      apply: async () => ({}),
      stop: async () => undefined
    })
  };
}

const destination = (spaceId: string, endpoint = "https://guest.example/product/commands") => ({
  endpoint,
  bearerToken: "fixture-owner-session",
  spaceId,
  leaseEpoch: 1,
  runtimeGeneration: 1
});

test("remote registration rejects an unrelated local Space ID without rewriting persisted state", async () => {
  const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-remote-id-collision-"));
  const config = baseConfig(directory);
  let first: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
  let lockCheck: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
  try {
    first = await createStandaloneControlPlaneAsync(config);
    const created = await fetch(first.spacesUrl!, {
      method: "POST",
      headers: { authorization: "Bearer " + first.authToken, "content-type": "application/json" },
      body: "{}"
    });
    expect(created.status).toBe(201);
    const localSpace = await created.json() as { spaceId: string };
    await first.stop();
    first = undefined;
    const before = await readFile(config.statePath, "utf8");

    await expect(createStandaloneControlPlaneAsync({
      ...config, remoteDestination: destination(localSpace.spaceId)
    })).rejects.toThrow("standalone_remote_destination_space_binding_conflict");
    expect(await readFile(config.statePath, "utf8")).toBe(before);

    lockCheck = await createStandaloneControlPlaneAsync(config);
    await lockCheck.stop();
    lockCheck = undefined;
  } finally {
    await first?.stop();
    await lockCheck?.stop();
    await rm(directory, { recursive: true, force: true });
  }
});

test("remote registration rejects a different endpoint binding without changing the saved Space, ACL, or lease", async () => {
  const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-remote-binding-collision-"));
  const config = baseConfig(directory);
  let first: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
  let lockCheck: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
  try {
    first = await createStandaloneControlPlaneAsync({
      ...config, remoteDestination: destination("guest-space", "https://guest-one.example/product/commands")
    });
    await first.stop();
    first = undefined;
    const before = await readFile(config.statePath, "utf8");

    await expect(createStandaloneControlPlaneAsync({
      ...config, remoteDestination: destination("guest-space", "https://guest-two.example/product/commands")
    })).rejects.toThrow("standalone_remote_destination_space_binding_conflict");
    expect(await readFile(config.statePath, "utf8")).toBe(before);

    lockCheck = await createStandaloneControlPlaneAsync({
      ...config, remoteDestination: destination("guest-space", "https://guest-one.example/product/commands")
    });
    await lockCheck.stop();
    lockCheck = undefined;
  } finally {
    await first?.stop();
    await lockCheck?.stop();
    await rm(directory, { recursive: true, force: true });
  }
});

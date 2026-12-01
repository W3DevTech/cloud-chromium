import { describe, expect, test } from "bun:test";
import { mkdtemp, readFile, rm, stat, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { CommandEnvelope } from "@cloud-chrome/contracts";
import type { ChromiumRuntimeConfig } from "../src/chromium-runtime";
import {
  AtomicControlPlaneFileAdapter,
  createStandaloneControlPlaneAsync,
  JsonControlPlanePersistence,
  type ManagedChromiumRuntime
} from "../src";

function fakeRuntime(config: ChromiumRuntimeConfig, nextPort: () => number): ManagedChromiumRuntime {
  return {
    userDataDir: config.userDataDir,
    cdpPort: nextPort(),
    apply: async () => ({}),
    stop: async () => {}
  };
}

async function requestJson(
  url: URL,
  token: string,
  method: "GET" | "POST",
  body?: unknown
): Promise<{ response: Response; value: any }> {
  const response = await fetch(url, {
    method,
    headers: {
      authorization: "Bearer " + token,
      ...(body === undefined ? {} : { "content-type": "application/json" })
    },
    ...(body === undefined ? {} : { body: JSON.stringify(body) })
  });
  return { response, value: await response.json() };
}

function commandFor(
  spaceId: string,
  epoch: number,
  runtimeGeneration: number,
  requestId: string
): CommandEnvelope {
  return {
    protocolVersion: "v1",
    requestId,
    spaceId,
    pageId: "page-1",
    expectedEpoch: epoch,
    expectedRuntimeGeneration: runtimeGeneration,
    method: "page.goto",
    params: { url: "https://restart.example.test/" },
    deadlineMs: Date.now() + 30_000
  };
}

describe("standalone durable local Space registry", () => {
  test("restores Spaces and profiles, fences old commands, and serializes writers", async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-standalone-state-"));
    const userDataRoot = join(directory, "profiles");
    const statePath = join(directory, "control-plane.json");
    let port = 20_000;
    const config = {
      authToken: "restart-test-token",
      runtime: "chromium" as const,
      hostname: "127.0.0.1",
      port: 0,
      userDataRoot,
      statePath,
      noSandbox: true,
      runtimeFactory: async (runtimeConfig: ChromiumRuntimeConfig) =>
        fakeRuntime(runtimeConfig, () => port++)
    };
    let first: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
    let restarted: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
    try {
      first = await createStandaloneControlPlaneAsync(config);
      const oldCommand = commandFor(
        first.spaceId,
        first.epoch,
        first.runtimeGeneration,
        "before-restart"
      );
      const firstDefaultDir = first.runtime?.userDataDir;

      const initialSpaces = await requestJson(first.spacesUrl!, first.authToken, "GET");
      expect(initialSpaces.value).toHaveLength(1);
      const created = await requestJson(first.spacesUrl!, first.authToken, "POST", {});
      expect(created.response.status).toBe(201);
      const additionalSpaceId = created.value.spaceId as string;
      const openedAdditional = await requestJson(
        new URL("/spaces/" + additionalSpaceId + "/runtime", first.commandUrl),
        first.authToken,
        "POST",
        { action: "open" }
      );
      expect(openedAdditional.value.runtimeState).toBe("running");
      const additionalDir = first.runtimeManager!.get(additionalSpaceId)!.userDataDir;
      expect(additionalDir).not.toBe(firstDefaultDir);
      await writeFile(join(additionalDir, "profile-marker"), "profile-survived\n");

      await expect(createStandaloneControlPlaneAsync(config)).rejects.toThrow(
        "control_plane_state_already_in_use"
      );

      await first.stop();
      first = undefined;

      const persistence = new JsonControlPlanePersistence(
        statePath,
        new AtomicControlPlaneFileAdapter()
      );
      const snapshot = await persistence.load();
      snapshot.tasks.push({
        id: "interrupted-task",
        spaceId: additionalSpaceId,
        createdBy: "manual-user",
        state: "active",
        pages: {}
      });
      await persistence.save(snapshot);

      restarted = await createStandaloneControlPlaneAsync({ ...config, workerLocation: "cloud" });
      const restoredSpaces = await requestJson(restarted.spacesUrl!, restarted.authToken, "GET");
      expect(restoredSpaces.value).toHaveLength(2);
      expect(restoredSpaces.value.every((space: { location: string }) => space.location === "local"))
        .toBe(true);
      expect(restoredSpaces.value.map((space: { spaceId: string }) => space.spaceId).sort())
        .toEqual(["manual-space", additionalSpaceId].sort());
      expect(restoredSpaces.value.every((space: { runtimeState: string }) =>
        space.runtimeState === "stopped"
      )).toBe(true);
      expect(restoredSpaces.value.find((space: { spaceId: string }) =>
        space.spaceId === "manual-space"
      )?.profileRef).toBe("profile-manual-space");
      expect(restarted.runtime).toBeUndefined();
      expect(restarted.runtimeGeneration).toBeGreaterThan(oldCommand.expectedRuntimeGeneration);
      expect(restarted.epoch).toBeGreaterThan(oldCommand.expectedEpoch);

      await requestJson(
        new URL("/spaces/" + additionalSpaceId + "/runtime", restarted.commandUrl),
        restarted.authToken,
        "POST",
        { action: "open" }
      );
      const restoredAdditionalDir = restarted.runtimeManager!.get(additionalSpaceId)!.userDataDir;
      expect(restoredAdditionalDir).toBe(additionalDir);
      expect(await readFile(join(restoredAdditionalDir, "profile-marker"), "utf8"))
        .toBe("profile-survived\n");

      const stale = await requestJson(restarted.commandUrl, restarted.authToken, "POST", oldCommand);
      expect(stale.value).toMatchObject({ status: "failed", errorCode: "RUNTIME_REPLACED" });

      await requestJson(
        new URL("/spaces/manual-space/runtime", restarted.commandUrl),
        restarted.authToken,
        "POST",
        { action: "open" }
      );
      const current = await requestJson(
        restarted.commandUrl,
        restarted.authToken,
        "POST",
        commandFor(
          restarted.spaceId,
          restarted.epoch,
          restarted.runtimeGeneration,
          "after-restart"
        )
      );
      expect(current.value).toMatchObject({ status: "applied" });

      const resumed = await persistence.load();
      expect(resumed.spaces.map((space) => space.id).sort())
        .toEqual(["manual-space", additionalSpaceId].sort());
      expect(resumed.tasks.find(({ id }) => id === "interrupted-task")?.state)
        .toBe("interrupted");
      expect((await stat(statePath)).mode & 0o777).toBe(0o600);
    } finally {
      await first?.stop();
      await restarted?.stop();
      await rm(directory, { recursive: true, force: true });
    }
  });

  test("rejects corrupt state before listening and releases its writer lock", async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-corrupt-state-"));
    const statePath = join(directory, "control-plane.json");
    const adapter = new AtomicControlPlaneFileAdapter();
    try {
      await adapter.write(statePath, "{not-json\n");
      await expect(createStandaloneControlPlaneAsync({
        authToken: "restart-test-token",
        runtime: "chromium",
        statePath,
        port: 0
      })).rejects.toThrow("Control-plane JSON is invalid");
      expect(await adapter.read(statePath + ".lock")).toBeUndefined();
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  });

  test("releases the state lock when runtime setup fails", async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-state-startup-failure-"));
    const statePath = join(directory, "control-plane.json");
    try {
      await expect(createStandaloneControlPlaneAsync({
        authToken: "restart-test-token",
        runtime: "chromium",
        statePath,
        port: 0
      })).rejects.toThrow("chromium_user_data_root_required");

      let port = 24_000;
      const instance = await createStandaloneControlPlaneAsync({
        authToken: "restart-test-token",
        runtime: "chromium",
        statePath,
        userDataRoot: join(directory, "profiles"),
        port: 0,
        runtimeFactory: async (runtimeConfig: ChromiumRuntimeConfig) =>
          fakeRuntime(runtimeConfig, () => port++)
      });
      await instance.stop();
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  });
});

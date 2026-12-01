import { describe, expect, test } from "bun:test";
import { chmod, mkdtemp, readFile, rm, stat, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import {
  AtomicControlPlaneFileAdapter,
  LocalControlPlaneStateFile
} from "../src/local-state-file";
import { emptyTabCheckpointFile } from "../src/tab-checkpoints";

describe("local control-plane state files", () => {
  test("writes private snapshots atomically and replaces prior contents", async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-state-file-"));
    const path = join(directory, "state.json");
    const adapter = new AtomicControlPlaneFileAdapter();
    try {
      await adapter.write(path, "first\n");
      await adapter.write(path, "second\n");
      expect(await adapter.read(path)).toBe("second\n");
      expect((await stat(path)).mode & 0o777).toBe(0o600);
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  });

  test("allows one writer, rejects a concurrent writer, and releases cleanly", async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-state-lock-"));
    const path = join(directory, "state.json");
    const first = await LocalControlPlaneStateFile.acquire(path);
    try {
      await expect(LocalControlPlaneStateFile.acquire(path)).rejects.toThrow(
        "control_plane_state_already_in_use"
      );
    } finally {
      await first.close();
    }

    const second = await LocalControlPlaneStateFile.acquire(path);
    await second.close();
    await rm(directory, { recursive: true, force: true });
  });

  test("serializes concurrent per-Space tab checkpoint writes without dropping a Space", async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-state-tabs-"));
    const path = join(directory, "state.json");
    const state = await LocalControlPlaneStateFile.acquire(path);
    const checkpoints = emptyTabCheckpointFile();
    try {
      const checkpoint = (spaceId: string) => ({
        spaceId,
        profileRef: "profile-" + spaceId,
        runtimeGeneration: 1,
        pages: [],
        activePageId: null,
        nextPageNumber: 1
      });
      checkpoints.spaces["space-a"] = checkpoint("space-a");
      const saveA = state.saveTabCheckpoints(checkpoints);
      checkpoints.spaces["space-b"] = checkpoint("space-b");
      const saveB = state.saveTabCheckpoints(checkpoints);
      await Promise.all([saveA, saveB]);
      const restored = await state.loadTabCheckpoints();
      expect(Object.keys(restored.spaces).sort()).toEqual(["space-a", "space-b"]);
      expect((await stat(path + ".tabs.json")).mode & 0o777).toBe(0o600);
    } finally {
      await state.close();
      await rm(directory, { recursive: true, force: true });
    }
  });

  test("requires manual removal of a stale state lock", async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-state-stale-lock-"));
    const path = join(directory, "state.json");
    await writeFile(path + ".lock", JSON.stringify({ pid: 2_147_483_647, token: "stale" }));
    try {
      await expect(LocalControlPlaneStateFile.acquire(path)).rejects.toThrow(
        "control_plane_state_lock_stale_manual_recovery_required"
      );
      await rm(path + ".lock", { force: true });
      const state = await LocalControlPlaneStateFile.acquire(path);
      await state.close();
      expect(await readFile(path + ".lock", "utf8").catch(() => undefined)).toBeUndefined();
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  });

  test("preserves active legacy writer markers", async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-state-legacy-lock-"));
    const path = join(directory, "state.json");
    const legacyMarker = JSON.stringify({ pid: process.pid, token: "legacy-writer" });
    try {
      await writeFile(path + ".lock", legacyMarker);
      await expect(LocalControlPlaneStateFile.acquire(path)).rejects.toThrow(
        "control_plane_state_already_in_use"
      );
      expect(await readFile(path + ".lock", "utf8")).toBe(legacyMarker);
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  });

  test("fails closed when an existing lock record cannot be verified", async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-state-invalid-lock-"));
    const path = join(directory, "state.json");
    await writeFile(path + ".lock", "not-json\n");
    try {
      await expect(LocalControlPlaneStateFile.acquire(path)).rejects.toThrow(
        "control_plane_state_lock_invalid_manual_recovery_required"
      );
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  });

  test("rejects a group- or world-writable state directory", async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-state-open-dir-"));
    await chmod(directory, 0o777);
    try {
      await expect(LocalControlPlaneStateFile.acquire(join(directory, "state.json")))
        .rejects.toThrow("control_plane_state_directory_group_or_world_writable");
    } finally {
      await chmod(directory, 0o700);
      await rm(directory, { recursive: true, force: true });
    }
  });

  test("refuses durable state in fixture-only mode", async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-state-fixture-"));
    try {
      const { createStandaloneControlPlaneAsync } = await import("../src/standalone-server");
      await expect(createStandaloneControlPlaneAsync({
        authToken: "fixture-token",
        statePath: join(directory, "state.json")
      })).rejects.toThrow("persistent_state_requires_chromium_runtime");
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  });
});

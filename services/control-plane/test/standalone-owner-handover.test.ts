import { describe, expect, test } from "bun:test";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { ChromiumRuntimeConfig } from "../src/chromium-runtime";
import {
  AtomicControlPlaneFileAdapter,
  createStandaloneControlPlaneAsync,
  JsonControlPlanePersistence,
  standaloneConfigFromEnvironment,
  type ManagedChromiumRuntime
} from "../src";

const INSTALL = "install-subject";
const ACCOUNT = "account-subject";

async function withState(
  run: (context: {
    config: (principalId: string, previousPrincipalId?: string) => Parameters<typeof createStandaloneControlPlaneAsync>[0];
    persistence: JsonControlPlanePersistence;
  }) => Promise<void>
): Promise<void> {
  const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-owner-handover-"));
  const statePath = join(directory, "control-plane.json");
  let port = 21_000;
  const config = (principalId: string, previousPrincipalId?: string) => ({
    authToken: "handover-test-token",
    runtime: "chromium" as const,
    hostname: "127.0.0.1",
    port: 0,
    userDataRoot: join(directory, "profiles"),
    statePath,
    noSandbox: true,
    principalId,
    ...(previousPrincipalId === undefined ? {} : { previousPrincipalId }),
    runtimeFactory: async (runtimeConfig: ChromiumRuntimeConfig): Promise<ManagedChromiumRuntime> => ({
      userDataDir: runtimeConfig.userDataDir,
      cdpPort: port++,
      apply: async () => ({}),
      stop: async () => {}
    })
  });
  try {
    await run({
      config,
      persistence: new JsonControlPlanePersistence(statePath, new AtomicControlPlaneFileAdapter())
    });
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
}

describe("worker owner handover", () => {
  test("moves the saved owner, memberships and leases to the new principal", async () => {
    await withState(async ({ config, persistence }) => {
      await (await createStandaloneControlPlaneAsync(config(INSTALL))).stop();
      const migrated = await createStandaloneControlPlaneAsync(config(ACCOUNT, INSTALL));
      try {
        expect(migrated.principalId).toBe(ACCOUNT);
      } finally {
        await migrated.stop();
      }
      const state = await persistence.load();
      expect(state.spaces.length).toBeGreaterThan(0);
      expect(state.spaces.every((space) => space.ownerId === ACCOUNT)).toBe(true);
      expect(state.memberships.map((membership) => membership.subjectId)).toEqual(
        state.memberships.map(() => ACCOUNT)
      );
      expect(state.leases.every((lease) => lease.principalId === ACCOUNT)).toBe(true);
      // The new owner starts without the migration setting.
      await (await createStandaloneControlPlaneAsync(config(ACCOUNT))).stop();
    });
  });

  test("refuses an owner that is neither the configured nor the previous principal", async () => {
    await withState(async ({ config, persistence }) => {
      await (await createStandaloneControlPlaneAsync(config("someone-else"))).stop();
      await expect(createStandaloneControlPlaneAsync(config(ACCOUNT, INSTALL))).rejects.toThrow(
        "standalone_state_identity_mismatch"
      );
      await expect(createStandaloneControlPlaneAsync(config(ACCOUNT))).rejects.toThrow(
        "standalone_state_identity_mismatch"
      );
      const state = await persistence.load();
      expect(state.spaces.every((space) => space.ownerId === "someone-else")).toBe(true);
    });
  });

  test("does nothing when the state already belongs to the new principal", async () => {
    await withState(async ({ config, persistence }) => {
      await (await createStandaloneControlPlaneAsync(config(ACCOUNT))).stop();
      const before = (await persistence.load()).spaces.map((space) => space.ownerId);
      const again = await createStandaloneControlPlaneAsync(config(ACCOUNT, INSTALL));
      await again.stop();
      const state = await persistence.load();
      expect(state.spaces.map((space) => space.ownerId)).toEqual(before);
      expect(state.spaces.every((space) => space.ownerId === ACCOUNT)).toBe(true);
    });
  });

  test("reads the previous principal from the environment", () => {
    const base = { CLOUD_CHROME_AUTH_TOKEN: "t", CLOUD_CHROME_PRINCIPAL_ID: ACCOUNT };
    expect(standaloneConfigFromEnvironment(base).previousPrincipalId).toBeUndefined();
    expect(standaloneConfigFromEnvironment({ ...base, CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID: " " })
      .previousPrincipalId).toBeUndefined();
    expect(standaloneConfigFromEnvironment({ ...base, CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID: INSTALL })
      .previousPrincipalId).toBe(INSTALL);
  });
});

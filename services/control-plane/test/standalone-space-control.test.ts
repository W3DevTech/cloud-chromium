import { describe, expect, test } from "bun:test";
import {
  InMemoryStore,
  LeaseService,
  SpaceAuthorizationService,
  SpaceRegistry,
  StandaloneSpaceControl,
  type ManagedChromiumRuntime,
  type SpaceRuntimeStatus
} from "../src";

describe("standalone Space runtime control", () => {
  test("creates isolated Spaces and fences commands when a runtime is stopped", async () => {
    const spaces = new SpaceRegistry();
    const initialSpace = spaces.create({
      id: "space-initial",
      teamId: "team-local",
      ownerId: "manual-user",
      profileRef: "profile-initial",
      location: "local"
    });
    const principal = { subjectId: "manual-user", teamId: "team-local" };
    const authorization = new SpaceAuthorizationService(spaces);
    authorization.grantOwner(initialSpace, 10);
    const leases = new LeaseService(new InMemoryStore(), authorization);
    leases.grant({
      spaceId: initialSpace.id,
      principalId: principal.subjectId,
      holder: "human",
      runtimeGeneration: initialSpace.runtimeGeneration,
      nowMs: 10,
      ttlMs: 60_000
    }, principal);

    const activeRuntimes = new Map<string, ManagedChromiumRuntime>();
    let launchCount = 0;
    let unexpectedExitHandler:
      | ((spaceId: string, generation: number, exitCode: number) => void)
      | undefined;
    const createRuntime = (spaceId: string): ManagedChromiumRuntime => ({
      userDataDir: "/unused/" + spaceId,
      cdpPort: 9223 + launchCount,
      apply: async () => ({}),
      stop: async () => {}
    });
    const runtimeCoordinator = {
      open: async (space: typeof initialSpace) => {
        const existing = activeRuntimes.get(space.id);
        if (existing !== undefined) {
          return existing;
        }
        launchCount += 1;
        const runtime = createRuntime(space.id);
        activeRuntimes.set(space.id, runtime);
        return runtime;
      },
      stopSpace: async (spaceId: string) => {
        expect(leases.get(spaceId)?.runtimeGeneration)
          .toBe(spaces.require(spaceId).runtimeGeneration);
        activeRuntimes.delete(spaceId);
      },
      get: (spaceId: string) => activeRuntimes.get(spaceId),
      status: (space: typeof initialSpace): SpaceRuntimeStatus => {
        const runtime = activeRuntimes.get(space.id);
        return runtime === undefined
          ? {
            state: "stopped",
            generation: space.runtimeGeneration,
            profileRef: space.profileRef
          }
          : {
            state: "running",
            runtimeId: space.id + ":" + space.runtimeGeneration,
            generation: space.runtimeGeneration,
            profileRef: space.profileRef,
            cdpPort: runtime.cdpPort
          };
      },
      setUnexpectedExitHandler: (
        handler: (spaceId: string, generation: number, exitCode: number) => void
      ) => {
        unexpectedExitHandler = handler;
      }
    };
    let nowMs = 20;
    const control = new StandaloneSpaceControl(
      spaces,
      authorization,
      leases,
      runtimeCoordinator,
      principal,
      { nowMs: () => nowMs++, leaseTtlMs: 60_000, allowSpaceCreation: true }
    );

    const created = control.create();
    expect(created.lifecycleState).toBe("stopped");
    expect(created.runtimeState).toBe("stopped");
    expect(created.profileRef).toMatch(/^profile-[a-f0-9-]+$/);

    const [opened, repeatedOpen] = await Promise.all([
      control.setRuntime(created.spaceId, "open"),
      control.setRuntime(created.spaceId, "open")
    ]);
    expect(opened.runtimeState).toBe("running");
    expect(repeatedOpen.runtimeState).toBe("running");
    expect(launchCount).toBe(1);

    activeRuntimes.delete(created.spaceId);
    unexpectedExitHandler?.(created.spaceId, opened.runtimeGeneration, 17);
    const reconciled = control.list().find(({ spaceId }) => spaceId === created.spaceId)!;
    expect(reconciled).toMatchObject({
      lifecycleState: "stopped",
      runtimeState: "stopped",
      runtimeGeneration: 2
    });
    expect(reconciled.lease.epoch).toBeGreaterThan(opened.lease.epoch);

    const reopened = await control.setRuntime(created.spaceId, "open");
    expect(reopened.runtimeGeneration).toBe(2);
    expect(launchCount).toBe(2);

    const stopped = await control.setRuntime(created.spaceId, "stop");
    expect(stopped).toMatchObject({
      lifecycleState: "stopped",
      runtimeState: "stopped",
      runtimeGeneration: 3
    });
    expect(stopped.lease.runtimeGeneration).toBe(stopped.runtimeGeneration);
    expect(stopped.lease.epoch).toBeGreaterThan(opened.lease.epoch);
  });
});

import { describe, expect, test } from "bun:test";
import {
  FakeWorkerProcessLauncher,
  WorkerSupervisor,
  WorkerSupervisorError
} from "../src";

function createSupervisor(options: ConstructorParameters<typeof FakeWorkerProcessLauncher>[0] = {}) {
  const launcher = new FakeWorkerProcessLauncher(options);
  const supervisor = new WorkerSupervisor({
    executable: "/trusted/bin/cloud-chrome-worker",
    fixedArgs: ["--headless", "--worker-mode"],
    launcher
  });
  return { launcher, supervisor };
}

describe("Linux/in-memory worker supervisor seam", () => {
  test("starts a trusted worker and awaits readiness", async () => {
    const { launcher, supervisor } = createSupervisor();

    const runtime = await supervisor.start({
      spaceId: "space-a",
      profileRef: "profile-a",
      generation: 1
    });

    expect(runtime.state).toBe("running");
    expect(runtime.processId).toBe("fake-worker-1");
    expect(launcher.launches[0]).toEqual({
      executable: "/trusted/bin/cloud-chrome-worker",
      args: ["--headless", "--worker-mode"],
      spaceId: "space-a",
      profileRef: "profile-a",
      generation: 1
    });
    expect(launcher.processes[0]?.events).toEqual(["start", "waitForReady"]);
  });

  test("ignores executable and arbitrary flags supplied outside the client contract", async () => {
    const { launcher, supervisor } = createSupervisor();
    const clientInput = {
      spaceId: "space-a",
      profileRef: "profile-a",
      generation: 1,
      executable: "/attacker/bin/worker",
      args: ["--allow-unsafe-mode"]
    } as unknown as Parameters<typeof supervisor.start>[0];

    await supervisor.start(clientInput);

    expect(launcher.launches[0]?.executable).toBe(
      "/trusted/bin/cloud-chrome-worker"
    );
    expect(launcher.launches[0]?.args).toEqual(["--headless", "--worker-mode"]);
  });

  test("rejects duplicate active writers for the same Space", async () => {
    const { supervisor } = createSupervisor();
    await supervisor.start({ spaceId: "space-a", profileRef: "profile-a", generation: 1 });

    await expect(
      supervisor.start({ spaceId: "space-a", profileRef: "profile-a", generation: 2 })
    ).rejects.toMatchObject({ code: "DUPLICATE_ACTIVE_WRITER" });
  });

  test("fences before graceful stop and permits a later generation", async () => {
    const { launcher, supervisor } = createSupervisor();
    await supervisor.start({ spaceId: "space-a", profileRef: "profile-a", generation: 1 });

    const stopped = await supervisor.stop("space-a");
    expect(stopped.state).toBe("stopped");
    expect(launcher.processes[0]?.events).toEqual([
      "start",
      "waitForReady",
      "fence",
      "stop",
      "exit"
    ]);

    const restarted = await supervisor.start({
      spaceId: "space-a",
      profileRef: "profile-a",
      generation: 2
    });
    expect(restarted.state).toBe("running");
    expect(restarted.processId).toBe("fake-worker-2");
  });

  test("moves a ready worker to crashed when it exits", async () => {
    const { launcher, supervisor } = createSupervisor();
    await supervisor.start({ spaceId: "space-a", profileRef: "profile-a", generation: 1 });

    launcher.processes[0]?.exit(17, "SIGTERM");

    expect(supervisor.get("space-a")).toMatchObject({
      state: "crashed",
      exit: { code: 17, signal: "SIGTERM" }
    });
  });

  test("fails deterministically when the process exits before readiness", async () => {
    const { launcher, supervisor } = createSupervisor({ autoReady: false });
    const starting = supervisor.start({
      spaceId: "space-a",
      profileRef: "profile-a",
      generation: 1
    });
    await Promise.resolve();
    launcher.processes[0]?.exit(9, null);

    await expect(starting).rejects.toMatchObject({ code: "PROCESS_EXITED" });
    expect(supervisor.get("space-a")).toMatchObject({
      state: "failed",
      errorCode: "PROCESS_EXITED",
      exit: { code: 9, signal: null }
    });

    const restarted = supervisor.start({
      spaceId: "space-a",
      profileRef: "profile-a",
      generation: 2
    });
    await Promise.resolve();
    launcher.processes[1]?.signalReady();
    await expect(restarted).resolves.toMatchObject({ state: "running", generation: 2 });
  });

  test("records launch and readiness failures without exposing a writer", async () => {
    const { launcher, supervisor } = createSupervisor();
    launcher.failNextLaunch = true;

    await expect(
      supervisor.start({ spaceId: "space-a", profileRef: "profile-a", generation: 1 })
    ).rejects.toMatchObject({ code: "START_FAILED" });

    expect(supervisor.get("space-a")).toMatchObject({
      state: "failed",
      errorCode: "START_FAILED"
    });

    launcher.failNextReadiness = true;
    await expect(
      supervisor.start({ spaceId: "space-a", profileRef: "profile-a", generation: 2 })
    ).rejects.toMatchObject({ code: "READINESS_FAILED" });
    expect(supervisor.get("space-a")).toMatchObject({
      state: "failed",
      errorCode: "READINESS_FAILED"
    });

    const startFailure = createSupervisor();
    startFailure.launcher.failNextStart = true;
    await expect(
      startFailure.supervisor.start({
        spaceId: "space-start-failure",
        profileRef: "profile-a",
        generation: 1
      })
    ).rejects.toMatchObject({ code: "START_FAILED" });
    expect(startFailure.supervisor.get("space-start-failure")).toMatchObject({
      state: "failed",
      errorCode: "START_FAILED"
    });
    await expect(
      startFailure.supervisor.start({
        spaceId: "space-start-failure",
        profileRef: "profile-a",
        generation: 2
      })
    ).resolves.toMatchObject({ state: "running", generation: 2 });
  });

  test("reports deterministic validation and missing-worker errors", async () => {
    const { supervisor } = createSupervisor();

    await expect(
      supervisor.start({ spaceId: "", profileRef: "profile-a", generation: 0 })
    ).rejects.toBeInstanceOf(WorkerSupervisorError);
    await expect(supervisor.stop("missing-space")).rejects.toMatchObject({
      code: "NOT_FOUND"
    });
  });
});

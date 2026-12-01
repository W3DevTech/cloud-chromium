import { describe, expect, test } from "bun:test";
import { CloudChromeClient, TaskHandle } from "../../../packages/sdk/src";
import { main, parseCliArguments, parseMoveArguments } from "../src/main";

class RecordingTransport {
  readonly methods: string[] = [];

  async send<TParams>(command: { method: string; expectedRuntimeGeneration: number }): Promise<{
    requestId: string;
    status: "applied";
    runtimeGeneration: number;
  }> {
    this.methods.push(command.method);
    return {
      requestId: "request-1",
      status: "applied",
      runtimeGeneration: command.expectedRuntimeGeneration
    };
  }
}

describe("CLI runner", () => {
  test("parses move against an existing selected source Space tab", () => {
    expect(parseMoveArguments([
      "move", "--source-space", "local", "--source-epoch", "3",
      "--source-runtime-generation", "8", "--destination-space", "cloud",
      "--destination-epoch", "5", "--destination-runtime-generation", "12",
      "--page", "existing-tab", "--transfer-id", "move-123"
    ])).toEqual({
      sourceSpaceId: "local", sourceEpoch: 3, sourceRuntimeGeneration: 8,
      destinationSpaceId: "cloud", destinationEpoch: 5, destinationRuntimeGeneration: 12,
      pageId: "existing-tab", transferId: "move-123"
    });
  });

  test("cancels only an identified transfer and reports whether cancellation succeeded", async () => {
    const argv = [
      "move", "--source-space", "local", "--source-epoch", "3",
      "--source-runtime-generation", "8", "--destination-space", "cloud",
      "--destination-epoch", "5", "--destination-runtime-generation", "12", "--cancel"
    ];
    expect(() => parseMoveArguments(argv)).toThrow();
    for (const phase of ["cancelled", "completed"]) {
      const stdout: string[] = [];
      const exit = await main([...argv, "--transfer-id", "move-123"], {
        createTask: () => { throw new Error("unexpected_task"); },
        loadScript: async () => async () => undefined,
        moveTab: async (request) => {
          expect(request).toMatchObject({ cancel: true, transferId: "move-123" });
          return { phase };
        },
        writeStdout: (line) => stdout.push(line),
        writeStderr: () => undefined
      });
      expect(exit).toBe(phase === "cancelled" ? 0 : 1);
      expect(JSON.parse(stdout[0]!)).toMatchObject({ status: phase });
    }
  });

  test("submits move with retryable transfer id and does not launch a browser", async () => {
    const stdout: string[] = [];
    const exitCode = await main([
      "move", "--source-space", "local", "--source-epoch", "3",
      "--source-runtime-generation", "8", "--destination-space", "cloud",
      "--destination-epoch", "5", "--destination-runtime-generation", "12",
      "--transfer-id", "move-123"
    ], {
      createTask: () => { throw new Error("must_not_create_task"); },
      loadScript: async () => async () => undefined,
      moveTab: async () => ({ status: "completed" }),
      writeStdout: (line) => stdout.push(line),
      writeStderr: () => undefined
    });
    expect(exitCode).toBe(0);
    expect(JSON.parse(stdout[0] ?? "{}")).toMatchObject({ status: "submitted", transferId: "move-123" });
  });

  test("reports a retained-source partial move as a failed CLI result", async () => {
    const stdout: string[] = [];
    const exitCode = await main([
      "move", "--source-space", "local", "--source-epoch", "3",
      "--source-runtime-generation", "8", "--destination-space", "cloud",
      "--destination-epoch", "5", "--destination-runtime-generation", "12",
      "--transfer-id", "move-partial"
    ], {
      createTask: () => { throw new Error("must_not_create_task"); },
      loadScript: async () => async () => undefined,
      moveTab: async () => ({ phase: "failed", result: { outcome: "partial", sourceRetained: true } }),
      writeStdout: (line) => stdout.push(line),
      writeStderr: () => undefined
    });
    expect(exitCode).toBe(1);
    expect(JSON.parse(stdout[0] ?? "{}")).toMatchObject({ status: "failed", transferId: "move-partial" });
  });

  test("parses a resumable Space/Task invocation", () => {
    expect(parseCliArguments([
      "run",
      "--space", "space-a",
      "--task", "task-a",
      "--epoch", "4",
      "--runtime-generation", "9",
      "script.ts"
    ])).toEqual({
      spaceId: "space-a",
      taskId: "task-a",
      epoch: 4,
      runtimeGeneration: 9,
      scriptSpecifier: "script.ts"
    });
  });

  test("runs a script without finishing the Task or closing the browser", async () => {
    const transport = new RecordingTransport();
    const task = new TaskHandle(
      new CloudChromeClient(transport),
      "space-a",
      4,
      9,
      "task-a"
    );
    const stdout: string[] = [];
    const stderr: string[] = [];
    const exitCode = await main([
      "run",
      "--space", "space-a",
      "--task", "task-a",
      "--epoch", "4",
      "--runtime-generation", "9",
      "script.ts"
    ], {
      createTask: () => task,
      loadScript: async () => async (currentTask) => {
        await currentTask.page("page-a").snapshot();
        return { resumed: true };
      },
      writeStdout: (line) => stdout.push(line),
      writeStderr: (line) => stderr.push(line)
    });

    expect(exitCode).toBe(0);
    expect(JSON.parse(stdout[0] ?? "{}")).toEqual({
      status: "completed",
      value: { resumed: true }
    });
    expect(stderr).toEqual([]);
    expect(transport.methods).toEqual(["page.snapshot"]);
  });

  test("returns structured script failures and argument failures", async () => {
    const task = new TaskHandle(
      new CloudChromeClient(new RecordingTransport()),
      "space-a",
      1,
      1,
      "task-a"
    );
    const stdout: string[] = [];
    const stderr: string[] = [];
    const scriptExit = await main(["run", "--space", "space-a", "--task", "task-a", "--epoch", "1", "--runtime-generation", "1", "script.ts"], {
      createTask: () => task,
      loadScript: async () => async () => { throw new Error("script_failed"); },
      writeStdout: (line) => stdout.push(line),
      writeStderr: (line) => stderr.push(line)
    });
    expect(scriptExit).toBe(1);
    expect(JSON.parse(stdout[0] ?? "{}")).toMatchObject({
      status: "failed",
      error: { message: "script_failed" }
    });

    const argumentExit = await main(["run"], {
      createTask: () => task,
      loadScript: async () => async () => undefined,
      writeStdout: (line) => stdout.push(line),
      writeStderr: (line) => stderr.push(line)
    });
    expect(argumentExit).toBe(2);
    expect(JSON.parse(stderr.at(-1) ?? "{}")).toMatchObject({
      status: "failed",
      error: { name: "CliArgumentError" }
    });
  });
});

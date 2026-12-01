import { describe, expect, test } from "bun:test";
import { CloudChromeClient, TaskHandle } from "../../../packages/sdk/src";
import { main, parseCliArguments } from "../src/main";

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

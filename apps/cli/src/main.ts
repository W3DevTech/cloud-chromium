import { ContractErrorException } from "../../../packages/contracts/src";
import type { TaskHandle } from "../../../packages/sdk/src";
import { runScript, type RunnerScript, type ScriptRunResult } from "./run";

export interface CliRunArguments {
  spaceId: string;
  taskId: string;
  epoch: number;
  runtimeGeneration: number;
  scriptSpecifier: string;
}

export interface CliEnvironment {
  createTask(args: CliRunArguments): TaskHandle | Promise<TaskHandle>;
  loadScript(specifier: string): Promise<RunnerScript>;
  writeStdout(line: string): void;
  writeStderr(line: string): void;
}

export class CliArgumentError extends Error {
  constructor(message: string) {
    super(message);
    this.name = "CliArgumentError";
  }
}

export function parseCliArguments(argv: readonly string[]): CliRunArguments {
  if (argv[0] !== "run") {
    throw new CliArgumentError("usage: run --space <id> --task <id> --epoch <n> --runtime-generation <n> <script>");
  }

  const values = new Map<string, string>();
  let scriptSpecifier: string | undefined;
  for (let index = 1; index < argv.length; index += 1) {
    const value = argv[index];
    if (value?.startsWith("--")) {
      const next = argv[index + 1];
      if (next === undefined || next.startsWith("--")) {
        throw new CliArgumentError("Missing value for " + value);
      }
      values.set(value.slice(2), next);
      index += 1;
      continue;
    }
    if (scriptSpecifier !== undefined) {
      throw new CliArgumentError("Only one script specifier is allowed");
    }
    scriptSpecifier = value;
  }

  const spaceId = required(values, "space");
  const taskId = required(values, "task");
  const epoch = nonNegativeInteger(values.get("epoch"), "epoch");
  const runtimeGeneration = nonNegativeInteger(
    values.get("runtime-generation"),
    "runtime-generation"
  );
  if (scriptSpecifier === undefined || scriptSpecifier.length === 0) {
    throw new CliArgumentError("A script specifier is required");
  }
  return { spaceId, taskId, epoch, runtimeGeneration, scriptSpecifier };
}

export async function main(
  argv: readonly string[],
  environment: CliEnvironment
): Promise<number> {
  try {
    const args = parseCliArguments(argv);
    const task = await environment.createTask(args);
    const script = await environment.loadScript(args.scriptSpecifier);
    const result = await runScript(task, script);
    writeResult(environment, result);
    return result.status === "completed" ? 0 : 1;
  } catch (error) {
    const normalized = error instanceof Error
      ? {
        name: error.name,
        message: error.message,
        ...(error instanceof ContractErrorException ? { code: error.code } : {})
      }
      : { name: "UnknownError", message: String(error) };
    environment.writeStderr(JSON.stringify({ status: "failed", error: normalized }) + "\n");
    return 2;
  }
}

function writeResult(environment: CliEnvironment, result: ScriptRunResult): void {
  try {
    environment.writeStdout(JSON.stringify(result) + "\n");
  } catch (error) {
    environment.writeStderr(JSON.stringify({
      status: "failed",
      error: {
        name: "SerializationError",
        message: error instanceof Error ? error.message : String(error)
      }
    }) + "\n");
  }
}

function required(values: Map<string, string>, key: string): string {
  const value = values.get(key);
  if (value === undefined || value.trim().length === 0) {
    throw new CliArgumentError("Missing --" + key);
  }
  return value;
}

function nonNegativeInteger(value: string | undefined, field: string): number {
  if (value === undefined || !/^\d+$/.test(value) || !Number.isSafeInteger(Number(value))) {
    throw new CliArgumentError("Invalid --" + field);
  }
  return Number(value);
}

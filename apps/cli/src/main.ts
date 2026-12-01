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
  moveTab?(args: CliMoveArguments): Promise<unknown>;
}

export interface CliMoveArguments {
  sourceSpaceId: string;
  sourceEpoch: number;
  sourceRuntimeGeneration: number;
  destinationSpaceId: string;
  destinationEpoch: number;
  destinationRuntimeGeneration: number;
  pageId?: string;
  cancel?: true;
  transferId: string;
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

export function parseMoveArguments(argv: readonly string[]): CliMoveArguments {
  if (argv[0] !== "move") throw new CliArgumentError("usage: move --source-space <id> --source-epoch <n> --source-runtime-generation <n> --destination-space <id> --destination-epoch <n> --destination-runtime-generation <n> [--page <id>] [--transfer-id <id>] [--cancel]");
  const values = new Map<string, string>();
  const options = new Set(["--source-space", "--source-epoch", "--source-runtime-generation",
    "--destination-space", "--destination-epoch", "--destination-runtime-generation", "--page", "--transfer-id"]);
  let cancel = false;
  for (let index = 1; index < argv.length; index += 1) {
    const key = argv[index];
    if (key === "--cancel") {
      cancel = true;
      continue;
    }
    const value = argv[index + 1];
    if (!key || !options.has(key) || value === undefined || value.startsWith("--")) throw new CliArgumentError("Invalid move arguments");
    values.set(key.slice(2), value);
    index += 1;
  }
  const transferId = cancel ? required(values, "transfer-id") : values.get("transfer-id") ?? crypto.randomUUID();
  if (!/^[A-Za-z0-9][A-Za-z0-9._:-]{0,127}$/.test(transferId)) throw new CliArgumentError("Invalid --transfer-id");
  return {
    sourceSpaceId: required(values, "source-space"),
    sourceEpoch: nonNegativeInteger(values.get("source-epoch"), "source-epoch"),
    sourceRuntimeGeneration: nonNegativeInteger(values.get("source-runtime-generation"), "source-runtime-generation"),
    destinationSpaceId: required(values, "destination-space"),
    destinationEpoch: nonNegativeInteger(values.get("destination-epoch"), "destination-epoch"),
    destinationRuntimeGeneration: nonNegativeInteger(values.get("destination-runtime-generation"), "destination-runtime-generation"),
    ...(values.has("page") ? { pageId: required(values, "page") } : {}),
    ...(cancel ? { cancel: true as const } : {}),
    transferId
  };
}

export async function main(
  argv: readonly string[],
  environment: CliEnvironment
): Promise<number> {
  try {
    if (argv[0] === "move") {
      const args = parseMoveArguments(argv);
      if (environment.moveTab === undefined) throw new CliArgumentError("Move is unavailable in this CLI environment");
      const result = await environment.moveTab(args);
      const phase = result !== null && typeof result === "object" && "phase" in result
        ? (result as { phase?: unknown }).phase : undefined;
      const status = phase === "completed" ? "completed" : phase === "failed" ? "failed" : phase === "cancelled" ? "cancelled" : "submitted";
      environment.writeStdout(JSON.stringify({ status, transferId: args.transferId, result }) + "\n");
      return phase === "failed" || (args.cancel && phase !== "cancelled") ? 1 : 0;
    }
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

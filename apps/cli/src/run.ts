import type { TaskHandle } from "../../../packages/sdk/src";

export type RunnerScript = (task: TaskHandle) => unknown | Promise<unknown>;

export interface ScriptRunSuccess {
  status: "completed";
  value: unknown;
}

export interface ScriptRunFailure {
  status: "failed";
  error: {
    name: string;
    message: string;
  };
}

export type ScriptRunResult = ScriptRunSuccess | ScriptRunFailure;

/**
 * Runs one script against an existing Task handle. It deliberately does not
 * finish or cancel the Task when the script returns; browser/profile lifetime
 * belongs to the control plane, not the CLI process.
 */
export async function runScript(
  task: TaskHandle,
  script: RunnerScript
): Promise<ScriptRunResult> {
  try {
    return {
      status: "completed",
      value: await script(task)
    };
  } catch (error) {
    return {
      status: "failed",
      error: normalizeError(error)
    };
  }
}

function normalizeError(error: unknown): { name: string; message: string } {
  if (error instanceof Error) {
    return { name: error.name, message: error.message };
  }
  return { name: "UnknownError", message: String(error) };
}

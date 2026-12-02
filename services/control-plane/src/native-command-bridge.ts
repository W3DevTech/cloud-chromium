import { randomUUID } from "node:crypto";
import {
  CONTRACT_ERROR_CODES,
  ContractErrorException,
  type CommandEnvelope,
  type ContractErrorCode
} from "@cloud-chrome/contracts";
import type { NativeCommandResult } from "./local-command-transport";
import type { NativeSpaceBinding } from "./native-control-ack";

export interface NativeQueuedCommand {
  requestId: string;
  principalId: string;
  command: CommandEnvelope;
}

interface PendingCommand extends NativeQueuedCommand {
  binding: NativeSpaceBinding;
  delivered: boolean;
  assertAuthority: () => void;
  resolve: (result: NativeCommandResult) => void;
  reject: (error: Error) => void;
  timeout: ReturnType<typeof setTimeout>;
}

/** Correlates authenticated SDK commands with the browser process paired to that Space. */
export class NativeCommandBridge {
  private readonly pending = new Map<string, PendingCommand>();
  private readonly bySpace = new Map<string, string[]>();
  private readonly completed = new Map<string, NativeSpaceBinding>();

  constructor(private readonly now: () => number = Date.now) {}

  apply(
    binding: NativeSpaceBinding,
    principalId: string,
    command: CommandEnvelope,
    assertAuthority: () => void
  ): Promise<NativeCommandResult> {
    const queued = this.bySpace.get(binding.spaceId) ?? [];
    if (queued.length >= 32) {
      throw new ContractErrorException("OUTCOME_UNKNOWN", "Native profile command queue is full");
    }
    const remaining = command.deadlineMs - this.now();
    if (remaining <= 0) {
      throw new ContractErrorException("DEADLINE_EXCEEDED", "Native command deadline has passed");
    }
    const requestId = randomUUID();
    return new Promise((resolve, reject) => {
      const timeout = setTimeout(() => {
        const delivered = this.pending.get(requestId)?.delivered;
        this.remove(requestId);
        reject(delivered
          ? new ContractErrorException("OUTCOME_UNKNOWN", "Native result was missing at the command deadline")
          : new ContractErrorException("DEADLINE_EXCEEDED", "Native command expired before delivery"));
      }, remaining);
      this.pending.set(requestId, {
        requestId, principalId, command, binding: { ...binding }, delivered: false,
        assertAuthority, resolve, reject, timeout
      });
      queued.push(requestId);
      this.bySpace.set(binding.spaceId, queued);
    });
  }

  next(binding: NativeSpaceBinding): NativeQueuedCommand | undefined {
    const ids = this.bySpace.get(binding.spaceId) ?? [];
    const pending = ids.map((id) => this.pending.get(id)).find((candidate) =>
      candidate !== undefined && sameBinding(candidate.binding, binding));
    if (!pending) return undefined;
    if (pending.delivered) {
      this.remove(pending.requestId);
      pending.reject(new ContractErrorException(
        "OUTCOME_UNKNOWN", "Native command delivery was already attempted; query its receipt"
      ));
      return undefined;
    }
    try {
      pending.assertAuthority();
    } catch (error) {
      this.remove(pending.requestId);
      pending.reject(error instanceof Error ? error :
        new ContractErrorException("NOT_AUTHORIZED", "Native command authority changed"));
      return undefined;
    }
    pending.delivered = true;
    return {
      requestId: pending.requestId,
      principalId: pending.principalId,
      command: pending.command
    };
  }

  command(requestId: string): NativeQueuedCommand | undefined {
    const pending = this.pending.get(requestId);
    if (!pending) return undefined;
    return { requestId: pending.requestId, principalId: pending.principalId, command: pending.command };
  }

  isCompleted(requestId: string, binding: NativeSpaceBinding): boolean {
    const completed = this.completed.get(requestId);
    return completed !== undefined && sameBinding(completed, binding);
  }

  fail(requestId: string, code: ContractErrorCode, message: string): void {
    const pending = this.pending.get(requestId);
    if (!pending) return;
    this.remove(requestId);
    pending.reject(new ContractErrorException(code, message));
  }

  complete(
    binding: NativeSpaceBinding,
    requestId: string,
    result: NativeCommandResult | undefined,
    error: { code: string; message?: string } | undefined
  ): "accepted" | "idempotent" | "stale" {
    const pending = this.pending.get(requestId);
    if (!pending) return this.isCompleted(requestId, binding) ? "idempotent" : "stale";
    if (!pending.delivered || !sameBinding(pending.binding, binding)) return "stale";
    this.remove(requestId);
    this.rememberCompleted(requestId, binding);
    if (error !== undefined) {
      const code = isContractErrorCode(error.code) ? error.code : "OUTCOME_UNKNOWN";
      pending.reject(new ContractErrorException(code, error.message ?? "Native command failed"));
      return "accepted";
    }
    if (result === undefined) {
      pending.reject(new ContractErrorException("INVALID_ARGUMENT", "Native command result is missing"));
      return "accepted";
    }
    try {
      pending.assertAuthority();
      pending.resolve(result);
    } catch (caught) {
      pending.reject(caught instanceof Error ? caught : new Error("native_command_authority_changed"));
    }
    return "accepted";
  }

  invalidateSpace(spaceId: string, reason = "Native profile runtime was replaced"): void {
    for (const [requestId, pending] of this.pending) {
      if (pending.binding.spaceId === spaceId) {
        this.remove(requestId);
        pending.reject(new ContractErrorException(
          pending.delivered ? "OUTCOME_UNKNOWN" : "RUNTIME_REPLACED", reason
        ));
      }
    }
  }

  private remove(requestId: string): void {
    const pending = this.pending.get(requestId);
    if (!pending) return;
    clearTimeout(pending.timeout);
    this.pending.delete(requestId);
    const ids = this.bySpace.get(pending.binding.spaceId)?.filter((id) => id !== requestId) ?? [];
    if (ids.length === 0) this.bySpace.delete(pending.binding.spaceId);
    else this.bySpace.set(pending.binding.spaceId, ids);
  }

  private rememberCompleted(requestId: string, binding: NativeSpaceBinding): void {
    this.completed.delete(requestId);
    this.completed.set(requestId, { ...binding });
    while (this.completed.size > 1024) {
      const oldest = this.completed.keys().next().value as string | undefined;
      if (oldest === undefined) break;
      this.completed.delete(oldest);
    }
  }
}

function sameBinding(left: NativeSpaceBinding, right: NativeSpaceBinding): boolean {
  return left.spaceId === right.spaceId && left.localSpaceId === right.localSpaceId &&
    left.profileRef === right.profileRef && left.runtimeGeneration === right.runtimeGeneration &&
    left.nativeInstanceId === right.nativeInstanceId && left.channelToken === right.channelToken;
}

function isContractErrorCode(value: string): value is ContractErrorCode {
  return (CONTRACT_ERROR_CODES as readonly string[]).includes(value);
}

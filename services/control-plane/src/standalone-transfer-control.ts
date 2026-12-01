import { ContractErrorException } from "@cloud-chrome/contracts";
import type { AuthorizationActor } from "./authorization";
import type { ChromiumTransferCoordinator } from "./chromium-transfer";
import { HTTP_TRANSFER_ID_PATTERN } from "./http-command-endpoint";

/** The HTTP listener supplies the actor after checking its configured bearer. */
export function createStandaloneTransferControl(
  coordinator: ChromiumTransferCoordinator,
  actor: AuthorizationActor,
  nowMs: () => number
) {
  type ProductAuthority = { actor: AuthorizationActor; assertSessionActive: () => void };
  type ResolveAuthority = (sourceSpaceId: string) => Promise<ProductAuthority>;
  async function submit(input: unknown, resolveAuthority?: ResolveAuthority) {
    if (typeof input !== "object" || input === null || Array.isArray(input)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Expected a transfer object");
    }
    const fields = input as Record<string, unknown>;
    const string = (key: string, limit = 128): string => {
      const value = fields[key];
      if (typeof value !== "string" || !value.trim() || value.length > limit) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Invalid " + key);
      }
      return value;
    };
    const integer = (key: string, min: number): number => {
      const value = fields[key];
      if (typeof value !== "number" || !Number.isSafeInteger(value) || value < min) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Invalid " + key);
      }
      return value;
    };
    const sourceSpaceId = string("sourceSpaceId");
    const destinationSpaceId = string("destinationSpaceId");
    const transferId = string("transferId");
    if (!HTTP_TRANSFER_ID_PATTERN.test(transferId)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Invalid transferId");
    }
    if (sourceSpaceId === destinationSpaceId) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Choose a different destination Space");
    }
    const deadlineMs = integer("deadlineMs", 1);
    if (deadlineMs > nowMs() + 60_000) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Transfer deadline exceeds one minute");
    }
    const authority = resolveAuthority === undefined ? { actor } : await resolveAuthority(sourceSpaceId);
    const sourceDocumentIdentity = fields.sourceDocumentIdentity;
    if (sourceDocumentIdentity !== undefined &&
        (typeof sourceDocumentIdentity !== "string" ||
          sourceDocumentIdentity.length === 0 || sourceDocumentIdentity.length > 256)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Invalid sourceDocumentIdentity");
    }
    const request = {
      transferId,
      sourceSpaceId,
      destinationSpaceId,
      sourcePageId: string("sourcePageId"),
      sourceRuntimeGeneration: integer("sourceRuntimeGeneration", 1),
      sourceTabGeneration: integer("sourceTabGeneration", 0),
      ...(sourceDocumentIdentity === undefined ? {} : { sourceDocumentIdentity }),
      url: string("url", 4_096)
    };
    const scope = {
      ...authority,
      sourceEpoch: integer("sourceEpoch", 0),
      destinationEpoch: integer("destinationEpoch", 0),
      destinationRuntimeGeneration: integer("destinationRuntimeGeneration", 1),
      deadlineMs
    };
    if (fields.operation === "cancel") return coordinator.cancel(request, scope);
    if (fields.operation !== undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Unknown transfer operation");
    }
    return coordinator.requestAndExecute(request, scope);
  }

  async function read(id: string, resolveAuthority?: ResolveAuthority) {
    const source = coordinator.sourceSpaceFor(id);
    if (source === undefined) {
      return undefined;
    }
    const authority = resolveAuthority === undefined ? { actor } : await resolveAuthority(source);
    return coordinator.read(id, authority.actor);
  }
  return { submit, read };
}

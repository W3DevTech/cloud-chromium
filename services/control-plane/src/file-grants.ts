import {
  ContractErrorException,
  type FileGrantDirection
} from "@cloud-chrome/contracts";

export interface FileGrant {
  grantId: string;
  spaceId: string;
  principalId: string;
  direction: FileGrantDirection;
  expiresAtMs: number;
}

export interface IssueFileGrantInput {
  grantId?: string;
  spaceId: string;
  principalId: string;
  direction: FileGrantDirection;
  nowMs: number;
  ttlMs: number;
}

export interface AuthorizeFileGrantInput {
  grantId: string;
  spaceId: string;
  principalId: string;
  direction: FileGrantDirection;
  nowMs: number;
}

/**
 * In-memory fixture for the product file broker.
 *
 * Grants authorize an opaque broker reference only. A local path or worker
 * filesystem path is deliberately not stored in or accepted by this service.
 */
export class FileGrantService {
  private readonly grants = new Map<string, FileGrant>();
  private nextGrantId = 1;

  issue(input: IssueFileGrantInput): FileGrant {
    assertIdentifier(input.spaceId, "spaceId");
    assertIdentifier(input.principalId, "principalId");
    assertDirection(input.direction);
    assertTimestamp(input.nowMs, "nowMs");
    if (!Number.isInteger(input.ttlMs) || input.ttlMs <= 0) {
      throw new ContractErrorException("INVALID_ARGUMENT", "ttlMs must be a positive integer");
    }

    const grantId = input.grantId ?? this.allocateGrantId();
    assertIdentifier(grantId, "grantId");
    if (this.grants.has(grantId)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "File grant already exists");
    }

    const grant: FileGrant = {
      grantId,
      spaceId: input.spaceId,
      principalId: input.principalId,
      direction: input.direction,
      expiresAtMs: input.nowMs + input.ttlMs
    };
    this.grants.set(grantId, grant);
    return cloneGrant(grant);
  }

  get(grantId: string): FileGrant | undefined {
    const grant = this.grants.get(grantId);
    return grant === undefined ? undefined : cloneGrant(grant);
  }

  revoke(grantId: string): boolean {
    return this.grants.delete(grantId);
  }

  assertAuthorized(input: AuthorizeFileGrantInput): FileGrant {
    assertIdentifier(input.grantId, "grantId");
    assertIdentifier(input.spaceId, "spaceId");
    assertIdentifier(input.principalId, "principalId");
    assertDirection(input.direction);
    assertTimestamp(input.nowMs, "nowMs");

    const grant = this.grants.get(input.grantId);
    if (
      grant === undefined ||
      grant.spaceId !== input.spaceId ||
      grant.principalId !== input.principalId ||
      grant.direction !== input.direction ||
      grant.expiresAtMs <= input.nowMs
    ) {
      throw new ContractErrorException("NOT_AUTHORIZED", "File grant is not authorized");
    }
    return cloneGrant(grant);
  }

  private allocateGrantId(): string {
    const grantId = "file-grant-" + String(this.nextGrantId);
    this.nextGrantId += 1;
    return grantId;
  }
}

function assertIdentifier(value: string, field: string): void {
  if (typeof value !== "string" || value.trim().length === 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
}

function assertDirection(value: FileGrantDirection): void {
  if (value !== "upload" && value !== "download") {
    throw new ContractErrorException("INVALID_ARGUMENT", "direction is invalid");
  }
}

function assertTimestamp(value: number, field: string): void {
  if (!Number.isFinite(value)) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must be finite");
  }
}

function cloneGrant(grant: FileGrant): FileGrant {
  return { ...grant };
}

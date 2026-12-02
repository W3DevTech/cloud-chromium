import { ContractErrorException } from "./error";
import type { Page, PageSummary } from "./types";

/** An opaque, short-lived reference into one observed frame document. */
export interface FrameNodeRef {
  ref: string;
  role: "button" | "link" | "textbox";
  label: string;
}

export interface FrameSnapshot {
  nodes: readonly FrameNodeRef[];
  truncated: boolean;
}

/** Fields shared by page-level accessibility observations. */
export interface AccessibilitySnapshotNode {
  role: string;
  name?: string;
  /** Present when the runtime can report a stable tree depth. */
  depth?: number;
}

export interface AccessibilitySnapshot {
  nodes: readonly AccessibilitySnapshotNode[];
  /** Present when the runtime reports that its bounded tree was truncated. */
  truncated?: boolean;
}

export interface PageSnapshot {
  page: PageSummary;
  snapshot: AccessibilitySnapshot;
}

function assertNonEmpty(value: unknown, field: string): void {
  if (typeof value !== "string" || value.trim().length === 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
}

export function validatePage(page: Page): void {
  assertNonEmpty(page.id, "page.id");
  assertNonEmpty(page.spaceId, "page.spaceId");
  assertNonEmpty(page.targetId, "page.targetId");
  assertNonEmpty(page.url, "page.url");
  if (typeof page.title !== "string") {
    throw new ContractErrorException("INVALID_ARGUMENT", "page.title must be a string");
  }
  if (!Number.isInteger(page.runtimeGeneration) || page.runtimeGeneration < 0) {
    throw new ContractErrorException(
      "INVALID_ARGUMENT",
      "page.runtimeGeneration must be a non-negative integer"
    );
  }
  if (!Number.isInteger(page.documentGeneration) || page.documentGeneration < 0) {
    throw new ContractErrorException(
      "INVALID_ARGUMENT",
      "page.documentGeneration must be a non-negative integer"
    );
  }
  if (!["user", "agent", "unknown"].includes(page.openedBy)) {
    throw new ContractErrorException("INVALID_ARGUMENT", "page.openedBy is invalid");
  }
  if (!["open", "closed"].includes(page.lifecycleState)) {
    throw new ContractErrorException("INVALID_ARGUMENT", "page.lifecycleState is invalid");
  }
}

export function updatePageNavigation(
  page: Page,
  update: Pick<Page, "url" | "title">
): Page {
  validatePage(page);
  return {
    ...page,
    ...update,
    documentGeneration: page.documentGeneration + 1
  };
}

export function closePage(page: Page): Page {
  validatePage(page);
  return { ...page, lifecycleState: "closed" };
}

export function isPageGenerationCurrent(page: Page, expectedDocumentGeneration: number): boolean {
  validatePage(page);
  return page.documentGeneration === expectedDocumentGeneration;
}

export function assertPageGeneration(page: Page, expectedDocumentGeneration: number): void {
  if (!isPageGenerationCurrent(page, expectedDocumentGeneration)) {
    throw new ContractErrorException("REF_STALE", "Page document generation is stale");
  }
}

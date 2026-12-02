import type { Receipt } from "../packages/contracts/src";
import type { TaskHandle } from "../packages/sdk/src";

function snapshotResult(receipt: Receipt): unknown {
  if (receipt.status !== "applied") {
    throw new Error(receipt.errorCode ?? "page_snapshot_failed");
  }
  if (receipt.result === undefined) {
    throw new Error("page_snapshot_missing");
  }
  return receipt.result;
}

export default async function snapshotPage(task: TaskHandle): Promise<unknown> {
  const pageId = process.env.CLOUD_CHROME_EXAMPLE_PAGE_ID;
  if (pageId === undefined || pageId.trim().length === 0) {
    throw new Error("CLOUD_CHROME_EXAMPLE_PAGE_ID is required");
  }

  const generation = process.env.CLOUD_CHROME_EXAMPLE_DOCUMENT_GENERATION?.trim();
  const documentGeneration = Number(generation);
  if (!generation || !Number.isSafeInteger(documentGeneration) || documentGeneration < 0) {
    throw new Error("CLOUD_CHROME_EXAMPLE_DOCUMENT_GENERATION must be a non-negative integer");
  }

  return snapshotResult(await task.page(pageId, documentGeneration).snapshot());
}

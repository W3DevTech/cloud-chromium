import type { Receipt } from "@cloud-chrome/contracts";
import type { ResumedTaskHandle } from "../../packages/sdk/src/task-session";

const applied = async <T = unknown>(receipt: Promise<Receipt>): Promise<T> => {
  const result = await receipt;
  if (result.status !== "applied") throw new Error(result.errorCode);
  return result.result as T;
};

export default async function (task: ResumedTaskHandle) {
  const { page: kept } = await applied<{ page: { pageId: string; documentGeneration: number } }>(task.createPage());
  await applied(task.page(kept.pageId, kept.documentGeneration).goto(process.env.FIXTURE_PAGE_URL!));
  const page = task.page(kept.pageId, kept.documentGeneration + 1);
  await applied(page.fill("css:#message", "shared-action"));
  await applied(page.click("css:#apply"));
  await applied(task.bindPage("keep", kept.pageId, true));
  const { page: pruned } = await applied<{ page: { pageId: string } }>(task.createPage());
  const finished = await applied<{ closedPageIds: string[]; retainedTaskPageIds: string[]; task: { id: string; state: string } }>(task.finish());
  return { kept: kept.pageId, pruned: pruned.pageId, finished };
}

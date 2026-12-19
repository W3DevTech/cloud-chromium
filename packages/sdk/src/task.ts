import type { Receipt } from "@cloud-chrome/contracts";
import { CloudChromeClient, createCommand, type CommandDispatchOptions } from "./client";
import { PageHandle } from "./page";

export class TaskHandle {
  constructor(
    private readonly client: CloudChromeClient,
    readonly spaceId: string,
    readonly epoch: number,
    readonly runtimeGeneration: number,
    readonly taskId: string
  ) {}

  page(pageId: string, documentGeneration = 0): PageHandle {
    return new PageHandle(
      this.client,
      this.spaceId,
      this.epoch,
      this.runtimeGeneration,
      this.taskId,
      pageId,
      documentGeneration
    );
  }

  createPage(url = "about:blank", options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("pages.create", { url }, options);
  }

  adopt(pageId: string, keepOnFinish = false, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch(
      "task.page.adopt",
      { pageId, keepOnFinish },
      options
    );
  }

  release(pageId: string, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("task.page.release", { pageId }, options);
  }

  bindPage(
    label: string,
    pageId: string,
    keepOnFinish = false,
    options?: CommandDispatchOptions
  ): Promise<Receipt> {
    return this.dispatch("task.page.bind", { label, pageId, keepOnFinish }, options);
  }

  interrupt(options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("task.interrupt", {}, options);
  }

  resume(options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("task.resume", {}, options);
  }

  handOff(targetPrincipalId: string, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("task.hand_off", { targetPrincipalId }, options);
  }

  finish(keepPageIds?: readonly string[], options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch(
      "task.finish", keepPageIds === undefined ? {} : { keepPageIds: [...keepPageIds] }, options
    );
  }

  cancel(reason?: string, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("task.cancel", reason === undefined ? {} : { reason }, options);
  }

  private dispatch<TParams>(
    method: string,
    params: TParams,
    options?: CommandDispatchOptions
  ): Promise<Receipt> {
    return this.client.dispatch(
      createCommand(
        {
          spaceId: this.spaceId,
          taskId: this.taskId,
          expectedEpoch: this.epoch,
          expectedRuntimeGeneration: this.runtimeGeneration
        },
        method,
        params,
        options?.timeoutMs === undefined ? {} : { timeoutMs: options.timeoutMs }
      ),
      options
    );
  }
}

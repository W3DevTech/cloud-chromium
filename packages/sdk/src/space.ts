import {
  ContractErrorException,
  type BrowserEventPayloadMap,
  type BrowserEventType,
  type EventReplayResult,
  type Receipt,
  type Task
} from "@cloud-chrome/contracts";
import {
  CloudChromeClient,
  createCommand,
  ReceiptFailureException,
  type CommandDispatchOptions
} from "./client";
import { TaskHandle } from "./task";
import { PageHandle } from "./page";
import { ResumedTaskHandle } from "./task-session";
import type { EventSource } from "./events";

export interface CreateTaskOptions extends CommandDispatchOptions {
  /** Title of the Task, shown to the person in the browser. Optional. */
  name?: string;
}

export class SpaceHandle {
  constructor(
    private readonly client: CloudChromeClient,
    readonly spaceId: string,
    readonly epoch: number,
    readonly runtimeGeneration: number,
    readonly defaultPageId = "page-1"
  ) {}

  async goto(url: string, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("page.goto", { url }, options, this.defaultPageId);
  }

  page(pageId: string, documentGeneration = 0): PageHandle {
    return new PageHandle(
      this.client,
      this.spaceId,
      this.epoch,
      this.runtimeGeneration,
      undefined,
      pageId,
      documentGeneration
    );
  }

  listPages(options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("pages.list", {}, options);
  }

  browserEvents(): EventSource<BrowserEventPayloadMap[BrowserEventType]> {
    return {
      replay: async (afterCursor) => {
        const receipt = await this.dispatch("browser.events.read", { afterCursor });
        if (receipt.status !== "applied") {
          throw new ReceiptFailureException(receipt, "Could not read browser events");
        }
        return receipt.result as EventReplayResult<BrowserEventPayloadMap[BrowserEventType]>;
      }
    };
  }

  createPage(url = "about:blank", options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("pages.create", { url }, options);
  }

  activatePage(pageId: string, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("page.activate", {}, options, pageId);
  }

  closePage(pageId: string, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("page.close", {}, options, pageId);
  }

  task(taskId: string): TaskHandle {
    return new TaskHandle(
      this.client,
      this.spaceId,
      this.epoch,
      this.runtimeGeneration,
      taskId
    );
  }

  /**
   * Starts a Task. `name` is optional: a short title for what the agent is
   * doing, which the browser shows in its agent control bar. The control plane
   * cleans it (one line, at most 80 characters).
   */
  createTask(options?: CreateTaskOptions): Promise<Receipt> {
    const name = options?.name;
    if (name !== undefined && (typeof name !== "string" || name.trim().length === 0 || name.length > 200)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "name must be a short, non-empty string");
    }
    return this.dispatch("task.create", name === undefined ? {} : { name }, options);
  }

  listTasks(options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("task.list", {}, options);
  }

  async attachTask(taskId: string, options?: CommandDispatchOptions): Promise<ResumedTaskHandle> {
    const receipt = await this.dispatch("task.get", {}, options, undefined, taskId);
    if (receipt.status !== "applied") {
      throw new ReceiptFailureException(receipt, "Could not fetch Task");
    }
    if (receipt.runtimeGeneration !== this.runtimeGeneration) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Task response has a different runtime generation");
    }
    const result = receipt.result as { task?: Task } | undefined;
    const task = result?.task;
    if (task === null || typeof task !== "object" || task.id !== taskId) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Task response does not match the requested Task");
    }
    return new ResumedTaskHandle(this.client, this, task);
  }

  private dispatch<TParams>(
    method: string,
    params: TParams,
    options?: CommandDispatchOptions,
    pageId?: string,
    taskId?: string
  ): Promise<Receipt> {
    return this.client.dispatch(
      createCommand({
        spaceId: this.spaceId,
        ...(pageId === undefined ? {} : { pageId }),
        ...(taskId === undefined ? {} : { taskId }),
        expectedEpoch: this.epoch,
        expectedRuntimeGeneration: this.runtimeGeneration
      }, method, params, options?.timeoutMs === undefined ? {} : { timeoutMs: options.timeoutMs }),
      options
    );
  }
}

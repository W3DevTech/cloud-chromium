import {
  ContractErrorException,
  transitionTask,
  validateTask,
  type Task
} from "@cloud-chrome/contracts";
import { CloudChromeClient } from "./client";
import { PageHandle } from "./page";
import { TaskHandle } from "./task";
import { JsonTaskStore } from "./task-store";

export interface ResumableTaskScope {
  spaceId: string;
  epoch: number;
  runtimeGeneration: number;
}

export class ResumedTaskHandle extends TaskHandle {
  readonly persistedTask: Task;

  constructor(
    client: CloudChromeClient,
    scope: ResumableTaskScope,
    persistedTask: Task
  ) {
    assertScope(scope);
    validateTask(persistedTask);
    if (persistedTask.spaceId !== scope.spaceId) {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "Task space does not match the resume scope"
      );
    }
    if (persistedTask.state !== "active") {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "Resumed Task must be active"
      );
    }
    super(
      client,
      scope.spaceId,
      scope.epoch,
      scope.runtimeGeneration,
      persistedTask.id
    );
    this.persistedTask = persistedTask;
  }

  pageByLabel(label: string, documentGeneration = 0): PageHandle {
    assertNonEmpty(label, "label");
    assertNonNegativeInteger(documentGeneration, "documentGeneration");
    const binding = this.persistedTask.pages[label];
    if (binding === undefined) {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "Task label " + label + " does not exist"
      );
    }
    return this.page(binding.pageId, documentGeneration);
  }
}

export class JsonTaskSession {
  constructor(
    private readonly client: CloudChromeClient,
    private readonly store: JsonTaskStore
  ) {}

  async interruptForRestart(spaceId: string): Promise<readonly Task[]> {
    assertNonEmpty(spaceId, "spaceId");
    return this.store.interruptForRestart(spaceId);
  }

  /** Attach another runner to an active Task without mutating its saved state. */
  async attach(
    scope: ResumableTaskScope,
    taskId: string
  ): Promise<ResumedTaskHandle> {
    const task = await this.requireTask(scope, taskId);
    return new ResumedTaskHandle(this.client, scope, task);
  }

  async resume(
    scope: ResumableTaskScope,
    taskId: string
  ): Promise<ResumedTaskHandle> {
    const task = await this.requireTask(scope, taskId);
    if (task.state === "active") {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "Task " + taskId + " is active; interrupt it before resuming"
      );
    }
    if (task.state === "finished" || task.state === "cancelled") {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "Task " + taskId + " is terminal and cannot resume"
      );
    }

    const resumed = transitionTask(task, "active");
    await this.store.save(resumed);
    return new ResumedTaskHandle(this.client, scope, resumed);
  }

  private async requireTask(scope: ResumableTaskScope, taskId: string): Promise<Task> {
    assertScope(scope);
    assertNonEmpty(taskId, "taskId");
    const task = await this.store.get(scope.spaceId, taskId);
    if (task === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Task " + taskId + " does not exist");
    }
    return task;
  }
}

function assertScope(scope: ResumableTaskScope): void {
  assertNonEmpty(scope.spaceId, "spaceId");
  assertNonNegativeInteger(scope.epoch, "epoch");
  assertNonNegativeInteger(scope.runtimeGeneration, "runtimeGeneration");
}

function assertNonEmpty(value: string, field: string): void {
  if (typeof value !== "string" || value.trim().length === 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
}

function assertNonNegativeInteger(value: number, field: string): void {
  if (!Number.isInteger(value) || value < 0) {
    throw new ContractErrorException(
      "INVALID_ARGUMENT",
      field + " must be a non-negative integer"
    );
  }
}

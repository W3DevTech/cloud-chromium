import {
  adoptTaskPage,
  bindTaskPage,
  ContractErrorException,
  finishTask,
  releaseTaskPage,
  setTaskPageKeepRule,
  transitionTask,
  validateTask,
  type Task
} from "@cloud-chrome/contracts";
import { InMemoryStore } from "./store";

export interface CreateTaskInput {
  id?: string;
  spaceId: string;
  createdBy: string;
  /** Shown in the control bar while an agent works on the Task. */
  name?: string;
}

export class TaskRegistry {
  private nextGeneratedId = 1;

  constructor(private readonly store: InMemoryStore) {}

  create(input: CreateTaskInput): Task {
    const id = input.id ?? this.generateId();
    if (this.store.tasks.has(id)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Task already exists");
    }
    const task: Task = {
      id,
      spaceId: input.spaceId,
      createdBy: input.createdBy,
      state: "active",
      pages: {},
      ...(input.name === undefined ? {} : { name: input.name })
    };
    validateTask(task);
    this.store.tasks.set(id, task);
    return cloneTask(task);
  }

  private generateId(): string {
    let id: string;
    do {
      id = "task-" + this.nextGeneratedId++;
    } while (this.store.tasks.has(id));
    return id;
  }

  get(spaceId: string, taskId: string): Task | undefined {
    const task = this.store.tasks.get(taskId);
    if (task === undefined || task.spaceId !== spaceId) {
      return undefined;
    }
    return cloneTask(task);
  }

  require(spaceId: string, taskId: string): Task {
    const task = this.get(spaceId, taskId);
    if (task === undefined) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Task does not exist in this Space");
    }
    return task;
  }

  list(spaceId: string): Task[] {
    return [...this.store.tasks.values()]
      .filter((task) => task.spaceId === spaceId)
      .map(cloneTask);
  }

  bindPage(
    spaceId: string,
    taskId: string,
    label: string,
    pageId: string,
    keepOnFinish = false
  ): Task {
    if (this.require(spaceId, taskId).state !== "active") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Only an active Task can bind a page");
    }
    return this.update(spaceId, taskId, bindTaskPage, label, pageId, keepOnFinish);
  }

  adoptPage(spaceId: string, taskId: string, label: string): Task {
    return this.update(spaceId, taskId, adoptTaskPage, label);
  }

  releasePage(spaceId: string, taskId: string, label: string): Task {
    return this.update(spaceId, taskId, releaseTaskPage, label);
  }

  setPageKeepRule(spaceId: string, taskId: string, label: string, keepOnFinish: boolean): Task {
    return this.update(spaceId, taskId, setTaskPageKeepRule, label, keepOnFinish);
  }

  finish(spaceId: string, taskId: string, keepPageIds?: readonly string[]): Task {
    if (keepPageIds === undefined) {
      return this.update(spaceId, taskId, finishTask);
    }
    const keep = new Set(keepPageIds);
    return this.update(spaceId, taskId, (task) => finishTask({
      ...task,
      pages: Object.fromEntries(
        Object.entries(task.pages).map(([label, binding]) => [
          label,
          { ...binding, keepOnFinish: keep.has(binding.pageId) }
        ])
      )
    }));
  }

  cancel(spaceId: string, taskId: string): Task {
    return this.update(spaceId, taskId, (task) => transitionTask(task, "cancelled"));
  }

  interruptForRestart(spaceId: string): Task[] {
    return this.interruptActive(spaceId);
  }

  interruptActive(spaceId: string): Task[] {
    const interrupted: Task[] = [];
    for (const task of this.store.tasks.values()) {
      if (task.spaceId !== spaceId || task.state !== "active") {
        continue;
      }
      const updated = transitionTask(task, "interrupted");
      this.store.tasks.set(task.id, updated);
      interrupted.push(cloneTask(updated));
    }
    return interrupted;
  }

  interrupt(spaceId: string, taskId: string): Task {
    const task = this.require(spaceId, taskId);
    if (task.state === "interrupted") {
      return task;
    }
    return this.update(spaceId, taskId, (current) => transitionTask(current, "interrupted"));
  }

  resume(spaceId: string, taskId: string): Task {
    const task = this.require(spaceId, taskId);
    if (task.state === "active") {
      return task;
    }
    return this.update(spaceId, taskId, (current) => transitionTask(current, "active"));
  }

  private update<TArgs extends unknown[]>(
    spaceId: string,
    taskId: string,
    transition: (task: Task, ...args: TArgs) => Task,
    ...args: TArgs
  ): Task {
    const current = this.require(spaceId, taskId);
    if (current.state === "finished" || current.state === "cancelled") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Terminal Task cannot be changed");
    }
    const updated = transition(current, ...args);
    validateTask(updated);
    this.store.tasks.set(taskId, updated);
    return cloneTask(updated);
  }
}

function cloneTask(task: Task): Task {
  return {
    ...task,
    pages: Object.fromEntries(
      Object.entries(task.pages).map(([label, binding]) => [label, { ...binding }])
    )
  };
}

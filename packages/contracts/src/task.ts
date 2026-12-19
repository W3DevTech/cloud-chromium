import { ContractErrorException } from "./error";
import type { Task, TaskPageBinding, TaskState } from "./types";

function assertNonEmpty(value: unknown, field: string): void {
  if (typeof value !== "string" || value.trim().length === 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
}

export function validateTask(task: Task): void {
  assertNonEmpty(task.id, "task.id");
  assertNonEmpty(task.spaceId, "task.spaceId");
  assertNonEmpty(task.createdBy, "task.createdBy");
  if (!["active", "finished", "interrupted", "cancelled"].includes(task.state)) {
    throw new ContractErrorException("INVALID_ARGUMENT", "task.state is invalid");
  }
  if (task.name !== undefined && (typeof task.name !== "string" || task.name.length > 200)) {
    throw new ContractErrorException("INVALID_ARGUMENT", "task.name must be a short string");
  }
  if (typeof task.pages !== "object" || task.pages === null || Array.isArray(task.pages)) {
    throw new ContractErrorException("INVALID_ARGUMENT", "task.pages must be an object");
  }
  for (const [label, binding] of Object.entries(task.pages)) {
    if (label !== binding.label) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Task page label key does not match binding");
    }
    validateTaskPageBinding(binding);
  }
}

function validateTaskPageBinding(binding: TaskPageBinding): void {
  assertNonEmpty(binding.label, "task.pages.label");
  assertNonEmpty(binding.pageId, "task.pages.pageId");
  if (typeof binding.adopted !== "boolean" || typeof binding.keepOnFinish !== "boolean") {
    throw new ContractErrorException("INVALID_ARGUMENT", "Task page flags must be boolean");
  }
}

export function transitionTask(task: Task, next: TaskState): Task {
  validateTask(task);
  if (task.state === "finished" || task.state === "cancelled") {
    throw new ContractErrorException("INVALID_ARGUMENT", "Terminal Task cannot transition");
  }
  if (task.state === "active" && !["finished", "interrupted", "cancelled"].includes(next)) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Active Task transition is invalid");
  }
  if (task.state === "interrupted" && !["active", "finished", "cancelled"].includes(next)) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Interrupted Task transition is invalid");
  }
  return { ...task, state: next };
}

export function bindTaskPage(
  task: Task,
  label: string,
  pageId: string,
  keepOnFinish = false
): Task {
  validateTask(task);
  assertNonEmpty(label, "label");
  assertNonEmpty(pageId, "pageId");
  const current = task.pages[label];
  if (current && current.pageId !== pageId) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Task label " + label + " is already bound");
  }
  if (current) {
    return { ...task, pages: { ...task.pages, [label]: { ...current, keepOnFinish } } };
  }
  const duplicateLabel = Object.values(task.pages).find((binding) => binding.pageId === pageId);
  if (duplicateLabel) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Page " + pageId + " is already labeled");
  }
  const binding: TaskPageBinding = {
    label,
    pageId,
    adopted: false,
    keepOnFinish
  };
  return {
    ...task,
    pages: {
      ...task.pages,
      [label]: binding
    }
  };
}

export function adoptTaskPage(task: Task, label: string): Task {
  return updateTaskPageBinding(task, label, { adopted: true });
}

export function releaseTaskPage(task: Task, label: string): Task {
  return updateTaskPageBinding(task, label, { adopted: false });
}

export function setTaskPageKeepRule(task: Task, label: string, keepOnFinish: boolean): Task {
  return updateTaskPageBinding(task, label, { keepOnFinish });
}

function updateTaskPageBinding(
  task: Task,
  label: string,
  update: Partial<Pick<TaskPageBinding, "adopted" | "keepOnFinish">>
): Task {
  validateTask(task);
  const binding = task.pages[label];
  if (!binding) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Task label " + label + " does not exist");
  }
  return {
    ...task,
    pages: {
      ...task.pages,
      [label]: { ...binding, ...update }
    }
  };
}

export function finishTask(task: Task): Task {
  return transitionTask(task, "finished");
}

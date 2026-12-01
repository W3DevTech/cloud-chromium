import {
  ContractErrorException,
  transitionTask,
  validateTask,
  type Task
} from "@cloud-chrome/contracts";

export interface TaskFileAdapter {
  read(path: string): Promise<string | undefined>;
  write(path: string, contents: string): Promise<void>;
}

export class BunTaskFileAdapter implements TaskFileAdapter {
  async read(path: string): Promise<string | undefined> {
    const bun = getBun();
    try {
      return await bun.file(path).text();
    } catch (error) {
      if (isNotFound(error)) {
        return undefined;
      }
      throw error;
    }
  }

  async write(path: string, contents: string): Promise<void> {
    await getBun().write(path, contents);
  }
}

export class JsonTaskStore {
  private operationTail: Promise<void> = Promise.resolve();

  constructor(
    private readonly path: string,
    private readonly adapter: TaskFileAdapter = new BunTaskFileAdapter()
  ) {}

  get(spaceId: string, taskId: string): Promise<Task | undefined> {
    return this.enqueue(async () => {
      const state = await this.readState();
      const task = state.tasks.find((candidate) => (
        candidate.spaceId === spaceId && candidate.id === taskId
      ));
      return task === undefined ? undefined : cloneTask(task);
    });
  }

  list(spaceId: string): Promise<Task[]> {
    return this.enqueue(async () => {
      const state = await this.readState();
      return state.tasks
        .filter((task) => task.spaceId === spaceId)
        .map(cloneTask);
    });
  }

  save(task: Task): Promise<void> {
    return this.enqueue(async () => {
      validateTask(task);
      const state = await this.readState();
      const tasks = state.tasks.filter((candidate) => (
        candidate.spaceId !== task.spaceId || candidate.id !== task.id
      ));
      tasks.push(cloneTask(task));
      tasks.sort(compareTasks);
      await this.writeState({ version: 1, tasks });
    });
  }

  interruptForRestart(spaceId: string): Promise<Task[]> {
    return this.enqueue(async () => {
      const state = await this.readState();
      const interrupted: Task[] = [];
      const tasks = state.tasks.map((task) => {
        if (task.spaceId !== spaceId || task.state !== "active") {
          return task;
        }
        const updated = transitionTask(task, "interrupted");
        interrupted.push(cloneTask(updated));
        return updated;
      });
      if (interrupted.length > 0) {
        await this.writeState({ version: 1, tasks: tasks.map(cloneTask).sort(compareTasks) });
      }
      return interrupted;
    });
  }

  private async readState(): Promise<TaskFileState> {
    const raw = await this.adapter.read(this.path);
    if (raw === undefined || raw.trim().length === 0) {
      return { version: 1, tasks: [] };
    }
    let parsed: unknown;
    try {
      parsed = JSON.parse(raw);
    } catch {
      throw new ContractErrorException("INVALID_ARGUMENT", "Task store JSON is invalid");
    }
    if (!isTaskFileState(parsed)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Task store schema is invalid");
    }
    for (const task of parsed.tasks) {
      validateTask(task);
    }
    return {
      version: 1,
      tasks: parsed.tasks.map(cloneTask)
    };
  }

  private writeState(state: TaskFileState): Promise<void> {
    return this.adapter.write(this.path, JSON.stringify(state, null, 2) + "\n");
  }

  private enqueue<T>(operation: () => Promise<T>): Promise<T> {
    const result = this.operationTail.then(operation);
    this.operationTail = result.then(() => undefined, () => undefined);
    return result;
  }
}

interface TaskFileState {
  version: 1;
  tasks: Task[];
}

function isTaskFileState(value: unknown): value is TaskFileState {
  if (typeof value !== "object" || value === null) {
    return false;
  }
  const candidate = value as { version?: unknown; tasks?: unknown };
  return candidate.version === 1 && Array.isArray(candidate.tasks);
}

function cloneTask(task: Task): Task {
  return {
    ...task,
    pages: Object.fromEntries(
      Object.entries(task.pages).map(([label, binding]) => [label, { ...binding }])
    )
  };
}

function compareTasks(left: Task, right: Task): number {
  return (left.spaceId + "\u0000" + left.id).localeCompare(right.spaceId + "\u0000" + right.id);
}

interface BunFile {
  text(): Promise<string>;
}

interface BunRuntime {
  file(path: string): BunFile;
  write(path: string, contents: string): Promise<number>;
}

function getBun(): BunRuntime {
  const runtime = (globalThis as { Bun?: BunRuntime }).Bun;
  if (runtime === undefined) {
    throw new Error("bun_runtime_required");
  }
  return runtime;
}

function isNotFound(error: unknown): boolean {
  return typeof error === "object" && error !== null && "code" in error && error.code === "ENOENT";
}

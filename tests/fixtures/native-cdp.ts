export async function waitFor<T>(condition: () => Promise<T>, description: string,
                          timeoutMs = 20_000): Promise<T> {
  const deadline = Date.now() + timeoutMs;
  do {
    const result = await condition();
    if (result) return result;
    await Bun.sleep(75);
  } while (Date.now() < deadline);
  throw new Error(`Timed out: ${description}`);
}

export async function withTimeout<T>(promise: Promise<T>, timeoutMs: number, description: string): Promise<T> {
  let timer: ReturnType<typeof setTimeout> | undefined;
  try {
    return await Promise.race([
      promise,
      new Promise<never>((_, reject) => {
        timer = setTimeout(() => reject(new Error(`Timed out: ${description}`)), timeoutMs);
      }),
    ]);
  } finally {
    if (timer !== undefined) clearTimeout(timer);
  }
}

export interface CdpConnection {
  socket: WebSocket;
  call(method: string, params?: object): Promise<Record<string, any>>;
  onEvent(callback: (method: string, params: Record<string, any>) => void): void;
}

export class CdpProtocolError extends Error {
  constructor(readonly method: string, readonly code: number | undefined) {
    super(`CDP protocol error for ${method} (${code ?? "unknown"})`);
  }
}

export async function connectCdp(url: string): Promise<CdpConnection> {
  const socket = new WebSocket(url);
  let nextId = 0;
  const pending = new Map<number, {
    method: string;
    resolve(value: Record<string, any>): void;
    reject(error: Error): void;
  }>();
  const listeners: Array<(method: string, params: Record<string, any>) => void> = [];
  socket.addEventListener("message", (event) => {
    const message = JSON.parse(event.data as string) as Record<string, any>;
    if (typeof message.id === "number") {
      const completion = pending.get(message.id);
      if (message.error) {
        completion?.reject(new CdpProtocolError(
          completion.method,
          typeof (message.error as Record<string, unknown>).code === "number"
            ? (message.error as Record<string, number>).code
            : undefined,
        ));
      } else {
        completion?.resolve(message.result ?? {});
      }
    } else if (typeof message.method === "string") {
      for (const listener of listeners) listener(message.method, message.params ?? {});
    }
  });
  const rejectPending = () => {
    for (const completion of pending.values()) {
      completion.reject(new Error("CDP socket closed"));
    }
    pending.clear();
  };
  socket.addEventListener("close", rejectPending);
  socket.addEventListener("error", rejectPending);
  await waitFor(async () => socket.readyState === WebSocket.OPEN, "CDP socket");
  return {
    socket,
    call(method, params = {}) {
      const id = ++nextId;
      const completion = Promise.withResolvers<Record<string, any>>();
      const timer = setTimeout(() => {
        pending.delete(id);
        completion.reject(new Error(`CDP timeout for ${method}`));
      }, 12_000);
      pending.set(id, { method, resolve: completion.resolve, reject: completion.reject });
      try {
        socket.send(JSON.stringify({ id, method, params }));
      } catch {
        clearTimeout(timer);
        pending.delete(id);
        completion.reject(new Error("CDP socket send failed"));
      }
      return completion.promise.finally(() => {
        clearTimeout(timer);
        pending.delete(id);
      });
    },
    onEvent(callback) { listeners.push(callback); },
  };
}

/**
 * Tracks whether anyone is using this worker, so a launcher-managed sandbox
 * can be stopped after an idle window. Requests touch it; long-lived viewers
 * and streams hold it until they close.
 */
export class WorkerActivity {
  private lastTouchMs: number;
  private holds = 0;

  constructor(private readonly now: () => number = Date.now) {
    this.lastTouchMs = now();
  }

  touch(): void {
    this.lastTouchMs = this.now();
  }

  /** Mark a connection as active until the returned release is called. */
  hold(): () => void {
    this.holds += 1;
    this.touch();
    let released = false;
    return () => {
      if (!released) {
        released = true;
        this.holds -= 1;
        this.touch();
      }
    };
  }

  idleForMs(): number {
    return this.holds > 0 ? 0 : Math.max(0, this.now() - this.lastTouchMs);
  }
}

/** Release `release` once the response body is finished or abandoned. */
export function holdUntilBodyEnds(response: Response, release: () => void): Response {
  if (response.body === null) {
    release();
    return response;
  }
  const reader = response.body.getReader();
  const body = new ReadableStream<Uint8Array>({
    async pull(controller) {
      try {
        const chunk = await reader.read();
        if (chunk.done) {
          release();
          controller.close();
        } else {
          controller.enqueue(chunk.value);
        }
      } catch (error) {
        release();
        controller.error(error);
      }
    },
    async cancel(reason) {
      release();
      await reader.cancel(reason);
    }
  });
  return new Response(body, { status: response.status, statusText: response.statusText, headers: response.headers });
}

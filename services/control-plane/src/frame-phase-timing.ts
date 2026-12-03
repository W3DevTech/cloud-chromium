export type FramePhaseEvent = Record<string, string | number>;

export function framePhaseTimingEnabled(): boolean {
  return Bun.env.CLOUD_CHROME_TEST_FRAME_PHASE_TIMING === "1";
}

/** Record opt-in, content-free stream timing metadata for acceptance diagnostics. */
export function recordFramePhaseEvent(event: FramePhaseEvent): void {
  if (!framePhaseTimingEnabled()) return;
  const global = globalThis as typeof globalThis & {
    __cloudChromeTestFramePhaseEvents?: FramePhaseEvent[];
    __cloudChromeTestFramePhaseSequence?: number;
  };
  const sequence = (global.__cloudChromeTestFramePhaseSequence ?? 0) + 1;
  global.__cloudChromeTestFramePhaseSequence = sequence;
  const record = { ...event, eventSequence: sequence };
  const events = global.__cloudChromeTestFramePhaseEvents ??= [];
  events.push(record);
  if (events.length > 8_192) events.shift();
  console.log(`CLOUD_CHROME_TEST_FRAME_PHASE ${JSON.stringify(record)}`);
}

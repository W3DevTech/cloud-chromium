import {
  ContractErrorException, VIEWER_MAX_INPUT_EVENTS,
  type ViewerInputEvent, type ViewerMouseButton
} from "@cloud-chrome/contracts";

/** Held buttons and keys are let go when no batch arrives for this long. */
export const VIEWER_HELD_INPUT_TIMEOUT_MS = 3_000;

const BUTTON_BITS: Record<ViewerMouseButton, number> = {
  none: 0, left: 1, right: 2, middle: 4, back: 8, forward: 16
};
const CTRL = 2;
const META = 4;
const SHIFT = 8;

export type CdpSend = (method: string, params: Record<string, unknown>) => Promise<unknown>;

export interface ViewerSurface { width: number; height: number }

/** A click or key press that opens a link in a new tab; Chromium reports no opener for it. */
export interface OpenGesture { background: boolean }

export function parseViewerInputEvents(value: unknown): ViewerInputEvent[] {
  if (!Array.isArray(value) || value.length > VIEWER_MAX_INPUT_EVENTS) {
    throw invalid("events must be a list of at most " + VIEWER_MAX_INPUT_EVENTS);
  }
  return value.map(parseEvent);
}

export function hasPointerEvents(events: readonly ViewerInputEvent[]): boolean {
  return events.some((event) => event.type === "mouse" || event.type === "wheel");
}

export function openGesture(event: ViewerInputEvent): OpenGesture | undefined {
  if (event.type === "mouse" && event.action !== "move") {
    const modifiers = event.modifiers ?? 0;
    if (event.button === "middle" || (event.button === "left" && (modifiers & (CTRL | META)) !== 0)) {
      return { background: (modifiers & SHIFT) === 0 };
    }
  }
  if (event.type === "key" && event.action === "down" && event.key === "Enter" &&
      ((event.modifiers ?? 0) & (CTRL | META)) !== 0) {
    return { background: ((event.modifiers ?? 0) & SHIFT) === 0 };
  }
  return undefined;
}

type KeyEvent = Extract<ViewerInputEvent, { type: "key" }>;

/**
 * One page's input: the order of batches and what is held down. Calls are
 * serialized with `run`, so a release never lands in the middle of a batch.
 */
export class ViewerPageInput {
  lastSeq = -1;
  /** Lease epoch of the person whose input is held. */
  epoch: number | undefined;
  private tail: Promise<unknown> = Promise.resolve();
  private readonly keys = new Map<string, KeyEvent>();
  private buttons = 0;
  private point = { x: 0, y: 0 };
  private timer: ReturnType<typeof setTimeout> | undefined;

  get holding(): boolean {
    return this.buttons !== 0 || this.keys.size > 0;
  }

  run<T>(operation: () => Promise<T>): Promise<T> {
    const result = this.tail.then(operation, operation);
    this.tail = result.catch(() => undefined);
    return result;
  }

  /**
   * Sends one batch in order. Events are queued on the DevTools session without
   * waiting for each other; committed text waits, as it takes another path into
   * the page. Stops when `interrupted` settles (a dialog blocks the page).
   */
  async dispatch(
    events: readonly ViewerInputEvent[], surface: ViewerSurface, send: CdpSend,
    interrupted: Promise<void>, fence: () => void
  ): Promise<void> {
    let blocked = false;
    void interrupted.then(() => { blocked = true; });
    let pending: Promise<unknown>[] = [];
    const flush = async () => {
      const sent = Promise.all(pending);
      pending = [];
      // A blocked page answers only after the dialog closes; do not wait for it.
      sent.catch(() => undefined);
      await Promise.race([sent, interrupted]);
    };
    const queue = (method: string, params: Record<string, unknown>) => {
      const reply = send(method, params);
      reply.catch(() => undefined);
      pending.push(reply);
    };
    for (const event of events) {
      if (blocked) return;
      fence();
      switch (event.type) {
        case "mouse": {
          const button = event.button ?? "none";
          this.point = { x: event.x * surface.width, y: event.y * surface.height };
          this.buttons = event.action === "down"
            ? (event.buttons ?? this.buttons) | BUTTON_BITS[button]
            : event.action === "up"
              ? (event.buttons ?? this.buttons) & ~BUTTON_BITS[button]
              : (event.buttons ?? this.buttons);
          queue("Input.dispatchMouseEvent", {
            type: event.action === "move" ? "mouseMoved" : event.action === "down" ? "mousePressed" : "mouseReleased",
            ...this.point, button, buttons: this.buttons,
            clickCount: event.clickCount ?? (event.action === "move" ? 0 : 1),
            modifiers: event.modifiers ?? 0
          });
          break;
        }
        case "wheel":
          this.point = { x: event.x * surface.width, y: event.y * surface.height };
          queue("Input.dispatchMouseEvent", {
            type: "mouseWheel", ...this.point, deltaX: event.deltaX, deltaY: event.deltaY,
            buttons: this.buttons, modifiers: event.modifiers ?? 0
          });
          break;
        case "key":
          if (event.action === "down") this.keys.set(event.code || event.key, event);
          else this.keys.delete(event.code || event.key);
          queue("Input.dispatchKeyEvent", keyParams(event));
          break;
        case "text":
          await flush();
          if (blocked) return;
          fence();
          queue("Input.insertText", { text: event.text });
          await flush();
          break;
        case "release":
          for (const [method, params] of this.releaseCommands()) queue(method, params);
          break;
      }
    }
    await flush();
  }

  /** Let go of everything held. Safe at any time: it only ends presses this input started. */
  async release(send: CdpSend): Promise<void> {
    this.disarm();
    await Promise.allSettled(this.releaseCommands().map(([method, params]) => send(method, params)));
  }

  /** Restart the release timer while something is held. */
  arm(onTimeout: () => void): void {
    this.disarm();
    if (this.holding) {
      this.timer = setTimeout(onTimeout, VIEWER_HELD_INPUT_TIMEOUT_MS);
    }
  }

  disarm(): void {
    clearTimeout(this.timer);
    this.timer = undefined;
  }

  private releaseCommands(): Array<[string, Record<string, unknown>]> {
    const commands: Array<[string, Record<string, unknown>]> = [];
    for (const [button, bit] of Object.entries(BUTTON_BITS)) {
      if ((this.buttons & bit) !== 0) {
        this.buttons &= ~bit;
        commands.push(["Input.dispatchMouseEvent", {
          type: "mouseReleased", ...this.point, button, buttons: this.buttons, clickCount: 1
        }]);
      }
    }
    for (const event of [...this.keys.values()].reverse()) {
      commands.push(["Input.dispatchKeyEvent",
        keyParams({ ...event, action: "up", modifiers: 0, text: undefined, commands: undefined })]);
    }
    this.keys.clear();
    return commands;
  }
}

function keyParams(event: KeyEvent): Record<string, unknown> {
  const down = event.action === "down";
  return {
    type: !down ? "keyUp" : event.text ? "keyDown" : "rawKeyDown",
    key: event.key,
    code: event.code,
    windowsVirtualKeyCode: event.windowsVirtualKeyCode,
    nativeVirtualKeyCode: event.windowsVirtualKeyCode,
    location: event.location ?? 0,
    isKeypad: event.location === 3,
    modifiers: event.modifiers ?? 0,
    ...(down && event.text ? { text: event.text, unmodifiedText: event.text } : {}),
    ...(down && event.commands?.length ? { commands: event.commands } : {})
  };
}

function parseEvent(value: unknown): ViewerInputEvent {
  if (typeof value !== "object" || value === null || Array.isArray(value)) {
    throw invalid("Each input event must be an object");
  }
  const event = value as Record<string, unknown>;
  switch (event.type) {
    case "mouse": {
      if (event.action !== "move" && event.action !== "down" && event.action !== "up") {
        throw invalid("mouse action must be move, down or up");
      }
      const button = event.button ?? "none";
      if (typeof button !== "string" || !Object.hasOwn(BUTTON_BITS, button) ||
          (event.action !== "move" && button === "none")) {
        throw invalid("mouse button is invalid");
      }
      return {
        type: "mouse", action: event.action, button: button as ViewerMouseButton,
        x: fraction(event.x, "x"), y: fraction(event.y, "y"),
        ...optionalInteger(event, "buttons", 31),
        ...optionalInteger(event, "clickCount", 3),
        ...optionalInteger(event, "modifiers", 15)
      };
    }
    case "wheel":
      return {
        type: "wheel", x: fraction(event.x, "x"), y: fraction(event.y, "y"),
        deltaX: delta(event.deltaX, "deltaX"), deltaY: delta(event.deltaY, "deltaY"),
        ...optionalInteger(event, "modifiers", 15)
      };
    case "key": {
      if (event.action !== "down" && event.action !== "up") {
        throw invalid("key action must be down or up");
      }
      const commands = event.commands;
      if (commands !== undefined && (!Array.isArray(commands) || commands.length > 8 ||
          commands.some((name) => typeof name !== "string" || !/^[A-Za-z]{1,64}$/.test(name)))) {
        throw invalid("key commands are invalid");
      }
      const virtualKey = event.windowsVirtualKeyCode;
      if (typeof virtualKey !== "number" || !Number.isInteger(virtualKey) || virtualKey < 0 || virtualKey > 255) {
        throw invalid("windowsVirtualKeyCode is invalid");
      }
      return {
        type: "key", action: event.action, key: shortString(event.key, "key", 32),
        code: shortString(event.code, "code", 32), windowsVirtualKeyCode: virtualKey,
        ...optionalInteger(event, "location", 3),
        ...optionalInteger(event, "modifiers", 15),
        ...(event.text === undefined ? {} : { text: shortString(event.text, "text", 16) }),
        ...(commands === undefined ? {} : { commands: commands as string[] })
      };
    }
    case "text":
      return { type: "text", text: shortString(event.text, "text", 4096, 1) };
    case "release":
      return { type: "release" };
    default:
      throw invalid("Unsupported input event type");
  }
}

function fraction(value: unknown, field: string): number {
  if (typeof value !== "number" || !(value >= 0 && value < 1)) {
    throw invalid(field + " is outside the viewer surface");
  }
  return value;
}

function delta(value: unknown, field: string): number {
  if (typeof value !== "number" || !Number.isFinite(value) || Math.abs(value) > 10_000) {
    throw invalid(field + " is outside the viewer wheel limit");
  }
  return value;
}

function optionalInteger<K extends string>(
  event: Record<string, unknown>, field: K, max: number
): { [key in K]?: number } {
  const value = event[field];
  if (value === undefined) return {};
  if (typeof value !== "number" || !Number.isInteger(value) || value < 0 || value > max) {
    throw invalid(field + " is invalid");
  }
  return { [field]: value } as { [key in K]?: number };
}

function shortString(value: unknown, field: string, max: number, min = 0): string {
  if (typeof value !== "string" || value.length < min || value.length > max) {
    throw invalid(field + " is invalid");
  }
  return value;
}

function invalid(message: string): ContractErrorException {
  return new ContractErrorException("INVALID_ARGUMENT", message);
}

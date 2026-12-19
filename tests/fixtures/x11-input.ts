import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";

/** Compile the small XTest driver inside the acceptance scratch directory. */
export function compileX11InputDriver(source: string, output: string): void {
  assert.equal(process.platform, "linux", "X11 native input is Linux-only");
  const result = spawnSync("cc", ["-O2", source, "-o", output, "-lXtst", "-lX11"], {
    encoding: "utf8",
  });
  assert.equal(result.status, 0, "Could not compile the isolated XTest input driver");
}

export function x11Click(driver: string, x: number, y: number, text?: string): void {
  assert(Number.isSafeInteger(x) && Number.isSafeInteger(y) && x >= 0 && y >= 0,
    "XTest click coordinate is invalid");
  const result = spawnSync(driver, ["click", String(x), String(y), ...(text === undefined ? [] : [text])], {
    encoding: "utf8",
    env: process.env,
  });
  assert.equal(result.status, 0, "XTest could not deliver native input to the isolated X display");
}

export function x11Hotkey(driver: string, shortcut: "ctrl+t" | "ctrl+l" | "ctrl+w" | "ctrl+shift+."): void {
  const result = spawnSync(driver, ["hotkey", shortcut], { encoding: "utf8", env: process.env });
  assert.equal(result.status, 0, "XTest could not deliver a native browser shortcut");
}

export function x11Drag(driver: string, x: number, y: number, endX: number, endY: number): void {
  for (const coordinate of [x, y, endX, endY]) {
    assert(Number.isSafeInteger(coordinate) && coordinate >= 0, "XTest drag coordinate is invalid");
  }
  const result = spawnSync(driver, ["drag", String(x), String(y), String(endX), String(endY)], {
    encoding: "utf8", env: process.env,
  });
  assert.equal(result.status, 0, "XTest could not deliver a physical pointer drag");
}

export function x11Type(driver: string, text: string): void {
  assert(/^[a-zA-Z0-9 ._:/?&=-]+$/.test(text), "XTest URL/text contains unsupported characters");
  const result = spawnSync(driver, ["type", text], { encoding: "utf8", env: process.env });
  assert.equal(result.status, 0, "XTest could not type into the native browser UI");
}

export function x11Press(driver: string, key: "enter" | "escape"): void {
  const result = spawnSync(driver, ["press", key], { encoding: "utf8", env: process.env });
  assert.equal(result.status, 0, "XTest could not deliver a native key press");
}

export function x11FocusedWindow(driver: string): string {
  const result = spawnSync(driver, ["focus"], { encoding: "utf8", env: process.env });
  assert.equal(result.status, 0, "Could not read X11 focus from the isolated display");
  const window = result.stdout.trim();
  assert(/^\d+$/.test(window), "X11 focus result is malformed");
  return window;
}

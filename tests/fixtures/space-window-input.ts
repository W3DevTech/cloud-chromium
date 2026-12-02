import assert from "node:assert/strict";
import { join } from "node:path";
import { macosBrowserInput } from "./macos-input";
import {
  compileX11InputDriver, x11Click, x11FocusedWindow, x11Hotkey, x11Press, x11Type,
} from "./x11-input";

export function spaceWindowInput(scratch: string, browserPid: number) {
  if (process.platform === "darwin") return macosBrowserInput(scratch, browserPid);
  assert.equal(process.platform, "linux");
  const executable = join(scratch, "x11-input-driver");
  compileX11InputDriver(join(import.meta.dir, "x11-input-driver.c"), executable);
  return {
    focusedWindow: () => x11FocusedWindow(executable),
    click: (x: number, y: number) => x11Click(executable, x, y),
    address: () => x11Hotkey(executable, "ctrl+l"),
    enter: () => x11Press(executable, "enter"),
    newTab: () => x11Hotkey(executable, "ctrl+t"),
    type: (text: string) => x11Type(executable, text),
  };
}
export type SpaceWindowInput = ReturnType<typeof spaceWindowInput>;

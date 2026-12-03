import assert from "node:assert/strict";
import { join } from "node:path";
import { macosBrowserInput } from "./macos-input";
import {
  compileX11InputDriver, x11Click, x11Drag, x11FocusedWindow, x11Hotkey, x11Press, x11Type,
} from "./x11-input";

export function spaceWindowInput(scratch: string, browserPid: number) {
  if (process.platform === "darwin") return macosBrowserInput(scratch, browserPid);
  assert.equal(process.platform, "linux");
  const executable = join(scratch, "x11-input-driver");
  compileX11InputDriver(join(import.meta.dir, "x11-input-driver.c"), executable);
  function center(...names: string[]) {
    const result = Bun.spawnSync(["python3", join(import.meta.dir, "x11-button-center.py"),
      String(browserPid), ...names], { stderr: "inherit", timeout: 10_000 });
    assert.equal(result.exitCode, 0, "Could not read the active browser's AT-SPI controls");
    const coordinates = result.stdout.toString().trim();
    if (!coordinates) return undefined;
    const [x, y] = coordinates.split(" ").map(Number);
    assert(Number.isSafeInteger(x) && Number.isSafeInteger(y), "Invalid X11 button bounds");
    return { x, y };
  }
  function dialogState(sourceTitle: string) {
    const result = Bun.spawnSync(["python3", join(import.meta.dir, "x11-dialog-state.py"),
      String(browserPid), sourceTitle], { stderr: "inherit", timeout: 10_000 });
    assert.equal(result.exitCode, 0, "Could not inspect the native cross-Space dialog through AT-SPI");
    return JSON.parse(result.stdout.toString()) as {
      promptVisible: boolean; cancelVisible: boolean; yesVisible: boolean; visited: number;
      cancelCenter?: { x: number; y: number } | null;
      yesCenter?: { x: number; y: number } | null;
    };
  }
  return {
    buttonCenter: center,
    tabCenter: (name: string) => center("--tab", name),
    dialogState,
    dialogButtonCenter(sourceTitle: string, label: "Cancel" | "Yes") {
      const state = dialogState(sourceTitle);
      return state.promptVisible && state[label === "Cancel" ? "cancelVisible" : "yesVisible"]
        ? state[label === "Cancel" ? "cancelCenter" : "yesCenter"] ?? undefined
        : undefined;
    },
    drag: (x: number, y: number, endX: number, endY: number) => x11Drag(executable, x, y, endX, endY),
    focusedWindow: () => x11FocusedWindow(executable),
    click: (x: number, y: number) => x11Click(executable, x, y),
    address: () => x11Hotkey(executable, "ctrl+l"),
    escape: () => x11Press(executable, "escape"),
    enter: () => x11Press(executable, "enter"),
    newTab: () => x11Hotkey(executable, "ctrl+t"),
    closeTab: () => x11Hotkey(executable, "ctrl+w"),
    type: (text: string) => x11Type(executable, text),
  };
}
export type SpaceWindowInput = ReturnType<typeof spaceWindowInput>;

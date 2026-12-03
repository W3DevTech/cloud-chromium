import assert from "node:assert/strict";
import { join } from "node:path";
import { type CdpConnection, waitFor } from "./native-cdp";
import { macosBrowserInput } from "./macos-input";
import {
  compileX11InputDriver, x11Click, x11Drag, x11FocusedWindow, x11Hotkey, x11Press, x11Type,
} from "./x11-input";

export function spaceWindowInput(scratch: string, browserPid: number) {
  if (process.platform === "darwin") {
    const input = macosBrowserInput(scratch, browserPid);
    return {
      ...input,
      async answerBeforeUnload(decision: "confirm" | "dismiss") {
        const labels = decision === "confirm" ? ["Leave", "Leave site", "Leave page"] : ["Cancel", "Stay", "Stay on page"];
        const button = await waitFor(async () => input.buttonCenter(...labels), "visible native beforeunload choice");
        assert(button);
        const startedAt = Date.now();
        input.click(button.x, button.y);
        return startedAt;
      },
    };
  }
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
    answerBeforeUnload(decision: "confirm" | "dismiss") {
      const startedAt = Date.now();
      x11Press(executable, decision === "confirm" ? "enter" : "escape");
      return startedAt;
    },
    enter: () => x11Press(executable, "enter"),
    newTab: () => x11Hotkey(executable, "ctrl+t"),
    closeTab: () => x11Hotkey(executable, "ctrl+w"),
    type: (text: string) => x11Type(executable, text),
  };
}
export type SpaceWindowInput = ReturnType<typeof spaceWindowInput>;

export async function activateBeforeUnloadFixture(
  cdp: CdpConnection, input: SpaceWindowInput, label: string,
): Promise<void> {
  const armed = await cdp.call("Runtime.evaluate", { expression: `(() => {
    const button = [...document.querySelectorAll("button")].find(node => node.textContent === ${JSON.stringify(label)});
    if (!button) return false;
    window.__sourceActivationReceived = false;
    button.addEventListener("click", event => {
      if (event.isTrusted && navigator.userActivation.hasBeenActive) window.__sourceActivationReceived = true;
    }, {once: true});
    return true;
  })()` });
  assert.equal(armed.result.value, true, "Missing source activation fixture button");
  await waitFor(async () => {
    const received = await cdp.call("Runtime.evaluate", { expression: "window.__sourceActivationReceived === true" });
    if (received.result.value === true) return true;
    const center = input.buttonCenter(label);
    if (center) input.click(center.x, center.y);
    return false;
  }, "trusted physical click delivered to the named source button");
}

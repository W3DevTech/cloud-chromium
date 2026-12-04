import assert from "node:assert/strict";
import { mkdir, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

export async function promptForMacDownloads(profile: string, defaultDirectory: string) {
  const target = join(profile, "Default");
  await mkdir(target, { recursive: true });
  await mkdir(defaultDirectory, { recursive: true });
  await writeFile(join(target, "Preferences"), JSON.stringify({
    download: { prompt_for_download: true, default_directory: defaultDirectory },
  }), { flag: "wx", mode: 0o600 });
}

/** Cancel the visible Save panel, then verify the fixture file is still unsaved. */
export async function cancelMacSavePanel(
  input: ReturnType<typeof macosBrowserInput>, defaultDirectory: string, selectedDirectory: string,
) {
  input.cancelFilePicker();
  const deadline = Date.now() + 10_000;
  while (true) {
    const state = input.pickerState(selectedDirectory);
    if (state.browserFrontmost && state.sheets === 0) break;
    assert(Date.now() < deadline, "Native Save panel did not close on cancellation");
    await Bun.sleep(100);
  }
  for (const directory of [defaultDirectory, selectedDirectory]) {
    assert.equal(await Bun.file(join(directory, "fixture.bin")).exists(), false,
      "Canceling the native Save panel wrote the fixture file");
  }
}

export function macosBrowserInput(scratch: string, browserPid: number) {
  assert(process.platform === "darwin" && process.env.GITHUB_ACTIONS === "true",
    "Quartz input requires an isolated hosted Mac");
  const executable = join(scratch, "mac-input");
  const source = fileURLToPath(new URL("./macos-native-input.swift", import.meta.url));
  const compiled = Bun.spawnSync(["xcrun", "swiftc", source, "-o", executable], {
    stderr: "inherit", timeout: 180_000, killSignal: "SIGKILL",
  });
  assert.equal(compiled.exitCode, 0, "Quartz test helper failed to compile");
  function run(action: string, ...args: string[]) {
    const result = Bun.spawnSync([executable, String(browserPid), action, ...args], {
      stderr: "inherit", timeout: 20_000, killSignal: "SIGKILL",
    });
    assert.equal(result.exitCode, 0, "Quartz browser input failed: " + action);
    return result.stdout.toString().trim();
  }
  function centerOf(action: string, names: string[]) {
    const center = run(action, ...names);
    if (!center) return undefined;
    const coords = center.split(" ").map(Number);
    assert(coords.length === 2 && coords.every(Number.isSafeInteger), "Invalid Mac accessibility bounds");
    return { x: coords[0], y: coords[1] };
  }
  return {
    buttonCenter(...names: string[]) { return centerOf("button-center", names); },
    pressSpace() { run("space"); },
    focusButton(...names: string[]) { return run("focus-button", ...names); },
    fieldCenter(name: string) { return centerOf("field-center", [name]); },
    tabCenter(name: string) { return centerOf("tab-center", [name]); },
    dialogState(sourceTitle: string) {
      return JSON.parse(run("dialog-state", sourceTitle)) as {
        promptVisible: boolean;
        cancelVisible: boolean;
        yesVisible: boolean;
        visited: number;
        cancelCenter?: { x: number; y: number };
        yesCenter?: { x: number; y: number };
      };
    },
    dialogButtonCenter(sourceTitle: string, label: "Cancel" | "Yes") {
      const state = this.dialogState(sourceTitle);
      if (!state.promptVisible) return undefined;
      if (label === "Cancel" && state.cancelVisible) return state.cancelCenter;
      if (label === "Yes" && state.yesVisible) return state.yesCenter;
      return undefined;
    },
    pickerState(expectedPath: string) {
      return JSON.parse(run("picker-state", expectedPath)) as {
        focusedRole: string;
        browserFrontmost: boolean;
        openButtons: number;
        textFields: number;
        sheets: number;
        expectedPathField: boolean;
        visited: number;
      };
    },
    selectFile(path: string) { run("select-file", path); },
    saveInDirectory(path: string) { run("save-in-directory", path); },
    cancelFilePicker() { run("cancel-file-picker"); },
    focusedWindow() {
      const window = run("focus");
      assert(/^[1-9][0-9]*$/.test(window), "Mac browser has no focused window");
      return window;
    },
    click(x: number, y: number) { run("click", String(x), String(y)); },
    drag(x: number, y: number, endX: number, endY: number) {
      run("drag", String(x), String(y), String(endX), String(endY));
    },
    enter() { run("enter"); },
    newTab() { run("new-tab"); },
    closeTab() { run("close-tab"); },
    address() { run("address"); },
    type(text: string) { run("type", text); },
  };
}

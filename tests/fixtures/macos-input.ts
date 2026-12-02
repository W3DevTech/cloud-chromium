import assert from "node:assert/strict";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

export function macosBrowserInput(scratch: string, browserPid: number) {
  assert(process.platform === "darwin" && process.env.GITHUB_ACTIONS === "true",
    "Quartz input requires an isolated hosted Mac");
  const executable = join(scratch, "mac-input");
  const source = fileURLToPath(new URL("./macos-native-input.swift", import.meta.url));
  const compiled = Bun.spawnSync(["xcrun", "swiftc", source, "-o", executable], { stderr: "inherit" });
  assert.equal(compiled.exitCode, 0, "Quartz test helper failed to compile");
  function run(action: string, ...args: string[]) {
    const result = Bun.spawnSync([executable, String(browserPid), action, ...args], { stderr: "inherit" });
    assert.equal(result.exitCode, 0, "Quartz browser input failed: " + action);
    return result.stdout.toString().trim();
  }
  return {
    focusedWindow() {
      const window = run("focus");
      assert(/^[1-9][0-9]*$/.test(window), "Mac browser has no focused window");
      return window;
    },
    click(x: number, y: number) { run("click", String(x), String(y)); },
    enter() { run("enter"); },
    newTab() { run("new-tab"); },
    address() { run("address"); },
    type(text: string) { run("type", text); },
  };
}

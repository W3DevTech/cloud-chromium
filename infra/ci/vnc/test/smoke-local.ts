/**
 * Local smoke of the desktop plumbing with a trivial X client (xmessage) in place
 * of the browser. Exercises: X queries, real PNG screenshots named after step
 * ids, events.jsonl, and the blank-window check against real pixels. It does NOT
 * exercise the fork, Dex, AT-SPI or the tour itself.
 */
import { join } from "node:path";
import { checkWindowUsable, measureBlankness } from "../assertions";
import { EventLog } from "../lib/events";
import { skip, TourRunner, verdict } from "../lib/tour-runner";
import { grabGray, run, screenGeometry, screenshot, windowInfo } from "../lib/x11";

const runDir = process.env.VNC_RUN_DIR!;
const events = new EventLog({ dir: runDir, videoStartMs: Number(process.env.VIDEO_START_MS) });
const tour = new TourRunner({ runDir, events, screenshot });
const xmessage = Bun.spawn(["xmessage", "-geometry", "1000x700+80+60", "smoke window for the usability tour"], { stdout: "ignore", stderr: "ignore" });
// Wait for the window instead of a fixed sleep: it can take a moment under load.
for (let attempt = 0; attempt < 50; attempt += 1) {
  if (run("xdotool", ["search", "--onlyvisible", "--name", "xmessage"]).stdout.trim() !== "") break;
  await Bun.sleep(200);
}
await Bun.sleep(300);
await tour.step({ id: "desktop_ready", action: "query display", expected: "1440x900" }, async () => {
  const screen = screenGeometry();
  return verdict(screen.width === 1440 ? { pass: true, actual: `${screen.width}x${screen.height}` } : { pass: false, reason: "wrong_size", actual: `${screen.width}` });
});
await tour.step({ id: "window_visible_nonblank", action: "find window and sample pixels", expected: "usable window" }, async () => {
  // xmessage does not publish _NET_WM_PID, so find it by name here; the tour itself searches by pid.
  const id = run("xdotool", ["search", "--onlyvisible", "--name", "xmessage"]).stdout.trim().split("\n")[0];
  const info = id ? windowInfo(id) : undefined;
  const windows = info ? [info] : [];
  const largest = windows[0];
  return verdict(checkWindowUsable(windows.length > 0 ? windows : [], largest ? measureBlankness(grabGray(largest)) : undefined));
});
await tour.step({ id: "command_bar_open", action: "n/a", expected: "n/a" }, async () => skip("feature_absent", "smoke run has no command bar"));
xmessage.kill();
console.log(JSON.stringify({ steps: [...tour.results.entries()], runDir: join(runDir) }));
// The two real checks must pass; a failure here means the plumbing is broken, not the tour.
const failed = ["desktop_ready", "window_visible_nonblank"].filter((id) => tour.results.get(id)?.status !== "pass");
if (failed.length > 0) {
  console.error(`smoke: steps did not pass: ${failed.join(", ")}`);
  process.exit(1);
}

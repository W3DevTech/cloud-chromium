import { spawn } from "node:child_process";
import { readFile } from "node:fs/promises";
import { join } from "node:path";
import { createInterface } from "node:readline";
import { fileURLToPath } from "node:url";
import { connectCdp, withTimeout } from "./native-cdp";
import { framePhaseStatistic, type NativeViewerLatencyReport } from "./native-viewer-page";

interface CopyEvent {
  timestamp: number;
  phase: "b" | "e";
  track: string;
  successful: boolean;
}

interface NativeDurations {
  readback: number[];
  jpeg: number[];
}

async function collect(port: number): Promise<void> {
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error("Invalid worker port");
  const origin = "127.0.0.1:" + port;
  const response = await fetch("http://" + origin + "/json/version", { redirect: "error", signal: AbortSignal.timeout(5000) });
  const url = new URL((await response.json()).webSocketDebuggerUrl);
  if (url.protocol !== "ws:" || url.host !== origin || !url.pathname.startsWith("/devtools/browser/")) {
    throw new Error("Worker tracing requires a local browser endpoint");
  }
  const cdp = await connectCdp(url.href);
  const copies: CopyEvent[] = [];
  const jpeg: number[] = [];
  const completed = Promise.withResolvers<boolean>();
  let overflow = false;
  cdp.onEvent((method, params) => {
    if (method === "Tracing.tracingComplete") completed.resolve(params.dataLossOccurred !== true);
    if (method !== "Tracing.dataCollected" || !Array.isArray(params.value)) return;
    for (const event of params.value) {
      if (copies.length + jpeg.length >= 4096) { overflow = true; break; }
      if (event.name === "EncodeBitmapAsJpeg" && event.ph === "X" && Number.isFinite(event.dur) && event.dur >= 0) {
        jpeg.push(event.dur / 1000);
      } else if (event.name === "CopyOutputRequest" && (event.ph === "b" || event.ph === "e") &&
                 Number.isFinite(event.ts) && Number.isInteger(event.pid) && typeof event.id2?.local === "string") {
        copies.push({ timestamp: event.ts, phase: event.ph, track: event.pid + "/" + event.id2.local,
          successful: event.args?.success === true });
      }
    }
  });
  try {
    await cdp.call("Tracing.start", { categories: "-*,devtools,viz", transferMode: "ReportEvents" });
    console.log("ready");
    if (await withTimeout(Bun.stdin.text(), 180_000, "trace stop") !== "stop\n") return;
    await cdp.call("Tracing.end");
    if (!await withTimeout(completed.promise, 15_000, "trace flush") || overflow) throw new Error("Incomplete worker trace");
    const opened = new Map<string, CopyEvent | null>();
    const readback: number[] = [];
    // Chromium can emit unmatched begins in a different process. Match timed
    // endpoints only within the same process-local Perfetto track.
    for (const event of copies.sort((a, b) => a.timestamp - b.timestamp)) {
      if (event.phase === "b") {
        opened.set(event.track, opened.has(event.track) ? null : event);
      } else {
        const begin = opened.get(event.track);
        opened.delete(event.track);
        if (begin && (begin.successful || event.successful)) readback.push((event.timestamp - begin.timestamp) / 1000);
      }
    }
    if (!readback.length || !jpeg.length) throw new Error("No successful worker capture and JPEG timing samples");
    console.log(JSON.stringify({ readback, jpeg } satisfies NativeDurations));
  } finally {
    cdp.socket.close();
  }
}

async function hostedPort(root: string): Promise<number> {
  const scope = await readFile(join(root, "client.env"), "utf8");
  const space = /^CLOUD_CHROME_TEST_SPACE_ID=([A-Za-z0-9_-]+)$/m.exec(scope)?.[1];
  if (!space) throw new Error("Hosted worker fixture has no active primary Space");
  const active = await readFile(join(root, "profiles", "profile-" + space, "DevToolsActivePort"), "utf8");
  return Number(active.split("\n")[0]);
}

export async function withWorkerFrameTrace(
  measure: () => Promise<NativeViewerLatencyReport>, worker: { port: number } | { sshConfig: string; sshTarget: string }
): Promise<NativeViewerLatencyReport> {
  const proc = "port" in worker
    ? spawn(process.execPath, [fileURLToPath(import.meta.url), String(worker.port)], { stdio: ["pipe", "pipe", "inherit"] })
    : spawn("ssh", ["-T", "-F", worker.sshConfig, worker.sshTarget,
        'cd "$HOME/project" && exec bun tests/fixtures/native-worker-frame-trace.ts --fixture-root "$HOME/ci-fixture/native-login"'],
      { stdio: ["pipe", "pipe", "inherit"] });
  const exit = new Promise<number | null>((resolve, reject) => {
    proc.once("error", reject);
    proc.stdin.once("error", reject);
    proc.once("close", resolve);
  });
  // An early launch error must also wake a pending handshake read.
  const reader = createInterface({ input: proc.stdout });
  const lines = reader[Symbol.asyncIterator]();
  try {
    const ready = await withTimeout(Promise.race([lines.next(), exit.then(() => ({ value: undefined }))]),
      20_000, "worker tracing handshake");
    if (ready.value !== "ready") throw new Error("Worker trace did not start");
    const report = await measure();
    proc.stdin.end("stop\n");
    const result = await withTimeout(lines.next(), 20_000, "worker tracing result");
    if (result.done || await withTimeout(exit, 10_000, "worker tracing exit") !== 0 || !report.framePipeline) {
      throw new Error("No complete worker trace for this measurement");
    }
    const samples = JSON.parse(result.value) as NativeDurations;
    for (const values of [samples.readback, samples.jpeg]) {
      if (!Array.isArray(values) || !values.length || values.length > 4096 ||
          !values.every(value => Number.isFinite(value) && value >= 0)) throw new Error("Invalid worker stage durations");
    }
    report.framePipeline.workerNativeStages = {
      vizCopyOutputMs: framePhaseStatistic(samples.readback), jpegEncodeMs: framePhaseStatistic(samples.jpeg),
    };
    return report;
  } finally {
    reader.close();
    proc.stdin.destroy();
    if (proc.exitCode === null) proc.kill();
  }
}

if (import.meta.main) {
  const port = process.argv[2] === "--fixture-root" ? await hostedPort(process.argv[3]!) : Number(process.argv[2]);
  await collect(port);
}

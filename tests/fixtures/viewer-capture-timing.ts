// Prints how long viewer frames take to capture and how large they are.
//   CLOUD_CHROME_TEST_CHROME_BINARY=... bun tests/fixtures/viewer-capture-timing.ts [width height]
import { documentJpegSize } from "../../services/control-plane/src/viewer-frame-scope";
import { html, viewerWorker } from "../../services/control-plane/test/fixtures/viewer-v2";

const width = Number(process.argv[2] ?? 1440);
const height = Number(process.argv[3] ?? 900);
const RUNS = 8;

const world = await viewerWorker(() => html(`<title>timing</title><style>body{font:16px sans-serif;margin:24px}
div{height:40px;margin:4px;background:linear-gradient(90deg,#c33,#36c)}</style>
${Array.from({ length: 40 }, (_, row) => `<p>Row ${row}: ${"the quick brown fox jumps over the lazy dog ".repeat(4)}</p><div></div>`).join("")}`));
try {
  await world.first.goto("/");
  const runtime = world.worker.runtimeManager!.get(world.worker.spaceId) as unknown as {
    pages: Map<string, object>;
    captureTaggedViewerFrame(page: object, kind: "fast" | "sharp"): Promise<Uint8Array | undefined>;
  };
  console.log(`viewport ${width}x${height}, ${RUNS} captures each`);
  for (const [scale, kind] of [[1, "sharp"], [2, "fast"], [2, "sharp"]] as const) {
    await world.first.viewer("page.viewer_resize", { width, height, deviceScaleFactor: scale });
    await Bun.sleep(500);
    const times: number[] = [];
    let frame: Uint8Array | undefined;
    for (let run = 0; run < RUNS; run += 1) {
      const started = performance.now();
      const captured = await runtime.captureTaggedViewerFrame(runtime.pages.get(world.first.pageId)!, kind);
      if (captured === undefined) continue;
      times.push(performance.now() - started);
      frame = captured;
    }
    times.sort((a, b) => a - b);
    const size = frame === undefined ? undefined : documentJpegSize(frame.subarray(12));
    console.log(`scale ${scale} ${kind.padEnd(5)} ${size?.width}x${size?.height}` +
      `  median ${times[Math.floor(times.length / 2)]?.toFixed(0)} ms  worst ${times.at(-1)?.toFixed(0)} ms` +
      `  ${frame === undefined ? 0 : frame.byteLength - 12} bytes  (${times.length}/${RUNS} captured)`);
  }
} finally {
  await world.stop();
}

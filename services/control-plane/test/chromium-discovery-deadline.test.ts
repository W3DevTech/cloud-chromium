import { expect, test } from "bun:test";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { ChromiumRuntime } from "../src/chromium-runtime";

test.skipIf(!["darwin", "linux"].includes(process.platform))(
  "browser discovery observes its deadline when the listener accepts without replying",
  async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chromium-discovery-"));
    const executablePath = join(directory, "sleeping-browser");
    let requested = false;
    const server = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      fetch(request) {
        requested = new URL(request.url).pathname === "/json/version";
        return new Promise<Response>((resolve) => {
          request.signal.addEventListener("abort", () => resolve(new Response()), { once: true });
        });
      }
    });
    try {
      await writeFile(executablePath, "#!/bin/sh\nexec sleep 30\n", { mode: 0o700 });
      const start = performance.now();
      await expect(ChromiumRuntime.launch({
        executablePath, userDataDir: join(directory, "profile"), cdpPort: server.port!,
        headless: true, noSandbox: false, viewportWidth: 800, viewportHeight: 600, startupTimeoutMs: 1200
      })).rejects.toThrow();
      expect(requested).toBe(true);
      expect(performance.now() - start).toBeLessThan(8000);
    } finally {
      server.stop(true);
      await rm(directory, { recursive: true, force: true });
    }
  }, 12_000
);

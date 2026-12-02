import { join } from "node:path";
import process from "node:process";
import { fileURLToPath } from "node:url";
import { ChromiumRuntime } from "../../src/chromium-runtime";
import { launchGuardedChromium } from "../../src/posix-chromium-launcher";

const [profilePath, executablePath] = process.argv.slice(2);
if (!profilePath) {
  throw new Error("profile_path_required");
}
if (executablePath) {
  const runtime = await ChromiumRuntime.launch({
    executablePath,
    userDataDir: profilePath,
    cdpPort: 0,
    headless: true,
    noSandbox: true,
    viewportWidth: 800,
    viewportHeight: 600,
    startupTimeoutMs: 30_000
  });
  process.stdout.write(runtime.cdpPort + "\n");
  process.exitCode = await runtime.exited;
} else {
  const fixture = fileURLToPath(new URL("./linux-worker-fixture.ts", import.meta.url));
  const worker = await launchGuardedChromium(profilePath, true, [
    process.execPath, fixture, join(profilePath, "fixture-processes.json")
  ], 20_000);
  process.stdout.write("launch returned\n");
  process.exitCode = await worker.exited;
}

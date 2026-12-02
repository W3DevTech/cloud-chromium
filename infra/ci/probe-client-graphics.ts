import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import assert from "node:assert/strict";

const binary = process.env.BROWSER_BINARY!;
const invocations = process.platform === "darwin" ? [false, true] : [true];
for (const disableGpu of invocations) {
  const profile = await mkdtemp(join(tmpdir(), "ccgfx-"));
  const child = Bun.spawn([binary, "--no-first-run", "--no-default-browser-check",
    "--enable-automation", "--remote-debugging-port=0", "--user-data-dir=" + profile,
    ...(process.platform === "linux" ? ["--no-sandbox", "--ozone-platform=x11"] : []),
    ...(disableGpu ? ["--disable-gpu"] : []), "about:blank"], { stdout: "ignore", stderr: "ignore" });
  let ws: WebSocket | undefined;
  try {
    let debugPort = "";
    for (let i = 0; i < 250 && !debugPort; i++) {
      debugPort = (await Bun.file(join(profile, "DevToolsActivePort")).text().catch(() => "")).split("\n")[0];
      if (!debugPort) await Bun.sleep(100);
    }
    assert(debugPort);
    const version = await (await fetch("http://127.0.0.1:" + debugPort + "/json/version")).json();
    ws = new WebSocket(version.webSocketDebuggerUrl);
    const socket = ws;
    await new Promise<void>((resolve, reject) => {
      socket.onopen = () => resolve(); socket.onerror = () => reject(Error("CDP open failed"));
    });
    let id = 0;
    async function call(method: string) {
      id++;
      const reply = new Promise<any>((resolve, reject) => {
        socket.onmessage = event => {
          const message = JSON.parse(String(event.data));
          if (message.id !== id) return;
          message.error ? reject(Error(method + " failed")) : resolve(message.result);
        };
      });
      socket.send(JSON.stringify({id, method}));
      return await reply;
    }
    const cli = await call("Browser.getBrowserCommandLine");
    assert.equal(cli.arguments.includes("--disable-gpu"), disableGpu);
    const info = await call("SystemInfo.getInfo");
    const { gpu_compositing, rasterization } = info.gpu.featureStatus;
    assert.equal(typeof gpu_compositing, "string");
    assert.equal(typeof rasterization, "string");
    console.log(JSON.stringify({platform:process.platform, architecture:process.arch, browser:version.Browser,
      disableGpu, gpuCompositing:gpu_compositing, rasterization}));
    await call("Browser.close");
  } finally {
    ws?.close();
    child.kill();
    await child.exited;
    await rm(profile, {recursive:true, force:true});
  }
}

import assert from "node:assert/strict";
import { mkdtemp, mkdir, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { cancelMacSavePanel, macosBrowserInput, promptForMacDownloads } from "../fixtures/macos-input";

assert.equal(process.platform, "darwin", "This probe exercises the native macOS file panel");
assert.equal(process.env.GITHUB_ACTIONS, "true", "Run this probe on the isolated hosted Mac");
const binary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
assert(binary, "Select the installed Chrome executable");

type Target = { type: string; url: string; webSocketDebuggerUrl: string };
type Cdp = {
  call(method: string, params?: Record<string, unknown>): Promise<any>;
  onEvent(callback: (method: string, params: Record<string, any>) => void): void;
  close(): void;
};

async function connectCdp(url: string): Promise<Cdp> {
  const socket = new WebSocket(url);
  await new Promise<void>((resolve, reject) => {
    socket.addEventListener("open", () => resolve(), { once: true });
    socket.addEventListener("error", () => reject(new Error("Could not connect to browser DevTools")), { once: true });
  });
  let nextId = 0;
  const pending = new Map<number, { resolve(value: any): void; reject(error: Error): void }>();
  const listeners: Array<(method: string, params: Record<string, any>) => void> = [];
  socket.addEventListener("message", event => {
    const message = JSON.parse(String(event.data)) as {
      id?: number; result?: unknown; error?: { code?: number };
      method?: string; params?: Record<string, any>;
    };
    if (message.method) {
      for (const listener of listeners) listener(message.method, message.params ?? {});
      return;
    }
    if (message.id === undefined) return;
    const item = pending.get(message.id);
    if (!item) return;
    pending.delete(message.id);
    if (message.error) item.reject(new Error(`DevTools command failed (${message.error.code ?? "unknown"})`));
    else item.resolve(message.result ?? {});
  });
  socket.addEventListener("close", () => {
    for (const item of pending.values()) item.reject(new Error("DevTools connection closed"));
    pending.clear();
  });
  return {
    call(method, params = {}) {
      const id = ++nextId;
      return new Promise((resolve, reject) => {
        const timer = setTimeout(() => {
          pending.delete(id);
          reject(new Error(`DevTools command timed out: ${method}`));
        }, 10_000);
        pending.set(id, {
          resolve: value => { clearTimeout(timer); resolve(value); },
          reject: error => { clearTimeout(timer); reject(error); },
        });
        socket.send(JSON.stringify({ id, method, params }));
      });
    },
    onEvent(callback) { listeners.push(callback); },
    close() { socket.close(); },
  };
}

async function waitFor<T>(condition: () => Promise<T>, description: string, timeoutMs = 20_000): Promise<T> {
  const deadline = Date.now() + timeoutMs;
  do {
    const value = await condition();
    if (value) return value;
    await Bun.sleep(100);
  } while (Date.now() < deadline);
  throw new Error(`Timed out: ${description}`);
}

const scratch = await mkdtemp(join(tmpdir(), "cloud-chrome-macos-file-picker-"));
const profile = join(scratch, "profile");
const uploadPath = join(scratch, "picker-fixture.bin");
const uploadBytes = new Uint8Array([0x13, 0x00, 0x52, 0xff, 0x2a]);
const defaultDownloads = join(scratch, "default-downloads");
const selectedDownloads = join(scratch, "selected-downloads");
await promptForMacDownloads(profile, defaultDownloads);
await mkdir(selectedDownloads);
await writeFile(uploadPath, uploadBytes, { mode: 0o600 });
let uploaded: Uint8Array | undefined;
let uploadCount = 0;
let ready = false;
const server = Bun.serve({
  hostname: "127.0.0.1",
  port: 0,
  async fetch(request) {
    const path = new URL(request.url).pathname;
    if (path === "/ready" && request.method === "POST") {
      ready = true;
      return new Response(null, { status: 204 });
    }
    if (path === "/download") {
      return new Response(uploadBytes, { headers: {
        "Content-Type": "application/octet-stream",
        "Content-Disposition": 'attachment; filename="fixture.bin"',
      } });
    }
    if (path === "/upload" && request.method === "POST") {
      uploaded = new Uint8Array(await request.arrayBuffer());
      uploadCount += 1;
      return new Response(null, { status: 204 });
    }
    if (path === "/" && request.method === "GET") {
      return new Response(`<!doctype html><meta charset="utf-8"><title>Picker probe ready</title>
        <style>body{font:18px sans-serif;padding:32px}button{width:360px;height:80px;margin:12px}</style>
        <button id="choose" aria-label="Open native file picker">Choose fixture file</button>
        <button id="cancel" aria-label="Open cancellation picker">Open picker to cancel</button>
        <button aria-label="Save fixture download" onclick="location.href='/download'">Save fixture download</button>
        <input id="file" type="file" hidden><input id="cancel-file" type="file" hidden>
        <script>
          const fileInput=document.querySelector('#file');
          const cancelInput=document.querySelector('#cancel-file');
          window.cancelChanges=0;
          window.trustedCancels=0;
          window.trustedChooseClicks=0;
          window.trustedCancelClicks=0;
          window.transientChooseActivation=false;
          window.transientCancelActivation=false;
          cancelInput.oncancel=event=>{if(event.isTrusted)window.trustedCancels++};
          document.querySelector('#choose').onclick=event=>{
            if(event.isTrusted)window.trustedChooseClicks++;
            window.transientChooseActivation=navigator.userActivation.isActive;
            fileInput.click();
          };
          document.querySelector('#cancel').onclick=event=>{
            if(event.isTrusted)window.trustedCancelClicks++;
            window.transientCancelActivation=navigator.userActivation.isActive;
            cancelInput.click();
          };
          cancelInput.onchange=()=>window.cancelChanges++;
          fileInput.onchange=async()=>{
            const file=fileInput.files[0];
            if(!file)return;
            const response=await fetch('/upload',{method:'POST',body:await file.arrayBuffer()});
            if(response.ok)document.title='Upload verified '+file.name+' '+file.size;
          };
          window.addEventListener('load',()=>fetch('/ready',{method:'POST'}));
        </script>`, { headers: { "content-type": "text/html" } });
    }
    return new Response(null, { status: 404 });
  },
});

let browser: ReturnType<typeof Bun.spawn> | undefined;
let cdp: Cdp | undefined;
try {
  browser = Bun.spawn([binary, `--user-data-dir=${profile}`, "--remote-debugging-port=0",
    "--no-first-run", "--no-default-browser-check", "--force-renderer-accessibility",
    "--remote-allow-origins=*", server.url.href], {
    stdin: "ignore", stdout: "ignore", stderr: "ignore",
  });
  const portFile = join(profile, "DevToolsActivePort");
  const port = await waitFor(async () => {
    try { return (await readFile(portFile, "utf8")).split("\n", 1)[0]; } catch { return undefined; }
  }, "installed Chrome DevTools endpoint");
  const targets = await waitFor(async () => {
    const response = await fetch(`http://127.0.0.1:${port}/json/list`);
    const list = await response.json() as Target[];
    return list.find(target => target.type === "page" && target.url === server.url.href);
  }, "local picker fixture page");
  assert(targets);
  cdp = await connectCdp(targets.webSocketDebuggerUrl);
  await cdp.call("Runtime.enable");
  await cdp.call("Page.enable", { enableFileChooserOpenedEvent: true });
  let chooserOpenedCount = 0;
  cdp.onEvent(method => {
    if (method === "Page.fileChooserOpened") chooserOpenedCount += 1;
  });
  await waitFor(async () => ready && await cdp!.call("Runtime.evaluate", {
    expression: "document.readyState === 'complete'",
    returnByValue: true,
  }).then(result => result.result?.value === true), "picker page ready");
  const input = macosBrowserInput(scratch, browser.pid);

  const chooseButton = await waitFor(async () =>
    input.buttonCenter("Open native file picker", "Choose fixture file"), "accessible picker trigger");
  assert(chooseButton, "macOS accessibility could not locate the native picker trigger");
  input.click(chooseButton.x, chooseButton.y);
  const chooseClickState = await waitFor(async () => {
    const response = await cdp!.call("Runtime.evaluate", {
      expression: "({trusted:window.trustedChooseClicks,activation:window.transientChooseActivation})",
      returnByValue: true,
    });
    const state = response.result?.value as {trusted?: number; activation?: boolean};
    return state.trusted === 1 ? state : undefined;
  }, "trusted picker trigger click");
  assert(chooseClickState);
  assert.equal(chooseClickState.activation, true, "Picker trigger lacked transient user activation");
  await waitFor(async () => chooserOpenedCount === 1, "browser native file chooser opened");
  // This drives NSOpenPanel's Go to Folder UI with the exact synthetic file path.
  console.log("Picker before path: " + JSON.stringify(input.pickerState(uploadPath)));
  input.selectFile(uploadPath);
  console.log("Picker after path: " + JSON.stringify(input.pickerState(uploadPath)));

  await waitFor(async () => uploaded && await cdp!.call("Runtime.evaluate", {
    expression: "document.title.startsWith('Upload verified')",
    returnByValue: true,
  }).then(result => result.result?.value === true), "native picker upload completion");
  assert.deepEqual(uploaded, uploadBytes, "Native file picker uploaded different bytes");
  assert.equal(uploadCount, 1, "Native picker did not submit exactly one upload");
  const fileState = await cdp.call("Runtime.evaluate", {
    expression: "({name:document.querySelector('#file').files[0]?.name,size:document.querySelector('#file').files[0]?.size})",
    returnByValue: true,
  });
  assert.deepEqual(fileState.result?.value, { name: "picker-fixture.bin", size: uploadBytes.length });

  const cancelButton = await waitFor(async () =>
    input.buttonCenter("Open cancellation picker", "Open picker to cancel"), "accessible picker trigger");
  assert(cancelButton, "macOS accessibility could not locate the cancellation picker trigger");
  input.click(cancelButton.x, cancelButton.y);
  const cancelClickState = await waitFor(async () => {
    const response = await cdp!.call("Runtime.evaluate", {
      expression: "({trusted:window.trustedCancelClicks,activation:window.transientCancelActivation})",
      returnByValue: true,
    });
    const state = response.result?.value as {trusted?: number; activation?: boolean};
    return state.trusted === 1 ? state : undefined;
  }, "trusted cancellation picker trigger click");
  assert(cancelClickState);
  assert.equal(cancelClickState.activation, true, "Cancel picker trigger lacked transient user activation");
  await waitFor(async () => chooserOpenedCount === 2, "second browser native file chooser opened");
  const panel = await waitFor(async () => {
    const state = input.pickerState(uploadPath);
    return state.browserFrontmost && state.sheets > 0 ? state : undefined;
  }, "visible second native sheet before Escape");
  assert(panel);
  console.log("Second native sheet ready", { sheets: panel.sheets, openButtons: panel.openButtons });
  input.cancelFilePicker();
  let cancellationObservation: unknown;
  await waitFor(async () => {
    const native = input.pickerState(uploadPath);
    const response = await cdp!.call("Runtime.evaluate", {
      expression: "({trusted:window.trustedCancels,focused:document.hasFocus(),files:document.querySelector('#cancel-file').files.length,changes:window.cancelChanges})",
      returnByValue: true,
    });
    const page = response.result?.value;
    cancellationObservation = { sheets: native.sheets, frontmost: native.browserFrontmost, page, uploadCount };
    return native.sheets === 0 && native.browserFrontmost && page?.trusted === 1 &&
      page.focused && page.files === 0 && page.changes === 0;
  }, "trusted cancellation and native sheet dismissal").catch(error => {
    console.error("Last cancellation observation", cancellationObservation);
    throw error;
  });
  const canceledState = await cdp.call("Runtime.evaluate", {
    expression: "({files:document.querySelector('#cancel-file').files.length,changes:window.cancelChanges})",
    returnByValue: true,
  });
  assert.deepEqual(canceledState.result?.value, { files: 0, changes: 0 },
    "Canceling NSOpenPanel unexpectedly selected a file");
  assert.equal(uploadCount, 1, "Canceled picker caused another upload");
  assert.deepEqual(uploaded, uploadBytes, "Canceling the second picker changed the uploaded fixture bytes");
  console.log("PASS hosted macOS NSOpenPanel selected the synthetic file, uploaded exact bytes, and canceled a second picker");

  const saveButton = await waitFor(async () => input.buttonCenter("Save fixture download"), "accessible save trigger");
  assert(saveButton);
  input.click(saveButton.x, saveButton.y);
  await waitFor(async () => input.pickerState(selectedDownloads).sheets > 0, "native Save panel");
  await cancelMacSavePanel(input, defaultDownloads, selectedDownloads);
  input.click(saveButton.x, saveButton.y);
  await waitFor(async () => input.pickerState(selectedDownloads).sheets > 0, "native Save panel after retry");
  input.saveInDirectory(selectedDownloads);
  const saved = await waitFor(() => readFile(join(selectedDownloads, "fixture.bin")).catch(() => undefined),
    "file saved to selected folder");
  assert(saved);
  assert.deepEqual(new Uint8Array(saved), uploadBytes);
  assert.equal(await Bun.file(join(defaultDownloads, "fixture.bin")).exists(), false);
  console.log("PASS canceling the native Save panel left the fixture unsaved and retry wrote the five fixture bytes to the selected folder");
} finally {
  cdp?.close();
  server.stop(true);
  if (browser && browser.exitCode === null) {
    browser.kill("SIGTERM");
    await Promise.race([browser.exited, Bun.sleep(5000)]);
    if (browser.exitCode === null) browser.kill("SIGKILL");
  }
  await rm(scratch, { recursive: true, force: true });
}

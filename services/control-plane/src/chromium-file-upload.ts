import { Buffer } from "node:buffer";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { ContractErrorException, isSafeInlineFileName, MAX_INLINE_UPLOAD_BYTES } from "@cloud-chrome/contracts";

interface DevToolsUploadMessage {
  method?: string;
  params?: Record<string, unknown>;
  sessionId?: string;
  result?: Record<string, unknown>;
}

interface DevToolsUploadConnection {
  send(
    method: string,
    params: Record<string, unknown>,
    sessionId: string,
    timeoutMs: number
  ): Promise<DevToolsUploadMessage>;
  observe(observer: (message: DevToolsUploadMessage) => void): () => void;
}

interface ViewerFilePoint {
  x: number;
  y: number;
  frameId: string;
}

const MAX_FILES_PER_RUNTIME = 16;
const MAX_BASE64_LENGTH = Math.ceil(MAX_INLINE_UPLOAD_BYTES / 3) * 4;

/** One instance per isolated Chromium runtime. No client-supplied server path is accepted. */
export class ChromiumFileUpload {
  private readonly directories = new Set<string>();

  async choose(
    connection: DevToolsUploadConnection,
    sessionId: string,
    params: unknown,
    deadlineMs: number,
    fence: () => void,
    point?: ViewerFilePoint
  ): Promise<{ fileName: string; byteLength: number }> {
    const file = parseUpload(params, point === undefined);
    if (this.directories.size >= MAX_FILES_PER_RUNTIME) {
      throw invalidUpload("The runtime upload storage limit has been reached");
    }
    const send = (method: string, fields: Record<string, unknown>) => connection.send(
      method, fields, sessionId, deadlineMs - Date.now()
    );
    fence();
    let selected: { nodeId: number } | { backendNodeId: number };
    if (point !== undefined) {
      const target = (await send("DOM.getNodeForLocation", {
        x: Math.floor(point.x), y: Math.floor(point.y), includeUserAgentShadowDOM: false
      })).result;
      if (target?.frameId !== point.frameId) {
        throw invalidUpload("Choose a file input in the top-level remote page");
      }
      selected = { backendNodeId: integerField(target.backendNodeId, "File input") };
    } else {
      const document = await send("DOM.getDocument", { depth: 0 });
      const nodeId = integerField(record(document.result?.root)?.nodeId, "Document root");
      const match = await send("DOM.querySelectorAll", { nodeId, selector: file.selector });
      const matches = match.result?.nodeIds;
      if (!Array.isArray(matches) || matches.length !== 1) {
        throw invalidUpload("The selector must match exactly one file input");
      }
      selected = { nodeId: integerField(matches[0], "File input") };
    }
    const description = await send("DOM.describeNode", selected);
    const node = record(description.result?.node);
    if (node?.nodeName !== "INPUT" || inputType(node.attributes) !== "file") {
      throw invalidUpload("The selector must identify a file input");
    }
    const backendNodeId = integerField(node.backendNodeId, "File input identity");
    fence();
    const directory = await mkdtemp(join(tmpdir(), "cloud-chromium-upload-"));
    this.directories.add(directory);
    let attachStarted = false;
    let interceptionAttempted = false;
    let chooser: ReturnType<typeof observeChooser> | undefined;
    let objectId: string | undefined;
    try {
      const path = join(directory, file.fileName);
      await writeFile(path, file.bytes, { flag: "wx", mode: 0o600 });

      const target = await send("DOM.resolveNode", { backendNodeId });
      const resolved = record(target.result?.object)?.objectId;
      if (typeof resolved !== "string") {
        throw invalidUpload("The selected file input is unavailable");
      }
      objectId = resolved;
      fence();
      interceptionAttempted = true;
      await send("Page.setInterceptFileChooserDialog", { enabled: true });
      chooser = observeChooser(connection, sessionId, deadlineMs);
      fence();
      await send("Runtime.callFunctionOn", {
        functionDeclaration: "function() { HTMLElement.prototype.click.call(this); }",
        objectId,
        userGesture: true,
        returnByValue: true
      });
      if (await chooser.result !== backendNodeId) {
        throw invalidUpload("The browser did not open the selected file input");
      }
      fence();
      // Once sent, preserve the file until runtime shutdown even if the response
      // is lost. The page may already hold a File object that will read this path.
      attachStarted = true;
      try {
        await send("DOM.setFileInputFiles", { backendNodeId, files: [path] });
      } catch {
        throw new ContractErrorException("OUTCOME_UNKNOWN", "Chromium may have selected the file");
      }
      return { fileName: file.fileName, byteLength: file.bytes.byteLength };
    } finally {
      chooser?.stop();
      if (interceptionAttempted) {
        await connection.send("Page.setInterceptFileChooserDialog", { enabled: false }, sessionId, 500)
          .catch(() => undefined);
      }
      if (objectId !== undefined) {
        await connection.send("Runtime.releaseObject", { objectId }, sessionId, 500)
          .catch(() => undefined);
      }
      if (!attachStarted) {
        await this.remove(directory);
      }
    }
  }

  async stop(): Promise<void> {
    await Promise.all([...this.directories].map((directory) => this.remove(directory)));
  }

  private async remove(directory: string): Promise<void> {
    try {
      await rm(directory, { recursive: true, force: true });
      this.directories.delete(directory);
    } catch {
      // Keep failed cleanup attempts counted against the runtime's storage bound.
    }
  }
}

function invalidUpload(message: string): ContractErrorException {
  return new ContractErrorException("INVALID_ARGUMENT", message);
}

function parseUpload(
  value: unknown,
  requireSelector: boolean
): { selector?: string; fileName: string; bytes: Buffer } {
  const { selector, fileName, contentBase64 } = record(value) ?? {};
  if (requireSelector && (typeof selector !== "string" || selector.length > 512 || !selector.trim())) {
    throw invalidUpload("Inline upload requires one CSS file input selector");
  }
  if (!isSafeInlineFileName(fileName)) {
    throw invalidUpload("Inline upload requires a safe file basename");
  }
  if (typeof contentBase64 !== "string" || contentBase64.length > MAX_BASE64_LENGTH ||
    contentBase64.length % 4 !== 0 || /[^A-Za-z0-9+/=]/.test(contentBase64)) {
    throw invalidUpload("Inline upload requires bounded base64 file bytes");
  }
  const bytes = Buffer.from(contentBase64, "base64");
  if (bytes.byteLength > MAX_INLINE_UPLOAD_BYTES || bytes.toString("base64") !== contentBase64) {
    throw invalidUpload("Inline upload exceeds the byte limit or has invalid encoding");
  }
  return { selector: typeof selector === "string" ? selector : undefined, fileName, bytes };
}

function record(value: unknown): Record<string, unknown> | undefined {
  return value !== null && typeof value === "object" && !Array.isArray(value)
    ? value as Record<string, unknown>
    : undefined;
}

function integerField(value: unknown, name: string): number {
  if (typeof value !== "number" || !Number.isSafeInteger(value) || value < 1) {
    throw invalidUpload(name + " was not found");
  }
  return value;
}

function inputType(attributes: unknown): string | undefined {
  if (!Array.isArray(attributes)) {
    return undefined;
  }
  for (let index = 0; index < attributes.length; index += 2) {
    if (attributes[index] === "type" && typeof attributes[index + 1] === "string") {
      return attributes[index + 1].toLowerCase();
    }
  }
  return undefined;
}

function observeChooser(
  connection: DevToolsUploadConnection,
  sessionId: string,
  deadlineMs: number
): { result: Promise<unknown>; stop(): void } {
  let complete!: (value: unknown) => void;
  const result = new Promise<unknown>((resolve) => { complete = resolve; });
  const finish = (value?: unknown) => {
    clearTimeout(timeout);
    unsubscribe();
    complete(value);
  };
  const timeout = setTimeout(() => finish(), Math.min(5_000, Math.max(1, deadlineMs - Date.now())));
  const unsubscribe = connection.observe((event) => {
    if (event.method === "Page.fileChooserOpened" && event.sessionId === sessionId) {
      finish(event.params?.backendNodeId);
    }
  });
  return { result, stop: () => finish() };
}

import { Buffer } from "node:buffer";
import {
  ContractErrorException,
  isSafeInlineFileName,
  MAX_INLINE_DOWNLOAD_BYTES,
  type InlineFileDownload
} from "@cloud-chrome/contracts";

interface DownloadConnection {
  send(
    method: string,
    params: Record<string, unknown>,
    sessionId: string,
    timeoutMs: number
  ): Promise<{ result?: Record<string, unknown> }>;
}

/** Saves no worker file. Chromium reads one explicitly selected same-origin link. */
export async function downloadPageFile(
  connection: DownloadConnection,
  sessionId: string,
  pageUrl: string,
  params: unknown,
  deadlineMs: number,
  fence: () => void,
  point?: { x: number; y: number }
): Promise<InlineFileDownload> {
  const selector = record(params)?.selector;
  if (point === undefined && (typeof selector !== "string" || selector.length > 512 || !selector.trim())) {
    throw invalidDownload("Inline download requires one CSS link selector");
  }
  const origin = httpOrigin(pageUrl);
  const send = (method: string, fields: Record<string, unknown>) => connection.send(
    method, fields, sessionId, deadlineMs - Date.now()
  );
  fence();
  const frameTree = await send("Page.getFrameTree", {});
  const frameId = record(record(frameTree.result?.frameTree)?.frame)?.id;
  if (typeof frameId !== "string") {
    throw new ContractErrorException("RUNTIME_REPLACED", "The download document is unavailable");
  }
  const world = await send("Page.createIsolatedWorld", {
    frameId, worldName: "cloud-chromium-download", grantUniveralAccess: false
  });
  const contextId = world.result?.executionContextId;
  if (typeof contextId !== "number" || !Number.isSafeInteger(contextId)) {
    throw new ContractErrorException("RUNTIME_REPLACED", "The download context is unavailable");
  }
  fence();
  const input = JSON.stringify({
    origin,
    ...(point === undefined ? { selector } : { point }),
    limit: MAX_INLINE_DOWNLOAD_BYTES,
    timeout: Math.max(1, deadlineMs - Date.now())
  });
  const evaluated = await send("Runtime.evaluate", {
    expression: "(" + readDownloadLink.toString() + ")(" + input + ")",
    contextId,
    awaitPromise: true,
    returnByValue: true
  });
  fence();
  const result = record(record(evaluated.result?.result)?.value);
  if (result?.error === "target") {
    throw invalidDownload("Select one same-origin HTTP(S) download link");
  }
  if (result?.error === "size") {
    throw invalidDownload("Download exceeds the byte limit");
  }
  if (result?.error === "network") {
    throw invalidDownload("The browser could not read the download link");
  }
  const contentBase64 = result?.contentBase64;
  const byteLength = result?.byteLength;
  if (typeof contentBase64 !== "string" || typeof byteLength !== "number" ||
    contentBase64.length > Math.ceil(MAX_INLINE_DOWNLOAD_BYTES / 3) * 4) {
    throw invalidDownload("Browser returned an invalid download result");
  }
  const decoded = Buffer.from(contentBase64, "base64");
  if (decoded.byteLength !== byteLength || byteLength > MAX_INLINE_DOWNLOAD_BYTES ||
    decoded.toString("base64") !== contentBase64) {
    throw invalidDownload("Browser returned an invalid download byte count");
  }
  return {
    fileName: isSafeInlineFileName(result?.fileName) ? result.fileName : "download.bin",
    byteLength,
    contentBase64
  };
}

function httpOrigin(value: string): string {
  try {
    const url = new URL(value);
    if (url.protocol === "https:" || url.protocol === "http:") {
      return url.origin;
    }
  } catch {
    // Only HTTP(S) document origins can use this bounded bridge.
  }
  throw invalidDownload("Inline download requires an HTTP(S) document");
}

function record(value: unknown): Record<string, unknown> | undefined {
  return value !== null && typeof value === "object" && !Array.isArray(value)
    ? value as Record<string, unknown>
    : undefined;
}

function invalidDownload(message: string): ContractErrorException {
  return new ContractErrorException("INVALID_ARGUMENT", message);
}

// Serialized into a Chromium isolated world. Keep this function self-contained.
async function readDownloadLink(input: {
  origin: string; selector?: string; point?: { x: number; y: number }; limit: number; timeout: number
}): Promise<unknown> {
  let link: HTMLAnchorElement;
  let target: URL;
  try {
    let selected: Element | null;
    if (input.point !== undefined) {
      selected = document.elementFromPoint(input.point.x, input.point.y)?.closest("a[download]") ?? null;
    } else {
      const matches = document.querySelectorAll(input.selector!);
      selected = matches.length === 1 ? matches[0] : null;
    }
    if (!(selected instanceof HTMLAnchorElement) ||
      !selected.hasAttribute("download") || !selected.hasAttribute("href") ||
      location.origin !== input.origin) {
      return { error: "target" };
    }
    link = selected;
    target = new URL(link.href);
    if (target.origin !== input.origin || target.username || target.password ||
      !["https:", "http:"].includes(target.protocol) || target.href.length > 4_096) {
      return { error: "target" };
    }
  } catch {
    return { error: "target" };
  }
  try {
    const response = await fetch(target, {
      mode: "same-origin",
      credentials: "same-origin",
      redirect: "error",
      cache: "no-store",
      signal: AbortSignal.timeout(input.timeout)
    });
    if (!response.ok) {
      return { error: "network" };
    }
    if (Number(response.headers.get("content-length")) > input.limit) {
      void response.body?.cancel().catch(() => undefined);
      return { error: "size" };
    }
    const reader = response.body?.getReader();
    let binary = "";
    try {
      if (reader !== undefined) {
        for (;;) {
          const next = await reader.read();
          if (next.done) {
            break;
          }
          if (binary.length + next.value.byteLength > input.limit) {
            void reader.cancel().catch(() => undefined);
            return { error: "size" };
          }
          for (let offset = 0; offset < next.value.byteLength; offset += 8_192) {
            binary += String.fromCharCode(...next.value.subarray(offset, offset + 8_192));
          }
        }
      }
    } finally {
      reader?.releaseLock();
    }
    return {
      fileName: link.download || target.pathname.split("/").at(-1) || "download.bin",
      byteLength: binary.length,
      contentBase64: btoa(binary)
    };
  } catch {
    return { error: "network" };
  }
}

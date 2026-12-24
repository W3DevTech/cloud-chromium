import {
  ContractErrorException,
  isSafeInlineFileName,
  MAX_INLINE_DOWNLOAD_BYTES,
  MAX_INLINE_UPLOAD_BYTES,
  type ElementTarget,
  type FileGrantRef,
  type InlineFileDownload,
  type Receipt
} from "@cloud-chrome/contracts";
import {
  CloudChromeClient,
  createCommand,
  presentationParams,
  ReceiptFailureException,
  type CommandDispatchOptions,
  type CreateCommandOptions
} from "./client";
import { parseFramePath, parseSelector, type SelectorInput } from "./selectors";

export type ScreenshotFormat = "png" | "jpeg";
export type MouseButton = "left" | "middle" | "right";

export interface ScreenshotOptions {
  format?: ScreenshotFormat;
  fullPage?: boolean;
}

export interface WaitForOptions {
  timeoutMs?: number;
}

export class PageHandle {
  private readonly state: PageHandleState;

  constructor(
    private readonly client: CloudChromeClient,
    readonly spaceId: string,
    readonly epoch: number,
    readonly runtimeGeneration: number,
    readonly taskId: string | undefined,
    readonly pageId: string,
    readonly documentGeneration: number,
    state: PageHandleState = { tail: Promise.resolve() }
  ) {
    this.state = state;
  }

  withDocumentGeneration(documentGeneration: number): PageHandle {
    return new PageHandle(
      this.client,
      this.spaceId,
      this.epoch,
      this.runtimeGeneration,
      this.taskId,
      this.pageId,
      documentGeneration,
      this.state
    );
  }

  goto(url: string, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("page.goto", { url }, options);
  }

  snapshot(options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("page.snapshot", {}, options);
  }

  screenshot(
    screenshotOptions: ScreenshotOptions = {},
    options?: CommandDispatchOptions
  ): Promise<Receipt> {
    return this.dispatch("page.screenshot", screenshotOptions, options);
  }

  click(selector: SelectorInput, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("page.click", {
      selector: parseSelector(selector),
      ...presentationParams(options?.actionLabel)
    }, options);
  }

  fill(selector: SelectorInput, value: string, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("page.fill", {
      selector: parseSelector(selector),
      value,
      ...presentationParams(options?.actionLabel)
    }, options);
  }

  /** The outline plus the elements that can be named by ref in the element commands below. */
  elementSnapshot(max?: number, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("page.element_snapshot", max === undefined ? {} : { max }, options);
  }

  elementClick(target: ElementTarget, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("page.element_click", { target, ...presentationParams(options?.actionLabel) }, options);
  }

  /** Replaces a field's content and reads it back; `leaveField` then blurs it so `change` fires. */
  elementFill(
    target: ElementTarget, value: string, leaveField: boolean, options?: CommandDispatchOptions
  ): Promise<Receipt> {
    return this.dispatch("page.element_fill", { target, value, leaveField, ...presentationParams(options?.actionLabel) }, options);
  }

  elementSelect(
    target: ElementTarget, option: { value?: string; label?: string; index?: number }, options?: CommandDispatchOptions
  ): Promise<Receipt> {
    return this.dispatch("page.element_select", { target, ...option, ...presentationParams(options?.actionLabel) }, options);
  }

  /** A key with its usual default action (Enter submits, Tab moves focus). */
  elementPress(key: string, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("page.element_press", { key }, options);
  }

  keyPress(key: string, options?: CommandDispatchOptions): Promise<Receipt> {
    return this.dispatch("page.key_press", { key }, options);
  }

  mouseClick(
    x: number,
    y: number,
    button: MouseButton = "left",
    options?: CommandDispatchOptions
  ): Promise<Receipt> {
    return this.dispatch("page.mouse_click", { x, y, button }, options);
  }

  evaluate(
    expression: string,
    args: readonly unknown[] = [],
    options?: CommandDispatchOptions
  ): Promise<Receipt> {
    return this.dispatch("page.evaluate", { expression, args: [...args] }, options);
  }

  waitFor(
    condition: string,
    waitOptions: WaitForOptions = {},
    options?: CommandDispatchOptions
  ): Promise<Receipt> {
    return this.dispatch("page.wait_for", { condition, ...waitOptions }, options);
  }

  acceptDialog(
    dialogId: string,
    promptText?: string,
    options?: CommandDispatchOptions
  ): Promise<Receipt> {
    assertNonEmpty(dialogId, "dialogId");
    return this.dispatch(
      "page.dialog.accept",
      {
        dialogId,
        ...(promptText === undefined ? {} : { promptText })
      },
      options,
      false
    );
  }

  dismissDialog(dialogId: string, options?: CommandDispatchOptions): Promise<Receipt> {
    assertNonEmpty(dialogId, "dialogId");
    return this.dispatch("page.dialog.dismiss", { dialogId }, options, false);
  }

  setFileChooserFiles(
    chooserId: string,
    grants: FileGrantRef | readonly FileGrantRef[],
    options?: CommandDispatchOptions
  ): Promise<Receipt> {
    assertNonEmpty(chooserId, "chooserId");
    const fileGrants = normalizeFileGrants(grants, "upload");
    return this.dispatch(
      "page.file_chooser.set_files",
      { chooserId, fileGrantIds: fileGrants.map((grant) => grant.grantId) },
      options
    );
  }

  uploadFile(
    selector: SelectorInput,
    fileName: string,
    data: Uint8Array,
    options?: CommandDispatchOptions
  ): Promise<Receipt> {
    if (data.byteLength > MAX_INLINE_UPLOAD_BYTES) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Inline upload exceeds the byte limit");
    }
    const fileInput = parseSelector(selector);
    if (fileInput.kind !== "css") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Inline upload requires a CSS file input");
    }
    let binary = "";
    for (let offset = 0; offset < data.length; offset += 8_192) {
      binary += String.fromCharCode(...data.subarray(offset, offset + 8_192));
    }
    return this.dispatch("page.file_upload", {
      selector: fileInput.value,
      fileName,
      contentBase64: btoa(binary)
    }, options);
  }

  downloadFile(selector: SelectorInput, options?: CommandDispatchOptions): Promise<Receipt> {
    const link = parseSelector(selector);
    if (link.kind !== "css") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Inline download requires a CSS link selector");
    }
    return this.dispatch("page.file_download", { selector: link.value }, options);
  }

  snapshotFrame(selector: SelectorInput, options?: CommandDispatchOptions): Promise<Receipt> {
    const path = parseFramePath(selector);
    return this.dispatch("page.frame_snapshot", { selector: path.join(" >>> ") }, options);
  }

  clickFrameRef(ref: string, options?: CommandDispatchOptions): Promise<Receipt> {
    assertNonEmpty(ref, "ref");
    return this.dispatch("page.frame_click", { ref, ...presentationParams(options?.actionLabel) }, options);
  }

  fillFrameRef(ref: string, value: string, options?: CommandDispatchOptions): Promise<Receipt> {
    assertNonEmpty(ref, "ref");
    return this.dispatch("page.frame_fill", { ref, value, ...presentationParams(options?.actionLabel) }, options);
  }

  saveDownload(
    downloadId: string,
    grant: FileGrantRef,
    options?: CommandDispatchOptions
  ): Promise<Receipt> {
    assertNonEmpty(downloadId, "downloadId");
    const [fileGrant] = normalizeFileGrants(grant, "download");
    return this.dispatch(
      "page.download.save",
      { downloadId, fileGrantId: fileGrant.grantId },
      options
    );
  }

  cancelDownload(downloadId: string, options?: CommandDispatchOptions): Promise<Receipt> {
    assertNonEmpty(downloadId, "downloadId");
    return this.dispatch("page.download.cancel", { downloadId }, options);
  }

  private dispatch<TParams>(
    method: string,
    params: TParams,
    options?: CommandDispatchOptions,
    serial = true
  ): Promise<Receipt> {
    const command = createCommand(
      {
        spaceId: this.spaceId,
        taskId: this.taskId,
        pageId: this.pageId,
        expectedEpoch: this.epoch,
        expectedRuntimeGeneration: this.runtimeGeneration,
        expectedDocumentGeneration: this.documentGeneration
      },
      method,
      params,
      commandTimeout(options)
    );
    // Modal dialog callbacks may unblock the action that opened the dialog.
    if (!serial) {
      return this.client.dispatch(command, options);
    }
    const result = this.state.tail.then(() => this.client.dispatch(command, options));
    this.state.tail = result.then(
      () => undefined,
      () => undefined
    );
    return result;
  }
}

/** Decode an applied download receipt before saving it to a caller-selected path. */
export function decodeInlineDownload(receipt: Receipt): { fileName: string; bytes: Uint8Array } {
  if (receipt.status !== "applied") {
    throw new ReceiptFailureException(receipt, "Download did not complete");
  }
  const result = receipt.result as InlineFileDownload | undefined;
  if (result === null || typeof result !== "object" ||
    !isSafeInlineFileName(result.fileName) || typeof result.contentBase64 !== "string" ||
    result.contentBase64.length > Math.ceil(MAX_INLINE_DOWNLOAD_BYTES / 3) * 4) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Download receipt is invalid");
  }
  let binary: string;
  try {
    binary = atob(result.contentBase64);
  } catch {
    throw new ContractErrorException("INVALID_ARGUMENT", "Download bytes are not valid base64");
  }
  if (binary.length !== result.byteLength || binary.length > MAX_INLINE_DOWNLOAD_BYTES) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Download byte count is invalid");
  }
  return { fileName: result.fileName, bytes: Uint8Array.from(binary, (character) => character.charCodeAt(0)) };
}

interface PageHandleState {
  tail: Promise<void>;
}

function normalizeFileGrants(
  grants: FileGrantRef | readonly FileGrantRef[],
  direction: FileGrantRef["direction"]
): FileGrantRef[] {
  const values = Array.isArray(grants) ? [...grants] : [grants];
  if (
    values.length === 0 ||
    values.some(
      (grant) =>
        typeof grant.grantId !== "string" ||
        grant.grantId.trim().length === 0 ||
        grant.direction !== direction
    )
  ) {
    throw new ContractErrorException(
      "INVALID_ARGUMENT",
      "File grants must contain non-empty IDs with the expected direction"
    );
  }
  return values;
}

function commandTimeout(options?: CommandDispatchOptions): CreateCommandOptions {
  return options?.timeoutMs === undefined ? {} : { timeoutMs: options.timeoutMs };
}

function assertNonEmpty(value: string, field: string): void {
  if (value.trim().length === 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
}

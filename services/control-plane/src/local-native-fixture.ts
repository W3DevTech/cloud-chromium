import {
  ContractErrorException,
  EventLog,
  type BrowserEvent,
  type BrowserEventPayloadMap,
  type BrowserEventType,
  type CommandEnvelope,
  type DialogKind,
  type PageSummary
} from "@cloud-chrome/contracts";

type BrowserEventPayload = BrowserEventPayloadMap[BrowserEventType];
type FixtureSelectorKind = "ref" | "text" | "role" | "css";

export interface FixtureSelector {
  kind: FixtureSelectorKind;
  value?: string;
  role?: string;
  name?: string;
}

export type FixtureClickEffect =
  | {
      type: "popup";
      popupPageId?: string;
      url: string;
    }
  | {
      type: "dialog";
      dialogId?: string;
      kind: DialogKind;
      message: string;
      defaultValue?: string;
    }
  | {
      type: "file_chooser";
      chooserId?: string;
      multiple: boolean;
      accept?: readonly string[];
    }
  | {
      type: "download";
      downloadId?: string;
      suggestedFilename: string;
      totalBytes?: number;
    };

export interface FixtureClickEffectInput {
  selector: FixtureSelector | string;
  effect: FixtureClickEffect;
}

export interface SeedFixturePageInput {
  spaceId: string;
  pageId: string;
  documentGeneration?: number;
  url?: string;
  title?: string;
  clickEffects?: readonly FixtureClickEffectInput[];
}

export interface LocalNativePageSnapshot {
  spaceId: string;
  pageId: string;
  documentGeneration: number;
  url: string;
  title: string;
  lifecycleState: "open" | "closed";
  values: Readonly<Record<string, string>>;
  pendingDialogIds: readonly string[];
  pendingChooserIds: readonly string[];
  pendingDownloadIds: readonly string[];
  savedDownloadIds: readonly string[];
  uploadedFileGrantIds: readonly string[];
}

export interface LocalNativeFixtureResult {
  eventCursor?: number;
  result?: unknown;
}

interface FixturePage {
  spaceId: string;
  pageId: string;
  documentGeneration: number;
  url: string;
  title: string;
  lifecycleState: "open" | "closed";
  values: Map<string, string>;
  clickEffects: Map<string, FixtureClickEffect>;
  dialogs: Map<string, { kind: DialogKind; message: string; defaultValue?: string }>;
  choosers: Map<string, { multiple: boolean; accept?: readonly string[] }>;
  downloads: Map<string, { suggestedFilename: string; totalBytes?: number }>;
  savedDownloadIds: string[];
  uploadedFileGrantIds: string[];
}

export type LocalNativeEventListener = (event: BrowserEvent) => void;

/**
 * Deterministic Linux/Bun fixture for browser-owned action surfaces.
 *
 * It models page generations and popup/dialog/file/download lifecycles but
 * never starts Chromium or reads/writes the host filesystem. Native adapters
 * can later implement the same command and event boundary.
 */
export class LocalNativeFixture {
  readonly events = new EventLog<BrowserEventPayload>({ maxRecords: 1_000 });
  readonly appliedActions: CommandEnvelope[] = [];
  private readonly pages = new Map<string, FixturePage>();
  private readonly listeners = new Set<LocalNativeEventListener>();
  private readonly nowMs: () => number;
  private nextSurfaceId = 1;
  private nextPageNumber = 1;
  private readonly activePages = new Map<string, string>();

  constructor(nowMs: () => number = () => Date.now()) {
    this.nowMs = nowMs;
  }

  seedPage(input: SeedFixturePageInput): LocalNativePageSnapshot {
    assertIdentifier(input.spaceId, "spaceId");
    assertIdentifier(input.pageId, "pageId");
    const key = pageKey(input.spaceId, input.pageId);
    if (this.pages.has(key)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Fixture page already exists");
    }
    const documentGeneration = input.documentGeneration ?? 0;
    assertGeneration(documentGeneration, "documentGeneration");
    const page: FixturePage = {
      spaceId: input.spaceId,
      pageId: input.pageId,
      documentGeneration,
      url: input.url ?? "about:blank",
      title: input.title ?? "",
      lifecycleState: "open",
      values: new Map(),
      clickEffects: new Map(),
      dialogs: new Map(),
      choosers: new Map(),
      downloads: new Map(),
      savedDownloadIds: [],
      uploadedFileGrantIds: []
    };
    for (const effect of input.clickEffects ?? []) {
      page.clickEffects.set(selectorKey(effect.selector), effect.effect);
    }
    this.pages.set(key, page);
    if (!this.activePages.has(input.spaceId)) {
      this.activePages.set(input.spaceId, input.pageId);
    }
    return snapshot(page);
  }

  subscribe(listener: LocalNativeEventListener): () => void {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }

  page(spaceId: string, pageId: string): LocalNativePageSnapshot | undefined {
    const page = this.pages.get(pageKey(spaceId, pageId));
    return page === undefined ? undefined : snapshot(page);
  }

  apply(command: CommandEnvelope): LocalNativeFixtureResult {
    if (command.method === "pages.list") {
      const pages = [...this.pages.values()]
        .filter((page) => page.spaceId === command.spaceId && page.lifecycleState === "open")
        .map((page) => this.pageSummary(page, command.expectedRuntimeGeneration));
      return {
        result: {
          pages,
          activePageId: this.activePages.get(command.spaceId) ?? null
        }
      };
    }
    if (command.method === "pages.create") {
      const params = asRecord(command.params);
      const url = params.url === undefined ? "about:blank" : requireString(params.url, "url");
      const pageId = this.allocatePageId(command.spaceId);
      const page = this.seedPage({
        spaceId: command.spaceId,
        pageId,
        url,
        title: url
      });
      this.activePages.set(command.spaceId, pageId);
      const created = this.pages.get(pageKey(command.spaceId, pageId));
      return {
        result: {
          page: created === undefined
            ? undefined
            : this.pageSummary(created, command.expectedRuntimeGeneration)
        }
      };
    }
    if (!command.method.startsWith("page.")) {
      return {};
    }
    if (command.pageId === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Page ID is required");
    }

    const page = this.requirePage(command);
    this.appliedActions.push({ ...command, params: command.params });

    switch (command.method) {
      case "page.activate":
        this.activePages.set(command.spaceId, page.pageId);
        return {
          result: this.pageSummary(page, command.expectedRuntimeGeneration)
        };
      case "page.close":
        return this.closePage(page, command);
      case "page.goto":
        return this.navigate(page, command);
      case "page.click":
        return this.click(page, command);
      case "page.fill":
        this.fill(page, command);
        return {};
      case "page.dialog.accept":
        return this.closeDialog(page, command, "accept");
      case "page.dialog.dismiss":
        return this.closeDialog(page, command, "dismiss");
      case "page.file_chooser.set_files":
        this.setChooserFiles(page, command);
        return {};
      case "page.download.save":
        return this.saveDownload(page, command);
      case "page.download.cancel":
        return this.cancelDownload(page, command);
      case "page.snapshot":
      case "page.screenshot":
      case "page.key_press":
      case "page.mouse_click":
      case "page.evaluate":
      case "page.wait_for":
        return {};
      default:
        throw new ContractErrorException("INVALID_ARGUMENT", "Unsupported fixture page method");
    }
  }

  private requirePage(command: CommandEnvelope): FixturePage {
    const pageId = command.pageId;
    if (pageId === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Page ID is required");
    }
    const key = pageKey(command.spaceId, pageId);
    const page = this.pages.get(key);
    if (page === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Fixture page is unavailable");
    }
    if (page.lifecycleState !== "open") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Fixture page is closed");
    }
    if (
      command.expectedDocumentGeneration !== undefined &&
      command.expectedDocumentGeneration !== page.documentGeneration
    ) {
      throw new ContractErrorException("REF_STALE", "Fixture page document generation is stale");
    }
    return page;
  }

  private closePage(page: FixturePage, command: CommandEnvelope): LocalNativeFixtureResult {
    const openPages = [...this.pages.values()].filter((candidate) =>
      candidate.spaceId === page.spaceId && candidate.lifecycleState === "open"
    );
    if (openPages.length <= 1) {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "The last open page cannot be closed; create another page first"
      );
    }
    page.lifecycleState = "closed";
    if (this.activePages.get(page.spaceId) === page.pageId) {
      const next = openPages.find((candidate) => candidate.pageId !== page.pageId);
      if (next !== undefined) {
        this.activePages.set(page.spaceId, next.pageId);
      }
    }
    return {
      result: {
        page: this.pageSummary(page, command.expectedRuntimeGeneration)
      }
    };
  }

  private pageSummary(page: FixturePage, runtimeGeneration: number): PageSummary {
    return {
      pageId: page.pageId,
      spaceId: page.spaceId,
      runtimeGeneration,
      documentGeneration: page.documentGeneration,
      url: page.url,
      title: page.title,
      active: this.activePages.get(page.spaceId) === page.pageId,
      lifecycleState: page.lifecycleState
    };
  }

  private allocatePageId(spaceId: string): string {
    let pageId: string;
    do {
      pageId = "page-" + this.nextPageNumber++;
    } while (this.pages.has(pageKey(spaceId, pageId)));
    return pageId;
  }

  private navigate(page: FixturePage, command: CommandEnvelope): LocalNativeFixtureResult {
    const params = asRecord(command.params);
    const url = requireString(params.url, "url");
    page.url = url;
    page.title = url;
    page.documentGeneration += 1;
    page.dialogs.clear();
    page.choosers.clear();
    page.downloads.clear();
    return {};
  }

  private click(page: FixturePage, command: CommandEnvelope): LocalNativeFixtureResult {
    const params = asRecord(command.params);
    const effect = page.clickEffects.get(selectorKey(params.selector));
    if (effect === undefined) {
      return {};
    }
    if (effect.type === "popup") {
      const popupPageId = effect.popupPageId ?? this.allocateId("popup");
      this.seedPage({
        spaceId: page.spaceId,
        pageId: popupPageId,
        url: effect.url,
        title: effect.url
      });
      return {
        eventCursor: this.emit(page.spaceId, command.expectedRuntimeGeneration, "popup.opened", {
          pageId: page.pageId,
          documentGeneration: page.documentGeneration,
          openerPageId: page.pageId,
          popupPageId,
          url: effect.url
        })
      };
    }
    if (effect.type === "dialog") {
      const dialogId = effect.dialogId ?? this.allocateId("dialog");
      page.dialogs.set(dialogId, {
        kind: effect.kind,
        message: effect.message,
        ...(effect.defaultValue === undefined ? {} : { defaultValue: effect.defaultValue })
      });
      return {
        eventCursor: this.emit(page.spaceId, command.expectedRuntimeGeneration, "dialog.opened", {
          pageId: page.pageId,
          documentGeneration: page.documentGeneration,
          dialogId,
          kind: effect.kind,
          message: effect.message,
          ...(effect.defaultValue === undefined ? {} : { defaultValue: effect.defaultValue })
        })
      };
    }
    if (effect.type === "file_chooser") {
      const chooserId = effect.chooserId ?? this.allocateId("chooser");
      page.choosers.set(chooserId, {
        multiple: effect.multiple,
        ...(effect.accept === undefined ? {} : { accept: [...effect.accept] })
      });
      return {
        eventCursor: this.emit(
          page.spaceId,
          command.expectedRuntimeGeneration,
          "file_chooser.opened",
          {
            pageId: page.pageId,
            documentGeneration: page.documentGeneration,
            chooserId,
            multiple: effect.multiple,
            ...(effect.accept === undefined ? {} : { accept: [...effect.accept] })
          }
        )
      };
    }

    const downloadId = effect.downloadId ?? this.allocateId("download");
    page.downloads.set(downloadId, {
      suggestedFilename: effect.suggestedFilename,
      ...(effect.totalBytes === undefined ? {} : { totalBytes: effect.totalBytes })
    });
    return {
      eventCursor: this.emit(page.spaceId, command.expectedRuntimeGeneration, "download.started", {
        pageId: page.pageId,
        documentGeneration: page.documentGeneration,
        downloadId,
        suggestedFilename: effect.suggestedFilename,
        ...(effect.totalBytes === undefined ? {} : { totalBytes: effect.totalBytes })
      })
    };
  }

  private fill(page: FixturePage, command: CommandEnvelope): void {
    const params = asRecord(command.params);
    page.values.set(selectorKey(params.selector), requireString(params.value, "value"));
  }

  private closeDialog(
    page: FixturePage,
    command: CommandEnvelope,
    action: "accept" | "dismiss"
  ): LocalNativeFixtureResult {
    const params = asRecord(command.params);
    const dialogId = requireString(params.dialogId, "dialogId");
    const dialog = page.dialogs.get(dialogId);
    if (dialog === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Dialog is unavailable or already closed");
    }
    page.dialogs.delete(dialogId);
    if (action === "dismiss" && params.promptText !== undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Dismissed dialogs cannot include promptText");
    }
    return {
      eventCursor: this.emit(page.spaceId, command.expectedRuntimeGeneration, "dialog.closed", {
        pageId: page.pageId,
        documentGeneration: page.documentGeneration,
        dialogId,
        action,
        ...(params.promptText === undefined ? {} : { promptText: requireString(params.promptText, "promptText") })
      })
    };
  }

  private setChooserFiles(page: FixturePage, command: CommandEnvelope): void {
    const params = asRecord(command.params);
    const chooserId = requireString(params.chooserId, "chooserId");
    const chooser = page.choosers.get(chooserId);
    if (chooser === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "File chooser is unavailable or already handled");
    }
    const fileGrantIds = params.fileGrantIds;
    if (!Array.isArray(fileGrantIds) || fileGrantIds.length === 0) {
      throw new ContractErrorException("INVALID_ARGUMENT", "fileGrantIds must not be empty");
    }
    if (!chooser.multiple && fileGrantIds.length > 1) {
      throw new ContractErrorException("INVALID_ARGUMENT", "File chooser accepts only one file");
    }
    page.choosers.delete(chooserId);
    page.uploadedFileGrantIds.push(...fileGrantIds.map((grantId) => requireString(grantId, "fileGrantId")));
  }

  private saveDownload(page: FixturePage, command: CommandEnvelope): LocalNativeFixtureResult {
    const params = asRecord(command.params);
    const downloadId = requireString(params.downloadId, "downloadId");
    const download = page.downloads.get(downloadId);
    if (download === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Download is unavailable or already handled");
    }
    page.downloads.delete(downloadId);
    page.savedDownloadIds.push(downloadId);
    return {
      eventCursor: this.emit(page.spaceId, command.expectedRuntimeGeneration, "download.completed", {
        pageId: page.pageId,
        documentGeneration: page.documentGeneration,
        downloadId,
        artifactId: this.allocateId("artifact"),
        suggestedFilename: download.suggestedFilename,
        bytes: download.totalBytes ?? 0
      })
    };
  }

  private cancelDownload(page: FixturePage, command: CommandEnvelope): LocalNativeFixtureResult {
    const params = asRecord(command.params);
    const downloadId = requireString(params.downloadId, "downloadId");
    if (!page.downloads.delete(downloadId)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Download is unavailable or already handled");
    }
    return {
      eventCursor: this.emit(page.spaceId, command.expectedRuntimeGeneration, "download.failed", {
        pageId: page.pageId,
        documentGeneration: page.documentGeneration,
        downloadId,
        errorCode: "CANCELLED"
      })
    };
  }

  private emit<TType extends BrowserEventType>(
    spaceId: string,
    runtimeGeneration: number,
    type: TType,
    payload: BrowserEventPayloadMap[TType]
  ): number {
    const event = this.events.append({
      spaceId,
      type,
      payload,
      runtimeGeneration,
      createdAtMs: this.nowMs()
    }) as BrowserEvent<TType>;
    for (const listener of this.listeners) {
      try {
        listener(event as unknown as BrowserEvent);
      } catch {
        // A test observer cannot turn an already-applied fixture event into a failure.
      }
    }
    return event.cursor;
  }

  private allocateId(prefix: string): string {
    const id = prefix + "-" + String(this.nextSurfaceId);
    this.nextSurfaceId += 1;
    return id;
  }
}

function snapshot(page: FixturePage): LocalNativePageSnapshot {
  return {
    spaceId: page.spaceId,
    pageId: page.pageId,
    documentGeneration: page.documentGeneration,
    url: page.url,
    title: page.title,
    lifecycleState: page.lifecycleState,
    values: Object.fromEntries(page.values),
    pendingDialogIds: [...page.dialogs.keys()],
    pendingChooserIds: [...page.choosers.keys()],
    pendingDownloadIds: [...page.downloads.keys()],
    savedDownloadIds: [...page.savedDownloadIds],
    uploadedFileGrantIds: [...page.uploadedFileGrantIds]
  };
}

function pageKey(spaceId: string, pageId: string): string {
  return spaceId + "\u0000" + pageId;
}

function selectorKey(value: unknown): string {
  if (typeof value === "string") {
    return value;
  }
  if (typeof value !== "object" || value === null || Array.isArray(value)) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Fixture selector is invalid");
  }
  const selector = value as Record<string, unknown>;
  const kind = requireString(selector.kind, "selector.kind");
  if (kind === "role") {
    const role = requireString(selector.role, "selector.role");
    return "role:" + role + (selector.name === undefined ? "" : "[name=" + String(selector.name) + "]");
  }
  if (kind !== "ref" && kind !== "text" && kind !== "css") {
    throw new ContractErrorException("INVALID_ARGUMENT", "Fixture selector kind is invalid");
  }
  return kind + ":" + requireString(selector.value, "selector.value");
}

function asRecord(value: unknown): Record<string, unknown> {
  if (typeof value !== "object" || value === null || Array.isArray(value)) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Command params must be an object");
  }
  return value as Record<string, unknown>;
}

function requireString(value: unknown, field: string): string {
  if (typeof value !== "string" || value.trim().length === 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
  return value;
}

function assertIdentifier(value: string, field: string): void {
  requireString(value, field);
}

function assertGeneration(value: number, field: string): void {
  if (!Number.isInteger(value) || value < 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must be a non-negative integer");
  }
}

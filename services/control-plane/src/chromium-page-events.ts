import {
  ContractErrorException,
  EventLog,
  type BrowserEventPayloadMap,
  type BrowserEventType,
  type DialogAction,
  type DialogKind,
  type EventReplayResult,
  type ViewerDialog
} from "@cloud-chrome/contracts";

type Payload = BrowserEventPayloadMap[BrowserEventType];

export interface ChromiumEventScope {
  spaceId: string;
  runtimeGeneration: number;
}

export interface ChromiumEventPage {
  pageId: string;
  sessionId: string;
  documentGeneration: number;
}

interface PendingDialog {
  id: string;
  sessionId: string;
  documentGeneration: number;
  kind: DialogKind;
  message: string;
  defaultPrompt: string;
  responding: boolean;
}

/** Per-runtime, short-lived event history. Prompt responses are not recorded. */
export class ChromiumPageEvents {
  private readonly events: EventLog<Payload> | undefined;
  private readonly pending = new Map<string, PendingDialog>();

  constructor(scope?: ChromiumEventScope) {
    if (scope !== undefined) {
      this.events = new EventLog({ ...scope, maxRecords: 128 });
    }
  }

  read(params: unknown): EventReplayResult<Payload> {
    const cursor = record(params)?.afterCursor;
    if (typeof cursor !== "number" || !Number.isSafeInteger(cursor) || cursor < 0) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Invalid browser event cursor");
    }
    if (this.events === undefined) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Browser event history is unavailable");
    }
    if (cursor > this.events.latestCursor) {
      throw new ContractErrorException("RESYNC_REQUIRED", "The browser event cursor is from another runtime");
    }
    return this.events.replay(cursor);
  }

  popup(opener: ChromiumEventPage, popupPageId: string, url: string): void {
    this.events?.append("popup.opened", {
      pageId: opener.pageId,
      documentGeneration: opener.documentGeneration,
      openerPageId: opener.pageId,
      popupPageId,
      url: url.slice(0, 4_096)
    });
  }

  opened(page: ChromiumEventPage, params: Record<string, unknown> | undefined): void {
    const type = params?.type;
    if (type !== "alert" && type !== "confirm" && type !== "prompt" && type !== "beforeunload") {
      return;
    }
    const dialog: PendingDialog = {
      id: crypto.randomUUID(),
      sessionId: page.sessionId,
      documentGeneration: page.documentGeneration,
      kind: type,
      message: typeof params?.message === "string" ? params.message.slice(0, 4_096) : "",
      defaultPrompt: typeof params?.defaultPrompt === "string" ? params.defaultPrompt.slice(0, 1_024) : "",
      responding: false
    };
    this.pending.set(page.pageId, dialog);
    const defaultValue = params?.defaultPrompt;
    this.events?.append("dialog.opened", {
      pageId: page.pageId,
      documentGeneration: page.documentGeneration,
      dialogId: dialog.id,
      kind: type,
      message: typeof params?.message === "string" ? params.message.slice(0, 4_096) : "",
      ...(type !== "prompt" || typeof defaultValue !== "string"
        ? {} : { defaultValue: defaultValue.slice(0, 1_024) })
    });
  }

  closed(page: ChromiumEventPage, params: Record<string, unknown> | undefined): void {
    const dialog = this.pending.get(page.pageId);
    if (dialog === undefined || dialog.sessionId !== page.sessionId) {
      return;
    }
    this.pending.delete(page.pageId);
    this.events?.append("dialog.closed", {
      pageId: page.pageId,
      documentGeneration: dialog.documentGeneration,
      dialogId: dialog.id,
      action: params?.result === true ? "accept" : "dismiss"
    });
  }

  /** The dialog open on a page now, if any. */
  current(pageId: string): ViewerDialog | null {
    const dialog = this.pending.get(pageId);
    return dialog === undefined ? null : {
      dialogId: dialog.id, kind: dialog.kind, message: dialog.message, defaultPrompt: dialog.defaultPrompt
    };
  }

  invalidate(pageId: string): void {
    this.pending.delete(pageId);
  }

  async respond(
    page: ChromiumEventPage,
    action: DialogAction,
    params: unknown,
    fence: () => void,
    send: (fields: { accept: boolean; promptText?: string }) => Promise<unknown>
  ): Promise<void> {
    const input = record(params);
    const pending = this.pending.get(page.pageId);
    if (pending === undefined || pending.id !== input?.dialogId ||
      pending.sessionId !== page.sessionId || pending.documentGeneration !== page.documentGeneration ||
      pending.responding) {
      throw new ContractErrorException("REF_STALE", "The requested dialog is no longer pending on this page");
    }
    const promptText = input?.promptText;
    if (promptText !== undefined && (action !== "accept" || pending.kind !== "prompt" ||
      typeof promptText !== "string" || promptText.length > 1_024)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Only a prompt accepts bounded response text");
    }
    fence();
    pending.responding = true;
    try {
      await send({ accept: action === "accept", ...(promptText === undefined ? {} : { promptText }) });
    } catch {
      throw new ContractErrorException("OUTCOME_UNKNOWN", "Chromium may have acted on the dialog");
    }
  }
}

function record(value: unknown): Record<string, unknown> | undefined {
  return value !== null && typeof value === "object" && !Array.isArray(value)
    ? value as Record<string, unknown>
    : undefined;
}

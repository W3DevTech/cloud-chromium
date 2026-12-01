import type { EventRecord } from "./events";

export type BrowserEventType =
  | "popup.opened"
  | "dialog.opened"
  | "dialog.closed"
  | "file_chooser.opened"
  | "download.started"
  | "download.completed"
  | "download.failed";

export type DialogKind = "alert" | "confirm" | "prompt" | "beforeunload";
export type DialogAction = "accept" | "dismiss";

export interface BrowserEventContext {
  pageId: string;
  documentGeneration: number;
}

export interface BrowserEventPayloadMap {
  "popup.opened": BrowserEventContext & {
    openerPageId: string;
    popupPageId: string;
    url: string;
  };
  "dialog.opened": BrowserEventContext & {
    dialogId: string;
    kind: DialogKind;
    message: string;
    defaultValue?: string;
  };
  "dialog.closed": BrowserEventContext & {
    dialogId: string;
    action: DialogAction;
    promptText?: string;
  };
  "file_chooser.opened": BrowserEventContext & {
    chooserId: string;
    multiple: boolean;
    accept?: readonly string[];
  };
  "download.started": BrowserEventContext & {
    downloadId: string;
    suggestedFilename: string;
    totalBytes?: number;
  };
  "download.completed": BrowserEventContext & {
    downloadId: string;
    artifactId: string;
    suggestedFilename: string;
    bytes: number;
  };
  "download.failed": BrowserEventContext & {
    downloadId: string;
    errorCode: string;
  };
}

export type BrowserEvent<TType extends BrowserEventType = BrowserEventType> = {
  [TEventType in TType]: EventRecord<BrowserEventPayloadMap[TEventType]> & {
    type: TEventType;
  };
}[TType];

export function isBrowserEventType(value: string): value is BrowserEventType {
  return [
    "popup.opened",
    "dialog.opened",
    "dialog.closed",
    "file_chooser.opened",
    "download.started",
    "download.completed",
    "download.failed"
  ].includes(value);
}

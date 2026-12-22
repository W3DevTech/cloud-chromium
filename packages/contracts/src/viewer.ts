/** Version 2 of the viewer commands; `page.viewer_state` reports it as `viewerProtocol`. */
export const VIEWER_PROTOCOL = 2;
export const VIEWER_MAX_INPUT_EVENTS = 32;
export const VIEWER_MAX_STATE_WAIT_MS = 20_000;

export type ViewerMouseButton = "none" | "left" | "middle" | "right" | "back" | "forward";

/**
 * One event of `page.viewer_input {type:"events", seq, viewportRevision, events}`.
 * `x` and `y` are fractions (0 up to 1) of the frame picture. `modifiers` and
 * `buttons` are the DevTools bit fields (Alt 1, Ctrl 2, Meta 4, Shift 8;
 * left 1, right 2, middle 4, back 8, forward 16).
 */
export type ViewerInputEvent =
  | {
      type: "mouse"; action: "move" | "down" | "up"; x: number; y: number;
      button?: ViewerMouseButton; buttons?: number; clickCount?: number; modifiers?: number;
    }
  | { type: "wheel"; x: number; y: number; deltaX: number; deltaY: number; modifiers?: number }
  | {
      type: "key"; action: "down" | "up"; key: string; code: string; windowsVirtualKeyCode: number;
      location?: number; modifiers?: number; text?: string; commands?: string[];
    }
  | { type: "text"; text: string }
  | { type: "release" };

export interface ViewerHistoryEntry { id: number; url: string; title: string }

/** A tab the watched page opened; repeated until its `openId` is sent in `ackOpenIds`. */
export interface ViewerOpenedPage { openId: string; pageId: string; url: string; foreground: boolean }

export interface ViewerDialog {
  dialogId: string;
  kind: "alert" | "confirm" | "prompt" | "beforeunload";
  message: string;
  defaultPrompt: string;
}

export interface ViewerStateV2 {
  viewerProtocol: typeof VIEWER_PROTOCOL;
  stateRevision: number;
  viewportRevision: number;
  /** Highest input `seq` applied on this page; a new client continues above it. */
  inputSeq: number;
  history: { index: number; entries: ViewerHistoryEntry[] };
  opened: ViewerOpenedPage[];
  dialog: ViewerDialog | null;
  /** Downloads the page started in this runtime; a viewer says that it cannot show them. */
  downloads: number;
  cursor: string;
  editable: boolean;
  deviceScaleFactor: number;
}

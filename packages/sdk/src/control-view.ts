import {
  ContractErrorException,
  validateControlView,
  type ControlView
} from "@cloud-chrome/contracts";
import { HttpCommandTransportError, type FetchLike } from "./http-transport";

/** What the product gateway's `/product/control/view` answers. */
export interface ControlViewReading {
  controlView: ControlView;
  /** True while a window of the Space reports that someone is looking at the agent. */
  watched: boolean;
}

export interface ReadControlViewOptions {
  /** Return as soon as the view's sequence is greater than this (long poll). */
  sinceSequence?: number;
  /** Longest wait for a change in milliseconds; the server caps it at 25 s. */
  waitMs?: number;
  signal?: AbortSignal;
}

export interface ControlViewClientOptions {
  /** The command endpoint the client already uses, for example `https://host/product/commands`. */
  endpoint: string;
  fetch?: FetchLike;
}

const COMMANDS_SUFFIX = "/product/commands";
const VIEW_PATH = "/product/control/view";

/**
 * The URL of the control view route that belongs to a command endpoint, or
 * `undefined` when the endpoint does not offer one. Only the product gateway
 * (`.../product/commands`) has a control view; the operator endpoint
 * (`/commands`) has none and its Spaces have no view to read.
 */
export function controlViewUrl(endpoint: string): string | undefined {
  let url: URL;
  try {
    url = new URL(endpoint);
  } catch {
    return undefined;
  }
  if (!url.pathname.endsWith(COMMANDS_SUFFIX)) {
    return undefined;
  }
  url.pathname = url.pathname.slice(0, url.pathname.length - COMMANDS_SUFFIX.length) + VIEW_PATH;
  url.search = "";
  url.hash = "";
  return url.href;
}

/**
 * Reads the control view of a Space: who is in control (the agent, the person,
 * a takeover under way, or a hand back the agent has not looked at yet), the
 * lease epoch the view is synchronised with, and the Task name and last action
 * the browser shows. Any member who can observe the Space may read it, the agent
 * included. The call changes nothing.
 */
export class ControlViewClient {
  private readonly url: string | undefined;
  private readonly fetcher: FetchLike;

  constructor(options: ControlViewClientOptions) {
    this.url = controlViewUrl(options.endpoint);
    this.fetcher = options.fetch ?? ((input, init) => globalThis.fetch(input, init));
  }

  /** False for an endpoint without a control view (the operator endpoint). */
  get supported(): boolean {
    return this.url !== undefined;
  }

  async read(spaceId: string, options: ReadControlViewOptions = {}): Promise<ControlViewReading> {
    if (this.url === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "This endpoint has no control view");
    }
    if (typeof spaceId !== "string" || spaceId.trim().length === 0) {
      throw new ContractErrorException("INVALID_ARGUMENT", "spaceId must not be empty");
    }
    const body = {
      spaceId,
      ...(options.sinceSequence === undefined ? {} : { sinceSequence: options.sinceSequence }),
      ...(options.waitMs === undefined ? {} : { waitMs: options.waitMs })
    };
    const response = await this.fetcher(this.url, {
      method: "POST",
      headers: { accept: "application/json", "content-type": "application/json" },
      body: JSON.stringify(body),
      ...(options.signal === undefined ? {} : { signal: options.signal })
    });
    if (!response.ok) {
      let detail: unknown;
      try {
        detail = await response.json();
      } catch {
        detail = undefined;
      }
      throw new HttpCommandTransportError(response.status, detail);
    }
    let payload: unknown;
    try {
      payload = await response.json();
    } catch {
      throw new ContractErrorException("INVALID_ARGUMENT", "Control view response is not valid JSON");
    }
    const value = typeof payload === "object" && payload !== null ? payload as Record<string, unknown> : {};
    const view = value.controlView as ControlView | undefined;
    try {
      validateControlView(view as ControlView);
    } catch {
      throw new ContractErrorException("INVALID_ARGUMENT", "Control view response is invalid");
    }
    return { controlView: view as ControlView, watched: value.watched === true };
  }
}

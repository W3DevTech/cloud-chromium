import type { CommandEnvelope, ControlView } from "../../../../packages/contracts/src";
import { ControlViewClient, HttpCommandTransportError } from "../../../../packages/sdk/src";
import { McpToolError } from "./errors";

export type AuthorizedFetch = (url: string | URL, init?: RequestInit) => Promise<Response>;

export interface SpaceInfo {
  spaceId: string;
  epoch: number;
  runtimeGeneration: number;
  running: boolean;
  /** Who holds the Space's lease right now ("agent" or "human"), when the listing says. */
  leaseHolder?: string;
}

const MAX_SCREENSHOT_BYTES = 8 * 1024 * 1024;

function isRecord(value: unknown): value is Record<string, unknown> {
  return value !== null && typeof value === "object" && !Array.isArray(value);
}

/**
 * The control plane's plain HTTP routes next to the command endpoint: listing
 * and creating Spaces, and screenshots. Both the operator endpoint
 * (/commands) and the product endpoint (/product/commands) are supported.
 */
export class ControlPlane {
  readonly product: boolean;
  /** True for a browser on this computer, reached over its Unix socket (see local-connection.ts). */
  readonly local: boolean;
  private readonly views: ControlViewClient;

  constructor(
    readonly commandUrl: URL,
    private readonly authorizedFetch: AuthorizedFetch,
    options: { local?: boolean } = {}
  ) {
    this.local = options.local === true;
    this.product = commandUrl.pathname === "/product/commands";
    this.views = new ControlViewClient({
      endpoint: commandUrl.href,
      fetch: (url, init) => authorizedFetch(url, init)
    });
  }

  /**
   * The control view of a Space (who is in control, the lease epoch), or
   * `undefined` when this endpoint has none: only the product gateway
   * (/product/commands) offers it, the operator endpoint does not.
   */
  async controlView(
    spaceId: string, signal?: AbortSignal, hold?: { sinceSequence: number; waitMs: number }
  ): Promise<ControlView | undefined> {
    if (!this.views.supported) return undefined;
    try {
      return (await this.views.read(spaceId, { ...hold, ...(signal === undefined ? {} : { signal }) })).controlView;
    } catch (error) {
      if (error instanceof HttpCommandTransportError && [404, 405, 501].includes(error.status)) return undefined;
      throw error;
    }
  }

  private url(path: string): URL {
    return new URL(path, this.commandUrl);
  }

  private async json(response: Response, what: string): Promise<unknown> {
    if (response.status === 401) {
      throw new McpToolError("ENDPOINT_REJECTED", what + " failed: the credentials were rejected (HTTP 401).",
        "Sign in again or check CLOUD_CHROME_AUTH_TOKEN.");
    }
    if (response.status === 403) {
      throw new McpToolError("NOT_AUTHORIZED", what + " failed: this account may not do that (HTTP 403).");
    }
    if (response.status === 404 || response.status === 405 || response.status === 501) {
      throw new McpToolError("UNSUPPORTED_ENDPOINT", what + " is not offered by this control plane (HTTP " + response.status + ").",
        "Pass the Space explicitly with CLOUD_CHROME_SPACE_ID, CLOUD_CHROME_EPOCH and CLOUD_CHROME_RUNTIME_GENERATION.");
    }
    if (!response.ok) {
      throw new McpToolError("ENDPOINT_REJECTED", what + " failed: the control plane answered HTTP " + response.status + ".");
    }
    try {
      return await response.json();
    } catch {
      throw new McpToolError("ENDPOINT_REJECTED", what + " failed: the control plane did not answer with JSON.");
    }
  }

  private parseSpace(value: unknown): SpaceInfo | undefined {
    if (!isRecord(value)) return undefined;
    const spaceId = typeof value.spaceId === "string" ? value.spaceId : typeof value.id === "string" ? value.id : undefined;
    const lease = isRecord(value.lease) ? value.lease : undefined;
    const epoch = typeof lease?.epoch === "number" ? lease.epoch : undefined;
    const runtimeGeneration = typeof value.runtimeGeneration === "number" ? value.runtimeGeneration
      : typeof lease?.runtimeGeneration === "number" ? lease.runtimeGeneration : undefined;
    if (spaceId === undefined || epoch === undefined || runtimeGeneration === undefined) return undefined;
    const running = value.runtimeState === "running" ||
      (value.runtimeState === undefined && value.lifecycleState === "active");
    const holder = typeof lease?.holder === "string" ? lease.holder : undefined;
    return { spaceId, epoch, runtimeGeneration, running, ...(holder === undefined ? {} : { leaseHolder: holder }) };
  }

  async listSpaces(signal?: AbortSignal): Promise<SpaceInfo[]> {
    const response = await this.authorizedFetch(this.url(this.product ? "/product/spaces" : "/spaces"), { signal });
    const body = await this.json(response, "Listing Spaces");
    if (!Array.isArray(body)) {
      throw new McpToolError("ENDPOINT_REJECTED", "Listing Spaces failed: the control plane answered with an unexpected shape.");
    }
    return body.map((entry) => this.parseSpace(entry)).filter((entry): entry is SpaceInfo => entry !== undefined);
  }

  async createSpace(signal?: AbortSignal): Promise<SpaceInfo> {
    const response = await this.authorizedFetch(this.url(this.product ? "/product/spaces/create" : "/spaces"), {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: "{}",
      signal
    });
    const space = this.parseSpace(await this.json(response, "Creating a Space"));
    if (space === undefined) {
      throw new McpToolError("ENDPOINT_REJECTED", "Creating a Space failed: the control plane answered with an unexpected shape.");
    }
    return space;
  }

  async openRuntime(spaceId: string, signal?: AbortSignal): Promise<SpaceInfo> {
    const response = await this.authorizedFetch(
      this.url(this.product ? "/product/runtime" : "/spaces/" + encodeURIComponent(spaceId) + "/runtime"), {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify(this.product ? { spaceId, action: "open" } : { action: "open" }),
        signal
      });
    const space = this.parseSpace(await this.json(response, "Opening the Space's browser"));
    if (space === undefined) {
      throw new McpToolError("ENDPOINT_REJECTED", "Opening the Space's browser failed: unexpected answer.");
    }
    return space;
  }

  /** Runs a page.screenshot command on the screenshot route and returns the PNG bytes. */
  async screenshot(command: CommandEnvelope, signal?: AbortSignal): Promise<{ bytes: Uint8Array; mimeType: string }> {
    const response = await this.authorizedFetch(this.url("/screenshot"), {
      method: "POST",
      headers: { "content-type": "application/json", accept: "image/png" },
      body: JSON.stringify(command),
      signal
    });
    if ([401, 403, 404, 405, 501].includes(response.status)) {
      throw new McpToolError("UNSUPPORTED_ENDPOINT",
        "Screenshots are not available through this endpoint (HTTP " + response.status + ").",
        this.product
          ? "The product gateway does not expose screenshots yet; use page_snapshot, or run against an operator endpoint (CLOUD_CHROME_AUTH_TOKEN with /commands)."
          : "The control plane needs a real Chromium runtime for screenshots.");
    }
    const type = response.headers.get("content-type") ?? "";
    if (!response.ok || !type.startsWith("image/")) {
      let receipt: unknown;
      try { receipt = await response.json(); } catch { receipt = undefined; }
      const code = isRecord(receipt) && typeof receipt.errorCode === "string" ? receipt.errorCode : undefined;
      throw new McpToolError(code === "REF_STALE" || code === "LEASE_STALE" || code === "RUNTIME_REPLACED" ? code : "ENDPOINT_REJECTED",
        "The screenshot did not complete" + (code === undefined ? " (HTTP " + response.status + ")." : " (" + code + ")."));
    }
    const bytes = new Uint8Array(await response.arrayBuffer());
    if (bytes.byteLength > MAX_SCREENSHOT_BYTES) {
      throw new McpToolError("INVALID_INPUT", "The screenshot is " + bytes.byteLength + " bytes, over the " + MAX_SCREENSHOT_BYTES + " byte limit.",
        "Scroll to the part you need or use page_snapshot.");
    }
    return { bytes, mimeType: type.split(";")[0]!.trim() };
  }
}

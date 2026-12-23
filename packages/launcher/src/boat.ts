/** The part of the boat.dev API the launcher uses. */
export interface BoatSandbox {
  id: string;
  /** provisioning, provisioned, cloning, ready, idle, running, archiving, archived or error. */
  state: string;
}

export interface BoatCreateInput {
  /** Saved snapshot name to create from. */
  from: string;
  idempotencyKey: string;
  type: "small" | "default" | "large";
  labels: Record<string, string>;
  /** Auto-stop backstop; the launcher's idle stop normally comes first. */
  ttlSeconds: number;
}

export interface BoatCommand {
  command: string;
  env?: Record<string, string>;
  user?: string;
  detached?: boolean;
  timeoutSeconds?: number;
}

export interface BoatCommandResult {
  exitCode: number;
  stdout: string;
  stderr: string;
}

export interface BoatApi {
  create(input: BoatCreateInput): Promise<BoatSandbox>;
  get(sandboxId: string): Promise<BoatSandbox | undefined>;
  resume(sandboxId: string): Promise<void>;
  stop(sandboxId: string): Promise<void>;
  run(sandboxId: string, command: BoatCommand): Promise<void>;
  /** Delete the sandbox and its disk. A sandbox that is already gone is not an error. */
  delete(sandboxId: string): Promise<void>;
  /** Expose a port publicly and return its HTTPS origin. */
  host(sandboxId: string, port: number): Promise<string>;
}

export const READY_STATES: ReadonlySet<string> = new Set(["ready", "idle", "running"]);
export const BOOTING_STATES: ReadonlySet<string> = new Set(["provisioning", "provisioned", "cloning"]);

export class BoatApiError extends Error {
  constructor(readonly status: number, readonly code: string, message: string) {
    super(message);
    this.name = "BoatApiError";
  }
}

export interface BoatHttpClientOptions {
  apiKey: string;
  baseUrl?: string;
  fetch?: typeof fetch;
  timeoutMs?: number;
}

export class BoatHttpClient implements BoatApi {
  private readonly baseUrl: string;
  private readonly fetchImpl: typeof fetch;
  private readonly timeoutMs: number;

  constructor(private readonly options: BoatHttpClientOptions) {
    if (!options.apiKey) {
      throw new Error("boat_api_key_required");
    }
    this.baseUrl = (options.baseUrl ?? "https://boat.dev/api/v1").replace(/\/$/, "");
    this.fetchImpl = options.fetch ?? fetch;
    this.timeoutMs = options.timeoutMs ?? 20_000;
  }

  async create(input: BoatCreateInput): Promise<BoatSandbox> {
    const body = await this.request("POST", "/sandboxes", {
      from: input.from, type: input.type, noEnv: true, labels: input.labels, ttlSeconds: input.ttlSeconds
    }, { "idempotency-key": input.idempotencyKey });
    return sandbox(body);
  }

  async get(sandboxId: string): Promise<BoatSandbox | undefined> {
    try {
      return sandbox(await this.request("GET", "/sandboxes/" + id(sandboxId)));
    } catch (error) {
      if (error instanceof BoatApiError && error.status === 404) {
        return undefined;
      }
      throw error;
    }
  }

  async resume(sandboxId: string): Promise<void> {
    await this.request("POST", "/sandboxes/" + id(sandboxId) + "/resume", {});
  }

  async stop(sandboxId: string): Promise<void> {
    await this.request("POST", "/sandboxes/" + id(sandboxId) + "/stop", {});
  }

  async delete(sandboxId: string): Promise<void> {
    try {
      // boat refuses DELETE (409 delete_confirmation_required) unless the exact id is confirmed.
      const target = id(sandboxId);
      await this.request("DELETE", "/sandboxes/" + target, undefined, { "x-ascii-confirm-delete": target });
    } catch (error) {
      if (!(error instanceof BoatApiError && error.status === 404)) {
        throw error;
      }
    }
  }

  async run(sandboxId: string, command: BoatCommand): Promise<void> {
    await this.request("POST", "/sandboxes/" + id(sandboxId) + "/commands", command);
  }

  /** Run a command and wait for its output. Used by operator scripts, not by the launcher. */
  async exec(sandboxId: string, command: BoatCommand & { stdin?: string }): Promise<BoatCommandResult> {
    const body = await this.request("POST", "/sandboxes/" + id(sandboxId) + "/commands", command);
    const result = (typeof body === "object" && body !== null ? body : {}) as { exitCode?: unknown; stdout?: unknown; stderr?: unknown };
    if (typeof result.exitCode !== "number") {
      throw new BoatApiError(502, "command_without_exit_code", "boat did not return an exit code");
    }
    return { exitCode: result.exitCode, stdout: String(result.stdout ?? ""), stderr: String(result.stderr ?? "") };
  }

  async host(sandboxId: string, port: number): Promise<string> {
    const body = await this.request("POST", "/sandboxes/" + id(sandboxId) + "/host",
      { port, public: true, localhost: true, title: "CloudChromium worker" });
    const url = typeof body === "object" && body !== null ? (body as { url?: unknown }).url : undefined;
    if (typeof url !== "string") {
      throw new BoatApiError(502, "host_without_url", "boat did not return a URL");
    }
    const parsed = new URL(url);
    if (parsed.protocol !== "https:" || !parsed.hostname.endsWith(".on.boat.dev")) {
      throw new BoatApiError(502, "unexpected_host_url", "boat returned an unexpected URL");
    }
    return parsed.origin;
  }

  private async request(
    method: string, path: string, body?: unknown, headers: Record<string, string> = {}
  ): Promise<unknown> {
    const response = await this.fetchImpl(this.baseUrl + path, {
      method,
      headers: {
        authorization: "Bearer " + this.options.apiKey,
        ...(body === undefined ? {} : { "content-type": "application/json" }),
        ...headers
      },
      ...(body === undefined ? {} : { body: JSON.stringify(body) }),
      signal: AbortSignal.timeout(this.timeoutMs)
    });
    const text = await response.text();
    let parsed: unknown;
    try {
      parsed = text ? JSON.parse(text) : undefined;
    } catch {
      parsed = undefined;
    }
    if (!response.ok) {
      const error = typeof parsed === "object" && parsed !== null ? parsed as { error?: unknown; code?: unknown } : {};
      const code = typeof error.error === "string" ? error.error : typeof error.code === "string" ? error.code : "http_" + response.status;
      throw new BoatApiError(response.status, code, method + " " + path.replace(/bx_\w+/, "bx_…") + " failed: " + code);
    }
    return parsed;
  }
}

function id(sandboxId: string): string {
  if (!/^bx_[a-z0-9]{6,32}$/.test(sandboxId)) {
    throw new Error("invalid_sandbox_id");
  }
  return sandboxId;
}

function sandbox(body: unknown): BoatSandbox {
  const value = typeof body === "object" && body !== null ? (body as { sandbox?: unknown }).sandbox : undefined;
  const record = typeof value === "object" && value !== null ? value as { id?: unknown; state?: unknown } : {};
  if (typeof record.id !== "string" || typeof record.state !== "string") {
    throw new BoatApiError(502, "unexpected_sandbox", "boat returned an unexpected sandbox");
  }
  return { id: record.id, state: record.state };
}

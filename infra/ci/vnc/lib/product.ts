import { existsSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { OpenIdLoginProvider, type LoginStart, type ProductSession } from "../../../../packages/identity/src";
import { readNativeBridgeSecretFile } from "../../../../services/control-plane/src/native-bridge-secret";
import { authorizeDex, dexCallback, redirectUri, type FixtureLogin } from "../../../../tests/fixtures/dex-login";
import type { ControlPlaneLog } from "./events";

/**
 * Access to the private native-login fixture that infra/ci/start-native-login-fixture.sh
 * provisions (Go Dex issuer, TLS gateway, control plane, fixture page). Nothing
 * here prints a credential, session id or bearer value.
 */
export interface FixtureConfig {
  stateDir: string;
  issuer: URL;
  productOrigin: string;
  fixtureUrl: string;
  spkiPins: string;
  bridgeTokenFile: string;
  controlPlaneLog: string;
  logins: FixtureLogin[];
  /** Literal secret values for the redaction pass: never log these. */
  secretValues: string[];
}

export function parseEnvFile(text: string): Record<string, string> {
  const values: Record<string, string> = {};
  for (const line of text.split("\n")) {
    const match = /^([A-Z][A-Z0-9_]*)=(.*)$/.exec(line.trim());
    if (match) values[match[1]!] = match[2]!;
  }
  return values;
}

/** Returns undefined when the fixture is not running, so the tour can record `fixture_unavailable`. */
export function loadFixture(stateDir: string): FixtureConfig | undefined {
  const clientEnv = join(stateDir, "client.env");
  const credentials = join(stateDir, "dex", "credentials.json");
  if (!existsSync(clientEnv) || !existsSync(credentials)) return undefined;
  const env = parseEnvFile(readFileSync(clientEnv, "utf8"));
  const issuerText = env.CLOUD_CHROME_TEST_DEX_ISSUER;
  const productOrigin = env.CLOUD_CHROME_TEST_PRODUCT_ORIGIN;
  const remote = env.CLOUD_CHROME_TEST_REMOTE_URL;
  const pins = env.CLOUD_CHROME_TEST_CERT_SPKI_PINS;
  if (!issuerText || !productOrigin || !remote || !pins) return undefined;
  const logins = JSON.parse(readFileSync(credentials, "utf8")) as FixtureLogin[];
  return {
    stateDir,
    issuer: new URL(issuerText),
    productOrigin,
    fixtureUrl: remote,
    spkiPins: pins,
    bridgeTokenFile: join(stateDir, "native-bridge.token"),
    controlPlaneLog: join(stateDir, "logs", "control-plane.log"),
    logins,
    secretValues: logins.flatMap((login) => [login.password, login.email]),
  };
}

export interface LeaseView {
  holder: "human" | "agent" | "unowned" | string;
  epoch: number;
  runtimeGeneration: number;
}

export interface ProductSpaceView {
  id: string;
  location?: string;
  lease?: LeaseView;
}

/** Bearer-authenticated JSON client for the fixture's HTTPS gateway (trusted through NODE_EXTRA_CA_CERTS). */
export class ProductApi {
  constructor(private readonly config: FixtureConfig) {}

  private async request<T>(path: string, init: { method: "GET" | "POST"; body?: object; sessionId?: string; bridge?: boolean }): Promise<{ status: number; body: T }> {
    const headers: Record<string, string> = {};
    if (init.body) headers["content-type"] = "application/json";
    if (init.sessionId) headers.authorization = `Bearer ${init.sessionId}`;
    if (init.bridge) headers["x-cloud-chrome-native-bridge"] = readNativeBridgeSecretFile(this.config.bridgeTokenFile);
    const response = await fetch(new URL(path, this.config.productOrigin), {
      method: init.method,
      headers,
      ...(init.body ? { body: JSON.stringify(init.body) } : {}),
      redirect: "error",
      credentials: "omit",
      signal: AbortSignal.timeout(60_000),
    });
    const body = (await response.json().catch(() => undefined)) as T;
    return { status: response.status, body };
  }

  async authenticate(login: FixtureLogin): Promise<ProductSession> {
    const flow = await this.request<LoginStart>("/product/login/start", { method: "POST", body: { redirectUri: redirectUri.href } });
    if (flow.status !== 201) throw new Error(`product login start returned ${flow.status}`);
    const callback = dexCallback(flow.body, await authorizeDex(flow.body, login, this.config.issuer));
    const session = await this.request<ProductSession>("/product/login/complete", { method: "POST", body: callback });
    if (session.status !== 201) throw new Error(`product login complete returned ${session.status}`);
    return session.body;
  }

  async createNativeSpace(sessionId: string): Promise<{ spaceId: string; lease: LeaseView }> {
    const created = await this.request<{ spaceId: string; lease: LeaseView }>("/product/native-spaces/create", {
      method: "POST", body: {}, sessionId, bridge: true,
    });
    if (created.status !== 201) throw new Error(`native Space creation returned ${created.status}`);
    return created.body;
  }

  async listSpaces(sessionId: string): Promise<ProductSpaceView[]> {
    const listed = await this.request<ProductSpaceView[]>("/product/spaces", { method: "GET", sessionId });
    if (listed.status !== 200) throw new Error(`Space list returned ${listed.status}`);
    return listed.body;
  }

  async grantAgent(sessionId: string, spaceId: string, subjectId: string): Promise<void> {
    const granted = await this.request("/product/membership", {
      method: "POST", sessionId, body: { spaceId, subjectId, operation: "grant-agent" },
    });
    if (granted.status !== 200) throw new Error(`agent grant returned ${granted.status}`);
  }

  /** delegate or takeover, fenced by the epoch and runtime generation the caller last observed. */
  async control(sessionId: string, input: {
    spaceId: string; operation: "delegate" | "takeover"; subjectId?: string; expectedEpoch: number; expectedRuntimeGeneration: number;
  }): Promise<LeaseView> {
    const result = await this.request<LeaseView>("/product/control", {
      method: "POST", sessionId, body: { ...input, transitionId: crypto.randomUUID() },
    });
    if (result.status !== 200) throw new Error(`${input.operation} returned ${result.status}`);
    return result.body;
  }

  async logout(sessionId: string): Promise<void> {
    await this.request("/product/logout", { method: "POST", sessionId, body: {} }).catch(() => undefined);
  }
}

/** Subject id of a fixture account, resolved the same way services/auth-server/fixture-owner.ts does. */
export async function fixtureSubject(config: FixtureConfig, index: number): Promise<string> {
  const login = config.logins[index];
  if (!login) throw new Error("fixture account missing");
  const provider = await OpenIdLoginProvider.discover({ issuer: config.issuer, clientId: "cloud-chromium", redirectUri });
  const start = await provider.beginLogin({ redirectUri: redirectUri.href });
  const user = await provider.completeLogin(dexCallback(start, await authorizeDex(start, login, config.issuer)));
  await provider.revokeSession(user.sessionId);
  return user.subjectId;
}

/** Poll /product/spaces and append a row whenever a Space's lease holder, epoch or runtime generation changes. */
export function startLeasePoller(api: ProductApi, sessionId: string, log: ControlPlaneLog, intervalMs = 1_500): () => void {
  const last = new Map<string, string>();
  let stopped = false;
  const tick = async () => {
    try {
      for (const space of await api.listSpaces(sessionId)) {
        const view = JSON.stringify([space.lease?.holder, space.lease?.epoch, space.lease?.runtimeGeneration, space.location]);
        if (last.get(space.id) !== view) {
          last.set(space.id, view);
          log.append("lease", {
            holder: space.lease?.holder ?? null,
            epoch: space.lease?.epoch ?? null,
            runtimeGeneration: space.lease?.runtimeGeneration ?? null,
            location: space.location ?? null,
          }, space.id);
        }
      }
    } catch (error) {
      log.append("lease", { pollError: error instanceof Error ? error.message.slice(0, 120) : "unknown" });
    }
  };
  const timer = setInterval(() => { if (!stopped) void tick(); }, intervalMs);
  void tick();
  return () => { stopped = true; clearInterval(timer); };
}

/** Copy only whitelisted, non-secret fields of the control plane's JSON stdout records. */
export function copyControlPlaneLog(logPath: string, log: ControlPlaneLog): number {
  if (!existsSync(logPath)) return 0;
  const allowed = ["service", "status", "signal", "runtime", "spaceId", "pageId", "epoch", "runtimeGeneration"];
  let copied = 0;
  for (const line of readFileSync(logPath, "utf8").split("\n")) {
    if (!line.startsWith("{")) continue;
    try {
      const record = JSON.parse(line) as Record<string, unknown>;
      const data = Object.fromEntries(allowed.filter((key) => key in record).map((key) => [key, record[key]]));
      if (Object.keys(data).length > 0) {
        log.append("log", data, typeof record.spaceId === "string" ? record.spaceId : undefined);
        copied += 1;
      }
    } catch {
      // Non-JSON lines are intentionally dropped; they may contain arbitrary text.
    }
  }
  return copied;
}

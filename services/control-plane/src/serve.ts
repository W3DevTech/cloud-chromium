import {
  createStandaloneControlPlaneAsync,
  standaloneConfigFromEnvironment
} from "./standalone-server";
import { productAuthFromEnvironment } from "@cloud-chrome/auth";
import { OpenIdLoginProvider } from "@cloud-chrome/identity";
import { WorkerActivity } from "./activity";
import { LauncherSessionProvider, startLauncherHeartbeat } from "./auth/launcher-session-provider";

export async function runStandaloneServer(
  environment: Record<string, string | undefined> = readEnvironment()
): Promise<void> {
  const config = standaloneConfigFromEnvironment(environment);
  const issuer = environment.CLOUD_CHROME_OIDC_ISSUER;
  const clientId = environment.CLOUD_CHROME_OIDC_CLIENT_ID;
  const redirect = environment.CLOUD_CHROME_OIDC_REDIRECT_URI;
  const launched = await launcherFromEnvironment(environment);
  const accounts = productAuthFromEnvironment(environment);
  let stopHeartbeat: (() => void) | undefined;
  if (launched !== undefined) {
    if (accounts !== undefined || issuer !== undefined || clientId !== undefined || redirect !== undefined) {
      throw new Error("product_identity_accepts_one_of_launcher_accounts_or_oidc");
    }
    if (config.hostname !== "127.0.0.1") {
      throw new Error("product_identity_requires_loopback_listener_behind_tls_gateway");
    }
    const activity = new WorkerActivity();
    config.productIdentityProvider = new LauncherSessionProvider(launched);
    config.activity = activity;
    stopHeartbeat = startLauncherHeartbeat({ ...launched, idleForMs: () => activity.idleForMs() });
  } else if (accounts !== undefined) {
    if (issuer !== undefined || clientId !== undefined || redirect !== undefined) {
      throw new Error("product_identity_accepts_either_accounts_or_oidc");
    }
    if (config.hostname !== "127.0.0.1") {
      throw new Error("product_identity_requires_loopback_listener_behind_tls_gateway");
    }
    config.productIdentityProvider = accounts.provider;
    config.productAuthRoutes = accounts.routes;
  } else if (issuer !== undefined || clientId !== undefined || redirect !== undefined) {
    if (!issuer || !clientId || !redirect || config.hostname !== "127.0.0.1") {
      throw new Error("product_identity_requires_issuer_client_redirect_and_loopback_listener");
    }
    config.productIdentityProvider = await OpenIdLoginProvider.discover({
      issuer: new URL(issuer), clientId, redirectUri: new URL(redirect)
    });
  }
  const instance = await createStandaloneControlPlaneAsync(
    {
      ...config,
      skillDocument: await readSkillDocument()
    }
  );
  console.log(JSON.stringify({
    service: "cloud-chrome-control-plane",
    commandUrl: instance.commandUrl.toString(),
    healthUrl: instance.healthUrl.toString(),
    screenshotUrl: instance.screenshotUrl.toString(),
    viewerSessionUrl: instance.viewerSessionUrl.toString(),
    viewerWebSocketUrl: instance.viewerWebSocketUrl.toString(),
    skillUrl: instance.skillUrl?.toString(),
    streamUrl: new URL("/stream", instance.commandUrl).toString(),
    recordingStartUrl: new URL("/recording/start", instance.commandUrl).toString(),
    recordingStopUrl: new URL("/recording/stop", instance.commandUrl).toString(),
    artifactUrl: new URL("/artifacts/", instance.commandUrl).toString(),
    spacesUrl: instance.spacesUrl?.toString(),
    transfersUrl: instance.transfersUrl?.toString(),
    runtime: instance.runtimeManager === undefined ? "fixture" : "chromium",
    userDataDir: instance.runtime?.userDataDir,
    statePath: instance.statePath,
    cdpPort: instance.runtime?.cdpPort,
    principalId: instance.principalId,
    teamId: instance.teamId,
    spaceId: instance.spaceId,
    pageId: instance.pageId,
    epoch: instance.epoch,
    runtimeGeneration: instance.runtimeGeneration,
    auth: "Bearer token from CLOUD_CHROME_AUTH_TOKEN",
    productIssuer: accounts?.provider.issuer ?? config.productIdentityProvider?.capabilities.issuer,
    launcher: launched?.launcherOrigin,
    sandboxId: launched?.sandboxId
  }));

  let stopping = false;
  const stop = async (signal: string): Promise<void> => {
    if (stopping) {
      return;
    }
    stopping = true;
    stopHeartbeat?.();
    console.log(JSON.stringify({ service: "cloud-chrome-control-plane", signal, status: "stopping" }));
    await instance.stop();
    await accounts?.close();
  };

  const runtimeProcess = (globalThis as {
    process?: { once(signal: string, handler: () => void): void };
  }).process;
  if (runtimeProcess === undefined) {
    await instance.stop();
    throw new Error("process_signal_api_required");
  }
  await new Promise<void>((resolve) => {
    const finish = (signal: string): void => {
      void stop(signal).finally(resolve);
    };
    runtimeProcess.once("SIGINT", () => finish("SIGINT"));
    runtimeProcess.once("SIGTERM", () => finish("SIGTERM"));
  });
}

/**
 * A worker started by the launcher gets its launcher origin, sandbox id and
 * the path of a file holding its per-sandbox secret (never the secret itself
 * in the environment, which browser children inherit).
 */
async function launcherFromEnvironment(environment: Record<string, string | undefined>): Promise<{
  launcherOrigin: string; sandboxId: string; sandboxSecret: string;
} | undefined> {
  const launcherOrigin = environment.CLOUD_CHROME_LAUNCHER_ORIGIN;
  const sandboxId = environment.CLOUD_CHROME_SANDBOX_ID;
  const secretFile = environment.CLOUD_CHROME_SANDBOX_SECRET_FILE;
  if (launcherOrigin === undefined && sandboxId === undefined && secretFile === undefined) {
    return undefined;
  }
  if (environment.CLOUD_CHROME_SANDBOX_SECRET !== undefined) {
    throw new Error("sandbox_secret_must_be_passed_as_a_file");
  }
  if (!launcherOrigin || !sandboxId || !secretFile) {
    throw new Error("launcher_requires_origin_sandbox_id_and_secret_file");
  }
  const bun = (globalThis as { Bun?: { file(path: string): { text(): Promise<string> } } }).Bun;
  if (bun === undefined) {
    throw new Error("bun_runtime_required");
  }
  const sandboxSecret = (await bun.file(secretFile).text()).trim();
  return { launcherOrigin, sandboxId, sandboxSecret };
}

async function readSkillDocument(): Promise<string> {
  const bun = (globalThis as {
    Bun?: {
      file(path: string | URL): { text(): Promise<string> };
    };
  }).Bun;
  if (bun === undefined) {
    throw new Error("bun_runtime_required");
  }
  return bun.file(new URL("../../../SKILL.md", import.meta.url)).text();
}

function readEnvironment(): Record<string, string | undefined> {
  const bun = (globalThis as {
    Bun?: { env?: Record<string, string | undefined> };
  }).Bun;
  return bun?.env ?? {};
}

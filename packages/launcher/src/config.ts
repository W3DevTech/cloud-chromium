import { productAuthFromEnvironment } from "@cloud-chrome/auth";
import { createAnalyticsIngest, posthogFromEnvironment } from "./analytics";
import { BoatHttpClient } from "./boat";
import { createLauncherHandler, type LauncherHandler } from "./handler";
import { DrizzleInstallRegistry } from "./installs";
import { Launcher } from "./launcher";
import { DrizzleSyncStore } from "./sync";
import { DrizzleSyncBackend } from "./sync-backend";
import { SyncProtocolServer } from "./sync-engine";
import { DrizzleSandboxRegistry } from "./registry";

export interface LauncherService {
  handle: LauncherHandler;
  launcher: Launcher;
  close(): Promise<void>;
}

/**
 * Build the launcher from environment variables:
 *
 * - accounts: `CLOUD_CHROME_AUTH_DATABASE_URL`, `CLOUD_CHROME_PUBLIC_ORIGIN`,
 *   `CLOUD_CHROME_AUTH_SECRET`, `CLOUD_CHROME_AUTH_SIGNUP_ALLOWLIST`
 * - sandboxes: `BOAT_API_KEY`, `CLOUD_CHROME_GOLDEN_SNAPSHOT`,
 *   `CLOUD_CHROME_LAUNCHER_SECRET`, `CRON_SECRET`, and optionally
 *   `CLOUD_CHROME_MAX_RUNNING_SANDBOXES` (3), `CLOUD_CHROME_IDLE_STOP_MINUTES` (15),
 *   `CLOUD_CHROME_SANDBOX_TYPE` (small), `CLOUD_CHROME_INSTALL_DAILY_CAP` (50)
 * - Chromium sync protocol: `CLOUD_CHROME_SYNC_KEYSTORE_SECRET` (32 or more
 *   characters; seals the per-profile keystore keys). Without it the sync
 *   route answers 503; a secret that is set but too short stops the launcher.
 * - usage statistics: `POSTHOG_PROJECT_KEY` and `POSTHOG_HOST` (both needed).
 *   When either is unset the ingest route accepts events and drops them.
 */
export function launcherFromEnvironment(
  environment: Record<string, string | undefined>,
  options: { maxConnections?: number; fetch?: typeof fetch } = {}
): LauncherService {
  const required = [
    "CLOUD_CHROME_AUTH_DATABASE_URL", "CLOUD_CHROME_PUBLIC_ORIGIN", "CLOUD_CHROME_AUTH_SECRET",
    "BOAT_API_KEY", "CLOUD_CHROME_GOLDEN_SNAPSHOT", "CLOUD_CHROME_LAUNCHER_SECRET", "CRON_SECRET"
  ];
  const missing = required.filter((name) => !environment[name]);
  if (missing.length > 0) {
    throw new Error("launcher_environment_missing:" + missing.join(","));
  }
  const accounts = productAuthFromEnvironment(environment, { maxConnections: options.maxConnections ?? 1 })!;
  const type = environment.CLOUD_CHROME_SANDBOX_TYPE ?? "small";
  if (type !== "small" && type !== "default" && type !== "large") {
    throw new Error("launcher_sandbox_type_invalid");
  }
  const launcher = new Launcher({
    registry: new DrizzleSandboxRegistry(accounts.database),
    boat: new BoatHttpClient({ apiKey: environment.BOAT_API_KEY!, ...(options.fetch ? { fetch: options.fetch } : {}) }),
    launcherSecret: environment.CLOUD_CHROME_LAUNCHER_SECRET!,
    launcherOrigin: new URL(environment.CLOUD_CHROME_PUBLIC_ORIGIN!).origin,
    goldenSnapshot: environment.CLOUD_CHROME_GOLDEN_SNAPSHOT!,
    maxRunning: positiveInteger(environment.CLOUD_CHROME_MAX_RUNNING_SANDBOXES, 3),
    idleStopMs: positiveInteger(environment.CLOUD_CHROME_IDLE_STOP_MINUTES, 15) * 60_000,
    sandboxType: type,
    ...(options.fetch ? { fetch: options.fetch } : {})
  });
  const posthog = posthogFromEnvironment(environment);
  const keystoreSecret = environment.CLOUD_CHROME_SYNC_KEYSTORE_SECRET;
  const syncProtocol = keystoreSecret === undefined || keystoreSecret === ""
    ? undefined
    : new SyncProtocolServer({ backend: new DrizzleSyncBackend(accounts.database), keystoreSecret });
  return {
    launcher,
    handle: createLauncherHandler({
      provider: accounts.provider,
      authRoutes: accounts.routes,
      launcher,
      installs: new DrizzleInstallRegistry(accounts.database),
      sync: new DrizzleSyncStore(accounts.database),
      ...(syncProtocol === undefined ? {} : { syncProtocol }),
      analytics: createAnalyticsIngest({
        ...(posthog === undefined ? {} : { posthog }),
        ...(options.fetch ? { fetch: options.fetch } : {})
      }),
      installDailyCap: positiveInteger(environment.CLOUD_CHROME_INSTALL_DAILY_CAP, 50),
      cronSecret: environment.CRON_SECRET!
    }),
    close: accounts.close
  };
}

function positiveInteger(value: string | undefined, fallback: number): number {
  if (value === undefined || value === "") {
    return fallback;
  }
  const parsed = Number(value);
  if (!Number.isInteger(parsed) || parsed < 1 || parsed > 1000) {
    throw new Error("launcher_setting_must_be_a_positive_integer");
  }
  return parsed;
}

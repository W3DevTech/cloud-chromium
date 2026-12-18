import { drizzleAdapter } from "better-auth/adapters/drizzle";
import { createProductBetterAuth, googleClientFromEnvironment, requireOrigin } from "./better-auth";
import { createAuthDatabaseClient, type AuthDatabase } from "./db";
import { DrizzleLoginFlowStore } from "./flow-store";
import { BetterAuthLoginProvider } from "./login-provider";
import { createProductAuthRoutes, type ProductAuthRoutes } from "./routes";
import { authSchema } from "./schema";
import { DrizzleProductSessionStore } from "./session-store";

export interface ProductAuthService {
  provider: BetterAuthLoginProvider;
  routes: ProductAuthRoutes;
  database: AuthDatabase;
  close(): Promise<void>;
}

/**
 * Build the email/password product sign-in from environment variables.
 * Returns undefined when `CLOUD_CHROME_AUTH_DATABASE_URL` is not set.
 */
export function productAuthFromEnvironment(
  environment: Record<string, string | undefined>,
  options: { maxConnections?: number } = {}
): ProductAuthService | undefined {
  const databaseUrl = environment.CLOUD_CHROME_AUTH_DATABASE_URL;
  if (databaseUrl === undefined) {
    return undefined;
  }
  const publicOrigin = environment.CLOUD_CHROME_PUBLIC_ORIGIN;
  const secret = environment.CLOUD_CHROME_AUTH_SECRET;
  if (!databaseUrl || !publicOrigin || !secret) {
    throw new Error("product_auth_requires_database_url_public_origin_and_secret");
  }
  const origin = requireOrigin(publicOrigin);
  const signUpAllowlist = (environment.CLOUD_CHROME_AUTH_SIGNUP_ALLOWLIST ?? "")
    .split(",").map((entry) => entry.trim()).filter(Boolean);
  const google = googleClientFromEnvironment(environment);
  const ttl = environment.CLOUD_CHROME_PRODUCT_SESSION_TTL_SECONDS;
  const client = createAuthDatabaseClient(databaseUrl, options);
  const auth = createProductBetterAuth({
    publicOrigin: origin,
    secret,
    database: drizzleAdapter(client.db, { provider: "pg", schema: authSchema }),
    signUpAllowlist,
    ...(google === undefined ? {} : { google })
  });
  const provider = new BetterAuthLoginProvider({
    publicOrigin: origin,
    sessions: new DrizzleProductSessionStore(client.db),
    flows: new DrizzleLoginFlowStore(client.db),
    ...(ttl === undefined ? {} : { sessionTtlMs: Number(ttl) * 1000 })
  });
  return {
    provider,
    routes: createProductAuthRoutes({ auth, provider, publicOrigin: origin, signUpOpen: signUpAllowlist.length > 0,
      googleEnabled: google !== undefined
    }),
    database: client.db,
    close: client.close
  };
}

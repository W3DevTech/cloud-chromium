import { betterAuth } from "better-auth";
import { APIError } from "better-auth/api";

export type ProductAuthDatabase = Parameters<typeof betterAuth>[0]["database"];

export interface ProductBetterAuthOptions {
  /** Public HTTPS origin users see, such as https://app.example.com. */
  publicOrigin: string;
  /** At least 32 random characters; signs Better Auth cookies. */
  secret: string;
  database: ProductAuthDatabase;
  /**
   * Who may create an account. Entries are exact emails, `@domain`, or `*`
   * for anyone. An empty list disables sign-up; existing accounts can still
   * sign in.
   */
  signUpAllowlist: readonly string[];
  /**
   * Google OAuth client. Google sign-in is enabled only when both values are
   * non-empty. The sign-up allowlist applies to Google accounts as well.
   */
  google?: { clientId: string; clientSecret: string };
}

/** The Google client when both values are set, otherwise undefined. */
export function googleClientFromEnvironment(
  environment: Record<string, string | undefined>
): { clientId: string; clientSecret: string } | undefined {
  const clientId = environment.GOOGLE_CLIENT_ID?.trim();
  const clientSecret = environment.GOOGLE_CLIENT_SECRET?.trim();
  return clientId && clientSecret ? { clientId, clientSecret } : undefined;
}

export const AUTH_BASE_PATH = "/auth/api";

export function createProductBetterAuth(options: ProductBetterAuthOptions) {
  const origin = requireOrigin(options.publicOrigin);
  if (options.secret.length < 32) {
    throw new Error("auth_secret_must_have_at_least_32_characters");
  }
  const allowlist = options.signUpAllowlist.map((entry) => entry.trim().toLowerCase()).filter(Boolean);
  const google = options.google !== undefined && options.google.clientId !== "" && options.google.clientSecret !== ""
    ? options.google : undefined;
  return betterAuth({
    appName: "CloudChromium",
    baseURL: origin,
    basePath: AUTH_BASE_PATH,
    secret: options.secret,
    database: options.database,
    trustedOrigins: [origin],
    telemetry: { enabled: false },
    emailAndPassword: {
      enabled: true,
      disableSignUp: allowlist.length === 0,
      minPasswordLength: 12,
      maxPasswordLength: 128,
      autoSignIn: true,
      requireEmailVerification: false
    },
    ...(google === undefined ? {} : { socialProviders: { google: { clientId: google.clientId, clientSecret: google.clientSecret } } }),
    session: {
      expiresIn: 60 * 60 * 24 * 7,
      updateAge: 60 * 60 * 24
    },
    rateLimit: {
      enabled: true,
      window: 60,
      max: 60,
      customRules: {
        "/sign-in/email": { window: 60, max: 5 },
        "/sign-up/email": { window: 600, max: 5 }
      }
    },
    advanced: {
      useSecureCookies: origin.startsWith("https://"),
      ipAddress: { ipAddressHeaders: ["x-forwarded-for"] }
    },
    databaseHooks: {
      user: {
        create: {
          before: async (candidate) => {
            if (!isAllowedEmail(candidate.email, allowlist)) {
              throw new APIError("FORBIDDEN", { message: "Sign-up is not open for this email address" });
            }
            return { data: candidate };
          }
        }
      }
    }
  });
}

export type ProductBetterAuth = ReturnType<typeof createProductBetterAuth>;

export function isAllowedEmail(email: string, allowlist: readonly string[]): boolean {
  const normalized = email.trim().toLowerCase();
  const at = normalized.lastIndexOf("@");
  if (at <= 0 || at === normalized.length - 1) {
    return false;
  }
  const domain = normalized.slice(at);
  return allowlist.some((entry) => entry === "*" || entry === normalized || entry === domain);
}

export function requireOrigin(value: string): string {
  const url = new URL(value);
  const loopback = url.hostname === "127.0.0.1" || url.hostname === "localhost";
  if ((url.protocol !== "https:" && !(loopback && url.protocol === "http:")) ||
    url.username || url.password || url.search || url.hash || (url.pathname !== "/" && url.pathname !== "")) {
    throw new Error("auth_public_origin_must_be_an_https_origin");
  }
  return url.origin;
}

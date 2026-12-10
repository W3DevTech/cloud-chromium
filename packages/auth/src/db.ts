import { drizzle } from "drizzle-orm/postgres-js";
import postgres from "postgres";
import { authSchema } from "./schema";

export type AuthDatabase = ReturnType<typeof createAuthDatabaseClient>["db"];

/**
 * Connect to the product account database (Neon Postgres in production).
 * The URL must require TLS unless it targets a loopback test database.
 */
export function createAuthDatabaseClient(databaseUrl: string, options: { maxConnections?: number } = {}) {
  const url = new URL(databaseUrl);
  if (url.protocol !== "postgres:" && url.protocol !== "postgresql:") {
    throw new Error("auth_database_url_must_be_postgres");
  }
  const loopback = url.hostname === "127.0.0.1" || url.hostname === "localhost" || url.hostname === "[::1]";
  const sslmode = url.searchParams.get("sslmode");
  if (!loopback && sslmode !== "require" && sslmode !== "verify-full") {
    throw new Error("auth_database_url_requires_sslmode_require");
  }
  const client = postgres(databaseUrl, {
    max: options.maxConnections ?? 5,
    idle_timeout: 30,
    connect_timeout: 10,
    prepare: false
  });
  const db = drizzle(client, { schema: authSchema });
  return { db, close: () => client.end({ timeout: 5 }) };
}

// Throwaway databases for tests that run the launcher against a real Postgres.
// Not exported from the package index: production code never imports it.
import { migrate } from "drizzle-orm/postgres-js/migrator";
import { sql } from "drizzle-orm";
import { createAuthDatabaseClient } from "./db";

export interface ThrowawayDatabase {
  url: string;
  drop(): Promise<void>;
}

/**
 * Creates a new, migrated database on the Postgres at `adminUrl` (a loopback
 * test server) and returns its URL. `drop()` removes it again.
 */
export async function createThrowawayDatabase(adminUrl: string): Promise<ThrowawayDatabase> {
  const admin = createAuthDatabaseClient(adminUrl, { maxConnections: 1 });
  const name = "cc_test_" + crypto.randomUUID().replaceAll("-", "").slice(0, 16);
  await admin.db.execute(sql.raw(`CREATE DATABASE ${name}`));
  const url = new URL(adminUrl);
  url.pathname = "/" + name;
  const database = createAuthDatabaseClient(url.href, { maxConnections: 1 });
  try {
    await migrate(database.db, { migrationsFolder: new URL("../drizzle", import.meta.url).pathname });
  } finally {
    await database.close();
  }
  return {
    url: url.href,
    async drop() {
      try {
        await admin.db.execute(sql.raw(`DROP DATABASE IF EXISTS ${name} WITH (FORCE)`));
      } finally {
        await admin.close();
      }
    },
  };
}

/** Runs one SQL statement on a test database and returns its rows (test assertions on stored data). */
export async function queryRows(databaseUrl: string, statement: string): Promise<Record<string, unknown>[]> {
  const client = createAuthDatabaseClient(databaseUrl, { maxConnections: 1 });
  try {
    return Array.from(await client.db.execute(sql.raw(statement))) as Record<string, unknown>[];
  } finally {
    await client.close();
  }
}

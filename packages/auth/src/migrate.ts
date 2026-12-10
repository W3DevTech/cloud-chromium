import { migrate } from "drizzle-orm/postgres-js/migrator";
import { createAuthDatabaseClient } from "./db";

// Apply the SQL migrations in packages/auth/drizzle to the account database.
const url = process.env.CLOUD_CHROME_AUTH_DATABASE_URL;
if (!url) {
  throw new Error("Set CLOUD_CHROME_AUTH_DATABASE_URL to the Postgres connection string");
}
const client = createAuthDatabaseClient(url, { maxConnections: 1 });
try {
  await migrate(client.db, { migrationsFolder: new URL("../drizzle", import.meta.url).pathname });
  console.log(JSON.stringify({ service: "cloud-chrome-auth", migrations: "applied" }));
} finally {
  await client.close();
}

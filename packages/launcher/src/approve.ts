// Approve an account or a browser install for a cloud sandbox, or revoke the approval.
//   CLOUD_CHROME_AUTH_DATABASE_URL=... bun packages/launcher/src/approve.ts <email> [--revoke]
//   CLOUD_CHROME_AUTH_DATABASE_URL=... bun packages/launcher/src/approve.ts --install <system-id> [--revoke]
import { eq } from "drizzle-orm";
import { createAuthDatabaseClient, user } from "@cloud-chrome/auth";
import { DrizzleInstallRegistry, installKey } from "./installs";
import { DrizzleSandboxRegistry } from "./registry";

const USAGE = "usage: CLOUD_CHROME_AUTH_DATABASE_URL=... approve.ts (<email> | --install <system-id>) [--revoke]";
const args = process.argv.slice(2);
const install = args[0] === "--install";
const target = install ? args[1] : args[0];
const rest = args.slice(install ? 2 : 1);
const revoke = rest.length === 1 && rest[0] === "--revoke";
const databaseUrl = process.env.CLOUD_CHROME_AUTH_DATABASE_URL;
if (!target || target.startsWith("--") || (rest.length > 0 && !revoke) || !databaseUrl) {
  console.error(USAGE);
  process.exit(2);
}
const client = createAuthDatabaseClient(databaseUrl, { maxConnections: 1 });
try {
  let key: string;
  if (install) {
    const installId = target.trim().toLowerCase();
    if (!await new DrizzleInstallRegistry(client.db).exists(installId)) {
      console.error("No install with that system ID.");
      process.exit(1);
    }
    key = installKey(installId);
  } else {
    const rows = await client.db.select({ id: user.id }).from(user).where(eq(user.email, target.toLowerCase())).limit(1);
    const account = rows[0];
    if (account === undefined) {
      console.error("No account with that email. The person must sign up first.");
      process.exit(1);
    }
    key = account.id;
  }
  const registry = new DrizzleSandboxRegistry(client.db);
  if (revoke) {
    const removed = await registry.revokeApproval(key);
    console.log(JSON.stringify({ revoked: removed !== undefined, sandboxId: removed?.sandboxId ?? null,
      note: removed?.sandboxId ? "The boat sandbox still exists; stop or delete it with the boat CLI." : undefined }));
  } else {
    await registry.approve(key, Date.now());
    console.log(JSON.stringify({ approved: true, key }));
  }
} finally {
  await client.close();
}

// Approve an account for a cloud sandbox, or revoke the approval.
//   CLOUD_CHROME_AUTH_DATABASE_URL=... bun packages/launcher/src/approve.ts <email> [--revoke]
import { eq } from "drizzle-orm";
import { createAuthDatabaseClient, user } from "@cloud-chrome/auth";
import { DrizzleSandboxRegistry } from "./registry";

const [email, flag] = process.argv.slice(2);
const databaseUrl = process.env.CLOUD_CHROME_AUTH_DATABASE_URL;
if (!email || (flag !== undefined && flag !== "--revoke") || !databaseUrl) {
  console.error("usage: CLOUD_CHROME_AUTH_DATABASE_URL=... approve.ts <email> [--revoke]");
  process.exit(2);
}
const client = createAuthDatabaseClient(databaseUrl, { maxConnections: 1 });
try {
  const rows = await client.db.select({ id: user.id }).from(user).where(eq(user.email, email.toLowerCase())).limit(1);
  const account = rows[0];
  if (account === undefined) {
    console.error("No account with that email. The person must sign up first.");
    process.exit(1);
  }
  const registry = new DrizzleSandboxRegistry(client.db);
  if (flag === "--revoke") {
    const removed = await registry.revokeApproval(account.id);
    console.log(JSON.stringify({ revoked: removed !== undefined, sandboxId: removed?.sandboxId ?? null,
      note: removed?.sandboxId ? "The boat sandbox still exists; stop or delete it with the boat CLI." : undefined }));
  } else {
    await registry.approve(account.id, Date.now());
    console.log(JSON.stringify({ approved: true, userId: account.id }));
  }
} finally {
  await client.close();
}

import { eq } from "drizzle-orm";
import { requireOrigin } from "./better-auth";
import { createAuthDatabaseClient } from "./db";
import { user } from "./schema";

// Print the Space-ownership subject for an account:
//   bun packages/auth/src/subject.ts someone@example.com
const email = process.argv[2]?.trim().toLowerCase();
const url = process.env.CLOUD_CHROME_AUTH_DATABASE_URL;
const origin = process.env.CLOUD_CHROME_PUBLIC_ORIGIN;
if (!email || !url || !origin) {
  throw new Error("Usage: CLOUD_CHROME_AUTH_DATABASE_URL=… CLOUD_CHROME_PUBLIC_ORIGIN=… bun subject.ts <email>");
}
const client = createAuthDatabaseClient(url, { maxConnections: 1 });
try {
  const rows = await client.db.select({ id: user.id }).from(user).where(eq(user.email, email)).limit(1);
  if (rows[0] === undefined) {
    throw new Error("No account uses that email address");
  }
  console.log(requireOrigin(origin) + "/auth#" + encodeURIComponent(rows[0].id));
} finally {
  await client.close();
}

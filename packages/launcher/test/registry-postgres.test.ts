import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import { migrate } from "drizzle-orm/postgres-js/migrator";
import { inArray } from "drizzle-orm";
import { cloudSandbox, createAuthDatabaseClient, user } from "@cloud-chrome/auth";
import { DrizzleInstallRegistry, DrizzleSandboxRegistry, installKey } from "../src";

const databaseUrl = process.env.CLOUD_CHROME_AUTH_TEST_DATABASE_URL;
// On CI a missing database must fail the run: a silently skipped suite would leave the code production runs untested.
test("CI provides a test database, so the Postgres suites run instead of being skipped", () => {
  if (process.env.CI !== undefined) {
    expect(databaseUrl).toBeDefined();
  }
});

describe.skipIf(databaseUrl === undefined && process.env.CI === undefined)("sandbox registry on Postgres", () => {
  let client: ReturnType<typeof createAuthDatabaseClient>;
  const ids = Array.from({ length: 6 }, () => "reg-" + crypto.randomUUID());

  beforeAll(async () => {
    client = createAuthDatabaseClient(databaseUrl!, { maxConnections: 8 });
    await migrate(client.db, { migrationsFolder: new URL("../../auth/drizzle", import.meta.url).pathname });
    await client.db.insert(user).values(ids.map((id) => ({ id, name: "R", email: id + "@example.test" })));
  });

  afterAll(async () => {
    // Sandbox rows no longer cascade from users (install keys have no user row).
    await client?.db.delete(cloudSandbox).where(inArray(cloudSandbox.userId, ids));
    await client?.db.delete(user).where(inArray(user.id, ids));
    await client?.close();
  });

  test("the running cap holds under concurrent starts", async () => {
    const registry = new DrizzleSandboxRegistry(client.db);
    for (const id of ids) await registry.approve(id, Date.now());
    await registry.approve(ids[0]!, Date.now());
    const results = await Promise.all(ids.map((id) => registry.reserveStart(id, 3, Date.now())));
    expect(results.filter((r) => r === "reserved")).toHaveLength(3);
    // Re-reserving an account that is already starting is not a new slot.
    const started = ids.filter((_, index) => results[index] === "reserved");
    expect(await registry.reserveStart(started[0]!, 3, Date.now())).toBe("reserved");
    await registry.update(started[0]!, { status: "stopped", sandboxId: "bx_regtest1", lastError: "x" });
    const waiting = ids.find((_, index) => results[index] === "busy")!;
    expect(await registry.reserveStart(waiting, 3, Date.now())).toBe("reserved");
    expect((await registry.getBySandbox("bx_regtest1"))?.userId).toBe(started[0]);
    await registry.update(started[0]!, { sandboxId: null, lastError: null });
    const cleared = (await registry.get(started[0]!))!;
    expect(cleared.sandboxId).toBeUndefined();
    expect(cleared.lastError).toBeUndefined();
    expect((await registry.revokeApproval(waiting))?.userId).toBe(waiting);
    expect(await registry.get(waiting)).toBeUndefined();
  }, 30_000);

  test("installs register, resolve by token, respect the daily cap and own a sandbox row", async () => {
    const installs = new DrizzleInstallRegistry(client.db);
    const now = Date.now();
    const first = await installs.register(now, 1000);
    if (first === "cap_reached") throw new Error("cap reached");
    expect(await installs.resolve(first.installToken, now)).toEqual({ installId: first.installId, createdAtMs: now });
    expect(await installs.resolve("cci_" + "B".repeat(43), now)).toBeUndefined();
    expect(await installs.exists(first.installId)).toBe(true);
    // The cap counts installs from the last 24 hours, including this one.
    expect(await installs.register(now, 1)).toBe("cap_reached");
    // An install key is a sandbox owner without a user row.
    const registry = new DrizzleSandboxRegistry(client.db);
    await registry.approve(installKey(first.installId), now);
    expect((await registry.get(installKey(first.installId)))?.status).toBe("stopped");
    await registry.revokeApproval(installKey(first.installId));
  }, 30_000);
});

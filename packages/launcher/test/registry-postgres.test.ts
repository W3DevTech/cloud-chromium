import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import { migrate } from "drizzle-orm/postgres-js/migrator";
import { inArray } from "drizzle-orm";
import { createAuthDatabaseClient, user } from "@cloud-chrome/auth";
import { DrizzleSandboxRegistry } from "../src";

const databaseUrl = process.env.CLOUD_CHROME_AUTH_TEST_DATABASE_URL;

describe.skipIf(databaseUrl === undefined)("sandbox registry on Postgres", () => {
  let client: ReturnType<typeof createAuthDatabaseClient>;
  const ids = Array.from({ length: 6 }, () => "reg-" + crypto.randomUUID());

  beforeAll(async () => {
    client = createAuthDatabaseClient(databaseUrl!, { maxConnections: 8 });
    await migrate(client.db, { migrationsFolder: new URL("../../auth/drizzle", import.meta.url).pathname });
    await client.db.insert(user).values(ids.map((id) => ({ id, name: "R", email: id + "@example.test" })));
  });

  afterAll(async () => {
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
});

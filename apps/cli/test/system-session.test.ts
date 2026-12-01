import { expect, test } from "bun:test";
import { readProductCredential, saveProductSession } from "../src/product-session";

// Run against an unlocked, disposable OS credential store.
test.skipIf(process.env.CLOUD_CHROME_TEST_SYSTEM_STORE !== "1")(
  "an origin-bound product session survives a CLI process boundary in the system store", async () => {
    const control = new URL("https://" + crypto.randomUUID() + ".invalid/");
    const other = new URL("https://" + crypto.randomUUID() + ".invalid/");
    const key = { service: "Cloud Chromium product sessions", name: control.origin };
    const storage = { kind: "system" } as const;
    const session = {
      sessionId: crypto.randomUUID(), subjectId: "test-subject", credentialType: "product-session" as const,
      issuedAtMs: Date.now(), expiresAtMs: Date.now() + 120_000
    };
    try {
      await saveProductSession(control, session, storage);
      const child = Bun.spawn([process.execPath, "--no-env-file", "-e", `
        import { readProductCredential } from "./apps/cli/src/product-session";
        import { createHash } from "node:crypto";
        const value = await readProductCredential(new URL(process.argv[1]), { kind: "system" });
        console.log(createHash("sha256").update(value).digest("hex"));
      `, control.href], { stdout: "pipe", stderr: "pipe" });
      expect(await child.exited).toBe(0);
      expect((await new Response(child.stdout).text()).trim())
        .toBe(new Bun.CryptoHasher("sha256").update(session.sessionId).digest("hex"));
      expect(await readProductCredential(new URL("/product/commands", control), storage)).toBe(session.sessionId);
      await expect(readProductCredential(other, storage)).rejects.toThrow("missing_product_session");
      await saveProductSession(control, { ...session, expiresAtMs: Date.now() - 10 }, storage);
      await expect(readProductCredential(control, storage)).rejects.toThrow("invalid_product_session");
    } finally {
      await Bun.secrets.delete(key);
    }
    await expect(readProductCredential(control, storage)).rejects.toThrow("missing_product_session");
  }
);

import { describe, expect, test } from "bun:test";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { findLeaks, redactRun, redactText } from "../redact";

const JWT = "eyJhbGciOiJSUzI1NiJ9.eyJzdWIiOiJ1c2VyLTEifQ.c2lnbmF0dXJlLXZhbHVl";

describe("redactText", () => {
  test("NEGATIVE inputs: tokens, bearer headers, jwts, tailscale and github keys, passwords never survive", () => {
    const input = [
      `Authorization: Bearer abcdefghij1234567890`,
      `id token ${JWT}`,
      `tskey-auth-kABCDEF1234-abcdefghijklmnop`,
      `ghp_abcdefghijklmnopqrstuvwxyz0123456789`,
      `{"password":"hunter2hunter2","access_token":"abc123def456"}`,
      `login password=correct-horse-battery`,
      `GET http://127.0.0.1:18443/callback?code=AUTHCODE123&state=STATE456#frag`,
      `fetch https://example.com/private/path/page?token=zzz`,
      `bridge ${"A1b2C3d4E5f6G7h8I9j0K1l2M3n4O5p6Q7r8S9t0U1v"}`,
    ].join("\n");
    const { text, replacements } = redactText(input, ["vncPass1"]);
    for (const secret of ["abcdefghij1234567890", JWT, "kABCDEF1234", "ghp_abc", "hunter2hunter2", "abc123def456", "correct-horse-battery", "AUTHCODE123", "STATE456", "/private/path/page", "zzz", "A1b2C3d4E5f6G7h8I9j0K1l2M3n4O5p6Q7r8S9t0U1v"]) {
      expect(text).not.toContain(secret);
    }
    expect(text).toContain("http://127.0.0.1:18443/callback?[query-redacted]");
    expect(text).toContain("https://example.com/[path-redacted]");
    expect(replacements).toBeGreaterThan(8);
    expect(findLeaks(text)).toEqual([]);
  });

  test("literal secrets (VNC password, Dex credentials) are replaced anywhere", () => {
    const { text } = redactText("typed hunter2-literal into the field; again hunter2-literal", ["hunter2-literal"]);
    expect(text).not.toContain("hunter2-literal");
    expect(findLeaks("still hunter2-literal here", ["hunter2-literal"])).toEqual(["literal-secret"]);
  });

  test("ordinary diagnostics and digests are preserved", () => {
    const line = "[10:10:1206/101010.123:INFO:space_registry.cc(12)] created Local Space 1 sha " + "a".repeat(64);
    expect(redactText(line).text).toBe(line);
  });

  test("the leak detector flags raw secrets", () => {
    expect(findLeaks("Authorization: Bearer abcdefghij1234567890")).toContain("bearer");
    expect(findLeaks(JWT)).toContain("jwt");
    expect(findLeaks("tskey-auth-kABCDEF1234-abcdefghijklmnop")).toContain("tskey");
  });
});

describe("redactRun", () => {
  test("copies media, rewrites text, and excludes profile, crash dumps and pid files", () => {
    const raw = mkdtempSync(join(tmpdir(), "vnc-raw-"));
    const out = mkdtempSync(join(tmpdir(), "vnc-out-"));
    mkdirSync(join(raw, "screens"));
    mkdirSync(join(raw, "profile-throwaway"));
    mkdirSync(join(raw, "crashes"));
    writeFileSync(join(raw, "chrome.log"), `sign in with Bearer abcdefghij1234567890 password=hunter2-literal\n`);
    writeFileSync(join(raw, "events.jsonl"), `{"actual":"typed hunter2-literal"}\n`);
    writeFileSync(join(raw, "screens", "01-a.png"), "png");
    writeFileSync(join(raw, "session.mp4"), "mp4");
    writeFileSync(join(raw, "profile-throwaway", "Cookies"), "cookie-secret");
    writeFileSync(join(raw, "crashes", "a.dmp"), "memory");
    writeFileSync(join(raw, "tour.pid"), "1");
    writeFileSync(join(raw, "vnc.pass"), "hunter2-literal");
    const result = redactRun({ rawDir: raw, outDir: out, literals: ["hunter2-literal"] });
    expect(result.leaks).toEqual([]);
    expect(result.filesCopied).toBe(2);
    expect(existsSync(join(out, "profile-throwaway"))).toBe(false);
    expect(existsSync(join(out, "crashes"))).toBe(false);
    expect(existsSync(join(out, "tour.pid"))).toBe(false);
    expect(existsSync(join(out, "vnc.pass"))).toBe(false);
    const log = readFileSync(join(out, "chrome.log"), "utf8");
    expect(log).not.toContain("abcdefghij1234567890");
    expect(log).not.toContain("hunter2-literal");
    expect(readFileSync(join(out, "events.jsonl"), "utf8")).not.toContain("hunter2-literal");
  });

  test("CLI exits 0 on a clean run and writes only redacted text", () => {
    const raw = mkdtempSync(join(tmpdir(), "vnc-cli-raw-"));
    const out = join(mkdtempSync(join(tmpdir(), "vnc-cli-")), "out");
    writeFileSync(join(raw, "chrome.log"), `Bearer abcdefghij1234567890 and ${process.env.HOME ? "x" : "y"}\n`);
    const result = Bun.spawnSync(["bun", join(import.meta.dir, "..", "redact.ts"), raw, out], { env: { ...process.env, VNC_PASSWORD: "env-secret-pass" } });
    expect(result.exitCode).toBe(0);
    expect(readFileSync(join(out, "chrome.log"), "utf8")).not.toContain("abcdefghij1234567890");
    expect(result.stdout.toString()).not.toContain("abcdefghij1234567890");
  });
});

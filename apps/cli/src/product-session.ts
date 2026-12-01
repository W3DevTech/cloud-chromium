import { constants } from "node:fs";
import { open, writeFile } from "node:fs/promises";
import type { ProductSession } from "../../../packages/identity/src/provider";

export type SessionStorage = { kind: "system" } | { kind: "file"; path: string };

function key(origin: string) {
  return { service: "Cloud Chromium product sessions", name: origin };
}

export async function saveProductSession(control: URL, session: ProductSession, storage: SessionStorage): Promise<void> {
  const value = JSON.stringify({ controlOrigin: control.origin, session });
  if (storage.kind === "system") {
    await Bun.secrets.set({ ...key(control.origin), value });
    return;
  }
  await writeFile(storage.path, value + "\n", { flag: "wx", mode: 0o600 });
}

async function readPrivateFile(path: string): Promise<string> {
  const file = await open(path, constants.O_RDONLY | constants.O_NOFOLLOW | constants.O_NONBLOCK);
  try {
    const stat = await file.stat();
    if (!stat.isFile() || stat.size > 4096 || (stat.mode & 0o077) !== 0 ||
      (process.getuid !== undefined && process.getuid() !== stat.uid)) {
      throw new Error("invalid_session_file_permissions");
    }
    return await file.readFile("utf8");
  } finally {
    await file.close();
  }
}

export async function readProductCredential(control: URL, storage: SessionStorage): Promise<string> {
  const value = storage.kind === "system" ? await Bun.secrets.get(key(control.origin))
    : await readPrivateFile(storage.path);
  if (!value || value.length > 4096) {
    throw new Error("missing_product_session");
  }
  const record = JSON.parse(value) as { controlOrigin?: unknown; session?: Partial<ProductSession> };
  const session = record.session;
  if (record.controlOrigin !== control.origin || session?.credentialType !== "product-session" ||
    typeof session.sessionId !== "string" || !/^[A-Za-z0-9_-]{1,128}$/.test(session.sessionId) ||
    typeof session.expiresAtMs !== "number" || !Number.isFinite(session.expiresAtMs) ||
    session.expiresAtMs <= Date.now()) {
    throw new Error("invalid_product_session");
  }
  return session.sessionId;
}

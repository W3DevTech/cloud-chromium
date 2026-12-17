/**
 * Per-sandbox secrets let a worker call the launcher without any stored
 * credential: secret = HMAC-SHA256(launcher secret, "sandbox:" + sandboxId).
 */
export async function sandboxSecret(launcherSecret: string, sandboxId: string): Promise<string> {
  const key = await crypto.subtle.importKey(
    "raw", new TextEncoder().encode(launcherSecret), { name: "HMAC", hash: "SHA-256" }, false, ["sign"]
  );
  const mac = await crypto.subtle.sign("HMAC", key, new TextEncoder().encode("sandbox:" + sandboxId));
  return Buffer.from(mac).toString("base64url");
}

/**
 * The worker's native bridge credential for one sandbox. The worker reads it
 * from a private file; the launcher hands it only to the sandbox's owner, with
 * the running status, so the owner's browser can use /product/native-spaces/*.
 */
export async function nativeBridgeToken(launcherSecret: string, sandboxId: string): Promise<string> {
  const key = await crypto.subtle.importKey(
    "raw", new TextEncoder().encode(launcherSecret), { name: "HMAC", hash: "SHA-256" }, false, ["sign"]
  );
  const mac = await crypto.subtle.sign("HMAC", key, new TextEncoder().encode("bridge:" + sandboxId));
  return Buffer.from(mac).toString("base64url");
}

export async function verifySandboxSecret(launcherSecret: string, sandboxId: string, presented: string): Promise<boolean> {
  return constantTimeEqual(await sandboxSecret(launcherSecret, sandboxId), presented);
}

export function constantTimeEqual(left: string, right: string): boolean {
  if (left.length !== right.length) {
    return false;
  }
  let difference = 0;
  for (let index = 0; index < left.length; index += 1) {
    difference |= left.charCodeAt(index) ^ right.charCodeAt(index);
  }
  return difference === 0;
}

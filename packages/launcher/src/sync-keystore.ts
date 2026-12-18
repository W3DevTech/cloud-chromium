/**
 * Per-profile keystore keys for Chromium sync (design F). The keys are random
 * 16-byte values the server hands to clients that ask for them
 * (`need_encryption_key`); clients use them to encrypt the Nigori keybag. They
 * are stored AES-256-GCM sealed under a key derived from
 * `CLOUD_CHROME_SYNC_KEYSTORE_SECRET`, bound to the profile id, so a database
 * dump alone does not reveal them.
 */
export const KEYSTORE_KEY_BYTES = 16;
export const KEYSTORE_SECRET_MIN_LENGTH = 32;
const FORMAT = "v1";

export class KeystoreError extends Error {}

export interface KeystoreSealer {
  generateKey(): Uint8Array;
  seal(profileSyncId: string, keys: Uint8Array[]): Promise<string>;
  open(profileSyncId: string, sealed: string): Promise<Uint8Array[]>;
}

export async function createKeystoreSealer(secret: string | undefined): Promise<KeystoreSealer> {
  if (secret === undefined || secret.length < KEYSTORE_SECRET_MIN_LENGTH) {
    throw new KeystoreError("sync_keystore_secret_missing_or_too_short");
  }
  const material = await crypto.subtle.importKey("raw", new TextEncoder().encode(secret), "HKDF", false, ["deriveKey"]);
  const key = await crypto.subtle.deriveKey(
    { name: "HKDF", hash: "SHA-256", salt: new TextEncoder().encode("cloudchromium-sync-keystore"), info: new TextEncoder().encode(FORMAT) },
    material, { name: "AES-GCM", length: 256 }, false, ["encrypt", "decrypt"]
  );
  const aad = (profileSyncId: string) => new TextEncoder().encode("sync-keystore:" + profileSyncId);
  return {
    generateKey: () => crypto.getRandomValues(new Uint8Array(KEYSTORE_KEY_BYTES)),
    async seal(profileSyncId, keys) {
      const iv = crypto.getRandomValues(new Uint8Array(12));
      const plain = new TextEncoder().encode(JSON.stringify(keys.map((k) => Buffer.from(k).toString("base64"))));
      const cipher = new Uint8Array(await crypto.subtle.encrypt({ name: "AES-GCM", iv, additionalData: aad(profileSyncId) }, key, plain));
      return FORMAT + "." + Buffer.from(iv).toString("base64") + "." + Buffer.from(cipher).toString("base64");
    },
    async open(profileSyncId, sealed) {
      const [format, iv, cipher] = sealed.split(".");
      if (format !== FORMAT || iv === undefined || cipher === undefined) {
        throw new KeystoreError("sync_keystore_format_unknown");
      }
      let plain: ArrayBuffer;
      try {
        plain = await crypto.subtle.decrypt(
          { name: "AES-GCM", iv: Buffer.from(iv, "base64"), additionalData: aad(profileSyncId) }, key, Buffer.from(cipher, "base64")
        );
      } catch {
        throw new KeystoreError("sync_keystore_cannot_decrypt");
      }
      const list = JSON.parse(new TextDecoder().decode(plain)) as string[];
      return list.map((value) => new Uint8Array(Buffer.from(value, "base64")));
    }
  };
}

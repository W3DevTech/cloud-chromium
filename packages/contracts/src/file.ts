export type FileGrantDirection = "upload" | "download";

/**
 * Opaque reference issued by the local/remote file broker.
 *
 * A command carries this reference instead of a local filesystem path. The
 * broker and control plane remain responsible for resolving and authorizing
 * the selected path for the current Space and principal.
 */
export interface FileGrantRef {
  grantId: string;
  direction: FileGrantDirection;
}

/** Small explicit uploads carried inline over the authenticated command channel. */
export const MAX_INLINE_UPLOAD_BYTES = 256 * 1024;
export const MAX_INLINE_DOWNLOAD_BYTES = 256 * 1024;

export interface InlineFileDownload {
  fileName: string;
  byteLength: number;
  contentBase64: string;
}

export function isSafeInlineFileName(value: unknown): value is string {
  return typeof value === "string" && value.length > 0 && !!value.trim() &&
    value !== "." && value !== ".." && !/[\/\\\x00-\x1f\x7f]/.test(value) &&
    new TextEncoder().encode(value).byteLength <= 128;
}

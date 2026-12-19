// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

export interface TabTarget {
  spaceId: string;
  pageId: string;
  runtimeGeneration: number;
}

export interface Surface extends TabTarget {
  streamGeneration: number;
}

export interface ViewerSession {
  surface: Surface;
  ticket: string;
  frameProtocol?: typeof DOCUMENT_JPEG_PROTOCOL;
}

export const DOCUMENT_JPEG_PROTOCOL = 'document-jpeg-v1';

export interface FrameRevision {
  documentGeneration: number;
  surfaceRevision: number;
}

export interface ViewerFrame {
  jpeg: Uint8Array<ArrayBuffer>;
  revision: FrameRevision|null;
}

const MAX_FRAME_BYTES = 16 * 1024 * 1024;
const FRAME_HEADER_BYTES = 12;
const CCF1 = 0x43434631;

export function readViewerFrame(
    data: unknown, protocol: ViewerSession['frameProtocol']): ViewerFrame|null {
  if (!(data instanceof ArrayBuffer)) {
    return null;
  }
  const offset = protocol === DOCUMENT_JPEG_PROTOCOL ? FRAME_HEADER_BYTES : 0;
  if (data.byteLength < offset + 4 || data.byteLength > MAX_FRAME_BYTES) {
    return null;
  }
  const jpeg = new Uint8Array(data, offset);
  if (jpeg[0] !== 0xff || jpeg[1] !== 0xd8) {
    return null;
  }
  if (!offset) {
    return {jpeg, revision: null};
  }
  const header = new DataView(data, 0, FRAME_HEADER_BYTES);
  const documentGeneration = header.getUint32(4);
  const surfaceRevision = header.getUint32(8);
  if (header.getUint32(0) !== CCF1 || surfaceRevision < documentGeneration) {
    return null;
  }
  return {jpeg, revision: {documentGeneration, surfaceRevision}};
}

export type ViewerCommand = {method: 'page.viewer_state'}|{
  method: 'page.viewer_navigate'|'page.viewer_input'|'page.viewer_resize'|
      'page.viewer_clipboard'|'page.viewer_file_upload'|
      'page.viewer_file_download';
  documentGeneration: number;
  params: Record<string, unknown>;
};

export const VIEWER_MAX_FILE_BYTES = 256 * 1024;

function validBasename(value: unknown): value is string {
  return typeof value === 'string' && !!value.trim() && value !== '.' &&
      value !== '..' && !/[\/\\\x00-\x1f\x7f]/.test(value) &&
      new TextEncoder().encode(value).byteLength <= 128;
}

export async function encodeUpload(file: File):
    Promise<{fileName: string; contentBase64: string}|null> {
  if (!validBasename(file.name) || file.size > VIEWER_MAX_FILE_BYTES) {
    return null;
  }
  const bytes = new Uint8Array(await file.arrayBuffer());
  if (bytes.byteLength !== file.size) {
    return null;
  }
  let binary = '';
  for (let i = 0; i < bytes.length; i += 8192) {
    binary += String.fromCharCode(...bytes.subarray(i, i + 8192));
  }
  return {fileName: file.name, contentBase64: btoa(binary)};
}

export function decodeDownload(value: unknown):
    {fileName: string; body: Blob}|null {
  const response = record(value);
  const name = response?.['fileName'];
  const encoded = response?.['contentBase64'];
  if (!validBasename(name) || typeof encoded !== 'string' ||
      encoded.length > Math.ceil(VIEWER_MAX_FILE_BYTES / 3) * 4) {
    return null;
  }
  try {
    const binary = atob(encoded);
    if (binary.length !== response?.['byteLength'] ||
        binary.length > VIEWER_MAX_FILE_BYTES) {
      return null;
    }
    const bytes = Uint8Array.from(binary, value => value.charCodeAt(0));
    return {fileName: name, body: new Blob([bytes.buffer], {
      type: 'application/octet-stream',
    })};
  } catch {
    return null;
  }
}

function record(value: unknown): Record<string, unknown>|null {
  return typeof value === 'object' && value !== null && !Array.isArray(value) ?
      value as Record<string, unknown> : null;
}

function observeOnly(value: unknown): boolean {
  return Array.isArray(value) && value.length === 2 &&
      value.includes('observe') && value.includes('view');
}

function matchesTarget(value: Record<string, unknown>, target: TabTarget):
    boolean {
  return value['spaceId'] === target.spaceId &&
      value['pageId'] === target.pageId &&
      value['runtimeGeneration'] === target.runtimeGeneration;
}

export function readSession(value: unknown, target: TabTarget):
    ViewerSession|null {
  const session = record(value);
  const grant = record(session?.['grant']);
  const ticket = session?.['ticket'];
  const frameProtocol = session?.['frameProtocol'];
  const streamGeneration = grant?.['streamGeneration'];
  if (!session || !grant || !matchesTarget(grant, target) ||
      !observeOnly(grant['capabilities']) ||
      typeof streamGeneration !== 'number' ||
      !Number.isSafeInteger(streamGeneration) || streamGeneration < 1 ||
      session['frameFormat'] !== 'image/jpeg' ||
      (frameProtocol !== undefined && frameProtocol !== DOCUMENT_JPEG_PROTOCOL) ||
      session['socketPath'] !== '/viewer/ws' || typeof ticket !== 'string' ||
      !/^[A-Za-z0-9_-]{40,256}$/.test(ticket)) {
    return null;
  }
  return {surface: {...target, streamGeneration}, ticket, frameProtocol};
}

export function readSurfaceEvent(text: string, surface: Surface):
    'ready'|'ended'|null {
  if (text.length > 8192) {
    return null;
  }
  let event: ReturnType<typeof record>;
  try {
    const value: unknown = JSON.parse(text);
    event = record(value);
  } catch {
    return null;
  }
  const {spaceId, pageId, runtimeGeneration, streamGeneration} = surface;
  const id = `${spaceId}/${pageId}/${runtimeGeneration}/${streamGeneration}`;
  if (!event || event['surfaceId'] !== id ||
      event['runtimeGeneration'] !== runtimeGeneration ||
      event['streamGeneration'] !== streamGeneration) {
    return null;
  }
  if (event['type'] === 'runtime_ended') {
    return 'ended';
  }
  const descriptor = record(event['descriptor']);
  if (event['type'] !== 'surface_ready' || !descriptor ||
      !matchesTarget(descriptor, surface) || descriptor['surfaceId'] !== id ||
      descriptor['streamGeneration'] !== streamGeneration ||
      descriptor['codec'] !== 'jpeg' ||
      !observeOnly(descriptor['capabilities'])) {
    return null;
  }
  return 'ready';
}

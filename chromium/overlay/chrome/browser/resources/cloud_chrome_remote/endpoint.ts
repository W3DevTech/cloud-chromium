// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

export interface WorkerEndpoint {
  readonly http: string;
  readonly socket: string;
}

export function pinnedWorkerEndpoint(serializedOrigin: string): WorkerEndpoint|null {
  // WebUIDataSource supplies an origin already canonicalized by Chromium.
  // Exact serialization rejects paths, credentials, search and fragments.
  try {
    const origin = new URL(serializedOrigin);
    if (origin.protocol !== 'https:' || origin.origin !== serializedOrigin ||
        !/^(?:[a-z0-9.-]+|\[[0-9a-f:]+\])$/.test(origin.hostname) ||
        origin.port === '0') {
      return null;
    }
    return Object.freeze({http: origin.origin, socket: `wss://${origin.host}`});
  } catch {
    return null;
  }
}

export function loopbackWorkerEndpoint(port: number): WorkerEndpoint|null {
  if (!Number.isInteger(port) || port < 1 || port > 65535) {
    return null;
  }
  return Object.freeze({
    http: new URL(`http://127.0.0.1:${port}`).origin,
    socket: new URL(`ws://127.0.0.1:${port}`).origin,
  });
}

export function workerUrl(origin: string, path: string): URL {
  // The caller chooses a route. Authority, query and fragment strings are
  // outside the worker's route grammar and must not travel with credentials.
  if (!path.startsWith('/') || path.startsWith('//')) {
    throw new Error('worker_path_invalid');
  }
  const url = new URL(path, origin);
  if (url.origin !== origin || url.pathname !== path || url.search || url.hash) {
    throw new Error('worker_path_invalid');
  }
  return url;
}

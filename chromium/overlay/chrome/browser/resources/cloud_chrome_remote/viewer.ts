// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import {controlsFramePresented, startControls, stopControls} from './controls.js';
import {PageHandlerFactory, PageHandlerRemote, ViewerOperation} from './cloud_chrome_remote.mojom-webui.js';
import type {WorkerEndpoint} from './endpoint.js';
import {loopbackWorkerEndpoint, pinnedWorkerEndpoint, workerUrl} from './endpoint.js';
import {resetMove, startMove} from './moves.js';
import {initLocalMoves, refreshLocalMoves, resetLocalMoves} from './local_moves.js';
import type {FrameRevision, TabTarget, ViewerCommand, ViewerFrame, ViewerSession} from './protocol.js';
import {DOCUMENT_JPEG_PROTOCOL, readSession, readSurfaceEvent, readViewerFrame} from './protocol.js';

interface Connection extends TabTarget {
  endpoint: WorkerEndpoint;
  epoch: number;
}

interface ProductSession {
  subjectId: string;
  expiresAtMs: number;
  credentialType: 'product-session';
}

interface PairableSpace {
  id: string;
  name: string;
  runtimeGeneration: number;
  epoch: number;
  expiresAtMs: number;
}

const form = document.querySelector<HTMLFormElement>('#connection')!;
const settings = document.querySelector<HTMLFieldSetElement>('#settings')!;
const actions = document.querySelector<HTMLDivElement>('#connection-actions')!;
const status = document.querySelector<HTMLParagraphElement>('#status')!;
const scope = document.querySelector<HTMLSpanElement>('#scope')!;
const reconnect = document.querySelector<HTMLButtonElement>('#reconnect')!;
const disconnect = document.querySelector<HTMLButtonElement>('#disconnect')!;
const placeholder = document.querySelector<HTMLParagraphElement>('#placeholder')!;
const canvas = document.querySelector<HTMLCanvasElement>('#surface')!;
const context = canvas.getContext('2d')!;
const signIn = document.querySelector<HTMLButtonElement>('#sign-in')!;
const cancelSignIn = document.querySelector<HTMLButtonElement>('#cancel-sign-in')!;
const signOut = document.querySelector<HTMLButtonElement>('#sign-out')!;
const accountStatus = document.querySelector<HTMLParagraphElement>('#account-status')!;
const connectButton = document.querySelector<HTMLButtonElement>('#connect')!;
const nativePairSpace = document.querySelector<HTMLSelectElement>('#native-pair-space')!;
const nativePairAction = document.querySelector<HTMLButtonElement>('#native-pair-action')!;
const nativeCreateSpace = document.querySelector<HTMLButtonElement>('#native-create-space')!;
const nativePairStatus = document.querySelector<HTMLParagraphElement>('#native-pair-status')!;
const portInput = input('port');
const configuredOrigin = document.querySelector<HTMLMetaElement>(
    'meta[name="cloud-worker-origin"]')?.content;
// In launcher mode the browser's install asks the CloudChromium service for a
// sandbox; the worker origin arrives with the session after Connect.
const launcherMode = configuredOrigin === 'launcher';
let pinnedEndpoint = configuredOrigin && !launcherMode ?
    pinnedWorkerEndpoint(configuredOrigin) : null;
const loginHandler = new PageHandlerRemote();
PageHandlerFactory.getRemote().createPageHandler(
    loginHandler.$.bindNewPipeAndPassReceiver());

const MAX_FRAME_PIXELS = 8192 * 4096;

// "Signed in as <email>" when the browser is signed in to a CloudChromium
// account (Settings, or an earlier sign-in). Empty otherwise.
let accountLabel = '';

async function refreshAccountLabel() {
  try {
    const {account} = await loginHandler.getAccount();
    accountLabel = account ? `Signed in as ${account.displayName}` : '';
  } catch {
    accountLabel = '';
  }
  if (!productSession) {
    accountStatus.textContent = accountLabel || 'Not signed in';
  }
}

let selected: Connection|null = null;
let productSession: ProductSession|null = null;
let pairableSpaces: PairableSpace[] = [];
let active: AbortController|null = null;
let socket: WebSocket|null = null;
let connectTimeout: number|undefined;

function input(id: string): HTMLInputElement {
  return document.querySelector<HTMLInputElement>(`#${id}`)!;
}

function readSelection(): Connection|null {
  const endpoint = configuredOrigin === '' ?
      loopbackWorkerEndpoint(portInput.valueAsNumber) : pinnedEndpoint;
  const spaceId = input('space-id').value.trim();
  const pageId = input('page-id').value.trim();
  const epoch = input('lease-epoch').valueAsNumber;
  const runtimeGeneration = input('runtime-generation').valueAsNumber;
  if (!endpoint || !Number.isSafeInteger(epoch) || epoch < 0 ||
      !Number.isSafeInteger(runtimeGeneration) || runtimeGeneration < 0 ||
      !productSession || productSession.expiresAtMs <= Date.now() || !spaceId || !pageId) {
    return null;
  }
  return {endpoint, epoch, spaceId, pageId, runtimeGeneration};
}

let nextViewerRequestId = 0;

async function requestViewer(operation: ViewerOperation, signal: AbortSignal,
                             body = '', transferId = ''): Promise<Response> {
  signal.throwIfAborted();
  const id = nextViewerRequestId = (nextViewerRequestId + 1) >>> 0;
  const cancel = () => loginHandler.cancelViewerRequest(id);
  signal.addEventListener('abort', cancel, {once: true});
  try {
    const {status, responseBody} =
        await loginHandler.viewerRequest(id, operation, transferId, body);
    signal.throwIfAborted();
    if (status < 200 || status > 599) {
      throw new Error('viewer_transport_unavailable');
    }
    return new Response(responseBody || null, {status});
  } finally {
    signal.removeEventListener('abort', cancel);
  }
}

async function requestProductSpaces(): Promise<unknown> {
  const response = await requestViewer(
      ViewerOperation.kListSpaces, AbortSignal.timeout(6000));
  if (!response.ok) {
    throw new Error('space_list_unavailable');
  }
  return response.json();
}

function stop(message: string, canReconnect: boolean) {
  active?.abort();
  active = null;
  stopControls();
  socket?.close();
  socket = null;
  clearTimeout(connectTimeout);
  connectTimeout = undefined;
  canvas.width = canvas.height = 0;
  canvas.hidden = true;
  placeholder.hidden = false;
  placeholder.textContent = canReconnect ? 'The remote tab is disconnected.' :
                                            'Connect to a worker to see its tab.';
  scope.textContent = 'Observe only';
  status.textContent = message;
  document.title = canReconnect ? 'Cloud tab · Disconnected' : 'Cloud Tab Viewer';
  if (!canReconnect) {
    resetMove();
    selected = null;
  }
  settings.disabled = selected !== null;
  actions.hidden = selected === null;
  reconnect.hidden = selected === null;
}

function handleSocket(current: AbortController, config: Connection,
                      session: ViewerSession) {
  const ws = new WebSocket(workerUrl(config.endpoint.socket, '/viewer/ws'),
                           `cloud-chrome.viewer.${session.ticket}`);
  socket = ws;
  ws.binaryType = 'arraybuffer';
  let ready = false;
  let decoding = false;
  let pending: ViewerFrame|null = null;
  let newestRevision: FrameRevision|null = null;

  // Decode one frame at a time and keep only the newest pending frame.
  async function draw() {
    if (decoding || !pending || current.signal.aborted) {
      return;
    }
    const frame = pending;
    pending = null;
    decoding = true;
    try {
      const bitmap = await createImageBitmap(new Blob([frame.jpeg], {
        type: 'image/jpeg',
      }));
      try {
        if (current.signal.aborted || frame.revision !== newestRevision) {
          return;
        }
        if (bitmap.width * bitmap.height > MAX_FRAME_PIXELS) {
          stop('The worker frame is too large', true);
          return;
        }
        if (canvas.width !== bitmap.width || canvas.height !== bitmap.height) {
          canvas.width = bitmap.width;
          canvas.height = bitmap.height;
        }
        context.drawImage(bitmap, 0, 0);
        if (canvas.hidden) {
          placeholder.hidden = true;
          canvas.hidden = false;
          status.textContent = 'Connected';
        }
        controlsFramePresented(frame.revision);
      } finally {
        bitmap.close();
      }
    } catch {
      if (!current.signal.aborted && frame.revision === newestRevision) {
        stop('The worker sent an unreadable frame', true);
      }
    } finally {
      decoding = false;
      void draw();
    }
  }

  current.signal.addEventListener('abort', () => { pending = null; },
                                  {once: true});
  ws.addEventListener('message', event => {
    if (current.signal.aborted) {
      return;
    }
    const data: unknown = event.data;
    if (typeof data === 'string') {
      const kind = readSurfaceEvent(data, session.surface);
      if (kind === 'ended') {
        stop('The worker ended this viewing session', true);
      } else if (kind === 'ready' && !ready) {
        ready = true;
        clearTimeout(connectTimeout);
        connectTimeout = undefined;
        const {spaceId, pageId, runtimeGeneration, streamGeneration} =
            session.surface;
        scope.textContent =
            `${spaceId} / ${pageId} · Runtime ${runtimeGeneration} · Stream ${streamGeneration} · Observe only`;
        placeholder.textContent = 'Waiting for the first frame.';
        status.textContent = 'Waiting for pixels';
        startMove(config, async (path, signal, body) => {
          const operation = path === '/product/spaces' ? ViewerOperation.kListSpaces :
              path === '/transfers' ? ViewerOperation.kMoveTab : ViewerOperation.kReadMove;
          const response = await requestViewer(
              operation, AbortSignal.any([signal, AbortSignal.timeout(body ? 32_000 : 6_000)]),
              body ? JSON.stringify(body) : '',
              operation === ViewerOperation.kReadMove ? path.slice('/transfers/'.length) : '');
          if (!response.ok) {
            throw new Error('move_request_failed');
          }
          return response.json();
        });
        startControls(command => sendCommand(current, config, command));
      } else {
        stop('The worker did not confirm the selected surface', true);
      }
      return;
    }
    const frame = ready ? readViewerFrame(data, session.frameProtocol) : null;
    if (!frame) {
      stop('The worker sent an unexpected frame', true);
      return;
    }
    const revision = frame.revision;
    if (revision) {
      if (newestRevision) {
        if (revision.documentGeneration < newestRevision.documentGeneration ||
            revision.surfaceRevision < newestRevision.surfaceRevision ||
            (revision.surfaceRevision === newestRevision.surfaceRevision &&
             revision.documentGeneration !== newestRevision.documentGeneration)) {
          return;
        }
        if (revision.surfaceRevision === newestRevision.surfaceRevision) {
          frame.revision = newestRevision;
        }
      }
      if (frame.revision !== newestRevision) {
        newestRevision = frame.revision;
        controlsFramePresented(null);
      }
    }
    pending = frame;
    void draw();
  });
  ws.addEventListener('close', () => {
    if (!current.signal.aborted) {
      stop('The viewing connection closed', true);
    }
  });
}

async function sendCommand(current: AbortController, config: Connection,
                           command: ViewerCommand): Promise<unknown> {
  const requestId = crypto.randomUUID();
  const response = await requestViewer(ViewerOperation.kViewerCommand,
      AbortSignal.any([current.signal, AbortSignal.timeout(5500)]), JSON.stringify({
      protocolVersion: 'v1',
      requestId,
      spaceId: config.spaceId,
      pageId: config.pageId,
      expectedEpoch: config.epoch,
      expectedRuntimeGeneration: config.runtimeGeneration,
      method: command.method,
      ...('documentGeneration' in command ?
          {expectedDocumentGeneration: command.documentGeneration} : {}),
      params: 'params' in command ? command.params : {},
      deadlineMs: Date.now() + 5000,
    }));
  if (!response.ok) {
    throw new Error('viewer_command_failed');
  }
  const result: unknown = await response.json();
  if (typeof result !== 'object' || result === null) {
    throw new Error('viewer_command_receipt_invalid');
  }
  const receipt = result as Record<string, unknown>;
  if (receipt['requestId'] !== requestId || receipt['status'] !== 'applied' ||
      receipt['runtimeGeneration'] !== config.runtimeGeneration) {
    throw new Error('viewer_command_not_applied');
  }
  return receipt['result'];
}

async function connect(config: Connection) {
  const current = new AbortController();
  active = current;
  settings.disabled = true;
  actions.hidden = false;
  reconnect.hidden = true;
  status.textContent = 'Connecting';
  document.title = 'Cloud tab · Connecting';
  placeholder.textContent = 'Requesting a viewing session.';
  connectTimeout = window.setTimeout(() => {
    if (!current.signal.aborted) {
      stop('The worker did not confirm the viewing surface in time', true);
    }
  }, 10_000);

  try {
    const response = await requestViewer(ViewerOperation.kOpenViewer, current.signal,
        JSON.stringify({
        protocolVersion: 'v1',
        requestId: crypto.randomUUID(),
        spaceId: config.spaceId,
        pageId: config.pageId,
        expectedEpoch: config.epoch,
        expectedRuntimeGeneration: config.runtimeGeneration,
        method: 'page.stream',
        params: {frameProtocol: DOCUMENT_JPEG_PROTOCOL},
        deadlineMs: Date.now() + 8000,
      }));
    if (current.signal.aborted) {
      return;
    }
    if (response.status !== 201) {
      stop(response.status === 401 ? 'Product session expired or was revoked' :
                                     'The worker declined this viewing session',
           true);
      return;
    }
    const rawSession: unknown = await response.json();
    if (current.signal.aborted) {
      return;
    }
    const session = readSession(rawSession, {
      spaceId: config.spaceId,
      pageId: config.pageId,
      runtimeGeneration: config.runtimeGeneration,
    });
    if (!session) {
      stop('The worker returned a mismatched viewing session', true);
      return;
    }
    handleSocket(current, config, session);
  } catch {
    if (!current.signal.aborted) {
      stop('Could not reach the configured worker', true);
    }
  }
}

function showPinnedEndpoint(endpoint: WorkerEndpoint) {
  portInput.disabled = true;
  document.querySelector<HTMLLabelElement>('#port-label')!.hidden = true;
  const endpointLabel = document.querySelector<HTMLParagraphElement>('#worker-endpoint')!;
  endpointLabel.textContent = endpoint.http;
  endpointLabel.hidden = false;
}

if (pinnedEndpoint) {
  showPinnedEndpoint(pinnedEndpoint);
} else if (launcherMode) {
  portInput.disabled = true;
  document.querySelector<HTMLLabelElement>('#port-label')!.hidden = true;
  signIn.textContent = 'Connect to cloud';
  if (new URLSearchParams(window.location.search).has('move')) {
    accountStatus.textContent =
        'Connect to cloud, then pair this Space to move that tab.';
  }
} else if (configuredOrigin !== '') {
  settings.disabled = true;
  status.textContent = 'The configured worker origin is invalid';
}

form.addEventListener('submit', event => {
  event.preventDefault();
  if (selected) {
    return;
  }
  selected = readSelection();
  if (!selected) {
    status.textContent = 'Check the connection details';
    return;
  }
  void connect(selected);
});
reconnect.addEventListener('click', () => {
  if (selected && !active) {
    void connect(selected);
  }
});
disconnect.addEventListener('click', () => {
  stop('Disconnected', false);
  input('space-id').focus();
});
signIn.addEventListener('click', async () => {
  signIn.disabled = true;
  cancelSignIn.hidden = false;
  accountStatus.textContent = launcherMode ?
      'Starting your cloud sandbox… this can take up to a minute.' :
      'Opening secure sign-in…';
  try {
    const result = await loginHandler.signIn();
    const session = result.session;
    if (!session) {
      throw new Error('sign_in_failed');
    }
    if (launcherMode) {
      // The browser already checked the origin (https *.on.boat.dev, or
      // loopback only under a test switch).
      const loopback = /^http:\/\/127\.0\.0\.1:(\d+)$/.exec(session.workerOrigin);
      const endpoint = loopback ? loopbackWorkerEndpoint(Number(loopback[1])) :
                                  pinnedWorkerEndpoint(session.workerOrigin);
      if (!endpoint) {
        throw new Error('invalid_worker_origin');
      }
      pinnedEndpoint = endpoint;
      showPinnedEndpoint(endpoint);
    }
    const sessionInfo: ProductSession = {
      subjectId: session.subjectId,
      expiresAtMs: session.expiresAtMs,
      credentialType: session.credentialType as 'product-session',
    };
    if (sessionInfo.credentialType !== 'product-session' ||
        !sessionInfo.subjectId || sessionInfo.expiresAtMs <= Date.now()) {
      throw new Error('invalid_session');
    }
    productSession = sessionInfo;
    await refreshAccountLabel();
    const connected = launcherMode ? 'Connected to your cloud sandbox' :
                                     `Signed in · ${sessionInfo.subjectId}`;
    accountStatus.textContent =
        accountLabel ? `${accountLabel} · ${connected}` : connected;
    signIn.hidden = true;
    cancelSignIn.hidden = true;
    signOut.hidden = false;
    nativeCreateSpace.disabled = false;
    connectButton.disabled = false;
    initLocalMoves(loginHandler, requestProductSpaces);
    await refreshPairableSpaces();
    await refreshLocalMoves();
  } catch {
    accountStatus.textContent = await signInFailureText();
    signIn.disabled = false;
    cancelSignIn.hidden = true;
  }
});

async function signInFailureText(): Promise<string> {
  try {
    const {message, systemId} = await loginHandler.lastSignInMessage();
    if (message) {
      return systemId ? `${message} System ID: ${systemId}` : message;
    }
  } catch {
    // Fall through to the generic message.
  }
  return launcherMode ? 'Could not connect to the cloud. Try again.' :
                        'Sign-in failed. Try again.';
}
nativePairAction.addEventListener('click', async () => {
  const spaceId = nativePairSpace.value;
  const space = pairableSpaces.find(entry => entry.id === spaceId);
  if (!space || !productSession) {
    nativePairStatus.textContent = 'Sign in and choose an active Space you own.';
    return;
  }
  nativePairAction.disabled = true;
  nativeCreateSpace.disabled = true;
  nativePairStatus.textContent = 'Pairing this browser profile…';
  try {
    const response = await loginHandler.pairNativeSpace(space.id);
    const result = response.result;
    if (!result.success || result.status !== 'paired' ||
        result.productSpaceId !== space.id || !result.localSpaceId) {
      throw new Error('pairing_mismatch');
    }
    await refreshPairableSpaces();
    await refreshLocalMoves();
    const currentSpace = pairableSpaces.find(entry => entry.id === space.id);
    if (!currentSpace ||
        Number(result.runtimeGeneration) !== currentSpace.runtimeGeneration) {
      throw new Error('paired_space_generation_mismatch');
    }
    nativePairSpace.value = currentSpace.id;
    input('space-id').value = currentSpace.id;
    input('lease-epoch').value = String(currentSpace.epoch);
    input('runtime-generation').value = String(currentSpace.runtimeGeneration);
    nativePairStatus.textContent = result.controlReady ?
        `Paired local profile ${result.localSpaceId}` :
        `Paired local profile ${result.localSpaceId}; waiting for a fresh control lease.`;
  } catch {
    nativePairStatus.textContent = 'Pairing failed or the Space changed. Refresh Spaces and retry.';
  } finally {
    nativePairAction.disabled = false;
    nativeCreateSpace.disabled = productSession === null;
  }
});
nativePairSpace.addEventListener('change', () => {
  nativePairAction.disabled = !nativePairSpace.value;
});
nativeCreateSpace.addEventListener('click', async () => {
  nativeCreateSpace.disabled = true;
  nativePairAction.disabled = true;
  nativePairStatus.textContent = 'Creating and pairing a local Space…';
  try {
    const response = await loginHandler.createAndPairNativeSpace();
    const result = response.result;
    if (!result.success || !result.localSpaceId || !result.productSpaceId ||
        !result.runtimeGeneration) {
      throw new Error('local_space_pair_failed');
    }
    await refreshPairableSpaces();
    await refreshLocalMoves();
    const space = pairableSpaces.find(item => item.id === result.productSpaceId);
    if (!space || Number(result.runtimeGeneration) !== space.runtimeGeneration) {
      throw new Error('created_space_not_visible_or_stale');
    }
    nativePairSpace.value = space.id;
    input('space-id').value = space.id;
    input('lease-epoch').value = String(space.epoch);
    input('runtime-generation').value = String(space.runtimeGeneration);
    nativePairStatus.textContent = result.controlReady ?
        `Created and paired local profile ${result.localSpaceId}` :
        `Created and paired local profile ${result.localSpaceId}; waiting for a fresh control lease.`;
  } catch {
    nativePairStatus.textContent = 'Local Space creation failed or could not be paired.';
  } finally {
    nativeCreateSpace.disabled = productSession === null;
    nativePairAction.disabled = !nativePairSpace.value;
  }
});
cancelSignIn.addEventListener('click', async () => {
  cancelSignIn.disabled = true;
  await loginHandler.cancelSignIn();
  cancelSignIn.disabled = false;
});
signOut.addEventListener('click', async () => {
  signOut.disabled = true;
  stop('Disconnecting viewer', false);
  try {
    const result = await loginHandler.signOut();
    if (!result.success) throw new Error('logout_failed');
  } catch {
    signOut.disabled = false;
    accountStatus.textContent = 'Sign-out could not be confirmed. Retry.';
    return;
  }
  productSession = null;
  resetLocalMoves();
  pairableSpaces = [];
  nativePairSpace.replaceChildren(new Option('Sign in to load Spaces', ''));
  nativePairSpace.disabled = true;
  nativePairAction.disabled = true;
  nativeCreateSpace.disabled = true;
  nativePairStatus.textContent = 'Not paired';
  connectButton.disabled = true;
  signOut.hidden = true;
  signOut.disabled = false;
  signIn.hidden = false;
  signIn.disabled = false;
  cancelSignIn.hidden = true;
  accountStatus.textContent = accountLabel || 'Not signed in';
  status.textContent = 'Signed out';
});
window.addEventListener('pagehide', () => stop('Disconnected', false));
void refreshAccountLabel();

async function refreshPairableSpaces() {
  try {
    const response = await loginHandler.listNativeSpaces();
    pairableSpaces = response.spaces.map(space => ({
      id: space.id,
      name: space.name,
      runtimeGeneration: Number(space.runtimeGeneration),
      epoch: Number(space.epoch),
      expiresAtMs: space.expiresAtMs,
    }));
    nativePairSpace.replaceChildren(
        new Option('Choose an active Space', ''),
        ...pairableSpaces.map(space => new Option(space.name, space.id)));
    nativePairSpace.disabled = pairableSpaces.length === 0;
    nativePairAction.disabled = pairableSpaces.length === 0;
    nativeCreateSpace.disabled = productSession === null;
    nativePairStatus.textContent = pairableSpaces.length === 0 ?
        'No active Space with a current human lease is available.' : 'Not paired';
  } catch {
    pairableSpaces = [];
    nativePairSpace.replaceChildren(new Option('Spaces unavailable', ''));
    nativePairSpace.disabled = true;
    nativePairAction.disabled = true;
    nativeCreateSpace.disabled = productSession === null;
    nativePairStatus.textContent = 'Could not load active Spaces.';
  }
}

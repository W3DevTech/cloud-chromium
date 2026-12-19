// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import type {PageHandlerRemote} from './cloud_chrome_remote.mojom-webui.js';

interface MoveSource {
  handle: string;
  title: string;
  url: string;
}

interface MoveDestination {
  id: string;
  name: string;
  expiresAtMs: number;
}

interface MoveRecord {
  transferId: string;
  phase: string;
  result: {
    outcome: string;
    retryable: boolean;
    destinationReady: boolean;
    sourceClosed: boolean;
    sourceRetained: boolean;
    sourceState: string;
  };
}

const panel = document.querySelector<HTMLDetailsElement>('#local-move-panel')!;
const sourceSelect = document.querySelector<HTMLSelectElement>('#local-move-source')!;
const destinationSelect =
    document.querySelector<HTMLSelectElement>('#local-move-destination')!;
const startButton =
    document.querySelector<HTMLButtonElement>('#local-move-start')!;
const refreshButton =
    document.querySelector<HTMLButtonElement>('#local-move-refresh')!;
const cancelButton =
    document.querySelector<HTMLButtonElement>('#local-move-cancel')!;
const statusButton =
    document.querySelector<HTMLButtonElement>('#local-move-status')!;
const retryButton =
    document.querySelector<HTMLButtonElement>('#local-move-retry')!;
const newButton =
    document.querySelector<HTMLButtonElement>('#local-move-new')!;
const message = document.querySelector<HTMLElement>('#local-move-message')!;

let handler: PageHandlerRemote|null = null;
let listSpaces: (() => Promise<unknown>)|null = null;
let sources: MoveSource[] = [];
let destinations: MoveDestination[] = [];
let transferId = '';
let currentRecord: MoveRecord|null = null;
let startPending = false;
let actionPending = false;
let ambiguousStart = false;
let sessionGeneration = 0;

// Set when the tab context menu's "Move tab to Cloud Space…" opened this page
// (chrome://cloud-chrome-remote/?move=<url>): the panel opens and the first
// listed tab with that URL is preselected. The move still needs a click.
const requestedMoveUrl = (() => {
  const value = new URLSearchParams(window.location.search).get('move');
  try {
    const url = value ? new URL(value) : null;
    return url && (url.protocol === 'https:' || url.protocol === 'http:') ?
        url.href : '';
  } catch {
    return '';
  }
})();
if (requestedMoveUrl) {
  panel.open = true;
}

function preselectRequestedSource() {
  if (!requestedMoveUrl || sourceSelect.value) {
    return;
  }
  const match = sources.find(source => {
    try {
      return new URL(source.url).href === requestedMoveUrl;
    } catch {
      return false;
    }
  });
  if (match) {
    sourceSelect.value = match.handle;
  }
}

function record(value: unknown): Record<string, unknown>|null {
  return typeof value === 'object' && value !== null && !Array.isArray(value) ?
      value as Record<string, unknown> : null;
}

function readMoveRecord(value: unknown): MoveRecord|null {
  const row = record(value);
  const result = record(row?.['result']);
  if (typeof row?.['transferId'] !== 'string' || typeof row['phase'] !== 'string' ||
      typeof result?.['outcome'] !== 'string') {
    return null;
  }
  return {
    transferId: row['transferId'],
    phase: row['phase'],
    result: {
      outcome: result['outcome'],
      retryable: result['retryable'] === true,
      destinationReady: result['destinationReady'] === true,
      sourceClosed: result['sourceClosed'] === true,
      sourceRetained: result['sourceRetained'] === true,
      sourceState: typeof result['sourceState'] === 'string' ?
          result['sourceState'] : 'unknown',
    },
  };
}

function render() {
  panel.hidden = handler === null;
  const selectedSource = sources.some(item => item.handle === sourceSelect.value);
  const selectedDestination =
      destinations.some(item => item.id === destinationSelect.value &&
          item.expiresAtMs > Date.now());
  const terminal = currentRecord !== null &&
      ['completed', 'failed', 'cancelled'].includes(currentRecord.phase);
  sourceSelect.disabled = sources.length === 0 || startPending || actionPending ||
      (transferId !== '' && !terminal);
  refreshButton.disabled = startPending || actionPending ||
      (transferId !== '' && !terminal);
  destinationSelect.disabled = destinations.length === 0 || startPending ||
      actionPending || (transferId !== '' && !terminal);
  startButton.disabled = !selectedSource || !selectedDestination || startPending ||
      actionPending || transferId !== '';
  cancelButton.hidden = transferId === '' ||
      (!startPending && !currentRecord?.result?.retryable && terminal);
  cancelButton.disabled = actionPending;
  statusButton.hidden = transferId === '' || startPending;
  statusButton.disabled = actionPending;
  retryButton.hidden = transferId === '' ||
      (!ambiguousStart && !currentRecord?.result?.retryable);
  retryButton.disabled = actionPending || startPending;
  newButton.hidden = transferId === '' || !terminal;
  newButton.disabled = actionPending || startPending;
}

function showRecord(value: unknown) {
  const next = readMoveRecord(value);
  if (!next || next.transferId !== transferId) {
    message.textContent = 'The move outcome is not confirmed. Check the same move again.';
    statusButton.hidden = false;
    retryButton.hidden = false;
    return;
  }
  currentRecord = next;
  if (next.result.outcome === 'completed') {
    message.textContent = 'The destination confirmed the page. The local tab was closed.';
  } else if (next.result.outcome === 'cancelled') {
    message.textContent = 'The move was cancelled. The local tab remains open.';
  } else if (next.result.outcome === 'partial') {
    message.textContent = next.result.destinationReady ?
        next.result.sourceState === 'open' ?
            'The destination opened the page. The local tab remains open.' :
            next.result.sourceState === 'closed' ?
                'The destination opened the page and the source is closed.' :
                'The destination opened the page, but the source state is unconfirmed.' :
        next.result.sourceState === 'open' ?
            'The transfer ended partially. The local tab remains open.' :
            'The transfer ended partially; check the local tab before trying again.';
  } else if (next.result.outcome === 'failed') {
    message.textContent = next.result.sourceState === 'open' ?
        'The transfer failed. The local tab remains open.' :
        'The transfer failed; check the local tab before trying again.';
  } else if (next.result.outcome === 'uncertain') {
    message.textContent = 'The outcome is uncertain. Check or retry this same move.';
  } else {
    message.textContent = 'The destination is opening the page…';
  }
  ambiguousStart = false;
  render();
}

async function run(action: 'start'|'status'|'cancel'|'retry') {
  if (!handler || !transferId || actionPending) {
    return;
  }
  const currentHandler = handler;
  const currentGeneration = sessionGeneration;
  const currentTransferId = transferId;
  actionPending = action !== 'start';
  if (action === 'start') {
    startPending = true;
    message.textContent = 'Opening the page in the Cloud Space…';
  } else if (action === 'cancel') {
    message.textContent = 'Cancelling this move…';
  } else if (action === 'status') {
    message.textContent = 'Checking the move outcome…';
  } else {
    message.textContent = 'Retrying the same move…';
  }
  render();
  try {
    const response = await currentHandler.runLocalMove(currentTransferId, action);
    if (handler !== currentHandler || sessionGeneration !== currentGeneration ||
        transferId !== currentTransferId) {
      return;
    }
    if (!response.result.success) {
      const definitiveStartRejection = action === 'start' &&
          response.result.status >= 400 && response.result.status < 500 &&
          currentRecord === null;
      if (definitiveStartRejection) {
        transferId = '';
        ambiguousStart = false;
        message.textContent = 'The move was rejected before it started. Refresh tabs and Spaces, then choose again.';
      } else {
        ambiguousStart = action === 'start' || ambiguousStart;
        message.textContent = 'No confirmed response. Check or retry the same move ID.';
      }
      return;
    }
    let value: unknown;
    try {
      value = JSON.parse(response.result.responseBody);
    } catch {
      ambiguousStart = action === 'start' || ambiguousStart;
      message.textContent = 'The move response could not be verified. Check the same move.';
      return;
    }
    showRecord(value);
  } catch {
    if (handler === currentHandler && sessionGeneration === currentGeneration &&
        transferId === currentTransferId) {
      ambiguousStart = action === 'start' || ambiguousStart;
      message.textContent = 'No confirmed response. Check or retry the same move ID.';
    }
  } finally {
    if (handler === currentHandler && sessionGeneration === currentGeneration) {
      if (action === 'start') {
        startPending = false;
      } else {
        actionPending = false;
      }
      render();
    }
  }
}

export function initLocalMoves(
    pageHandler: PageHandlerRemote,
    getSpaces: () => Promise<unknown>) {
  handler = pageHandler;
  listSpaces = getSpaces;
  ++sessionGeneration;
  render();
  void refreshLocalMoves();
}

export function resetLocalMoves() {
  ++sessionGeneration;
  handler = null;
  listSpaces = null;
  sources = [];
  destinations = [];
  transferId = '';
  currentRecord = null;
  startPending = false;
  actionPending = false;
  ambiguousStart = false;
  sourceSelect.replaceChildren(new Option('Sign in and pair a local profile', ''));
  destinationSelect.replaceChildren(new Option('Choose a local tab first', ''));
  message.textContent = requestedMoveUrl ?
      'To move that tab: connect to the cloud above, pair this Space, then ' +
          'choose a Cloud destination here.' :
      'Sign in and pair this local profile.';
  render();
}

export async function refreshLocalMoves() {
  if (!handler || !listSpaces) {
    resetLocalMoves();
    return;
  }
  const currentHandler = handler;
  const currentGeneration = sessionGeneration;
  message.textContent = 'Loading local tabs and Cloud destinations…';
  try {
    const [sourceResponse, spacesValue] = await Promise.all([
      currentHandler.listLocalMoveSources(), listSpaces(),
    ]);
    if (handler !== currentHandler || sessionGeneration !== currentGeneration) {
      return;
    }
    sources = sourceResponse.sources.map(source => ({
      handle: source.opaqueHandle,
      title: source.title,
      url: source.url,
    }));
    const rows = Array.isArray(spacesValue) ? spacesValue : [];
    destinations = rows.flatMap(value => {
      const space = record(value);
      const lease = record(space?.['lease']);
      const expiresAtMs = lease?.['expiresAtMs'];
      const generation = space?.['runtimeGeneration'];
      if (typeof space?.['id'] !== 'string' || typeof space['name'] !== 'string' ||
          space['location'] !== 'cloud' || space['lifecycleState'] !== 'active' ||
          typeof generation !== 'number' || !Number.isSafeInteger(generation) ||
          lease?.['runtimeGeneration'] !== generation ||
          typeof expiresAtMs !== 'number' || expiresAtMs <= Date.now() ||
          lease?.['holder'] !== 'human' || lease['heldByYou'] !== true) {
        return [];
      }
      return [{id: space['id'], name: space['name'], expiresAtMs}];
    });
    sourceSelect.replaceChildren(
        new Option(sources.length ? 'Choose a local website tab' :
                      'Open a website tab in this Space first', ''),
        ...sources.map(source => new Option(
            source.title || source.url, source.handle)));
    destinationSelect.replaceChildren(
        new Option(destinations.length ? 'Choose a Cloud destination' :
                      'Open and take control of a Cloud Space first', ''),
        ...destinations.map(space => new Option(space.name, space.id)));
    sourceSelect.disabled = sources.length === 0;
    destinationSelect.disabled = destinations.length === 0;
    preselectRequestedSource();
    message.textContent = sourceResponse.truncated ?
        'Showing the first 128 eligible local tabs. Close tabs or choose one to continue.' :
        !sources.length ?
        'No eligible website tabs are open in the paired local Space.' :
        !destinations.length ?
            'No active Cloud destination with your human control is available.' :
            'Choose a local website tab and a Cloud destination.';
  } catch {
    if (handler !== currentHandler || sessionGeneration !== currentGeneration) {
      return;
    }
    sources = [];
    destinations = [];
    sourceSelect.replaceChildren(new Option('Local tab list unavailable', ''));
    destinationSelect.replaceChildren(new Option('Cloud Space list unavailable', ''));
    message.textContent = 'Could not load eligible tabs or Cloud destinations.';
  }
  render();
}

sourceSelect.addEventListener('change', render);
destinationSelect.addEventListener('change', render);
refreshButton.addEventListener('click', () => { void refreshLocalMoves(); });
startButton.addEventListener('click', async () => {
  if (!handler || transferId || !sourceSelect.value || !destinationSelect.value) {
    return;
  }
  const currentHandler = handler;
  const currentGeneration = sessionGeneration;
  startButton.disabled = true;
  message.textContent = 'Preparing the move…';
  try {
    const response = await currentHandler.beginLocalMove(
        sourceSelect.value, destinationSelect.value);
    if (handler !== currentHandler || sessionGeneration !== currentGeneration) {
      return;
    }
    if (!response.success || !response.transferId) {
      message.textContent = 'The selected tab or lease changed. Refresh and try again.';
      return;
    }
    transferId = response.transferId;
    currentRecord = null;
    render();
    void run('start');
  } catch {
    if (handler === currentHandler && sessionGeneration === currentGeneration) {
      message.textContent = 'Could not prepare this move. Refresh the tab list and retry.';
    }
  } finally {
    if (handler === currentHandler && sessionGeneration === currentGeneration) {
      render();
    }
  }
});

cancelButton.addEventListener('click', () => { void run('cancel'); });
statusButton.addEventListener('click', () => { void run('status'); });
retryButton.addEventListener('click', () => { void run('retry'); });
newButton.addEventListener('click', () => {
  transferId = '';
  currentRecord = null;
  void refreshLocalMoves();
});

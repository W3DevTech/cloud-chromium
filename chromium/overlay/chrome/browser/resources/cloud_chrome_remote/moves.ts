// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

export interface MoveIdentity {
  spaceId: string;
  pageId: string;
  runtimeGeneration: number;
  epoch: number;
}

type MovePath = '/product/spaces'|'/transfers'|`/transfers/${string}`;
type MoveRequest = (path: MovePath, signal: AbortSignal, body?: TransferInput) => Promise<unknown>;

interface TransferInput {
  transferId: string;
  sourceSpaceId: string;
  sourcePageId: string;
  sourceRuntimeGeneration: number;
  sourceEpoch: number;
  sourceTabGeneration: number;
  sourceDocumentIdentity?: string;
  destinationSpaceId: string;
  destinationRuntimeGeneration: number;
  destinationEpoch: number;
  url: string;
  deadlineMs: number;
}

interface Destination {
  id: string;
  runtimeGeneration: number;
  epoch: number;
  expiresAtMs: number;
}

interface ActiveMove {
  identity: MoveIdentity;
  request: MoveRequest;
  connection: AbortController;
  destinations: Destination[]|null;
  source: {url: string; generation: number; documentIdentity?: string}|null;
  pending: TransferInput|null;
  waiting: boolean;
  canRetry: boolean;
  settled: boolean;
}

const panel = document.querySelector<HTMLDetailsElement>('#move-panel')!;
const form = document.querySelector<HTMLFormElement>('#move-form')!;
const destination = document.querySelector<HTMLSelectElement>('#move-destination')!;
const submit = document.querySelector<HTMLButtonElement>('#move-submit')!;
const refresh = document.querySelector<HTMLButtonElement>('#move-refresh')!;
const retry = document.querySelector<HTMLButtonElement>('#move-retry')!;
const newMove = document.querySelector<HTMLButtonElement>('#move-new')!;
const status = document.querySelector<HTMLElement>('#move-status')!;
let active: ActiveMove|null = null;

function record(value: unknown): Record<string, unknown>|null {
  return typeof value === 'object' && value !== null && !Array.isArray(value) ?
      value as Record<string, unknown> : null;
}

function destinationFromSpace(value: unknown): Destination|null {
  const space = record(value);
  const lease = record(space?.['lease']);
  const id = space?.['id'];
  const runtimeGeneration = space?.['runtimeGeneration'];
  const epoch = lease?.['epoch'];
  const expiresAtMs = lease?.['expiresAtMs'];
  if (typeof id !== 'string' || id.length === 0 || id.length > 512 ||
      typeof runtimeGeneration !== 'number' || !Number.isSafeInteger(runtimeGeneration) ||
      runtimeGeneration < 0 || space?.['lifecycleState'] !== 'active' ||
      lease?.['holder'] !== 'human' || lease['heldByYou'] !== true ||
      lease['runtimeGeneration'] !== runtimeGeneration || typeof epoch !== 'number' ||
      !Number.isSafeInteger(epoch) || epoch < 0 || typeof expiresAtMs !== 'number' ||
      !Number.isFinite(expiresAtMs) || expiresAtMs <= Date.now()) {
    return null;
  }
  return {id, runtimeGeneration, epoch, expiresAtMs};
}

function render() {
  panel.hidden = !active?.destinations;
  const locked = !active?.source || active.waiting ||
      active.pending !== null || active.destinations?.length === 0;
  submit.disabled = destination.disabled = locked;
  refresh.hidden = !active?.pending;
  retry.hidden = !active?.pending || !active.canRetry;
  newMove.hidden = !active?.source || !active.settled;
  refresh.disabled = retry.disabled = newMove.disabled = active?.waiting ?? false;
}

export function startMove(identity: MoveIdentity, request: MoveRequest) {
  const previous = active?.identity;
  if (previous?.spaceId === identity.spaceId && previous.pageId === identity.pageId &&
      previous.runtimeGeneration === identity.runtimeGeneration && previous.epoch === identity.epoch) {
    return;
  }
  resetMove();
  const move: ActiveMove = {
    identity, request, connection: new AbortController(), destinations: null,
    source: null, pending: null, waiting: false, canRetry: false, settled: false,
  };
  active = move;
  void loadDestinations(move);
}

async function loadDestinations(move: ActiveMove) {
  try {
    const result = await move.request('/product/spaces', move.connection.signal);
    if (active !== move || !Array.isArray(result)) {
      return;
    }
    const choices = result.map(destinationFromSpace).filter(entry => entry !== null);
    const source = choices.find(entry => entry.id === move.identity.spaceId);
    if (source?.runtimeGeneration !== move.identity.runtimeGeneration || source.epoch !== move.identity.epoch) {
      return;
    }
    move.destinations = choices.filter(entry => entry.id !== move.identity.spaceId);
    const prompt = new Option('Choose a Space', '', true, true);
    prompt.disabled = true;
    destination.replaceChildren(prompt, ...move.destinations.map(entry => new Option(entry.id, entry.id)));
    status.textContent = move.destinations.length === 0 ? 'Open and take control of another Space first.' : '';
    render();
  } catch {
    // The ordinary viewer also works when the management API is unavailable.
  }
}

export function setMoveSource(
    url: string, generation: number|undefined, documentIdentity?: string) {
  if (!active) {
    return;
  }
  active.source = generation !== undefined && /^https?:\/\//.test(url) ?
      {url, generation, ...(documentIdentity ? {documentIdentity} : {})} : null;
  render();
}

export function resetMove() {
  active?.connection.abort();
  active = null;
  destination.replaceChildren();
  panel.open = false;
  status.textContent = '';
  render();
}

function showOutcome(value: unknown, move: ActiveMove) {
  const item = record(value);
  const result = record(item?.['result']);
  if (!move.pending || item?.['transferId'] !== move.pending.transferId ||
      item['sourceSpaceId'] !== move.pending.sourceSpaceId ||
      item['destinationSpaceId'] !== move.pending.destinationSpaceId || !result) {
    throw new Error('Unexpected transfer reply');
  }
  move.canRetry = result['retryable'] === true;
  move.settled = !move.canRetry && ['completed', 'partial', 'failed', 'cancelled'].includes(String(result['outcome']));
  switch (result['outcome']) {
    case 'completed':
      status.textContent = result['destinationReady'] === true && result['sourceClosed'] === true ?
          'The destination is ready and the source tab closed.' : 'Check the recorded move outcome.';
      break;
    case 'partial':
      status.textContent = result['sourceRetained'] === true ?
          'The destination is ready. The source tab stayed open.' :
          'The destination is ready. The source tab state is uncertain.';
      break;
    case 'failed':
    case 'cancelled':
      status.textContent = result['sourceRetained'] === true ?
          'The move ended. The source tab stayed open.' : 'The move ended. Check the source tab.';
      break;
    case 'uncertain':
      status.textContent = 'The outcome is uncertain. Check or retry the same move.';
      break;
    default:
      status.textContent = 'The move is in progress. Check its outcome.';
  }
}

async function runMove(move: ActiveMove, action: 'submit'|'check') {
  if (active !== move || !move.pending || move.waiting) {
    return;
  }
  move.waiting = true;
  status.textContent = action === 'submit' ? 'Opening the URL in the destination Space…' : 'Checking the move…';
  render();
  try {
    const result = action === 'submit' ?
        await move.request('/transfers', move.connection.signal, {
          ...move.pending, deadlineMs: Date.now() + 30_000,
        }) : await move.request(`/transfers/${encodeURIComponent(move.pending.transferId)}`,
                                 move.connection.signal);
    if (active === move) {
      showOutcome(result, move);
    }
  } catch {
    if (active === move) {
      move.canRetry = true;
      move.settled = false;
      status.textContent = 'No confirmed outcome. Check or retry this move with the same ID.';
    }
  } finally {
    move.waiting = false;
    if (active === move) {
      render();
    }
  }
}

form.addEventListener('submit', event => {
  event.preventDefault();
  const move = active;
  const choice = move?.destinations?.find(entry => entry.id === destination.value);
  if (!move?.source || move.pending || !choice || choice.expiresAtMs <= Date.now()) {
    status.textContent = 'Choose a destination with a current control lease.';
    return;
  }
  const {identity, source} = move;
  move.pending = {
    transferId: crypto.randomUUID(), sourceSpaceId: identity.spaceId, sourcePageId: identity.pageId,
    sourceRuntimeGeneration: identity.runtimeGeneration, sourceEpoch: identity.epoch,
    sourceTabGeneration: source.generation, destinationSpaceId: choice.id,
    destinationRuntimeGeneration: choice.runtimeGeneration, destinationEpoch: choice.epoch,
    ...(source.documentIdentity ? {sourceDocumentIdentity: source.documentIdentity} : {}),
    url: source.url, deadlineMs: 0,
  };
  void runMove(move, 'submit');
});
refresh.addEventListener('click', () => { if (active) void runMove(active, 'check'); });
retry.addEventListener('click', () => { if (active?.canRetry) void runMove(active, 'submit'); });
newMove.addEventListener('click', () => {
  if (!active?.settled || active.waiting) {
    return;
  }
  active.pending = null;
  active.settled = false;
  destination.value = '';
  status.textContent = '';
  render();
});

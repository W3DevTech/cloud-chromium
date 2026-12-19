// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import {setMoveSource} from './moves.js';
import type {ViewerCommand} from './protocol.js';
import {decodeDownload, encodeUpload, VIEWER_MAX_FILE_BYTES} from './protocol.js';

interface PageState {
  url: string;
  title: string;
  loading: boolean;
  canGoBack: boolean;
  canGoForward: boolean;
  canControl: boolean;
  documentGeneration: number;
  surfaceRevision: number;
  transferGeneration?: number;
  documentIdentity?: string;
  viewportWidth: number;
  viewportHeight: number;
}

type CommandSender = (command: ViewerCommand) => Promise<unknown>;

interface ControlSession {
  send: CommandSender;
  state: PageState|null;
  waiting: boolean;
  timer?: number;
  update: number;
}

function element<T extends HTMLElement>(id: string): T {
  return document.querySelector<T>(`#${id}`)!;
}

const controls = element('controls');
const inputControls = element('input-controls');
const navigation = element<HTMLFormElement>('navigate');
const url = element<HTMLInputElement>('remote-url');
const go = element<HTMLButtonElement>('go');
const back = element<HTMLButtonElement>('back');
const forward = element<HTMLButtonElement>('forward');
const reload = element<HTMLButtonElement>('reload');
const title = element('remote-title');
const remoteStatus = element('remote-status');
const viewport = element('remote-viewport');
const stage = element('stage');
const canvas = element<HTMLCanvasElement>('surface');
const sendText = element<HTMLFormElement>('send-text');
const text = element<HTMLInputElement>('remote-text');
const insertText = element<HTMLButtonElement>('insert-text');
const resize = element<HTMLButtonElement>('resize');
const clipboard = element<HTMLTextAreaElement>('clipboard-text');
const clipboardRead = element<HTMLButtonElement>('clipboard-read');
const clipboardCopyLocal = element<HTMLButtonElement>('clipboard-copy-local');
const clipboardPaste = element<HTMLButtonElement>('clipboard-paste');
const clipboardStatus = element('clipboard-status');
const localFile = element<HTMLInputElement>('local-file');
const fileUpload = element<HTMLButtonElement>('file-upload');
const fileDownload = element<HTMLButtonElement>('file-download');
const fileCancel = element<HTMLButtonElement>('file-cancel');
const fileSave = element<HTMLAnchorElement>('file-save');
const fileStatus = element('file-status');

interface FileSelection {
  session: ControlSession;
  documentGeneration: number;
  revision: number;
  mode: 'upload'|'download';
  file?: File;
}

interface FrameRevision {
  documentGeneration: number;
  surfaceRevision: number;
}

let active: ControlSession|null = null;
let dragStart: {session: ControlSession; revision: number; point: Point}|null = null;
let suppressClick = false;
let fileSelection: FileSelection|null = null;
let fileOperation = 0;
let fileBusy = false;
let downloadUrl: string|null = null;
let displayedRevision: FrameRevision|null = null;

function displaysCurrentPage(state: PageState|undefined|null): boolean {
  return !!state && !!displayedRevision && !canvas.hidden &&
      displayedRevision.documentGeneration === state.documentGeneration &&
      displayedRevision.surfaceRevision === state.surfaceRevision;
}

function parseState(value: unknown): PageState|null {
  if (typeof value !== 'object' || value === null) {
    return null;
  }
  const state = value as Partial<PageState>;
  const {url, title, loading, canGoBack, canGoForward, canControl,
    documentGeneration, surfaceRevision, transferGeneration, documentIdentity,
    viewportWidth, viewportHeight} = state;
  if (typeof url !== 'string' || url.length > 4096 || typeof title !== 'string' ||
      title.length > 512 || typeof loading !== 'boolean' ||
      typeof canGoBack !== 'boolean' || typeof canGoForward !== 'boolean' ||
      typeof canControl !== 'boolean' || typeof documentGeneration !== 'number' ||
      !Number.isSafeInteger(documentGeneration) || documentGeneration < 0 ||
      typeof surfaceRevision !== 'number' || !Number.isSafeInteger(surfaceRevision) ||
      surfaceRevision < documentGeneration || typeof viewportWidth !== 'number' ||
      !Number.isFinite(viewportWidth) || viewportWidth <= 0 ||
      typeof viewportHeight !== 'number' || !Number.isFinite(viewportHeight) ||
      viewportHeight <= 0) {
    return null;
  }
  return {url, title, loading, canGoBack, canGoForward, canControl,
    documentGeneration, surfaceRevision, viewportWidth, viewportHeight,
    transferGeneration: typeof transferGeneration === 'number' &&
        Number.isSafeInteger(transferGeneration) && transferGeneration >= documentGeneration ?
        transferGeneration : undefined,
    documentIdentity: typeof documentIdentity === 'string' && documentIdentity.length <= 256 ?
        documentIdentity : undefined,
  };
}

function render(message?: string) {
  const state = active?.state;
  const ready = !!state?.canControl && !state.loading && !active?.waiting;
  const pointInputReady = ready && displaysCurrentPage(state);
  controls.hidden = active === null;
  inputControls.hidden = state?.canControl !== true;
  if (url !== document.activeElement || !ready) {
    url.value = state?.url ?? '';
  }
  title.textContent = state?.title ?? '';
  if (state) {
    // The existing vertical tab strip and its accessible tab name follow the
    // WebContents title. Keep the product state ahead of the remote page text.
    const pageTitle = state.title.replace(/[\u0000-\u001f\u007f-\u009f\u061c\u200e\u200f\u202a-\u202e\u2066-\u2069]/g, ' ')
                          .replace(/\s+/g, ' ').trim();
    const label = state.canControl ? 'Cloud tab · Control available' :
                                     'Cloud tab · View only';
    document.title = pageTitle ? label + ' · ' + pageTitle : label;
  } else if (active) {
    document.title = 'Cloud tab · Checking control';
  }
  viewport.textContent = state ?
      `${Math.round(state.viewportWidth)} × ${Math.round(state.viewportHeight)}` : '';
  url.disabled = go.disabled = reload.disabled = resize.disabled = !ready;
  back.disabled = !ready || !state?.canGoBack;
  forward.disabled = !ready || !state?.canGoForward;
  text.disabled = insertText.disabled = !pointInputReady;
  clipboardRead.disabled = clipboardPaste.disabled = !pointInputReady;
  stage.dataset['interactive'] = String(pointInputReady);
  stage.dataset['fileSelection'] = String(fileSelection !== null);
  localFile.disabled = fileDownload.disabled = !pointInputReady || fileBusy;
  fileUpload.disabled = localFile.disabled || !localFile.files?.length;
  fileCancel.hidden = fileSelection === null && downloadUrl === null;
  fileSave.hidden = !pointInputReady || downloadUrl === null;
  remoteStatus.textContent = message ?? (state?.loading ? 'Loading remote page' :
      state?.canControl ? 'Space control active' : 'Read-only view');
  setMoveSource(state?.url ?? '', ready ? state?.transferGeneration : undefined,
    ready ? state?.documentIdentity : undefined);
}

function scheduleState(session: ControlSession) {
  clearTimeout(session.timer);
  session.timer = window.setTimeout(() => void readState(session), 1000);
}

async function readState(session: ControlSession, message?: string) {
  if (active !== session || session.waiting) {
    return;
  }
  const update = ++session.update;
  try {
    const result = await session.send({method: 'page.viewer_state'});
    if (active !== session || session.update !== update) {
      return;
    }
    const next = parseState(result);
    if (!next?.canControl || (session.state &&
        session.state.surfaceRevision !== next.surfaceRevision)) {
      clearClipboard();
    }
    if (!next?.canControl || next.loading || (session.state &&
        (session.state.documentGeneration !== next.documentGeneration ||
         session.state.surfaceRevision !== next.surfaceRevision))) {
      clearFiles();
    }
    session.state = next;
    render(session.state ? message : 'Remote controls unavailable');
  } catch {
    if (active !== session || session.update !== update) {
      return;
    }
    session.state = null;
    clearClipboard();
    clearFiles();
    render('Could not refresh remote tab state');
  }
  scheduleState(session);
}

export function startControls(send: CommandSender) {
  stopControls();
  active = {send, state: null, waiting: false, update: 0};
  render('Checking Space control');
  void readState(active);
}

export function controlsFramePresented(revision: FrameRevision|null = null) {
  if (displayedRevision?.documentGeneration === revision?.documentGeneration &&
      displayedRevision?.surfaceRevision === revision?.surfaceRevision) {
    return;
  }
  displayedRevision = revision;
  if (active?.state && !displaysCurrentPage(active.state)) {
    clearClipboard();
    clearFiles();
  }
  render();
}

export function stopControls() {
  clearTimeout(active?.timer);
  active = null;
  displayedRevision = null;
  text.value = '';
  dragStart = null;
  suppressClick = false;
  clearClipboard();
  clearFiles();
  render();
}

function clearClipboard() {
  clipboard.value = '';
  clipboardStatus.textContent = '';
}

function clearDownload() {
  if (downloadUrl !== null) {
    URL.revokeObjectURL(downloadUrl);
    downloadUrl = null;
  }
  fileSave.removeAttribute('href');
  fileSave.removeAttribute('download');
  fileSave.hidden = true;
}

function clearFiles() {
  fileOperation++;
  fileSelection = null;
  fileBusy = false;
  localFile.value = '';
  fileStatus.textContent = '';
  clearDownload();
}

function isCurrentSelection(selection: FileSelection) {
  const state = selection.session.state;
  return active === selection.session && state?.canControl && !state.loading &&
      state.documentGeneration === selection.documentGeneration &&
      state.surfaceRevision === selection.revision && displaysCurrentPage(state);
}

function selectFileTarget(mode: FileSelection['mode']) {
  const session = active;
  const state = session?.state;
  const file = mode === 'upload' ? localFile.files?.[0] : undefined;
  if (!session || !state?.canControl || state.loading || session.waiting ||
      !displaysCurrentPage(state) || fileBusy || (mode === 'upload' && !file)) {
    return;
  }
  clearDownload();
  fileSelection = {session, documentGeneration: state.documentGeneration,
    revision: state.surfaceRevision, mode, file};
  fileStatus.textContent = mode === 'upload' ?
      'Click the file field in the remote tab.' :
      'Click the download link in the remote tab.';
  render();
}

async function transferSelectedFile(selection: FileSelection, location: Point) {
  const operation = ++fileOperation;
  fileSelection = null;
  if (!isCurrentSelection(selection)) {
    clearFiles();
    render();
    return;
  }
  fileBusy = true;
  fileStatus.textContent = selection.mode === 'upload' ? 'Uploading file…' : 'Getting file…';
  render();
  try {
    if (selection.mode === 'upload') {
      const payload = selection.file ? await encodeUpload(selection.file) : null;
      if (operation !== fileOperation || !isCurrentSelection(selection)) {
        return;
      }
      localFile.value = '';
      if (!payload) {
        fileStatus.textContent = 'Choose one file up to 256 KiB with a valid name.';
        return;
      }
      const {applied} = await perform('page.viewer_file_upload', {
        ...location, ...payload,
      });
      if (operation === fileOperation && isCurrentSelection(selection)) {
        fileStatus.textContent = applied ? 'File selected in the remote tab.' :
            'The remote file field did not accept the file.';
      }
    } else {
      const {applied, result} = await perform('page.viewer_file_download', {...location});
      if (operation !== fileOperation || !isCurrentSelection(selection)) {
        return;
      }
      const file = applied ? decodeDownload(result) : null;
      if (!file) {
        fileStatus.textContent = 'The selected remote link could not provide this file.';
        return;
      }
      downloadUrl = URL.createObjectURL(file.body);
      fileSave.href = downloadUrl;
      fileSave.download = file.fileName;
      fileSave.textContent = `Save ${file.fileName}`;
      fileStatus.textContent = 'File ready to save on this device.';
    }
  } catch {
    if (operation === fileOperation && isCurrentSelection(selection)) {
      fileStatus.textContent = 'Could not prepare the selected file.';
    }
  } finally {
    if (operation === fileOperation) {
      fileBusy = false;
      render();
    }
  }
}

type Effect = Exclude<ViewerCommand, {method: 'page.viewer_state'}>;

async function perform(method: Effect['method'], params: Record<string, unknown>):
    Promise<{applied: boolean; result?: unknown}> {
  const session = active;
  const state = session?.state;
  if (!session || !state?.canControl || state.loading || session.waiting) {
    return {applied: false};
  }
  const needsFrame = method === 'page.viewer_input' || method === 'page.viewer_clipboard' ||
      method === 'page.viewer_file_upload' || method === 'page.viewer_file_download';
  if (needsFrame && !displaysCurrentPage(state)) {
    return {applied: false};
  }
  clearTimeout(session.timer);
  session.update++;
  session.waiting = true;
  render('Sending remote command');
  let applied = false;
  let result: unknown;
  try {
    result = await session.send({method, documentGeneration: state.documentGeneration,
      params: {...params, surfaceRevision: state.surfaceRevision}});
    applied = true;
  } catch {
    // Never replay an action whose receipt might have been lost.
  } finally {
    if (active === session) {
      session.waiting = false;
      await readState(session, applied ? undefined : 'Remote command was not confirmed');
    }
  }
  return {applied, result};
}

interface Point {
  x: number;
  y: number;
}

function point(event: MouseEvent): Point|null {
  if (!displaysCurrentPage(active?.state) || canvas.width === 0 || canvas.height === 0) {
    return null;
  }
  const rect = canvas.getBoundingClientRect();
  const scale = Math.min(rect.width / canvas.width, rect.height / canvas.height);
  const width = canvas.width * scale;
  const height = canvas.height * scale;
  const x = (event.clientX - rect.left - (rect.width - width) / 2) / width;
  const y = (event.clientY - rect.top - (rect.height - height) / 2) / height;
  return x >= 0 && x < 1 && y >= 0 && y < 1 ? {x, y} : null;
}

for (const [button, action] of [[back, 'back'], [forward, 'forward'], [reload, 'reload']] as const) {
  button.addEventListener('click', () => void perform('page.viewer_navigate', {action}));
}
navigation.addEventListener('submit', event => {
  event.preventDefault();
  void perform('page.viewer_navigate', {action: 'goto', url: url.value.trim()});
});
sendText.addEventListener('submit', event => {
  event.preventDefault();
  const value = text.value;
  void perform('page.viewer_input', {type: 'text', text: value}).then(({applied}) => {
    if (applied && text.value === value) {
      text.value = '';
    }
  });
});
resize.addEventListener('click', () => {
  void perform('page.viewer_resize', {
    width: Math.min(1920, Math.max(240, Math.round(stage.clientWidth))),
    height: Math.min(1080, Math.max(160, Math.round(stage.clientHeight))),
  });
});
canvas.addEventListener('click', event => {
  const location = point(event);
  if (fileSelection !== null && location) {
    void transferSelectedFile(fileSelection, location);
    return;
  }
  if (fileBusy || fileSelection !== null) {
    return;
  }
  if (suppressClick) {
    suppressClick = false;
    return;
  }
  if (location) {
    void perform('page.viewer_input', {type: 'click', ...location});
  }
});
canvas.addEventListener('pointerdown', event => {
  const start = point(event);
  suppressClick = false;
  dragStart = !fileSelection && !fileBusy &&
      event.button === 0 && start && active?.state?.canControl ? {
    session: active, revision: active.state.surfaceRevision, point: start,
  } : null;
});
canvas.addEventListener('pointerup', event => {
  const start = dragStart;
  dragStart = null;
  const end = point(event);
  if (!start || !end || active !== start.session ||
      start.revision !== active.state?.surfaceRevision ||
      Math.hypot(end.x - start.point.x, end.y - start.point.y) < 0.015) {
    return;
  }
  suppressClick = true;
  void perform('page.viewer_input', {
    type: 'select', ...start.point, endX: end.x, endY: end.y,
  });
});
canvas.addEventListener('pointercancel', () => { dragStart = null; });
canvas.addEventListener('wheel', event => {
  const location = point(event);
  if (!location || !active?.state?.canControl || event.ctrlKey) {
    return;
  }
  event.preventDefault();
  const multiplier = event.deltaMode === 1 ? 16 : event.deltaMode === 2 ? 240 : 1;
  const bound = (delta: number) => Math.max(-1200, Math.min(1200, delta * multiplier));
  void perform('page.viewer_input', {
    type: 'scroll', ...location, deltaX: bound(event.deltaX), deltaY: bound(event.deltaY),
  });
}, {passive: false});

clipboardRead.addEventListener('click', async () => {
  const session = active;
  const revision = session?.state?.surfaceRevision;
  clearClipboard();
  const {applied, result} = await perform('page.viewer_clipboard', {operation: 'copy'});
  if (!session || active !== session || session.state?.surfaceRevision !== revision ||
      !session.state?.canControl) {
    return;
  }
  const selected = (result as {text?: unknown}|undefined)?.text;
  if (applied && typeof selected === 'string' && selected.length <= 16384) {
    clipboard.value = selected;
    clipboardStatus.textContent = 'Selection ready to copy locally.';
  } else {
    clipboardStatus.textContent = 'Select text in the remote tab and try again.';
  }
});
clipboardCopyLocal.addEventListener('click', async () => {
  if (!clipboard.value) {
    return;
  }
  try {
    await navigator.clipboard.writeText(clipboard.value);
    clipboardStatus.textContent = 'Copied to this device.';
  } catch {
    clipboard.select();
    clipboardStatus.textContent = 'Use your device’s copy shortcut to copy the selected text.';
  }
});
clipboardPaste.addEventListener('click', async () => {
  const session = active;
  const text = clipboard.value;
  if (!text) {
    clipboardStatus.textContent = 'Paste or enter text here first.';
    return;
  }
  const {applied} = await perform('page.viewer_clipboard', {operation: 'paste', text});
  if (active === session && session?.state?.canControl) {
    if (applied && clipboard.value === text) {
      clearClipboard();
    }
    clipboardStatus.textContent = applied ? 'Pasted into the remote field.' :
        'Focus a remote text field and try again.';
  }
});

localFile.addEventListener('change', () => {
  fileSelection = null;
  clearDownload();
  const file = localFile.files?.[0];
  if (file && file.size > VIEWER_MAX_FILE_BYTES) {
    localFile.value = '';
    fileStatus.textContent = 'Choose a file up to 256 KiB.';
  } else {
    fileStatus.textContent = '';
  }
  render();
});
fileUpload.addEventListener('click', () => selectFileTarget('upload'));
fileDownload.addEventListener('click', () => selectFileTarget('download'));
fileCancel.addEventListener('click', () => {
  clearFiles();
  render();
});

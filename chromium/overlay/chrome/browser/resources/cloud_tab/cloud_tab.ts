// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Draws the cloud page. The browser decides which document may be drawn, so
// the picture never belongs to another address than the one shown.

import type {BigBuffer} from '//resources/mojo/mojo/public/mojom/base/big_buffer.mojom-webui.js';

import {CardKind, PageCallbackRouter, PageHandlerFactory, PageHandlerRemote} from './cloud_tab.mojom-webui.js';
import {listenForInput} from './input.js';
import {DOCUMENT_JPEG_PROTOCOL, readViewerFrame} from './viewer_protocol.js';
import type {ViewerFrame} from './viewer_protocol.js';

// The worker's viewer grant lasts five minutes.
const RENEW_MS = 270_000;
const RETRY_MS = 1_000;

function element<T extends Element>(selector: string): T {
  return document.querySelector<T>(selector)!;
}
const canvas = element<HTMLCanvasElement>('#surface');
const context = canvas.getContext('2d')!;
const keys = element<HTMLTextAreaElement>('#keys');
const card = element<HTMLDivElement>('#card');
const cardText = element<HTMLParagraphElement>('#card-text');
const resume = element<HTMLButtonElement>('#resume');
const here = element<HTMLButtonElement>('#here');
const dialog = element<HTMLDialogElement>('#dialog');
const dialogText = element<HTMLInputElement>('#dialog-text');

const router = new PageCallbackRouter();
const handler = new PageHandlerRemote();

let socket: WebSocket|null = null;
let renewTimer: number|undefined;
let retryTimer: number|undefined;
// The only document whose frames may be drawn.
let announced = -1;
let latest: ViewerFrame|null = null;
let drawing = false;
let live = false;
let cardKind = CardKind.kNone;
let dialogId = '';

function blank() {
  canvas.hidden = true;
  canvas.width = canvas.height = 0;
}

async function draw() {
  if (drawing || !latest?.revision ||
      latest.revision.documentGeneration !== announced) {
    return;
  }
  const frame = latest;
  latest = null;
  drawing = true;
  try {
    const bitmap = await createImageBitmap(
        new Blob([frame.jpeg], {type: 'image/jpeg'}));
    if (frame.revision!.documentGeneration === announced) {
      canvas.width = bitmap.width;
      canvas.height = bitmap.height;
      context.drawImage(bitmap, 0, 0);
      canvas.hidden = false;
      // For browser tests.
      document.body.dataset['drawn'] = String(announced);
    }
    bitmap.close();
  } finally {
    drawing = false;
    void draw();
  }
}

function retry() {
  clearTimeout(retryTimer);
  retryTimer = setTimeout(() => live && handler.requestStream(), RETRY_MS);
}

function disconnect() {
  clearTimeout(renewTimer);
  clearTimeout(retryTimer);
  const old = socket;
  socket = null;
  old?.close();
}

router.setStream.addListener((url: string, ticket: string) => {
  clearTimeout(renewTimer);
  clearTimeout(retryTimer);
  if (!live) {
    return;
  }
  if (!ticket) {
    retry();
    return;
  }
  const next = new WebSocket(url, `cloud-chrome.viewer.${ticket}`);
  next.binaryType = 'arraybuffer';
  // The old socket stays until the new one delivers a picture.
  let previous = socket;
  socket = next;
  next.addEventListener('message', event => {
    const frame = readViewerFrame(event.data, DOCUMENT_JPEG_PROTOCOL);
    if (!frame) {
      return;  // Text messages announce the surface; frames are binary.
    }
    previous?.close();
    previous = null;
    latest = frame;
    void draw();
  });
  next.addEventListener('close', () => {
    previous?.close();
    if (socket === next) {
      socket = null;
      retry();
    }
  });
  renewTimer = setTimeout(() => handler.requestStream(), RENEW_MS);
});

function frameBytes(frame: BigBuffer): ArrayBuffer|null {
  if (frame.bytes) {
    return new Uint8Array(frame.bytes).buffer;
  }
  if (!frame.sharedMemory) {
    return null;
  }
  const {bufferHandle, size} = frame.sharedMemory;
  const mapped = bufferHandle.mapBuffer(0, size);
  const copy = mapped.result === Mojo.RESULT_OK ? mapped.buffer.slice(0, size) :
                                                  null;
  bufferHandle.close();
  return copy;
}

// An own computer's picture comes through the browser, which sends the next
// frame only after this answers.
router.showFrame.addListener(async (data: BigBuffer) => {
  const frame = readViewerFrame(frameBytes(data), DOCUMENT_JPEG_PROTOCOL);
  if (!frame || !live) {
    return;
  }
  latest = frame;
  // A picture that cannot be decoded is dropped like any other.
  await draw().catch(() => {});
});

router.setDocument.addListener((generation: number) => {
  if (generation !== announced) {
    announced = generation;
    blank();
  }
  void draw();
});

router.setLive.addListener((next: boolean) => {
  if (next === live) {
    return;
  }
  live = next;
  if (live) {
    handler.requestStream();
    keys.focus({preventScroll: true});
  } else {
    disconnect();
  }
});

router.showCard.addListener((
    kind: CardKind, text: string, computer: string) => {
  cardKind = kind;
  cardText.textContent = text;
  card.hidden = kind === CardKind.kNone;
  document.body.classList.toggle(
      'paused',
      kind === CardKind.kPaused || kind === CardKind.kLost ||
          kind === CardKind.kRestored || kind === CardKind.kRemoved);
  resume.hidden = kind !== CardKind.kLost && kind !== CardKind.kRestored;
  here.hidden = resume.hidden && kind !== CardKind.kRemoved;
  if (kind !== CardKind.kRestored) {
    resume.textContent = 'Try again';
  } else {
    resume.textContent =
        computer ? `Continue on ${computer}` : 'Continue in cloud';
  }
  here.textContent = navigator.platform.startsWith('Mac') ?
      'Open on This Mac' :
      'Open on This Computer';
});

router.setCursor.addListener((cursor: string) => {
  canvas.style.cursor = cursor;
});

router.setEditable.addListener((editable: boolean) => {
  // Keeps an on-screen or input-method keyboard in step with the page.
  keys.inputMode = editable ? 'text' : 'none';
});

router.showDialog.addListener(
    (id: string, kind: string, message: string, prompt: string,
     site: string) => {
      dialogId = id;
      if (!id) {
        dialog.close();
        return;
      }
      element('#dialog-site').textContent =
          kind === 'beforeunload' ? 'Leave this page?' : `${site} says`;
      element('#dialog-message').textContent =
          kind === 'beforeunload' ? 'Changes you made may not be saved.' :
                                    message;
      dialogText.hidden = kind !== 'prompt';
      dialogText.value = prompt;
      element<HTMLButtonElement>('#dialog-cancel').hidden = kind === 'alert';
      if (!dialog.open) {
        dialog.showModal();
      }
    });

function answer(accept: boolean) {
  const id = dialogId;
  dialogId = '';
  dialog.close();
  keys.focus({preventScroll: true});
  if (id) {
    handler.answerDialog(
        id, accept, accept && !dialogText.hidden ? dialogText.value : '');
  }
}
element('form').addEventListener('submit', event => {
  event.preventDefault();
  answer(true);
});
element('#dialog-cancel').addEventListener('click', () => answer(false));
dialog.addEventListener('cancel', event => {
  event.preventDefault();
  answer(false);
});

resume.addEventListener('click', () => handler.resume());
here.addEventListener('click', () => handler.bringBack());
document.addEventListener('pointerdown', () => {
  if (cardKind === CardKind.kPaused) {
    handler.resume();
  }
});
document.addEventListener('keydown', () => {
  if (cardKind === CardKind.kPaused) {
    handler.resume();
  }
});

PageHandlerFactory.getRemote().createPageHandler(
    router.$.bindNewPipeAndPassRemote(),
    handler.$.bindNewPipeAndPassReceiver());

listenForInput(canvas, keys, handler, () => live && !dialog.open);

let resizeTimer: number|undefined;
function sendViewport() {
  handler.setViewport(
      window.innerWidth, window.innerHeight, window.devicePixelRatio);
}
window.addEventListener('resize', () => {
  clearTimeout(resizeTimer);
  resizeTimer = setTimeout(sendViewport, 200);
});
// A window moved to a screen of another scale keeps its size.
function watchScale() {
  matchMedia(`(resolution: ${window.devicePixelRatio}dppx)`)
      .addEventListener('change', () => {
        sendViewport();
        watchScale();
      }, {once: true});
}
watchScale();
sendViewport();

// Without an owner nothing answers: a typed or copied address.
handler.onConnectionError.addListener(() => {
  live = false;
  disconnect();
  blank();
  cardText.textContent = 'This cloud tab is not available.';
  card.hidden = false;
  resume.hidden = here.hidden = true;
});

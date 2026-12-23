// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Collects the person's input over the picture and hands it to the browser,
// which adds the target itself.

import {InputAction, InputType, MouseButton} from './cloud_tab.mojom-webui.js';
import type {InputEvent, PageHandlerRemote} from './cloud_tab.mojom-webui.js';
import {editKey, mapKey, modifiersOf} from './key_map.js';

const BUTTONS = [
  MouseButton.kLeft, MouseButton.kMiddle, MouseButton.kRight, MouseButton.kBack,
  MouseButton.kForward,
];
const mac = navigator.platform.startsWith('Mac');

function blank(type: InputType): InputEvent {
  return {
    type,
    action: InputAction.kMove,
    x: 0,
    y: 0,
    button: MouseButton.kNone,
    buttons: 0,
    clickCount: 0,
    modifiers: 0,
    deltaX: 0,
    deltaY: 0,
    key: '',
    code: '',
    keyCode: 0,
    location: 0,
    text: '',
    commands: [],
  };
}

function modifierKeys(event: MouseEvent) {
  const {altKey, ctrlKey, metaKey, shiftKey} = event;
  return {altKey, ctrlKey, metaKey, shiftKey};
}

export function listenForInput(
    canvas: HTMLCanvasElement, keys: HTMLTextAreaElement,
    handler: PageHandlerRemote, active: () => boolean) {
  const send = (event: InputEvent) => handler.sendInput([event]);
  // A position as a fraction of the picture; kept inside it.
  const point = (event: {clientX: number, clientY: number}) => {
    const box = canvas.getBoundingClientRect();
    const fraction = (value: number) =>
        Math.min(0.999999, Math.max(0, value || 0));
    return {
      x: fraction((event.clientX - box.left) / box.width),
      y: fraction((event.clientY - box.top) / box.height),
    };
  };
  let clicks = 0;
  let clickedAt = 0;
  let clickedX = 0;
  let clickedY = 0;
  // On a Mac, Ctrl and a click is a right click, until the button is let go.
  let rightClick = false;

  const mouse = (event: PointerEvent, action: InputAction) => {
    if (!active()) {
      return;
    }
    const input = blank(InputType.kMouse);
    Object.assign(input, point(event));
    input.action = action;
    input.button = action === InputAction.kMove && !event.buttons ?
        MouseButton.kNone :
        BUTTONS[event.button] ?? MouseButton.kNone;
    input.buttons = event.buttons;
    input.clickCount = action === InputAction.kMove ? 0 : clicks;
    input.modifiers = modifiersOf(event, mac);
    if (rightClick) {
      input.button = input.button === MouseButton.kLeft ? MouseButton.kRight :
                                                          input.button;
      input.buttons = (input.buttons & ~3) | (input.buttons & 1 ? 2 : 0);
      input.modifiers = modifiersOf({...modifierKeys(event), ctrlKey: false}, mac);
    }
    send(input);
  };

  canvas.addEventListener('pointerdown', event => {
    event.preventDefault();
    keys.focus({preventScroll: true});
    canvas.setPointerCapture(event.pointerId);
    const near = Math.abs(event.clientX - clickedX) < 5 &&
        Math.abs(event.clientY - clickedY) < 5;
    clicks = near && event.timeStamp - clickedAt < 500 ? clicks % 3 + 1 : 1;
    clickedAt = event.timeStamp;
    clickedX = event.clientX;
    clickedY = event.clientY;
    rightClick = mac && event.ctrlKey && event.button === 0;
    mouse(event, InputAction.kDown);
  });
  canvas.addEventListener('pointerup', event => {
    mouse(event, InputAction.kUp);
    rightClick = false;
  });
  canvas.addEventListener(
      'pointermove', event => mouse(event, InputAction.kMove));
  canvas.addEventListener('contextmenu', event => event.preventDefault());
  canvas.addEventListener('wheel', event => {
    if (event.ctrlKey && !mac) {
      return;  // Ctrl and the wheel is this browser's zoom.
    }
    event.preventDefault();
    if (!active() || event.ctrlKey) {
      return;  // On a Mac this is a pinch.
    }
    const unit = event.deltaMode === 1 ? 40 :
        event.deltaMode === 2          ? canvas.clientHeight :
                                         1;
    const clamp = (value: number) =>
        Math.min(10000, Math.max(-10000, value * unit));
    const input = blank(InputType.kWheel);
    Object.assign(input, point(event));
    input.deltaX = clamp(event.deltaX);
    input.deltaY = clamp(event.deltaY);
    input.modifiers = modifiersOf(event, mac);
    send(input);
  }, {passive: false});

  // Keys held on the cloud page, by physical key.
  const held = new Map<string, InputEvent>();
  const key = (event: KeyboardEvent, down: boolean) => {
    if (!active() || event.isComposing || event.keyCode === 229 ||
        event.key === 'Dead') {
      return;
    }
    const id = event.code || event.key;
    if (!down) {
      const pressed = held.get(id);
      if (pressed) {
        held.delete(id);
        send({...pressed, action: InputAction.kUp, text: ''});
      }
      return;
    }
    const mapped = mapKey(event, mac);
    if (!mapped) {
      return;
    }
    const command = mac ? event.metaKey : event.ctrlKey;
    // Paste, copy and cut go through this computer's clipboard.
    const letter = editKey(event);
    if (command && letter === 'KeyV') {
      return;  // The paste event follows.
    }
    if (command && (letter === 'KeyC' || letter === 'KeyX')) {
      event.preventDefault();
      handler.copySelection(letter === 'KeyX');
      return;
    }
    event.preventDefault();
    const input = blank(InputType.kKey);
    input.action = InputAction.kDown;
    input.key = mapped.key.slice(0, 32);
    input.code = mapped.code.slice(0, 32);
    input.keyCode = Math.min(255, mapped.keyCode);
    input.location = mapped.location;
    input.modifiers = mapped.modifiers;
    input.text = mapped.text;
    input.commands = command && letter === 'KeyA' ? ['selectAll'] : [];
    held.set(id, input);
    send(input);
    // A Mac reports no release for a key let go while Cmd is down.
    if (mac && event.metaKey && event.key !== 'Meta') {
      held.delete(id);
      send({...input, action: InputAction.kUp, text: '', commands: []});
    }
  };
  keys.addEventListener('keydown', event => key(event, true));
  keys.addEventListener('keyup', event => key(event, false));

  const commit = (text: string) => {
    if (active() && text) {
      const input = blank(InputType.kText);
      input.text = text.slice(0, 4096);
      send(input);
    }
    keys.value = '';
  };
  // Input methods, emoji and dictation arrive as finished text.
  keys.addEventListener('compositionend', event => commit(event.data));
  keys.addEventListener('input', event => {
    const input = event as unknown as {isComposing: boolean, data: string|null};
    if (!input.isComposing && keys.value) {
      commit(keys.value);
    }
  });
  keys.addEventListener('paste', event => {
    event.preventDefault();
    const text = event.clipboardData?.getData('text/plain');
    if (active() && text) {
      handler.paste(text);
    }
  });

  const release = () => {
    held.clear();
    if (active()) {
      send(blank(InputType.kRelease));
    }
  };
  window.addEventListener('blur', release);
  window.addEventListener('focus', () => keys.focus({preventScroll: true}));
}

// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The cloud page runs on Linux, so this computer's keys are translated there.

const ALT = 1;
const CTRL = 2;
const META = 4;
const SHIFT = 8;

// With Ctrl (Cmd on a Mac) these edit the page; other combinations stay with
// the browser.
const EDIT_KEYS = new Set([
  'KeyA', 'KeyC', 'KeyX', 'KeyV', 'KeyZ', 'KeyY', 'KeyB', 'KeyI', 'KeyU',
  'KeyK', 'Enter', 'ArrowLeft', 'ArrowRight', 'ArrowUp', 'ArrowDown', 'Home',
  'End', 'Backspace', 'Delete',
]);

export interface Keys {
  key: string;
  code: string;
  keyCode: number;
  location: number;
  altKey: boolean;
  ctrlKey: boolean;
  metaKey: boolean;
  shiftKey: boolean;
}

export interface Mapped {
  key: string;
  code: string;
  keyCode: number;
  location: number;
  modifiers: number;
  text: string;
}

// The key by what the keyboard layout calls it, so that Ctrl+C is C on every
// layout. Layouts without Latin letters go by the key's place.
export function editKey(event: Keys): string {
  return /^[a-z]$/i.test(event.key) ? `Key${event.key.toUpperCase()}` :
                                      event.code;
}

export function modifiersOf(
    event: {
      altKey: boolean,
      ctrlKey: boolean,
      metaKey: boolean,
      shiftKey: boolean,
    },
    mac: boolean): number {
  // Cmd is what Ctrl is on the cloud's Linux.
  const ctrl = event.ctrlKey || (mac && event.metaKey);
  const meta = !mac && event.metaKey;
  return (event.altKey ? ALT : 0) | (ctrl ? CTRL : 0) | (meta ? META : 0) |
      (event.shiftKey ? SHIFT : 0);
}

// Null leaves the key to the browser.
export function mapKey(event: Keys, mac: boolean): Mapped|null {
  const command = mac ? event.metaKey : event.ctrlKey;
  // AltGr types characters on Windows and Linux keyboards.
  const altGr = !mac && event.ctrlKey && event.altKey && event.key.length === 1;
  if (command && !altGr && !EDIT_KEYS.has(editKey(event))) {
    return null;
  }
  if (!mac && event.metaKey) {
    return null;
  }
  // Browser keys: F5, F6, F11, F12, and Alt with the arrows for history.
  if (['F5', 'F6', 'F11', 'F12'].includes(event.key) ||
      (!mac && event.altKey && !event.ctrlKey &&
       (event.key === 'ArrowLeft' || event.key === 'ArrowRight'))) {
    return null;
  }
  const mapped: Mapped = {
    key: event.key,
    code: event.code,
    keyCode: event.keyCode,
    location: event.location,
    modifiers: modifiersOf(event, mac),
    text: '',
  };
  if (mac) {
    const replace = (key: string, keyCode: number, modifiers: number) => {
      mapped.key = mapped.code = key;
      mapped.keyCode = keyCode;
      mapped.modifiers = modifiers | (event.shiftKey ? SHIFT : 0);
    };
    // Cmd with arrows goes to the start or end; Option moves by word.
    if (event.metaKey && event.key === 'ArrowLeft') {
      replace('Home', 36, 0);
    } else if (event.metaKey && event.key === 'ArrowRight') {
      replace('End', 35, 0);
    } else if (event.metaKey && event.key === 'ArrowUp') {
      replace('Home', 36, CTRL);
    } else if (event.metaKey && event.key === 'ArrowDown') {
      replace('End', 35, CTRL);
    } else if (event.altKey && !event.metaKey &&
               ['ArrowLeft', 'ArrowRight', 'Backspace', 'Delete'].includes(
                   event.key)) {
      replace(event.key, event.keyCode, CTRL);
    } else if (event.ctrlKey && !event.metaKey && !event.altKey &&
               (editKey(event) === 'KeyA' || editKey(event) === 'KeyE')) {
      // A Mac's start and end of the line; Ctrl+A would select everything.
      const start = editKey(event) === 'KeyA';
      replace(start ? 'Home' : 'End', start ? 36 : 35, 0);
    }
  }
  if (event.key === 'Enter' && !command) {
    mapped.text = '\r';
  } else if (event.key.length === 1 && (altGr || (!command && !event.ctrlKey))) {
    mapped.text = event.key;
    // The character is the point, not the keys that made it.
    if (altGr || (mac && event.altKey)) {
      mapped.modifiers &= SHIFT;
    }
  }
  return mapped;
}

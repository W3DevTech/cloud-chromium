// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The chrome://cloud-chrome-status page. It renders the checklist the browser
// computes for the window it is open in; it never derives or supplies status
// itself, and it talks only to its Mojo handler (no network).

import {CheckState, PageHandlerFactory, PageHandlerRemote} from './cloud_chrome_status.mojom-webui.js';
import type {StatusCheck} from './cloud_chrome_status.mojom-webui.js';

const handler = new PageHandlerRemote();
PageHandlerFactory.getRemote().createPageHandler(
    handler.$.bindNewPipeAndPassReceiver());

const list = document.querySelector<HTMLUListElement>('#checks')!;
const refresh = document.querySelector<HTMLButtonElement>('#refresh')!;
const summary = document.querySelector<HTMLParagraphElement>('#summary')!;

function stateClass(state: CheckState): string {
  switch (state) {
    case CheckState.kPass:
      return 'pass';
    case CheckState.kFail:
      return 'fail';
    default:
      return 'unknown';
  }
}

function stateLabel(state: CheckState): string {
  switch (state) {
    case CheckState.kPass:
      return 'Pass';
    case CheckState.kFail:
      return 'Fail';
    default:
      return 'Unknown';
  }
}

function render(checks: StatusCheck[]): void {
  list.textContent = '';
  let pass = 0;
  let fail = 0;
  let unknown = 0;
  for (const check of checks) {
    switch (check.state) {
      case CheckState.kPass:
        pass++;
        break;
      case CheckState.kFail:
        fail++;
        break;
      default:
        unknown++;
        break;
    }
    const item = document.createElement('li');
    item.className = `check ${stateClass(check.state)}`;
    item.dataset['label'] = check.label;
    item.dataset['state'] = stateClass(check.state);
    item.dataset['detail'] = check.detail;
    item.dataset['reason'] = check.reason;

    const row = document.createElement('div');
    row.className = 'row';
    const badge = document.createElement('span');
    badge.className = 'badge';
    badge.textContent = stateLabel(check.state);
    const label = document.createElement('span');
    label.className = 'label';
    label.textContent = check.label;
    const detail = document.createElement('span');
    detail.className = 'detail';
    detail.textContent = check.detail;
    row.append(badge, label, detail);

    const reason = document.createElement('p');
    reason.className = 'reason';
    reason.textContent = check.reason;

    item.append(row, reason);
    list.append(item);
  }
  const parts: string[] = [];
  if (pass > 0) {
    parts.push(`${pass} pass`);
  }
  if (fail > 0) {
    parts.push(`${fail} fail`);
  }
  if (unknown > 0) {
    parts.push(`${unknown} unknown`);
  }
  summary.textContent = parts.length ? parts.join(', ') : 'No checks';
  // Browser tests and assistive technology wait for this to see the rendered
  // checklist instead of probing loading state.
  document.body.dataset['ready'] = 'true';
}

async function load(): Promise<void> {
  refresh.disabled = true;
  document.body.dataset['ready'] = 'false';
  // Your own computers are asked first, which can take a few seconds.
  summary.textContent = 'Checking\u2026';
  try {
    const {snapshot} = await handler.getStatus();
    render(snapshot.checks);
  } finally {
    refresh.disabled = false;
  }
}

refresh.addEventListener('click', () => void load());
void load();

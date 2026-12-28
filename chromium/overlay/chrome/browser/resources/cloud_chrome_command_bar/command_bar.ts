// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The command bar page. It renders what the browser process sends and echoes
// ids back; it never chooses a Space, tab, window or URL. Every action goes
// through `execute(showId, itemId)` and is re-validated by the browser.

import {getFaviconForPageURL} from 'chrome://resources/js/icon.js';

import type {ExecuteResult, Item} from './cloud_chrome_command_bar.mojom-webui.js';
import {ErrorCode, ItemKind, Location, Mode, PageCallbackRouter, PageHandlerFactory, PageHandlerRemote, Scope} from './cloud_chrome_command_bar.mojom-webui.js';
import type {DomainRule} from './row_model.js';
import {routeFor, ruleDomain, matchesOpenUrl, BarState, countAnnouncement, currentMoveState, defaultSelection, listKeyAction, ModeTracker, moveAnnouncement, moveSelection, selectionAfterSnapshot, ScopeToggle} from './row_model.js';

const state = new BarState();
const scopeToggle = new ScopeToggle();
const modeTracker = new ModeTracker();
const handler = new PageHandlerRemote();
const callbackRouter = new PageCallbackRouter();
PageHandlerFactory.getRemote().createPageHandler(
    callbackRouter.$.bindNewPipeAndPassRemote(),
    handler.$.bindNewPipeAndPassReceiver());

const input = document.querySelector<HTMLInputElement>('#query')!;
const allSpaces = document.querySelector<HTMLInputElement>('#all-spaces')!;
const scopeLabel = document.querySelector<HTMLLabelElement>('.scope')!;
const list = document.querySelector<HTMLUListElement>('#results')!;
const emptyMessage = document.querySelector<HTMLParagraphElement>('#empty')!;
const liveRegion = document.querySelector<HTMLParagraphElement>('#status')!;

let items: Item[] = [];
const options = document.querySelector<HTMLElement>('#options')!;
const fresh = document.querySelector<HTMLButtonElement>('#fresh')!;
function preference(id: string) {
  const box = document.querySelector<HTMLInputElement>('#' + id)!;
  const key = 'bar.' + id;
  try {
    box.checked = localStorage.getItem(key) === '1';
  } catch {
    // Storage can be disabled. Keep this window usable.
  }
  box.addEventListener('change', () => {
    try {
      localStorage.setItem(key, box.checked ? '1' : '0');
    } catch {
      // The preference still applies for this show.
    }
    document.body.classList.toggle('compact', compact.checked);
    activateWhenSettled = false;
    input.focus();
    sendQuery();
  });
  return box;
}
const compact = preference('compact');
const pins = preference('pins');
const profile = preference('profile');
const reuse = preference('reuse');
document.body.classList.toggle('compact', compact.checked);

const editor = document.querySelector<HTMLDialogElement>('#routes')!;
const domain = document.querySelector<HTMLInputElement>('#domain')!;
const children = document.querySelector<HTMLInputElement>('#children')!;
const destination = document.querySelector<HTMLSelectElement>('#destination')!;
const feedback = document.querySelector<HTMLElement>('#feedback')!;
const routeList = document.querySelector<HTMLElement>('#rules')!;
const preview = document.querySelector<HTMLElement>('#preview')!;
const editRoutes = document.querySelector<HTMLButtonElement>('#edit-routes')!;
const spaces = new Map<string, string>();
let rules: DomainRule[] = [];
try {
  const saved = JSON.parse(localStorage.getItem('bar.routes') || '[]');
  if (Array.isArray(saved)) {
    rules = saved.filter(r => r && typeof r.host === 'string' &&
        ruleDomain(r.host) === r.host && typeof r.key === 'string' &&
        typeof r.enabled === 'boolean' && typeof r.children === 'boolean');
  }
} catch {
  // A disabled or corrupt store leaves the editor usable.
}

function showRules() {
  routeList.replaceChildren();
  rules.forEach((rule, index) => {
    const row = document.createElement('li');
    const label = document.createElement('span');
    label.textContent = rule.host + (rule.children ? ' + subdomains' : '') +
        ' → ' + (spaces.get(rule.key) || 'Unavailable');
    row.append(label);
    function control(text: string, action: () => void, disabled = false) {
      const button = document.createElement('button');
      button.type = 'button';
      button.textContent = text;
      button.disabled = disabled;
      button.onclick = action;
      row.append(button);
    }
    control(rule.enabled ? 'Disable' : 'Enable', () => {
      rule.enabled = !rule.enabled;
      saveRules();
    });
    function move(to: number) {
      rules.splice(index, 1);
      rules.splice(to, 0, rule);
      saveRules();
    }
    control('Up', () => move(index - 1), index === 0);
    control('Down', () => move(index + 1), index === rules.length - 1);
    control('Edit', () => {
      domain.value = rule.host;
      children.checked = rule.children;
      destination.value = rule.key;
      editing = rule;
      domain.focus();
    });
    control('Remove', () => {
      rules.splice(index, 1);
      saveRules();
    });
    routeList.append(row);
  });
}

let editing: DomainRule|undefined;
function saveRules() {
  try {
    localStorage.setItem('bar.routes', JSON.stringify(rules));
    feedback.textContent = 'Saved';
  } catch {
    feedback.textContent = 'Storage unavailable. Changes apply until closed.';
  }
  editing = undefined;
  domain.value = '';
  showRules();
}

editRoutes.onclick = () => {
  destination.replaceChildren();
  spaces.forEach((name, key) => destination.add(new Option(name, key)));
  feedback.textContent = spaces.size ? '' : 'Open another local Space first.';
  editing = undefined;
  domain.value = '';
  showRules();
  editor.showModal();
};
document.querySelector<HTMLButtonElement>('#done')!.onclick = () => editor.close();
editor.onclose = () => {
  input.focus();
  sendQuery();
};
document.querySelector<HTMLButtonElement>('#save')!.onclick = () => {
  const host = ruleDomain(domain.value);
  if (!host || !spaces.has(destination.value)) {
    feedback.textContent = 'Enter a domain such as example.com and choose a Space.';
    return;
  }
  const rule = {host, key: destination.value, children: children.checked,
                enabled: editing?.enabled ?? true};
  if (editing) {
    rules[rules.indexOf(editing)] = rule;
  } else {
    rules.push(rule);
  }
  saveRules();
};

function freshIndex() {
  const typed = input.value.trim();
  if (/^https?:/i.test(typed)) {
    return items.findIndex(item => item.enabled &&
        !item.routeKey && item.kind === ItemKind.kSuggestionUrl && matchesOpenUrl(typed, item.url));
  }
  return items.findIndex(item => item.enabled &&
      (item.kind === ItemKind.kSuggestionUrl ||
       item.kind === ItemKind.kSuggestionSearch));
}

fresh.addEventListener('click', () => {
  const index = freshIndex();
  if (state.active && !state.queryPending && !modeTracker.move && index >= 0) {
    select(index, true);
    activate(false);
  }
});

let selected = -1;
// True while an Execute is in flight, so Enter cannot be sent twice.
let executing = false;
// Enter was pressed while the newest query had no snapshot yet. The rows on
// screen are the previous query's and the browser has already superseded their
// tokens, so the activation waits for the matching snapshot and then runs its
// top match, which is what the user saw coming.
let activateWhenSettled = false;
let announceTimer: number|undefined;
// The move state the last snapshot showed, so a change is announced once.
let lastMoveState: string|null = null;

const DEFAULT_PLACEHOLDER = input.placeholder;
const DEFAULT_LABEL = input.getAttribute('aria-label') ?? '';
const MOVE_PLACEHOLDER = 'Choose a Cloud Space';

// ---------------------------------------------------------------- Rendering

function kindLabel(item: Item): string {
  switch (item.kind) {
    case ItemKind.kOpenTab:
      return 'Switch to Tab';
    case ItemKind.kSpaceSwitch:
      return 'Switch to Space';
    case ItemKind.kSpaceNewLocal:
      return 'New Space';
    case ItemKind.kSpaceTakeover:
      return 'Take over';
    case ItemKind.kSpaceHandback:
      return 'Hand back';
    case ItemKind.kSignIn:
      return 'Sign in';
    case ItemKind.kSuggestionUrl:
      return 'Open';
    case ItemKind.kSuggestionSearch:
      return 'Search';
    case ItemKind.kCloudTab:
      return 'Open Cloud Tab';
    case ItemKind.kOtherSpaceTab:
      return 'Switch to Tab';
    case ItemKind.kSpaceMoveTab:
      return 'Move to Cloud';
    case ItemKind.kMoveDestination:
      return 'Move here';
    case ItemKind.kMoveRetry:
      return 'Retry';
    case ItemKind.kMoveCancel:
      return 'Cancel';
    case ItemKind.kMoveBack:
      return 'Back';
    case ItemKind.kRemoteTab:
      return 'Open here';
    case ItemKind.kRemoteTabMove:
      return 'Move to Cloud Space';
    case ItemKind.kStatus:
    default:
      return '';
  }
}

// The local/cloud badge for tab rows and cloud status rows. Other local rows
// (actions, suggestions) carry none.
function badgeLabel(item: Item): string {
  if (item.location === Location.kCloud) {
    return 'Cloud';
  }
  if (item.kind === ItemKind.kOtherSpaceTab) {
    // The owning Space's name, so a tab of another Space is never mistaken for
    // one of this Space.
    return item.spaceLabel;
  }
  if (item.kind === ItemKind.kRemoteTab ||
      item.kind === ItemKind.kRemoteTabMove) {
    // "Other devices": the section these rows belong to.
    return item.spaceLabel;
  }
  return item.kind === ItemKind.kOpenTab ? 'Local' : '';
}

// Progress rows show a glyph for the state, never a favicon.
function statusGlyph(moveState: string): string {
  switch (moveState) {
    case 'creating':
    case 'connecting':
    case 'opening':
    case 'retrying':
    case 'cancelling':
      return '…';
    case 'ready':
      return '✓';
    case 'cancelled':
      return '×';
    default:
      return '!';
  }
}

function glyph(item: Item): string {
  switch (item.kind) {
    case ItemKind.kSpaceSwitch:
    case ItemKind.kSpaceNewLocal:
      return '□';  // A Space.
    case ItemKind.kSpaceTakeover:
    case ItemKind.kSpaceHandback:
      return '⇄';  // Control moves between hands.
    case ItemKind.kSignIn:
      return '→';
    case ItemKind.kSuggestionSearch:
      return '⌕';
    case ItemKind.kStatus:
      return statusGlyph(item.moveState);
    case ItemKind.kSpaceMoveTab:
    case ItemKind.kMoveDestination:
      return '☁';  // A Cloud Space.
    case ItemKind.kMoveRetry:
      return '↻';
    case ItemKind.kMoveCancel:
      return '×';
    case ItemKind.kMoveBack:
      return '←';
    case ItemKind.kCloudTab:
      return '☁';
    case ItemKind.kOtherSpaceTab:
      return '▤';  // A tab of another Space; no favicon is looked up.
    case ItemKind.kRemoteTab:
      return '◫';  // A tab of another device; no favicon is looked up.
    case ItemKind.kRemoteTabMove:
      return '☁';  // Moves it to a Cloud Space.
    default:
      return '';
  }
}

function rowKey(item: Item): string {
  // Stable across a refresh of one query (tokens may be reused or rebuilt).
  const key = `${item.routeKey}|${item.kind}|${item.title}|${item.url}`;
  // Tabs of different Spaces can share a title and, with no `url`, differ only
  // by Space and address.
  return item.kind === ItemKind.kOtherSpaceTab ||
          item.kind === ItemKind.kRemoteTab ||
          item.kind === ItemKind.kRemoteTabMove ?
      `${key}|${item.spaceLabel}|${item.subtitle}` :
      key;
}

function buildRow(item: Item, index: number): HTMLLIElement {
  const row = document.createElement('li');
  row.id = `row-${index}`;
  row.className = item.kind === ItemKind.kStatus ? 'row status' : 'row';
  row.setAttribute('role', 'option');
  row.setAttribute('aria-selected', 'false');
  if (!item.enabled) {
    row.setAttribute('aria-disabled', 'true');
  }
  if (item.moveState) {
    row.dataset['moveState'] = item.moveState;
  }

  const icon = document.createElement('div');
  icon.className = 'icon';
  icon.setAttribute('aria-hidden', 'true');
  if (item.url && (item.kind === ItemKind.kOpenTab ||
                   item.kind === ItemKind.kSuggestionUrl)) {
    icon.style.backgroundImage = getFaviconForPageURL(item.url, false);
  } else {
    icon.classList.add('glyph');
    icon.textContent = glyph(item);
  }
  row.appendChild(icon);

  const text = document.createElement('div');
  text.className = 'text';
  const title = document.createElement('div');
  title.className = 'title';
  title.textContent = item.title;
  text.appendChild(title);
  if (item.subtitle) {
    const subtitle = document.createElement('div');
    subtitle.className = 'subtitle';
    subtitle.textContent = item.subtitle;
    text.appendChild(subtitle);
  }
  if (!item.enabled && item.disabledExplanation) {
    // The reason is visible and is the row's accessible description, so a
    // disabled row says why it cannot run.
    const reason = document.createElement('div');
    reason.className = 'reason';
    reason.id = `row-${index}-reason`;
    reason.textContent = item.disabledExplanation;
    row.setAttribute('aria-describedby', reason.id);
    text.appendChild(reason);
  }
  row.appendChild(text);

  const badgeText = badgeLabel(item);
  if (badgeText) {
    const badge = document.createElement('span');
    badge.className = 'badge';
    badge.textContent = badgeText;
    row.appendChild(badge);
  }
  const label = kindLabel(item);
  if (label) {
    const kind = document.createElement('span');
    kind.className = 'kind';
    kind.textContent = label;
    row.appendChild(kind);
  }

  row.addEventListener('mousemove', () => select(index, false));
  // Activate on press, not on click. A late snapshot rebuilds every row, and a
  // click needs press and release on the same element: a rebuild in between
  // would swallow it. Pressing also keeps focus in the input.
  row.addEventListener('mousedown', e => {
    e.preventDefault();
    if (e.button !== 0) {
      return;
    }
    select(index, false);
    activate(/*waitForQuery=*/ false);
  });
  return row;
}

function render() {
  list.replaceChildren(...items.map((item, i) => buildRow(item, i)));
  emptyMessage.hidden = items.length > 0 || !state.active;
  input.setAttribute('aria-expanded', items.length > 0 ? 'true' : 'false');
  applySelection(true);
}

function applySelection(scroll: boolean) {
  Array.from(list.children).forEach((child, i) => {
    child.setAttribute('aria-selected', i === selected ? 'true' : 'false');
  });
  const row = selected >= 0 ? list.children[selected] : undefined;
  input.setAttribute('aria-activedescendant', row ? row.id : '');
  if (row && scroll) {
    row.scrollIntoView({block: 'nearest'});
  }
}

// `scroll` is false for pointer-driven selection so hovering never jitters
// the list.
function select(index: number, scroll: boolean) {
  if (index === selected) {
    return;
  }
  selected = index;
  applySelection(scroll);
}

function announce(message: string) {
  // Replace, then set on a later task, so a repeated message is re-read.
  liveRegion.textContent = '';
  window.clearTimeout(announceTimer);
  announceTimer = window.setTimeout(() => {
    liveRegion.textContent = message;
  }, 50);
}

// Entering or leaving the Move picker: the input is cleared and re-labelled so
// the typed text (which found the Move row) does not filter the picker.
function applyMode(move: boolean) {
  input.value = '';
  input.placeholder = move ? MOVE_PLACEHOLDER : DEFAULT_PLACEHOLDER;
  input.setAttribute(
      'aria-label', move ? 'Choose a Cloud Space to move this tab to' :
                           DEFAULT_LABEL);
  // All Spaces is a list scope; it means nothing while choosing a destination.
  scopeLabel.hidden = move;
  options.hidden = move;
  announce(move ? 'Choose a Cloud Space' : 'Back to results');
}

function announceCount() {
  const count = items.filter(item => item.kind !== ItemKind.kStatus).length;
  announce(countAnnouncement(count));
}

// ------------------------------------------------------------------ Actions

function sendQuery() {
  const queryId = state.nextQueryId();
  if (state.showId === null || queryId === null) {
    return;
  }
  // No scope: the browser owns it.
  fresh.disabled = true;
  handler.query(state.showId, queryId, input.value);
}

// `waitForQuery` is true for Enter: if the newest query is still in flight the
// activation is deferred to its snapshot. A pointer press names one specific
// row of the list on screen, so it never waits.
async function activate(waitForQuery: boolean) {
  if (executing || state.showId === null) {
    return;
  }
  if (waitForQuery && state.queryPending) {
    activateWhenSettled = true;
    return;
  }
  if (selected < 0) {
    return;
  }
  const item = items[selected];
  if (!item) {
    return;
  }
  if (!item.enabled) {
    // Nothing is sent for a disabled row; its reason is read out instead.
    announce(item.disabledExplanation || 'This action is not available');
    return;
  }
  executing = true;
  try {
    const {result} = await handler.execute(state.showId, item.id);
    reportResult(result);
  } finally {
    executing = false;
  }
}

function reportResult(result: ExecuteResult) {
  switch (result.error) {
    case ErrorCode.kOk:
      // The browser closes the bar.
      break;
    case ErrorCode.kRowDisabled:
      announce('This action is not available');
      break;
    case ErrorCode.kTargetGone:
      announce('That item is gone');
      break;
    case ErrorCode.kWindowGone:
    case ErrorCode.kInvalidItem:
    case ErrorCode.kBlockedUrl:
    case ErrorCode.kScopeUnavailable:
    default:
      announce('That action could not be completed');
      break;
  }
}

// ----------------------------------------------------------------- Keyboard

input.addEventListener('input', () => {
  // Anything typed after Enter changes what Enter was for: drop it rather
  // than run a row for text the user has since edited.
  activateWhenSettled = false;
  sendQuery();
});

// ------------------------------------------------------------ All Spaces

function showToggle() {
  allSpaces.checked = scopeToggle.on;
  // Disabled while a request is in flight (one at a time) and while there is
  // no show. The browser decides; the control only reflects its answer.
  allSpaces.disabled = !state.active || scopeToggle.pending;
}

async function requestScope(wanted: boolean) {
  const showId = state.showId;
  if (showId === null || !scopeToggle.request(wanted, state.active)) {
    showToggle();
    return;
  }
  showToggle();
  let accepted = false;
  try {
    const {error} = await handler.setScope(
        showId, wanted ? Scope.kAllSpaces : Scope.kCurrentSpace);
    accepted = error === ErrorCode.kOk;
  } finally {
    if (state.showId === showId) {
      scopeToggle.resolve(accepted);
      showToggle();
      input.focus();
      if (accepted) {
        announce(
            scopeToggle.on ? 'Including tabs from all Spaces' :
                             'Showing this Space only');
      } else {
        announce('All Spaces is not available');
      }
    }
  }
}

allSpaces.addEventListener('change', () => {
  // The checkbox already flipped; revert it until the browser answers.
  const wanted = allSpaces.checked;
  allSpaces.checked = scopeToggle.on;
  requestScope(wanted);
});

document.addEventListener('keydown', (e: KeyboardEvent) => {
  if (editor.open) {
    return;
  }
  if (!state.active) {
    return;
  }
  // Control+Alt+A flips All Spaces from the keyboard. It types no character on
  // any platform, unlike Option/Alt+letter on macOS.
  if (e.ctrlKey && e.altKey && !e.metaKey && !e.shiftKey && e.code === 'KeyA') {
    if (!allSpaces.disabled) {
      requestScope(!scopeToggle.on);
    }
    e.preventDefault();
    return;
  }
  if (e.target instanceof Node && options.contains(e.target) &&
      e.key !== 'Escape') {
    return;
  }
  switch (listKeyAction(e)) {
    case 'next':
      select(moveSelection(selected, items.length, 1), true);
      break;
    case 'previous':
      select(moveSelection(selected, items.length, -1), true);
      break;
    case 'activate':
      activate(/*waitForQuery=*/ true);
      break;
    case 'close':
      // The browser also closes on Esc before the page sees it; this covers
      // the paths where it does not.
      handler.close();
      break;
    default:
      // Not ours: composition keys, chords and caret movement (Home, End)
      // stay with the input method, the field and the browser.
      return;
  }
  e.preventDefault();
});

// ------------------------------------------------------- Browser -> page

callbackRouter.showStarted.addListener((showId: bigint) => {
  state.startShow(showId);
  activateWhenSettled = false;
  // Every show starts at the current Space only, whatever the DOM held before.
  scopeToggle.reset();
  modeTracker.reset();
  lastMoveState = null;
  input.placeholder = DEFAULT_PLACEHOLDER;
  input.setAttribute('aria-label', DEFAULT_LABEL);
  scopeLabel.hidden = false;
  showToggle();
  items = [];
  selected = -1;
  input.value = '';
  input.disabled = false;
  render();
  input.focus();
  // The first snapshot: an empty query lists open tabs and actions.
  sendQuery();
});

callbackRouter.itemsChanged.addListener(
    (showId: bigint, queryId: bigint, rows: Item[], mode: Mode) => {
      // Stale snapshots (another show, or an older query) are dropped.
      if (!state.accepts(showId, queryId)) {
        return;
      }
      // A new query starts at its top match and is announced. Only a late
      // refresh of the query already on screen (suggestions arriving, a scope
      // change) keeps the user's place.
      const isNewQuery = state.markRendered(queryId);
      const modeChanged = modeTracker.update(mode === Mode.kMoveToCloud);
      if (modeChanged) {
        applyMode(modeTracker.move);
        // A different list: do not keep the place in the previous one.
        selected = -1;
        items = [];
      }
      const previousKey = selected >= 0 && items[selected] ?
          rowKey(items[selected]!) :
          null;
      items = rows;
      options.hidden = modeTracker.move;
      preview.hidden = true;
      if (!input.value && !modeTracker.move) {
        spaces.clear();
        for (const row of rows) {
          if (row.routeKey && row.kind === ItemKind.kSpaceSwitch) {
            spaces.set(row.routeKey, row.title);
          }
        }
      }
      if (!modeTracker.move) {
        if (profile.checked) {
          items = items.filter(item => item.kind !== ItemKind.kOtherSpaceTab ||
              item.sameProfile);
        }
        // Only reorder browser-issued tokens. Never manufacture a destination.
        const text = input.value.trim();
        const route = routeFor(input.value, rules);
        items = items.filter(item => item.kind !== ItemKind.kSuggestionUrl ||
            !item.routeKey || item.routeKey === route?.key);
        if (route) {
          const match = items.find(item => item.kind === ItemKind.kSuggestionUrl &&
              item.routeKey === route.key);
          preview.hidden = false;
          preview.textContent = match ? 'Suggested by ' + route.host + ' · ' +
              match.title + ' using its profile' :
              'Destination unavailable for ' + route.host + '. Choose another result explicitly.';
        }
        const priority = (item: Item) => {
          if (item.routeKey && item.kind === ItemKind.kSuggestionUrl) {
            return -1;
          }
          if (!text) {
            return pins.checked && item.pinned ? 0 : 1;
          }
          if (!reuse.checked && item.enabled &&
              item.kind === ItemKind.kSuggestionUrl &&
              matchesOpenUrl(text, item.url)) {
            return 0;
          }
          if (reuse.checked && item.enabled && item.reusable &&
              matchesOpenUrl(text, item.subtitle)) {
            return 0;
          }
          return 1;
        };
        items = items.slice().sort((a, b) => priority(a) - priority(b));
      }
      fresh.disabled = modeTracker.move || freshIndex() < 0;
      const fallback = defaultSelection(
          items.map(item => ({informational: item.kind === ItemKind.kStatus})));
      selected = selectionAfterSnapshot(
          isNewQuery, previousKey, items.map(rowKey), fallback);
      if (!preview.hidden && (isNewQuery || !previousKey ||
          !items.some(item => rowKey(item) === previousKey))) {
        // Never send an address to a different profile by pressing Enter
        // while typing. The user must choose the destination explicitly.
        selected = -1;
        activateWhenSettled = false;
      }
      render();
      // A move's state changes are announced with their explanation (for
      // example that the tab stayed open), once per change.
      const moveState = currentMoveState(items);
      const message = moveAnnouncement(lastMoveState, items);
      lastMoveState = moveState;
      if (message !== null) {
        announce(message);
      } else if (!modeTracker.move && !modeChanged && isNewQuery) {
        // Includes "No matches": an empty list is announced, not left silent.
        announceCount();
      }
      // Enter pressed while this query was in flight: run its top match now,
      // against the tokens of the snapshot just rendered. Never across a mode
      // change (the list is a different one from what Enter was pressed on).
      const runDeferredEnter = activateWhenSettled;
      activateWhenSettled = false;
      if (runDeferredEnter && !modeChanged) {
        activate(/*waitForQuery=*/ false);
      }
    });

callbackRouter.reset.addListener(() => {
  // Drop everything: rows, input, selection and the show itself.
  state.reset();
  activateWhenSettled = false;
  scopeToggle.reset();
  modeTracker.reset();
  lastMoveState = null;
  input.placeholder = DEFAULT_PLACEHOLDER;
  input.setAttribute('aria-label', DEFAULT_LABEL);
  scopeLabel.hidden = false;
  showToggle();
  items = [];
  selected = -1;
  executing = false;
  input.value = '';
  input.disabled = true;
  window.clearTimeout(announceTimer);
  liveRegion.textContent = '';
  render();
});

// The bar's bubble is created hidden and stays hidden until the page asks to be
// shown, so that a page that never loads never shows an empty box. Everything
// above has run: the page is blank and inert until the browser announces the
// show.
handler.showUI();

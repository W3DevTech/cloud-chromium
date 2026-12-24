// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The chrome://cloud-chrome-onboarding page. Every action happens at a named
// button press; Skip and the step rail apply nothing. It talks only to its
// Mojo handler (no network).

import {BrowserProxy} from './browser_proxy.js';
import {AnalyticsState, DefaultBrowserState, ImportResult, Platform, SpaceResultCode, SpaceTemplate, SyncChoice} from './cloud_chrome_onboarding.mojom-webui.js';
import type {AccountState, ImportSource, OnboardingState} from './cloud_chrome_onboarding.mojom-webui.js';
import {button, el, renderPreview} from './preview.js';
import {DEFAULT_CHOSEN, EXAMPLE_SPACES, SPACES} from './spaces_data.js';
import type {SpaceInfo} from './spaces_data.js';

type StepId =
    'import'|'spaces'|'accounts'|'switch'|'cloud'|'sync'|'ready';

interface Step {
  id: StepId;
  short: string;
  title: string;
}

const ALL_STEPS: Step[] = [
  {id: 'import', short: 'Import', title: 'Bring your things over'},
  {id: 'spaces', short: 'Spaces', title: 'Give each part of life a Space'},
  {
    id: 'accounts',
    short: 'Accounts',
    title: 'Which account does each Space use?',
  },
  {id: 'switch', short: 'Switch', title: 'Try switching'},
  {id: 'cloud', short: 'Cloud', title: 'Move a tab to the cloud'},
  {id: 'sync', short: 'Sync', title: 'Keep devices in step'},
  {id: 'ready', short: 'Ready', title: 'You\'re ready'},
];

const SPACE_STEPS: StepId[] = ['spaces', 'accounts', 'switch'];

const proxy = BrowserProxy.getInstance();
const handler = proxy.handler;

const $ = (id: string) => document.getElementById(id)!;

let state: OnboardingState;
let stepIndex = 0;
let shownStep: StepId|null = null;

// Step 1.
let chosenSource: number|'fresh'|null = null;
let makeDefault = false;
let importing: number|null = null;
let settingDefault = false;
let defaultRefused = false;
let importFailed = false;

// Steps 2 and 3.
const chosen = new Set<SpaceTemplate>(DEFAULT_CHOSEN);
const ownSignIns = new Set<SpaceTemplate>();
const created = new Map<SpaceTemplate, boolean>();
let failed: SpaceTemplate[] = [];
let creating = false;

// The preview.
let previewCurrent: SpaceTemplate|null = null;
let previewSwitched = false;
let previewOverview = false;
let move: 'no'|'moving'|'moved' = 'no';
let moveTimer = 0;

let cloudMessage = '';
let message = '';

function steps(): Step[] {
  return state.spacesAvailable ?
      ALL_STEPS :
      ALL_STEPS.filter(s => !SPACE_STEPS.includes(s.id));
}

function currentStep(): Step {
  return steps()[stepIndex]!;
}

function goTo(index: number) {
  if (creating) {
    return;
  }
  const to = Math.max(0, Math.min(steps().length - 1, index));
  if (to === stepIndex) {
    return;
  }
  stepIndex = to;
  message = '';
  showStep();
  if (move === 'moving') {
    clearTimeout(moveTimer);
    move = 'no';
  }
  render();
}

// The switching step starts with every Space in view, to pick one from.
function showStep() {
  const step = currentStep().id;
  previewOverview = step === 'switch';
  // Kept in the address, so a reload or a restart comes back to this step.
  history.replaceState(null, '', stepIndex ? `#${step}` : location.pathname);
}

function next() {
  goTo(stepIndex + 1);
}

// The chosen and already created Spaces, in the fixed order.
function selected(): SpaceInfo[] {
  return SPACES.filter(s => chosen.has(s.id) || created.has(s.id));
}

// The Space whose sign-ins are the main ones.
function mainSpace(): SpaceInfo|undefined {
  return selected().find(s => created.get(s.id) !== true);
}

function pendingSpaces(): SpaceInfo[] {
  return selected().filter(s => !created.has(s.id));
}

function usesOwnSignIns(space: SpaceInfo): boolean {
  const locked = created.get(space.id);
  if (locked !== undefined) {
    return locked;
  }
  return space !== mainSpace() && ownSignIns.has(space.id);
}

function isMac(): boolean {
  return state.platform === Platform.kMac;
}

function sourceById(id: number): ImportSource|undefined {
  return state.sources.find(s => s.id === id);
}

function selectedSource(): ImportSource|undefined {
  return typeof chosenSource === 'number' ? sourceById(chosenSource) :
                                            undefined;
}

// Actions.

async function runImportStep() {
  if (makeDefault) {
    settingDefault = true;
    render();
    const {state: result} = await handler.setDefaultBrowser();
    settingDefault = false;
    makeDefault = false;
    state.defaultBrowser = result;
    if (result !== DefaultBrowserState.kDefault) {
      defaultRefused = true;
    }
  }
  const source = selectedSource();
  if (source && !source.imported) {
    importing = source.id;
    message = `Importing from ${
        source.isBookmarksFile ? 'a bookmarks file' : source.name}…`;
    render();
    handler.startImport(source.id);
    return;
  }
  finishImportStep();
}

function finishImportStep() {
  if (currentStep().id !== 'import') {
    return;
  }
  if (defaultRefused) {
    // Asked for and not done: say so before moving on.
    defaultRefused = false;
    message = 'Cloud Chromium was not made your default browser. You can do ' +
        'this later in Settings, Default browser.';
    render();
    return;
  }
  next();
}

function onImportFinished(id: number, result: ImportResult) {
  const source = sourceById(id);
  if (importing !== id || !source) {
    return;
  }
  importing = null;
  message = '';
  if (result === ImportResult.kSucceeded) {
    source.imported = true;
    chosenSource = null;
    if (currentStep().id === 'import') {
      finishImportStep();
      return;
    }
  } else if (result === ImportResult.kFailed) {
    importFailed = true;
    chosenSource = null;
    message = source.name.includes('Safari') ?
        'Could not read Safari\'s data. Export your bookmarks from Safari, ' +
            'then choose Bookmarks file.' :
        `Could not import from ${
            source.isBookmarksFile ? 'that file' : source.name}. You can try ` +
            'again, or continue without it.';
  }
  render();
}

async function createSpaces() {
  const pending = pendingSpaces();
  // "Try again" sends only what failed.
  const retry = pending.filter(s => failed.includes(s.id));
  const sending = retry.length ? retry : pending;
  if (creating || !sending.length) {
    return;
  }
  const requests = sending.map(
      s => ({templateId: s.id, ownSignIns: usesOwnSignIns(s)}));
  creating = true;
  message = 'Creating your Spaces…';
  render();
  const {results} = await handler.createSpaces(requests);
  const busy = results.some(r => r.code === SpaceResultCode.kBusy);
  if (busy ||
      results.some(r => r.code === SpaceResultCode.kAlreadyCreated)) {
    // Made from another tab, or before a reload: show what is really there.
    await refresh();
  }
  creating = false;
  failed = [];
  for (const result of results) {
    if (result.code === SpaceResultCode.kCreated ||
        created.has(result.templateId)) {
      const request = requests.find(r => r.templateId === result.templateId);
      if (request && !created.has(request.templateId)) {
        created.set(request.templateId, request.ownSignIns);
      }
      // Chosen and done: closing the Space later does not choose it again.
      chosen.delete(result.templateId);
    } else {
      failed.push(result.templateId);
    }
  }
  if (failed.length) {
    const names = SPACES.filter(s => failed.includes(s.id)).map(s => s.name);
    message = busy ?
        'Your Spaces are still being created. Try again in a moment.' :
        `Could not create: ${names.join(', ')}.`;
    render();
    return;
  }
  message = '';
  next();
}

async function setCloudBrowsing(enabled: boolean) {
  const {enabledNow} = await handler.setCloudBrowsingEnabled(enabled);
  state.cloudBrowsingEnabled = enabledNow;
  cloudMessage = enabledNow ?
      'On now. To use it, right-click a tab and choose Move tab to Cloud.' :
      (enabled ? 'Cloud browsing could not be turned on.' : '');
  render();
}

async function setSyncChoice(choice: SyncChoice, enabled: boolean) {
  const {account} = await handler.setSyncChoice(choice, enabled);
  onAccountChanged(account);
}

function onAccountChanged(account: AccountState) {
  if (!state) {
    return;
  }
  state.account = account;
  render();
}

async function setAnalytics(enabled: boolean) {
  const {state: result} = await handler.setAnalyticsEnabled(enabled);
  state.analytics = result;
  render();
}

// Step contents.

function lead(text: string): HTMLElement {
  return el('p', 'lead', text);
}

function fine(text: string): HTMLElement {
  return el('p', 'fine', text);
}

function choice(
    key: string, title: string, hint: string, on: boolean,
    onClick: () => void): HTMLButtonElement {
  const element = button(key, 'choice', '', onClick);
  element.setAttribute('aria-pressed', String(on));
  const text = el('span');
  text.append(el('span', 'title', title), el('span', 'hint', hint));
  const mark = el('span', 'mark', on ? '✓' : '');
  mark.setAttribute('aria-hidden', 'true');
  element.append(text, mark);
  return element;
}

function tile(
    key: string, letter: string, color: string, label: string, detail: string,
    on: boolean, onClick: () => void): HTMLButtonElement {
  const element = button(key, 'tile', '', onClick);
  element.setAttribute('aria-pressed', String(on));
  const icon = el('span', 'letter', letter);
  icon.style.background = color;
  icon.setAttribute('aria-hidden', 'true');
  element.append(icon, el('span', '', label));
  if (detail) {
    element.appendChild(el('small', '', detail));
  }
  return element;
}

function sourceName(source: ImportSource): string {
  return source.isBookmarksFile ? 'Bookmarks file' : source.name;
}

function sourceContents(source: ImportSource): string {
  const items = [];
  if (source.bookmarks) {
    items.push('bookmarks');
  }
  if (source.history) {
    items.push('history');
  }
  if (source.passwords) {
    items.push('saved passwords');
  }
  if (source.formData) {
    items.push('form data');
  }
  const text = items.join(', ');
  return text.charAt(0).toUpperCase() + text.slice(1);
}

function sourceColor(source: ImportSource): string {
  if (source.isBookmarksFile) {
    return '#3c4761';
  }
  return source.name.includes('Firefox') ? '#b4530a' : '#2f5bd3';
}

function importStep(): HTMLElement[] {
  const tiles = el('div', 'tiles');
  const busy = importing !== null || settingDefault;
  for (const source of state.sources) {
    const label = sourceName(source);
    const element = tile(
        source.isBookmarksFile ? 'source-file' : `source-${source.id}`,
        label.charAt(0).toUpperCase(), sourceColor(source), label,
        source.imported ? 'Imported' : sourceContents(source),
        chosenSource === source.id, () => {
          chosenSource = chosenSource === source.id ? null : source.id;
          importFailed = false;
          message = '';
          render();
        });
    element.disabled = busy || source.imported;
    tiles.appendChild(element);
  }
  const fresh = tile(
      'source-fresh', '+', '#141a2a', 'Start fresh', '',
      chosenSource === 'fresh', () => {
        chosenSource = chosenSource === 'fresh' ? null : 'fresh';
        importFailed = false;
        message = '';
        render();
      });
  fresh.disabled = busy;
  tiles.appendChild(fresh);

  const nodes = [
    lead('Start with what you already have. Your old browser stays as it is.'),
    tiles,
  ];
  if (state.sources.some(s => s.isBookmarksFile)) {
    nodes.push(fine(
        'Coming from Chrome or Arc? Export your bookmarks there, then choose ' +
        'Bookmarks file.'));
  }
  if (state.defaultBrowser === DefaultBrowserState.kNotDefault) {
    const toggle = choice(
        'make-default', 'Make this my default browser',
        'Off unless you choose it', makeDefault, () => {
          makeDefault = !makeDefault;
          render();
        });
    toggle.disabled = busy;
    nodes.push(toggle);
  } else if (state.defaultBrowser === DefaultBrowserState.kDefault) {
    nodes.push(el('div', 'panel', 'Cloud Chromium is your default browser'));
  }
  return nodes;
}

function spacesStep(): HTMLElement[] {
  const list = el('div', 'stack');
  for (const space of SPACES) {
    const locked = created.has(space.id);
    const element = choice(
        `space-${space.key}`, space.name, locked ? 'Created' : space.hint,
        locked || chosen.has(space.id), () => {
          if (!chosen.delete(space.id)) {
            chosen.add(space.id);
          }
          render();
        });
    element.disabled = locked;
    list.appendChild(element);
  }
  return [
    lead(
        'A Space is its own window of tabs and pinned sites. Pick the ones ' +
        'you want; switching takes one click.'),
    list,
  ];
}

function accountsStep(): HTMLElement[] {
  const list = el('div', 'stack');
  const main = mainSpace();
  for (const space of selected()) {
    const row = el('div', 'row');
    row.appendChild(el('span', 'title', space.name));
    if (created.has(space.id)) {
      row.appendChild(el(
          'span', 'fine',
          usesOwnSignIns(space) ? 'Created. Its own sign-ins' :
                                  'Created. Shares sign-ins'));
    } else if (space === main) {
      row.appendChild(el('span', 'fine', 'Your main sign-ins'));
    } else {
      const own = usesOwnSignIns(space);
      const mode = button(
          `own-${space.key}`, 'mode',
          own ? 'Its own sign-ins' : `Same as ${main!.name}`, () => {
            if (!ownSignIns.delete(space.id)) {
              ownSignIns.add(space.id);
            }
            render();
          });
      mode.setAttribute('aria-pressed', String(own));
      mode.setAttribute(
          'aria-label', `${space.name}: ${mode.textContent}`);
      mode.disabled = creating;
      row.appendChild(mode);
    }
    list.appendChild(row);
  }
  const nodes = [
    lead(
        'Spaces can share your sign-ins, or keep their own. Separate means a ' +
        'second account on the same site, side by side.'),
    list,
  ];
  if (!selected().length) {
    nodes.push(el(
        'p', 'note', 'No Spaces chosen. Go back to Spaces to choose some.'));
  }
  nodes.push(
      fine(
          'Behind the scenes, separate sign-ins means a separate browser ' +
          'profile: its own cookies, history and extensions.'),
      fine(
          'Your Spaces and their tabs reopen each time you start Cloud ' +
          'Chromium, unless you already chose something else in Settings, On ' +
          'startup. You can change it there.'));
  return nodes;
}

function switchStep(): HTMLElement[] {
  const status = el('div', 'panel');
  status.setAttribute('role', 'status');
  if (previewSwitched) {
    const model = previewModel();
    const owner = model.ownSignIns.has(model.current) ? model.current :
                                                        model.spaces[0]!;
    status.textContent = `In the preview you are in ${model.current.name}. ` +
        `Signed in as ${owner.who}. Its tabs and pinned sites came with it.`;
  } else {
    status.textContent = 'Pick a different Space in the preview.';
  }
  const toggle = button(
      'toggle-overview', 'outline',
      previewOverview ? 'Back to the window' : 'Show all Spaces', () => {
        previewOverview = !previewOverview;
        render();
      });
  return [
    lead(
        `Click a Space in the preview. In the browser, hold ${
            isMac() ? '⌥' : 'Alt'} and tap S, or use the Spaces button at ` +
        'the top right.'),
    status,
    fine(
        'You can also drag a tab onto a Space to send it there, and drag ' +
        'Spaces to reorder them.'),
    toggle,
  ];
}

function cloudStep(): HTMLElement[] {
  const nodes = [lead(
      'The page runs on a cloud computer and you keep using it here, in the ' +
      'same tab. No sign-in needed.')];
  if (move === 'no') {
    const start = button('try-move', 'solid', 'Try it in the preview', () => {
      move = 'moving';
      render();
      moveTimer = setTimeout(() => {
        move = 'moved';
        render();
      }, 1800);
    });
    start.style.background = previewModel().current.strong;
    nodes.push(start);
  } else if (move === 'moving') {
    const moving = el('div', 'moving');
    moving.setAttribute('role', 'status');
    const ring = el('span', 'ring spin');
    ring.setAttribute('aria-hidden', 'true');
    moving.append(
        ring,
        el('span', '', 'Starting the cloud in the preview.'));
    nodes.push(moving);
  } else {
    const done = el(
        'div', 'success',
        'In the preview, this tab now runs in the cloud. Note the Cloud ' +
            'label by the address.');
    done.setAttribute('role', 'status');
    nodes.push(
        done,
        button(
            'bring-back', 'outline',
            `Bring back to this ${isMac() ? 'Mac' : 'computer'}`, () => {
              move = 'no';
              render();
            }));
  }
  nodes.push(choice(
      'cloud-toggle', 'Turn on Cloud browsing',
      'Off unless you choose it. You can change it in Settings, Labs.',
      state.cloudBrowsingEnabled,
      () => void setCloudBrowsing(!state.cloudBrowsingEnabled)));
  if (cloudMessage) {
    const note = el('p', 'note', cloudMessage);
    note.setAttribute('role', 'status');
    nodes.push(note);
  }
  nodes.push(fine(
      'Early access: a new browser has to be approved before its first cloud ' +
      'tab. Text you have typed on the page does not move with it.'));
  return nodes;
}

function syncStep(): HTMLElement[] {
  const account = state.account;
  const nodes = [
    lead(
        'Optional. Sign in to see your open tabs on your other devices. ' +
        'Choose anything more yourself.'),
  ];
  if (!account.signedIn) {
    nodes.push(el(
        'p', 'note',
        'Signing in shares your open tabs, and the names and pictures of ' +
            'your profiles, with your other devices.'));
  }
  const signIn = button(
      'sign-in', 'outline sign-in',
      account.signedIn ? 'Signed in' :
          account.inProgress ? 'Finish signing in in the other window' :
                               'Sign in',
      () => handler.signIn());
  signIn.disabled =
      !account.available || account.signedIn || account.inProgress;
  nodes.push(signIn);
  if (account.inProgress && !account.signedIn) {
    nodes.push(button(
        'cancel-sign-in', 'outline', 'Cancel', () => handler.cancelSignIn()));
  }
  if (!account.available) {
    nodes.push(fine('Sign-in is not available here.'));
  }
  if (account.error) {
    const error = el('p', 'note error', account.error);
    error.setAttribute('role', 'alert');
    nodes.push(error);
  }
  if (account.signedIn) {
    if (account.email) {
      nodes.push(fine(`Signed in as ${account.email}`));
    }
    const list = el('div', 'stack');
    const rows: Array<[string, SyncChoice, string, string, boolean]> = [
      [
        'sync-tabs', SyncChoice.kOpenTabs, 'Open tabs',
        'On when you sign in', account.openTabs,
      ],
      [
        'sync-bookmarks', SyncChoice.kBookmarksAndHistory,
        'Bookmarks and history', 'Off until you turn it on',
        account.bookmarksAndHistory,
      ],
      [
        'sync-passwords', SyncChoice.kPasswords, 'Passwords',
        'Off until you turn it on', account.passwords,
      ],
    ];
    for (const [key, id, title, hint, on] of rows) {
      const row = choice(
          key, title, hint, on, () => void setSyncChoice(id, !on));
      row.disabled = !account.syncReady;
      list.appendChild(row);
    }
    nodes.push(list);
    if (!account.syncReady) {
      nodes.push(fine('Getting sync ready'));
    }
  }
  return nodes;
}

function readyStep(): HTMLElement[] {
  const shortcuts = el('div', 'shortcuts');
  const rows: Array<[string, string]> = [
    [isMac() ? '⌘ T' : 'Ctrl+T', 'Command bar: tabs and Spaces'],
  ];
  if (state.spacesAvailable) {
    rows.push([isMac() ? '⌥ S' : 'Alt+S', 'Switch Space']);
  }
  rows.push(
      [isMac() ? '⌘ ⇧ L' : 'Ctrl+Shift+L', 'Hide or show the sidebar'],
      [isMac() ? '⌘ L' : 'Ctrl+L', 'Address bar']);
  for (const [keys, what] of rows) {
    const row = el('div');
    row.append(el('kbd', '', keys), el('span', '', what));
    shortcuts.appendChild(row);
  }
  const nodes = [
    lead(`${rows.length === 4 ? 'Four' : 'Three'} shortcuts cover most of it.`),
    shortcuts,
  ];
  if (state.spacesAvailable) {
    const missing = pendingSpaces().map(s => s.name).join(', ');
    if (!created.size) {
      nodes.push(el(
          'p', 'note',
          'No Spaces were created. You can make them from the Spaces button.'));
    } else if (missing) {
      nodes.push(el(
          'p', 'note',
          `Not created: ${missing}. Go back to Accounts to create them.`));
    }
  }
  nodes.push(fine(
      'Developers: a script or agent can work in a cloud Space through our ' +
      'SDK and CLI, and you can take over at any time.'));
  if (state.analytics !== AnalyticsState.kUnavailable) {
    const card = el('div', 'panel');
    const question = el('p', 'fine');
    question.append(
        el('strong', '', 'Share anonymous usage statistics?'),
        ' Feature counts and error codes. Never addresses, titles, searches ' +
            'or Space names.');
    const pair = el('div', 'pair');
    const options: Array<[string, string, boolean, AnalyticsState]> = [
      ['stats-share', 'Share statistics', true, AnalyticsState.kSharing],
      ['stats-no', 'No thanks', false, AnalyticsState.kNotSharing],
    ];
    for (const [key, label, value, answer] of options) {
      const option =
          button(key, 'option', label, () => void setAnalytics(value));
      option.setAttribute('aria-pressed', String(state.analytics === answer));
      pair.appendChild(option);
    }
    card.append(question, pair);
    nodes.push(card);
  }
  return nodes;
}

const STEP_CONTENT: Record<StepId, () => HTMLElement[]> = {
  import: importStep,
  spaces: spacesStep,
  accounts: accountsStep,
  switch: switchStep,
  cloud: cloudStep,
  sync: syncStep,
  ready: readyStep,
};

// The footer.

function primary(): {label: string, disabled: boolean, run: () => void} {
  switch (currentStep().id) {
    case 'import': {
      if (importing !== null || settingDefault) {
        return {
          label: settingDefault ? 'Setting default…' : 'Importing…',
          disabled: true,
          run: () => {},
        };
      }
      const source = selectedSource();
      const label = source && !source.imported ?
          `Import from ${source.isBookmarksFile ? 'file' : source.name}` :
          'Continue';
      return {
        label: importFailed ? 'Continue' : label,
        disabled: false,
        run: () => void runImportStep(),
      };
    }
    case 'spaces': {
      const count = selected().length;
      return {
        label: `Continue with ${count} ${count === 1 ? 'Space' : 'Spaces'}`,
        disabled: count === 0,
        run: next,
      };
    }
    case 'accounts': {
      const count = pendingSpaces().length;
      if (creating) {
        return {label: 'Creating…', disabled: true, run: () => {}};
      }
      if (!count) {
        return {label: 'Continue', disabled: false, run: next};
      }
      const retry = pendingSpaces().some(s => failed.includes(s.id));
      return {
        label: retry ?
            'Try again' :
            `Create ${count} ${count === 1 ? 'Space' : 'Spaces'}`,
        disabled: false,
        run: () => void createSpaces(),
      };
    }
    case 'ready':
      return {
        label: 'Start browsing',
        disabled: false,
        run: () => handler.finish(),
      };
    default:
      return {label: 'Continue', disabled: false, run: next};
  }
}

// A footer button. The next step's button takes the same place at once, so the
// second click of a double click must not press that one too.
function action(
    key: string, className: string, text: string,
    run: () => void): HTMLButtonElement {
  const element = button(key, className, text, () => {});
  element.addEventListener('click', event => {
    if (event.detail <= 1) {
      run();
    }
  });
  return element;
}

function renderActions() {
  const back = action('back', 'back', '←', () => goTo(stepIndex - 1));
  back.setAttribute('aria-label', 'Back');
  back.disabled = stepIndex === 0 || creating;
  const main = primary();
  const go = action('primary', 'primary', main.label, main.run);
  go.disabled = main.disabled;
  const nodes = [back, go];
  if (currentStep().id === 'accounts' && !creating &&
      pendingSpaces().some(s => failed.includes(s.id))) {
    nodes.push(action('continue', 'secondary', 'Continue', next));
  }
  if (currentStep().id !== 'ready') {
    const skip = action('skip', 'skip', 'Skip', next);
    skip.disabled = creating;
    nodes.push(skip);
  }
  $('actions').replaceChildren(...nodes);
}

function renderRail() {
  const list = steps();
  $('progress').textContent = `${stepIndex + 1} of ${list.length}`;
  $('rail').replaceChildren(...list.map((step, i) => {
    const item = button(
        `rail-${step.id}`, i <= stepIndex ? 'done' : '', '', () => goTo(i));
    item.setAttribute('aria-label', `Go to step: ${step.title}`);
    if (i === stepIndex) {
      item.setAttribute('aria-current', 'step');
    }
    item.disabled = creating;
    const from = steps().findIndex(s => s.id === shownStep);
    const filling = from !== -1 && i > from && i <= stepIndex;
    item.append(
        el('span', filling ? 'bar filling' : 'bar'),
        el('span', '', step.short));
    return item;
  }));
}

function previewModel() {
  const picked = selected();
  const spaces = picked.length ?
      picked :
      SPACES.filter(s => EXAMPLE_SPACES.includes(s.id));
  const current = spaces.find(s => s.id === previewCurrent) || spaces[0]!;
  const step = currentStep().id;
  return {
    spaces,
    current,
    ownSignIns: new Set(picked.filter(usesOwnSignIns)),
    overview: step === 'spaces' || step === 'accounts' || previewOverview,
    cloud: move === 'moved',
    onOpen: (space: SpaceInfo) => {
      previewCurrent = space.id;
      previewSwitched = true;
      previewOverview = false;
      move = 'no';
      clearTimeout(moveTimer);
      render();
    },
    onShowOverview: () => {
      previewOverview = true;
      render();
    },
  };
}

// A picture of the step being left, which fades out over the new one.
function leavingCopy(old: HTMLElement|null): HTMLElement[] {
  if (!old || matchMedia('(prefers-reduced-motion: reduce)').matches) {
    return [];
  }
  const copy = old.cloneNode(true) as HTMLElement;
  copy.className = 'step out';
  copy.inert = true;
  copy.style.top = `${old.offsetTop}px`;
  for (const control of copy.querySelectorAll('[data-key]')) {
    control.removeAttribute('data-key');
  }
  copy.addEventListener('animationend', () => copy.remove());
  return [copy];
}

function render() {
  const step = currentStep();
  const changed = shownStep !== step.id;
  // Which way the new step comes in from.
  if (changed) {
    const before = steps().findIndex(s => s.id === shownStep);
    document.body.dataset['direction'] =
        before > stepIndex ? 'back' : 'forward';
  }
  // Rebuilding the controls must not lose the keyboard's place.
  const focused = document.activeElement instanceof HTMLElement ?
      document.activeElement.dataset['key'] :
      undefined;

  renderRail();
  const heading = el('h1', '', step.title);
  heading.tabIndex = -1;
  const content = el('div', changed ? 'step in' : 'step');
  content.append(heading, ...STEP_CONTENT[step.id]());
  const leaving = changed && shownStep !== null ?
      leavingCopy($('step').querySelector<HTMLElement>('.step')) :
      [];
  $('step').replaceChildren(content, ...leaving);
  $('status').textContent = message;
  renderActions();

  const model = previewModel();
  document.body.style.background = model.current.wash;
  renderPreview($('preview'), model);

  if (changed && shownStep !== null) {
    heading.focus({preventScroll: true});
    window.scrollTo(0, 0);
  } else if (focused) {
    document.querySelector<HTMLElement>(`[data-key="${focused}"]`)?.focus();
  }
  shownStep = step.id;
  document.body.dataset['step'] = step.id;
}

// Reads the browser's state again. The step and the choices stay.
async function refresh() {
  state = (await handler.getState()).state;
  created.clear();
  for (const space of state.createdSpaces) {
    created.set(space.templateId, space.ownSignIns);
  }
}

async function onVisibilityChange() {
  // Something may have changed in another window, such as a closed Space.
  if (document.visibilityState === 'visible' && !creating && !settingDefault) {
    await refresh();
    render();
  }
}

async function load() {
  proxy.callbackRouter.onImportFinished.addListener(onImportFinished);
  proxy.callbackRouter.onAccountChanged.addListener(onAccountChanged);
  await refresh();
  const step = steps().findIndex(s => `#${s.id}` === location.hash);
  stepIndex = Math.max(0, step);
  showStep();
  render();
  document.addEventListener(
      'visibilitychange', () => void onVisibilityChange());
  document.body.dataset['ready'] = 'true';
}

void load();

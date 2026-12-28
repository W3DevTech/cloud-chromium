// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Page-side bookkeeping for the command bar, kept free of DOM and Mojo so it
// can be tested on its own. The browser process is the only authority: this
// module only decides what the page renders and which ids it echoes back.

/**
 * Tracks the show and query ids the page has seen and sent. The page renders a
 * snapshot only when both ids are current, and sends nothing until the browser
 * has announced the show.
 */
export class BarState {
  private showId_: bigint|null = null;
  private lastQueryId_: bigint = 0n;
  private renderedQueryId_: bigint = 0n;

  get showId(): bigint|null {
    return this.showId_;
  }

  get lastQueryId(): bigint {
    return this.lastQueryId_;
  }

  /** The query id of the snapshot last rendered, 0 before the first. */
  get renderedQueryId(): bigint {
    return this.renderedQueryId_;
  }

  /**
   * True while the newest query sent has no snapshot rendered yet. The rows on
   * screen then belong to an older query: their tokens are superseded by the
   * browser, so acting on one would be refused.
   */
  get queryPending(): boolean {
    return this.lastQueryId_ > this.renderedQueryId_;
  }

  /** True once the browser announced a show and until Reset. */
  get active(): boolean {
    return this.showId_ !== null;
  }

  /** A show began. Query ids restart with it. */
  startShow(showId: bigint) {
    this.showId_ = showId;
    this.lastQueryId_ = 0n;
    this.renderedQueryId_ = 0n;
  }

  /** The show ended: forget everything. The page is blank and inert. */
  reset() {
    this.showId_ = null;
    this.lastQueryId_ = 0n;
    this.renderedQueryId_ = 0n;
  }

  /** Allocates the id for the next query. Null when there is no show. */
  nextQueryId(): bigint|null {
    if (this.showId_ === null) {
      return null;
    }
    this.lastQueryId_ += 1n;
    return this.lastQueryId_;
  }

  /**
   * Records that the snapshot of `queryId` was rendered. Returns true when it
   * is the first snapshot of that query (the user typed something new), false
   * for a late refresh of the query already on screen. Only a refresh keeps the
   * user's place in the list; a new query starts at the top match.
   */
  markRendered(queryId: bigint): boolean {
    const isNewQuery = queryId !== this.renderedQueryId_;
    this.renderedQueryId_ = queryId;
    return isNewQuery;
  }

  /**
   * Whether a snapshot may be rendered. A snapshot for another show, or for a
   * query older than the newest one sent, is stale and must be dropped. A
   * snapshot with the same query id as the newest is a refresh (late
   * suggestions) and replaces the list.
   */
  accepts(showId: bigint, queryId: bigint): boolean {
    return this.showId_ !== null && showId === this.showId_ &&
        queryId === this.lastQueryId_ && queryId > 0n;
  }
}

/** The keyboard event fields the key model reads. */
export interface KeyInfo {
  key: string;
  shiftKey: boolean;
  ctrlKey: boolean;
  metaKey: boolean;
  altKey: boolean;
  isComposing: boolean;
  keyCode: number;
}

export type KeyAction = 'next'|'previous'|'activate'|'close'|null;

/**
 * What a keydown does to the list, or null when the page must leave it alone
 * (the event is then not consumed, so the field or the browser handles it).
 *
 * - An input method owns every key while it composes (`isComposing`, or the
 *   legacy keyCode 229 some engines send for the Enter that commits): Enter,
 *   the arrows and Tab belong to its candidate window, not to the rows.
 * - A chord with Control, Meta or Alt is never list navigation: Ctrl+Tab and
 *   similar browser shortcuts must reach the browser.
 * - Home and End are not handled at all: in a single-line combobox they move
 *   the caret (and Shift+Home/End select), as the ARIA combobox pattern says.
 */
export function listKeyAction(event: KeyInfo): KeyAction {
  if (event.isComposing || event.keyCode === 229) {
    return null;
  }
  if (event.ctrlKey || event.metaKey || event.altKey) {
    return null;
  }
  switch (event.key) {
    case 'ArrowDown':
      return 'next';
    case 'ArrowUp':
      return 'previous';
    case 'Tab':
      return event.shiftKey ? 'previous' : 'next';
    case 'Enter':
      return 'activate';
    case 'Escape':
      return 'close';
    default:
      return null;
  }
}

/** The live-region text for a new query's result count. */
export function countAnnouncement(count: number): string {
  if (count <= 0) {
    return 'No matches';
  }
  return count === 1 ? '1 result' : `${count} results`;
}

export interface SelectableRow {
  // Informational rows (e.g. a lease explanation) never take the default
  // selection.
  informational: boolean;
}

/**
 * The index selected after a new list arrives: the first row that is not
 * informational, or -1 when there is none. A status row never steals the
 * first-row selection.
 */
export function defaultSelection(rows: readonly SelectableRow[]): number {
  return rows.findIndex(row => !row.informational);
}

/**
 * Moves the selection by `delta` with wrap-around. Disabled rows stay
 * selectable so their reason can be read; Enter on them does nothing.
 * Returns -1 for an empty list.
 */
export function moveSelection(
    current: number, count: number, delta: number): number {
  if (count <= 0) {
    return -1;
  }
  if (current < 0) {
    return delta >= 0 ? 0 : count - 1;
  }
  return (current + delta + count) % count;
}

/**
 * Keeps the user's place across a refresh of the same query: returns the index
 * of `previousKey` in `keys`, else `fallback`.
 */
export function preserveSelection(
    previousKey: string|null, keys: readonly string[],
    fallback: number): number {
  if (previousKey === null) {
    return fallback;
  }
  const index = keys.indexOf(previousKey);
  return index >= 0 ? index : fallback;
}

/**
 * The index selected after a snapshot arrives. A snapshot of a NEW query
 * (`isNewQuery`) always starts at `fallback`, the top match: the user's earlier
 * arrow-key place belonged to different text, and keeping it would make Enter
 * run a row they did not expect. Only a refresh of the query already on screen
 * keeps the user's place, by row key.
 */
export function selectionAfterSnapshot(
    isNewQuery: boolean, previousKey: string|null, keys: readonly string[],
    fallback: number): number {
  return preserveSelection(isNewQuery ? null : previousKey, keys, fallback);
}

/**
 * The explicit "All Spaces" toggle. The browser owns scope; this only tracks
 * what the control shows. It starts off, goes off again on every reset, and
 * turns on only when the browser accepted the request, so the page can never
 * show "on" for a scope the browser refused or never granted.
 */
export class ScopeToggle {
  private on_ = false;
  private pending_ = false;
  private requested_ = false;

  /** What the control shows. */
  get on(): boolean {
    return this.on_;
  }

  /** True while a request is in flight; the control is disabled meanwhile. */
  get pending(): boolean {
    return this.pending_;
  }

  /**
   * The user flipped the control to `wanted`. Returns whether a request should
   * be sent: not before the browser announced a show (`active`) and not while
   * another request is pending.
   */
  request(wanted: boolean, active: boolean): boolean {
    if (!active || this.pending_) {
      return false;
    }
    this.pending_ = true;
    this.requested_ = wanted;
    return true;
  }

  /**
   * The browser answered the pending request. Returns what the control must
   * show afterwards: the requested value when accepted, else the previous one.
   * An answer with nothing pending (the show was reset meanwhile) changes
   * nothing.
   */
  resolve(accepted: boolean): boolean {
    if (!this.pending_) {
      return this.on_;
    }
    this.pending_ = false;
    if (accepted) {
      this.on_ = this.requested_;
    }
    return this.on_;
  }

  /** A show started or ended: off, nothing pending. */
  reset() {
    this.on_ = false;
    this.pending_ = false;
    this.requested_ = false;
  }
}

/**
 * Tracks whether the bar lists the normal rows or the Move picker. The browser
 * owns the mode; this only decides when the page must clear its input. The
 * typed text found the previous mode's rows (for example the Move row itself)
 * and must not filter the next mode's rows, so the input is cleared on every
 * change of mode and on every reset.
 */
export class ModeTracker {
  private move_ = false;

  /** True while the Move picker is listed. */
  get move(): boolean {
    return this.move_;
  }

  /**
   * A snapshot arrived for `move` mode. Returns true when the mode changed and
   * the input must be cleared.
   */
  update(move: boolean): boolean {
    if (move === this.move_) {
      return false;
    }
    this.move_ = move;
    return true;
  }

  /** A show started or ended: back to the normal rows. */
  reset() {
    this.move_ = false;
  }
}

export interface MoveRow {
  moveState: string;
  title: string;
  subtitle: string;
}

/**
 * What to announce when a move's state changed between two snapshots, or null
 * when it did not (or there is no move row). Both the state and its
 * explanation are read, so a failure also says whether the tab stayed open.
 */
export function moveAnnouncement(
    previousState: string|null, rows: readonly MoveRow[]): string|null {
  const row = rows.find(r => r.moveState !== '');
  if (!row || row.moveState === previousState) {
    return null;
  }
  return row.subtitle ? `${row.title}. ${row.subtitle}` : row.title;
}

/** The move state shown by the rows, or null when there is none. */
export function currentMoveState(rows: readonly MoveRow[]): string|null {
  const row = rows.find(r => r.moveState !== '');
  return row ? row.moveState : null;
}

// Compare complete serialized URLs. Never strip a query or a fragment.
export function matchesOpenUrl(text: string, candidate: string): boolean {
  try {
    const url = new URL(text);
    return (url.protocol === 'https:' || url.protocol === 'http:') &&
        !url.username && !url.password && url.href === candidate;
  } catch {
    return false;
  }
}

export interface DomainRule {
  host: string;
  children: boolean;
  enabled: boolean;
  key: string;
}

export function ruleDomain(input: string): string|null {
  const host = input.trim().toLowerCase();
  if (host.length > 253 || !host.includes('.') ||
      !host.split('.').every(part =>
          /^[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?$/.test(part))) {
    return null;
  }
  try {
    return new URL('https://' + host).hostname === host ? host : null;
  } catch {
    return null;
  }
}

export function routeFor(input: string, rules: DomainRule[]): DomainRule|undefined {
  if (!/^https?:\/\//i.test(input) || /[\s\\]/.test(input)) {
    return undefined;
  }
  try {
    const url = new URL(input);
    if (url.username || url.password) {
      return undefined;
    }
    return rules.find(r => r.enabled && (url.hostname === r.host ||
        (r.children && url.hostname.endsWith('.' + r.host))));
  } catch {
    return undefined;
  }
}

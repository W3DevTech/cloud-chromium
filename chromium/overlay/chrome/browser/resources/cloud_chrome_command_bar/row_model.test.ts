// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Runs under `bun test` (no browser, no Mojo). Not part of the GN build.
import {expect, test} from 'bun:test';

import type {KeyInfo} from './row_model.ts';
import {matchesOpenUrl, BarState, countAnnouncement, currentMoveState, defaultSelection, listKeyAction, ModeTracker, moveAnnouncement, moveSelection, preserveSelection, ScopeToggle, selectionAfterSnapshot} from './row_model.ts';

test('blank until the browser announces a show', () => {
  const state = new BarState();
  expect(state.active).toBe(false);
  expect(state.nextQueryId()).toBeNull();
  expect(state.accepts(1n, 1n)).toBe(false);
});

test('only the current show and newest query are accepted', () => {
  const state = new BarState();
  state.startShow(7n);
  expect(state.nextQueryId()).toBe(1n);
  expect(state.accepts(7n, 1n)).toBe(true);
  expect(state.accepts(8n, 1n)).toBe(false);  // Another show.
  expect(state.accepts(6n, 1n)).toBe(false);

  expect(state.nextQueryId()).toBe(2n);
  expect(state.accepts(7n, 1n)).toBe(false);  // Superseded query.
  expect(state.accepts(7n, 2n)).toBe(true);
  expect(state.accepts(7n, 2n)).toBe(true);   // A refresh of the same query.
  expect(state.accepts(7n, 3n)).toBe(false);  // Never sent.
  expect(state.accepts(7n, 0n)).toBe(false);
});

test('a new show restarts query ids and drops the old show', () => {
  const state = new BarState();
  state.startShow(1n);
  state.nextQueryId();
  state.startShow(2n);
  expect(state.lastQueryId).toBe(0n);
  expect(state.accepts(1n, 1n)).toBe(false);
  expect(state.nextQueryId()).toBe(1n);
  expect(state.accepts(2n, 1n)).toBe(true);
});

test('reset forgets the show', () => {
  const state = new BarState();
  state.startShow(3n);
  state.nextQueryId();
  state.reset();
  expect(state.active).toBe(false);
  expect(state.accepts(3n, 1n)).toBe(false);
  expect(state.nextQueryId()).toBeNull();
});

test('a status row never takes the default selection', () => {
  expect(defaultSelection([])).toBe(-1);
  expect(defaultSelection([{informational: true}])).toBe(-1);
  expect(defaultSelection([
    {informational: false},
    {informational: true},
  ])).toBe(0);
  expect(defaultSelection([
    {informational: true},
    {informational: false},
  ])).toBe(1);
});

test('selection wraps in both directions', () => {
  expect(moveSelection(-1, 0, 1)).toBe(-1);
  expect(moveSelection(-1, 3, 1)).toBe(0);
  expect(moveSelection(-1, 3, -1)).toBe(2);
  expect(moveSelection(0, 3, 1)).toBe(1);
  expect(moveSelection(2, 3, 1)).toBe(0);
  expect(moveSelection(0, 3, -1)).toBe(2);
  expect(moveSelection(1, 3, 1)).toBe(2);
});

test('selection is kept across a refresh when the row survives', () => {
  expect(preserveSelection(null, ['a', 'b'], 0)).toBe(0);
  expect(preserveSelection('b', ['a', 'b', 'c'], 0)).toBe(1);
  expect(preserveSelection('z', ['a', 'b'], 0)).toBe(0);
});

test('the All Spaces toggle starts off and sends nothing before a show', () => {
  const toggle = new ScopeToggle();
  expect(toggle.on).toBe(false);
  expect(toggle.request(true, /*active=*/false)).toBe(false);
  expect(toggle.pending).toBe(false);
  expect(toggle.on).toBe(false);
});

test('the toggle turns on only when the browser accepts', () => {
  const toggle = new ScopeToggle();
  expect(toggle.request(true, true)).toBe(true);
  expect(toggle.pending).toBe(true);
  expect(toggle.on).toBe(false);  // Not on until the browser says so.
  expect(toggle.resolve(true)).toBe(true);
  expect(toggle.on).toBe(true);
  expect(toggle.pending).toBe(false);
});

test('a refused request leaves the toggle off', () => {
  const toggle = new ScopeToggle();
  toggle.request(true, true);
  expect(toggle.resolve(false)).toBe(false);
  expect(toggle.on).toBe(false);
});

test('only one request is in flight at a time', () => {
  const toggle = new ScopeToggle();
  expect(toggle.request(true, true)).toBe(true);
  expect(toggle.request(false, true)).toBe(false);
  toggle.resolve(true);
  expect(toggle.request(false, true)).toBe(true);
  expect(toggle.resolve(true)).toBe(false);
});

test('reset turns the toggle off and a late answer changes nothing', () => {
  const toggle = new ScopeToggle();
  toggle.request(true, true);
  toggle.resolve(true);
  expect(toggle.on).toBe(true);
  toggle.reset();  // The bar closed (or a new show began).
  expect(toggle.on).toBe(false);

  toggle.request(true, true);
  toggle.reset();
  expect(toggle.resolve(true)).toBe(false);  // Answer for the previous show.
  expect(toggle.on).toBe(false);
});

test('the input is cleared on every change of mode, and only then', () => {
  const mode = new ModeTracker();
  expect(mode.move).toBe(false);
  expect(mode.update(false)).toBe(false);  // Same mode: keep the typed text.
  expect(mode.update(true)).toBe(true);    // Entered the Move picker.
  expect(mode.move).toBe(true);
  expect(mode.update(true)).toBe(false);   // A refresh in the same mode.
  expect(mode.update(false)).toBe(true);   // Back to the list.
});

test('a reset leaves the Move picker', () => {
  const mode = new ModeTracker();
  mode.update(true);
  mode.reset();
  expect(mode.move).toBe(false);
  // The next show's first list does not clear the (already blank) input.
  expect(mode.update(false)).toBe(false);
});

test('a move state change is announced with its explanation', () => {
  const rows = [
    {moveState: '', title: 'Move "Docs" to a Cloud Space', subtitle: 'Page state is not moved'},
    {moveState: 'failed', title: 'The move failed', subtitle: 'This tab stays open here.'},
  ];
  expect(currentMoveState(rows)).toBe('failed');
  expect(moveAnnouncement(null, rows)).toBe(
      'The move failed. This tab stays open here.');
  expect(moveAnnouncement('opening', rows)).toBe(
      'The move failed. This tab stays open here.');
  // No change, no repeat.
  expect(moveAnnouncement('failed', rows)).toBeNull();
});

test('nothing is announced without a move row', () => {
  const rows = [{moveState: '', title: 'Docs', subtitle: ''}];
  expect(currentMoveState(rows)).toBeNull();
  expect(moveAnnouncement(null, rows)).toBeNull();
});

function key(overrides: Partial<KeyInfo>): KeyInfo {
  return {
    key: '',
    shiftKey: false,
    ctrlKey: false,
    metaKey: false,
    altKey: false,
    isComposing: false,
    keyCode: 0,
    ...overrides,
  };
}

test('a query with no snapshot yet is pending, and settles on its snapshot',
     () => {
       const state = new BarState();
       state.startShow(1n);
       expect(state.queryPending).toBe(false);
       state.nextQueryId();  // The first query: nothing rendered yet.
       expect(state.queryPending).toBe(true);
       expect(state.markRendered(1n)).toBe(true);
       expect(state.queryPending).toBe(false);

       // Typing 'git' then Enter: the newest query has no snapshot, so Enter
       // must wait; the rows on screen carry superseded tokens.
       state.nextQueryId();
       expect(state.queryPending).toBe(true);
       expect(state.accepts(1n, 1n)).toBe(false);
       expect(state.markRendered(2n)).toBe(true);
       expect(state.queryPending).toBe(false);
     });

test('only the first snapshot of a query is new; a refresh is not', () => {
  const state = new BarState();
  state.startShow(1n);
  state.nextQueryId();
  expect(state.markRendered(1n)).toBe(true);
  expect(state.markRendered(1n)).toBe(false);  // Late suggestions.
  state.nextQueryId();
  expect(state.markRendered(2n)).toBe(true);
});

test('a new show and a reset forget what was rendered', () => {
  const state = new BarState();
  state.startShow(1n);
  state.nextQueryId();
  state.markRendered(1n);
  state.startShow(2n);
  expect(state.renderedQueryId).toBe(0n);
  state.nextQueryId();
  // Query 1 of the new show is new even though query 1 of the old one was
  // rendered: selection must not carry over between shows.
  expect(state.markRendered(1n)).toBe(true);
  state.reset();
  expect(state.renderedQueryId).toBe(0n);
  expect(state.queryPending).toBe(false);
});

test('a new query resets selection to the top match; a refresh keeps it', () => {
  const keys = ['a', 'b', 'c'];
  const fallback = defaultSelection(keys.map(() => ({informational: false})));
  // The user arrowed to 'c'. Late suggestions refresh the same query: keep it.
  expect(selectionAfterSnapshot(false, 'c', keys, fallback)).toBe(2);
  // They type another character and 'c' is still among the results: the new
  // query starts at the top match, not at 'c'.
  expect(selectionAfterSnapshot(true, 'c', keys, fallback)).toBe(0);
  // A refresh whose row vanished falls back to the top match.
  expect(selectionAfterSnapshot(false, 'gone', keys, fallback)).toBe(0);
});

test('Enter, arrows and Tab are list keys only outside composition', () => {
  expect(listKeyAction(key({key: 'Enter'}))).toBe('activate');
  expect(listKeyAction(key({key: 'ArrowDown'}))).toBe('next');
  expect(listKeyAction(key({key: 'ArrowUp'}))).toBe('previous');
  expect(listKeyAction(key({key: 'Tab'}))).toBe('next');
  expect(listKeyAction(key({key: 'Tab', shiftKey: true}))).toBe('previous');
  expect(listKeyAction(key({key: 'Escape'}))).toBe('close');

  // An input method owns every key while it composes, including the Enter that
  // commits and the arrows that pick a candidate.
  for (const k of ['Enter', 'ArrowDown', 'ArrowUp', 'Tab', 'Escape']) {
    expect(listKeyAction(key({key: k, isComposing: true}))).toBeNull();
    // Some engines report only the legacy keyCode 229.
    expect(listKeyAction(key({key: k, keyCode: 229}))).toBeNull();
  }
});

test('Home and End stay with the field, whatever the modifiers', () => {
  for (const k of ['Home', 'End']) {
    expect(listKeyAction(key({key: k}))).toBeNull();
    expect(listKeyAction(key({key: k, shiftKey: true}))).toBeNull();
  }
});

test('Control, Meta and Alt chords are never list navigation', () => {
  for (const mod of ['ctrlKey', 'metaKey', 'altKey'] as const) {
    for (const k of ['Tab', 'ArrowDown', 'ArrowUp', 'Enter']) {
      expect(listKeyAction(key({key: k, [mod]: true}))).toBeNull();
    }
  }
  // Ctrl+Shift+Tab (previous browser tab) is not Shift+Tab (previous row).
  expect(listKeyAction(key({key: 'Tab', ctrlKey: true, shiftKey: true})))
      .toBeNull();
});

test('every new query announces its count, including no matches', () => {
  expect(countAnnouncement(0)).toBe('No matches');
  expect(countAnnouncement(1)).toBe('1 result');
  expect(countAnnouncement(7)).toBe('7 results');
});

test('reuse compares the entire web address', () => {
  const url = 'https://example.org/a?q=1#notes';
  expect(matchesOpenUrl('https://EXAMPLE.org/a?q=1#notes', url)).toBe(true);
  for (const other of ['https://example.org/a?q=2#notes',
                       'https://example.org/a?q=1', url + '2',
                       'https://name@example.org/a?q=1#notes', 'notes',
                       'chrome://settings/']) {
    expect(matchesOpenUrl(other, url)).toBe(false);
  }
});

import {routeFor, ruleDomain} from './row_model.ts';

test('route rules respect label boundaries, order, exact matches and disabling', () => {
  const broad = {host:'example.com', children:true, enabled:true, key:'work'};
  const exact = {...broad, host:'docs.example.com', children:false, key:'docs'};
  const url = 'https://DOCS.example.com/path?q=1#heading';
  expect(routeFor(url, [broad, exact])).toBe(broad);
  expect(routeFor(url, [exact, broad])).toBe(exact);
  expect(routeFor(url, [{...broad, enabled:false}, exact])).toBe(exact);
  expect(routeFor('http://example.com/', [broad])).toBe(broad);
  expect(routeFor('https://x.docs.example.com', [exact])).toBeUndefined();
  for (const host of ['notexample.com', 'example.com.invalid', 'example.com@evil.com',
                      'user:pass@example.com', 'exаmple.com']) {
    expect(routeFor('https://' + host, [broad])).toBeUndefined();
  }
  expect(routeFor('chrome://example.com', [broad])).toBeUndefined();
});

test('rule editor accepts domains only', () => {
  expect(ruleDomain(' EXAMPLE.com ')).toBe('example.com');
  for (const host of ['*.example.com', 'a..com', 'x.com/p', 'http://x.com',
                      '127.1', 'user@a.com', '-x.com', 'com']) {
    expect(ruleDomain(host)).toBeNull();
  }
});

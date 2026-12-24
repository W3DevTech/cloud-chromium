// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The right-hand demonstration. It draws made-up windows and never touches
// real tabs or Spaces.

import type {SpaceInfo} from './spaces_data.js';

export interface PreviewModel {
  spaces: SpaceInfo[];
  current: SpaceInfo;
  // Spaces that keep their own sign-ins in the demonstration.
  ownSignIns: Set<SpaceInfo>;
  overview: boolean;
  cloud: boolean;
  onOpen: (space: SpaceInfo) => void;
  onShowOverview: () => void;
}

export function el<K extends keyof HTMLElementTagNameMap>(
    tag: K, className = '', text = ''): HTMLElementTagNameMap[K] {
  const element = document.createElement(tag);
  element.className = className;
  element.textContent = text;
  return element;
}

export function button(
    key: string, className: string, text: string,
    onClick: () => void): HTMLButtonElement {
  const element = el('button', className, text);
  element.type = 'button';
  element.dataset['key'] = key;
  element.addEventListener('click', onClick);
  return element;
}

function cloudIcon(width: number, height: number): SVGSVGElement {
  const ns = 'http://www.w3.org/2000/svg';
  const svg = document.createElementNS(ns, 'svg');
  svg.setAttribute('width', String(width));
  svg.setAttribute('height', String(height));
  svg.setAttribute('viewBox', '0 0 24 18');
  svg.setAttribute('fill', 'none');
  svg.setAttribute('stroke', '#141a2a');
  svg.setAttribute('stroke-width', '2');
  svg.setAttribute('aria-hidden', 'true');
  const path = document.createElementNS(ns, 'path');
  path.setAttribute(
      'd', 'M7 16h11a4 4 0 0 0 .5-8A6 6 0 0 0 7 7a4.5 4.5 0 0 0 0 9z');
  svg.appendChild(path);
  return svg;
}

function profileName(model: PreviewModel, space: SpaceInfo): string {
  const owner = model.ownSignIns.has(space) ? space : model.spaces[0]!;
  return `${owner.name} profile`;
}

function account(model: PreviewModel, space: SpaceInfo): string {
  const owner = model.ownSignIns.has(space) ? space : model.spaces[0]!;
  return `Signed in as ${owner.who}`;
}

function overview(model: PreviewModel): HTMLElement {
  const root = el('div', 'overview');
  const count = model.spaces.length;
  root.appendChild(
      el('div', 'count', `${count} ${count === 1 ? 'Space' : 'Spaces'}`));
  const grid = el('div', 'grid');
  for (const space of model.spaces) {
    const card = button(
        `preview-${space.key}`, 'space', '', () => model.onOpen(space));
    const thumb = el('span', 'thumb');
    if (space === model.current) {
      thumb.style.borderColor = space.strong;
      thumb.style.boxShadow = `0 0 0 1px ${space.strong}`;
    }
    const side = el('span', 'thumb-side');
    side.style.background = space.tint;
    const page = el('span', 'thumb-page');
    page.append(
        el('span', 'thumb-title', space.page), el('span', 'line'),
        el('span', 'line short'),
        el('span', 'small', account(model, space)));
    thumb.append(side, page);
    const label = el('span', 'space-label');
    label.append(
        el('strong', '', space.name),
        el('span', 'muted', profileName(model, space)));
    card.append(thumb, label);
    grid.appendChild(card);
  }
  root.appendChild(grid);
  return root;
}

function browserWindow(model: PreviewModel): HTMLElement {
  const space = model.current;
  const root = el('div', 'window');

  const sidebar = el('div', 'sidebar');
  const top = el('div', 'sidebar-top');
  top.append(el('span', 'sidebar-toggle'), cloudIcon(18, 14));
  const pins = el('div', 'pins');
  for (const [letter, color] of space.pins) {
    const pin = el('span', 'pin');
    const dot = el('span', '', letter);
    dot.style.background = color;
    pin.appendChild(dot);
    pins.appendChild(pin);
  }
  const active = el('div', 'active-tab');
  if (model.cloud) {
    active.appendChild(cloudIcon(15, 12));
  }
  active.appendChild(el('span', '', space.page));
  sidebar.append(top, pins, active);
  for (const title of space.others) {
    sidebar.appendChild(el('div', 'other-tab', title));
  }
  sidebar.append(
      el('div', 'spacer'), el('div', 'space-name', space.name),
      el('div', 'new-tab', '+'));

  const page = el('div', 'page');
  const toolbar = el('div', 'toolbar');
  toolbar.append(
      el('span', '', '←'), el('span', '', '→'), el('span', '', '↻'),
      el('span', 'address', space.url));
  if (model.cloud) {
    const label = el('span', 'cloud-label', 'Cloud');
    label.style.background = space.tint;
    toolbar.appendChild(label);
  }
  const all = button(
      'preview-overview', 'overview-button', '▦', model.onShowOverview);
  all.setAttribute('aria-label', 'Show all Spaces in the preview');
  toolbar.appendChild(all);
  const content = el('div', 'content');
  const hero = el('div', 'hero');
  hero.style.background = space.tint;
  content.append(
      hero, el('div', 'page-title', space.page),
      el('div', 'small', account(model, space)), el('div', 'line'),
      el('div', 'line short'));
  page.append(toolbar, content);

  root.append(sidebar, page);
  return root;
}

export function renderPreview(container: HTMLElement, model: PreviewModel) {
  container.style.background = model.current.tint;
  const content = model.overview ? overview(model) : browserWindow(model);
  // Moves in only when the picture changes, not on every redraw.
  const view = model.overview ? 'overview' : `window-${model.current.key}`;
  if (container.dataset['view'] !== view) {
    content.classList.add('in');
    container.dataset['view'] = view;
  }
  container.replaceChildren(content);
}

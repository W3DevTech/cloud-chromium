// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

/**
 * @fileoverview
 * 'settings-labs-page' holds experimental Cloud Chromium features. Cloud
 * browsing stays off until it is enabled here.
 */
import '../controls/settings_toggle_button.js';
import '../settings_page/settings_section.js';

import {CrLitElement} from 'chrome://resources/lit/v3_0/lit.rollup.js';
import {getCss as getCrSharedStyle} from 'chrome://resources/cr_elements/cr_shared_style_lit.css.js';
import type {SearchResult} from '../search_settings.js';
import type {SettingsPlugin} from '../settings_main/settings_plugin.js';
import {getCss as getSettingsSharedLit} from '../settings_shared_lit.css.js';

import {getHtml} from './labs_page.html.js';

// No route mixin: RouteObserverMixinLit calls currentRouteChanged() when the
// element is attached and its default implementation is assertNotReached(), so
// opening Labs threw "Assertion failed: Unreachable code hit". The page does
// not react to route changes (the section is rendered while its route is
// active), so it needs no observer.
export class SettingsLabsPageElement extends CrLitElement implements
    SettingsPlugin {
  static get is() {
    return 'settings-labs-page';
  }

  static override get styles() {
    return [getCrSharedStyle(), getSettingsSharedLit()];
  }

  override render() {
    return getHtml.bind(this)();
  }

  // The welcome guide has a window of its own, not this tab.
  protected onWelcomeGuideClick_(e: Event) {
    e.preventDefault();
    chrome.send('cloudAccountShowWelcomeGuide');
  }

  // SettingsPlugin implementation. The Labs page is not searchable yet.
  searchContents(): Promise<SearchResult> {
    return Promise.resolve(
        {canceled: false, matchCount: 0, wasClearSearch: false});
  }
}

declare global {
  interface HTMLElementTagNameMap {
    'settings-labs-page': SettingsLabsPageElement;
  }
}

customElements.define(SettingsLabsPageElement.is, SettingsLabsPageElement);

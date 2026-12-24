// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

/**
 * @fileoverview
 * 'settings-labs-page' holds experimental Cloud Chromium features. Cloud
 * browsing stays off until it is enabled here.
 */
import 'chrome://resources/cr_elements/cr_button/cr_button.js';
import 'chrome://resources/cr_elements/cr_dialog/cr_dialog.js';
import '../controls/settings_toggle_button.js';
import '../settings_page/settings_section.js';

import {CrLitElement} from 'chrome://resources/lit/v3_0/lit.rollup.js';
import type {PropertyValues} from 'chrome://resources/lit/v3_0/lit.rollup.js';
import {getCss as getCrSharedStyle} from 'chrome://resources/cr_elements/cr_shared_style_lit.css.js';
import {getCss as getMdSelect} from 'chrome://resources/cr_elements/md_select_lit.css.js';
import {WebUiListenerMixinLit} from 'chrome://resources/cr_elements/web_ui_listener_mixin_lit.js';
import {sendWithPromise} from 'chrome://resources/js/cr.js';

import {loadTimeData} from '../i18n_setup.js';
import type {SearchResult} from '../search_settings.js';
import type {SettingsPlugin} from '../settings_main/settings_plugin.js';
import {getCss as getSettingsSharedLit} from '../settings_shared_lit.css.js';

import {getHtml} from './labs_page.html.js';

// Local agents, as the browser reports them. `status` is empty while off.
export interface LocalAgentState {
  sharedProfile: string;
  profiles: Array<{id: string, name: string}>;
  status: string;
}

const SettingsLabsPageElementBase = WebUiListenerMixinLit(CrLitElement);

// No route mixin: RouteObserverMixinLit calls currentRouteChanged() when the
// element is attached and its default implementation is assertNotReached(), so
// opening Labs threw "Assertion failed: Unreachable code hit". The page does
// not react to route changes (the section is rendered while its route is
// active), so it needs no observer.
export class SettingsLabsPageElement extends SettingsLabsPageElementBase
    implements SettingsPlugin {
  static get is() {
    return 'settings-labs-page';
  }

  static override get styles() {
    return [getCrSharedStyle(), getSettingsSharedLit(), getMdSelect()];
  }

  override render() {
    return getHtml.bind(this)();
  }

  static override get properties() {
    return {
      localAgents_: {type: Object},
      profileToShare_: {type: Object},
    };
  }

  protected accessor localAgents_: LocalAgentState|null = null;
  // The profile waiting for the person to confirm that agents may use it.
  protected accessor profileToShare_: {id: string, name: string}|null = null;

  override connectedCallback() {
    super.connectedCallback();
    if (!this.showLocalAgents_()) {
      return;
    }
    this.addWebUiListener(
        'cloud-local-agent-changed', (state: LocalAgentState) => {
          this.localAgents_ = state;
        });
    sendWithPromise<LocalAgentState>('cloudLocalAgentGetState')
        .then(state => {
          this.localAgents_ = state;
        });
  }

  override updated(changedProperties: PropertyValues<this>) {
    super.updated(changedProperties);
    // The `selected` attributes no longer move the menu once the person has
    // used it, so it is set to what the browser says each time.
    if ((changedProperties as Map<PropertyKey, unknown>).has('localAgents_')) {
      const select = this.shadowRoot.querySelector<HTMLSelectElement>(
          '#localAgentsProfile');
      if (select) {
        select.value = this.localAgents_?.sharedProfile ?? '';
      }
    }
  }

  protected showLocalAgents_(): boolean {
    return loadTimeData.valueExists('showLocalAgents') &&
        loadTimeData.getBoolean('showLocalAgents');
  }

  protected getShareTitle_(): string {
    return loadTimeData.getStringF(
        'localAgentsShareTitle', this.profileToShare_?.name ?? '');
  }

  protected onAgentProfileChange_(e: Event) {
    const select = e.target as HTMLSelectElement;
    const chosen = select.value;
    const current = this.localAgents_?.sharedProfile ?? '';
    // Sharing needs a confirmation first; the menu keeps the old choice until
    // the browser says otherwise.
    select.value = current;
    if (chosen === current) {
      return;
    }
    if (!chosen) {
      chrome.send('cloudLocalAgentSetSharedProfile', ['']);
      return;
    }
    this.profileToShare_ =
        this.localAgents_?.profiles.find(p => p.id === chosen) ?? null;
  }

  protected onShareConfirmClick_() {
    if (this.profileToShare_) {
      chrome.send(
          'cloudLocalAgentSetSharedProfile', [this.profileToShare_.id]);
    }
    this.profileToShare_ = null;
  }

  protected onShareCancelClick_() {
    this.profileToShare_ = null;
  }

  // Escape closes the dialog without a button.
  protected onShareDialogClose_() {
    this.profileToShare_ = null;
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

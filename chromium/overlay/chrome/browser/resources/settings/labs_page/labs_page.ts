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
import 'chrome://resources/cr_elements/cr_toggle/cr_toggle.js';
import '../controls/settings_toggle_button.js';
import '../settings_page/settings_section.js';

import {CrLitElement} from 'chrome://resources/lit/v3_0/lit.rollup.js';
import type {PropertyValues} from 'chrome://resources/lit/v3_0/lit.rollup.js';
import {getCss as getCrSharedStyle} from 'chrome://resources/cr_elements/cr_shared_style_lit.css.js';
import type {CrToggleElement} from 'chrome://resources/cr_elements/cr_toggle/cr_toggle.js';
import {WebUiListenerMixinLit} from 'chrome://resources/cr_elements/web_ui_listener_mixin_lit.js';
import {sendWithPromise} from 'chrome://resources/js/cr.js';

import {loadTimeData} from '../i18n_setup.js';
import type {SearchResult} from '../search_settings.js';
import type {SettingsPlugin} from '../settings_main/settings_plugin.js';
import {getCss as getSettingsSharedLit} from '../settings_shared_lit.css.js';

import {getHtml} from './labs_page.html.js';

// Local agents, as the browser reports them. `status` is empty while off.
export interface LocalAgentProfile {
  id: string;
  name: string;
  avatar: string;
  allowed: boolean;
  // The switch cannot be turned on; `note` says why.
  blocked: boolean;
  note: string;
  switchLabel: string;
  confirmTitle: string;
}

// One line of what agents did: when, what, and for which task, profile and
// site.
export interface LocalAgentActivity {
  time: string;
  what: string;
  where: string;
}

export interface LocalAgentState {
  enabled: boolean;
  profiles: LocalAgentProfile[];
  status: string;
  activity: LocalAgentActivity[];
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
    return [getCrSharedStyle(), getSettingsSharedLit()];
  }

  override render() {
    return getHtml.bind(this)();
  }

  static override get properties() {
    return {
      localAgents_: {type: Object},
      profileToAllow_: {type: Object},
    };
  }

  protected accessor localAgents_: LocalAgentState|null = null;
  // The profile waiting for the person to confirm that agents may use it.
  protected accessor profileToAllow_: LocalAgentProfile|null = null;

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

  // The profile menu opens this page for one profile's switch, once.
  private switchWanted_: string|null =
      new URLSearchParams(window.location.search).get('localAgents');

  private showWantedSwitch_() {
    const toggle = [...this.shadowRoot.querySelectorAll<CrToggleElement>(
                        'cr-toggle[data-id]')]
                       .find(t => t.dataset['id'] === this.switchWanted_);
    if (!toggle) {
      return;
    }
    this.switchWanted_ = null;
    // After the page around it has been laid out.
    requestAnimationFrame(() => {
      this.shadowRoot.querySelector('#localAgentsListTitle')!.scrollIntoView();
      toggle.focus({preventScroll: true});
    });
  }

  // The person deleted the list, and the button that did it goes with it.
  private listCleared_: boolean = false;

  override updated(changedProperties: PropertyValues<this>) {
    super.updated(changedProperties);
    // A switch the person has used no longer follows the attribute, so it is
    // set to what the browser says each time.
    if ((changedProperties as Map<PropertyKey, unknown>).has('localAgents_')) {
      for (const toggle of this.shadowRoot.querySelectorAll<CrToggleElement>(
               'cr-toggle[data-id]')) {
        toggle.checked = !!this.localAgents_?.profiles.find(
                               p => p.id === toggle.dataset['id'])
                               ?.allowed;
      }
      if (this.switchWanted_) {
        this.showWantedSwitch_();
      }
      if (this.listCleared_ && !this.localAgents_?.activity.length) {
        this.listCleared_ = false;
        // Where the list was, or with agents off the section has no such
        // place left: the focus is not dropped to the top of the page.
        (this.shadowRoot.querySelector<HTMLElement>(
             '#localAgentsActivityEmpty') ??
         this.shadowRoot.querySelector<HTMLElement>(
             '#localAgentsToggle')!).focus();
      }
    }
  }

  protected showLocalAgents_(): boolean {
    return loadTimeData.valueExists('showLocalAgents') &&
        loadTimeData.getBoolean('showLocalAgents');
  }

  protected onAgentSwitchChange_(e: Event) {
    const toggle = e.target as CrToggleElement;
    const profile =
        this.localAgents_?.profiles.find(p => p.id === toggle.dataset['id']);
    if (!profile) {
      return;
    }
    // Turning it off works at once; turning it on needs a confirmation, and
    // the switch stays off until the browser says otherwise.
    if (!toggle.checked) {
      chrome.send('cloudLocalAgentSetProfileAllowed', [profile.id, false]);
      return;
    }
    toggle.checked = false;
    this.profileToAllow_ = profile;
  }

  protected onAllowConfirmClick_() {
    if (this.profileToAllow_) {
      chrome.send(
          'cloudLocalAgentSetProfileAllowed', [this.profileToAllow_.id, true]);
    }
    this.profileToAllow_ = null;
  }

  protected onAllowCancelClick_() {
    this.profileToAllow_ = null;
  }

  // Escape closes the dialog without a button.
  protected onAllowDialogClose_() {
    this.profileToAllow_ = null;
  }

  protected onClearActivityClick_() {
    this.listCleared_ = true;
    chrome.send('cloudLocalAgentClearActivity');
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

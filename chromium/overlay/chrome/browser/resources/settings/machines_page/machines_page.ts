// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

/**
 * @fileoverview
 * 'settings-machines-page' shows the person's own computers that this browser
 * uses, and, on Linux, lets their other browsers use this one. The browser
 * keeps all of the state; the page shows it and sends what was pressed. A
 * pairing link or code typed here stays in its field until the other computer
 * answers, so that it can be sent again, and goes with the dialog.
 */
import 'chrome://resources/cr_elements/cr_button/cr_button.js';
import 'chrome://resources/cr_elements/cr_dialog/cr_dialog.js';
import 'chrome://resources/cr_elements/cr_icon/cr_icon.js';
import 'chrome://resources/cr_elements/cr_input/cr_input.js';
import '../settings_page/settings_section.js';

import {CrLitElement} from 'chrome://resources/lit/v3_0/lit.rollup.js';
import {getCss as getCrSharedStyle} from 'chrome://resources/cr_elements/cr_shared_style_lit.css.js';
import type {CrInputElement} from 'chrome://resources/cr_elements/cr_input/cr_input.js';
import {WebUiListenerMixinLit} from 'chrome://resources/cr_elements/web_ui_listener_mixin_lit.js';
import {sendWithPromise} from 'chrome://resources/js/cr.js';

import {loadTimeData} from '../i18n_setup.js';
import {routes} from '../route.js';
import {RouteObserverMixinLit, Router} from '../router.js';
import type {Route} from '../router.js';
import type {SearchResult} from '../search_settings.js';
import type {SettingsPlugin} from '../settings_main/settings_plugin.js';
import {getCss as getSettingsSharedLit} from '../settings_shared_lit.css.js';

import {getHtml} from './machines_page.html.js';

export interface Computer {
  id: string;
  name: string;
  address: string;
  state: string;
  label: string;
  // What to do; empty when nothing is wrong.
  detail: string;
}

export interface PairedBrowser {
  id: string;
  name: string;
  detail: string;
}

export interface HostState {
  known: boolean;
  hasProgram: boolean;
  running: boolean;
  name: string;
  address: string;
  busy: string;
  steps: string[];
  problems: string[];
  browsers: PairedBrowser[];
  paired: string;
  code?: {
    link: string,
    code: string,
    address: string,
    id: string,
    // How long it works, in words.
    expires: string,
  };
}

export interface MachinesState {
  // Why this browser uses no own computer at all, or empty.
  refusal: string;
  computers: Computer[];
  cloudBrowsing: boolean;
  // Absent where this computer cannot be used by other browsers.
  host?: HostState;
}

interface Offer {
  error?: string;
  name: string;
  address: string;
  known: boolean;
  id: string;
}

// The "Add a machine" dialog, from the link to the confirmation.
export interface Adding {
  step: 'link'|'typed'|'confirm';
  waiting: boolean;
  error: string;
  offer?: Offer;
  // The other computer no longer takes the code.
  expired?: boolean;
}

const CHECK_INTERVAL_MS = 15000;

const SettingsMachinesPageElementBase =
    RouteObserverMixinLit(WebUiListenerMixinLit(CrLitElement));

export class SettingsMachinesPageElement extends SettingsMachinesPageElementBase
    implements SettingsPlugin {
  static get is() {
    return 'settings-machines-page';
  }

  static override get styles() {
    return [getCrSharedStyle(), getSettingsSharedLit()];
  }

  override render() {
    return getHtml.bind(this)();
  }

  static override get properties() {
    return {
      state_: {type: Object},
      adding_: {type: Object},
      renaming_: {type: Object},
      removing_: {type: Object},
      removingBrowser_: {type: Object},
      notTold_: {type: String},
      added_: {type: String},
    };
  }

  protected accessor state_: MachinesState|null = null;
  protected accessor adding_: Adding|null = null;
  protected accessor renaming_: Computer|null = null;
  protected accessor removing_: Computer|null = null;
  protected accessor removingBrowser_: PairedBrowser|null = null;
  // The name of a removed computer that could not be told.
  protected accessor notTold_: string = '';
  protected accessor added_: string = '';

  private timer_: number|null = null;
  private onVisible_ = () => this.refresh_();

  override connectedCallback() {
    super.connectedCallback();
    this.addWebUiListener(
        'cloud-machines-changed', (state: MachinesState) => {
          this.state_ = state;
        });
    sendWithPromise<MachinesState>('cloudMachinesGetState').then(state => {
      this.state_ = state;
    });
    this.timer_ = window.setInterval(() => {
      if (this.shown_()) {
        chrome.send('cloudMachinesCheck');
      }
    }, CHECK_INTERVAL_MS);
    document.addEventListener('visibilitychange', this.onVisible_);
  }

  override disconnectedCallback() {
    super.disconnectedCallback();
    window.clearInterval(this.timer_!);
    document.removeEventListener('visibilitychange', this.onVisible_);
  }

  // Coming back to the page shows how things are now.
  override currentRouteChanged(newRoute: Route, oldRoute?: Route) {
    if (newRoute === routes.MACHINES && oldRoute) {
      this.refresh_();
    }
  }

  private shown_(): boolean {
    return Router.getInstance().getCurrentRoute() === routes.MACHINES &&
        document.visibilityState === 'visible';
  }

  private refresh_() {
    if (!this.shown_()) {
      return;
    }
    chrome.send('cloudMachinesCheck');
    if (this.state_?.host) {
      chrome.send('cloudMachinesHostRefresh');
    }
  }

  protected title_(id: string, name: string): string {
    return loadTimeData.getStringF(id, name);
  }

  protected hostTyped_(address: string, id: string): string {
    return loadTimeData.getStringF('machinesHostTyped', address, id);
  }

  protected onAddClick_() {
    this.added_ = '';
    this.notTold_ = '';
    this.adding_ = {step: 'link', waiting: false, error: ''};
  }

  protected hostStateText_(): string {
    const host = this.state_!.host!;
    if (host.busy === 'turningOn') {
      return loadTimeData.getString('machinesHostTurningOn');
    }
    if (host.busy === 'turningOff') {
      return loadTimeData.getString('machinesHostTurningOff');
    }
    if (!host.running) {
      return loadTimeData.getString('machinesHostOff');
    }
    return [
      loadTimeData.getString('machinesHostOn'),
      host.name,
      host.address,
    ].filter(part => !!part).join(' \u00b7 ');
  }

  protected removeBrowserDisabled_(): boolean {
    const busy = this.state_!.host!.busy;
    return !!busy && busy !== 'adding';
  }

  protected onTypedClick_(e: Event) {
    e.preventDefault();
    this.adding_ = {
      step: this.adding_!.step === 'link' ? 'typed' : 'link',
      waiting: false,
      error: '',
    };
  }

  protected onAddKeydown_(e: KeyboardEvent) {
    if (e.key === 'Enter') {
      e.preventDefault();
      this.onContinueClick_();
    }
  }

  private input_(id: string): CrInputElement {
    return this.shadowRoot.querySelector<CrInputElement>(`#${id}`)!;
  }

  protected onContinueClick_() {
    const adding = this.adding_;
    if (!adding || adding.waiting) {
      return;
    }
    const request = adding.step === 'typed' ?
        sendWithPromise<Offer>(
            'cloudMachinesPairTyped', this.input_('machineAddress').value,
            this.input_('machineCode').value) :
        sendWithPromise<Offer>(
            'cloudMachinesPair', this.input_('machineLink').value.trim());
    const waiting = {...adding, waiting: true, error: ''};
    this.adding_ = waiting;
    request.then(offer => {
      // The dialog was closed, or asked again, meanwhile.
      if (this.adding_ !== waiting) {
        return;
      }
      this.adding_ = offer.error ?
          {step: adding.step, waiting: false, error: offer.error} :
          {step: 'confirm', waiting: false, error: '', offer};
    });
  }

  protected onPairClick_() {
    const adding = this.adding_;
    if (!adding || adding.waiting) {
      return;
    }
    const waiting = {...adding, waiting: true, error: ''};
    this.adding_ = waiting;
    sendWithPromise<{error?: string, expired?: boolean, name: string}>(
        'cloudMachinesConfirm')
        .then(result => {
          if (this.adding_ !== waiting) {
            return;
          }
          if (result.error) {
            this.adding_ = {
              ...adding,
              waiting: false,
              error: result.error,
              expired: !!result.expired,
            };
            return;
          }
          this.adding_ = null;
          this.added_ = result.name;
        });
  }

  protected onNewLinkClick_() {
    chrome.send('cloudMachinesCancel');
    this.adding_ = {step: 'link', waiting: false, error: ''};
  }

  protected onAddCancelClick_() {
    chrome.send('cloudMachinesCancel');
    this.adding_ = null;
  }

  // Also Escape, which closes without a button.
  protected onAddClose_() {
    if (this.adding_) {
      this.onAddCancelClick_();
    }
  }

  private computer_(e: Event): Computer|null {
    const id = (e.currentTarget as HTMLElement).dataset['id'];
    return this.state_?.computers.find(c => c.id === id) || null;
  }

  protected onRenameClick_(e: Event) {
    this.added_ = '';
    this.renaming_ = this.computer_(e);
  }

  protected onRenameKeydown_(e: KeyboardEvent) {
    if (e.key === 'Enter') {
      e.preventDefault();
      this.onRenameSaveClick_();
    }
  }

  protected onRenameSaveClick_() {
    if (this.renaming_) {
      chrome.send(
          'cloudMachinesRename',
          [this.renaming_.id, this.input_('machineName').value]);
    }
    this.renaming_ = null;
  }

  protected onRenameCancelClick_() {
    this.renaming_ = null;
  }

  // Also Escape, which closes without a button.
  protected onRenameClose_() {
    this.renaming_ = null;
  }

  protected onRemoveClick_(e: Event) {
    this.added_ = '';
    this.notTold_ = '';
    this.removing_ = this.computer_(e);
  }

  protected onRemoveConfirmClick_() {
    if (this.removing_) {
      sendWithPromise<{name: string, told: boolean}>(
          'cloudMachinesRemove', this.removing_.id)
          .then(result => {
            if (!result.told) {
              this.notTold_ = result.name;
            }
          });
    }
    this.removing_ = null;
  }

  protected onRemoveCancelClick_() {
    this.removing_ = null;
  }

  // Also Escape, which closes without a button.
  protected onRemoveClose_() {
    this.removing_ = null;
  }

  protected onCloudSetUpClick_() {
    Router.getInstance().navigateTo(routes.LABS);
  }

  protected onTurnOnClick_() {
    chrome.send('cloudMachinesHostTurnOn');
  }

  protected onTurnOffClick_() {
    chrome.send('cloudMachinesHostTurnOff');
  }

  protected onAddBrowserClick_() {
    chrome.send('cloudMachinesHostAddBrowser');
  }

  protected onCancelCodeClick_() {
    chrome.send('cloudMachinesHostCancelCode');
  }

  protected onCopyLinkClick_() {
    const link = this.state_?.host?.code?.link;
    if (link) {
      navigator.clipboard.writeText(link);
    }
  }

  protected onRemoveBrowserClick_(e: Event) {
    const id = (e.currentTarget as HTMLElement).dataset['id'];
    this.removingBrowser_ =
        this.state_?.host?.browsers.find(b => b.id === id) || null;
  }

  protected onRemoveBrowserConfirmClick_() {
    if (this.removingBrowser_) {
      chrome.send(
          'cloudMachinesHostRemoveBrowser', [this.removingBrowser_.id]);
    }
    this.removingBrowser_ = null;
  }

  protected onRemoveBrowserCancelClick_() {
    this.removingBrowser_ = null;
  }

  // Also Escape, which closes without a button.
  protected onRemoveBrowserClose_() {
    this.removingBrowser_ = null;
  }

  // SettingsPlugin implementation. The Machines page is not searchable yet.
  searchContents(): Promise<SearchResult> {
    return Promise.resolve(
        {canceled: false, matchCount: 0, wasClearSearch: false});
  }
}

declare global {
  interface HTMLElementTagNameMap {
    'settings-machines-page': SettingsMachinesPageElement;
  }
}

customElements.define(
    SettingsMachinesPageElement.is, SettingsMachinesPageElement);

// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

/**
 * @fileoverview
 * 'settings-cloud-account-page' is the "CloudChromium account" section: the
 * signed-in email or a "Sign in" button, the system ID, the cloud sandbox
 * status, the "Sync open tabs" and "Show this profile on my other devices"
 * toggles, "Delete this profile's synced data", "Profiles on your account" and
 * "Sign out". It replaces Chromium's
 * Google sign-in section.
 */
import 'chrome://resources/cr_elements/cr_button/cr_button.js';
import 'chrome://resources/cr_elements/cr_dialog/cr_dialog.js';
import 'chrome://resources/cr_elements/cr_input/cr_input.js';
import 'chrome://resources/cr_elements/cr_toggle/cr_toggle.js';
import '../controls/settings_toggle_button.js';
import '../people_page/sync_controls.js';
import '../people_page/sync_encryption_options.js';
import '../settings_page/settings_section.js';

import {CrLitElement} from 'chrome://resources/lit/v3_0/lit.rollup.js';
import {getCss as getCrSharedStyle} from 'chrome://resources/cr_elements/cr_shared_style_lit.css.js';
import {WebUiListenerMixinLit} from 'chrome://resources/cr_elements/web_ui_listener_mixin_lit.js';

import type {SyncPrefs, SyncStatus} from '/shared/settings/people_page/sync_browser_proxy.js';
import {SyncBrowserProxyImpl} from '/shared/settings/people_page/sync_browser_proxy.js';

import {loadTimeData} from '../i18n_setup.js';
import {routes} from '../route.js';
import {RouteObserverMixinLit} from '../router.js';
import type {Route} from '../router.js';
import type {SearchResult} from '../search_settings.js';
import type {SettingsPlugin} from '../settings_main/settings_plugin.js';
import {getCss as getSettingsSharedLit} from '../settings_shared_lit.css.js';

import type {CloudAccountBrowserProxy, CloudAccountProfile, CloudAccountState} from './cloud_account_browser_proxy.js';
import {CloudAccountBrowserProxyImpl} from './cloud_account_browser_proxy.js';
import {getHtml} from './cloud_account_page.html.js';

const SettingsCloudAccountPageElementBase =
    RouteObserverMixinLit(WebUiListenerMixinLit(CrLitElement));

export class SettingsCloudAccountPageElement extends
    SettingsCloudAccountPageElementBase implements SettingsPlugin {
  static get is() {
    return 'settings-cloud-account-page';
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
      syncStatus_: {type: Object},
      syncPrefs_: {type: Object},
      existingPassphrase_: {type: String},
      passphraseFailed_: {type: Boolean},
      showDeleteDialog_: {type: Boolean},
      deleting_: {type: Boolean},
      deleteResult_: {type: String},
    };
  }

  protected accessor state_: CloudAccountState|null = null;
  protected accessor syncStatus_: SyncStatus|null = null;
  protected accessor syncPrefs_: SyncPrefs|null = null;
  protected accessor existingPassphrase_: string = '';
  protected accessor passphraseFailed_: boolean = false;
  // "Delete this profile's synced data": the confirmation dialog, whether the
  // account is deleting, and how the last attempt ended ('' until one did).
  protected accessor showDeleteDialog_: boolean = false;
  protected accessor deleting_: boolean = false;
  protected accessor deleteResult_: ''|'done'|'failed' = '';

  private syncBrowserProxy_ = SyncBrowserProxyImpl.getInstance();

  private browserProxy_: CloudAccountBrowserProxy =
      CloudAccountBrowserProxyImpl.getInstance();

  override connectedCallback() {
    super.connectedCallback();
    this.addWebUiListener(
        'cloud-account-changed', (state: CloudAccountState) => {
          this.state_ = state;
          this.refreshSync_();
        });
    // "Manage what you sync" reuses Chromium's sync controls, fed by the
    // people handler with the CloudChromium account.
    this.addWebUiListener(
        'sync-prefs-changed', (prefs: SyncPrefs) => {
          this.syncPrefs_ = prefs;
        });
    this.addWebUiListener(
        'sync-status-changed', (status: SyncStatus) => {
          this.syncStatus_ = status;
        });
    this.refresh_();
  }

  override currentRouteChanged(newRoute: Route) {
    // The sandbox status changes without a notification; look again whenever
    // the section is opened.
    if (newRoute === routes.CLOUD_ACCOUNT) {
      this.refresh_();
    }
  }

  private refresh_() {
    this.browserProxy_.getState().then((state) => {
      this.state_ = state;
      this.refreshSync_();
    });
  }

  private refreshSync_() {
    this.syncBrowserProxy_.getSyncStatus().then((status) => {
      this.syncStatus_ = status;
    });
    // Asks the browser to send the current sync preferences.
    this.syncBrowserProxy_.didNavigateToAccountSettingsPage();
  }

  protected showSyncControls_(): boolean {
    return this.isSignedIn_() && !!this.state_ && this.state_.linked &&
        !this.state_.syncEnded;
  }

  protected showSyncEnded_(): boolean {
    return this.isSignedIn_() && !!this.state_ && this.state_.linked &&
        this.state_.syncEnded;
  }

  protected onTurnOnProfileSyncClick_() {
    this.deleteResult_ = '';
    this.browserProxy_.turnOnProfileSync();
  }

  protected showExistingPassphrase_(): boolean {
    return this.showSyncControls_() && !!this.syncPrefs_ &&
        this.syncPrefs_.passphraseRequired;
  }

  protected onExistingPassphraseValueChanged_(e: CustomEvent<{value: string}>) {
    this.existingPassphrase_ = e.detail.value;
    this.passphraseFailed_ = false;
  }

  protected onExistingPassphraseKeypress_(e: KeyboardEvent) {
    if (e.key === 'Enter') {
      this.submitExistingPassphrase_();
    }
  }

  protected onSubmitExistingPassphraseClick_() {
    this.submitExistingPassphrase_();
  }

  private submitExistingPassphrase_() {
    if (!this.existingPassphrase_) {
      return;
    }
    this.syncBrowserProxy_.setDecryptionPassphrase(this.existingPassphrase_)
        .then((success) => {
          this.passphraseFailed_ = !success;
          if (success) {
            this.existingPassphrase_ = '';
          }
        });
  }

  protected onPassphraseChanged_() {
    // The new passphrase shows up through 'sync-prefs-changed'.
    this.syncBrowserProxy_.sendSyncPrefsChanged();
  }

  protected getExistingPassphraseLabel_(): string {
    return this.syncPrefs_ && this.syncPrefs_.encryptAllData ?
        loadTimeData.getString('existingPassphraseLabel') :
        '';
  }

  protected isSignedIn_(): boolean {
    return !!this.state_ && this.state_.signedIn;
  }

  protected isSigningIn_(): boolean {
    return !!this.state_ && this.state_.signInInProgress;
  }

  protected getSystemId_(): string {
    return this.state_ && this.state_.systemId ?
        this.state_.systemId :
        loadTimeData.getString('cloudAccountSystemIdNone');
  }

  protected getSandboxLabel_(): string {
    switch (this.state_ ? this.state_.sandbox.kind : 'none') {
      case 'running':
        return loadTimeData.getString('cloudAccountSandboxRunning');
      case 'waitlist':
        return loadTimeData.getString('cloudAccountSandboxWaitlist');
      case 'error':
        return loadTimeData.getString('cloudAccountSandboxError');
      default:
        return loadTimeData.getString('cloudAccountSandboxNone');
    }
  }

  protected getMessage_(): string {
    if (!this.state_) {
      return '';
    }
    if (this.state_.message) {
      return this.state_.message;
    }
    if (this.state_.signedIn && !this.state_.linked && this.state_.linkError) {
      return loadTimeData.getString('cloudAccountLinkFailed');
    }
    return '';
  }

  protected onSignInClick_() {
    this.browserProxy_.signIn();
  }

  protected onSignOutClick_() {
    this.browserProxy_.signOut();
  }

  protected getAccountProfiles_(): CloudAccountProfile[] {
    return this.state_ && this.state_.signedIn && this.state_.linked ?
        this.state_.accountProfiles :
        [];
  }

  protected onAddProfileClick_(e: Event) {
    const id = (e.currentTarget as HTMLElement).dataset['profileSyncId'];
    if (id) {
      this.browserProxy_.createProfile(id);
    }
  }

  protected onDeleteProfileDataClick_() {
    this.deleteResult_ = '';
    this.showDeleteDialog_ = true;
  }

  protected onCancelDeleteClick_() {
    if (!this.deleting_) {
      this.showDeleteDialog_ = false;
    }
  }

  protected onDeleteDialogClose_() {
    // Escape or the close button; not while the account is deleting.
    this.showDeleteDialog_ = false;
  }

  protected onConfirmDeleteClick_() {
    if (this.deleting_) {
      return;
    }
    this.deleting_ = true;
    this.deleteResult_ = '';
    this.browserProxy_.deleteProfileData().then((success) => {
      this.deleting_ = false;
      this.deleteResult_ = success ? 'done' : 'failed';
      if (success) {
        this.showDeleteDialog_ = false;
      }
    });
  }

  protected showAnalytics_(): boolean {
    return !!this.state_ && !!this.state_.analytics &&
        this.state_.analytics.available;
  }

  protected isAnalyticsBlocked_(): boolean {
    return !!this.state_ && !!this.state_.analytics &&
        this.state_.analytics.blocked;
  }

  protected isAnalyticsEnabled_(): boolean {
    return !!this.state_ && !!this.state_.analytics &&
        this.state_.analytics.enabled;
  }

  protected getAnalyticsPrivacyUrl_(): string {
    return this.state_ && this.state_.analytics ?
        this.state_.analytics.privacyUrl :
        '';
  }

  protected onAnalyticsToggleChange_(e: CustomEvent<boolean>) {
    this.browserProxy_.setAnalyticsEnabled(e.detail);
  }

  // SettingsPlugin implementation. The section is not searchable yet.
  searchContents(): Promise<SearchResult> {
    return Promise.resolve(
        {canceled: false, matchCount: 0, wasClearSearch: false});
  }
}

declare global {
  interface HTMLElementTagNameMap {
    'settings-cloud-account-page': SettingsCloudAccountPageElement;
  }
}

customElements.define(
    SettingsCloudAccountPageElement.is, SettingsCloudAccountPageElement);

// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import {html} from 'chrome://resources/lit/v3_0/lit.rollup.js';

import type {SettingsCloudAccountPageElement} from './cloud_account_page.js';

export function getHtml(this: SettingsCloudAccountPageElement) {
  // clang-format off
  return html`<!--_html_template_start_-->
<settings-section page-title="$i18n{cloudAccountPageTitle}"
    class="cr-centered-card-container">
  ${this.isSignedIn_() ? html`
    <div class="cr-row first" id="signedInRow">
      <div class="flex cr-padded-text">
        <div>$i18n{cloudAccountSignedInAs}</div>
        <div class="secondary" id="email">${this.state_!.email}</div>
      </div>
      <div class="separator"></div>
      <cr-button id="signOut" @click="${this.onSignOutClick_}">
        $i18n{cloudAccountSignOut}
      </cr-button>
    </div>
  ` : html`
    <div class="cr-row first" id="signedOutRow">
      <div class="flex cr-padded-text">
        <div id="signedOutTitle">$i18n{cloudAccountSignedOut}</div>
        <div class="secondary">
          ${this.isSigningIn_() ?
            html`$i18n{cloudAccountSigningIn}` :
            html`$i18n{cloudAccountSignedOutDescription}`}
        </div>
      </div>
      <div class="separator"></div>
      <cr-button class="action-button" id="signIn"
          ?disabled="${this.isSigningIn_()}"
          @click="${this.onSignInClick_}">
        $i18n{cloudAccountSignIn}
      </cr-button>
    </div>
  `}
  ${this.getMessage_() ? html`
    <div class="cr-row">
      <div class="flex cr-padded-text">
        <div class="secondary" id="message">${this.getMessage_()}</div>
      </div>
    </div>
  ` : ''}
  <div class="cr-row hr">
    <div class="flex cr-padded-text">
      <div>$i18n{cloudAccountSystemId}</div>
      <div class="secondary" id="systemId">${this.getSystemId_()}</div>
    </div>
  </div>
  <div class="cr-row">
    <div class="flex cr-padded-text">
      <div>$i18n{cloudAccountSandbox}</div>
      <div class="secondary" id="sandbox">${this.getSandboxLabel_()}</div>
    </div>
  </div>
  <settings-toggle-button
      id="tabSync"
      class="hr"
      pref-key="cloud_chrome.tab_sync_enabled"
      label="$i18n{cloudAccountTabSync}"
      sub-label="$i18n{cloudAccountTabSyncDescription}">
  </settings-toggle-button>
  <settings-toggle-button
      id="profileSync"
      class="hr"
      pref-key="cloud_chrome.profile_sync_enabled"
      label="$i18n{cloudAccountProfileSync}"
      sub-label="$i18n{cloudAccountProfileSyncDescription}">
  </settings-toggle-button>
  ${this.showSyncEnded_() ? html`
    <div class="cr-row hr" id="syncEndedRow">
      <div class="flex cr-padded-text">
        <div>$i18n{cloudAccountSyncEnded}</div>
        <div class="secondary">$i18n{cloudAccountSyncEndedDescription}</div>
        ${this.deleteResult_ === 'done' ? html`
          <div class="secondary" id="deleteProfileDataDone" role="status">
            $i18n{cloudAccountDeleteProfileDataDone}
          </div>` : ''}
      </div>
      <cr-button class="action-button" id="turnOnProfileSync"
          @click="${this.onTurnOnProfileSyncClick_}">
        $i18n{cloudAccountTurnOnProfileSync}
      </cr-button>
    </div>
  ` : ''}
  ${this.showSyncControls_() ? html`
    <div class="cr-row hr" id="deleteProfileDataRow">
      <div class="flex cr-padded-text">
        <div>$i18n{cloudAccountDeleteProfileData}</div>
        <div class="secondary">$i18n{cloudAccountDeleteProfileDataDescription}</div>
      </div>
      <cr-button id="deleteProfileData"
          @click="${this.onDeleteProfileDataClick_}">
        $i18n{cloudAccountDeleteProfileDataButton}
      </cr-button>
    </div>
  ` : ''}
  ${this.showDeleteDialog_ ? html`
    <cr-dialog id="deleteProfileDataDialog" show-on-attach
        @close="${this.onDeleteDialogClose_}">
      <div slot="title">$i18n{cloudAccountDeleteProfileDataTitle}</div>
      <div slot="body">
        <div id="deleteProfileDataBody">
          $i18n{cloudAccountDeleteProfileDataBody}
        </div>
        ${this.deleteResult_ === 'failed' ? html`
          <div id="deleteProfileDataFailed" role="alert">
            $i18n{cloudAccountDeleteProfileDataFailed}
          </div>` : ''}
      </div>
      <div slot="button-container">
        <cr-button class="cancel-button" id="cancelDeleteProfileData"
            ?disabled="${this.deleting_}"
            @click="${this.onCancelDeleteClick_}">
          $i18n{cancel}
        </cr-button>
        <cr-button class="action-button" id="confirmDeleteProfileData"
            ?disabled="${this.deleting_}"
            @click="${this.onConfirmDeleteClick_}">
          ${this.deleting_ ?
              html`$i18n{cloudAccountDeleteProfileDataDeleting}` :
              html`$i18n{cloudAccountDeleteProfileDataConfirm}`}
        </cr-button>
      </div>
    </cr-dialog>
  ` : ''}
  ${this.showAnalytics_() ? html`
    <div class="cr-row hr" id="analyticsHeader">
      <div class="flex cr-padded-text">
        <h2 class="cr-title-text">$i18n{cloudAnalyticsTitle}</h2>
      </div>
    </div>
    <div class="cr-row" id="analyticsRow">
      <div class="flex cr-padded-text">
        <div id="analyticsLabel">$i18n{cloudAnalyticsToggle}</div>
        <div class="secondary" id="analyticsDescription">
          ${this.isAnalyticsBlocked_() ?
            html`$i18n{cloudAnalyticsBlocked}` :
            html`$i18n{cloudAnalyticsDescription}`}
        </div>
        ${this.getAnalyticsPrivacyUrl_() ? html`
          <a id="analyticsPrivacyLink" class="secondary" target="_blank"
              rel="noopener noreferrer"
              href="${this.getAnalyticsPrivacyUrl_()}">
            $i18n{cloudAnalyticsLink}
          </a>
        ` : ''}
      </div>
      <div class="separator"></div>
      <cr-toggle id="analyticsToggle" aria-labelledby="analyticsLabel"
          .checked="${this.isAnalyticsEnabled_()}"
          ?disabled="${this.isAnalyticsBlocked_()}"
          @change="${this.onAnalyticsToggleChange_}">
      </cr-toggle>
    </div>
  ` : ''}
  ${this.getAccountProfiles_().length > 0 ? html`
    <div class="cr-row hr" id="profilesOnAccount">
      <div class="flex cr-padded-text">
        <div>$i18n{cloudAccountProfilesOnAccount}</div>
        <div class="secondary">
          $i18n{cloudAccountProfilesOnAccountDescription}
        </div>
      </div>
    </div>
    ${this.getAccountProfiles_().map(item => html`
      <div class="cr-row account-profile">
        <div class="flex cr-padded-text">
          <div class="account-profile-name">${item.name}</div>
        </div>
        <cr-button class="add-profile"
            data-profile-sync-id="${item.profileSyncId}"
            @click="${this.onAddProfileClick_}">
          $i18n{cloudAccountAddProfile}
        </cr-button>
      </div>
    `)}
  ` : ''}
  ${this.showSyncControls_() ? html`
    <div class="cr-row hr" id="syncHeader">
      <div class="flex cr-padded-text">
        <h2 class="cr-title-text">$i18n{cloudAccountSyncTitle}</h2>
        <div class="secondary">$i18n{cloudAccountSyncDescription}</div>
      </div>
    </div>
    ${this.showExistingPassphrase_() ? html`
      <div id="existingPassphrase" class="list-frame">
        <div class="list-item">
          <div class="start cr-padded-text">
            <div>$i18n{existingPassphraseTitle}</div>
            <div class="secondary">$i18n{cloudAccountPassphraseNeeded}</div>
          </div>
        </div>
        <div class="list-item">
          <cr-input id="existingPassphraseInput" type="password"
              .value="${this.existingPassphrase_}"
              ?invalid="${this.passphraseFailed_}"
              @value-changed="${this.onExistingPassphraseValueChanged_}"
              placeholder="$i18n{passphrasePlaceholder}"
              error-message="$i18n{incorrectPassphraseError}"
              @keypress="${this.onExistingPassphraseKeypress_}">
            <cr-button id="submitExistingPassphrase" slot="suffix"
                @click="${this.onSubmitExistingPassphraseClick_}"
                class="action-button" ?disabled="${!this.existingPassphrase_}">
              $i18n{submitPassphraseButton}
            </cr-button>
          </cr-input>
        </div>
      </div>
    ` : ''}
    <settings-sync-controls id="syncControls"
        .syncStatus="${this.syncStatus_}"
        .syncPrefs="${this.syncPrefs_ ?? undefined}">
    </settings-sync-controls>
    <div class="cr-row hr" id="encryptionHeader">
      <div class="flex cr-padded-text">
        <h2 class="cr-title-text">$i18n{cloudAccountEncryptionTitle}</h2>
        <div class="secondary">$i18n{cloudAccountEncryptionDescription}</div>
      </div>
    </div>
    <settings-sync-encryption-options id="encryptionOptions"
        .syncStatus="${this.syncStatus_}" .syncPrefs="${this.syncPrefs_}"
        .existingPassphraseLabel="${this.getExistingPassphraseLabel_()}"
        @passphrase-changed="${this.onPassphraseChanged_}">
    </settings-sync-encryption-options>
  ` : ''}
</settings-section>
<!--_html_template_end_-->`;
  // clang-format on
}

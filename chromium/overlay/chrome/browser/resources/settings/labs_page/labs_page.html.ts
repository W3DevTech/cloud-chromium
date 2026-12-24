// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import {html} from 'chrome://resources/lit/v3_0/lit.rollup.js';

import type {SettingsLabsPageElement} from './labs_page.js';

export function getHtml(this: SettingsLabsPageElement) {
  return html`<!--_html_template_start_-->
<settings-section page-title="$i18n{labsPageTitle}"
    class="cr-centered-card-container">
  <div class="cr-row first">
    <div class="flex cr-padded-text">
      <div class="secondary">$i18n{labsCloudBrowsingDescription}</div>
    </div>
  </div>
  <settings-toggle-button
      class="hr"
      pref-key="cloud_chrome.browsing_enabled"
      label="$i18n{labsCloudBrowsingTitle}">
  </settings-toggle-button>
  <div class="cr-row hr">
    <div class="flex cr-padded-text">
      <div class="secondary">$i18n{labsCloudBrowsingWhatOn}</div>
    </div>
  </div>
  <div class="cr-row">
    <div class="flex cr-padded-text">
      <div class="secondary">$i18n{labsCloudBrowsingNotYet}</div>
    </div>
  </div>
  <div class="cr-row">
    <div class="flex cr-padded-text">
      <div class="secondary">
        <a href="https://cloudchromium.w3dev.app/get-started/"
            target="_blank" rel="noopener">$i18n{labsCloudBrowsingDocsLink}</a>
        &nbsp;&nbsp;
        <a href="chrome://cloud-chrome-status"
            >$i18n{labsCloudBrowsingStatusLink}</a>
        &nbsp;&nbsp;
        <a id="welcomeGuideLink" href="chrome://cloud-chrome-onboarding/"
            @click="${this.onWelcomeGuideClick_}"
            >$i18n{labsWelcomeGuideLink}</a>
      </div>
    </div>
  </div>
</settings-section>
${this.showLocalAgents_() ? html`
<settings-section page-title="$i18n{localAgentsTitle}"
    class="cr-centered-card-container">
  <settings-toggle-button
      id="localAgentsToggle"
      class="first"
      pref-key="cloud_chrome.local_agent_enabled"
      label="$i18n{localAgentsSwitch}"
      sub-label="$i18n{localAgentsDescription}">
  </settings-toggle-button>
  <div class="cr-row">
    <div class="flex cr-padded-text">
      <div class="secondary" id="localAgentsWarning">
        $i18n{localAgentsWarning}
      </div>
    </div>
  </div>
  <div class="cr-row">
    <div class="flex cr-padded-text">
      <div id="localAgentsProfileLabel">$i18n{localAgentsProfileLabel}</div>
      <div class="secondary" id="localAgentsProfileNote">
        ${this.localAgents_?.sharedProfile ?
            html`$i18n{localAgentsSharedNote}` :
            html`$i18n{localAgentsNewProfileNote}`}
      </div>
    </div>
    <select class="md-select" id="localAgentsProfile"
        aria-labelledby="localAgentsProfileLabel"
        @change="${this.onAgentProfileChange_}">
      <option value="" ?selected="${!this.localAgents_?.sharedProfile}">
        $i18n{localAgentsNewProfile}
      </option>
      ${(this.localAgents_?.profiles ?? []).map(item => html`
        <option value="${item.id}"
            ?selected="${item.id === this.localAgents_?.sharedProfile}">
          ${item.name}
        </option>`)}
    </select>
  </div>
  ${this.localAgents_?.status ? html`
    <div class="cr-row">
      <div class="flex cr-padded-text">
        <div class="secondary" id="localAgentsStatus" role="status">
          ${this.localAgents_.status}
        </div>
      </div>
    </div>` : ''}
  ${this.profileToShare_ ? html`
    <cr-dialog id="localAgentsShareDialog" show-on-attach
        @close="${this.onShareDialogClose_}">
      <div slot="title">${this.getShareTitle_()}</div>
      <div slot="body">$i18n{localAgentsShareBody}</div>
      <div slot="button-container">
        <cr-button class="cancel-button" id="localAgentsShareCancel"
            @click="${this.onShareCancelClick_}">
          $i18n{cancel}
        </cr-button>
        <cr-button class="action-button" id="localAgentsShareConfirm"
            @click="${this.onShareConfirmClick_}">
          $i18n{localAgentsShareConfirm}
        </cr-button>
      </div>
    </cr-dialog>` : ''}
</settings-section>` : ''}
<!--_html_template_end_-->`;
}

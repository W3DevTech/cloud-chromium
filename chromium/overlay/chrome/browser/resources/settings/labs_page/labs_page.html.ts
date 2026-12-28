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
  <div class="cr-row hr">
    <div class="flex cr-padded-text">
      <div>Agent password vault</div>
      <div class="secondary">Review, change or remove this profile’s saved
        logins in Password Manager. Each agent fill requires your approval.
        One-time codes are never saved.</div>
    </div>
    <a href="chrome://password-manager/passwords" target="_blank"
        rel="noopener">Manage passwords</a>
  </div>
  ${this.localAgents_?.enabled ? html`
    <div class="cr-row">
      <div class="flex cr-padded-text">
        <div id="localAgentsListTitle">$i18n{localAgentsListTitle}</div>
        <div class="secondary">$i18n{localAgentsListNote}</div>
      </div>
    </div>
    ${this.localAgents_.profiles.map(item => html`
      <div class="cr-row">
        <img src="${item.avatar}" alt="" width="20" height="20"
            style="border-radius: 50%; margin-inline-end: 12px">
        <div class="flex cr-padded-text">
          <div>${item.name}</div>
          <div class="secondary" id="agentNote-${item.id}">${item.note}</div>
        </div>
        <cr-toggle id="agentSwitch-${item.id}" data-id="${item.id}"
            aria-label="${item.switchLabel}" ?checked="${item.allowed}"
            ?disabled="${item.blocked}"
            @change="${this.onAgentSwitchChange_}">
        </cr-toggle>
      </div>`)}` : ''}
  ${this.localAgents_?.status ? html`
    <div class="cr-row">
      <div class="flex cr-padded-text">
        <div class="secondary" id="localAgentsStatus" role="status">
          ${this.localAgents_.status}
        </div>
      </div>
    </div>` : ''}
  ${this.localAgents_?.enabled || this.localAgents_?.activity.length ? html`
    <div class="cr-row">
      <div class="flex cr-padded-text">
        <div id="localAgentsActivityTitle">$i18n{localAgentsActivityTitle}</div>
        <div class="secondary">$i18n{localAgentsActivityNote}</div>
      </div>
      ${this.localAgents_.activity.length ? html`
        <cr-button id="localAgentsActivityClear"
            @click="${this.onClearActivityClick_}">
          $i18n{localAgentsActivityClear}
        </cr-button>` : ''}
    </div>
    ${this.localAgents_.activity.length ? html`
      <div id="localAgentsActivity" role="list" tabindex="0"
          aria-labelledby="localAgentsActivityTitle"
          style="max-height: 320px; overflow-y: auto">
        ${this.localAgents_.activity.map(item => html`
          <div class="cr-row" role="listitem">
            <div class="secondary"
                style="min-width: 72px; margin-inline-end: 12px">
              ${item.time}
            </div>
            <div class="flex cr-padded-text"
                style="min-width: 0; overflow-wrap: anywhere">
              <div>${item.what}</div>
              <div class="secondary">${item.where}</div>
            </div>
          </div>`)}
      </div>` : html`
      <div class="cr-row">
        <div class="flex cr-padded-text secondary"
            id="localAgentsActivityEmpty" role="status" tabindex="-1">
          $i18n{localAgentsActivityEmpty}
        </div>
      </div>`}` : ''}
  ${this.profileToAllow_ ? html`
    <cr-dialog id="localAgentsAllowDialog" show-on-attach
        @close="${this.onAllowDialogClose_}">
      <div slot="title">${this.profileToAllow_.confirmTitle}</div>
      <div slot="body">
        <p>$i18n{localAgentsConfirmBody}</p>
        <p>$i18n{localAgentsConfirmBodyMore}</p>
      </div>
      <div slot="button-container">
        <cr-button class="cancel-button" id="localAgentsAllowCancel"
            @click="${this.onAllowCancelClick_}">
          $i18n{cancel}
        </cr-button>
        <cr-button class="action-button" id="localAgentsAllowConfirm"
            @click="${this.onAllowConfirmClick_}">
          $i18n{localAgentsConfirm}
        </cr-button>
      </div>
    </cr-dialog>` : ''}
</settings-section>` : ''}
<!--_html_template_end_-->`;
}

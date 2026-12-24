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
<!--_html_template_end_-->`;
}

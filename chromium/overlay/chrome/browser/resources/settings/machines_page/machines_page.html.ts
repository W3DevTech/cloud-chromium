// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import {html} from 'chrome://resources/lit/v3_0/lit.rollup.js';

import type {SettingsMachinesPageElement} from './machines_page.js';

export function getHtml(this: SettingsMachinesPageElement) {
  return html`<!--_html_template_start_-->
<settings-section page-title="$i18n{machinesPageTitle}"
    class="cr-centered-card-container">
  <div class="cr-row first">
    <div class="flex cr-padded-text">
      <div class="secondary">$i18n{machinesDescription}</div>
    </div>
  </div>
  ${this.state_?.refusal ? html`
    <div class="cr-row">
      <div class="flex cr-padded-text" id="machinesRefusal" role="alert">
        ${this.state_.refusal}
      </div>
    </div>` : ''}
  ${this.state_ && !this.state_.computers.length ? html`
    <div class="cr-row">
      <div class="flex cr-padded-text secondary" id="machinesNone">
        $i18n{machinesNone}
      </div>
    </div>` : ''}
  <div id="machines" role="list">
    ${this.state_?.computers.map(item => html`
      <div class="cr-row computer" role="listitem" data-id="${item.id}"
          data-state="${item.state}">
        <cr-icon icon="cr:computer" style="margin-inline-end: 16px"></cr-icon>
        <div class="flex cr-padded-text" style="min-width: 0">
          <div class="name" style="overflow-wrap: anywhere">${item.name}</div>
          <div class="secondary status">
            ${item.label} &middot; ${item.address}
          </div>
          ${item.detail ? html`
            <div class="secondary detail">${item.detail}</div>` : ''}
        </div>
        <cr-button class="rename" data-id="${item.id}"
            aria-label="$i18n{machinesRename} ${item.name}"
            @click="${this.onRenameClick_}">
          $i18n{machinesRename}
        </cr-button>
        <cr-button class="remove" data-id="${item.id}"
            style="margin-inline-start: 8px"
            aria-label="$i18n{machinesRemove} ${item.name}"
            @click="${this.onRemoveClick_}">
          $i18n{machinesRemove}
        </cr-button>
      </div>`)}
  </div>
  ${this.added_ ? html`
    <div class="cr-row">
      <div class="flex cr-padded-text" id="machinesAdded" role="status">
        ${this.title_('machinesAdded', this.added_)}
      </div>
    </div>` : ''}
  ${this.notTold_ ? html`
    <div class="cr-row">
      <div class="flex cr-padded-text" id="machinesNotTold" role="alert">
        ${this.title_('machinesNotTold', this.notTold_)}
      </div>
    </div>` : ''}
  <div class="cr-row" id="machinesCloud">
    <div class="flex cr-padded-text">
      <div>$i18n{machinesCloud}</div>
      <div class="secondary">
        ${this.state_?.cloudBrowsing ? html`$i18n{machinesCloudOn}` :
                                 html`$i18n{machinesCloudOff}`}
      </div>
    </div>
    ${this.state_?.cloudBrowsing ? html`
      <a id="machinesCloudStatus" href="chrome://cloud-chrome-status"
          target="_blank">$i18n{machinesCloudStatus}</a>` : html`
      <cr-button id="machinesCloudSetUp" @click="${this.onCloudSetUpClick_}">
        $i18n{machinesCloudSetUp}
      </cr-button>`}
  </div>
  <div class="cr-row">
    <div class="flex cr-padded-text">
      <div class="secondary">$i18n{machinesHowTo}</div>
    </div>
    <cr-button class="action-button" id="machinesAdd"
        ?disabled="${!this.state_ || !!this.state_.refusal}"
        @click="${this.onAddClick_}">
      $i18n{machinesAdd}
    </cr-button>
  </div>
</settings-section>
${this.state_?.host ? html`
<settings-section page-title="$i18n{machinesHostTitle}"
    class="cr-centered-card-container">
  ${!this.state_.host.known ? html`
    <div class="cr-row first">
      <div class="flex cr-padded-text secondary">
        $i18n{machinesHostChecking}
      </div>
    </div>` : html`${!this.state_.host.hasProgram ? html`
    <div class="cr-row first">
      <div class="flex cr-padded-text" id="machinesHostNoProgram">
        $i18n{machinesHostNoProgram}
      </div>
    </div>` : html`
    <div class="cr-row first">
      <div class="flex cr-padded-text">
        <div id="machinesHostState" role="status">
          ${this.hostStateText_()}
        </div>
        <div class="secondary">$i18n{machinesHostDescription}</div>
      </div>
      ${this.state_.host.running ? html`
        <cr-button id="machinesHostTurnOff"
            ?disabled="${!!this.state_.host.busy}"
            @click="${this.onTurnOffClick_}">
          $i18n{machinesHostTurnOff}
        </cr-button>` : html`
        <cr-button id="machinesHostTurnOn" class="action-button"
            ?disabled="${!!this.state_.host.busy}"
            @click="${this.onTurnOnClick_}">
          $i18n{machinesHostTurnOn}
        </cr-button>`}
    </div>
    <div class="cr-row">
      <div class="flex cr-padded-text">
        <div class="secondary" id="machinesHostWarning">
          $i18n{machinesHostWarning}
        </div>
        <div class="secondary">$i18n{machinesHostNotes}</div>
      </div>
    </div>
    ${this.state_.host.busy === 'turningOn' &&
        this.state_.host.steps.length ? html`
      <div class="cr-row">
        <div class="flex cr-padded-text secondary" id="machinesHostSteps">
          ${this.state_.host.steps.map(item => html`<div>${item}</div>`)}
        </div>
      </div>` : ''}
    ${this.state_.host.problems.length ? html`
      <div class="cr-row">
        <div class="flex cr-padded-text" id="machinesHostProblems" role="alert"
            style="min-width: 0">
          <div>$i18n{machinesHostProblem}</div>
          ${this.state_.host.problems.map(item => html`
            <div class="secondary"
                style="white-space: pre-wrap; overflow-wrap: anywhere;
                    user-select: text">${item}</div>`)}
        </div>
      </div>` : ''}
    ${this.state_.host.code ? html`
      <div class="cr-row">
        <div class="flex cr-padded-text" id="machinesHostCode"
            style="min-width: 0">
          <div>$i18n{machinesHostLinkTitle}</div>
          <div class="secondary" id="machinesHostLinkHelp">
            ${this.title_(
                'machinesHostLinkHelp', this.state_.host.code.expires)}
          </div>
          <code id="machinesHostLink"
              style="display: block; margin: 8px 0; overflow-wrap: anywhere;
                  user-select: all">${this.state_.host.code.link}</code>
          <div>$i18n{machinesHostCodeLabel}
            <code style="user-select: all">${this.state_.host.code.code}</code>
          </div>
          <div class="secondary">
            ${this.hostTyped_(
                this.state_.host.code.address, this.state_.host.code.id)}
          </div>
          <div style="margin-top: 8px">
            <cr-button id="machinesHostCopy" @click="${this.onCopyLinkClick_}">
              $i18n{machinesHostCopy}
            </cr-button>
            <cr-button id="machinesHostCancel"
                @click="${this.onCancelCodeClick_}">
              $i18n{cancel}
            </cr-button>
          </div>
        </div>
      </div>` : ''}
    ${this.state_.host.paired ? html`
      <div class="cr-row">
        <div class="flex cr-padded-text" id="machinesHostPaired" role="status">
          ${this.title_('machinesHostPaired', this.state_.host.paired)}
        </div>
      </div>` : ''}
    <div class="cr-row">
      <div class="flex cr-padded-text">
        <div>$i18n{machinesHostBrowsers}</div>
        ${!this.state_.host.browsers.length ? html`
          <div class="secondary" id="machinesHostNoBrowsers">
            $i18n{machinesHostNoBrowsers}
          </div>` : ''}
      </div>
      ${this.state_.host.running && !this.state_.host.code ? html`
        <cr-button id="machinesHostAddBrowser"
            ?disabled="${!!this.state_.host.busy}"
            @click="${this.onAddBrowserClick_}">
          $i18n{machinesHostAddBrowser}
        </cr-button>` : ''}
    </div>
    <div role="list">
      ${this.state_.host.browsers.map(item => html`
        <div class="cr-row browser" role="listitem" data-id="${item.id}">
          <div class="flex cr-padded-text" style="min-width: 0">
            <div class="name" style="overflow-wrap: anywhere">${item.name}</div>
            <div class="secondary">${item.detail}</div>
          </div>
          <cr-button class="remove" data-id="${item.id}"
              ?disabled="${this.removeBrowserDisabled_()}"
              aria-label="$i18n{machinesRemove} ${item.name}"
              @click="${this.onRemoveBrowserClick_}">
            $i18n{machinesRemove}
          </cr-button>
        </div>`)}
    </div>`}`}
</settings-section>` : ''}
${this.adding_ ? html`
  <cr-dialog id="machinesAddDialog" show-on-attach @close="${this.onAddClose_}">
    <div slot="title">
      ${this.adding_.step === 'confirm' ? html`$i18n{machinesConfirmTitle}` :
                                    html`$i18n{machinesAdd}`}
    </div>
    <div slot="body">
      ${this.adding_.step === 'confirm' ? html`
        <div id="machinesOffer" style="overflow-wrap: anywhere">
          <strong>${this.adding_.offer!.name}</strong> &middot;
          ${this.adding_.offer!.address}
        </div>
        <p>$i18n{machinesConfirmBody}</p>
        ${this.adding_.offer!.known ? html`
          <p>$i18n{machinesConfirmKnown}</p>` : ''}
        ${this.adding_.offer!.id ? html`
          <p id="machinesOfferId">
            ${this.title_('machinesConfirmId', this.adding_.offer!.id)}
          </p>` : ''}` : html`
        <p>$i18n{machinesAddHelp} <code>cloudchromium pair</code></p>
        ${this.adding_.step === 'link' ? html`
          <cr-input id="machineLink" type="text" spellcheck="false" autofocus
              label="$i18n{machinesLink}" @keydown="${this.onAddKeydown_}">
          </cr-input>` : html`
          <cr-input id="machineAddress" type="text" spellcheck="false" autofocus
              label="$i18n{machinesAddress}" @keydown="${this.onAddKeydown_}">
          </cr-input>
          <cr-input id="machineCode" type="text" spellcheck="false"
              label="$i18n{machinesCode}" @keydown="${this.onAddKeydown_}">
          </cr-input>`}
        <a id="machinesTyped" href="#" @click="${this.onTypedClick_}">
          ${this.adding_.step === 'link' ? html`$i18n{machinesUseAddress}` :
                                     html`$i18n{machinesUseLink}`}
        </a>`}
      ${this.adding_.waiting ? html`
        <p class="secondary" role="status">$i18n{machinesConnecting}</p>` : ''}
      ${this.adding_.error ? html`
        <p id="machinesAddError" role="alert">${this.adding_.error}</p>` : ''}
    </div>
    <div slot="button-container">
      <cr-button class="cancel-button" id="machinesAddCancel"
          @click="${this.onAddCancelClick_}">
        ${this.adding_.step === 'confirm' && !this.adding_.expired ?
            html`$i18n{machinesNotMine}` : html`$i18n{cancel}`}
      </cr-button>
      ${this.adding_.expired ? html`
        <cr-button class="action-button" id="machinesNewLink"
            @click="${this.onNewLinkClick_}">
          $i18n{machinesNewLink}
        </cr-button>` : html`${this.adding_.step === 'confirm' ? html`
        <cr-button class="action-button" id="machinesPair"
            ?disabled="${this.adding_.waiting}" @click="${this.onPairClick_}">
          ${this.adding_.error ? html`$i18n{machinesTryAgain}` :
                                 html`$i18n{machinesPair}`}
        </cr-button>` : html`
        <cr-button class="action-button" id="machinesContinue"
            ?disabled="${this.adding_.waiting}"
            @click="${this.onContinueClick_}">
          ${this.adding_.error ? html`$i18n{machinesTryAgain}` :
                                 html`$i18n{machinesContinue}`}
        </cr-button>`}`}
    </div>
  </cr-dialog>` : ''}
${this.renaming_ ? html`
  <cr-dialog id="machinesRenameDialog" show-on-attach
      @close="${this.onRenameClose_}">
    <div slot="title">$i18n{machinesRenameTitle}</div>
    <div slot="body">
      <cr-input id="machineName" type="text" spellcheck="false" autofocus
          maxlength="64" label="$i18n{machinesName}"
          value="${this.renaming_.name}" @keydown="${this.onRenameKeydown_}">
      </cr-input>
    </div>
    <div slot="button-container">
      <cr-button class="cancel-button"
          @click="${this.onRenameCancelClick_}">
        $i18n{cancel}
      </cr-button>
      <cr-button class="action-button" id="machinesRenameSave"
          @click="${this.onRenameSaveClick_}">
        $i18n{save}
      </cr-button>
    </div>
  </cr-dialog>` : ''}
${this.removing_ ? html`
  <cr-dialog id="machinesRemoveDialog" show-on-attach
      @close="${this.onRemoveClose_}">
    <div slot="title">
      ${this.title_('machinesRemoveTitle', this.removing_.name)}
    </div>
    <div slot="body">$i18n{machinesRemoveBody}</div>
    <div slot="button-container">
      <cr-button class="cancel-button"
          @click="${this.onRemoveCancelClick_}">
        $i18n{cancel}
      </cr-button>
      <cr-button class="action-button" id="machinesRemoveConfirm"
          @click="${this.onRemoveConfirmClick_}">
        $i18n{machinesRemove}
      </cr-button>
    </div>
  </cr-dialog>` : ''}
${this.removingBrowser_ ? html`
  <cr-dialog id="machinesRemoveBrowserDialog" show-on-attach
      @close="${this.onRemoveBrowserClose_}">
    <div slot="title">
      ${this.title_('machinesRemoveTitle', this.removingBrowser_.name)}
    </div>
    <div slot="body">$i18n{machinesHostRemoveBody}</div>
    <div slot="button-container">
      <cr-button class="cancel-button"
          @click="${this.onRemoveBrowserCancelClick_}">
        $i18n{cancel}
      </cr-button>
      <cr-button class="action-button" id="machinesRemoveBrowserConfirm"
          @click="${this.onRemoveBrowserConfirmClick_}">
        $i18n{machinesRemove}
      </cr-button>
    </div>
  </cr-dialog>` : ''}
<!--_html_template_end_-->`;
}

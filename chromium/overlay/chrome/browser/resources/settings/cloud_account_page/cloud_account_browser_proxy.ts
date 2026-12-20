// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

/**
 * @fileoverview A helper object used by the "CloudChromium account" section
 * to talk to the browser (see cloud_account_handler.cc).
 */

// clang-format off
import {sendWithPromise} from 'chrome://resources/js/cr.js';
// clang-format on

export interface CloudAccountSandbox {
  // 'none' before a sandbox was requested, then 'running', 'waitlist' or
  // 'error'.
  kind: 'none'|'running'|'waitlist'|'error';
  message: string;
}

// A profile of the account that this install does not have yet.
export interface CloudAccountProfile {
  profileSyncId: string;
  name: string;
  avatarIndex: number;
}

// Usage statistics. Off until the person turns it on. The browser never sends
// the random id here, only whether the switch is on.
export interface CloudAnalyticsState {
  // The service is running in this browser.
  available: boolean;
  enabled: boolean;
  // This launch is an automation or test run (or opted out by flag or
  // environment). It never sends, and the switch cannot be turned on.
  blocked: boolean;
  // The privacy page that lists everything that is counted.
  privacyUrl: string;
}

export interface CloudAccountState {
  // False when the browser has no account service (for example in a guest
  // session).
  available: boolean;
  signedIn: boolean;
  email: string;
  displayName: string;
  linked: boolean;
  linkError: string;
  signInInProgress: boolean;
  // Why the last sign-in or sign-out failed; empty otherwise.
  message: string;
  systemId: string;
  sandbox: CloudAccountSandbox;
  // "Profiles on your account": the account's profiles not yet on this device.
  accountProfiles: CloudAccountProfile[];
  // This profile's synced data was deleted from the account: it does not sync
  // until the person turns sync on again.
  syncEnded: boolean;
  analytics: CloudAnalyticsState;
}

export interface CloudAccountBrowserProxy {
  // Gets the current state. Later changes arrive on the
  // 'cloud-account-changed' WebUI listener.
  getState(): Promise<CloudAccountState>;

  // Opens the sign-in page in a new tab. The outcome arrives as a state
  // change.
  signIn(): void;

  signOut(): void;

  // Creates a local profile for the account profile `profileSyncId` and opens
  // it. The result arrives as a state change.
  createProfile(profileSyncId: string): void;

  // Turns anonymous usage statistics on or off. Off deletes the random id.
  setAnalyticsEnabled(enabled: boolean): void;

  // Deletes everything this profile stored on the account. Resolves to true
  // when it is gone, false when it could not be deleted (the profile keeps
  // syncing as before).
  deleteProfileData(): Promise<boolean>;

  // Turns sync on again for a profile whose synced data was deleted. It then
  // syncs from nothing. The result arrives as a state change.
  turnOnProfileSync(): void;
}

export class CloudAccountBrowserProxyImpl implements CloudAccountBrowserProxy {
  getState() {
    return sendWithPromise<CloudAccountState>('cloudAccountGetState');
  }

  signIn() {
    chrome.send('cloudAccountSignIn');
  }

  signOut() {
    chrome.send('cloudAccountSignOut');
  }

  createProfile(profileSyncId: string) {
    chrome.send('cloudAccountCreateProfile', [profileSyncId]);
  }

  setAnalyticsEnabled(enabled: boolean) {
    chrome.send('cloudAnalyticsSetEnabled', [enabled]);
  }

  deleteProfileData() {
    return sendWithPromise<boolean>('cloudAccountDeleteProfileData');
  }

  turnOnProfileSync() {
    chrome.send('cloudAccountTurnOnProfileSync');
  }

  static getInstance(): CloudAccountBrowserProxy {
    return instance || (instance = new CloudAccountBrowserProxyImpl());
  }

  static setInstance(obj: CloudAccountBrowserProxy) {
    instance = obj;
  }
}

let instance: CloudAccountBrowserProxy|null = null;

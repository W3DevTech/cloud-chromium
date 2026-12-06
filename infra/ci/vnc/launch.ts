#!/usr/bin/env bun
/**
 * Launch the fork headful with a throwaway profile and keep it running until
 * it exits or this process is signalled. Used by the live session, where a
 * person (not the tour driver) operates the browser over VNC.
 *
 * Environment: CLOUD_CHROME_TEST_CHROME_BINARY, VNC_RUN_DIR, VNC_COMMAND_BAR,
 * VNC_FIXTURE_DIR (optional). The browser's stderr goes to RUN_DIR/chrome.log.
 */
import { mkdirSync } from "node:fs";
import { homedir } from "node:os";
import { join, resolve } from "node:path";
import { BrowserProcess, binaryHasFeature, COMMAND_BAR_FEATURE } from "./lib/chrome";
import { loadFixture } from "./lib/product";

const runDir = process.env.VNC_RUN_DIR;
const binaryPath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
if (!runDir || !binaryPath) {
  console.error("VNC_RUN_DIR and CLOUD_CHROME_TEST_CHROME_BINARY are required");
  process.exit(2);
}
const binary = resolve(binaryPath);
const profileDir = join(runDir, "profile-throwaway");
mkdirSync(profileDir, { recursive: true });
mkdirSync(join(runDir, "crashes"), { recursive: true });
const fixture = loadFixture(process.env.VNC_FIXTURE_DIR ?? join(homedir(), "ci-fixture", "native-login"));
const commandBar = process.env.VNC_COMMAND_BAR === "true" && binaryHasFeature(binary, COMMAND_BAR_FEATURE);
const browser = BrowserProcess.launch({
  binary, profileDir, crashDir: join(runDir, "crashes"), commandBar,
  sandbox: process.env.VNC_SANDBOX === "1",
  startUrl: "chrome://cloud-chrome-remote/",
  extraArgs: fixture ? [
    `--ignore-certificate-errors-spki-list=${fixture.spkiPins}`,
    `--cloud-chrome-native-bridge-token-file=${fixture.bridgeTokenFile}`,
    `--cloud-chrome-remote-worker-origin=${fixture.productOrigin}`,
    `--cloud-chrome-product-origin=${fixture.productOrigin}`,
    `--cloud-chrome-product-issuer=${fixture.issuer.href.replace(/\/$/, "")}`,
  ] : [],
}, join(runDir, "chrome.log"), process.env);
console.log(`browser started (pid ${browser.pid}); command bar flag ${commandBar ? "on" : "off"}; fixture ${fixture ? "available" : "absent"}`);
const stop = () => void browser.stop().finally(() => process.exit(0));
process.on("SIGTERM", stop);
process.on("SIGINT", stop);
browser.child.on("exit", () => process.exit(0));
await new Promise(() => {});

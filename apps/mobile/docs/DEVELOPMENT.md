# Developing the mobile apps

## Android

Use JDK 17, Android SDK 36 and the checked-in Gradle 9.3.1 wrapper. From android/ run `./gradlew testDebugUnitTest assembleDebug assembleRelease`. Install the debug build with `adb install -r app/build/outputs/apk/debug/app-debug.apk`. Android 10 or later is required. Profile isolation needs an up-to-date WebView with MULTI_PROFILE. Biometric signing needs Android 11 or later and an enrolled strong biometric.

## iOS

Use Xcode 26 and XcodeGen on macOS. From ios/ run `xcodegen generate` and open CloudChromium.xcodeproj. The generated project is ignored. The minimum OS is iOS 17. To test, choose an available simulator from `xcrun simctl list devices available` and run the following command with its UUID.

    xcodebuild test -scheme CloudChromium -destination "platform=iOS Simulator,id=$UDID"

The iOS Actions workflow runs the unit and UI suites and packages the Release device binary in Payload/CloudChromium.app. Download the unsigned IPA and SHA256SUMS from the successful run within seven days. Verify using `shasum -a 256 -c SHA256SUMS`. Signing and provisioning are separate. Simulator runs cannot verify Secure Enclave approval.

## Pair a trusted phone

The optional foreground Linux companion needs Python 3.10+, cryptography, a current CloudChromium build, Tailscale on both devices, and a valid TLS certificate and private key for the computer's tailnet DNS name. Keep keys outside the repository. Restrict tailnet access to TCP 7844 to the intended phone. The companion binds only the IPv4 Tailscale address. The apps use the DNS name for TLS verification.

1. Enable the local agent in CloudChromium. Record the Unix socket path from the browser (typically under $XDG_RUNTIME_DIR/cloudchromium/agent-*.sock), the executable and the user data directory. Quit the browser normally.
2. Run the companion from apps/mobile in a private terminal. Use the same Linux account as the browser.

       python3 scripts/companion.py "$SOCKET" "$BROWSER" --user-data-dir "$DATA" --cert "$CERT" --key "$KEY"

3. Start the same browser with the printed digest in its environment, e.g. `CLOUDCHROMIUM_MOBILE_SHA256="$DIGEST" "$BROWSER" --user-data-dir="$DATA"`. Keep the companion running. Its private invitation expires in five minutes. Paste it only into Machines on your phone, check the hostname and pair. Never send the invitation to an agent.
4. Send an HTTP(S) URL from Machines. It opens through the desktop browser's normal profile selection. Check the full URL before sending, including query parameters and fragments. No cookies or page contents are transferred.
5. Start a test agent on the desktop. Refresh Agents to see the running task or stop it. In Vault refresh pending saved-login requests, check the site and profile, then decline or approve once. A decision can require further authentication on the computer. The agent must retry its existing bound request. The phone never claims a login succeeded.
6. Disconnect on the phone or stop the companion to revoke. A restart needs a new digest, browser restart and invitation. Forget locally removes only the phone's copy.

Run `cd scripts && python3 -B -m unittest -v` for the protocol checks. See the [wire contract](../../../packages/contracts/mobile-v1.md).

## Device checks before distribution

Check cold launch, two tabs, shared and isolated login state across Spaces, reconnection, revocation, expired requests, a changed form and cancellation during authentication. Verify desktop fill independently with synthetic credentials. Verify no password reaches the phone or agent. Remote video, a native iOS share extension and persistent multi-machine pairing are outside this first implementation.

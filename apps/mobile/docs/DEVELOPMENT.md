# Developing the mobile apps

Use Xcode on macOS for ios/ and Android Studio or the Gradle wrapper for android/. Add the project files, supported tool versions and reproducible build commands alongside each native implementation. Remove each .gitkeep when its directory gains real files.

Keep mobile-only assets and synthetic fixtures under shared/. Put cross-platform protocol changes and conformance vectors in [packages/contracts](../../../packages/contracts/).

## First checks

- Launch offline, open two tabs, switch Spaces and reopen the app.
- Verify that two Spaces sharing a profile share a test login and an isolated profile does not.
- Test pairing, revocation and reconnection with a separate Linux computer.
- Check denial, timeout, replay, changed forms and loss of connection during an approval. Check that the agent receives no secret.
- Record which tests ran on simulators, emulators and physical devices.

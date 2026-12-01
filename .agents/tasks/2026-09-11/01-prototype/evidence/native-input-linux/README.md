# Linux per-Space input verification

On December 1, 2026 on the approved Ubuntu x86_64 host, the XTest helper compiled with , linking X11 and Xtst, exit 0. The fork at public native patch SHA-256  defines a test for OS-dispatched pointer and keyboard events across human and agent Space windows.

The available older Linux  executable, SHA-256 , listed five input-handler cases. It lacked the new OS-dispatched case. We ran this command using an isolated Xvfb display, Openbox and a compiled helper, and enabled Chromium's root-only no-sandbox option for this local run.



All five available cases crashed. Chromium reported a missing localization placeholder during startup while the build directory's resources were being regenerated. The result cannot establish Space behavior. The verification script now requires all five cases expected in the current source, including the OS-dispatched case. A missing, crashed, or skipped result fails verification. A matching rebuilt binary and resources are required for the rerun. [Redacted launcher summary](prior-binary-results.json).

// Test-only. The harness evaluates expressions in this worker over CDP; the
// extension only has to exist so that the chrome.* APIs are available.
self.probe = true;
// probe.html is the page the harness evaluates in; it stays open, unlike a worker.

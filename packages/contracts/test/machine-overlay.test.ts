import { expect, test } from "bun:test";
import { readFile } from "node:fs/promises";

// The browser's C++ tests read a copy of the vectors inside the Chromium tree.
test("the browser's copy of the machine vectors is the same file", async () => {
  const shared = await readFile(new URL("../vectors/machine-v1.json", import.meta.url));
  const browser = await readFile(new URL(
    "../../../chromium/overlay/chrome/browser/cloud_chrome/machines/test_data/machine-v1.json", import.meta.url
  ));
  expect(browser.equals(shared)).toBe(true);
});

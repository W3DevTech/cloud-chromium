import { expect, test } from "bun:test";
import {
  emptyTabCheckpointFile,
  sanitizeTabCheckpoint,
  validateTabCheckpointFile
} from "../src/tab-checkpoints";

test("unsupported and credential-bearing URLs reopen as blank without retaining titles", () => {
  const checkpoint = {
    spaceId: "space-a",
    profileRef: "profile-a",
    runtimeGeneration: 4,
    pages: [
      { pageId: "page-2", url: "chrome://settings/", title: "Privileged settings text" },
      { pageId: "page-3", url: "https://user:secret@example.test/private", title: "Private page" },
      { pageId: "page-4", url: "https://example.test/ok", title: "Example" }
    ],
    activePageId: "page-4",
    nextPageNumber: 5
  };
  expect(sanitizeTabCheckpoint(checkpoint).pages).toEqual([
    { pageId: "page-2", url: "about:blank", title: "" },
    { pageId: "page-3", url: "about:blank", title: "" },
    { pageId: "page-4", url: "https://example.test/ok", title: "Example" }
  ]);
});

test("checkpoint page IDs require a next ID above their high-water mark", () => {
  const state = emptyTabCheckpointFile();
  state.spaces["space-a"] = {
    spaceId: "space-a",
    profileRef: "profile-a",
    runtimeGeneration: 1,
    pages: [{ pageId: "page-5", url: "about:blank", title: "" }],
    activePageId: "page-5",
    nextPageNumber: 5
  };
  expect(() => validateTabCheckpointFile(state)).toThrow("page_high_water");
});

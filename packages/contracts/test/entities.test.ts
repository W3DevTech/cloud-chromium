import { describe, expect, test } from "bun:test";
import {
  assertPageGeneration,
  assertSpaceAuthorized,
  bindTaskPage,
  finishTask,
  isCommandEnvelope,
  isPageGenerationCurrent,
  replaceSpaceRuntime,
  transitionSpace,
  updatePageNavigation,
  validateCommandEnvelope,
  validatePage,
  validateSpace,
  validateTask,
  type CommandEnvelope,
  type Page,
  type Space,
  type Task
} from "../src";

const baseSpace: Space = {
  id: "space-1",
  teamId: "team-1",
  ownerId: "user-1",
  profileRef: "profile-1",
  location: "local",
  runtimeGeneration: 1,
  lifecycleState: "active"
};

const basePage: Page = {
  id: "page-1",
  spaceId: "space-1",
  runtimeGeneration: 1,
  targetId: "target-1",
  documentGeneration: 0,
  url: "https://example.com",
  title: "Example",
  openedBy: "agent",
  lifecycleState: "open"
};

describe("WP-01 entity contracts", () => {
  test("validates command deadlines and separates Space authorization", () => {
    const command: CommandEnvelope<{ url: string }> = {
      protocolVersion: "v1",
      requestId: "request-1",
      spaceId: "space-1",
      taskId: "task-1",
      pageId: "page-1",
      expectedEpoch: 2,
      expectedRuntimeGeneration: 1,
      expectedDocumentGeneration: 4,
      method: "page.goto",
      params: { url: "https://example.com" },
      deadlineMs: 5_000
    };

    validateCommandEnvelope(command, { nowMs: 1_000 });
    expect(isCommandEnvelope(command)).toBe(true);
    try {
      assertSpaceAuthorized(command, {
        principal: { subjectId: "user-1", teamId: "team-1" },
        authorizedSpaceIds: ["space-2"]
      });
      throw new Error("expected authorization failure");
    } catch (error) {
      expect(error).toMatchObject({ code: "NOT_AUTHORIZED" });
    }
  });

  test("validates Space transitions and runtime replacement", () => {
    validateSpace(baseSpace);
    const stopped = transitionSpace(baseSpace, "stopped");
    const restarted = replaceSpaceRuntime(stopped, 2);

    expect(stopped.lifecycleState).toBe("stopped");
    expect(restarted.runtimeGeneration).toBe(2);
    expect(restarted.lifecycleState).toBe("active");
  });

  test("binds Task labels and invalidates Page generations after navigation", () => {
    const task: Task = {
      id: "task-1",
      spaceId: "space-1",
      createdBy: "agent-1",
      state: "active",
      pages: {}
    };

    validateTask(task);
    const bound = bindTaskPage(task, "main", "page-1", true);
    const finished = finishTask(bound);
    const navigated = updatePageNavigation(basePage, {
      url: "https://example.org",
      title: "Example Org"
    });

    validatePage(navigated);
    expect(finished.pages.main.keepOnFinish).toBe(true);
    expect(navigated.documentGeneration).toBe(1);
    expect(isPageGenerationCurrent(navigated, 1)).toBe(true);
    try {
      assertPageGeneration(navigated, 0);
      throw new Error("expected stale page failure");
    } catch (error) {
      expect(error).toMatchObject({ code: "REF_STALE" });
    }
  });
});

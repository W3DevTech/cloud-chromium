import { describe, expect, test } from "bun:test";
import {
  createStandaloneControlPlane,
  standaloneConfigFromEnvironment
} from "../src";

function command(instance: ReturnType<typeof createStandaloneControlPlane>) {
  return {
    protocolVersion: "v1" as const,
    requestId: "manual-smoke",
    spaceId: instance.spaceId,
    pageId: instance.pageId,
    expectedEpoch: instance.epoch,
    expectedRuntimeGeneration: instance.runtimeGeneration,
    method: "page.goto",
    params: { url: "https://example.test" },
    deadlineMs: Date.now() + 10_000
  };
}

describe("standalone control-plane server", () => {
  test("builds deterministic fixture configuration from environment", () => {
    expect(standaloneConfigFromEnvironment({
      CLOUD_CHROME_AUTH_TOKEN: "fixture-token",
      CLOUD_CHROME_CONTROL_HOST: "127.0.0.1",
      CLOUD_CHROME_CONTROL_PORT: "9000",
      CLOUD_CHROME_CONTROL_PATH: "/api/commands",
      CLOUD_CHROME_HEALTH_PATH: "/ready",
      CLOUD_CHROME_PRINCIPAL_ID: "alice",
      CLOUD_CHROME_TEAM_ID: "team-a",
      CLOUD_CHROME_SPACE_ID: "space-a",
      CLOUD_CHROME_PAGE_ID: "page-a",
      CLOUD_CHROME_FIXTURE_URL: "https://fixture.test",
      CLOUD_CHROME_LEASE_TTL_MS: "60000"
    })).toEqual({
      authToken: "fixture-token",
      hostname: "127.0.0.1",
      port: 9000,
      path: "/api/commands",
      healthPath: "/ready",
      principalId: "alice",
      teamId: "team-a",
      spaceId: "space-a",
      pageId: "page-a",
      fixtureUrl: "https://fixture.test",
      leaseTtlMs: 60000
    });
  });

  test("serves health and authenticated commands, with structured auth errors", async () => {
    const instance = createStandaloneControlPlane({
      authToken: "fixture-token",
      hostname: "127.0.0.1",
      port: 0,
      nowMs: () => Date.now()
    });
    try {
      const health = await fetch(instance.healthUrl);
      expect(health.status).toBe(200);
      expect(await health.json()).toEqual({ status: "ok" });

      const unauthorized = await fetch(instance.commandUrl, {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify(command(instance))
      });
      expect(unauthorized.status).toBe(401);
      expect(await unauthorized.json()).toEqual({
        errorCode: "NOT_AUTHORIZED",
        message: "A valid Bearer token is required"
      });

      const response = await fetch(instance.commandUrl, {
        method: "POST",
        headers: {
          authorization: "Bearer fixture-token",
          "content-type": "application/json"
        },
        body: JSON.stringify(command(instance))
      });
      expect(response.status).toBe(200);
      expect(await response.json()).toMatchObject({
        requestId: "manual-smoke",
        status: "applied",
        runtimeGeneration: 1
      });
      expect(instance.fixture.page(instance.spaceId, instance.pageId)).toMatchObject({
        url: "https://example.test",
        title: "https://example.test"
      });
    } finally {
      await instance.stop();
    }
  });

  test("serves the public SKILL.md document", async () => {
    const instance = createStandaloneControlPlane({
      authToken: "fixture-token",
      hostname: "127.0.0.1",
      port: 0,
      skillDocument: "# Test control-plane skill\n",
      nowMs: () => Date.now()
    });
    try {
      expect(instance.skillUrl?.pathname).toBe("/SKILL.md");
      const response = await fetch(instance.skillUrl!);
      expect(response.status).toBe(200);
      expect(response.headers.get("content-type")).toContain("text/markdown");
      expect(response.headers.get("x-content-type-options")).toBe("nosniff");
      expect(await response.text()).toBe("# Test control-plane skill\n");

      const post = await fetch(instance.skillUrl!, { method: "POST" });
      expect(post.status).toBe(405);
      expect(post.headers.get("allow")).toBe("GET");
    } finally {
      await instance.stop();
    }
  });

  test("rejects conflicting health and command paths", () => {
    expect(() => createStandaloneControlPlane({
      authToken: "fixture-token",
      port: 0,
      path: "/same",
      healthPath: "/same"
    })).toThrow("command_server_paths_conflict");
  });

  test("requires an explicitly configured token", () => {
    expect(() => standaloneConfigFromEnvironment({})).toThrow(
      "CLOUD_CHROME_AUTH_TOKEN is required"
    );
  });

  test("requires the asynchronous factory when durable state is configured", () => {
    expect(() => createStandaloneControlPlane({
      authToken: "fixture-token",
      statePath: "/tmp/control-plane.json"
    })).toThrow("persistent_state_requires_async_factory");
  });

  test("rejects a fixed CDP port so managed runtimes always use their own port", () => {
    expect(() => standaloneConfigFromEnvironment({
      CLOUD_CHROME_AUTH_TOKEN: "real-token",
      CLOUD_CHROME_CDP_PORT: "9223"
    })).toThrow("CLOUD_CHROME_CDP_PORT is not configurable");
  });

  test("parses the real Chromium profile/runtime configuration", () => {
    expect(standaloneConfigFromEnvironment({
      CLOUD_CHROME_AUTH_TOKEN: "real-token",
      CLOUD_CHROME_RUNTIME: "chromium",
      CLOUD_CHROME_CHROME_BINARY: "/opt/chrome",
      CLOUD_CHROME_USER_DATA_ROOT: "/srv/cloud-users",
      CLOUD_CHROME_STATE_PATH: "/srv/cloud-chrome/control-plane.json",
      CLOUD_CHROME_PROFILE_REF: "alice-main",
      CLOUD_CHROME_PROFILE_DIRECTORY: "Default",
      CLOUD_CHROME_HEADLESS: "true",
      CLOUD_CHROME_NO_SANDBOX: "false",
      CLOUD_CHROME_VIEWPORT_WIDTH: "1440",
      CLOUD_CHROME_VIEWPORT_HEIGHT: "900"
    })).toMatchObject({
      runtime: "chromium",
      chromeBinary: "/opt/chrome",
      userDataRoot: "/srv/cloud-users",
      statePath: "/srv/cloud-chrome/control-plane.json",
      profileRef: "alice-main",
      profileDirectory: "Default",
      headless: true,
      noSandbox: false,
      viewportWidth: 1440,
      viewportHeight: 900
    });
  });
});

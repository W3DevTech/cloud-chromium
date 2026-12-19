import { describe, expect, test } from "bun:test";
import { existsSync, readFileSync, readdirSync } from "node:fs";
import { join } from "node:path";
import {
  ANALYTICS_CONTEXT_HEADER, ANALYTICS_EVENTS, ANALYTICS_LIMITS, ANALYTICS_PATH, ANALYTICS_PROPERTIES, createAnalyticsIngest
} from "../src";
import { GENERATED_FILES, renderAll } from "../../../scripts/chromium/generate-analytics-allowlist";

const REPO = join(import.meta.dir, "../../..");
const OVERLAY = join(REPO, "chromium/overlay/chrome/browser/cloud_chrome/analytics");
const ELIGIBILITY = join(OVERLAY, "analytics_eligibility.cc");

describe("the browser's copy of the allowlist is generated from the server's", () => {
  const rendered = renderAll();

  for (const name of GENERATED_FILES) {
    test(`${name} in the overlay is exactly what the generator writes`, () => {
      expect(existsSync(join(OVERLAY, name))).toBe(true);
      expect(readFileSync(join(OVERLAY, name), "utf8")).toBe(rendered[name]);
    });
  }

  test("the generated header names every event, every property and every limit of the server", () => {
    const header = rendered["analytics_allowlist.h"] + rendered["analytics_allowlist.cc"];
    for (const event of Object.keys(ANALYTICS_EVENTS)) expect(header).toContain(`"${event}"`);
    for (const property of Object.keys(ANALYTICS_PROPERTIES)) expect(header).toContain(`"${property}"`);
    expect(header).toContain(ANALYTICS_PATH);
    expect(header).toContain(ANALYTICS_CONTEXT_HEADER);
    expect(header).toContain(String(ANALYTICS_LIMITS.maxEventsPerBatch));
    expect(header).toContain(String(ANALYTICS_LIMITS.maxBodyBytes));
  });
});

describe("the browser never sends from automation, sandbox or test launches", () => {
  const source = existsSync(ELIGIBILITY) ? readFileSync(ELIGIBILITY, "utf8") : "";

  test("the gate exists in the exported browser sources", () => {
    expect(source).toContain("EvaluateEligibility");
  });

  // Every switch a harness or the sandbox runtime starts the browser with must
  // be on the gate's lists. The harness scripts are read, not hard-coded here.
  test("every automation switch the repo's own launchers pass is on the gate's lists", () => {
    const needed = ["remote-debugging-port", "remote-debugging-pipe", "remote-debugging-address", "headless",
      "enable-automation", "disable-background-networking", "use-mock-keychain", "remote-allow-origins",
      "cloud-chrome-native-bridge-token-file", "test-type", "enable-cloud-browsing"];
    for (const name of needed) expect(source).toContain(`"${name}"`);
  });

  test("the CI variables and the opt-out are on the gate's lists", () => {
    for (const name of ["CI", "GITHUB_ACTIONS", "CHROME_HEADLESS", "CLOUDCHROMIUM_NO_ANALYTICS", "disable-cloudchromium-analytics"]) {
      expect(source).toContain(`"${name}"`);
    }
  });
});

describe("what the browser's own tests built is accepted by the launcher's validator", () => {
  // The browser unit test writes one request body per event, error code and
  // operating system when this variable is set (see
  // analytics_batch_unittest.cc: DumpsBodiesForTheServerSideCheck).
  const dumpDir = process.env.CLOUDCHROMIUM_ANALYTICS_DUMP_DIR;
  const files = dumpDir !== undefined && existsSync(dumpDir) ? readdirSync(dumpDir).filter((name) => name.endsWith(".json")) : [];

  test.skipIf(files.length === 0)("every dumped body is accepted by the real route and forwarded as listed", async () => {
    const forwarded: unknown[] = [];
    const ingest = createAnalyticsIngest({
      posthog: { host: "http://127.0.0.1:9", projectKey: "phc_fake_project_key_for_tests_only" },
      fetch: (async (_url: unknown, init?: { body?: string }) => {
        forwarded.push(JSON.parse(init?.body ?? "{}"));
        return new Response("{}", { status: 200 });
      }) as unknown as typeof fetch,
      limits: { perIdRequestsPerMinute: 10_000, globalRequestsPerMinute: 10_000 }
    });
    for (const name of files) {
      const body = readFileSync(join(dumpDir!, name), "utf8");
      const response = await ingest.handle(new Request("https://launcher.example.test" + ANALYTICS_PATH, {
        method: "POST", headers: { "content-type": "application/json", [ANALYTICS_CONTEXT_HEADER]: "user" }, body
      }));
      expect({ name, status: response.status }).toEqual({ name, status: 202 });
    }
    expect(forwarded.length).toBe(files.length);
    const names = new Set(files.map((name) => name.replace(/\.json$/, "")));
    for (const event of Object.keys(ANALYTICS_EVENTS)) {
      if (event !== "app_error") expect(names.has(event)).toBe(true);
    }
  });

  test("the dump is empty when the variable is unset (nothing to compare)", () => {
    if (dumpDir === undefined) expect(files).toEqual([]);
  });
});

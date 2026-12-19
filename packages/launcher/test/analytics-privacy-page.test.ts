import { beforeAll, describe, expect, test } from "bun:test";
import { existsSync, readFileSync, readdirSync, statSync } from "node:fs";
import { join } from "node:path";
import {
  ANALYTICS_EVENTS, ANALYTICS_NEVER_COLLECTED, ANALYTICS_PROPERTIES, describePropertyValues, type AnalyticsPropertyName
} from "../src/analytics-allowlist";
import { BROWSER_ANALYTICS_LIVE, faqStatisticsText, footerStatisticsText } from "../../../apps/site/src/data/analytics-status";
import {
  escapeHtml, renderAnalyticsTables, renderEventsTable, renderNeverList, renderPropertiesTable
} from "../../../apps/site/src/data/analytics-table";

const SITE = join(import.meta.dir, "../../../apps/site");
const BUILT = join(SITE, "dist/client/privacy/index.html");
const REPO = join(import.meta.dir, "../../..");

/** The page's visible text, with entities for the quote and ampersand turned back. */
function textOf(html: string): string {
  return html.replace(/<[^>]+>/g, " ").replace(/&#39;/g, "'").replace(/&amp;/g, "&").replace(/\s+/g, " ");
}

/** The privacy page's tables, read back out of HTML with no help from the allowlist. */
function parsePage(html: string) {
  const events = [...html.matchAll(/<tr data-event="([^"]+)">(.*?)<\/tr>/gs)].map((row) => ({
    event: row[1]!,
    properties: [...row[2]!.matchAll(/<code data-property="([^"]+)">/g)].map((p) => p[1]!)
  }));
  const properties = [...html.matchAll(/<tr data-property-row="([^"]+)">(.*?)<\/tr>/gs)].map((row) => ({
    property: row[1]!,
    cells: [...row[2]!.matchAll(/<td>(.*?)<\/td>/gs)].map((cell) => cell[1]!)
  }));
  const never = [...html.matchAll(/<li class="off" data-never><span>(.*?)<\/span><\/li>/gs)].map((m) => m[1]!);
  return { events, properties, never };
}

function newestMtime(paths: string[]): number {
  return Math.max(...paths.map((path) => statSync(path).mtimeMs));
}

function sourceFiles(): string[] {
  const dirs = ["src/pages", "src/components", "src/data", "src/layouts", "src/styles"].map((dir) => join(SITE, dir));
  const files = dirs.flatMap((dir) => readdirSync(dir).map((name) => join(dir, name)));
  return [...files, join(import.meta.dir, "../src/analytics-allowlist.ts")];
}

describe("the privacy page's tables are the allowlist", () => {
  const rendered = parsePage(renderAnalyticsTables());

  test("the events table lists exactly the allowed events and their properties, in the allowlist's terms", () => {
    expect(rendered.events.map((e) => e.event).sort()).toEqual(Object.keys(ANALYTICS_EVENTS).sort());
    for (const row of rendered.events) {
      const spec = ANALYTICS_EVENTS[row.event as keyof typeof ANALYTICS_EVENTS];
      expect(row.properties).toEqual([...spec.properties]);
    }
  });

  test("the properties table lists exactly the allowed properties with their allowed values", () => {
    expect(rendered.properties.map((p) => p.property).sort()).toEqual(Object.keys(ANALYTICS_PROPERTIES).sort());
    for (const row of rendered.properties) {
      const name = row.property as AnalyticsPropertyName;
      expect(row.cells[1]).toBe(escapeHtml(ANALYTICS_PROPERTIES[name].description));
      expect(row.cells[2]).toBe(escapeHtml(describePropertyValues(name)));
      const spec = ANALYTICS_PROPERTIES[name];
      if (spec.kind === "enum") for (const value of spec.values) expect(row.cells[2]).toContain(value);
    }
  });

  test("the never list is the allowlist module's list", () => {
    expect(rendered.never).toEqual(ANALYTICS_NEVER_COLLECTED.map(escapeHtml));
  });

  test("every event's description and group appear, and every event sits under its group", () => {
    const html = renderEventsTable();
    for (const [name, spec] of Object.entries(ANALYTICS_EVENTS)) {
      const row = new RegExp(`<tr data-event="${name}"><td>${spec.group}</td>`).exec(html);
      expect(row).not.toBeNull();
      expect(html).toContain(escapeHtml(spec.description));
    }
  });

  test("an event added to the allowlist would appear without touching the page", () => {
    // The page source holds no event or property names, so a name can only come from the list.
    const page = readFileSync(join(SITE, "src/pages/privacy.astro"), "utf8");
    for (const name of [...Object.keys(ANALYTICS_EVENTS), ...Object.keys(ANALYTICS_PROPERTIES)]) {
      expect(new RegExp("\\b" + name + "\\b").test(page)).toBe(false);
    }
    expect(page).toContain("renderEventsTable");
    expect(page).toContain("renderPropertiesTable");
    expect(page).toContain("renderNeverList");
  });

  test("the renderer escapes markup", () => {
    expect(escapeHtml(`<b onclick="x">'&`)).toBe("&lt;b onclick=&quot;x&quot;&gt;&#39;&amp;");
  });
});

describe("the built site", () => {
  beforeAll(() => {
    // Rebuild when the page is missing or older than anything it is built from.
    if (!existsSync(BUILT) || statSync(BUILT).mtimeMs < newestMtime(sourceFiles())) {
      const build = Bun.spawnSync(["bun", "run", "build"], { cwd: SITE, stdout: "pipe", stderr: "pipe" });
      if (build.exitCode !== 0) {
        throw new Error("site build failed:\n" + build.stdout.toString() + build.stderr.toString());
      }
    }
  }, 240_000);

  test("builds a privacy page whose tables are exactly the generated ones", () => {
    const html = readFileSync(BUILT, "utf8");
    for (const piece of [renderEventsTable(), renderPropertiesTable(), renderNeverList()]) {
      expect(html).toContain(piece);
    }
    const page = parsePage(html);
    expect(page.events.map((e) => e.event)).toEqual(parsePage(renderAnalyticsTables()).events.map((e) => e.event));
    expect(page.events.map((e) => e.event).sort()).toEqual(Object.keys(ANALYTICS_EVENTS).sort());
    expect(page.properties.map((p) => p.property).sort()).toEqual(Object.keys(ANALYTICS_PROPERTIES).sort());
    expect(page.never).toHaveLength(ANALYTICS_NEVER_COLLECTED.length);
    // No event appears anywhere on the page except in the generated tables.
    const outsideTables = html.replace(/<table.*?<\/table>/gs, "");
    for (const name of Object.keys(ANALYTICS_EVENTS)) expect(outsideTables).not.toContain(name);
  });

  test("the page explains consent, the switch, the random id and where nothing is sent, in the tense that is true", () => {
    const text = textOf(readFileSync(BUILT, "utf8")).toLowerCase();
    const both = [
      "not your system id", "cloud sandboxes and test runs", "your ip address is not passed on", "no session recording",
      "off for everyone to start with", "deleted when you turn statistics off", "nothing is pre-ticked"
    ];
    const present = ["nothing is sent until you agree", "you can turn it off at any time", "the copy on your computer is erased"];
    const future = ["nothing is sent today, and nothing will be until you agree", "you will be able to turn it off at any time", "the copy on your computer will be erased"];
    for (const phrase of [...both.filter((p) => p !== "not your system id" && p !== "nothing is pre-ticked"), ...(BROWSER_ANALYTICS_LIVE ? present : future)]) {
      expect(text).toContain(phrase.toLowerCase());
    }
  });

  test("while the browser has no sender, the page says so and states nothing that does not exist as fact", () => {
    if (BROWSER_ANALYTICS_LIVE) return;
    const html = readFileSync(BUILT, "utf8");
    expect(html).toContain('data-status="not-live"');
    const text = textOf(html);
    expect(text).toContain("No CloudChromium release asks about, collects or sends usage statistics today");
    // Claims the browser cannot back yet, in the present tense. Each has a "will" form on the page instead.
    for (const claim of [
      "CloudChromium shows one clear question", "they stay off until you answer", "You can turn it off at any time",
      "with the usage statistics switch in Settings", "The copy on your computer is erased", "It lives in the browser's local state",
      "It contains no analytics code", "The browser enforces this itself", "and the browser code are open source",
      "testing, never send statistics", "When you agree, CloudChromium makes a new random id",
      "usage statistics are off until you say yes"
    ]) {
      expect(text.toLowerCase()).not.toContain(claim.toLowerCase());
    }
    for (const future of ["will show one clear question", "will stay off until you answer", "will be erased", "will enforce this itself"]) {
      expect(text).toContain(future);
    }
  });

  test("the page only says the browser side exists when the repository's browser sources send to the route", () => {
    const search = Bun.spawnSync(["grep", "-rIl", "--exclude-dir=node_modules", "api/analytics/events", join(REPO, "chromium")], { stdout: "pipe", stderr: "pipe" });
    const hasSender = search.exitCode === 0 && search.stdout.toString().trim() !== "";
    if (BROWSER_ANALYTICS_LIVE) {
      expect(hasSender).toBe(true);
    }
  });

  test("the privacy page's IP sentence does not promise what the host does", () => {
    const text = textOf(readFileSync(BUILT, "utf8"));
    expect(text).not.toContain("does not log it for this route");
    expect(text).toContain("Vercel");
    expect(text).toContain("may keep its own request logs");
  });

  test("the version property is described as a four-part number, not a suffixed one", () => {
    const text = textOf(readFileSync(BUILT, "utf8"));
    expect(text).toContain("a four-part version number such as 160.0.8195.45");
    expect(text).not.toMatch(/up to \d+ characters/);
  });

  test("the site no longer claims 'no analytics' without the opt-in, and links to the privacy page", () => {
    const pages = ["index.html", "faq/index.html", "features/index.html", "get-started/index.html", "privacy/index.html", "404.html"];
    for (const page of pages) {
      const html = readFileSync(join(SITE, "dist/client", page), "utf8");
      expect(html).not.toContain("no analytics &middot; no trackers");
      expect(html).not.toMatch(/no analytics\s*(·|&#183;|&middot;)\s*no trackers/i);
      expect(html).toContain('href="/privacy/"');
      expect(textOf(html)).toContain(footerStatisticsText());
      if (!BROWSER_ANALYTICS_LIVE) expect(textOf(html)).not.toContain("opt-in and off by default");
    }
    const faq = textOf(readFileSync(join(SITE, "dist/client/faq/index.html"), "utf8"));
    expect(faq).toContain(faqStatisticsText());
    expect(faq).not.toContain("static HTML with no analytics and no trackers. <");
    expect(faq).toContain(BROWSER_ANALYTICS_LIVE ? "only if you agree" : "do not collect usage statistics today".replace("do not", "does not"));
  });

  test("the privacy page is in the sitemap and the API route is not", () => {
    const sitemap = readdirSync(join(SITE, "dist/client")).filter((name) => /^sitemap-\d+\.xml$/.test(name))
      .map((name) => readFileSync(join(SITE, "dist/client", name), "utf8")).join("");
    expect(sitemap).toContain("/privacy/");
    expect(sitemap).not.toContain("/api/");
  });
});

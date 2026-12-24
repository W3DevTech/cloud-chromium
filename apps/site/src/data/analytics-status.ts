/**
 * Whether the browser can send usage statistics yet.
 *
 * The launcher's ingest route, the allowlist and the browser's side (the one
 * consent choice on the first-run page, the Settings switch, the random id, the sender, the sandbox
 * and automation gating) are all built. The privacy page, the footer and the
 * FAQ read this flag: while it is `false` they say "not yet" and "will", and
 * when it is `true` they describe what the browser does.
 *
 * Keep it in step with what is released: set it to `true` only for a site
 * deploy that goes out with (or after) a browser release that contains the
 * sender, because a site that describes a choice before any browser
 * offers it is wrong in the other direction. A test refuses `true` while the
 * repository's browser sources (`chromium/`) have no sender for the ingest path
 * (`packages/launcher/test/analytics-privacy-page.test.ts`).
 */
export const BROWSER_ANALYTICS_LIVE = false;

/** The footer's line about statistics. */
export function footerStatisticsText(live: boolean = BROWSER_ANALYTICS_LIVE): string {
  return live
    ? "Static site, no trackers \u00b7 browser statistics are opt-in and off by default"
    : "Static site, no trackers \u00b7 no usage statistics are collected yet; any that come will be opt-in";
}

/** The FAQ answer's second paragraph. */
export function faqStatisticsText(live: boolean = BROWSER_ANALYTICS_LIVE): string {
  return live
    ? "This website is static HTML with no analytics and no trackers. The browser itself can send a short list of anonymous usage statistics, but only if you agree: it shows no pop-up asking, and statistics stay off unless you choose to share on the first-run setup page or turn them on in Settings, where you can turn them off again at any time. The privacy page at /privacy/ lists every event and property, what is never collected, and how the random id is handled."
    : "This website is static HTML with no analytics and no trackers. CloudChromium does not collect usage statistics today. If a release adds them, they will be opt-in: nothing will be sent unless you choose to share on the first-run setup page or turn them on in Settings, where you will be able to turn them off again. The privacy page at /privacy/ already lists every event and property that could ever be sent, and what is never collected.";
}

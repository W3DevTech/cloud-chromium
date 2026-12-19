import {
  ANALYTICS_EVENTS, ANALYTICS_LIMITS, ANALYTICS_NEVER_COLLECTED, ANALYTICS_PROPERTIES,
  describePropertyValues, type AnalyticsEventName, type AnalyticsGroup, type AnalyticsPropertyName
} from "@cloud-chrome/launcher/analytics-allowlist";

/**
 * The privacy page's tables. They are written from the allowlist module the
 * launcher's ingest route enforces, so the page and the server cannot differ.
 * Nothing on the page names an event or property by hand.
 */

const GROUP_ORDER: readonly AnalyticsGroup[] = ["App", "Features", "Agents", "Failures"];

export function escapeHtml(text: string): string {
  return text.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;").replace(/'/g, "&#39;");
}

/** Events, one row each: `<tr data-event="name">` with its properties as `<code data-property="name">`. */
export function renderEventsTable(): string {
  const names = Object.keys(ANALYTICS_EVENTS) as AnalyticsEventName[];
  const rows = [...names]
    .sort((a, b) => GROUP_ORDER.indexOf(ANALYTICS_EVENTS[a].group) - GROUP_ORDER.indexOf(ANALYTICS_EVENTS[b].group))
    .map((name) => {
      const spec = ANALYTICS_EVENTS[name];
      const properties = spec.properties
        .map((property) => `<code data-property="${escapeHtml(property)}">${escapeHtml(property)}</code>`)
        .join(" ");
      return `<tr data-event="${escapeHtml(name)}"><td>${escapeHtml(spec.group)}</td>` +
        `<td><code>${escapeHtml(name)}</code></td><td>${escapeHtml(spec.description)}</td><td>${properties}</td></tr>`;
    });
  return `<table data-table="events"><thead><tr><th scope="col">Group</th><th scope="col">Event</th>` +
    `<th scope="col">Sent when</th><th scope="col">Properties</th></tr></thead><tbody>${rows.join("")}</tbody></table>`;
}

/** Properties, one row each, with every value they may hold. */
export function renderPropertiesTable(): string {
  const rows = (Object.keys(ANALYTICS_PROPERTIES) as AnalyticsPropertyName[]).map((name) => {
    const spec = ANALYTICS_PROPERTIES[name];
    return `<tr data-property-row="${escapeHtml(name)}"><td><code>${escapeHtml(name)}</code></td>` +
      `<td>${escapeHtml(spec.description)}</td><td>${escapeHtml(describePropertyValues(name))}</td></tr>`;
  });
  return `<table data-table="properties"><thead><tr><th scope="col">Property</th><th scope="col">What it holds</th>` +
    `<th scope="col">Allowed values</th></tr></thead><tbody>${rows.join("")}</tbody></table>`;
}

/** What is never collected, one list item each. */
export function renderNeverList(): string {
  const items = ANALYTICS_NEVER_COLLECTED.map((item) => `<li class="off" data-never><span>${escapeHtml(item)}</span></li>`);
  return `<ul class="checklist" data-list="never">${items.join("")}</ul>`;
}

/** The size limits the server enforces, as a sentence. */
export function limitsSentence(): string {
  return `The server accepts at most ${ANALYTICS_LIMITS.maxEventsPerBatch} events and ${ANALYTICS_LIMITS.maxBodyBytes / 1024} KiB per request, ` +
    `and tries to slow down any sender that goes past ${ANALYTICS_LIMITS.perIdRequestsPerMinute} requests a minute. That limit is best effort and does not stop a determined sender.`;
}

/** Everything the page generates, in page order. */
export function renderAnalyticsTables(): string {
  return [renderEventsTable(), renderPropertiesTable(), renderNeverList()].join("\n");
}

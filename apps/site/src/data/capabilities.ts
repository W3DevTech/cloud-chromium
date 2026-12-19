import { faqStatisticsText } from "./analytics-status";

export type Status = "works" | "experimental" | "planned";

export interface Capability {
  name: string;
  blurb: string;
  detail: string;
  status: Status;
  statusRef: string;
}

export const RELEASES_URL = "https://github.com/W3DevTech/cloud-chromium/releases/latest";
export const REPO_URL = "https://github.com/W3DevTech/cloud-chromium";
export const STATUS_MD_URL =
  "https://github.com/W3DevTech/cloud-chromium/blob/main/.agents/tasks/2026-09-11/01-prototype/status.md";
export const RELEASE_TAG = "v2026-12-16";
export const MAC_ASSET = "cloud-chromium-v2026-12-16-macos-arm64.zip";
export const LINUX_ASSET = "cloud-chromium-v2026-12-16-linux-x86_64.tar.gz";

export const STATUS_LABEL: Record<Status, string> = {
  works: "works",
  experimental: "experimental",
  planned: "planned",
};

export const capabilities: Capability[] = [
  {
    name: "Isolated Spaces",
    blurb:
      "Every Space is its own Chromium profile with separate cookies, storage and sign-ins. Two Spaces can hold two different accounts for the same site, and they stay separate across restarts.",
    detail:
      "Verified in the prototype acceptance run: profile isolation across cold worker starts, per-Space window restoration after restart, and account isolation through browser restart.",
    status: "works",
    statusRef: "Spaces S1; account-isolation and restart evidence, Dec 2026",
  },
  {
    name: "Per-Space human/agent takeover",
    blurb:
      "A human can take a Space back from an agent mid-task. Queued agent commands are fenced, the former agent loses access, and control returns without disturbing other Spaces.",
    detail:
      "Takeover fences the agent's queued navigation, denies its later commands, and regrant restores scoped access. The owner can keep typing in another Space the whole time.",
    status: "works",
    statusRef: "Spaces S2, S3; takeover and regrant evidence, Dec 2026",
  },
  {
    name: "Cloud Spaces",
    blurb:
      "Sign in and run a Space on a cloud worker. You view and control it from your own machine; the session recovers across worker restarts and network changes.",
    detail:
      "The full signed-in client journey passed against a hosted Ubuntu worker over a private network, including reconnect after TLS interruptions and restart after a worker crash.",
    status: "works",
    statusRef: "Cloud C1-C4; hosted acceptance run 2026-12-05",
  },
  {
    name: "Cloud tabs",
    blurb:
      "Remote tabs appear in the same sidebar as your local tabs, and they accept real keyboard and pointer input. The stream keeps working across route changes and restarts.",
    detail:
      "The native viewer renders the remote surface and routes scoped input; worker resizes, file panels and restart setup have their own passing native tests.",
    status: "works",
    statusRef: "Remote tabs R1-R3; native viewer evidence, Dec 2026",
  },
  {
    name: "SDK and CLI for agents",
    blurb:
      "Scripts observe a bounded accessibility snapshot and act inside their own Space through the SDK and CLI. Reading another Space, running raw protocol commands, or evaluating pages is denied.",
    detail:
      "All five SDK acceptance suites passed on the real fork, including document-fenced waits, stale-reference detection and denial after takeover.",
    status: "works",
    statusRef: "SDK A1-A4; native SDK evidence, Dec 2026",
  },
  {
    name: "Move a tab to another Space",
    blurb:
      "You can move a tab to a different Space. The destination Space reopens the URL under its own account; the source tab closes only after you confirm, and cancelling keeps it intact.",
    detail:
      "Confirmed on the published gateway: each transferred URL opened under the destination account, dismissal preserved the original tab and draft, and cancellation receipts replay safely.",
    status: "works",
    statusRef: "Remote tabs R3; transfer evidence 2026-12-03",
  },
  {
    name: "Spaces layout",
    blurb:
      "Windows use the Spaces layout by default: a full-height sidebar with pinned tiles and vertical tabs, a toolbar button opening a Spaces overview across every profile, Alt+S / Option+S quick switching, and one visible window per Space.",
    detail:
      "On by default since v2026-12-16. Turn it off with Use Spaces in chrome://settings/appearance; the change applies to new windows and after a relaunch. Linux browser tests pass; macOS behaviour is not yet verified on hardware.",
    status: "experimental",
    statusRef: "Spaces layout evidence 2026-12-10; Spaces on by default 2026-12-15",
  },
  {
    name: "Product sign-in",
    blurb:
      "The product signs in through its own identity server (Dex with PKCE) and issues scoped tokens to workers. Sessions can be revoked from the server side.",
    detail:
      "The hosted issuer passed browser sign-in, Keychain and logout checks on macOS, and cross-team boundaries deny foreign Space access. Production identity hosting is still an open decision.",
    status: "experimental",
    statusRef: "Identity I1-I3; issuer evidence 2026-12-05",
  },
  {
    name: "Command bar (Cmd+T)",
    blurb:
      "Cmd+T (Ctrl+T on Linux) opens a command bar for jumping between Spaces and tabs. It is on whenever Spaces are on. Rows for cloud tabs and Move to Cloud Space appear only with Cloud browsing on in Labs, and are shown but not usable yet.",
    detail:
      "The QA-03 defect is fixed. Command bar browser tests pass on Linux; Cmd+T has not yet been checked on a Mac.",
    status: "experimental",
    statusRef: "QA-03 fix 2026-12-10; Spaces default 2026-12-15",
  },
  {
    name: "Status page",
    blurb:
      "A built-in page (chrome://cloud-chrome-status) with a plain-language checklist: Cloud browsing on, signed in, control plane reachable, active Space, lease owner, last error. It is available once Cloud browsing is on in Labs.",
    detail: "Built in QA-04 and tested on Linux; the one-click self-test is not built yet, and it has not been checked on a Mac.",
    status: "experimental",
    statusRef: "QA-04 (2026-12-10); Labs toggle fix 2026-12-15",
  },
  {
    name: "Durable cloud storage",
    blurb:
      "Cloud Spaces today keep their own per-Space volumes on the worker, but there is no durable cloud storage product: nothing is promised to survive a discarded worker. The current stores are scaffolding.",
    detail: "An explicit open item; not part of the verified 25 key results.",
    status: "planned",
    statusRef: "Cloud module; handoff limits 2026-12-05",
  },
];

export interface FaqEntry {
  q: string;
  a: string[];
}

export const faq: FaqEntry[] = [
  {
    q: "Is CloudChromium a finished product?",
    a: [
      "No. It is an open-source prototype: a Chromium fork with all 25 prototype key results verified in hosted test runs as of December 5, 2026. The builds are development builds. Distribution signing, notarization, production identity hosting and production cloud budgets are still open.",
    ],
  },
  {
    q: "Are the builds signed or notarized?",
    a: [
      "No. The macOS archive is unsigned and not notarized, so Gatekeeper may require explicit approval on first launch. The Linux archive is a plain runtime tarball, not a .deb or .rpm. Nothing on this site implies signed or notarized builds.",
      "Every release publishes SHA256SUMS-<platform>.txt and BUILD-INFO.txt, which records the exact source commit, Chromium fork pin and native source fingerprint.",
    ],
  },
  {
    q: "What runs locally, and what runs in the cloud?",
    a: [
      "Local Spaces are ordinary on-device Chromium profiles with their own cookies and storage. Cloud Spaces run on a worker you reach over a private network; the worker keeps each Space's profile volume separate and rejects swapped volumes.",
      "There is no durable cloud storage yet: today's stores and transports are scaffolding, and a discarded worker takes its Space volumes with it.",
    ],
  },
  {
    q: "Does moving a tab take my logins and page state with it?",
    a: [
      "No. Move reopens the URL in the destination Space under that Space's own account. It does not migrate live page state, and it does not transfer logins between Spaces. If you cancel, the original tab and any draft stay untouched.",
    ],
  },
  {
    q: "Why is Cloud browsing off by default?",
    a: [
      "Cloud browsing covers the experimental cloud features: cloud tab and Move to Cloud Space rows in the command bar, the sidebar's Cloud browsing button and chrome://cloud-chrome-status. They are not finished, so they stay behind the toggle in chrome://settings/labs and apply to new windows or after a relaunch. There is also a --enable-cloud-browsing command-line flag for tests and automation.",
      "Spaces themselves (the sidebar, Spaces overview, Alt+S and the command bar) are on by default. Turn them off with Use Spaces in chrome://settings/appearance, or launch with --disable-spaces.",
    ],
  },
  {
    q: "Can agents do anything they want inside a Space?",
    a: [
      "No. SDK access is scoped to the agent's own Space: a bounded accessibility snapshot, navigation and trusted actions. Reading a foreign Space, evaluating arbitrary pages or issuing raw protocol commands is denied, and a human takeover revokes the agent's access immediately.",
    ],
  },
  {
    q: "Where do releases come from?",
    a: [
      "Continuous integration builds publish archives to GitHub releases. Each release reuses the macOS package that the macos-fork-build workflow built and smoke-tested on main. You always install from the latest published release on GitHub.",
    ],
  },
  {
    q: "Who is behind this, and what's the license?",
    a: [
      "CloudChromium is an independent open-source prototype. Project-authored code in the outer repository is BSD-3-Clause licensed. It is not affiliated with Google; Chromium is a trademark of Google LLC.",
      faqStatisticsText(),
    ],
  },
];

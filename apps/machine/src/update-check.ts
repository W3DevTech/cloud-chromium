/**
 * Whether the release in use is still the one to use. The service reads the
 * newest release's signed update manifest once a day and keeps what it said, so
 * that `status`, `pair` and paired browsers can tell the person. Nothing is
 * installed by itself.
 */
import { readFile, rename, rm, writeFile } from "node:fs/promises";
import { compareTags, fetchRelease, parseTag, type ReleaseSource } from "./release";

const DAY_MS = 24 * 60 * 60_000;
const RETRY_MS = 60 * 60_000;
/** A newest release this old may also be an old one served again. */
const STALE_AFTER_MS = 90 * DAY_MS;

export interface KnownReleases {
  /** The newest release the last check found. */
  latest?: string;
  /** The oldest release that is safe to use, as the latest floor a manifest named. */
  minimumTag?: string;
}

export interface UpdateNotice {
  unsafe: boolean;
  text: string;
}

/** What to tell the person who runs release `installed`, if anything. */
export function updateNotice(installed: string, known: KnownReleases): UpdateNotice | undefined {
  if (parseTag(installed) === undefined) return undefined;
  if (known.minimumTag !== undefined && compareTags(installed, known.minimumTag) < 0) {
    return {
      unsafe: true,
      text: "Release " + installed + " is no longer safe to use: the oldest safe one is " + known.minimumTag +
        ". Run `cloudchromium update`."
    };
  }
  if (known.latest !== undefined && compareTags(installed, known.latest) < 0) {
    return { unsafe: false, text: "Release " + known.latest + " is there. Run `cloudchromium update`." };
  }
  return undefined;
}

/** The later of two floors: one that was seen is not taken back by an old manifest. */
export function laterTag(a: string | undefined, b: string | undefined): string | undefined {
  if (a === undefined || b === undefined) return a ?? b;
  return compareTags(a, b) < 0 ? b : a;
}

/** A sentence when the newest release is so old that it may not be the newest. */
export function staleSentence(latest: string, nowMs: number): string | undefined {
  const date = parseTag(latest)?.date;
  if (date === undefined || nowMs - Date.parse(date + "T00:00:00Z") <= STALE_AFTER_MS) return undefined;
  return "Note: the newest release on the releases page is from " + date + ", which is long ago. " +
    "Check that page for a newer one.";
}

export async function readKnownReleases(file: string): Promise<KnownReleases> {
  try {
    const found = JSON.parse(await readFile(file, "utf8")) as { latest?: unknown; minimumTag?: unknown };
    const tag = (value: unknown) => typeof value === "string" && parseTag(value) !== undefined ? value : undefined;
    return { latest: tag(found.latest), minimumTag: tag(found.minimumTag) };
  } catch {
    return {};
  }
}

export interface UpdateChecks {
  /** What the last successful check, also of an earlier run, found. */
  known(): KnownReleases;
  stop(): Promise<void>;
}

/** Checks now and then once a day; after a failure, such as no network yet, in an hour. */
export function startUpdateChecks(options: {
  releases: ReleaseSource;
  /** Where the answer is kept. */
  file: string;
  log: (entry: Record<string, unknown>) => void;
}): UpdateChecks {
  let known: KnownReleases = {};
  let timer: ReturnType<typeof setTimeout> | undefined;
  let stopped = false;
  let running = Promise.resolve();

  const check = async (): Promise<void> => {
    let wait = DAY_MS;
    try {
      const release = await fetchRelease(options.releases);
      known = { latest: release.tag, minimumTag: laterTag(known.minimumTag, release.minimumTag) };
      const partial = options.file + ".partial";
      await rm(partial, { force: true });
      await writeFile(partial, JSON.stringify(known) + "\n", { mode: 0o600 });
      await rename(partial, options.file);
    } catch (error) {
      wait = RETRY_MS;
      options.log({
        service: "cloudchromium-machine", status: "update_check_failed",
        problem: error instanceof Error ? error.message : String(error)
      });
    }
    if (!stopped) timer = setTimeout(() => { running = check(); }, wait);
  };
  running = readKnownReleases(options.file).then((kept) => {
    known = kept;
    return stopped ? undefined : check();
  });

  return {
    known: () => known,
    stop: async () => {
      stopped = true;
      clearTimeout(timer);
      await Promise.race([running, new Promise<void>((resolve) => setTimeout(resolve, 1_000).unref())]);
    }
  };
}

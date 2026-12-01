export interface TabCheckpointPage {
  pageId: string;
  url: string;
  title: string;
}

export interface SpaceTabCheckpoint {
  spaceId: string;
  profileRef: string;
  runtimeGeneration: number;
  pages: TabCheckpointPage[];
  activePageId: string | null;
  nextPageNumber: number;
}

export interface TabCheckpointFile {
  version: 1;
  spaces: Record<string, SpaceTabCheckpoint>;
}

export function emptyTabCheckpointFile(): TabCheckpointFile {
  return { version: 1, spaces: {} };
}

export function validateTabCheckpointFile(value: unknown): TabCheckpointFile {
  if (!isRecord(value) || value.version !== 1 || !isRecord(value.spaces)) {
    throw new Error("standalone_tab_checkpoint_schema_invalid");
  }
  const spaces: Record<string, SpaceTabCheckpoint> = {};
  for (const [spaceId, raw] of Object.entries(value.spaces)) {
    if (!isRecord(raw) || raw.spaceId !== spaceId || !Array.isArray(raw.pages) ||
      typeof raw.profileRef !== "string" || !/^[A-Za-z0-9._-]{1,128}$/.test(raw.profileRef) ||
      !Number.isSafeInteger(raw.runtimeGeneration) || (raw.runtimeGeneration as number) < 1 ||
      !Number.isSafeInteger(raw.nextPageNumber) || (raw.nextPageNumber as number) < 1 ||
      (raw.activePageId !== null && typeof raw.activePageId !== "string")) {
      throw new Error("standalone_tab_checkpoint_invalid");
    }
    const pageIds = new Set<string>();
    const pages = raw.pages.map((item): TabCheckpointPage => {
      if (!isRecord(item) || typeof item.pageId !== "string" || !/^[A-Za-z0-9._-]{1,4096}$/.test(item.pageId) ||
        typeof item.url !== "string" || item.url.length > 8_192 || !isSafeCheckpointUrl(item.url) ||
        typeof item.title !== "string" || item.title.length > 1_024 || pageIds.has(item.pageId)) {
        throw new Error("standalone_tab_checkpoint_page_invalid");
      }
      pageIds.add(item.pageId);
      return { pageId: item.pageId, url: item.url, title: item.title };
    });
    if (raw.activePageId !== null && !pageIds.has(raw.activePageId as string)) {
      throw new Error("standalone_tab_checkpoint_active_page_invalid");
    }
    const highestPageNumber = pages.reduce((highest, page) => {
      const match = /^page-([1-9][0-9]*)$/.exec(page.pageId);
      return match === null ? highest : Math.max(highest, Number(match[1]));
    }, 0);
    if ((raw.nextPageNumber as number) <= highestPageNumber) {
      throw new Error("standalone_tab_checkpoint_page_high_water_invalid");
    }
    spaces[spaceId] = {
      spaceId,
      profileRef: raw.profileRef as string,
      runtimeGeneration: raw.runtimeGeneration as number,
      pages,
      activePageId: raw.activePageId as string | null,
      nextPageNumber: raw.nextPageNumber as number
    };
  }
  return { version: 1, spaces };
}

export function sanitizeTabCheckpoint(checkpoint: SpaceTabCheckpoint): SpaceTabCheckpoint {
  return {
    ...checkpoint,
    pages: checkpoint.pages.map((page) => isSafeCheckpointUrl(page.url)
      ? { ...page, title: page.title.slice(0, 1_024) }
      : { ...page, url: "about:blank", title: "" })
  };
}

function isSafeCheckpointUrl(value: string): boolean {
  try {
    const url = new URL(value);
    return value.length <= 8_192 && (url.protocol === "http:" || url.protocol === "https:" ||
      (url.protocol === "about:" && url.href === "about:blank")) &&
      url.username.length === 0 && url.password.length === 0;
  } catch {
    return false;
  }
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return value !== null && typeof value === "object" && !Array.isArray(value);
}

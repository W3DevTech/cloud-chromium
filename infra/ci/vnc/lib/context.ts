import type { BrowserProcess } from "./chrome";
import type { ControlPlaneLog } from "./events";
import type { TourPages } from "./fixture-pages";
import type { FixtureConfig, ProductApi } from "./product";
import type { TourRunner } from "./tour-runner";

export interface SpaceRef {
  /** Chromium's local Space id from Local State. */
  id: string;
  name: string;
  /** X window id that became active when the Space window opened. */
  windowId: string;
}

export interface PairedSpace {
  localSpaceId: string;
  productSpaceId: string;
  name: string;
  ownerSessionId: string;
  agentSubjectId: string;
}

export interface TourContext {
  runner: TourRunner;
  browser: BrowserProcess;
  profileDir: string;
  pages: TourPages;
  controlLog: ControlPlaneLog;
  fixture?: FixtureConfig;
  api?: ProductApi;
  paired?: PairedSpace;
  first?: SpaceRef;
  second?: SpaceRef;
  /** Sidebar control state of the unpaired first Space, captured as a baseline for scoping checks. */
  baselineFirstState?: "human" | "agent" | "expired" | "unowned" | "none";
  commandBar: { requested: boolean; detected: boolean };
}

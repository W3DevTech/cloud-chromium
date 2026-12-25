// A browser for tests of the local connection: a real Unix socket server following section 2 of
// .agents/tasks/2026-12-24/02-local-agent-space/DESIGN.md with the changes of section 1 of
// .agents/tasks/2026-12-24/03-agent-space-notices/DESIGN.md and protocol version 3 from section 10 of
// .agents/tasks/2026-12-25/01-agent-actions/DESIGN.md. It keeps several sessions, and a record per named Space.
// Saved logins and what the person types into the card are made-up values held here, never put into an answer.
import { chmodSync, mkdirSync, rmSync } from "node:fs";
import { createServer, type IncomingMessage, type Server, type ServerResponse } from "node:http";
import type { Socket } from "node:net";
import { join } from "node:path";
import { browserIdFor, nameKey } from "../../src/mcp/local-connection";

export type FakePhase = "agent" | "person" | "handed_back";

interface Page {
  pageId: string; url: string; title: string; documentGeneration: number; texts: string[];
  /** Set while the address opened in it has not committed. */
  loading?: boolean;
  /** What can be acted on, as the page holds it now. */
  controls: FakeControl[];
  /** What the browser refused the page, said with the next answer about it. */
  refused?: { refused: string; refusedUrl?: string };
  /** For a tab a page opened. */
  openerPageId?: string;
  /** The dialog the page holds open, and what answering it leads to. */
  dialog?: FakeDialog;
}

/** A dialog a page asks. `then` is the next one, asked when it is accepted. */
export interface FakeAsks {
  kind: "alert" | "confirm" | "prompt";
  message: string;
  defaultValue?: string;
  then?: FakeAsks;
  /** Accepting it loads this address, or closes the tab. */
  href?: string;
  closes?: boolean;
}

export interface FakeDialog extends FakeAsks { dialogId: string }

export interface FakeControl {
  /** The DOM node id: with the document it makes the ref. */
  id: number;
  /** As Chromium names it, for example textField, comboBoxSelect, button. */
  role: string;
  name: string;
  value?: string;
  password?: boolean;
  /** Marked new-password or current-password, as a change-password form is. */
  autocomplete?: "new-password" | "current-password";
  /** Holds a secret the browser filled: a snapshot says [hidden]. */
  secret?: boolean;
  options?: string[];
  /** A click on it loads this address. */
  href?: string;
  /** A link or button that opens a new tab with this address. */
  opens?: string;
  /** A button that closes its own tab, as the last step of a sign-in pop-up does. */
  closes?: boolean;
  /** A click on it, or text typed into it, makes the page ask this. */
  asks?: FakeAsks;
  checked?: "true" | "false" | "mixed";
  disabled?: boolean;
  /** Takes this many characters and then moves the focus on, as a box of a code does. */
  movesFocusAfter?: number;
}

export interface FakeAction { method: string; params: Record<string, any>; pageId: string; document: number }

/** A receipt the next action gets instead of running: a refusal, or no knowledge of what happened. */
export interface FakeActionFailure {
  /** "applied" with a `result` stands for an answer the fake would not give by itself. */
  status?: "applied" | "failed" | "unknown";
  result?: Record<string, unknown>;
  errorCode?: string;
  failure?: Record<string, unknown>;
}

/** The ref of a node of one document, opaque to the client. */
export const fakeRef = (page: { pageId: string; documentGeneration: number }, id: number): string =>
  page.pageId + "." + page.documentGeneration + ":" + id;

export interface FakeProfile { id: string; name: string; isDefault: boolean }

/** A login the fake profile has saved, for one origin. */
export interface FakeLogin { origin: string; accountId: string; username: string; password: string; lastUsed?: number }

interface Field { ref: string; kind: "username" | "password" | "code" }

/** A question on the fake secure card. */
export interface FakeAsk {
  askId: string;
  session: FakeSession;
  origin: string;
  pageId: string;
  kind: "login" | "password" | "code";
  fields: Field[];
  state: "waiting" | "given" | "declined" | "cancelled" | "withdrawn";
  secretRef?: string;
  username?: string;
  problem?: string;
  replaces?: string;
  reason?: string;
  taskId?: string;
  /** For a new-password field: what is given is not used by signing in. */
  newPassword?: boolean;
}

/** A usable reference: whose program it is, the only site it goes to, and the value, which stays here. */
interface FakeSecret { secretRef: string; programId: string; origin: string; kind: "password" | "code"; value: string; username?: string;
  fields?: string[]; unproven?: boolean }
type SpaceProfile = { kind: "empty" } | { kind: "shared"; id: string; name: string };

/** An agent-made Space: it stays when its session ends, until it is closed. */
export interface FakeSpace {
  spaceId: string;
  key: string;
  name: string;
  profile: SpaceProfile;
  pages: Map<string, Page>;
  epoch: number;
  sequence: number;
  /** The next agent sees nothing until Hand back. */
  needsHandBack: boolean;
}

export interface FakeSession {
  id: string;
  token: string;
  stream: ServerResponse;
  space?: FakeSpace;
  phase: FakePhase;
  epoch: number;
  sequence: number;
  /** The agent asked the person to take over. */
  asked?: boolean;
  /** Control views being held. */
  held?: number;
  programId: string;
  tasks: Map<string, { id: string; name?: string; state: string }>;
}

type Body = Record<string, any>;

// The browser cleans a name as it cleans every text it shows: no control, direction or zero width characters.
const key = nameKey;

export class FakeLocalBrowser {
  readonly browserId: string;
  readonly socketPath: string;
  readonly userDataDir: string;
  /** Every request, as "METHOD path" or, for commands, the command method. */
  readonly requests: string[] = [];
  readonly clientNames: string[] = [];
  sessions = 0;
  /** The open sessions, oldest first. */
  readonly live: FakeSession[] = [];
  /** The agent-made Spaces, by name key. */
  readonly spaces = new Map<string, FakeSpace>();
  /** The profiles agents can use. */
  profiles: FakeProfile[] = [];
  /** The bodies of the create requests. */
  readonly creates: Body[] = [];
  /** The reasons sent with task.interrupt. */
  readonly reasons: Array<string | undefined> = [];
  /** How often the control view was asked to hold. */
  heldViews = 0;
  protocolVersions = [3];
  /** The programId of each session request, in order. */
  readonly programs: string[] = [];
  logins: FakeLogin[] = [];
  /** The questions on the secure card, oldest first. */
  readonly asks: FakeAsk[] = [];
  private secrets: FakeSecret[] = [];
  /** The account filled last, and the password filled last, per program and origin. */
  private readonly chosen = new Map<string, string>();
  private readonly lastFilled = new Map<string, string>();
  private readonly refused = new Map<string, Set<string>>();
  private secretCount = 0;
  /** What every page offers to act on after it loads. */
  controls: FakeControl[] = [];
  /** The element commands, scrolls and keys that arrived, in order, whatever their outcome. */
  readonly actions: FakeAction[] = [];
  actionFailures: FakeActionFailure[] = [];
  /** Added to the answer of the next applied action: opened, dialog or refused. */
  actionExtra: Record<string, unknown>[] = [];
  /** How long a click on a link takes to load the next page. */
  clickLoadDelayMs = 0;
  /** The focus is in a frame of another site, where no key goes. */
  focusElsewhere = false;
  /** An address that answers with the browser's sign-in box, or sends on to a closed page. */
  readonly refuses = new Map<string, "http_sign_in" | "not_for_agents">();
  /** What the tabs that open with an address offer to act on, instead of `controls`. */
  readonly controlsAt = new Map<string, FakeControl[]>();
  /** How each dialog was answered, in order. */
  readonly answers: Array<{ message: string; action: "accept" | "dismiss"; text?: string }> = [];
  /** An address whose page asks this as it loads. */
  readonly asksOnLoad = new Map<string, FakeAsks>();
  private dialogCount = 0;
  /** Runs when an action arrives; true when it has answered for itself. */
  beforeAction?: (session: FakeSession) => boolean;
  private pageCount = 0;
  /** Answer session/create with this error. */
  createError?: { status: number; code: string; message: string };
  /** Text every page holds after it loads. */
  texts = ["Example story"];
  /** How long pages.create takes to commit; the page is listed as about:blank and loading until then. */
  loadDelayMs = 0;
  /** pages.create answers without a page, as a download does. */
  noPage = false;
  /** How many listings leave the newest page out. */
  hideListings = 0;
  /** How long pages.list takes to answer. */
  listDelayMs = 0;
  /** pages.list fails this way, this many times. */
  listFailures: string[] = [];
  /** task.interrupt fails, this many times. */
  interruptFailures = 0;
  /** Looks at a page fail this way, this many times. */
  lookFailures: string[] = [];
  private server?: Server;
  private readonly sockets = new Set<Socket>();

  constructor(runtimeDirectory: string, name = "profile", private readonly options: { pingMs?: number } = {}) {
    this.userDataDir = join(runtimeDirectory, name);
    this.browserId = browserIdFor(this.userDataDir);
    const directory = join(runtimeDirectory, "cloudchromium");
    mkdirSync(directory, { recursive: true, mode: 0o700 });
    chmodSync(directory, 0o700);
    this.socketPath = join(directory, "agent-" + this.browserId + ".sock");
  }

  async start(): Promise<this> {
    const server = createServer((request, response) => void this.handle(request, response));
    server.on("connection", (socket) => {
      this.sockets.add(socket);
      socket.once("close", () => this.sockets.delete(socket));
    });
    await new Promise<void>((resolve) => server.listen(this.socketPath, resolve));
    chmodSync(this.socketPath, 0o600);
    this.server = server;
    return this;
  }

  /** The newest open session. */
  get session(): FakeSession | undefined {
    return this.live.at(-1);
  }

  /** The open session of a name. */
  sessionOf(name: string): FakeSession | undefined {
    return this.live.find((session) => session.space?.key === key(name));
  }

  /** The browser dies: every connection drops with no `ended` line. */
  async crash(): Promise<void> {
    this.live.length = 0;
    for (const socket of this.sockets) socket.destroy();
    const server = this.server;
    delete this.server;
    if (server !== undefined) await new Promise<void>((resolve) => server.close(() => resolve()));
    rmSync(this.socketPath, { force: true });
  }

  /** Ends a session, as the browser does for Stop, a closed Space and so on. */
  end(reason: string, session = this.session): void {
    if (session === undefined || !this.drop(session, reason)) return;
    session.stream.end(JSON.stringify({ type: "ended", reason }) + "\n");
  }

  private drop(session: FakeSession, reason: string): boolean {
    const at = this.live.indexOf(session);
    if (at < 0) return false;
    this.live.splice(at, 1);
    for (const ask of this.asks) if (ask.session === session && ask.state === "waiting") ask.state = "withdrawn";
    const space = session.space;
    if (space !== undefined) {
      space.epoch = session.epoch;
      space.sequence = session.sequence;
      if (["stopped_by_user", "disabled", "sharing_changed"].includes(reason) || session.phase === "person") {
        space.needsHandBack = true;
      }
      if (reason === "space_closed") this.spaces.delete(space.key);
    }
    return true;
  }

  /** The person used the Space of a name after its agent had left. */
  use(name: string): void {
    this.spaces.get(key(name))!.needsHandBack = true;
  }

  takeOver(session = this.session!): void {
    this.change(session, "person");
    for (const ask of this.asks) if (ask.session === session && ask.state === "waiting") ask.state = "cancelled";
  }

  /** The person answers the newest open card. */
  answer(typed: { password?: string; username?: string; code?: string } | "decline"): void {
    const ask = [...this.asks].reverse().find((candidate) => candidate.state === "waiting")!;
    if (typed === "decline") {
      ask.state = "declined";
      return;
    }
    const secret = this.keep(ask.session.programId, ask.origin, ask.kind === "code" ? "code" : "password",
      (ask.kind === "code" ? typed.code : typed.password)!, typed.username);
    if (ask.kind === "code") secret.fields = ask.fields.map((field) => field.ref);
    else {
      if (ask.replaces !== undefined) this.secrets = this.secrets.filter((other) => other.secretRef !== ask.replaces);
      // The person has spoken: what they give now is used.
      this.refused.delete(ask.session.programId + " " + ask.origin);
      if (ask.newPassword === true) secret.unproven = true;
    }
    ask.secretRef = secret.secretRef;
    if (typed.username !== undefined) ask.username = typed.username;
    ask.state = "given";
  }

  private keep(programId: string, origin: string, kind: "password" | "code", value: string, username?: string): FakeSecret {
    const secret: FakeSecret = {
      secretRef: "secret-" + (this.secretCount += 1).toString(16).padStart(32, "0"), programId, origin, kind, value,
      ...(username === undefined ? {} : { username })
    };
    this.secrets.push(secret);
    return secret;
  }
  handBack(session = this.session!): void {
    session.space!.needsHandBack = false;
    // With no page to look at, the browser asks for no look.
    this.change(session, session.space!.pages.size === 0 ? "agent" : "handed_back");
  }

  private change(session: FakeSession, phase: FakePhase): void {
    session.phase = phase;
    if (phase !== "person") session.asked = false;
    session.epoch += 1;
    session.sequence += 1;
  }

  /** The page of the newest Space asks, without a command. */
  ask(page: Page, asks: FakeAsks): FakeDialog {
    return page.dialog = { ...asks, dialogId: "dialog-" + (this.dialogCount += 1) };
  }

  /** A page of a Space opens a tab, without a command. */
  open(url: string, openerPageId?: string, space = this.session!.space!): Page {
    const page: Page = { pageId: "native-" + (this.pageCount += 1), url: "about:blank", title: "", documentGeneration: 0, texts: [], controls: [],
      ...(openerPageId === undefined ? {} : { openerPageId }) };
    space.pages.set(page.pageId, page);
    this.load(page, url);
    return page;
  }

  private load(page: Page, url: string): void {
    page.url = url;
    page.title = "Title of " + url;
    page.documentGeneration += 1;
    page.texts = [...this.texts];
    page.controls = (this.controlsAt.get(url) ?? this.controls).map((control) => ({ ...control }));
    const asks = this.asksOnLoad.get(url);
    if (asks !== undefined) this.ask(page, asks);
  }

  private dialogOf(page: Page): Body {
    const { dialogId, kind, message, defaultValue } = page.dialog!;
    return { dialogId, pageId: page.pageId, kind, message, ...(defaultValue === undefined ? {} : { defaultValue }) };
  }

  private send(response: ServerResponse, status: number, body: unknown): void {
    if (response.destroyed || response.writableEnded) return;
    const text = JSON.stringify(body);
    response.writeHead(status, {
      "content-type": "application/json", "cache-control": "no-store", "content-length": Buffer.byteLength(text)
    });
    response.end(text);
  }

  private error(response: ServerResponse, status: number, code: string, message: string): void {
    this.send(response, status, { error: { code, message } });
  }

  private space(session: FakeSession): Body {
    return {
      spaceId: session.space!.spaceId, runtimeState: "running", runtimeGeneration: 1,
      lease: { holder: session.phase === "person" ? "human" : "agent", epoch: session.epoch, runtimeGeneration: 1 }
    };
  }

  private createSpace(session: FakeSession, response: ServerResponse, body: Body): void {
    this.creates.push(body);
    if (this.createError !== undefined) {
      return this.error(response, this.createError.status, this.createError.code, this.createError.message);
    }
    if (Object.keys(body).some((field) => !["name", "profile", "emptyProfile"].includes(field)) ||
      (body.profile !== undefined && body.emptyProfile !== undefined) ||
      (body.emptyProfile !== undefined && body.emptyProfile !== true)) {
      return this.error(response, 400, "INVALID_ARGUMENT", "Unknown fields.");
    }
    if (typeof body.name !== "string" || key(body.name) === "" || body.name.length > 80) {
      return this.error(response, 400, "INVALID_NAME", "Give the task a name of 1 to 80 characters.");
    }
    if (session.space !== undefined) return this.error(response, 409, "SPACE_EXISTS", "This session has a Space.");
    if (this.sessionOf(body.name) !== undefined) {
      return this.error(response, 409, "NAME_IN_USE",
        "Another agent is working under this name. Use another name, or wait until it has finished.");
    }
    const found = this.spaces.get(key(body.name));
    const own = found?.profile;
    if (own?.kind === "shared" && !this.profiles.some((profile) => profile.id === own.id)) {
      return this.error(response, 409, "NAME_NOT_AVAILABLE",
        "This name belongs to an open Space that agents can no longer use. Use another name.");
    }
    let requested: FakeProfile | undefined;
    if (body.profile !== undefined) {
      let matches = this.profiles.filter((profile) => profile.id === body.profile);
      if (matches.length === 0) matches = this.profiles.filter((profile) => key(profile.name) === key(body.profile));
      if (matches.length === 0) {
        return this.error(response, 409, "PROFILE_NOT_AVAILABLE",
          "No profile called " + JSON.stringify(body.profile) + " is available to agents.");
      }
      if (matches.length > 1) {
        return this.error(response, 409, "PROFILE_AMBIGUOUS", "More than one available profile has this name. Use its id.");
      }
      requested = matches[0];
    }
    let space = found;
    let chosenBy = "space";
    if (space !== undefined) {
      const used = space.profile;
      if ((body.emptyProfile === true && used.kind !== "empty") ||
        (requested !== undefined && (used.kind !== "shared" || used.id !== requested.id))) {
        return this.error(response, 409, "NAME_IN_OTHER_PROFILE",
          "This name is already open in another profile. Leave the profile out to go on there, or use another name.");
      }
    } else {
      if (this.spaces.size >= 12) {
        return this.error(response, 409, "TOO_MANY_SPACES", "Too many agent Spaces are open. Ask the user to close some.");
      }
      chosenBy = requested !== undefined || body.emptyProfile === true ? "agent" : "browser";
      const chosen = body.emptyProfile === true ? undefined
        : requested ?? this.profiles.find((profile) => profile.isDefault) ?? this.profiles[0];
      space = {
        spaceId: "window-" + session.id, key: key(body.name), name: body.name.trim(),
        profile: chosen === undefined ? { kind: "empty" } : { kind: "shared", id: chosen.id, name: chosen.name },
        pages: new Map(), epoch: 0, sequence: 0, needsHandBack: false
      };
      this.spaces.set(space.key, space);
    }
    session.space = space;
    session.epoch = space.epoch + 1;
    session.sequence = space.sequence + 1;
    session.phase = space.needsHandBack ? "person" : found !== undefined && space.pages.size > 0 ? "handed_back" : "agent";
    return this.send(response, 200, {
      ...this.space(session), name: space.name, continued: found !== undefined, waitingForPerson: space.needsHandBack,
      profile: space.profile, profileChosenBy: chosenBy,
      availableProfiles: this.profiles.map(({ id, name }) => ({ id, name }))
    });
  }

  private view(session: FakeSession): Body {
    const waiting = session.phase !== "person" ? undefined
      : session.asked === true ? "asked" : session.space!.needsHandBack ? "continue" : undefined;
    return {
      spaceId: session.space!.spaceId, phase: session.phase, sequence: session.sequence, leaseEpoch: session.epoch,
      runtimeGeneration: 1, agentPrincipalId: "local-agent:" + session.id, inFlight: 0, clickWasInFlight: false,
      snapshotRequired: session.phase === "handed_back", updatedAtMs: Date.now(),
      ...(waiting === undefined ? {} : { waitingForPerson: waiting }),
      pausedTaskIds: session.phase !== "person" ? []
        : [...session.tasks.values()].filter((task) => task.state === "active").map((task) => task.id)
    };
  }

  private async handle(request: IncomingMessage, response: ServerResponse): Promise<void> {
    const headers = request.headers;
    if (headers.origin !== undefined || headers.host !== "localhost" || Object.keys(headers).some((name) => name.startsWith("sec-fetch-"))) {
      return this.error(response, 403, "NOT_AUTHORIZED", "Forbidden header.");
    }
    const chunks: Buffer[] = [];
    for await (const chunk of request) chunks.push(chunk as Buffer);
    const path = request.url!;
    if (request.method === "POST" && headers["content-type"] !== "application/json") {
      return this.error(response, 415, "INVALID_ARGUMENT", "Wrong content type.");
    }
    const body = chunks.length === 0 ? {} : JSON.parse(Buffer.concat(chunks).toString()) as Body;
    this.requests.push(path === "/product/commands" ? body.method : request.method + " " + path);
    if (path === "/local/v1/info") {
      return this.send(response, 200, {
        service: "cloudchromium-local-agent", protocolVersions: this.protocolVersions, browserId: this.browserId,
        browserVersion: "160.0.0.0", userDataDir: this.userDataDir
      });
    }
    if (path === "/local/v1/profiles") return this.send(response, 200, { profiles: this.profiles });
    if (path === "/local/v1/session") return this.startSession(response, body);
    const session = this.live.find((candidate) => headers.authorization === "Bearer " + candidate.token);
    if (session === undefined) return this.error(response, 401, "SESSION_ENDED", "Unknown token.");
    if (path === "/product/spaces") return this.send(response, 200, session.space === undefined ? [] : [this.space(session)]);
    if (path === "/product/spaces/create") return this.createSpace(session, response, body);
    // A session reaches its own Space only.
    if (session.space === undefined || body.spaceId !== session.space.spaceId) {
      return this.error(response, 403, "NOT_AUTHORIZED", "Not the Space of this session.");
    }
    if (path === "/product/control/view") {
      // The browser holds two views of a session at most.
      if (body.waitMs !== undefined && (session.held ?? 0) < 2) {
        this.heldViews += 1;
        session.held = (session.held ?? 0) + 1;
        const until = Date.now() + body.waitMs;
        while (Date.now() < until && this.live.includes(session) && session.sequence <= body.sinceSequence && !response.destroyed) {
          await new Promise((resolve) => setTimeout(resolve, 20));
        }
        session.held! -= 1;
        if (!this.live.includes(session)) return this.error(response, 401, "SESSION_ENDED", "Unknown token.");
      }
      return this.send(response, 200, { controlView: this.view(session), watched: true });
    }
    if (path === "/product/commands") return this.command(session, response, body);
    return this.error(response, 404, "NOT_FOUND", "Unknown route.");
  }

  private startSession(response: ServerResponse, body: Body): void {
    if (body.protocolVersion !== 3) return this.error(response, 426, "UNSUPPORTED_PROTOCOL", "This browser speaks version 3.");
    if (this.live.length >= 8) return this.error(response, 429, "TOO_MANY", "Too many agents are connected.");
    if (typeof body.programId !== "string" || !/^[0-9a-f]{32}$/.test(body.programId)) {
      return this.error(response, 400, "INVALID_ARGUMENT", "programId");
    }
    this.programs.push(body.programId);
    this.sessions += 1;
    this.clientNames.push(body.clientName);
    const session: FakeSession = {
      id: "s-" + this.sessions.toString(16).padStart(8, "0"), token: "token-" + this.sessions + "-" + "x".repeat(32), stream: response,
      phase: "agent", epoch: 1, sequence: 1, tasks: new Map(), programId: body.programId
    };
    this.live.push(session);
    response.writeHead(200, { "content-type": "application/x-ndjson", "cache-control": "no-store" });
    response.write(JSON.stringify({ type: "session", protocolVersion: 3, sessionId: session.id, token: session.token, browserId: this.browserId }) + "\n");
    const ping = setInterval(() => response.write(JSON.stringify({ type: "ping" }) + "\n"), this.options.pingMs ?? 15_000);
    ping.unref();
    response.once("close", () => {
      clearInterval(ping);
      this.drop(session, "lost");
    });
  }

  private async command(session: FakeSession, response: ServerResponse, command: Body): Promise<void> {
    const base = { requestId: command.requestId, runtimeGeneration: 1 };
    const applied = (result: unknown) => this.send(response, 200, { ...base, status: "applied", result });
    const failed = (errorCode: string, extra: Body = {}) => this.send(response, 200, { ...base, status: "failed", errorCode, ...extra });
    const refused = (reason: string) => failed("LEASE_STALE", {
      refusal: { reason, message: reason, retryable: reason === "snapshot_required", nextStep: "wait", currentEpoch: session.epoch }
    });
    const method = command.method as string;
    const space = session.space!;
    // The browser's Admit rules (local_agent_protocol.cc).
    const refusal = (): boolean => {
      const task = ["task.create", "task.get", "task.list", "task.finish", "task.cancel"].includes(method);
      if (session.phase === "person" && !task) {
        refused("person_in_control");
        return true;
      }
      if (session.phase === "handed_back" && !task && (!["task.interrupt", "pages.list", "page.snapshot", "page.dialog"].includes(method) ||
        (method === "page.snapshot" && command.expectedEpoch !== session.epoch))) {
        refused("snapshot_required");
        return true;
      }
      return false;
    };
    // Answered whoever has control, at any epoch, and held outside the page queue.
    if (method === "secret.get") return this.secretGet(session, response, command, applied, failed);
    if (refusal()) return;
    // task.create touches no page: any epoch is fine while the person has control and right after Hand back.
    if (command.expectedEpoch !== session.epoch && !(method === "task.create" && session.phase !== "agent")) {
      return failed("LEASE_STALE");
    }
    const summary = (page: Page) => {
      const refused = page.refused;
      delete page.refused;
      return {
        pageId: page.pageId, spaceId: space.spaceId, runtimeGeneration: 1, documentGeneration: page.documentGeneration,
        url: page.url, title: page.title, active: true, lifecycleState: "open",
        ...(page.openerPageId === undefined ? {} : { openerPageId: page.openerPageId }),
        ...(page.dialog === undefined ? {} : { dialog: this.dialogOf(page) }),
        ...(page.loading === true ? { loading: true } : {}), ...refused
      };
    };
    const task = (entry: { id: string; name?: string; state: string }) =>
      ({ ...entry, ...(entry.state === "active" && session.phase === "person" ? { state: "interrupted" } : {}), spaceId: space.spaceId, createdBy: "local-agent:" + session.id, pages: {} });
    const load = (page: Page, url: string) => this.load(page, url);
    const page = space.pages.get(command.pageId);
    // A snapshot names no refs, so the browser does not hold it to a document generation.
    if (command.pageId !== undefined && (page === undefined || (method !== "page.snapshot" &&
      command.expectedDocumentGeneration !== undefined && page.documentGeneration !== command.expectedDocumentGeneration))) {
      return failed("REF_STALE");
    }
    // A dialog blocks its page and the other tabs of the same site.
    if (page !== undefined && method.startsWith("page.") && method !== "page.dialog" && method !== "page.close") {
      const blocking = [...space.pages.values()].find((other) => other.dialog !== undefined &&
        (other === page || new URL(other.url).origin === new URL(page.url).origin));
      if (blocking !== undefined) return failed("INVALID_ARGUMENT", { failure: { reason: "dialog_open", dialog: this.dialogOf(blocking) } });
    }
    switch (method) {
      case "task.create": {
        if (typeof command.params.name !== "string" || key(command.params.name) !== space.key) return failed("INVALID_ARGUMENT");
        const entry = { id: "task-" + session.id.slice(2) + "-" + (session.tasks.size + 1), state: "active", ...(command.params.name ? { name: command.params.name } : {}) };
        session.tasks.set(entry.id, entry);
        return applied({ task: task(entry) });
      }
      case "task.get": return applied({ task: task(session.tasks.get(command.taskId)!) });
      case "task.list": return applied({ tasks: [...session.tasks.values()].map(task) });
      case "task.interrupt":
        if (this.interruptFailures > 0) {
          this.interruptFailures -= 1;
          return failed("OUTCOME_UNKNOWN");
        }
        this.reasons.push(command.params.reason);
        this.takeOver(session);
        session.asked = true;
        return applied({ task: task(session.tasks.get(command.taskId)!) });
      case "task.finish":
      case "task.cancel": {
        const entry = session.tasks.get(command.taskId)!;
        entry.state = method === "task.finish" ? "finished" : "cancelled";
        applied({ task: task(entry), closedPageIds: [], retainedTaskPageIds: [...space.pages.keys()] });
        if ([...session.tasks.values()].every((other) => other.state !== "active")) this.end("task_finished", session);
        return;
      }
      case "pages.list": {
        const unlisted = this.listFailures.shift();
        if (unlisted !== undefined) return failed(unlisted);
        if (this.listDelayMs > 0) await new Promise((resolve) => setTimeout(resolve, this.listDelayMs));
        const listed = [...space.pages.values()];
        if (this.hideListings > 0) {
          this.hideListings -= 1;
          listed.pop();
        }
        if (space.pages.size === 0 && session.phase === "handed_back") {
          session.phase = "agent";
          session.sequence += 1;
        }
        return applied({ pages: listed.map(summary) });
      }
      case "pages.create": {
        if (space.pages.size >= 20) return this.error(response, 429, "TOO_MANY", "Too many tabs are open.");
        const created: Page = { pageId: "native-" + (this.pageCount += 1), url: "about:blank", title: "", documentGeneration: 0, texts: [], controls: [] };
        space.pages.set(created.pageId, created);
        const url = command.params.url as string;
        const refusedAs = this.refuses.get(url);
        if (refusedAs !== undefined) {
          // A sign-in box leaves the error page; a closed address leaves the tab blank.
          if (refusedAs === "http_sign_in") load(created, url);
          created.refused = { refused: refusedAs };
        } else if (this.noPage) {
          // Blank, and no longer loading.
        } else if (this.loadDelayMs > 0) {
          created.loading = true;
          setTimeout(() => { delete created.loading; load(created, url); }, this.loadDelayMs).unref();
        } else {
          load(created, url);
        }
        // The answer to the create says nothing of what comes after.
        const { refused: later } = created;
        delete created.refused;
        const answer = summary(created);
        if (later !== undefined) created.refused = later;
        return applied({ page: answer });
      }
      case "page.goto":
        load(page!, command.params.url);
        return applied(summary(page!));
      case "page.close":
        space.pages.delete(command.pageId);
        return applied({});
      case "page.snapshot": {
        const failure = this.lookFailures.shift();
        if (failure !== undefined) return failed(failure);
        if (session.phase === "handed_back") {
          session.phase = "agent";
          session.sequence += 1;
        }
        // As the browser does, what it refused is in a snapshot of the page once.
        return applied({
          page: summary(page!),
          snapshot: {
            truncated: false,
            nodes: [{ role: "rootWebArea", name: page!.title, depth: 0, ref: fakeRef(page!, 1) },
              { role: "genericContainer", name: "", depth: 1, ref: fakeRef(page!, 2) },
              ...page!.texts.map((name, index) => ({ role: "link", name, depth: 2, ref: fakeRef(page!, 100 + index) })),
              ...page!.controls.flatMap(({ id, role, name, value, password, secret, checked, disabled, href, options }) => [{
                role, name, depth: 2, ref: fakeRef(page!, id),
                // The browser gives no value for a password field.
                ...(value === undefined || password === true ? {} : { value: secret === true ? "[hidden]" : value }),
                ...(checked === undefined ? {} : { checked }),
                ...(disabled === true ? { disabled } : {}),
                ...(role === "link" && href !== undefined ? { href } : {})
              }, ...(options ?? []).map((option, index) => ({
                role: "menuListOption", name: option, depth: 3, ref: fakeRef(page!, id * 1000 + index),
                ...(option === value ? { selected: true } : {})
              }))])]
          }
        });
      }
      case "page.wait_for": {
        const wanted = String(command.params.condition).slice("text:".length);
        const deadline = Date.now() + command.params.timeoutMs;
        while (Date.now() < deadline) {
          if (response.destroyed || !this.live.includes(session) || refusal()) return;
          if (page!.texts.some((text) => text.includes(wanted))) return applied({ matched: true, text: wanted, page: summary(page!) });
          await new Promise((resolve) => setTimeout(resolve, 20));
        }
        return failed("DEADLINE_EXCEEDED");
      }
      case "login.fill":
      case "secret.ask":
      case "secret.fill": {
        if (command.expectedDocumentGeneration === undefined) return failed("INVALID_ARGUMENT");
        this.actions.push({ method, params: command.params, pageId: page!.pageId, document: command.expectedDocumentGeneration });
        if (this.beforeAction?.(session) === true) {
          return this.send(response, 200, { ...base, status: "unknown", errorCode: "OUTCOME_UNKNOWN" });
        }
        const planned = this.actionFailures.shift();
        if (planned !== undefined) {
          return this.send(response, 200, { ...base, status: "failed", errorCode: "INVALID_ARGUMENT", ...planned });
        }
        return this.secretCommand(session, page!, method, command.params, command.taskId,
          (result) => applied({ ...result, ...this.actionExtra.shift() }),
          (reason) => failed("INVALID_ARGUMENT", { failure: { reason } }), () => failed("INVALID_ARGUMENT"));
      }
      case "page.dialog": {
        if (command.expectedDocumentGeneration === undefined) return failed("INVALID_ARGUMENT");
        this.actions.push({ method, params: command.params, pageId: page!.pageId, document: command.expectedDocumentGeneration });
        const planned = this.actionFailures.shift();
        if (planned !== undefined) {
          return this.send(response, 200, { ...base, status: "failed", errorCode: "INVALID_ARGUMENT", ...planned });
        }
        const { dialogId, action, text } = command.params as { dialogId?: string; action?: string; text?: string };
        if (Object.keys(command.params).some((name) => !["dialogId", "action", "text"].includes(name)) ||
          (action !== "accept" && action !== "dismiss")) return failed("INVALID_ARGUMENT");
        const dialog = page!.dialog;
        if (dialog === undefined || dialog.dialogId !== dialogId) return failed("INVALID_ARGUMENT", { failure: { reason: "no_dialog" } });
        this.answers.push({ message: dialog.message, action, ...(text === undefined ? {} : { text }) });
        delete page!.dialog;
        let led: Body = {};
        if (action === "accept") {
          if (dialog.then !== undefined) {
            this.ask(page!, dialog.then);
            led = { dialog: this.dialogOf(page!) };
          }
          if (dialog.href !== undefined) load(page!, dialog.href);
          if (dialog.closes === true) led = this.closeTab(space, page!);
        }
        return applied({ ...led, ...this.actionExtra.shift() });
      }
      case "page.element_click":
      case "page.element_fill":
      case "page.element_select":
      case "page.element_press":
      case "page.scroll": {
        if (command.expectedDocumentGeneration === undefined) return failed("INVALID_ARGUMENT");
        this.actions.push({ method, params: command.params, pageId: page!.pageId, document: command.expectedDocumentGeneration });
        if (this.beforeAction?.(session) === true) {
          return this.send(response, 200, { ...base, status: "unknown", errorCode: "OUTCOME_UNKNOWN" });
        }
        const planned = this.actionFailures.shift();
        if (planned !== undefined) {
          return this.send(response, 200, { ...base, status: "failed", errorCode: "INVALID_ARGUMENT", ...planned });
        }
        const done = (result: Body = {}) => applied({ ...result, ...this.actionExtra.shift() });
        // The browser gives a reason, and nothing else about the element.
        const no = (reason: string, more: Body = {}) => failed("INVALID_ARGUMENT", { failure: { reason, ...more } });
        const notFound = () => no("not_found");
        const target = command.params.target as { ref?: string } | undefined;
        const control = page!.controls.find((candidate) => fakeRef(page!, candidate.id) === target?.ref);
        const link = page!.texts.some((_, index) => fakeRef(page!, 100 + index) === target?.ref);
        if (method === "page.scroll") {
          return target === undefined || control !== undefined || link ? done({ scrolled: command.params.direction !== "left" }) : notFound();
        }
        if (method === "page.element_press") return this.focusElsewhere ? no("focus_moved") : done();
        if (control === undefined && !link) return notFound();
        if (method === "page.element_click") {
          if (control?.disabled === true) return no("disabled");
          if (control?.asks !== undefined) {
            this.ask(page!, control.asks);
            return done({ dialog: this.dialogOf(page!) });
          }
          if (control?.opens !== undefined) {
            if (space.pages.size >= 20) return done({ refused: "too_many_tabs", refusedUrl: control.opens });
            return done({ opened: { pageId: this.open(control.opens, page!.pageId, space).pageId } });
          }
          if (control?.closes === true) return done(this.closeTab(space, page!));
          if (control?.checked !== undefined) control.checked = control.checked === "true" ? "false" : "true";
          if (control?.href !== undefined && this.clickLoadDelayMs > 0) {
            const next = control.href;
            const target = page!;
            target.loading = true;
            setTimeout(() => { delete target.loading; load(target, next); }, this.clickLoadDelayMs).unref();
            return done({ navigating: true });
          }
          if (control?.href !== undefined) load(page!, control.href);
          return done();
        }
        if (method === "page.element_fill") {
          if (control === undefined || !/textfield|searchbox|date|input/i.test(control.role)) {
            return no("not_editable");
          }
          const text = command.params.value as string;
          if (control.movesFocusAfter !== undefined && text.length > control.movesFocusAfter) {
            control.value = text.slice(0, control.movesFocusAfter);
            return no("focus_moved", { inputSent: true, typed: control.movesFocusAfter, of: text.length });
          }
          control.value = text;
          // A handler of the field asks: the command ends before the field is read back.
          if (control.asks !== undefined) {
            this.ask(page!, control.asks);
            return done({ dialog: this.dialogOf(page!) });
          }
          return done({ verified: true, found: true, length: text.length, ...(control.password === true ? {} : { actual: text }) });
        }
        const options = control?.options;
        if (options === undefined) return no("not_select");
        const { value, label, index } = command.params;
        const picked = index !== undefined ? options[index] : options.find((option) => option === (label ?? value));
        if (picked === undefined) return no("option_not_found");
        control!.value = picked;
        return done();
      }
      default: return failed("INVALID_ARGUMENT", method === "page.element_snapshot" ? { failure: { reason: "unsupported_runtime" } } : {});
    }
  }

  /** A tab closes itself; the Space keeps one. */
  private closeTab(space: FakeSpace, page: Page): Body {
    space.pages.delete(page.pageId);
    if (space.pages.size === 0) this.open("about:blank", undefined, space);
    return { closed: true };
  }

  private secretCommand(
    session: FakeSession, page: Page, method: string, params: Body, taskId: string | undefined,
    applied: (result: Body) => void, no: (reason: string) => void,
    invalid: () => void
  ): void {
    const only = (...names: string[]) => Object.keys(params).every((name) => names.includes(name));
    const origin = new URL(page.url).origin;
    const control = (ref: unknown) => page.controls.find((candidate) => fakeRef(page, candidate.id) === ref);
    if (origin.startsWith("http:") && !/^http:\/\/(127\.0\.0\.1|localhost)/.test(origin)) return no("not_secure");
    const usable = (fields: unknown): fields is Field[] => Array.isArray(fields) && fields.length >= 1 && fields.length <= 8 &&
      fields.every((field) => Object.keys(field).sort().join() === "kind,ref" && ["username", "password", "code"].includes(field.kind));
    // "Don't sign in" holds for the task, and only keeps another card away.
    const declined = this.asks.some((ask) => ask.state === "declined" && ask.origin === origin && ask.session === session &&
      ask.taskId === taskId);
    const key = session.programId + " " + origin;
    const refused = this.refused.get(key) ?? new Set<string>();
    const wanted = typeof params.username === "string" ? params.username.toLowerCase() : undefined;
    const matches = (username: string | undefined) => wanted === undefined || username?.toLowerCase() === wanted;
    const typed = [...this.secrets].reverse().find((secret) => secret.kind === "password" && secret.origin === origin &&
      secret.programId === session.programId && secret.unproven !== true && matches(secret.username));
    const saved = this.logins.filter((login) => login.origin === origin);
    const newPassword = (field: Field) => field.kind === "password" && control(field.ref)?.autocomplete === "new-password";
    const fill = (ref: unknown, value: string, secret: boolean) => {
      const field = control(ref)!;
      field.value = value;
      if (secret) {
        field.secret = true;
        this.lastFilled.set(key, value);
      }
    };
    const ask = (kind: FakeAsk["kind"], fields: Field[], extra: Partial<FakeAsk> = {}): void => {
      // One open question for a session and a site: the same one again stays, another one takes its place.
      const open = this.asks.find((candidate) => candidate.state === "waiting" && candidate.session === session &&
        candidate.origin === origin);
      if (open !== undefined && open.kind === kind && open.problem === extra.problem && open.newPassword === extra.newPassword) {
        open.fields = fields;
        return applied({ status: "waiting", askId: open.askId });
      }
      if (open !== undefined) open.state = "withdrawn";
      const made: FakeAsk = { askId: "ask-" + (this.asks.length + 1), session, origin, pageId: page.pageId, kind, fields,
        state: "waiting", ...(taskId === undefined ? {} : { taskId }), ...extra };
      this.asks.push(made);
      applied({ status: "waiting", askId: made.askId });
    };
    if (method === "login.fill") {
      if (!only("usernameRef", "passwordRef", "accountId", "username", "reason") ||
        (params.usernameRef === undefined && params.passwordRef === undefined)) return invalid();
      const named: Field[] = [
        ...(params.usernameRef === undefined ? [] : [{ ref: params.usernameRef as string, kind: "username" as const }]),
        ...(params.passwordRef === undefined ? [] : [{ ref: params.passwordRef as string, kind: "password" as const }])
      ];
      if (named.some((field) => control(field.ref) === undefined)) return no("gone");
      const stale = (value: string) => params.passwordRef !== undefined && refused.has(value);
      const useTyped = params.accountId === undefined && typed !== undefined && !stale(typed.value) ? typed : undefined;
      const matching = params.accountId !== undefined ? saved : saved.filter((login) => matches(login.username));
      let login: FakeLogin | undefined;
      if (useTyped === undefined && matching.length > 0) {
        login = params.accountId !== undefined ? matching.find((candidate) => candidate.accountId === params.accountId)
          : matching.find((candidate) => candidate.username === this.chosen.get(key)) ??
            (matching.length === 1 ? matching[0] : undefined);
        if (login === undefined) {
          return applied({ status: "choose_account", accounts: matching.map(({ accountId, username, lastUsed }) =>
            ({ accountId, username, savedFor: new URL(origin).host, ...(lastUsed === undefined ? {} : { lastUsed }) })) });
        }
        if (stale(login.password)) login = undefined;
      }
      const value = login?.password ?? useTyped?.value;
      if (value === undefined) {
        if (declined) return applied({ status: "declined" });
        return ask(params.usernameRef !== undefined ? "login" : "password", named, {
          ...(params.reason === undefined ? {} : { reason: params.reason as string }),
          ...(refused.size === 0 ? {} : { problem: "refused" })
        });
      }
      if (login !== undefined && params.passwordRef !== undefined && control(params.passwordRef)!.autocomplete === "new-password") {
        return no("wrong_field");
      }
      const username = login?.username ?? useTyped?.username;
      if (login !== undefined) this.chosen.set(key, login.username);
      if (params.usernameRef !== undefined && username !== undefined) fill(params.usernameRef, username, false);
      if (params.passwordRef !== undefined) fill(params.passwordRef, value, true);
      return applied({
        status: "filled", fields: named.map((field) => field.kind), ...(username === undefined ? {} : { username }),
        ...(login === undefined ? { source: "typed" } : { source: "saved", savedFor: new URL(origin).host })
      });
    }
    const fields = params.fields as unknown;
    if (!usable(fields)) return invalid();
    if (fields.some((field) => control(field.ref) === undefined)) return no("gone");
    if (method === "secret.ask") {
      if (!only("kind", "fields", "reason", "problem", "replaces") ||
        (params.problem !== undefined && params.problem !== "refused")) return invalid();
      const kind = params.kind as FakeAsk["kind"];
      const count = (wanted: string) => fields.filter((field) => field.kind === wanted).length;
      const fits = kind === "code" ? count("code") === fields.length
        : kind === "password" ? count("password") === fields.length && fields.length <= 3
          : kind === "login" && count("username") <= 1 && count("password") <= 1 && count("code") === 0;
      if (!fits) return invalid();
      const forNew = fields.some(newPassword);
      // The current and the new one are two secrets.
      if (forNew && fields.some((field) => control(field.ref)?.autocomplete === "current-password")) return no("wrong_field");
      const onlyNew = forNew && fields.every((field) => field.kind !== "password" || newPassword(field));
      if (kind !== "code" && params.problem !== undefined && !forNew && this.lastFilled.has(key)) {
        this.refused.set(key, refused.add(this.lastFilled.get(key)!));
      }
      if (declined) return applied({ status: "declined" });
      if (kind !== "code" && params.problem === undefined && !onlyNew && (saved.length > 0 || typed !== undefined)) {
        return applied({ status: "use_sign_in" });
      }
      return ask(kind, fields, {
        ...(forNew ? { newPassword: true } : {}),
        ...(params.problem === undefined ? {} : { problem: params.problem as string }),
        ...(params.replaces === undefined ? {} : { replaces: params.replaces as string }),
        ...(params.reason === undefined ? {} : { reason: params.reason as string })
      });
    }
    if (!only("secretRef", "fields")) return invalid();
    const secret = this.secrets.find((candidate) => candidate.secretRef === params.secretRef && candidate.programId === session.programId);
    if (secret === undefined) return no("secret_gone");
    if (secret.origin !== origin) return no("site_changed");
    if (fields.some((field) => field.kind !== "username" && field.kind !== secret.kind) ||
      (secret.fields !== undefined && fields.some((field) => !secret.fields!.includes(field.ref)))) return no("wrong_field");
    for (const [index, field] of fields.entries()) {
      if (field.kind === "username") fill(field.ref, secret.username ?? "", false);
      else fill(field.ref, secret.kind === "code" && fields.length > 1 ? secret.value[index] ?? "" : secret.value, true);
    }
    // A code works once.
    if (secret.kind === "code") this.secrets = this.secrets.filter((other) => other !== secret);
    return applied({ status: "filled", fields: fields.map((field) => field.kind) });
  }

  private async secretGet(
    session: FakeSession, response: ServerResponse, command: Body, applied: (result: Body) => void,
    failed: (errorCode: string, extra?: Body) => void
  ): Promise<void> {
    const { askId, waitMs = 0, withdraw } = command.params as { askId: string; waitMs?: number; withdraw?: boolean };
    this.actions.push({ method: "secret.get", params: command.params, pageId: command.pageId, document: command.expectedDocumentGeneration });
    if (waitMs > 25_000 || command.deadlineMs < Date.now() + waitMs) return failed("INVALID_ARGUMENT");
    const ask = this.asks.find((candidate) => candidate.askId === askId && candidate.session === session);
    if (ask === undefined) return failed("INVALID_ARGUMENT", { failure: { reason: "secret_gone" } });
    if (withdraw === true && ask.state === "waiting") ask.state = "withdrawn";
    const gone = () => {
      const page = session.space!.pages.get(ask.pageId);
      return page === undefined || new URL(page.url).origin !== ask.origin;
    };
    const until = Date.now() + waitMs;
    while (ask.state === "waiting" && !gone() && Date.now() < until && this.live.includes(session) && !response.destroyed) {
      await new Promise((resolve) => setTimeout(resolve, 20));
    }
    if (!this.live.includes(session)) return this.error(response, 401, "SESSION_ENDED", "Unknown token.");
    if (ask.state === "waiting" && gone()) return failed("INVALID_ARGUMENT", { failure: { reason: "site_changed" } });
    return applied({
      status: ask.state,
      ...(ask.state !== "given" ? {} : { secretRef: ask.secretRef, ...(ask.username === undefined ? {} : { username: ask.username }) })
    });
  }
}

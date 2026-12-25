// Signing in and secrets on the local connection (sections 4, 5 and 10 of
// .agents/tasks/2026-12-25/01-agent-actions/DESIGN.md). The browser holds every password and code; this server
// only names fields and passes references on. An answer of the browser is read field by field, and nothing else
// of it reaches the agent.

/** What goes into a field. */
export type FieldKind = "username" | "password" | "code";

/** The fields a tool call names, by the agent's refs. */
export interface SecretFields {
  usernameRef?: string;
  passwordRefs?: string[];
  codeRefs?: string[];
}

export interface Account {
  accountId: string;
  username: string;
  /** The host the login was saved for. */
  savedFor?: string;
  usedLast: boolean;
}

export type SignInAnswer =
  | { status: "filled"; fields: string[]; username?: string; savedFor?: string }
  | { status: "choose_account"; accounts: Account[] }
  | { status: "waiting"; askId: string }
  | { status: "declined" }
  | { status: "no_saved_login" };

export type AskAnswer =
  | { status: "waiting"; askId: string }
  | { status: "use_sign_in" }
  | { status: "declined" }
  | { status: "no_card" };

export const SECRET_STATES = ["waiting", "given", "declined", "cancelled", "withdrawn"] as const;

export interface SecretStatusAnswer {
  status: (typeof SECRET_STATES)[number];
  secretRef?: string;
  username?: string;
}

const record = (value: unknown): Record<string, unknown> =>
  value !== null && typeof value === "object" && !Array.isArray(value) ? value as Record<string, unknown> : {};

/** A short string of the browser's answer. */
function short(value: unknown, max = 200): string | undefined {
  if (typeof value !== "string" || value === "") return undefined;
  return value.length > max ? value.slice(0, max) + "..." : value;
}

/** An id is passed back as it is, so one that is too long is not an id. */
function id(value: unknown): string | undefined {
  return typeof value === "string" && value !== "" && value.length <= 64 ? value : undefined;
}

/** The accounts to choose from. `lastUsed` is a time; the one with the latest was used last. */
function accountsOf(value: unknown): Account[] {
  const entries = (Array.isArray(value) ? value : []).map(record);
  const time = (entry: Record<string, unknown>): number => typeof entry.lastUsed === "number" && entry.lastUsed > 0 ? entry.lastUsed : 0;
  const latest = Math.max(0, ...entries.map(time));
  return entries.flatMap((entry) => {
    const accountId = id(entry.accountId);
    if (accountId === undefined || typeof entry.username !== "string") return [];
    const savedFor = short(entry.savedFor, 300);
    return [{
      accountId, username: short(entry.username) ?? "", ...(savedFor === undefined ? {} : { savedFor }),
      usedLast: latest > 0 && time(entry) === latest
    }];
  });
}

/** Each parser answers undefined for a shape it does not know. */
export function signInAnswer(result: unknown): SignInAnswer | undefined {
  const value = record(result);
  switch (value.status) {
    case "filled": {
      const fields = Array.isArray(value.fields)
        ? value.fields.filter((field): field is string => field === "username" || field === "password") : [];
      const username = short(value.username);
      const savedFor = short(value.savedFor, 300);
      return { status: "filled", fields, ...(username === undefined ? {} : { username }), ...(savedFor === undefined ? {} : { savedFor }) };
    }
    case "choose_account": {
      const accounts = accountsOf(value.accounts);
      return accounts.length === 0 ? undefined : { status: "choose_account", accounts };
    }
    case "waiting": {
      const askId = id(value.askId);
      return askId === undefined ? undefined : { status: "waiting", askId };
    }
    case "declined": return { status: "declined" };
    case "no_saved_login": return { status: "no_saved_login" };
    default: return undefined;
  }
}

export function askAnswer(result: unknown): AskAnswer | undefined {
  const value = record(result);
  if (value.status === "use_sign_in" || value.status === "declined" || value.status === "no_card") return { status: value.status };
  const askId = value.status === "waiting" ? id(value.askId) : undefined;
  return askId === undefined ? undefined : { status: "waiting", askId };
}

export function secretStatusAnswer(result: unknown): SecretStatusAnswer | undefined {
  const value = record(result);
  const status = SECRET_STATES.find((state) => state === value.status);
  if (status === undefined) return undefined;
  if (status !== "given") return { status };
  const secretRef = id(value.secretRef);
  const username = short(value.username);
  return { status, ...(secretRef === undefined ? {} : { secretRef }), ...(username === undefined ? {} : { username }) };
}

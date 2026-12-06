#!/usr/bin/env bun
/**
 * Redaction pass for the tour's raw run directory.
 *
 *   bun redact.ts RAW_DIR OUT_DIR [--text-only] [--dex-credentials FILE] [--literal-env NAME]...
 *
 * Copies RAW_DIR to OUT_DIR, rewriting text files (.log .jsonl .json .tsv .txt).
 * By default PNG/MP4 are copied verbatim; with --text-only they are never
 * copied (and any that exist in RAW_DIR are reported as excluded). Excluded
 * entirely in both modes: the throwaway browser profile (cookies, history),
 * process id files and crash dumps (process memory). After rewriting it scans
 * the output for leaked secrets and exits 1 (removing the offending file) if
 * any remain. Raw files are never printed.
 *
 * Screenshots and video are NOT scrubbed, so they may only be produced by the
 * scripted tour, which drives synthetic fixture accounts and loopback pages
 * (the sign-in password field renders as dots). The live session, where a
 * human drives the browser and could sign in to real sites, always runs with
 * --text-only: media from it is never uploaded.
 *
 * Secret literals: Dex fixture credentials, the native bridge token and the
 * control-plane bearer are passed in by redact.sh. VNC_PASSWORD, TS_AUTHKEY,
 * GH_TOKEN and GITHUB_TOKEN are replaced as literals only if they are present
 * in this process's environment; the workflow's redact steps do not set them
 * (the pattern rules and the default-deny design are what cover those values).
 */
import { copyFileSync, existsSync, mkdirSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { extname, join, relative } from "node:path";

const TEXT_EXTENSIONS = new Set([".log", ".jsonl", ".json", ".tsv", ".txt"]);
const COPY_EXTENSIONS = new Set([".png", ".mp4"]);
const EXCLUDED_NAMES = new Set(["profile-throwaway", "tour.pid", "browser.pid", "crashes", "desktop.env", "vnc.pass", "vnc.rfbauth"]);

export interface RedactionResult {
  text: string;
  replacements: number;
}

const SENSITIVE_KEY = "access_token|id_token|refresh_token|token|code|state|password|passwd|secret|session_?id|authorization|cookie|x-cloud-chrome-native-bridge|api[_-]?key|authkey";

/** Ordered pattern rules; literal secrets are applied first. */
export function redactText(input: string, literals: readonly string[] = []): RedactionResult {
  let text = input;
  let replacements = 0;
  const swap = (pattern: RegExp, replacement: string | ((match: string, ...groups: string[]) => string)) => {
    text = text.replace(pattern, (...args) => {
      replacements += 1;
      const match = args[0] as string;
      return typeof replacement === "string" ? replacement : replacement(match, ...(args.slice(1, -2) as string[]));
    });
  };

  for (const literal of [...new Set(literals)].filter((value) => value.length >= 6).sort((a, b) => b.length - a.length)) {
    swap(new RegExp(literal.replace(/[.*+?^${}()|[\]\\]/g, "\\$&"), "g"), "[REDACTED:secret]");
  }
  // Whole-value header rules first: the generic rule below stops at whitespace and ';', which would leave
  // `Cookie: a=b; c=d` partly intact and `Authorization: Basic <short>` unredacted.
  swap(/\b(authorization|proxy-authorization|set-cookie|cookie)(\s*:\s*)[^\r\n]+/gi, (_match, name = "", separator = "") => `${name}${separator}[REDACTED]`);
  swap(/("(?:authorization|proxy-authorization|set-cookie|cookie)"\s*:\s*)"[^"]*"/gi, (_match, prefix = "") => `${prefix}"[REDACTED]"`);
  // Credentials in URL userinfo (scheme://user:pass@host).
  swap(/\b((?:https?|wss?|ftp):\/\/)[^\s/@"'<>]+@/gi, (_match, scheme = "") => `${scheme}[REDACTED]@`);
  swap(/Bearer\s+[A-Za-z0-9._~+/=-]{8,}/g, "Bearer [REDACTED]");
  swap(/\beyJ[A-Za-z0-9_-]{5,}\.[A-Za-z0-9_-]{5,}\.[A-Za-z0-9_-]*/g, "[REDACTED:jwt]");
  swap(/\btskey-[A-Za-z0-9-]{8,}/g, "[REDACTED:tskey]");
  swap(/\b(?:gh[pousr]_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,})/g, "[REDACTED:github-token]");
  // key=value, key: value and "key":"value" forms.
  swap(new RegExp(`(["']?(?:${SENSITIVE_KEY})["']?\\s*[=:]\\s*)(["']?)(?!\\[REDACTED)[^\\s"',;&}]+\\2`, "gi"), (_match, prefix = "") => `${prefix}"[REDACTED]"`);
  // URLs: drop query and fragment everywhere; drop the path of non-loopback hosts.
  swap(/(https?:\/\/[^\s"'<>?#]+)[?#][^\s"'<>]*/g, (_match, base = "") => `${base}?[query-redacted]`);
  swap(/(https?:\/\/(?!127\.0\.0\.1|localhost|\[::1\])[^/\s"'<>?#]+)\/[^\s"'<>?#]+/g, (_match, host = "") => `${host}/[path-redacted]`);
  // Long opaque blobs that are not plain lowercase hex digests (those are build hashes the analysis needs).
  swap(/\b(?![0-9a-f]+\b)[A-Za-z0-9_-]{43,}\b/g, "[REDACTED:blob]");
  return { text, replacements };
}

/** Patterns that must never survive redaction. Returns the names of rules that still match. */
export function findLeaks(text: string, literals: readonly string[] = []): string[] {
  const leaks: string[] = [];
  for (const literal of literals.filter((value) => value.length >= 6)) {
    if (text.includes(literal)) leaks.push("literal-secret");
  }
  if (/\b(?:authorization|proxy-authorization|set-cookie|cookie)\s*:\s*(?!\[REDACTED\])\S/i.test(text)) leaks.push("auth-header");
  if (/\b(?:https?|wss?|ftp):\/\/(?!\[REDACTED\]@)[^\s/@"'<>]+@/i.test(text)) leaks.push("url-userinfo");
  if (/Bearer\s+(?!\[REDACTED\])[A-Za-z0-9._~+/=-]{8,}/.test(text)) leaks.push("bearer");
  if (/\beyJ[A-Za-z0-9_-]{5,}\.[A-Za-z0-9_-]{5,}\./.test(text)) leaks.push("jwt");
  if (/\btskey-[A-Za-z0-9-]{8,}/.test(text)) leaks.push("tskey");
  if (/\b(?:gh[pousr]_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,})/.test(text)) leaks.push("github-token");
  return [...new Set(leaks)];
}

export interface RedactRunOptions {
  rawDir: string;
  outDir: string;
  literals: string[];
  /** When true, PNG/MP4 are never copied to outDir (live sessions, where a human drives the browser). */
  textOnly?: boolean;
}

export interface RedactRunResult {
  filesRewritten: number;
  filesCopied: number;
  filesExcluded: string[];
  replacements: number;
  leaks: Array<{ file: string; rules: string[] }>;
}

export function redactRun(options: RedactRunOptions): RedactRunResult {
  const result: RedactRunResult = { filesRewritten: 0, filesCopied: 0, filesExcluded: [], replacements: 0, leaks: [] };
  mkdirSync(options.outDir, { recursive: true });
  const walk = (directory: string) => {
    for (const name of readdirSync(directory)) {
      const source = join(directory, name);
      const relativePath = relative(options.rawDir, source);
      if (EXCLUDED_NAMES.has(name)) {
        result.filesExcluded.push(relativePath);
        continue;
      }
      const info = statSync(source);
      const target = join(options.outDir, relativePath);
      if (info.isDirectory()) {
        mkdirSync(target, { recursive: true });
        walk(source);
      } else if (TEXT_EXTENSIONS.has(extname(name))) {
        const redacted = redactText(readFileSync(source, "utf8"), options.literals);
        writeFileSync(target, redacted.text);
        result.filesRewritten += 1;
        result.replacements += redacted.replacements;
        const rules = findLeaks(redacted.text, options.literals);
        if (rules.length > 0) {
          rmSync(target);
          result.leaks.push({ file: relativePath, rules });
        }
      } else if (COPY_EXTENSIONS.has(extname(name)) && !options.textOnly) {
        copyFileSync(source, target);
        result.filesCopied += 1;
      } else {
        result.filesExcluded.push(relativePath);
      }
    }
  };
  walk(options.rawDir);
  return result;
}

export function literalsFromEnvironment(env: Record<string, string | undefined>, names: string[]): string[] {
  return names.flatMap((name) => (env[name] ? [env[name]!] : []));
}

export function literalsFromDexCredentials(path: string): string[] {
  if (!existsSync(path)) return [];
  const parsed = JSON.parse(readFileSync(path, "utf8")) as Array<{ email?: string; password?: string }>;
  return parsed.flatMap((login) => [login.password, login.email].filter((value): value is string => typeof value === "string"));
}

if (import.meta.main) {
  const args = process.argv.slice(2);
  const [rawDir, outDir] = args;
  if (!rawDir || !outDir) {
    console.error("usage: redact.ts RAW_DIR OUT_DIR [--text-only] [--dex-credentials FILE] [--literal-env NAME]...");
    process.exit(2);
  }
  let textOnly = false;
  const literals: string[] = literalsFromEnvironment(process.env, ["VNC_PASSWORD", "TS_AUTHKEY", "GH_TOKEN", "GITHUB_TOKEN"]);
  for (let index = 2; index < args.length; index += 2) {
    const flag = args[index];
    if (flag === "--text-only") {
      textOnly = true;
      index -= 1;
      continue;
    }
    const value = args[index + 1];
    if (!value) {
      console.error(`${flag} needs a value`);
      process.exit(2);
    }
    if (flag === "--dex-credentials") literals.push(...literalsFromDexCredentials(value));
    else if (flag === "--literal-env") literals.push(...literalsFromEnvironment(process.env, [value]));
    else {
      console.error(`unknown option ${flag}`);
      process.exit(2);
    }
  }
  const outcome = redactRun({ rawDir, outDir, literals, textOnly });
  console.log(`redaction: ${outcome.filesRewritten} text files rewritten (${outcome.replacements} replacements), ${outcome.filesCopied} media files copied${textOnly ? " (text-only mode)" : ""}, ${outcome.filesExcluded.length} excluded`);
  if (outcome.leaks.length > 0) {
    for (const leak of outcome.leaks) console.error(`LEAK after redaction in ${leak.file}: ${leak.rules.join(", ")} (file removed from output)`);
    process.exit(1);
  }
}

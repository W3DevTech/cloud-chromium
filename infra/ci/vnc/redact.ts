#!/usr/bin/env bun
/**
 * Redaction pass for the tour's raw run directory.
 *
 *   bun redact.ts RAW_DIR OUT_DIR [--dex-credentials FILE] [--literal-env NAME]...
 *
 * Copies RAW_DIR to OUT_DIR, rewriting text files (.log .jsonl .json .tsv .txt)
 * and copying PNG/MP4 verbatim. Excluded entirely: the throwaway browser
 * profile (cookies, history), process id files and crash dumps (process
 * memory). After rewriting it scans the output for leaked secrets and exits 1
 * (removing the offending file) if any remain. Raw files are never printed.
 *
 * Screenshots and video are not scrubbed. They show only synthetic fixture
 * accounts and loopback pages; the sign-in password field renders as dots.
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
  swap(/Bearer\s+[A-Za-z0-9._~+/=-]{8,}/g, "Bearer [REDACTED]");
  swap(/\beyJ[A-Za-z0-9_-]{5,}\.[A-Za-z0-9_-]{5,}\.[A-Za-z0-9_-]*/g, "[REDACTED:jwt]");
  swap(/\btskey-[A-Za-z0-9-]{8,}/g, "[REDACTED:tskey]");
  swap(/\b(?:gh[pousr]_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,})/g, "[REDACTED:github-token]");
  // key=value, key: value and "key":"value" forms.
  swap(new RegExp(`(["']?(?:${SENSITIVE_KEY})["']?\\s*[=:]\\s*)(["']?)[^\\s"',;&}]+\\2`, "gi"), (_match, prefix = "") => `${prefix}"[REDACTED]"`);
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
      } else if (COPY_EXTENSIONS.has(extname(name))) {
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
    console.error("usage: redact.ts RAW_DIR OUT_DIR [--dex-credentials FILE] [--literal-env NAME]...");
    process.exit(2);
  }
  const literals: string[] = literalsFromEnvironment(process.env, ["VNC_PASSWORD", "TS_AUTHKEY", "GH_TOKEN", "GITHUB_TOKEN"]);
  for (let index = 2; index < args.length; index += 2) {
    const flag = args[index];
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
  const outcome = redactRun({ rawDir, outDir, literals });
  console.log(`redaction: ${outcome.filesRewritten} text files rewritten (${outcome.replacements} replacements), ${outcome.filesCopied} media files copied, ${outcome.filesExcluded.length} excluded`);
  if (outcome.leaks.length > 0) {
    for (const leak of outcome.leaks) console.error(`LEAK after redaction in ${leak.file}: ${leak.rules.join(", ")} (file removed from output)`);
    process.exit(1);
  }
}

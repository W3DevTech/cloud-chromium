import { ContractErrorException } from "@cloud-chrome/contracts";

export interface RefSelector {
  kind: "ref";
  value: string;
}

export interface TextSelector {
  kind: "text";
  value: string;
}

export interface RoleSelector {
  kind: "role";
  role: string;
  name?: string;
}

export interface CssSelector {
  kind: "css";
  value: string;
}

export type Selector = RefSelector | TextSelector | RoleSelector | CssSelector;
export type SelectorInput = string | Selector;

/** A CSS selector per iframe boundary, from the top page into the target frame. */
export function parseFramePath(input: SelectorInput): string[] {
  if (typeof input !== "string") {
    const selector = validateSelector(input);
    if (selector.kind !== "css") {
      throw invalid("Frame paths require CSS iframe selectors");
    }
    return [selector.value];
  }
  const value = input.trim();
  const body = value.startsWith("css:") ? value.slice(4) : value.startsWith("css=") ? value.slice(4) : value;
  const segments = body.split(/\s+>>>\s+/);
  if (segments.length < 1 || segments.length > 3 || segments.some((segment) => segment.length === 0)) {
    throw invalid("Frame paths support at most three iframe selectors");
  }
  return segments.map((segment) => {
    const selector = parseSelector("css:" + segment);
    if (selector.kind !== "css") {
      throw invalid("Frame paths require CSS iframe selectors");
    }
    return selector.value;
  });
}

export function parseSelector(input: SelectorInput): Selector {
  if (typeof input !== "string") {
    return validateSelector(input);
  }

  const value = input.trim();
  if (value.length === 0) {
    throw invalid("Selector must not be empty");
  }

  const prefixed = /^(ref|text|role|css)[:=](.*)$/s.exec(value);
  if (prefixed === null) {
    throw invalid("Selector must use ref, text, role, or css grammar");
  }

  const [, kind, body] = prefixed;
  if (kind === "ref") {
    if (!/^[A-Za-z0-9._-]+$/.test(body)) {
      throw invalid("Ref selector is invalid");
    }
    return { kind: "ref", value: body };
  }
  if (kind === "text") {
    if (body.length === 0 || /[\u0000-\u001f\u007f]/.test(body)) {
      throw invalid("Text selector is invalid");
    }
    return { kind: "text", value: body };
  }
  if (kind === "role") {
    return parseRole(body);
  }
  if (!isSupportedCss(body)) {
    throw invalid("CSS selector uses unsupported syntax");
  }
  return { kind: "css", value: body };
}

function parseRole(body: string): RoleSelector {
  const match = /^([A-Za-z][A-Za-z0-9_-]*)(?:\[name=(?:"([^"]+)"|'([^']+)'|([A-Za-z0-9 _-]+))\])?$/.exec(body);
  if (match === null) {
    throw invalid("Role selector is invalid");
  }
  const [, role, doubleQuotedName, singleQuotedName, bareName] = match;
  const name = doubleQuotedName ?? singleQuotedName ?? bareName;
  return name === undefined ? { kind: "role", role } : { kind: "role", role, name };
}

function validateSelector(selector: Selector): Selector {
  if (selector.kind === "ref") {
    return parseSelector("ref:" + selector.value);
  }
  if (selector.kind === "text") {
    return parseSelector("text:" + selector.value);
  }
  if (selector.kind === "role") {
    return parseSelector(
      "role:" + selector.role + (selector.name === undefined ? "" : "[name=\"" + selector.name + "\"]")
    );
  }
  return parseSelector("css:" + selector.value);
}

function isSupportedCss(value: string): boolean {
  if (value.length === 0 || value.includes(",") || value.includes(":") || value.includes(";")) {
    return false;
  }
  const parts = value.replace(/\s*>\s*/g, " > ").trim().split(/\s+/);
  if (parts.length === 0 || parts[0] === ">" || parts[parts.length - 1] === ">") {
    return false;
  }
  const token = /^(?:(?:[A-Za-z][A-Za-z0-9_-]*|\*|#[A-Za-z0-9_-]+|\.[A-Za-z0-9_-]+|\[[A-Za-z0-9_-]+(?:=(?:"[^"]*"|'[^']*'|[A-Za-z0-9_.-]+))?\]))+$/;
  let previousWasChild = false;
  for (const part of parts) {
    if (part === ">") {
      if (previousWasChild) {
        return false;
      }
      previousWasChild = true;
      continue;
    }
    if (!token.test(part)) {
      return false;
    }
    previousWasChild = false;
  }
  return !previousWasChild;
}

function invalid(message: string): ContractErrorException {
  return new ContractErrorException("INVALID_ARGUMENT", message);
}

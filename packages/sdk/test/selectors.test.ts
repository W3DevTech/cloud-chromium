import { describe, expect, test } from "bun:test";
import { parseSelector } from "../src";

describe("SDK selector grammar", () => {
  test("parses supported ref, text, role, and CSS selectors", () => {
    expect(parseSelector("ref:continue")).toEqual({ kind: "ref", value: "continue" });
    expect(parseSelector("text:Continue securely")).toEqual({
      kind: "text",
      value: "Continue securely"
    });
    expect(parseSelector("role:button[name=\"Continue\"]")).toEqual({
      kind: "role",
      role: "button",
      name: "Continue"
    });
    expect(parseSelector("css:main > button.primary")).toEqual({
      kind: "css",
      value: "main > button.primary"
    });
  });

  test("rejects unsupported or ambiguous syntax before dispatch", () => {
    for (const selector of ["#continue", "xpath=//button", "css:button:has(a)", "ref:"]) {
      expect(() => parseSelector(selector)).toThrow();
    }
  });
});

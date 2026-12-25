import assert from "node:assert/strict";
import { test } from "node:test";
import { titleBarTheme } from "./titleBar.ts";

test("the title bar is as light or dark as the page", () => {
  for (const dark of ["#0b0d12", "#1a1030", "#000000", "#2a2c30", "#1a2340"]) assert.equal(titleBarTheme(dark), "dark");
  for (const light of ["#b9bdc6", "#e5eaf3", "#d6ecf8", "#e9edf1"]) assert.equal(titleBarTheme(light), "light");
});

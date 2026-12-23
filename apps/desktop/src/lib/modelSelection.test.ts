import { strict as assert } from "node:assert";
import { test } from "node:test";
import { selectedModelId } from "./modelSelection.ts";

const phonon = { id: "phonon-2-en", family: "phonon", is_default: true } as const;
const whisper = { id: "whisper-base-multilingual", family: "whisper", is_default: false } as const;

test("a single-model catalog selects Phonon even with stale settings", () => {
  assert.equal(selectedModelId([]), undefined);
  assert.equal(selectedModelId([phonon]), phonon.id);
  assert.equal(selectedModelId([phonon], "english"), phonon.id);
  assert.equal(selectedModelId([phonon], "multilingual"), phonon.id);
});

test("multilingual Whisper remains selectable where available", () => {
  assert.equal(selectedModelId([phonon, whisper], "english"), phonon.id);
  assert.equal(selectedModelId([phonon, whisper], "multilingual"), whisper.id);
});

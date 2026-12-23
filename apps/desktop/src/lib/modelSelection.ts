import type { ModelEntry } from "../ipc";

// Only Windows/Linux offer multilingual Whisper. A stale selection on macOS
// must still point at the default model for onboarding and download status.
export function selectedModelId(
  catalog: ReadonlyArray<Pick<ModelEntry, "family" | "id" | "is_default">>,
  language?: string,
): string | undefined {
  const multilingual = language === "multilingual"
    ? catalog.find((model) => model.family === "whisper")
    : undefined;
  return (multilingual ?? catalog.find((model) => model.is_default))?.id;
}

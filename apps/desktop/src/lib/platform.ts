/**
 * The only module that talks to the desktop shell, Bezel, through `window.bezel`.
 *
 * What the app must provide: capabilities `ipc`, `window:control`,
 * `dialog` and `opener`; `fileDrops` on the main window; every other window
 * opened with `?window=<label>` in its URL.
 */
export type Event<T> = { event: string; id: number; payload: T };
export type EventCallback<T> = (event: Event<T>) => void;
export type UnlistenFn = () => void;
type Position = { x: number; y: number };
export type DragDropEvent =
  | { type: "enter" | "drop"; paths: string[]; position: Position }
  | { type: "leave" };
type OpenOptions = {
  title?: string;
  directory?: boolean;
  multiple?: boolean;
  /** An absolute path where the chooser opens. */
  defaultPath?: string;
  filters?: { name: string; extensions: string[] }[];
};
type Opened<T extends OpenOptions> = T["multiple"] extends true ? string[] | null : string | null;

type Bezel = {
  invoke(cmd: string, payload?: unknown): Promise<unknown>;
  on(name: string, handler: (detail: unknown) => void): () => void;
};

function bezel(): Bezel {
  const native = (window as Window & { bezel?: Bezel }).bezel;
  if (!native) throw new Error("This page works only inside the UltraVox app.");
  return native;
}

/** Rejects with the command's error string rather than an Error. */
export async function invoke<T>(cmd: string, args?: unknown): Promise<T> {
  try {
    return (await bezel().invoke(cmd, args)) as T;
  } catch (error) {
    throw error instanceof Error ? error.message : error;
  }
}

let listenerId = 0;

function on<T>(name: string, handler: EventCallback<T>): UnlistenFn {
  const id = ++listenerId;
  return bezel().on(name, (payload) => handler({ event: name, id, payload: payload as T }));
}

export async function listen<T>(event: string, handler: EventCallback<T>): Promise<UnlistenFn> {
  return on(event, handler);
}

export function getCurrentWindow(): {
  label: string;
  startDragging(): Promise<void>;
  /** The colors of the title bar that the system draws. */
  setTheme(theme: "light" | "dark"): Promise<void>;
} {
  return {
    // Bezel has no synchronous label lookup, so it travels in the URL.
    label: new URLSearchParams(window.location.search).get("window") ?? "main",
    startDragging: () => invoke<void>("bezel.window.startDragging", {}),
    setTheme: (value) => invoke<void>("bezel.window.setTheme", { value }),
  };
}

type Dropped = { paths?: string[]; x?: number; y?: number };

export function getCurrentWebview(): { onDragDropEvent(handler: EventCallback<DragDropEvent>): Promise<UnlistenFn> } {
  return {
    async onDragDropEvent(handler) {
      const stops = (["enter", "drop", "leave"] as const).map((type) =>
        on<Dropped | null>(type === "drop" ? "bezel:drop" : `bezel:drag-${type}`, ({ event, id, payload }) =>
          handler({
            event,
            id,
            payload: type === "leave"
              ? { type }
              : { type, paths: payload?.paths ?? [], position: { x: payload?.x ?? 0, y: payload?.y ?? 0 } },
          })),
      );
      return () => stops.forEach((stop) => stop());
    },
  };
}

/** Native file or folder chooser. */
export function open<T extends OpenOptions>({ title, directory, multiple, defaultPath, filters }: T): Promise<Opened<T>> {
  return invoke("bezel.dialog.openFile", {
    title,
    directory,
    multiple,
    defaultPath,
    extensions: filters?.flatMap((filter) => filter.extensions).join(","),
  });
}

/** Open a link outside the app. */
export function openExternal(url: string): Promise<void> {
  return invoke<void>("bezel.opener.openUrl", { url });
}

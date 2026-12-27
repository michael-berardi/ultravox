import { useCallback, useEffect, useRef, useState } from "react";
import { UpdateButton } from "../components/UpdateButton";
import { BrandMark, proBrandSuffix, startHeaderDrag } from "../components/BrandMark";
import { ProLockBadge, ProLockPrompt } from "../components/ProLock";
import { DropOverlay } from "../components/DropOverlay";
import { RecordingSurround } from "../components/ReactiveMeter";
import { useDelayedVisibility } from "../components/useDelayedVisibility";
import { voicePhase } from "../components/voiceGlowLifecycle";
import { getCurrentWebview } from "../lib/platform";
import type { AppStatus } from "../App";
import { isProLockedError, proLockedMessage, type ProStatus } from "../lib/proStatus";
import {
  listRecordings,
  searchRecordings,
  deleteRecording,
  deleteAllRecordings,
  startRecording,
  stopRecording,
  importUrl,
  importFile,
  startMeeting,
  startLecture,
  stopMeeting,
  exportRecording,
  retryTranscription,
  copyToClipboard,
  prepareModel,
  isModelDownloaded,
  getModelCatalog,
  getModelProgress,
  getSettings,
  getAppStatus,
  getInputLevel,
  setSettings,
  onRecordingAdded,
  onRecordingDeleted,
  onRecordingStarted,
  onRecordingStopped,
  onSettingsChanged,
  onMeetingStateChanged,
  onUrlImportProgress,
  type RecordingRow,
  type AppConfig,
  type ModelEntry,
} from "../ipc";
import { selectedModelId as resolveModelId } from "../lib/modelSelection";
import type { UnlistenFn } from "../lib/platform";

interface MainWindowProps {
  status: AppStatus;
  initialRecording: boolean;
  initialMeeting: boolean;
  pro: ProStatus;
  onOpenPro: () => void;
  onOpenSettings: () => void;
  onOpenStudio?: () => void;
}


// Keep in sync with IMPORTABLE_EXTENSIONS in clack/app/src/commands.clack.
const IMPORTABLE_EXTENSIONS: Record<string, true> = {
  wav: true, wave: true, mp3: true, m4a: true, m4b: true, mp4: true, m4v: true, mov: true,
  aac: true, flac: true, ogg: true, oga: true, opus: true, webm: true, aif: true, aiff: true,
  caf: true, alac: true,
};

function importablePaths(paths: string[]): string[] {
  return paths.filter(
    (path) => IMPORTABLE_EXTENSIONS[path.split(".").pop()?.toLowerCase() ?? ""],
  );
}

function isProcessingRecording(row: RecordingRow): boolean {
  return ["pending", "converting", "transcribing"].includes(row.status);
}

export function MainWindow({
  status,
  initialRecording,
  initialMeeting,
  pro,
  onOpenPro,
  onOpenSettings,
  onOpenStudio,
}: MainWindowProps) {
  const proUnlocked = pro.unlocked;
  const proLocked = pro.available && !pro.unlocked;
  const [recording, setRecording] = useState(initialRecording);
  const [recordingStarting, setRecordingStarting] = useState(false);
  const [meeting, setMeeting] = useState(initialMeeting);
  const [lecture, setLecture] = useState(false);
  const [meetingPending, setMeetingPending] = useState(false);
  const [lecturePending, setLecturePending] = useState(false);
  const [urlOpen, setUrlOpen] = useState(false);
  const [urlValue, setUrlValue] = useState("");
  const [urlImporting, setUrlImporting] = useState(false);
  const [urlProgress, setUrlProgress] = useState(0);
  const [urlStatus, setUrlStatus] = useState("");
  const [urlError, setUrlError] = useState<string | null>(null);
  const [dropActive, setDropActive] = useState(false);
  const [fileImporting, setFileImporting] = useState(0);
  const [recordings, setRecordings] = useState<RecordingRow[]>([]);
  // Activity must not disappear when history search filters out the work row.
  const [processingRows, setProcessingRows] = useState<Record<string, RecordingRow>>({});
  const [search, setSearch] = useState("");
  const [loading, setLoading] = useState(true);
  const [config, setConfig] = useState<AppConfig | null>(null);
  const [downloaded, setDownloaded] = useState<Record<string, boolean>>({});
  const [catalog, setCatalog] = useState<ModelEntry[]>([]);
  const [modelStatusLoading, setModelStatusLoading] = useState(true);
  const [preparingModelId, setPreparingModelId] = useState<string | null>(null);
  const [modelProgress, setModelProgress] = useState<Record<string, number>>({});
  const [modelError, setModelError] = useState<string | null>(null);
  const [activityError, setActivityError] = useState<string | null>(null);
  const [proLockNotice, setProLockNotice] = useState<string | null>(null);
  const [historyError, setHistoryError] = useState<string | null>(null);
  const [historyOpen, setHistoryOpen] = useState(false);
  const [deletingAll, setDeletingAll] = useState(false);
  const [confirmingDeleteAll, setConfirmingDeleteAll] = useState(false);
  const [deleteAllError, setDeleteAllError] = useState<string | null>(null);
  const searchRef = useRef(search);
  const configRef = useRef<AppConfig | null>(null);
  const lectureRef = useRef(false);
  const recordingsRequestRef = useRef(0);

  const mainRef = useRef<HTMLElement>(null);
  const historyModalRef = useRef<HTMLDivElement>(null);
  const viewAllRef = useRef<HTMLButtonElement>(null);
  const urlModalRef = useRef<HTMLElement>(null);
  const transcribeUrlRef = useRef<HTMLButtonElement>(null);
  const urlStatusRef = useRef<HTMLDivElement>(null);
  const deleteAllButtonRef = useRef<HTMLButtonElement>(null);
  const cancelDeleteAllRef = useRef<HTMLButtonElement>(null);
  const wasHistoryOpenRef = useRef(false);
  const wasConfirmingDeleteAllRef = useRef(false);
  const wasUrlOpenRef = useRef(false);

  const closeHistory = () => {
    setHistoryOpen(false);
    setSearch("");
    setConfirmingDeleteAll(false);
    setDeleteAllError(null);
    setHistoryError(null);
  };

  const refreshRecordings = useCallback(async () => {
    const requestId = ++recordingsRequestRef.current;
    const query = searchRef.current.trim();
    try {
      const rows = query ? await searchRecordings(query) : await listRecordings();
      if (requestId === recordingsRequestRef.current) {
        setRecordings(rows);
        if (!query) {
          setProcessingRows(Object.fromEntries(rows.filter(isProcessingRecording).map((row) => [row.id, row])));
        }
        setHistoryError(null);
      }
    } catch (loadError) {
      if (requestId === recordingsRequestRef.current) {
        setHistoryError(`Could not load messages: ${String(loadError)}`);
      }
    } finally {
      if (requestId === recordingsRequestRef.current) {
        setLoading(false);
      }
    }
  }, []);

  const refreshCatalog = useCallback(async () => {
    setModelStatusLoading(true);
    try {
      const modelCatalog = await getModelCatalog();
      const visibleCatalog = modelCatalog.models;
      const statuses = Object.fromEntries(
        await Promise.all(
          visibleCatalog.map(async (model) => [
            model.id,
            await isModelDownloaded(model.id),
          ] as const),
        ),
      );
      setCatalog(visibleCatalog);
      setDownloaded(statuses);
      setModelError(
        visibleCatalog.some((model) => model.is_default)
          ? null
          : "The model catalog is incomplete. Restart UltraVox and try again.",
      );
    } catch (catalogError) {
      setModelError(`Could not load model status: ${String(catalogError)}`);
    } finally {
      setModelStatusLoading(false);
    }
  }, []);

  useEffect(() => {
    setRecording(initialRecording);
  }, [initialRecording]);

  useEffect(() => {
    setMeeting(initialMeeting);
  }, [initialMeeting]);

  useEffect(() => {
    searchRef.current = search;
    setLoading(true);
    void refreshRecordings();
  }, [search, refreshRecordings]);

  useEffect(() => {
    let cancelled = false;
    let unlisten: UnlistenFn[] = [];

    async function loadConfig() {
      try {
        const loadedConfig = await getSettings();
        if (!configRef.current) {
          configRef.current = loadedConfig;
          setConfig(loadedConfig);
        }
      } catch (configError) {
        setActivityError(`Could not load settings: ${String(configError)}`);
      }
    }

    async function setupListeners() {
      const results = await Promise.allSettled([
        onRecordingAdded(({ recording: row }) => {
          // Native emits the pending row before recording-stopped and updates
          // it again on success/failure. Transition immediately, not on a timer.
          setProcessingRows((current) => {
            const next = { ...current };
            if (isProcessingRecording(row)) next[row.id] = row;
            else delete next[row.id];
            return next;
          });
          void refreshRecordings();
        }),
        onRecordingDeleted(({ id }) => {
          setProcessingRows((current) => {
            if (!(id in current)) return current;
            const next = { ...current };
            delete next[id];
            return next;
          });
          void refreshRecordings();
        }),
        onRecordingStarted(() => setRecording(true)),
        onRecordingStopped(() => setRecording(false)),
        onMeetingStateChanged((active) => {
          if (!active) {
            lectureRef.current = false;
            setLecture(false);
            setMeeting(false);
          } else if (!lectureRef.current) {
            setMeeting(true);
          }
        }),
        onUrlImportProgress((payload) => {
          setUrlProgress(payload.progress);
          setUrlStatus(payload.status);
        }),
        onSettingsChanged((payload) => {
          const directoryChanged =
            configRef.current?.models_directory !== payload.config.models_directory;
          configRef.current = payload.config;
          setConfig(payload.config);
          if (directoryChanged) void refreshCatalog();
        }),
      ]);
      const listeners = results.flatMap((result) =>
        result.status === "fulfilled" ? [result.value] : [],
      );
      const failed = results.find((result) => result.status === "rejected");
      if (failed?.status === "rejected") {
        console.warn("Could not connect to app events", failed.reason);
      }
      if (cancelled) {
        listeners.forEach((stopListening) => stopListening());
      } else {
        unlisten = listeners;
      }
    }

    void loadConfig();
    void refreshCatalog();
    void setupListeners();
    return () => {
      cancelled = true;
      unlisten.forEach((stopListening) => stopListening());
    };
  }, [refreshCatalog, refreshRecordings]);

  useEffect(() => {
    lectureRef.current = lecture;
  }, [lecture]);

  useEffect(() => {
    let cancelled = false;
    let unlisten: (() => void) | undefined;

    const importDroppedFiles = async (paths: string[]) => {
      setActivityError(null);
      setFileImporting(paths.length);
      const failures: string[] = [];
      for (const path of paths) {
        try {
          await importFile(path);
        } catch (importError) {
          failures.push(`${path.split("/").pop() ?? path}: ${String(importError)}`);
        }
        setFileImporting((remaining) => Math.max(0, remaining - 1));
      }
      await refreshRecordings();
      if (failures.length > 0) {
        setActivityError(`Could not import ${failures.join("; ")}`);
      }
    };

    getCurrentWebview()
      .onDragDropEvent((event) => {
        const payload = event.payload;
        if (payload.type === "enter") {
          setDropActive(importablePaths(payload.paths).length > 0);
        } else if (payload.type === "leave") {
          setDropActive(false);
        } else if (payload.type === "drop") {
          setDropActive(false);
          const paths = importablePaths(payload.paths);
          if (paths.length > 0) void importDroppedFiles(paths);
        }
      })
      .then((stop) => {
        if (cancelled) {
          stop();
        } else {
          unlisten = stop;
        }
      })
      .catch(() => {
        // Drag-drop events are unavailable outside the desktop webview.
      });

    return () => {
      cancelled = true;
      unlisten?.();
    };
  }, [refreshRecordings]);

  useEffect(() => {
    if (!historyOpen) return;
    const closeOnEscape = (event: KeyboardEvent) => {
      if (event.key !== "Escape") return;
      if (confirmingDeleteAll) {
        setConfirmingDeleteAll(false);
      } else {
        closeHistory();
      }
    };
    window.addEventListener("keydown", closeOnEscape);
    return () => window.removeEventListener("keydown", closeOnEscape);
  }, [confirmingDeleteAll, historyOpen]);

  useEffect(() => {
    if (!urlOpen || urlImporting) return;
    const closeOnEscape = (event: KeyboardEvent) => {
      if (event.key === "Escape") setUrlOpen(false);
    };
    window.addEventListener("keydown", closeOnEscape);
    return () => window.removeEventListener("keydown", closeOnEscape);
  }, [urlImporting, urlOpen]);

  useEffect(() => {
    const main = mainRef.current;
    if (!main) return;
    main.toggleAttribute("inert", historyOpen || urlOpen);
  }, [historyOpen, urlOpen]);

  useEffect(() => {
    if (!historyOpen) return;
    const modal = historyModalRef.current;
    if (!modal) return;
    const focusableSelector =
      'a[href], button:not([disabled]), input:not([disabled]), textarea, select, [tabindex]:not([tabindex="-1"])';
    const trap = (event: KeyboardEvent) => {
      if (event.key !== "Tab") return;
      const focusable = Array.from(
        modal.querySelectorAll<HTMLElement>(focusableSelector),
      );
      if (focusable.length === 0) return;
      const first = focusable[0];
      const last = focusable[focusable.length - 1];
      const active = document.activeElement as HTMLElement | null;
      if (event.shiftKey) {
        if (!active || active === first || !focusable.includes(active)) {
          event.preventDefault();
          last.focus();
        }
      } else {
        if (!active || active === last || !focusable.includes(active)) {
          event.preventDefault();
          first.focus();
        }
      }
    };
    modal.addEventListener("keydown", trap);
    return () => modal.removeEventListener("keydown", trap);
  }, [historyOpen]);

  useEffect(() => {
    if (!urlOpen) return;
    const modal = urlModalRef.current;
    if (!modal) return;
    const focusableSelector =
      'a[href], button:not([disabled]), input:not([disabled]), textarea, select, [tabindex]:not([tabindex="-1"])';
    const trap = (event: KeyboardEvent) => {
      if (event.key !== "Tab") return;
      const focusable = Array.from(
        modal.querySelectorAll<HTMLElement>(focusableSelector),
      );
      if (focusable.length === 0) return;
      const first = focusable[0];
      const last = focusable[focusable.length - 1];
      const active = document.activeElement as HTMLElement | null;
      if (event.shiftKey && (!active || active === first || !focusable.includes(active))) {
        event.preventDefault();
        last.focus();
      } else if (
        !event.shiftKey &&
        (!active || active === last || !focusable.includes(active))
      ) {
        event.preventDefault();
        first.focus();
      }
    };
    modal.addEventListener("keydown", trap);
    return () => modal.removeEventListener("keydown", trap);
  }, [urlOpen]);

  useEffect(() => {
    if (confirmingDeleteAll) {
      cancelDeleteAllRef.current?.focus();
    } else if (wasConfirmingDeleteAllRef.current && historyOpen) {
      deleteAllButtonRef.current?.focus();
    }
    wasConfirmingDeleteAllRef.current = confirmingDeleteAll;
  }, [confirmingDeleteAll, historyOpen]);

  useEffect(() => {
    if (wasHistoryOpenRef.current && !historyOpen) {
      viewAllRef.current?.focus();
    }
    wasHistoryOpenRef.current = historyOpen;
  }, [historyOpen]);

  useEffect(() => {
    if (wasUrlOpenRef.current && !urlOpen) {
      transcribeUrlRef.current?.focus();
    }
    wasUrlOpenRef.current = urlOpen;
  }, [urlOpen]);

  useEffect(() => {
    if (urlImporting) {
      urlStatusRef.current?.focus();
    }
  }, [urlImporting]);

  /** A `pro-locked:` rejection becomes the lock prompt, never a raw error. */
  const activityFailure = (feature: string, message: string, cause: unknown) => {
    if (isProLockedError(cause)) {
      setActivityError(null);
      setProLockNotice(proLockedMessage(feature));
      return;
    }
    setActivityError(`${message}: ${String(cause)}`);
  };

  const toggleRecording = async () => {
    if (recordingStarting) return;
    setActivityError(null);
    setProLockNotice(null);
    // Start decoration on the click, not on an RMS threshold or late event.
    if (!recording) setRecordingStarting(true);
    try {
      if (recording) {
        await stopRecording();
        setRecording(false);
        await refreshRecordings();
      } else {
        await startRecording();
        setRecording(true);
      }
    } catch (recordingError) {
      // Reconcile after failure rather than relying on a possibly missed event.
      // This is one read of the existing native state, never another capture.
      try { setRecording((await getAppStatus()).recording); }
      catch (cause) { console.warn("UltraVox recording state unavailable", cause); }
      activityFailure(
        "Dictation",
        `${recording ? "Could not stop recording" : "Could not start recording"}`,
        recordingError,
      );
    } finally {
      setRecordingStarting(false);
    }
  };

  const toggleMeeting = async () => {
    if (meetingPending) return;
    setMeetingPending(true);
    setActivityError(null);
    setProLockNotice(null);
    try {
      if (meeting) {
        await stopMeeting();
        setMeeting(false);
        await refreshRecordings();
      } else {
        await startMeeting();
        setMeeting(true);
      }
    } catch (meetingError) {
      activityFailure(
        "Meeting mode",
        `${meeting ? "Could not stop meeting mode" : "Could not start meeting mode"}`,
        meetingError,
      );
    } finally {
      setMeetingPending(false);
    }
  };

  const toggleLecture = async () => {
    if (meetingPending || lecturePending) return;
    setLecturePending(true);
    setActivityError(null);
    setProLockNotice(null);
    try {
      if (lecture) {
        await stopMeeting();
        lectureRef.current = false;
        setLecture(false);
        await refreshRecordings();
      } else {
        await startLecture();
        lectureRef.current = true;
        setLecture(true);
        setMeeting(false);
      }
    } catch (lectureError) {
      activityFailure(
        "Lecture mode",
        `${lecture ? "Could not stop lecture mode" : "Could not start lecture mode"}`,
        lectureError,
      );
    } finally {
      setLecturePending(false);
    }
  };

  const openUrlImport = () => {
    setUrlValue("");
    setUrlProgress(0);
    setUrlStatus("");
    setUrlError(null);
    setUrlOpen(true);
  };

  const submitUrlImport = async () => {
    const value = urlValue.trim();
    if (!value) {
      setUrlError("Enter a YouTube or direct media URL.");
      return;
    }
    setUrlImporting(true);
    setUrlProgress(0);
    setUrlStatus("Starting download");
    setUrlError(null);
    try {
      await importUrl(value);
      setUrlProgress(1);
      setUrlStatus("Transcription started");
      await refreshRecordings();
    } catch (importError) {
      setUrlError(String(importError));
      setUrlStatus("");
    } finally {
      setUrlImporting(false);
    }
  };

  const onDelete = async (id: string) => {
    setHistoryError(null);
    try {
      await deleteRecording(id);
    } catch (deleteError) {
      setHistoryError(`Could not delete the message: ${String(deleteError)}`);
    }
  };

  const onDeleteAll = async () => {
    setDeletingAll(true);
    setDeleteAllError(null);
    try {
      await deleteAllRecordings();
      setRecordings([]);
      setProcessingRows({});
      setSearch("");
      setConfirmingDeleteAll(false);
    } catch (deleteError) {
      setDeleteAllError(String(deleteError));
    } finally {
      setDeletingAll(false);
    }
  };

  const onRetry = async (id: string) => {
    setHistoryError(null);
    try {
      await retryTranscription(id);
    } catch (retryError) {
      setHistoryError(`Could not retry transcription: ${String(retryError)}`);
    }
  };

  const onCopy = async (text: string) => {
    setHistoryError(null);
    try {
      await copyToClipboard(text);
    } catch (copyError) {
      setHistoryError(`Could not copy the transcript: ${String(copyError)}`);
    }
  };

  const onExport = async (row: RecordingRow) => {
    setHistoryError(null);
    try {
      const destination = `~/Downloads/${row.file_name}`;
      await exportRecording(row.id, destination);
    } catch (exportError) {
      setHistoryError(`Could not export the recording: ${String(exportError)}`);
    }
  };

  const selectedModelId = resolveModelId(catalog, config?.model_language);
  const selectLanguage = async (mode: "english" | "multilingual"): Promise<boolean> => {
    try {
      const current = configRef.current ?? config ?? (await getSettings());
      const usesWhisper = catalog.some((model) => model.family === "whisper");
      const next: AppConfig = {
        ...current,
        selected_engine: usesWhisper ? "whisper" : "fluidaudio",
        fluid_audio_model_version: "v2",
        whisper_language: mode === "english" ? "en" : "auto",
        model_language: mode,
        onboarding_completed: true,
      };
      configRef.current = next;
      setConfig(next);
      await setSettings(next);
      return true;
    } catch (settingsError) {
      setModelError(`Could not save the model choice: ${String(settingsError)}`);
      return false;
    }
  };

  useEffect(() => {
    if (!preparingModelId) return;
    let cancelled = false;
    const update = async () => {
      try {
        const fraction = await getModelProgress(preparingModelId);
        if (!cancelled) {
          setModelProgress((current) => ({ ...current, [preparingModelId]: fraction }));
        }
      } catch {
        // The preparation call remains the source of truth for failure.
      }
    };
    void update();
    const interval = window.setInterval(update, 250);
    return () => {
      cancelled = true;
      window.clearInterval(interval);
    };
  }, [preparingModelId]);

  const startModelDownload = async (model: ModelEntry) => {
    const mode = model.family === "whisper" ? "multilingual" : "english";
    if (!(await selectLanguage(mode))) return;

    setModelError(null);
    setPreparingModelId(model.id);
    setModelProgress((current) => ({ ...current, [model.id]: 0 }));
    try {
      const prepared = await prepareModel(model.id);
      if (!prepared) {
        throw new Error("The download did not complete.");
      }
      setModelProgress((current) => ({ ...current, [model.id]: 1 }));
      setDownloaded((current) => ({ ...current, [model.id]: true }));
    } catch (downloadError) {
      setModelError(`Could not download the model: ${String(downloadError)}`);
    } finally {
      setPreparingModelId(null);
    }
  };

  const selectedDownloaded = selectedModelId ? downloaded[selectedModelId] === true : false;
  const needsOnboarding = !modelStatusLoading && !selectedDownloaded;
  const processingRecording = Object.values(processingRows)[0];
  const transcribing = processingRecording !== undefined;
  // Actual native work is visible immediately; do not hold status for 60s.
  const showTranscribing = transcribing;
  const surroundPhase = voicePhase({
    recording: recording || recordingStarting || meeting || lecture || meetingPending || lecturePending,
    processing: transcribing,
  });
  let statusKind: AppStatus | "recording" | "meeting" | "transcribing" = status;
  if (recording || recordingStarting) {
    statusKind = "recording";
  } else if (meeting || lecture || meetingPending || lecturePending) {
    statusKind = "meeting";
  } else if (showTranscribing) {
    statusKind = "transcribing";
  } else if (modelStatusLoading) {
    statusKind = "loading";
  }

  let statusText = "Unavailable";
  if (recordingStarting) {
    statusText = "Starting recording…";
  } else if (recording) {
    statusText = "Recording";
  } else if (meetingPending || lecturePending) {
    const pendingLecture = lecture || lecturePending;
    statusText = pendingLecture
      ? (lecture ? "Finishing lecture…" : "Starting lecture…")
      : (meeting ? "Finishing meeting…" : "Starting meeting…");
  } else if (lecture) {
    statusText = "Lecture mode";
  } else if (meeting) {
    statusText = "Meeting mode";
  } else if (showTranscribing) {
    if (processingRecording?.status === "converting") {
      statusText = "Preparing audio";
    } else {
      statusText = "Transcribing";
    }
  } else if (modelStatusLoading) {
    statusText = "Checking model…";
  } else if (status === "ready") {
    statusText = "Ready";
  } else if (status === "loading") {
    statusText = "Loading…";
  }

  return (
    <div className="app">

      {/* macOS overlay chrome: this strip hosts the traffic-light inset and
          starts native window dragging from its non-interactive surface. */}
      <header className="header" onMouseDown={startHeaderDrag}>
        <BrandMark suffix={proBrandSuffix(pro)} />
        <div className="header-actions">
          <UpdateButton />
          {onOpenStudio && pro.available && (
            <button
              className={`icon-button studio-button${proLocked ? " pro-locked" : ""}`}
              type="button"
              title={proUnlocked ? "Voice Studio (Cmd/Ctrl+Shift+V)" : "Voice Studio is part of UltraVox Pro"}
              aria-label="Open Voice Studio"
              onClick={() => (proUnlocked ? onOpenStudio() : onOpenPro())}
            >
              <StudioIcon />
              {proLocked && <ProLockBadge />}
            </button>
          )}
          <button
            className="icon-button"
            type="button"
            title="Settings"
            onClick={onOpenSettings}
            aria-label="Open settings"
          >
            <SettingsIcon />
          </button>
        </div>
      </header>

      <main ref={mainRef} className="main">
        {needsOnboarding ? (
          <section className="onboarding-card" aria-labelledby="model-setup-title">
            <div className="onboarding-heading">
              <div>
                <span className="eyebrow">One-time setup</span>
                <h1 id="model-setup-title">Choose a transcription model</h1>
              </div>
            </div>
            <p className="description">Models run privately on your device and remain available offline.</p>
            {catalog.length === 0 && !modelError ? (
              <p className="setup-loading" aria-live="polite">Checking model status…</p>
            ) : (
              <div className="model-choice" role="radiogroup" aria-label="Transcription model">
                {catalog.map((model) => {
                  const mode =
                    model.family === "whisper" ? "multilingual" : "english";
                  return (
                    <ModelCard
                      key={model.id}
                      model={model}
                      title={mode === "english" ? "English" : "Multilingual"}
                      selected={model.id === selectedModelId}
                      downloaded={downloaded[model.id] === true}
                      preparing={preparingModelId === model.id}
                      progress={modelProgress[model.id] ?? 0}
                      onSelect={() => void selectLanguage(mode)}
                      onDownload={() => void startModelDownload(model)}
                    />
                  );
                })}
              </div>
            )}
            {modelError && <p className="setup-error" role="alert">{modelError}</p>}
          </section>
        ) : (
          <section className="hero" data-voice-phase={surroundPhase} aria-labelledby="activity-status">
            <RecordingSurround
              phase={surroundPhase}
              readLevel={getInputLevel}
              theme={config?.theme ?? "midnight"}
            />
            <div
              id="activity-status"
              className={`status-label ${statusKind}`}
              aria-live="polite"
            >
              {statusKind === "ready" && <SmallMicIcon />}
              {statusText}
            </div>

            <button
              className={`record-button ${recording || meeting || lecture ? "recording" : ""}`}
              onClick={() => void (lecture ? toggleLecture() : meeting ? toggleMeeting() : toggleRecording())}
              aria-label={lecture ? "Stop lecture" : meeting ? "Stop meeting" : recording ? "Stop recording" : "Start recording"}
              disabled={
                recordingStarting ||
                meetingPending ||
                lecturePending ||
                (!recording &&
                  !meeting &&
                  !lecture &&
                  (modelStatusLoading || status !== "ready" || transcribing))
              }
              aria-describedby={activityError ? "activity-error" : undefined}
            >
              {recording || meeting || lecture ? <StopIcon /> : <MicIcon />}
            </button>

            <div className="secondary-actions">
              {meeting || lecture ? (
                <span className="capture-note">
                  {lecture ? "System audio only" : "System audio + microphone"}
                </span>
              ) : (
                <>
                  {pro.available && (config?.show_meeting_mode ?? true) && (
                    <button
                      type="button"
                      className={`secondary-action${proLocked ? " pro-locked" : ""}`}
                      onClick={() => void (proUnlocked ? toggleMeeting() : onOpenPro())}
                      title={proUnlocked ? undefined : "Meeting mode is part of UltraVox Pro"}
                      disabled={
                        proUnlocked &&
                        (meetingPending ||
                          lecturePending ||
                          recording ||
                          transcribing ||
                          modelStatusLoading ||
                          status !== "ready")
                      }
                    >
                      {proLocked && <ProLockBadge />}
                      {meetingPending ? "Starting…" : "Meeting mode"}
                    </button>
                  )}
                  {pro.available && (config?.show_lecture_mode ?? true) && (
                    <button
                      type="button"
                      className={`secondary-action${proLocked ? " pro-locked" : ""}`}
                      onClick={() => void (proUnlocked ? toggleLecture() : onOpenPro())}
                      title={proUnlocked ? undefined : "Lecture mode is part of UltraVox Pro"}
                      disabled={
                        proUnlocked &&
                        (meetingPending ||
                          lecturePending ||
                          recording ||
                          transcribing ||
                          modelStatusLoading ||
                          status !== "ready")
                      }
                    >
                      {proLocked && <ProLockBadge />}
                      {lecturePending ? "Starting…" : "Lecture mode"}
                    </button>
                  )}
                  {(config?.show_transcribe_url ?? false) && (
                    <button
                      type="button"
                      className="secondary-action"
                      ref={transcribeUrlRef}
                      onClick={openUrlImport}
                      disabled={recording || meetingPending || lecturePending || transcribing}
                    >
                      Transcribe URL
                    </button>
                  )}
                </>
              )}
            </div>
            {activityError && !proLockNotice && (
              <p id="activity-error" className="activity-error" role="alert">{activityError}</p>
            )}
            {proLockNotice && (
              <ProLockPrompt
                copy={proLockNotice}
                onOpenPro={() => {
                  setProLockNotice(null);
                  onOpenPro();
                }}
              />
            )}
          </section>
        )}

        <section className="history-section" aria-labelledby="latest-message-title">
          <div className="history-heading">
            <span id="latest-message-title">Latest message</span>
            <button
              ref={viewAllRef}
              className="history-link"
              onClick={() => setHistoryOpen(true)}
            >
              View all
            </button>
          </div>

          {/* Fixed-height slot: whatever the latest message shows, the
              recording panel above never grows or shrinks. */}
          <div className="latest-slot">
            {historyError ? (
              <div className="inline-error" role="alert">
                <span>{historyError}</span>
                <button className="text-button" type="button" onClick={() => void refreshRecordings()}>
                  Try again
                </button>
              </div>
            ) : loading ? (
              <div className="empty-state compact">
                <WaveIcon />
                <p>Loading messages…</p>
              </div>
            ) : recordings.length === 0 ? (
              <div className="empty-state compact">
                <p>No messages yet</p>
              </div>
            ) : (
              <RecordingCard
                row={recordings[0]}
                context="latest"
                onCopy={onCopy}
                onRetry={onRetry}
                retryDisabled={meeting || lecture}
                onExport={onExport}
                onDelete={onDelete}
              />
            )}
          </div>
        </section>
      </main>

      {dropActive && <DropOverlay />}

      {fileImporting > 0 && (
        <div className="file-import-status" role="status" aria-live="polite">
          Importing {fileImporting} {fileImporting === 1 ? "file" : "files"}…
        </div>
      )}

      {historyOpen && (
        <div
          ref={historyModalRef}
          className="history-modal"
          role="dialog"
          aria-modal="true"
          aria-labelledby="history-title"
        >
          <header className="history-modal-header">
            <div>
              <h2 id="history-title">All messages</h2>
            </div>
            <button
              className="icon-button"
              onClick={closeHistory}
              title="Close"
              aria-label="Close message history"
            >
              <CloseIcon />
            </button>
          </header>
          <div className="history-modal-toolbar">
            {confirmingDeleteAll ? (
              <div className="delete-all-confirmation" role="group" aria-label="Confirm delete all">
                <span>Delete every saved message and its audio file?</span>
                <div>
                  <button
                    ref={cancelDeleteAllRef}
                    type="button"
                    className="btn btn-small"
                    onClick={() => setConfirmingDeleteAll(false)}
                    disabled={deletingAll}
                  >
                    Cancel
                  </button>
                  <button
                    type="button"
                    className="btn btn-danger history-delete-all"
                    onClick={() => void onDeleteAll()}
                    disabled={deletingAll || recording || transcribing}
                  >
                    {deletingAll ? "Deleting…" : "Delete everything"}
                  </button>
                </div>
              </div>
            ) : (
              <>
                <input
                  type="search"
                  className="input search-input"
                  placeholder="Search messages…"
                  value={search}
                  onChange={(event) => setSearch(event.target.value)}
                  aria-label="Search messages"
                  autoFocus
                />
                <button
                  ref={deleteAllButtonRef}
                  type="button"
                  className="btn btn-danger history-delete-all"
                  onClick={() => setConfirmingDeleteAll(true)}
                  disabled={deletingAll || recording || transcribing}
                >
                  Delete all
                </button>
              </>
            )}
          </div>
          {(deleteAllError || historyError) && (
            <p className="history-modal-error" role="alert">{deleteAllError ?? historyError}</p>
          )}
          <div className="history-modal-content">
            {loading ? (
              <div className="empty-state">
                <WaveIcon />
                <p>Loading messages…</p>
              </div>
            ) : recordings.length === 0 ? (
              <div className="empty-state">
                <WaveIcon />
                <p>{search ? "Try a different search." : "New transcriptions will appear here."}</p>
              </div>
            ) : (
              <ul className="recording-list" aria-label="Message history">
                {recordings.map((row) => (
                  <li key={row.id}>
                    <RecordingCard
                      row={row}
                      context="history"
                      onCopy={onCopy}
                      onRetry={onRetry}
                      retryDisabled={meeting || lecture}
                      onExport={onExport}
                      onDelete={onDelete}
                    />
                  </li>
                ))}
              </ul>
            )}
          </div>
        </div>
      )}

      {urlOpen && (
        <div className="compact-modal-backdrop">
          <section
            className="compact-modal"
            ref={urlModalRef}
            role="dialog"
            aria-modal="true"
            aria-labelledby="url-import-title"
          >
            <div className="compact-modal-heading">
              <div>
                <span className="eyebrow">Local transcription</span>
                <h2 id="url-import-title">Transcribe from URL</h2>
              </div>
              <button
                type="button"
                className="icon-button"
                onClick={() => setUrlOpen(false)}
                disabled={urlImporting}
                aria-label="Close URL transcription"
              >
                <CloseIcon />
              </button>
            </div>
            <p className="compact-modal-copy">
              Paste a YouTube link or direct media URL. UltraVox downloads only the audio, then uses your selected on-device model.
            </p>
            <form
              className="url-import-form"
              onSubmit={(event) => {
                event.preventDefault();
                void submitUrlImport();
              }}
            >
              <input
                className="input"
                type="url"
                value={urlValue}
                onChange={(event) => setUrlValue(event.target.value)}
                placeholder="https://…"
                aria-label="Media URL"
                autoFocus
                disabled={urlImporting}
              />
              {(urlImporting || urlStatus) && (
                <div
                  className="url-import-progress"
                  ref={urlStatusRef}
                  role="status"
                  aria-live="polite"
                  tabIndex={urlImporting ? 0 : -1}
                >
                  <progress value={urlProgress} max={1} />
                  <span>{urlStatus}</span>
                </div>
              )}
              {urlError && <p className="activity-error" role="alert">{urlError}</p>}
              <div className="compact-modal-actions">
                <button
                  type="button"
                  className="btn"
                  onClick={() => setUrlOpen(false)}
                  disabled={urlImporting}
                >
                  Close
                </button>
                <button
                  type="submit"
                  className="btn btn-primary"
                  disabled={urlImporting || !urlValue.trim()}
                >
                  {urlImporting ? "Downloading…" : "Transcribe"}
                </button>
              </div>
            </form>
          </section>
        </div>
      )}

    </div>
  );
}

function formatDuration(seconds: number): string {
  const m = Math.floor(seconds / 60);
  const s = Math.floor(seconds % 60);
  return `${m}:${s.toString().padStart(2, "0")}`;
}

function formatTimestamp(timestamp: string): string {
  const date = new Date(timestamp);
  if (Number.isNaN(date.getTime())) return timestamp;
  return date.toLocaleString([], {
    month: "short",
    day: "numeric",
    hour: "numeric",
    minute: "2-digit",
  });
}

const LATEST_CARD_TRANSCRIBING_DELAY_MS = 1_000;

type RecordingCardProps = {
  row: RecordingRow;
  context: "latest" | "history";
  onCopy: (text: string) => void;
  onRetry: (id: string) => void;
  retryDisabled: boolean;
  onExport: (row: RecordingRow) => void;
  onDelete: (id: string) => void;
};

function RecordingCard({
  row,
  context,
  onCopy,
  onRetry,
  onExport,
  retryDisabled,
  onDelete,
}: RecordingCardProps) {
  const isInProgress = row.status === "pending"
    || row.status === "converting"
    || row.status === "transcribing";
  const delayedInProgress = useDelayedVisibility(
    context === "latest" && isInProgress ? row.id : null,
    LATEST_CARD_TRANSCRIBING_DELAY_MS,
  );
  const showInProgress = context === "history" || delayedInProgress;
  const showStatus = context === "history"
    || (isInProgress ? showInProgress : row.status !== "completed");

  return (
    <article className={`recording-card ${row.status} ${context}`}>
      <div className="recording-header">
        <div className="recording-title-row">
          <time className="recording-title" dateTime={row.timestamp}>
            {formatTimestamp(row.timestamp)}
          </time>
          <span className="recording-duration">{formatDuration(row.duration_seconds)}</span>
        </div>
        {showStatus && (
          <span className={`recording-status-badge ${row.status}`}>{row.status}</span>
        )}
      </div>

      <p className="recording-preview">{row.preview}</p>

      {isInProgress && showInProgress && (
        <progress
          className="recording-progress"
          value={row.progress}
          max={1}
          aria-label={`${row.status} progress`}
        />
      )}

      <div className="recording-actions">
        {row.status === "completed" && row.transcription && (
          <button className="btn btn-small" onClick={() => onCopy(row.transcription!)} title="Copy transcript">
            Copy
          </button>
        )}
        {row.status === "failed" && (
          <button
            className="btn btn-small"
            onClick={() => onRetry(row.id)}
            title={retryDisabled ? "Stop capture mode before retrying" : "Retry transcription"}
            disabled={retryDisabled}
          >
            Retry
          </button>
        )}
        <button className="btn btn-small" onClick={() => onExport(row)} title="Export recording">
          Export
        </button>
        <button
          className="btn btn-small btn-danger"
          onClick={() => onDelete(row.id)}
          title={isInProgress ? "Wait for transcription to finish before deleting" : "Delete recording"}
          disabled={isInProgress}
        >
          Delete
        </button>
      </div>
    </article>
  );
}

function SmallMicIcon() {
  return (
    <svg className="status-icon" width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2.2" strokeLinecap="round" strokeLinejoin="round" aria-hidden="true">
      <path d="M12 2a3 3 0 0 0-3 3v7a3 3 0 0 0 6 0V5a3 3 0 0 0-3-3Z" />
      <path d="M19 10v2a7 7 0 0 1-14 0v-2" />
    </svg>
  );
}

function CloseIcon() {
  return (
    <svg width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2" strokeLinecap="round" aria-hidden="true">
      <path d="M18 6 6 18M6 6l12 12" />
    </svg>
  );
}

function MicIcon() {
  return (
    <svg width="36" height="36" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2" strokeLinecap="round" strokeLinejoin="round" aria-hidden="true">
      <path d="M12 2a3 3 0 0 0-3 3v7a3 3 0 0 0 6 0V5a3 3 0 0 0-3-3Z" />
      <path d="M19 10v2a7 7 0 0 1-14 0v-2" />
      <line x1="12" x2="12" y1="19" y2="22" />
    </svg>
  );
}

function StopIcon() {
  return (
    <svg width="32" height="32" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true">
      <rect x="6" y="6" width="12" height="12" rx="2" />
    </svg>
  );
}

function SettingsIcon() {
  return (
    <svg width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2" strokeLinecap="round" strokeLinejoin="round" aria-hidden="true">
      <path d="M12.22 2h-.44a2 2 0 0 0-2 2v.18a2 2 0 0 1-1 1.73l-.43.25a2 2 0 0 1-2 0l-.15-.08a2 2 0 0 0-2.73.73l-.22.38a2 2 0 0 0 .73 2.73l.15.1a2 2 0 0 1 1 1.72v.51a2 2 0 0 1-1 1.74l-.15.09a2 2 0 0 0-.73 2.73l.22.38a2 2 0 0 0 2.73.73l.15-.08a2 2 0 0 1 2 0l.43.25a2 2 0 0 1 1 1.73V20a2 2 0 0 0 2 2h.44a2 2 0 0 0 2-2v-.18a2 2 0 0 1 1-1.73l.43-.25a2 2 0 0 1 2 0l.15.08a2 2 0 0 0 2.73-.73l.22-.39a2 2 0 0 0-.73-2.73l-.15-.1a2 2 0 0 1-1-1.72v-.51a2 2 0 0 1 1-1.74l.15-.09a2 2 0 0 0 .73-2.73l-.22-.38a2 2 0 0 0-2.73-.73l-.15.08a2 2 0 0 1-2 0l-.43-.25a2 2 0 0 1-1-1.73V4a2 2 0 0 0-2-2z" />
      <circle cx="12" cy="12" r="3" />
    </svg>
  );
}

function ModelCard({
  model,
  title,
  selected,
  downloaded,
  preparing,
  progress,
  onSelect,
  onDownload,
}: {
  model: ModelEntry;
  title: string;
  selected: boolean;
  downloaded: boolean;
  preparing: boolean;
  progress: number;
  onSelect: () => void;
  onDownload: () => void;
}) {
  const fraction = Math.max(0, Math.min(1, progress));
  const size = model.size_bytes
    ? `${Math.round(model.size_bytes / 1024 / 1024)} MB`
    : "Size unavailable";
  let status = "Not downloaded";
  if (downloaded) {
    status = "Downloaded";
  } else if (preparing) {
    status = `${Math.round(fraction * 100)}% downloaded`;
  }

  return (
    <div className={`model-card${selected ? " selected" : ""}`}>
      <button
        type="button"
        className="model-card-select"
        role="radio"
        aria-checked={selected}
        onClick={onSelect}
      >
        <span className="check" aria-hidden="true">{selected ? "✓" : ""}</span>
        <span className="model-card-copy">
          <strong>{title}</strong>
          <span className={downloaded ? "downloaded" : ""}>{size} · {status}</span>
          {preparing && (
            <progress
              value={fraction}
              max={1}
              aria-label={`${title} download progress, ${Math.round(fraction * 100)} percent`}
            />
          )}
        </span>
      </button>
      {!downloaded && (
        <button
          type="button"
          className="btn btn-small btn-primary"
          onClick={onDownload}
          disabled={preparing}
          aria-label={`Download ${title} model, ${size}`}
        >
          {preparing ? "Downloading…" : "Download"}
        </button>
      )}
    </div>
  );
}

function StudioIcon() {
  return (
    <svg viewBox="0 0 24 24" width="18" height="18" fill="none" stroke="currentColor" strokeWidth="1.8" strokeLinecap="round" strokeLinejoin="round" aria-hidden="true">
      <path d="M4 10v4" />
      <path d="M8 7v10" />
      <path d="M12 4v16" />
      <path d="M16 8v8" />
      <path d="M20 11v2" />
    </svg>
  );
}

function WaveIcon() {
  return (
    <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" strokeLinejoin="round">
      <path d="M2 10v4" />
      <path d="M6 6v12" />
      <path d="M10 3v18" />
      <path d="M14 8v8" />
      <path d="M18 5v14" />
      <path d="M22 10v4" />
    </svg>
  );
}

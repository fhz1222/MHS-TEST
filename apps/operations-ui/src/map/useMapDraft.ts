import { useCallback, useEffect, useReducer, useRef } from "react";
import { buildDraftPreview } from "./buildDraftPreview";
import { assertMapSourceSize, sourceByteLength } from "./draftTypes";
import { createMapDraftState, mapDraftReducer } from "./mapDraftState";
import {
  compilePersistedMapDraft,
  createMapDraftPersistenceState,
  listPersistedMapDrafts,
  loadPersistedMapDraftSource,
  mapDraftPersistenceReducer,
  persistMapDraft,
  persistenceFailureMessage,
  type PersistedMapDraftSummary
} from "./persistMapDraft";
import type { StructuredCommand } from "./structuredDraftTypes";
import { validateMapDraft } from "./validateMapDraft";

export function useMapDraft() {
  const [state, dispatch] = useReducer(mapDraftReducer, undefined, () =>
    createMapDraftState()
  );
  const [persistence, persistenceDispatch] = useReducer(
    mapDraftPersistenceReducer,
    undefined,
    () => createMapDraftPersistenceState()
  );
  const stateRef = useRef(state);
  stateRef.current = state;
  const activeController = useRef<AbortController | null>(null);
  const catalogController = useRef<AbortController | null>(null);
  const saveController = useRef<AbortController | null>(null);
  const reopenController = useRef<AbortController | null>(null);
  const compileController = useRef<AbortController | null>(null);
  const persistenceRequestId = useRef(0);

  const abortValidation = useCallback(() => {
    activeController.current?.abort();
    activeController.current = null;
  }, []);

  const editSource = useCallback(
    (sourceText: string) => {
      abortValidation();
      dispatch({ type: "edit", sourceText });
    },
    [abortValidation]
  );

  const importSource = useCallback(
    (sourceText: string) => {
      assertMapSourceSize(sourceByteLength(sourceText));
      abortValidation();
      dispatch({ type: "import", sourceText });
    },
    [abortValidation]
  );

  const reset = useCallback(() => {
    abortValidation();
    dispatch({ type: "reset" });
  }, [abortValidation]);

  const openStructured = useCallback(() => {
    dispatch({ type: "structured-open", revision: state.revision });
  }, [state.revision]);

  const closeStructured = useCallback(() => {
    dispatch({ type: "structured-close" });
  }, []);

  const structuredCommand = useCallback(
    (command: StructuredCommand) => {
      abortValidation();
      dispatch({
        type: "structured-command",
        command
      });
    },
    [abortValidation]
  );

  const undoStructured = useCallback(() => {
    abortValidation();
    dispatch({ type: "structured-undo" });
  }, [abortValidation]);

  const redoStructured = useCallback(() => {
    abortValidation();
    dispatch({ type: "structured-redo" });
  }, [abortValidation]);

  const validateSnapshot = useCallback(async (
    sourceText: string,
    revision: number
  ) => {
    abortValidation();
    const controller = new AbortController();
    activeController.current = controller;
    dispatch({ type: "validation-started", revision });
    try {
      const validation = await validateMapDraft(sourceText, controller.signal);
      const preview =
        validation.valid && validation.canonicalSource && validation.sourceSha256
          ? buildDraftPreview(
              validation.canonicalSource,
              validation.sourceSha256
            )
          : null;
      dispatch({
        type: "validation-completed",
        revision,
        validation,
        preview
      });
    } catch (reason) {
      if (!controller.signal.aborted) {
        dispatch({
          type: "validation-failed",
          revision,
          message: reason instanceof Error ? reason.message : "地图校验失败"
        });
      }
    } finally {
      if (activeController.current === controller) {
        activeController.current = null;
      }
    }
  }, [abortValidation]);

  const validate = useCallback(
    () => validateSnapshot(state.sourceText, state.revision),
    [state.revision, state.sourceText, validateSnapshot]
  );

  const refreshDraftCatalog = useCallback(async () => {
    catalogController.current?.abort();
    const controller = new AbortController();
    catalogController.current = controller;
    const requestId = ++persistenceRequestId.current;
    persistenceDispatch({ type: "catalog-started", requestId });
    try {
      const items = await listPersistedMapDrafts(controller.signal);
      persistenceDispatch({ type: "catalog-completed", requestId, items });
    } catch (reason) {
      if (!controller.signal.aborted) {
        persistenceDispatch({
          type: "catalog-failed",
          requestId,
          message: persistenceFailureMessage(reason)
        });
      }
    } finally {
      if (catalogController.current === controller) {
        catalogController.current = null;
      }
    }
  }, []);

  const saveDraft = useCallback(async () => {
    if (
      saveController.current ||
      reopenController.current ||
      compileController.current
    ) return;
    const snapshot = stateRef.current;
    const validation = snapshot.validation;
    const preview = snapshot.preview;
    if (
      snapshot.phase !== "validated" ||
      validation?.valid !== true ||
      !validation.canonicalSource ||
      !validation.sourceSha256 ||
      !preview
    ) {
      return;
    }
    const controller = new AbortController();
    saveController.current = controller;
    const requestId = ++persistenceRequestId.current;
    const revision = snapshot.revision;
    persistenceDispatch({ type: "save-started", requestId, revision });
    try {
      const receipt = await persistMapDraft(
        validation.canonicalSource,
        validation.sourceSha256,
        controller.signal
      );
      if (
        receipt.siteCode !== preview.site.code ||
        receipt.mapVersion !== preview.mapVersion ||
        receipt.mapName !== preview.mapName
      ) {
        throw new Error("持久化 DRAFT receipt 与当前 canonical identity 不一致");
      }
      const currentRevision = stateRef.current.revision;
      const boundRevision =
        currentRevision === revision &&
        snapshot.sourceText !== validation.canonicalSource
          ? revision + 1
          : revision;
      persistenceDispatch({
        type: "save-completed",
        requestId,
        revision,
        currentRevision,
        boundRevision,
        boundSourceText: validation.canonicalSource,
        receipt
      });
      if (currentRevision === revision) {
        dispatch({
          type: "persisted-saved",
          revision,
          canonicalSource: validation.canonicalSource,
          sourceSha256: validation.sourceSha256
        });
      }
      // Catalog refresh owns its own controller/request generation. Do not keep
      // the save controller occupied if the independent GET is slow or stuck.
      void refreshDraftCatalog();
    } catch (reason) {
      if (!controller.signal.aborted) {
        persistenceDispatch({
          type: "save-failed",
          requestId,
          message: persistenceFailureMessage(reason)
        });
      }
    } finally {
      if (saveController.current === controller) saveController.current = null;
    }
  }, [refreshDraftCatalog]);

  const reopenDraft = useCallback(async (selected: PersistedMapDraftSummary) => {
    if (
      !selected.sourceAvailable ||
      saveController.current ||
      compileController.current
    ) return;
    reopenController.current?.abort();
    const controller = new AbortController();
    reopenController.current = controller;
    const requestId = ++persistenceRequestId.current;
    const startRevision = stateRef.current.revision;
    persistenceDispatch({
      type: "reopen-started",
      requestId,
      revision: startRevision
    });
    try {
      const source = await loadPersistedMapDraftSource(
        selected.mapVersionId,
        controller.signal,
        selected.sourceSha256
      );
      if (
        source.siteCode !== selected.siteCode ||
        source.mapVersion !== selected.mapVersion ||
        source.mapName !== selected.mapName ||
        source.sourceUrl !== selected.sourceUrl
      ) {
        throw new Error("持久化 DRAFT source 与 catalog identity 不一致");
      }
      const currentRevision = stateRef.current.revision;
      const loadedRevision = startRevision + 1;
      persistenceDispatch({
        type: "reopen-completed",
        requestId,
        startRevision,
        currentRevision,
        loadedRevision,
        source
      });
      if (currentRevision !== startRevision) return;
      abortValidation();
      dispatch({ type: "persisted-load", sourceText: source.canonicalSource });
      await validateSnapshot(source.canonicalSource, loadedRevision);
    } catch (reason) {
      if (!controller.signal.aborted) {
        persistenceDispatch({
          type: "reopen-failed",
          requestId,
          startRevision,
          currentRevision: stateRef.current.revision,
          message: persistenceFailureMessage(reason)
        });
      }
    } finally {
      if (reopenController.current === controller) {
        reopenController.current = null;
      }
    }
  }, [abortValidation, validateSnapshot]);

  const compileDraft = useCallback(async (
    selected: PersistedMapDraftSummary
  ) => {
    if (
      selected.status !== "DRAFT" ||
      !selected.sourceAvailable ||
      saveController.current ||
      reopenController.current ||
      compileController.current
    ) {
      return;
    }
    const controller = new AbortController();
    compileController.current = controller;
    const requestId = ++persistenceRequestId.current;
    const target = {
      mapVersionId: selected.mapVersionId,
      sourceSha256: selected.sourceSha256
    };
    persistenceDispatch({ type: "compile-started", requestId, target });
    try {
      const receipt = await compilePersistedMapDraft(
        selected.mapVersionId,
        selected.sourceSha256,
        controller.signal
      );
      if (
        receipt.siteCode !== selected.siteCode ||
        receipt.mapVersion !== selected.mapVersion ||
        receipt.mapName !== selected.mapName
      ) {
        throw new Error("地图编译 receipt 与 catalog identity 不一致");
      }
      persistenceDispatch({
        type: "compile-completed",
        requestId,
        target,
        receipt
      });
      // This creates a newer catalog generation and aborts any older request.
      // It reconciles advanced exact replays and response-loss ambiguity.
      void refreshDraftCatalog();
    } catch (reason) {
      if (!controller.signal.aborted) {
        persistenceDispatch({
          type: "compile-failed",
          requestId,
          target,
          message: persistenceFailureMessage(reason)
        });
      }
    } finally {
      if (compileController.current === controller) {
        compileController.current = null;
      }
    }
  }, [refreshDraftCatalog]);

  useEffect(() => abortValidation, [abortValidation]);
  useEffect(() => {
    void refreshDraftCatalog();
    return () => {
      catalogController.current?.abort();
      saveController.current?.abort();
      reopenController.current?.abort();
      compileController.current?.abort();
    };
  }, [refreshDraftCatalog]);

  const persistedClean =
    persistence.boundRevision === state.revision &&
    persistence.boundDraft !== null &&
    persistence.boundSourceText === state.sourceText;

  return {
    state,
    persistence,
    dirty: state.sourceText.length > 0 && !persistedClean,
    modifiedFromBaseline: state.sourceText !== state.baselineText,
    editSource,
    importSource,
    reset,
    validate,
    openStructured,
    closeStructured,
    structuredCommand,
    undoStructured,
    redoStructured,
    saveDraft,
    refreshDraftCatalog,
    reopenDraft,
    compileDraft
  };
}

import type {
  MapDraftPreview,
  MapDraftState,
  MapDraftValidation
} from "./draftTypes";
import {
  applyStructuredCommand,
  openStructuredSession,
  rebaseStructuredSession,
  redoStructuredCommand,
  undoStructuredCommand
} from "./structuredMapEdits";
import type {
  StructuredCommand,
  StructuredEditResult
} from "./structuredDraftTypes";

export type MapDraftAction =
  | { type: "edit"; sourceText: string }
  | { type: "import"; sourceText: string }
  | { type: "persisted-load"; sourceText: string }
  | {
      type: "persisted-saved";
      revision: number;
      canonicalSource: string;
      sourceSha256: string;
    }
  | { type: "reset" }
  | { type: "validation-started"; revision: number }
  | {
      type: "validation-completed";
      revision: number;
      validation: MapDraftValidation;
      preview: MapDraftPreview | null;
    }
  | { type: "validation-failed"; revision: number; message: string }
  | { type: "structured-open"; revision: number }
  | {
      type: "structured-command";
      command: StructuredCommand;
    }
  | { type: "structured-undo" }
  | { type: "structured-redo" }
  | { type: "structured-close" };

export function createMapDraftState(sourceText = ""): MapDraftState {
  return {
    sourceText,
    baselineText: sourceText,
    revision: 0,
    requestRevision: null,
    phase: "idle",
    validation: null,
    preview: null,
    requestError: null,
    structured: null,
    structuredError: null
  };
}

function replaceSource(
  state: MapDraftState,
  sourceText: string,
  baselineText: string
): MapDraftState {
  if (
    sourceText === state.sourceText &&
    baselineText === state.baselineText &&
    state.phase !== "validating" &&
    state.structured === null
  ) {
    return state;
  }
  return {
    ...state,
    sourceText,
    baselineText,
    revision: state.revision + 1,
    requestRevision: null,
    phase: "idle",
    validation: null,
    preview: null,
    requestError: null,
    structured: null,
    structuredError: null
  };
}

function applyStructuredResult(
  state: MapDraftState,
  result: StructuredEditResult
): MapDraftState {
  if (result.sourceText === null) {
    return {
      ...state,
      ...(state.phase === "validating"
        ? {
            requestRevision: null,
            phase: "idle" as const,
            validation: null,
            preview: null,
            requestError: null
          }
        : {}),
      structured: result.session,
      structuredError: null
    };
  }
  return {
    ...state,
    sourceText: result.sourceText,
    revision: state.revision + 1,
    requestRevision: null,
    phase: "idle",
    validation: null,
    preview: null,
    requestError: null,
    structured: result.session,
    structuredError: null
  };
}

export function mapDraftReducer(
  state: MapDraftState,
  action: MapDraftAction
): MapDraftState {
  switch (action.type) {
    case "edit":
      return replaceSource(state, action.sourceText, state.baselineText);
    case "import":
      return replaceSource(state, action.sourceText, action.sourceText);
    case "persisted-load":
      return {
        ...state,
        sourceText: action.sourceText,
        baselineText: action.sourceText,
        revision: state.revision + 1,
        requestRevision: null,
        phase: "idle",
        validation: null,
        preview: null,
        requestError: null,
        structured: null,
        structuredError: null
      };
    case "persisted-saved": {
      if (
        action.revision !== state.revision ||
        state.phase !== "validated" ||
        state.validation?.valid !== true ||
        state.validation.canonicalSource !== action.canonicalSource ||
        state.validation.sourceSha256 !== action.sourceSha256
      ) {
        return state;
      }
      const revision =
        state.sourceText === action.canonicalSource
          ? state.revision
          : state.revision + 1;
      let structured = state.structured;
      let structuredError = state.structuredError;
      if (structured) {
        try {
          structured = rebaseStructuredSession(
            structured,
            action.canonicalSource,
            action.canonicalSource,
            revision,
            action.sourceSha256
          );
          structuredError = null;
        } catch (reason) {
          structured = null;
          structuredError =
            reason instanceof Error
              ? reason.message
              : "持久化 canonicalSource 无法进入结构化编辑器";
        }
      }
      return {
        ...state,
        sourceText: action.canonicalSource,
        baselineText: action.canonicalSource,
        revision,
        requestRevision: null,
        structured,
        structuredError
      };
    }
    case "reset":
      return replaceSource(state, state.baselineText, state.baselineText);
    case "validation-started":
      if (action.revision !== state.revision) return state;
      return {
        ...state,
        requestRevision: action.revision,
        phase: "validating",
        validation: null,
        preview: null,
        requestError: null,
        structuredError: null
      };
    case "validation-completed":
      if (
        action.revision !== state.revision ||
        action.revision !== state.requestRevision
      ) {
        return state;
      }
      let structured = state.structured;
      let structuredError: string | null = null;
      if (
        structured &&
        action.validation.valid &&
        action.validation.canonicalSource &&
        action.validation.sourceSha256
      ) {
        try {
          structured = rebaseStructuredSession(
            structured,
            action.validation.canonicalSource,
            state.sourceText,
            state.revision,
            action.validation.sourceSha256
          );
        } catch (reason) {
          structured = null;
          structuredError =
            reason instanceof Error
              ? reason.message
              : "服务端 canonicalSource 无法进入结构化编辑器";
        }
      }
      return {
        ...state,
        requestRevision: null,
        phase: "validated",
        validation: action.validation,
        preview: action.preview,
        requestError: null,
        structured,
        structuredError
      };
    case "validation-failed":
      if (
        action.revision !== state.revision ||
        action.revision !== state.requestRevision
      ) {
        return state;
      }
      return {
        ...state,
        requestRevision: null,
        phase: "failed",
        validation: null,
        preview: null,
        requestError: action.message
      };
    case "structured-open": {
      if (action.revision !== state.revision || state.structured) return state;
      const canonicalSource = state.validation?.canonicalSource;
      const sourceSha256 = state.validation?.sourceSha256;
      if (
        state.phase !== "validated" ||
        state.validation?.valid !== true ||
        !canonicalSource ||
        !sourceSha256
      ) {
        return {
          ...state,
          structuredError: "当前 revision 必须先通过服务端权威校验"
        };
      }
      try {
        return {
          ...state,
          structured: openStructuredSession(
            canonicalSource,
            state.sourceText,
            state.revision,
            sourceSha256
          ),
          structuredError: null
        };
      } catch (reason) {
        return {
          ...state,
          structured: null,
          structuredError:
            reason instanceof Error
              ? reason.message
              : "canonicalSource 无法进入结构化编辑器"
        };
      }
    }
    case "structured-command":
      if (!state.structured) return state;
      return applyStructuredResult(
        state,
        applyStructuredCommand(state.structured, action.command)
      );
    case "structured-undo":
      if (!state.structured) return state;
      return applyStructuredResult(state, undoStructuredCommand(state.structured));
    case "structured-redo":
      if (!state.structured) return state;
      return applyStructuredResult(state, redoStructuredCommand(state.structured));
    case "structured-close":
      if (!state.structured && !state.structuredError) return state;
      return { ...state, structured: null, structuredError: null };
  }
}

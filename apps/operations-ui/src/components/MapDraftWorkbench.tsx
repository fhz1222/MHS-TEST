import {
  Cpu,
  Database,
  Download,
  Eye,
  FileCheck2,
  FolderOpen,
  RefreshCw,
  RotateCcw,
  Save,
  Upload
} from "lucide-react";
import { useEffect, useMemo, useRef, useState, type ChangeEvent } from "react";
import {
  decodeMapSourceBytes,
  MAX_MAP_SOURCE_BYTES,
  sourceByteLength
} from "../map/draftTypes";
import { useMapDraft } from "../map/useMapDraft";
import {
  MAP_CANDIDATE_COMPILER_VERSION,
  type CompiledMapCandidateIdentity
} from "../map/mapCandidateReview";
import type { PersistedMapDraftSummary } from "../map/persistMapDraft";
import { MapCandidateReview } from "./MapCandidateReview";
import { MapDraftIssues } from "./MapDraftIssues";
import { MapStructuredEditor } from "./MapStructuredEditor";
import { MapTopologyBrowser } from "./MapTopologyBrowser";
import { StatusPill } from "./StatusPill";

function shortSha(value: string): string {
  return `${value.slice(0, 10)}…${value.slice(-6)}`;
}

function safeFilePart(value: string): string {
  return value.replace(/[^A-Za-z0-9._-]+/g, "_").replace(/^_+|_+$/g, "") || "map";
}

function compiledCandidate(
  item: PersistedMapDraftSummary
): CompiledMapCandidateIdentity | null {
  if (
    item.status === "DRAFT" ||
    item.compilerVersion !== MAP_CANDIDATE_COMPILER_VERSION ||
    item.manifestSha256 === null
  ) {
    return null;
  }
  return {
    mapVersionId: item.mapVersionId,
    siteCode: item.siteCode,
    mapVersion: item.mapVersion,
    mapName: item.mapName,
    status: item.status,
    sourceSha256: item.sourceSha256,
    compilerVersion: item.compilerVersion,
    manifestSha256: item.manifestSha256
  };
}

export function canonicalDraftFilename(siteCode: string, mapVersion: string): string {
  return `${safeFilePart(siteCode)}-${safeFilePart(mapVersion)}.mhs-map.json`;
}

function downloadCanonicalSource(
  canonicalSource: string,
  siteCode: string,
  mapVersion: string
): void {
  const url = URL.createObjectURL(
    new Blob([canonicalSource], { type: "application/json;charset=utf-8" })
  );
  const anchor = document.createElement("a");
  anchor.href = url;
  anchor.download = canonicalDraftFilename(siteCode, mapVersion);
  anchor.click();
  URL.revokeObjectURL(url);
}

export function MapDraftWorkbench({
  onDirtyChange
}: {
  onDirtyChange?: (dirty: boolean) => void;
}) {
  const {
    state,
    persistence,
    dirty,
    modifiedFromBaseline,
    editSource,
    importSource,
    reset,
    validate,
    openStructured,
    structuredCommand,
    undoStructured,
    redoStructured,
    saveDraft,
    refreshDraftCatalog,
    reopenDraft,
    compileDraft
  } = useMapDraft();
  const fileInput = useRef<HTMLInputElement | null>(null);
  const fileReadGeneration = useRef(0);
  const [fileError, setFileError] = useState<string | null>(null);
  const [fileReading, setFileReading] = useState(false);
  const [editorView, setEditorView] = useState<"raw" | "structured">("raw");
  const [issuePath, setIssuePath] = useState<string | null>(null);
  const [structuredInputPending, setStructuredInputPending] = useState(false);
  const [candidateReviewId, setCandidateReviewId] = useState<string | null>(null);
  const [candidatePublishing, setCandidatePublishing] = useState(false);
  const bytes = useMemo(() => sourceByteLength(state.sourceText), [state.sourceText]);
  const tooLarge = bytes > MAX_MAP_SOURCE_BYTES;
  const validatedForExport =
    !fileReading &&
    !structuredInputPending &&
    state.phase === "validated" &&
    state.validation?.valid === true &&
    state.validation.canonicalSource !== null &&
    state.preview !== null;
  const savingDraft = persistence.savePhase === "loading";
  const reopeningDraft = persistence.reopenPhase === "loading";
  const compilingDraft = persistence.compilePhase === "loading";
  const boundToCurrentRevision =
    persistence.boundDraft !== null &&
    persistence.boundRevision === state.revision &&
    persistence.boundSourceText === state.sourceText;
  const canSaveDraft =
    validatedForExport &&
    !savingDraft &&
    !reopeningDraft &&
    !compilingDraft &&
    !candidatePublishing &&
    !boundToCurrentRevision;
  const reviewCandidate = useMemo(() => {
    if (!candidateReviewId) return null;
    const item = persistence.catalog.find(
      (catalogItem) => catalogItem.mapVersionId === candidateReviewId
    );
    return item ? compiledCandidate(item) : null;
  }, [candidateReviewId, persistence.catalog]);

  useEffect(() => {
    onDirtyChange?.(dirty);
  }, [dirty, onDirtyChange]);

  useEffect(() => {
    if (editorView === "structured" && !state.structured) setEditorView("raw");
  }, [editorView, state.structured]);

  useEffect(() => {
    if (!state.validation || state.validation.valid) setIssuePath(null);
  }, [state.validation]);

  useEffect(() => {
    if (candidateReviewId && !reviewCandidate) setCandidateReviewId(null);
  }, [candidateReviewId, reviewCandidate]);

  useEffect(() => {
    if (!dirty) return;
    const preventUnsavedExit = (event: BeforeUnloadEvent) => {
      event.preventDefault();
      event.returnValue = "";
    };
    window.addEventListener("beforeunload", preventUnsavedExit);
    return () => window.removeEventListener("beforeunload", preventUnsavedExit);
  }, [dirty]);

  useEffect(
    () => () => {
      fileReadGeneration.current += 1;
    },
    []
  );

  const cancelPendingFileRead = () => {
    fileReadGeneration.current += 1;
    setFileReading(false);
  };

  const onFileChange = async (event: ChangeEvent<HTMLInputElement>) => {
    const file = event.target.files?.[0];
    event.target.value = "";
    const generation = fileReadGeneration.current + 1;
    fileReadGeneration.current = generation;
    if (!file) {
      setFileReading(false);
      return;
    }
    setEditorView("raw");
    setFileError(null);
    setFileReading(true);
    try {
      if (file.size > MAX_MAP_SOURCE_BYTES) {
        throw new Error("地图源文件不能超过 4 MiB");
      }
      const sourceText = decodeMapSourceBytes(await file.arrayBuffer());
      if (fileReadGeneration.current !== generation) return;
      importSource(sourceText);
      setEditorView("raw");
    } catch (reason) {
      if (fileReadGeneration.current !== generation) return;
      setFileError(reason instanceof Error ? reason.message : "地图文件读取失败");
    } finally {
      if (fileReadGeneration.current === generation) setFileReading(false);
    }
  };

  const exportCanonical = () => {
    if (!validatedForExport || !state.validation?.canonicalSource || !state.preview) {
      return;
    }
    downloadCanonicalSource(
      state.validation.canonicalSource,
      state.preview.site.code,
      state.preview.mapVersion
    );
  };

  const openPersistedDraft = (item: PersistedMapDraftSummary) => {
    if (
      !item.sourceAvailable ||
      savingDraft ||
      reopeningDraft ||
      compilingDraft ||
      structuredInputPending
    ) return;
    if (
      dirty &&
      !window.confirm("当前工作区有尚未持久化的内容，确认打开所选 DRAFT 吗？")
    ) {
      return;
    }
    cancelPendingFileRead();
    setFileError(null);
    setEditorView("raw");
    void reopenDraft(item);
  };

  const compilePersistedDraft = (item: PersistedMapDraftSummary) => {
    if (
      item.status !== "DRAFT" ||
      !item.sourceAvailable ||
      savingDraft ||
      reopeningDraft ||
      compilingDraft
    ) return;
    const currentEditorDiverged =
      dirty &&
      persistence.boundDraft?.mapVersionId === item.mapVersionId &&
      persistence.boundDraft.sourceSha256 === item.sourceSha256;
    const warning = currentEditorDiverged
      ? "\n\n当前编辑区另有未保存内容；本次只编译上次已持久化的 snapshot。"
      : "";
    if (!window.confirm(
      `确认编译 persisted snapshot ${item.siteCode} / ${item.mapVersion}？\n` +
      `Source SHA-256: ${item.sourceSha256}\n\n` +
      "成功后只推进到 VALIDATED，不会 publish 或 activate。" + warning
    )) {
      return;
    }
    void compileDraft(item);
  };

  return (
    <>
      <section className="draft-boundary" role="note">
        <strong>
          {persistence.boundDraft
            ? `${persistence.boundDraft.status} Persisted Source`
            : "本地 Source Draft"}
        </strong>
        <span>
          {boundToCurrentRevision
            ? "当前 revision 已保存为不可覆盖的 canonical 快照。"
            : "当前 revision 尚未持久化。"}
          {" "}未保存内容不持久化、不发布、不激活；Save DRAFT 也不会修改 ACTIVE Runtime。
        </span>
      </section>

      <section className="panel draft-editor">
        <header className="panel__header draft-editor__header">
          <div>
            <h2>{editorView === "raw" ? "mhs.map/v1 原始文本" : "mhs.map/v1 结构化编辑"}</h2>
            <small className={tooLarge ? "draft-byte-count draft-byte-count--error" : "draft-byte-count"}>
              {bytes.toLocaleString()} / {MAX_MAP_SOURCE_BYTES.toLocaleString()} bytes
              {modifiedFromBaseline ? " · 已修改" : " · reset baseline"}
              {state.sourceText.length === 0
                ? " · empty workspace"
                : dirty
                  ? " · 未持久化"
                  : " · persisted"}
            </small>
          </div>
          <div className="draft-actions">
            <div className="segmented-control" aria-label="Draft 编辑方式">
              <button
                className={editorView === "raw" ? "segmented-control__item segmented-control__item--active" : "segmented-control__item"}
                aria-pressed={editorView === "raw"}
                onClick={() => setEditorView("raw")}
              >Raw</button>
              <button
                className={editorView === "structured" ? "segmented-control__item segmented-control__item--active" : "segmented-control__item"}
                aria-pressed={editorView === "structured"}
                disabled={
                  fileReading ||
                  state.phase === "validating" ||
                  (!state.structured && !validatedForExport)
                }
                title={state.structured || validatedForExport ? "打开 Source-only 结构化编辑器" : "当前 revision 权威校验有效后才能进入"}
                onClick={() => {
                  setFileError(null);
                  if (!state.structured) openStructured();
                  setEditorView("structured");
                }}
              >Structured</button>
            </div>
            <input
              ref={fileInput}
              className="visually-hidden"
              type="file"
              accept="application/json,.json"
              onChange={(event) => void onFileChange(event)}
              aria-label="导入地图 JSON 文件"
            />
            <button
              className="topbar__state"
              onClick={() => fileInput.current?.click()}
              disabled={fileReading}
            >
              <Upload size={14} />{fileReading ? "读取中" : "导入 JSON"}
            </button>
            <button
              className="topbar__state"
              onClick={() => {
                cancelPendingFileRead();
                setEditorView("raw");
                reset();
              }}
              disabled={state.sourceText === state.baselineText}
            >
              <RotateCcw size={14} />Reset
            </button>
            <button
              className="topbar__state draft-action--primary"
              onClick={() => void validate()}
              disabled={
                state.phase === "validating" ||
                fileReading ||
                structuredInputPending ||
                tooLarge
              }
              title={structuredInputPending ? "先提交或取消当前字段草稿" : "使用服务端 Compiler 权威校验"}
            >
              <FileCheck2 size={14} />
              {state.phase === "validating" ? "校验中" : "权威校验"}
            </button>
            <button
              className="topbar__state draft-action--persist"
              onClick={() => void saveDraft()}
              disabled={!canSaveDraft}
              title={
                boundToCurrentRevision
                  ? "当前 revision 已持久化"
                  : validatedForExport
                    ? "保存当前 browser-rehashed canonicalSource 为 DRAFT"
                    : "当前 revision 权威校验有效后才能保存"
              }
            >
              <Save size={14} />
              {savingDraft ? "保存中" : boundToCurrentRevision ? "已保存" : "Save DRAFT"}
            </button>
            <button
              className="topbar__state"
              onClick={exportCanonical}
              disabled={!validatedForExport}
              title={validatedForExport ? "下载服务端 canonicalSource" : "当前 revision 校验有效后才能导出"}
            >
              <Download size={14} />导出 canonical
            </button>
          </div>
        </header>
        {editorView === "raw" ? (
          <textarea
            className="draft-source-editor"
            aria-label="mhs.map/v1 原始 JSON"
            value={state.sourceText}
            onChange={(event) => {
              cancelPendingFileRead();
              setFileError(null);
              editSource(event.target.value);
            }}
            placeholder={'粘贴原始 {"schemaVersion":"mhs.map/v1", ...}，或导入不超过 4 MiB 的 JSON 文件'}
            spellCheck={false}
          />
        ) : (
          <div className="structured-entry-note">
            编辑模型只来自当前 revision 的服务端 canonicalSource；不会读取 ACTIVE ui-map。
          </div>
        )}
      </section>

      <section className="panel persisted-draft-panel" aria-label="持久化地图草稿目录">
        <header className="panel__header">
          <div>
            <h2>Persisted map catalog</h2>
            <small>仅回读服务端 canonical source；打开后会重新进行浏览器 SHA 和权威校验。</small>
          </div>
          <button
            className="topbar__state"
            onClick={() => void refreshDraftCatalog()}
            disabled={
              persistence.catalogPhase === "loading" || candidatePublishing
            }
          >
            <RefreshCw
              size={14}
              className={persistence.catalogPhase === "loading" ? "spin" : ""}
            />
            {persistence.catalogPhase === "loading" ? "加载中" : "刷新目录"}
          </button>
        </header>

        {persistence.receipt && (
          <div className="persisted-draft-receipt" role="status">
            <Database size={18} />
            <div>
              <strong>
                {persistence.receipt.siteCode} / {persistence.receipt.mapVersion}
              </strong>
              <span>{persistence.receipt.mapName}</span>
              <code>{persistence.receipt.mapVersionId}</code>
            </div>
            <div className="persisted-draft-receipt__identity">
              <StatusPill
                label={persistence.receipt.status}
                tone={persistence.receipt.status === "DRAFT" ? "warn" : "good"}
              />
              <small>{shortSha(persistence.receipt.sourceSha256)}</small>
              {persistence.receipt.idempotentReplay && <small>exact replay</small>}
            </div>
          </div>
        )}

        {persistence.compileReceipt && (
          <div className="persisted-draft-receipt persisted-draft-receipt--compiled" role="status">
            <Cpu size={18} />
            <div>
              <strong>
                {persistence.compileReceipt.siteCode} / {persistence.compileReceipt.mapVersion}
              </strong>
              <span>{persistence.compileReceipt.mapName || "legacy / unnamed map"}</span>
              <code>{persistence.compileReceipt.compilerVersion}</code>
            </div>
            <div className="persisted-draft-receipt__identity">
              <StatusPill
                label={persistence.compileReceipt.status}
                tone={persistence.compileReceipt.status === "VALIDATED" ? "good" : "neutral"}
              />
              <small>{shortSha(persistence.compileReceipt.manifestSha256)}</small>
              {persistence.compileReceipt.idempotentReplay && <small>exact replay</small>}
            </div>
          </div>
        )}

        {persistence.saveError && (
          <div className="draft-file-error" role="alert">保存 DRAFT 失败：{persistence.saveError}</div>
        )}
        {persistence.reopenError && (
          <div className="draft-file-error" role="alert">打开 DRAFT 失败：{persistence.reopenError}</div>
        )}
        {persistence.compileError && (
          <div className="draft-file-error" role="alert">
            编译 persisted DRAFT 失败：{persistence.compileError}
            <small>若请求期间网络中断，服务端可能已经完成编译；请刷新目录确认状态后再操作。</small>
          </div>
        )}
        {persistence.catalogError && (
          <div className="draft-file-error" role="alert">读取 DRAFT 目录失败：{persistence.catalogError}</div>
        )}

        {persistence.catalog.length === 0 && persistence.catalogPhase !== "loading" ? (
          <p className="persisted-draft-empty">当前 Site 尚无可回读的持久化地图版本。</p>
        ) : (
          <ol className="persisted-draft-list">
            {persistence.catalog.map((item) => {
              const selected =
                persistence.boundDraft?.mapVersionId === item.mapVersionId;
              return (
                <li
                  key={item.mapVersionId}
                  className={selected ? "persisted-draft-item persisted-draft-item--selected" : "persisted-draft-item"}
                >
                  <div className="persisted-draft-item__main">
                    <div>
                      <strong>{item.mapVersion}</strong>
                      <span>{item.mapName || "legacy / unnamed map"}</span>
                    </div>
                    <code>{shortSha(item.sourceSha256)}</code>
                    {item.compilerVersion && item.manifestSha256 && (
                      <small>
                        {item.compilerVersion} · manifest {shortSha(item.manifestSha256)}
                      </small>
                    )}
                    <small>{item.createdBy || "legacy / unknown actor"} · {new Date(item.createdAt).toLocaleString()}</small>
                  </div>
                  <StatusPill
                    label={item.status}
                    tone={item.status === "DRAFT" ? "warn" : item.status === "VALIDATED" ? "good" : "neutral"}
                  />
                  <div className="persisted-draft-item__actions">
                    <button
                      className="topbar__state"
                      disabled={
                        !item.sourceAvailable ||
                        savingDraft ||
                        reopeningDraft ||
                        compilingDraft ||
                        candidatePublishing ||
                        structuredInputPending
                      }
                      title={
                        structuredInputPending
                          ? "先提交或取消当前字段草稿"
                          : savingDraft
                            ? "等待当前 DRAFT 保存完成"
                            : compilingDraft
                              ? "等待 persisted DRAFT 编译完成"
                              : item.sourceAvailable
                                ? "回读 canonical source"
                                : "该版本没有可回读 source"
                      }
                      onClick={() => openPersistedDraft(item)}
                    >
                      <FolderOpen size={14} />
                      {reopeningDraft ? "打开中" : "Reopen"}
                    </button>
                    <button
                      className="topbar__state draft-action--compile"
                      disabled={
                        item.status !== "DRAFT" ||
                        !item.sourceAvailable ||
                        savingDraft ||
                        reopeningDraft ||
                        compilingDraft ||
                        candidatePublishing
                      }
                      title={
                        item.status !== "DRAFT"
                          ? "只有 persisted DRAFT 可推进到 VALIDATED"
                          : !item.sourceAvailable
                            ? "缺少 exact canonical source，无法编译"
                            : "编译 persisted snapshot；不会 publish 或 activate"
                      }
                      onClick={() => compilePersistedDraft(item)}
                    >
                      <Cpu size={14} />
                      {compilingDraft &&
                      persistence.compileTarget?.mapVersionId === item.mapVersionId
                        ? "编译中"
                        : "Compile → VALIDATED"}
                    </button>
                    <button
                      className="topbar__state draft-action--review"
                      disabled={
                        compiledCandidate(item) === null ||
                        savingDraft ||
                        reopeningDraft ||
                        compilingDraft ||
                        persistence.catalogPhase === "loading" ||
                        candidatePublishing
                      }
                      title={
                        compiledCandidate(item)
                          ? "严格加载 compiled artifacts，并与 ACTIVE 计算 impact"
                          : item.compilerVersion &&
                              item.compilerVersion !== MAP_CANDIDATE_COMPILER_VERSION
                            ? `仅支持 ${MAP_CANDIDATE_COMPILER_VERSION}`
                            : "完成 Compile 并取得完整 manifest identity 后才能 review"
                      }
                      onClick={() => setCandidateReviewId(item.mapVersionId)}
                    >
                      <Eye size={14} />
                      {candidateReviewId === item.mapVersionId
                        ? "Reviewing"
                        : "Review candidate"}
                    </button>
                  </div>
                </li>
              );
            })}
          </ol>
        )}
      </section>

      {reviewCandidate && (
        <MapCandidateReview
          candidate={reviewCandidate}
          localDraftDirty={dirty}
          onClose={() => setCandidateReviewId(null)}
          onCatalogRefresh={() => void refreshDraftCatalog()}
          onPublishingChange={setCandidatePublishing}
        />
      )}

      {fileError && <div className="draft-file-error" role="alert">{fileError}</div>}
      {state.structuredError && <div className="draft-file-error" role="alert">{state.structuredError}</div>}
      {tooLarge && (
        <div className="draft-file-error" role="alert">
          当前文本超过 4 MiB，无法发送校验请求。
        </div>
      )}

      <MapDraftIssues
        state={state}
        onIssueSelect={state.structured && Object.keys(state.structured.pathIndex).length > 0 ? (path) => {
          setIssuePath(path);
          setEditorView("structured");
        } : undefined}
      />

      {editorView === "structured" && state.structured && (
        <MapStructuredEditor
          key={state.structured.entryRevision}
          session={state.structured}
          sourceValidated={validatedForExport}
          issuePath={issuePath}
          onIssueHandled={() => setIssuePath(null)}
          onPendingChange={setStructuredInputPending}
          onCommand={(command) => {
            cancelPendingFileRead();
            setFileError(null);
            structuredCommand(command);
          }}
          onUndo={() => {
            cancelPendingFileRead();
            setFileError(null);
            undoStructured();
          }}
          onRedo={() => {
            cancelPendingFileRead();
            setFileError(null);
            redoStructured();
          }}
          onShowRaw={() => setEditorView("raw")}
        />
      )}

      {editorView === "raw" && validatedForExport && state.preview && state.validation?.sourceSha256 && (
        <>
          <section className="map-identity map-identity--draft" aria-label="草稿来源">
            <div>
              <span>Site</span>
              <strong>{state.preview.site.code}</strong>
              <small>{state.preview.site.name}</small>
            </div>
            <div>
              <span>Source version</span>
              <strong>{state.preview.mapVersion}</strong>
              <small>mhs.map/v1</small>
            </div>
            <div>
              <span>Compiler validation</span>
              <strong>{state.validation.compilerVersion}</strong>
              <small>{shortSha(state.validation.sourceSha256)}</small>
            </div>
            <div className="map-identity__source">
              <span>预览来源</span>
              <StatusPill label="SOURCE DRAFT" tone="warn" />
              <small>canonicalSource · local only</small>
            </div>
          </section>
          <MapTopologyBrowser topology={state.preview.topology} />
        </>
      )}
    </>
  );
}

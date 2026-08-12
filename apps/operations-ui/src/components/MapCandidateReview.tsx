import {
  CheckCircle2,
  GitCompare,
  RefreshCw,
  Send,
  ShieldAlert,
  X
} from "lucide-react";
import { useEffect, useMemo, useState } from "react";
import {
  type CompiledMapCandidateIdentity,
  type MapCandidateImpact,
  type MapImpactCollectionCounts,
  type MapImpactLevel
} from "../map/mapCandidateReview";
import { adaptUiMapTopology } from "../map/mapTopology";
import { useMapCandidateReview } from "../map/useMapCandidateReview";
import { MapTopologyBrowser } from "./MapTopologyBrowser";
import { StatusPill } from "./StatusPill";

function shortSha(value: string): string {
  return `${value.slice(0, 10)}…${value.slice(-6)}`;
}

function impactTone(level: MapImpactLevel): "good" | "warn" | "bad" | "neutral" {
  if (level === "NONE") return "good";
  if (level === "SOFT") return "neutral";
  if (level === "MEDIUM") return "warn";
  return "bad";
}

function statusTone(
  status: CompiledMapCandidateIdentity["status"]
): "good" | "warn" | "neutral" {
  if (status === "VALIDATED") return "good";
  if (status === "PUBLISHED") return "warn";
  return "neutral";
}

function countText(counts: MapImpactCollectionCounts): string {
  if (counts.added + counts.removed + counts.modified === 0) return "无变化";
  return `+${counts.added} / −${counts.removed} / ~${counts.modified}`;
}

const SUMMARY_ROWS: Array<{
  key: Exclude<keyof MapCandidateImpact["summary"], "projection">;
  label: string;
}> = [
  { key: "floors", label: "Floors" },
  { key: "waypoints", label: "Waypoints" },
  { key: "sourceLanes", label: "Source lanes" },
  { key: "directedLanes", label: "Directed lanes" },
  { key: "locations", label: "Locations" }
];

export function MapCandidateReview({
  candidate,
  localDraftDirty,
  onClose,
  onCatalogRefresh,
  onPublishingChange
}: {
  candidate: CompiledMapCandidateIdentity;
  localDraftDirty: boolean;
  onClose: () => void;
  onCatalogRefresh: () => void;
  onPublishingChange?: (publishing: boolean) => void;
}) {
  const workflow = useMapCandidateReview(candidate, onCatalogRefresh);
  const [confirmation, setConfirmation] = useState("");
  const topology = useMemo(
    () =>
      workflow.review
        ? adaptUiMapTopology(workflow.review.preview.uiMap)
        : null,
    [workflow.review]
  );

  useEffect(() => {
    onPublishingChange?.(workflow.publishPhase === "publishing");
  }, [onPublishingChange, workflow.publishPhase]);

  useEffect(
    () => () => {
      onPublishingChange?.(false);
    },
    [onPublishingChange]
  );

  useEffect(
    () => setConfirmation(""),
    [
      candidate.mapVersionId,
      candidate.siteCode,
      candidate.mapVersion,
      candidate.mapName,
      candidate.status,
      candidate.sourceSha256,
      candidate.compilerVersion,
      candidate.manifestSha256,
      workflow.review?.impact.impactSha256
    ]
  );

  const impact = workflow.review?.impact ?? null;
  const displayedStatus =
    workflow.publishReceipt && candidate.status === "VALIDATED"
      ? workflow.publishReceipt.candidate.status
      : candidate.status;
  const publishReady =
    workflow.publishAllowed &&
    impact?.publishEligible === true &&
    impact.candidate.status === "VALIDATED" &&
    confirmation === impact.candidate.mapVersion;

  return (
    <section className="candidate-review" aria-label="Compiled candidate review">
      <header className="candidate-review__header">
        <div>
          <span className="candidate-review__eyebrow">COMPILED CANDIDATE</span>
          <h2>
            {candidate.siteCode} / {candidate.mapVersion}
          </h2>
          <small>
            strict artifact preview · ACTIVE-baseline impact · explicit Publish
          </small>
        </div>
        <div className="candidate-review__header-actions">
          <StatusPill label={displayedStatus} tone={statusTone(displayedStatus)} />
          {workflow.publishReceipt && candidate.status !== displayedStatus && (
            <small>catalog refresh pending</small>
          )}
          <button
            className="topbar__state"
            onClick={() => void workflow.reload()}
            disabled={
              workflow.reviewPhase === "loading" ||
              workflow.publishPhase === "publishing"
            }
          >
            <RefreshCw
              size={14}
              className={workflow.reviewPhase === "loading" ? "spin" : ""}
            />
            重新评估
          </button>
          <button
            className="icon-button"
            aria-label="关闭 candidate review"
            onClick={onClose}
            disabled={workflow.publishPhase === "publishing"}
          >
            <X size={16} />
          </button>
        </div>
      </header>

      <div className="candidate-runtime-boundary" role="note">
        <ShieldAlert size={18} />
        <div>
          <strong>Publish 不是 Activate</strong>
          <span>
            发布只会把该版本推进为 PUBLISHED，并在存在时归档此前的 PUBLISHED；不会修改
            ACTIVE pointer、activation generation 或正在服务的 runtime bundle。
          </span>
        </div>
      </div>

      {localDraftDirty && (
        <div className="candidate-local-warning" role="status">
          当前编辑区还有未持久化内容。以下预览和影响评估只对应 catalog 中的已编译
          snapshot，不包含这些本地修改。
        </div>
      )}

      {workflow.publishReceipt && (
        <div className="candidate-publish-receipt" role="status">
          <CheckCircle2 size={20} />
          <div>
            <strong>Candidate 已 PUBLISHED，ACTIVE 未改变</strong>
            <span>
              manifest {shortSha(workflow.publishReceipt.candidate.manifestSha256)} · impact{" "}
              {shortSha(workflow.publishReceipt.impactSha256)}
              {workflow.publishReceipt.idempotentReplay ? " · exact replay" : ""}
            </span>
          </div>
          <StatusPill label="runtime unchanged" tone="good" />
        </div>
      )}

      {workflow.publishPhase === "published" && !workflow.publishReceipt && (
        <div className="candidate-publish-receipt" role="status">
          <CheckCircle2 size={20} />
          <div>
            <strong>Catalog 已确认 Candidate 为 PUBLISHED</strong>
            <span>此前丢失的回执已由严格 candidate review 完成对账；ACTIVE 未改变。</span>
          </div>
          <StatusPill label="runtime unchanged" tone="good" />
        </div>
      )}

      {workflow.publishPhase === "uncertain" && workflow.publishError && (
        <div className="candidate-review__error" role="alert">
          <strong>Publish 结果尚未确认：{workflow.publishError}</strong>
          <span>
            已刷新 catalog。不要盲目重试；先确认目标是否已经 PUBLISHED，再重新评估。
          </span>
        </div>
      )}

      {workflow.publishPhase === "failed" && workflow.publishError && (
        <div className="candidate-review__error" role="alert">
          <strong>Publish 已被服务端拒绝：{workflow.publishError}</strong>
          <span>该响应是确定失败；刷新 catalog 并重新评估后才能再次确认。</span>
        </div>
      )}

      {workflow.reviewPhase === "loading" && (
        <div className="candidate-review__loading" aria-live="polite">
          <RefreshCw size={20} className="spin" />
          <div>
            <strong>正在严格加载 candidate bundle</strong>
            <span>同时读取 ACTIVE/PUBLISHED snapshot 并计算确定性 impact…</span>
          </div>
        </div>
      )}

      {workflow.reviewPhase === "failed" && workflow.reviewError && (
        <div className="candidate-review__error" role="alert">
          <strong>Candidate review 失败：{workflow.reviewError}</strong>
          <span>目录 identity 或 runtime snapshot 可能已经变化，请刷新后重新评估。</span>
        </div>
      )}

      {workflow.review && impact && topology && (
        <>
          <section className="map-identity map-identity--candidate" aria-label="候选地图身份">
            <div>
              <span>Candidate</span>
              <strong>{impact.candidate.mapVersion}</strong>
              <small>
                {shortSha(impact.candidate.sourceSha256)} source · {shortSha(impact.candidate.manifestSha256)} manifest
              </small>
            </div>
            <div>
              <span>ACTIVE baseline</span>
              <strong>
                {impact.baseline
                  ? `${impact.baseline.mapVersion} · gen ${impact.baseline.activationGeneration}`
                  : "none"}
              </strong>
              <small>
                {impact.baseline
                  ? `${impact.baseline.mapVersionId} · ${shortSha(impact.baseline.manifestSha256)}`
                  : "站点尚无 ACTIVE runtime"}
              </small>
            </div>
            <div>
              <span>Current PUBLISHED</span>
              <strong>{impact.currentPublished?.mapVersion ?? "none"}</strong>
              <small>
                {impact.currentPublished
                  ? `${impact.currentPublished.mapVersionId} · ${shortSha(impact.currentPublished.manifestSha256)}`
                  : "首次 publish"}
              </small>
            </div>
            <div className="map-identity__source">
              <span>Impact</span>
              <StatusPill label={impact.level} tone={impactTone(impact.level)} />
              <small>{shortSha(impact.impactSha256)}</small>
            </div>
          </section>

          <section className="panel candidate-impact">
            <header className="panel__header">
              <div>
                <h2>Deterministic impact</h2>
                <small>
                  STATIC TOPOLOGY IMPACT · {impact.totalChanges} changes · {impact.policyVersion}
                  {impact.changesTruncated ? " · details truncated to 256" : ""}
                </small>
              </div>
              <GitCompare size={18} />
            </header>
            <div className="candidate-impact__summary">
              {SUMMARY_ROWS.map(({ key, label }) => {
                const counts = impact.summary[key];
                return (
                  <div key={key}>
                    <span>{label}</span>
                    <strong>{countText(counts)}</strong>
                    <small>
                      {counts.before} → {counts.after}
                    </small>
                  </div>
                );
              })}
              <div>
                <span>Projection</span>
                <strong>{impact.summary.projection.changed ? "changed" : "unchanged"}</strong>
                <small>{impact.summary.projection.changed ? "review required" : "same transform"}</small>
              </div>
            </div>

            {impact.changes.length > 0 && (
              <ol className="candidate-impact__changes">
                {impact.changes.map((change, index) => (
                  <li
                    key={`${change.entityType}:${change.entityId}:${change.changeType}:${index}`}
                  >
                    <StatusPill label={change.level} tone={impactTone(change.level)} />
                    <code>{change.entityType} / {change.entityId}</code>
                    <strong>{change.changeType}</strong>
                    <span>{change.fields.join(", ") || "identity"}</span>
                  </li>
                ))}
              </ol>
            )}
          </section>

          {impact.candidate.status === "VALIDATED" && (
            <section className="candidate-publish-panel" aria-label="Publish candidate">
              <div>
                <strong>显式 Publish 确认</strong>
                <span>
                  输入版本号 <code>{impact.candidate.mapVersion}</code>，确认
                  {impact.currentPublished ? "归档当前 PUBLISHED 并" : "首次"}
                  发布本 candidate。仅包含已编译 snapshot；ACTIVE 与 generation 保持不变。
                </span>
              </div>
              <input
                value={confirmation}
                onChange={(event) => setConfirmation(event.target.value)}
                aria-label="输入 candidate 版本号以确认 Publish"
                placeholder={impact.candidate.mapVersion}
                disabled={workflow.publishPhase === "publishing"}
                autoComplete="off"
              />
              <button
                className="topbar__state candidate-publish-button"
                disabled={!publishReady}
                onClick={() => {
                  if (!publishReady) return;
                  if (!window.confirm(
                    `确认 Publish ${impact.candidate.siteCode} / ${impact.candidate.mapVersion}？\n` +
                    `candidate: ${impact.candidate.mapVersionId}\n` +
                    `source: ${impact.candidate.sourceSha256}\n` +
                    `manifest: ${impact.candidate.manifestSha256}\n` +
                    `impact: ${impact.level} / ${impact.impactSha256}\n` +
                    `ACTIVE: ${impact.baseline ? `${impact.baseline.mapVersion} / generation ${impact.baseline.activationGeneration}` : "none"}\n` +
                    `current PUBLISHED: ${impact.currentPublished?.mapVersion ?? "none"}\n\n` +
                    "这会归档当前 PUBLISHED，但不会 Activate 或改变 runtime generation。" +
                    (localDraftDirty ? "\n当前未保存编辑不会包含在本次 Publish。" : "")
                  )) return;
                  void workflow.publish();
                }}
              >
                <Send size={14} />
                {workflow.publishPhase === "publishing" ? "发布中" : "Publish candidate"}
              </button>
            </section>
          )}

          {!impact.publishEligible && impact.candidate.status === "VALIDATED" && (
            <div className="candidate-review__error" role="alert">
              当前 impact snapshot 不允许 Publish；请刷新 catalog 并重新评估。
            </div>
          )}

          <section className="candidate-topology">
            <header>
              <div>
                <h2>Compiled candidate topology</h2>
                <small>
                  严格读取 mhs.ui-map/v1；不是 source preview，也不是 ACTIVE runtime。
                </small>
              </div>
              <StatusPill label="CANDIDATE" tone="warn" />
            </header>
            <MapTopologyBrowser topology={topology} />
          </section>
        </>
      )}
    </section>
  );
}

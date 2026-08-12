import {
  AlertTriangle,
  CheckCircle2,
  Database,
  History,
  KeyRound,
  LockKeyhole,
  LogOut,
  PauseCircle,
  PlayCircle,
  RefreshCw,
  RotateCcw,
  Send,
  ServerOff,
  ShieldAlert
} from "lucide-react";
import { useEffect, useState, type FormEvent } from "react";
import type {
  MapMaintenanceWindow,
  MapActivationOperation,
  MapRuntimeActionReadiness,
  MapRuntimeCatalogIdentity,
  MapRuntimeDesiredActiveIdentity
} from "../map/mapMaintenance";
import {
  runtimeVerificationAllowsClose,
  runtimeVerificationNeedsProbe
} from "../map/mapMaintenance";
import {
  type MapMaintenanceController,
  type MapMaintenanceSessionMode
} from "../map/useMapMaintenance";
import { StatusPill } from "./StatusPill";

const BLOCKER_LABELS = [
  ["nonTerminalOrders", "未终态订单"],
  ["pendingOutbox", "Pending outbox"],
  ["inFlightOutbox", "In-flight outbox"],
  ["failedOutbox", "Failed outbox"],
  ["startingSimulations", "Starting simulations"],
  ["runningSimulations", "Running simulations"]
] as const;

function shortSha(value: string): string {
  return `${value.slice(0, 10)}…${value.slice(-6)}`;
}

function shortId(value: string): string {
  return `${value.slice(0, 8)}…${value.slice(-6)}`;
}

function displayTime(value: string | null): string {
  if (!value) return "—";
  return new Intl.DateTimeFormat("zh-CN", {
    year: "numeric",
    month: "2-digit",
    day: "2-digit",
    hour: "2-digit",
    minute: "2-digit",
    second: "2-digit",
    hour12: false
  }).format(new Date(value));
}

function identitySummary(
  label: string,
  identity: MapRuntimeCatalogIdentity | MapRuntimeDesiredActiveIdentity | null,
  note: string
) {
  const generation =
    identity && "activationGeneration" in identity
      ? identity.activationGeneration
      : null;
  return (
    <article className="maintenance-identity">
      <header>
        <span>{label}</span>
        {identity && (
          <StatusPill
            label={identity.status}
            tone={identity.status === "PUBLISHED" ? "warn" : "neutral"}
          />
        )}
      </header>
      {identity ? (
        <>
          <strong>{identity.mapVersion || "(empty version)"}</strong>
          <code>{identity.mapVersionId}</code>
          <small>
            source {shortSha(identity.sourceSha256)} · manifest{" "}
            {shortSha(identity.manifestSha256)}
            {generation === null ? "" : ` · generation ${generation}`}
          </small>
        </>
      ) : (
        <strong className="maintenance-identity__none">none</strong>
      )}
      <p>{note}</p>
    </article>
  );
}

function readinessCard(
  label: "ACTIVATE" | "ROLLBACK",
  readiness: MapRuntimeActionReadiness
) {
  return (
    <article className="maintenance-readiness">
      <header>
        <div>
          <span>{label} READINESS</span>
          <strong>{readiness.eligible ? "Eligible" : "Not eligible"}</strong>
        </div>
        <StatusPill
          label={readiness.eligible ? "ELIGIBLE" : "BLOCKED"}
          tone={readiness.eligible ? "good" : "bad"}
        />
      </header>
      <dl>
        <div>
          <dt>Target</dt>
          <dd>
            {readiness.target
              ? `${readiness.target.mapVersion} / ${shortId(readiness.target.mapVersionId)}`
              : "none"}
          </dd>
        </div>
        <div>
          <dt>Artifact verified</dt>
          <dd>{readiness.artifactReady ? "yes" : "no"}</dd>
        </div>
      </dl>
      {readiness.reasons.length > 0 ? (
        <ul aria-label={`${label} readiness reasons`}>
          {readiness.reasons.map((reason) => (
            <li key={reason}>
              <code>{reason}</code>
            </li>
          ))}
        </ul>
      ) : (
        <p>当前 point-in-time readiness 没有 blocker reason。</p>
      )}
      <small>eligibility 是 point-in-time advisory；执行仍需服务端逐请求授权和 CAS。</small>
    </article>
  );
}

function windowStatus(window: MapMaintenanceWindow | null) {
  if (!window) {
    return (
      <div className="maintenance-window maintenance-window--closed">
        <PlayCircle size={20} />
        <div>
          <strong>Admission 正常</strong>
          <span>当前严格快照没有 OPEN maintenance window。</span>
        </div>
        <StatusPill label="NO OPEN WINDOW" tone="neutral" />
      </div>
    );
  }
  return (
    <div className="maintenance-window maintenance-window--open">
      <PauseCircle size={20} />
      <div>
        <strong>Admission 已暂停</strong>
        <span>
          OPEN {window.windowId} · {window.changeReference} ·{" "}
          {displayTime(window.openedAt)}
        </span>
        <small>
          {window.openedBy}: {window.openReason}
        </small>
      </div>
      <StatusPill label="OPEN" tone="warn" />
    </div>
  );
}

export function MapMaintenanceControl({
  maintenance
}: {
  maintenance: MapMaintenanceController;
}) {
  const [tokenInput, setTokenInput] = useState("");
  const [requestedMode, setRequestedMode] =
    useState<MapMaintenanceSessionMode>("readonly");
  const [openReason, setOpenReason] = useState("");
  const [changeReference, setChangeReference] = useState("");
  const [openConfirmation, setOpenConfirmation] = useState("");
  const [closeReason, setCloseReason] = useState("");
  const [verificationReference, setVerificationReference] = useState("");
  const [closeConfirmation, setCloseConfirmation] = useState("");
  const [activationOperation, setActivationOperation] =
    useState<MapActivationOperation>("ACTIVATE");
  const [activationReason, setActivationReason] = useState("");
  const [approvalReference, setApprovalReference] = useState("");
  const [activationConfirmation, setActivationConfirmation] = useState("");
  const [adapterEvidenceReference, setAdapterEvidenceReference] = useState("");
  const [runtimeVerificationReason, setRuntimeVerificationReason] = useState("");
  const [runtimeVerificationConfirmation, setRuntimeVerificationConfirmation] =
    useState("");

  const readModel = maintenance.readModel;
  const snapshot = readModel?.snapshot ?? null;
  const expectedOpenConfirmation = snapshot
    ? `PAUSE ${snapshot.siteCode}`
    : "";
  const expectedCloseConfirmation =
    snapshot?.window?.status === "OPEN"
      ? `RESUME ${snapshot.siteCode} ${snapshot.window.windowId}`
      : "";
  const commandBusy = maintenance.commandPhase === "submitting";
  const commandUncertain = maintenance.commandPhase === "uncertain";
  const commandProtected = commandBusy || maintenance.pendingAttempt !== null;
  const mutationBusy = commandBusy || maintenance.refreshing;
  const selectedReadiness = snapshot
    ? activationOperation === "ACTIVATE"
      ? snapshot.actions.activate
      : snapshot.actions.rollback
    : null;
  const expectedActivationConfirmation =
    snapshot && selectedReadiness?.target
      ? `${activationOperation} ${snapshot.siteCode} ${selectedReadiness.target.mapVersion}`
      : "";
  const activationReady = Boolean(
    snapshot?.window?.status === "OPEN" &&
      selectedReadiness?.eligible &&
      selectedReadiness.artifactReady &&
      selectedReadiness.target
  );
  const expectedRuntimeVerificationConfirmation =
    snapshot?.window?.status === "OPEN" &&
    snapshot.active &&
    snapshot.runtimeVerification.required
      ? `VERIFY ${snapshot.siteCode} ${snapshot.active.activationGeneration}`
      : "";
  const runtimeVerificationReady = Boolean(
    snapshot?.window?.status === "OPEN" &&
      snapshot.active &&
      runtimeVerificationNeedsProbe(snapshot.runtimeVerification)
  );
  const closeBlockedByRuntimeVerification = Boolean(
    snapshot && !runtimeVerificationAllowsClose(snapshot.runtimeVerification)
  );
  const runtimeVerificationExpired =
    snapshot?.runtimeVerification.status === "EXPIRED";

  useEffect(() => {
    setOpenConfirmation("");
    setCloseConfirmation("");
    setActivationConfirmation("");
    setRuntimeVerificationConfirmation("");
  }, [
    activationOperation,
    snapshot?.siteCode,
    snapshot?.window?.windowId,
    snapshot?.active?.activationGeneration,
    snapshot?.runtimeVerification.activationCommandId,
    snapshot?.runtimeVerification.verificationId,
    snapshot?.currentPublished?.mapVersionId,
    selectedReadiness?.target?.mapVersionId
  ]);

  useEffect(() => {
    if (maintenance.pendingAttempt) setRequestedMode("operate");
  }, [maintenance.pendingAttempt]);

  async function authenticate(event: FormEvent<HTMLFormElement>) {
    event.preventDefault();
    const submittedToken = tokenInput;
    // Clear the visible password control before awaiting any network result.
    // The hook keeps a successful token only in its React ref.
    setTokenInput("");
    await maintenance.authenticate(submittedToken, requestedMode);
  }

  async function submitOpen(event: FormEvent<HTMLFormElement>) {
    event.preventDefault();
    if (openConfirmation !== expectedOpenConfirmation) return;
    const succeeded = await maintenance.openWindow(openReason, changeReference);
    if (succeeded) {
      setOpenReason("");
      setChangeReference("");
      setOpenConfirmation("");
    }
  }

  async function submitClose(event: FormEvent<HTMLFormElement>) {
    event.preventDefault();
    if (closeConfirmation !== expectedCloseConfirmation) return;
    const succeeded = await maintenance.closeWindow(
      closeReason,
      verificationReference
    );
    if (succeeded) {
      setCloseReason("");
      setVerificationReference("");
      setCloseConfirmation("");
    }
  }

  async function submitActivation(event: FormEvent<HTMLFormElement>) {
    event.preventDefault();
    const target = selectedReadiness?.target;
    if (
      !snapshot ||
      !snapshot.window ||
      !target ||
      !activationReady ||
      activationConfirmation !== expectedActivationConfirmation
    ) {
      return;
    }
    if (!window.confirm(
      `确认 ${activationOperation} ${snapshot.siteCode} / ${target.mapVersion}？\n` +
      `window: ${snapshot.window.windowId}\n` +
      `target: ${target.mapVersionId}\n` +
      `source: ${target.sourceSha256}\n` +
      `manifest: ${target.manifestSha256}\n` +
      `expected ACTIVE: ${snapshot.active ? `${snapshot.active.mapVersionId} / generation ${snapshot.active.activationGeneration}` : "none"}\n` +
      `expected PUBLISHED: ${snapshot.currentPublished?.mapVersionId ?? "none"}\n` +
      `approval: ${approvalReference}\n\n` +
      "此命令会改变数据库 desired runtime 并增加 generation；不会 reload 实例，也不会自动关闭维护窗口。"
    )) return;
    const succeeded = await maintenance.executeActivation(
      activationOperation,
      activationReason,
      approvalReference
    );
    if (succeeded) {
      setActivationReason("");
      setApprovalReference("");
      setActivationConfirmation("");
    }
  }

  async function submitRuntimeVerification(event: FormEvent<HTMLFormElement>) {
    event.preventDefault();
    if (
      !snapshot?.active ||
      !snapshot.window ||
      !runtimeVerificationReady ||
      runtimeVerificationConfirmation !==
        expectedRuntimeVerificationConfirmation
    ) {
      return;
    }
    if (!window.confirm(
      `确认验证 ${snapshot.siteCode} / generation ${snapshot.active.activationGeneration}？\n` +
      `activation command: ${snapshot.runtimeVerification.activationCommandId}\n` +
      `expected map: ${snapshot.active.mapVersionId}\n` +
      `source: ${snapshot.active.sourceSha256}\n` +
      `manifest: ${snapshot.active.manifestSha256}\n` +
      `Adapter evidence: ${adapterEvidenceReference}\n\n` +
      "服务端将实时探测固定配置的 Map Service；Adapter 记录仍只是外部证据，不是实例 ACK。"
    )) return;
    const succeeded = await maintenance.verifyRuntime(
      adapterEvidenceReference,
      runtimeVerificationReason
    );
    if (succeeded) {
      setAdapterEvidenceReference("");
      setRuntimeVerificationReason("");
      setRuntimeVerificationConfirmation("");
    }
  }

  function abandonPendingAttempt() {
    const attempt = maintenance.pendingAttempt;
    if (!attempt || commandBusy) return;
    const confirmation = `ABANDON ${attempt.siteCode}`;
    const typed = window.prompt(
      `${attempt.label} 的服务端结果仍未知。先核对对应的 maintenance-window ` +
        `或 activation-command/event ledger；` +
        `放弃后本页将允许创建新命令，可能造成重复操作。\n\n` +
        `如已完成外部核对，请输入：${confirmation}`
    );
    if (typed !== confirmation) return;
    maintenance.abandonPendingAttempt();
  }

  if (maintenance.sessionPhase !== "authenticated" || !snapshot || !readModel) {
    return (
      <section className="maintenance-login" aria-labelledby="maintenance-login-title">
        <div className="maintenance-login__intro">
          <LockKeyhole size={28} />
          <div>
            <span>MAP RUNTIME CONTROL</span>
            <h2 id="maintenance-login-title">建立仅内存维护会话</h2>
            <p>
              Bearer token 只保存在当前 React 会话中，不写入 localStorage、
              sessionStorage、IndexedDB 或 URL；认证成功后页面只显示服务端 principal。
            </p>
          </div>
        </div>

        {maintenance.sessionError && (
          <div className="maintenance-alert maintenance-alert--error" role="alert">
            <AlertTriangle size={18} />
            <div>
              <strong>认证或读取失败</strong>
              <span>{maintenance.sessionError}</span>
            </div>
            <button
              className="topbar__state"
              onClick={maintenance.clearSession}
              disabled={commandProtected}
            >
              清除
            </button>
          </div>
        )}

        {maintenance.pendingAttempt && (
          <div className="maintenance-alert maintenance-alert--uncertain" role="alert">
            <AlertTriangle size={18} />
            <div>
              <strong>原命令仍待确认</strong>
              <span>
                {maintenance.pendingAttempt.label} 的原 Idempotency-Key/payload 已保留；
                请用 principal {maintenance.pendingAttempt.principal}、Site{" "}
                {maintenance.pendingAttempt.siteCode} 的新 token 建立操作会话。
              </span>
            </div>
            <button className="topbar__state" onClick={abandonPendingAttempt}>
              外部核对后放弃
            </button>
          </div>
        )}

        <form className="maintenance-login__form" onSubmit={authenticate}>
          <label>
            <span>Raw Bearer token</span>
            <input
              type="password"
              value={tokenInput}
              onChange={(event) => setTokenInput(event.target.value)}
              autoComplete="off"
              spellCheck={false}
              disabled={maintenance.sessionPhase === "authenticating"}
              required
            />
          </label>
          <fieldset>
            <legend>本页 UI 会话模式</legend>
            <label>
              <input
                type="radio"
                name="maintenance-session-mode"
                value="readonly"
                checked={requestedMode === "readonly"}
                onChange={() => setRequestedMode("readonly")}
                disabled={
                  maintenance.sessionPhase === "authenticating" ||
                  maintenance.pendingAttempt !== null
                }
              />
              <span>
                <strong>只读会话（默认）</strong>
                隐藏 Open/Close 控件，只查看 readiness 与历史。
              </span>
            </label>
            <label>
              <input
                type="radio"
                name="maintenance-session-mode"
                value="operate"
                checked={requestedMode === "operate"}
                onChange={() => setRequestedMode("operate")}
                disabled={maintenance.sessionPhase === "authenticating"}
              />
              <span>
                <strong>操作会话</strong>
                显示 Open/Close 和 activation command 控件；服务端 403 才是授权真相。
              </span>
            </label>
          </fieldset>
          <button
            className="maintenance-primary-button"
            disabled={
              tokenInput.length === 0 ||
              maintenance.sessionPhase === "authenticating"
            }
          >
            {maintenance.sessionPhase === "authenticating" ? (
              <RefreshCw size={15} className="spin" />
            ) : (
              <KeyRound size={15} />
            )}
            {maintenance.sessionPhase === "authenticating"
              ? "认证并读取中"
              : "认证并读取严格快照"}
          </button>
        </form>
      </section>
    );
  }

  return (
    <section className="maintenance-console" aria-label="Map maintenance console">
      <header className="maintenance-console__header">
        <div>
          <span>AUTHENTICATED PRINCIPAL</span>
          <strong>{snapshot.principal}</strong>
          <small>
            {maintenance.sessionMode === "operate"
              ? "操作控件显示模式；权限仍由服务端逐请求校验"
              : "只读 UI 会话"}
          </small>
        </div>
        <div>
          <StatusPill
            label={maintenance.sessionMode === "operate" ? "OPERATE UI" : "READ ONLY"}
            tone={maintenance.sessionMode === "operate" ? "warn" : "neutral"}
          />
          <button
            className="topbar__state map-refresh"
            onClick={() => void maintenance.refresh()}
            disabled={maintenance.refreshing || commandBusy}
          >
            <RefreshCw
              size={14}
              className={maintenance.refreshing ? "spin" : ""}
            />
            {maintenance.refreshing ? "刷新中" : "刷新"}
          </button>
          <button
            className="topbar__state map-refresh"
            onClick={maintenance.clearSession}
            disabled={commandProtected}
            title={
              commandProtected
                ? "必须先确认结果未知的原命令，不能丢弃其 key/payload"
                : undefined
            }
          >
            <LogOut size={14} />
            清除内存会话
          </button>
        </div>
      </header>

      <div
        className={
          snapshot.runtimeVerification.status === "FRESH"
            ? "maintenance-runtime-warning maintenance-runtime-warning--verified"
            : "maintenance-runtime-warning"
        }
        role="note"
      >
        {snapshot.runtimeVerification.status === "FRESH" ? (
          <CheckCircle2 size={22} />
        ) : (
          <ServerOff size={22} />
        )}
        <div>
          <strong>
            {snapshot.runtimeVerification.status === "FRESH"
              ? "当前 generation 的 Map Service LIVE_PROBE 回执仍在 freshness 窗口内"
              : snapshot.runtimeVerification.status === "EXPIRED"
                ? "Map Service LIVE_PROBE 回执已过期，Close 已被服务端门禁阻断"
                : snapshot.runtimeVerification.status === "RELOAD_REQUIRED"
                  ? "当前 activation command 尚未完成受控重载验证"
                  : "本窗口尚无需要重载验证的 activation command"}
          </strong>
          {snapshot.runtimeVerification.status === "FRESH" ? (
            <span>
              Map Service loaded identity 已由服务端 LIVE_PROBE 验证；Adapter 仅有
              EXTERNAL_REFERENCE，不是实例 ACK。runtimeReloadRequired=false，
              runtimeReverificationRequired=false，onlineRolloutPerformed=false。有效至{" "}
              {displayTime(snapshot.runtimeVerification.freshUntil)}。
            </span>
          ) : snapshot.runtimeVerification.status === "EXPIRED" ? (
            <span>
              数据库 desired runtime 未因此要求再次 reload；只需用新请求重新执行固定
              Map Service LIVE_PROBE。若 probe 失败，再按失败证据处理 reload。Adapter
              evidence 仍不是系统 ACK，onlineRolloutPerformed=false。
            </span>
          ) : (
            <span>
              下方 ACTIVE / PUBLISHED / previous 是数据库 desired/catalog 状态，不证明
              Adapter 或 Map Service 已加载。runtimeReloadRequired=
              {String(snapshot.runtimeReloadRequired)}，runtimeReverificationRequired=
              {String(snapshot.runtimeReverificationRequired)}，onlineRolloutPerformed=false。
            </span>
          )}
        </div>
      </div>

      <div className="maintenance-no-execute" role="note">
        <ShieldAlert size={20} />
        <div>
          <strong>Activation command 只改变 desired runtime</strong>
          <span>
            仅在 OPEN window 内通过独立 map.activation.execute 权限执行。成功会改变数据库
            ACTIVE 和 generation，但不会 reload adapter/Map Service、不会执行在线 rollout，
            也不会自动关闭窗口；完成外部重载与验证后才能恢复准入。
          </span>
        </div>
      </div>

      {maintenance.refreshError && (
        <div className="maintenance-alert maintenance-alert--error" role="alert">
          <AlertTriangle size={18} />
          <div>
            <strong>刷新失败，仍显示上一次快照</strong>
            <span>{maintenance.refreshError}</span>
          </div>
        </div>
      )}

      {maintenance.commandPhase === "uncertain" && maintenance.commandError && (
        <div className="maintenance-alert maintenance-alert--uncertain" role="alert">
          <AlertTriangle size={18} />
          <div>
            <strong>维护命令结果未知</strong>
            <span>{maintenance.commandError}</span>
            <small>
              {maintenance.pendingAttempt?.label ?? "原命令"}：
              将原始 payload 与同一个 Idempotency-Key 保留在当前 React 内存中；不要新建命令。
            </small>
          </div>
          <button
            className="topbar__state"
            onClick={() => void maintenance.retryPending()}
            disabled={mutationBusy}
          >
            使用同一 key 重放
          </button>
          <button
            className="topbar__state"
            onClick={abandonPendingAttempt}
            disabled={mutationBusy}
          >
            外部核对后放弃
          </button>
        </div>
      )}

      {maintenance.commandPhase === "failed" && maintenance.commandError && (
        <div className="maintenance-alert maintenance-alert--error" role="alert">
          <AlertTriangle size={18} />
          <div>
            <strong>命令已确定失败</strong>
            <span>{maintenance.commandError}</span>
          </div>
          <button className="topbar__state" onClick={maintenance.dismissCommandResult}>
            关闭
          </button>
        </div>
      )}

      {maintenance.receipt?.kind === "window" && (
        <div className="maintenance-alert maintenance-alert--success" role="status">
          <CheckCircle2 size={18} />
          <div>
            <strong>
              回执窗口记录：{maintenance.receipt.data.window.status} / 当前 Site admission{" "}
              {maintenance.receipt.data.admissionPaused ? "paused" : "resumed"}
            </strong>
            <span>
              {maintenance.receipt.data.window.windowId}
              {maintenance.receipt.data.idempotentReplay ? " · exact replay" : ""}
            </span>
          </div>
          <button className="topbar__state" onClick={maintenance.dismissCommandResult}>
            关闭
          </button>
        </div>
      )}

      {maintenance.receipt?.kind === "activation" && (
        <div className="maintenance-alert maintenance-alert--success" role="status">
          <CheckCircle2 size={18} />
          <div>
            <strong>
              {maintenance.receipt.data.operation} committed · desired generation{" "}
              {maintenance.receipt.data.activationGeneration}
            </strong>
            <span>
              target {shortId(maintenance.receipt.data.target.mapVersionId)} · command{" "}
              {shortId(maintenance.receipt.data.commandId)} · event{" "}
              {maintenance.receipt.data.activationEventId}
              {maintenance.receipt.data.idempotentReplay ? " · exact replay" : ""}
            </span>
            <small>
              Window remains OPEN. 完成外部受控重启后，由服务端 LIVE_PROBE Map Service
              并记录 Adapter 外部证据；这不是全实例 ACK 或 online rollout。
            </small>
          </div>
          <button className="topbar__state" onClick={maintenance.dismissCommandResult}>
            关闭
          </button>
        </div>
      )}

      {maintenance.receipt?.kind === "runtime-verification" && (
        <div
          className={
            maintenance.receipt.data.fresh
              ? "maintenance-alert maintenance-alert--success"
              : "maintenance-alert maintenance-alert--uncertain"
          }
          role="status"
        >
          {maintenance.receipt.data.fresh ? (
            <CheckCircle2 size={18} />
          ) : (
            <AlertTriangle size={18} />
          )}
          <div>
            <strong>
              {maintenance.receipt.data.fresh
                ? "Map Service probe passed"
                : "Exact replay recovered an expired verification"}{" "}
              · generation {maintenance.receipt.data.expectedActive.activationGeneration}
            </strong>
            <span>
              verification {shortId(maintenance.receipt.data.verificationId)} · Map Service{" "}
              {maintenance.receipt.data.mapServiceInstanceId}
              {maintenance.receipt.data.idempotentReplay ? " · exact replay" : ""}
              {" · "}
              {maintenance.receipt.data.fresh ? "FRESH" : "EXPIRED"} until{" "}
              {displayTime(maintenance.receipt.data.freshUntil)}
            </span>
            <small>
              Map Service 是服务端 LIVE_PROBE；Adapter 仅记录 EXTERNAL_REFERENCE，
              adapterAckCollected=false，onlineRolloutPerformed=false。这不是完整 runtime/Adapter
              验证；
              {maintenance.receipt.data.fresh
                ? "刷新严格快照后才能 Close。"
                : "旧回执重放不构成续期；刷新后用新 key 重新 LIVE_PROBE。"}
            </small>
          </div>
          <button className="topbar__state" onClick={maintenance.dismissCommandResult}>
            关闭
          </button>
        </div>
      )}

      {windowStatus(snapshot.window)}

      <section className="maintenance-identities" aria-label="数据库地图身份">
        {identitySummary(
          "DB DESIRED ACTIVE",
          snapshot.active,
          "site_map_runtime 期望身份；不是实例 loaded identity。"
        )}
        {identitySummary(
          "DB CURRENT PUBLISHED",
          snapshot.currentPublished,
          "Catalog 当前 PUBLISHED；不等于 ACTIVE，也不等于实例已加载。"
        )}
        {identitySummary(
          "DB PREVIOUS",
          snapshot.previous,
          "数据库 rollback 候选来源；其状态可能使 rollback readiness 被阻断。"
        )}
      </section>

      <section className="panel maintenance-blockers">
        <header className="panel__header">
          <div>
            <h2>Live admission blockers</h2>
            <small>observed {displayTime(snapshot.observedAt)}</small>
          </div>
          <StatusPill
            label={snapshot.blockers.clear ? "CLEAR" : "BLOCKED"}
            tone={snapshot.blockers.clear ? "good" : "bad"}
          />
        </header>
        <div className="maintenance-blockers__grid">
          {BLOCKER_LABELS.map(([field, label]) => (
            <div key={field}>
              <span>{label}</span>
              <strong>{snapshot.blockers[field]}</strong>
            </div>
          ))}
        </div>
      </section>

      <section className="maintenance-readiness-grid" aria-label="激活准备度">
        {readinessCard("ACTIVATE", snapshot.actions.activate)}
        {readinessCard("ROLLBACK", snapshot.actions.rollback)}
      </section>

      {snapshot.runtimeVerification.required && snapshot.active && snapshot.window && (
        <section
          className="maintenance-command-panel maintenance-runtime-verification-panel"
          aria-label="Map Service reload probe and external Adapter evidence"
        >
          <header>
            <div>
              <span>CONTROLLED RELOAD · WINDOW SCOPED</span>
              <h2>Record Map Service reload probe</h2>
            </div>
            <StatusPill
              label={snapshot.runtimeVerification.status}
              tone={
                snapshot.runtimeVerification.status === "FRESH"
                  ? "good"
                  : snapshot.runtimeVerification.status === "EXPIRED"
                    ? "bad"
                    : "warn"
              }
            />
          </header>
          <p>
            {runtimeVerificationExpired
              ? "此前的 loaded identity 证明已超过服务端 freshness 窗口；不要求先重复 reload，只需重新 LIVE_PROBE。若 probe 失败，再按失败证据处理 reload。"
              : "请先在外部按当前三锚点完成受控 restart/reload，并核对 RMF Adapter。"}
            本页没有 Restart 按钮；提交后由服务端探测固定配置的 Map Service
            health/current，浏览器不能指定 probe URL。
          </p>
          <div className="maintenance-command-panel__fence">
            <Database size={17} />
            <span>
              activation command: {snapshot.runtimeVerification.activationCommandId}
              <br />
              expected ACTIVE: {snapshot.active.mapVersion} / {snapshot.active.mapVersionId}
              <br />
              source {shortSha(snapshot.active.sourceSha256)} · manifest{" "}
              {shortSha(snapshot.active.manifestSha256)} · generation{" "}
              {snapshot.active.activationGeneration}
            </span>
          </div>
          <div className="maintenance-activation-panel__warning" role="note">
            <ShieldAlert size={18} />
            <span>
              Map Service identity 由系统 LIVE_PROBE 验证；Adapter 仅保存外部证据引用，
              adapterVerifiedBySystem=false、adapterAckCollected=false。这不是 Adapter ACK、
              多实例 quorum 或 online rollout。
            </span>
          </div>

          {snapshot.runtimeVerification.status === "FRESH" ? (
            <div className="maintenance-alert maintenance-alert--success" role="status">
              <CheckCircle2 size={18} />
              <div>
                <strong>Map Service probe 回执仍为 FRESH，可进入 Close 复核</strong>
                <span>
                  verification {snapshot.runtimeVerification.verificationId} ·{" "}
                  verified {displayTime(snapshot.runtimeVerification.verifiedAt)} · fresh until{" "}
                  {displayTime(snapshot.runtimeVerification.freshUntil)}
                </span>
                <small>
                  Close 会自动绑定此 verificationId，并由服务端在事务内重新校验
                  window/ACTIVE/freshness；浏览器时间不参与门禁。
                </small>
              </div>
            </div>
          ) : maintenance.sessionMode === "operate" ? (
            <>
              {runtimeVerificationExpired && (
                <div className="maintenance-alert maintenance-alert--uncertain" role="status">
                  <AlertTriangle size={18} />
                  <div>
                    <strong>旧 receipt 已 EXPIRED；重新 probe 不代表再次 reload</strong>
                    <span>
                      verification {snapshot.runtimeVerification.verificationId} · expired at{" "}
                      {displayTime(snapshot.runtimeVerification.freshUntil)}
                    </span>
                    <small>
                      使用新 key 重新执行服务端 LIVE_PROBE；exact replay 旧 key 只会恢复旧
                      receipt，不会续期。
                    </small>
                  </div>
                </div>
              )}
              <form onSubmit={submitRuntimeVerification}>
                <label>
                  <span>Adapter external evidence reference</span>
                  <input
                    value={adapterEvidenceReference}
                    onChange={(event) =>
                      setAdapterEvidenceReference(event.target.value)
                    }
                    maxLength={256}
                    required
                    disabled={mutationBusy || commandUncertain}
                  />
                  <small>
                    填写外部 runbook、日志或部署记录引用；它不等同于 Adapter 实例 ACK。
                  </small>
                </label>
                <label>
                  <span>Verification reason</span>
                  <textarea
                    value={runtimeVerificationReason}
                    onChange={(event) =>
                      setRuntimeVerificationReason(event.target.value)
                    }
                    maxLength={1024}
                    required
                    disabled={mutationBusy || commandUncertain}
                  />
                </label>
                <label className="maintenance-command-panel__confirm">
                  <span>
                    精确输入 <code>{expectedRuntimeVerificationConfirmation}</code>
                  </span>
                  <input
                    value={runtimeVerificationConfirmation}
                    onChange={(event) =>
                      setRuntimeVerificationConfirmation(event.target.value)
                    }
                    autoComplete="off"
                    spellCheck={false}
                    disabled={
                      mutationBusy || commandUncertain || !runtimeVerificationReady
                    }
                  />
                </label>
                <button
                  className="maintenance-primary-button maintenance-primary-button--activate"
                  disabled={
                    mutationBusy ||
                    commandUncertain ||
                    !runtimeVerificationReady ||
                    adapterEvidenceReference.trim().length === 0 ||
                    runtimeVerificationReason.trim().length === 0 ||
                    runtimeVerificationConfirmation !==
                      expectedRuntimeVerificationConfirmation
                  }
                >
                  <CheckCircle2 size={16} />
                  {commandBusy
                    ? "探测并提交中"
                    : runtimeVerificationExpired
                      ? "Re-probe Map Service with a new key"
                      : "Probe Map Service and verify"}
                </button>
              </form>
            </>
          ) : (
            <div className="maintenance-alert maintenance-alert--uncertain" role="status">
              <ServerOff size={18} />
              <div>
                <strong>
                  {runtimeVerificationExpired
                    ? "等待操作会话重新执行 LIVE_PROBE"
                    : "等待操作会话提交受控重载验证"}
                </strong>
                <span>
                  当前只读会话不会显示证据输入或变更控件；过期状态不会由浏览器自行续期。
                </span>
              </div>
            </div>
          )}
        </section>
      )}

      {maintenance.sessionMode === "operate" && snapshot.window && (
        <section
          className="maintenance-command-panel maintenance-activation-panel"
          aria-label="Approved map activation command"
        >
          <header>
            <div>
              <span>APPROVED EXECUTION · WINDOW SCOPED</span>
              <h2>Activate / Rollback desired runtime</h2>
            </div>
            <StatusPill label="map.activation.execute REQUIRED" tone="warn" />
          </header>
          <p>
            该表单把当前 OPEN window、target、expected ACTIVE 和 expected PUBLISHED
            固定进同一命令。readiness 只是建议值，服务端会重新校验权限、窗口、blocker、
            artifact 和 CAS；成功后窗口仍保持 OPEN。
          </p>
          <form onSubmit={submitActivation}>
            <label>
              <span>Operation</span>
              <select
                value={activationOperation}
                onChange={(event) =>
                  setActivationOperation(event.target.value as MapActivationOperation)
                }
                disabled={mutationBusy || commandUncertain}
              >
                <option value="ACTIVATE">ACTIVATE current PUBLISHED</option>
                <option value="ROLLBACK">ROLLBACK to previous ARCHIVED</option>
              </select>
            </label>

            <div className="maintenance-command-panel__fence">
              <Database size={17} />
              <span>
                target: {selectedReadiness?.target
                  ? `${selectedReadiness.target.mapVersion} / ${selectedReadiness.target.mapVersionId}`
                  : "none"}
                <br />
                expected ACTIVE: {snapshot.active
                  ? `${snapshot.active.mapVersionId} / generation ${snapshot.active.activationGeneration}`
                  : "null"}
                <br />
                expected PUBLISHED: {snapshot.currentPublished?.mapVersionId ?? "none"}
              </span>
            </div>

            {!activationReady && (
              <div className="maintenance-alert maintenance-alert--error" role="alert">
                <AlertTriangle size={18} />
                <div>
                  <strong>{activationOperation} 当前不可执行</strong>
                  <span>
                    {selectedReadiness?.reasons.join(", ") ||
                      "缺少 OPEN window 或 verified target"}
                  </span>
                </div>
              </div>
            )}

            <label>
              <span>Approval reference</span>
              <input
                value={approvalReference}
                onChange={(event) => setApprovalReference(event.target.value)}
                maxLength={256}
                required
                disabled={mutationBusy || commandUncertain}
              />
              <small>填写已批准变更单或审批记录引用；不能由 UI 代替审批。</small>
            </label>
            <label>
              <span>Execution reason</span>
              <textarea
                value={activationReason}
                onChange={(event) => setActivationReason(event.target.value)}
                maxLength={1024}
                required
                disabled={mutationBusy || commandUncertain}
              />
            </label>
            <label className="maintenance-command-panel__confirm">
              <span>
                精确输入 <code>{expectedActivationConfirmation || "不可执行"}</code>
              </span>
              <input
                value={activationConfirmation}
                onChange={(event) => setActivationConfirmation(event.target.value)}
                autoComplete="off"
                spellCheck={false}
                disabled={mutationBusy || commandUncertain || !activationReady}
              />
            </label>
            <div className="maintenance-activation-panel__warning" role="note">
              <ServerOff size={18} />
              <span>
                提交后只改变 DB desired ACTIVE 并增加 generation；不会 reload 实例、不会
                online rollout、不会自动 Close window。
              </span>
            </div>
            <button
              className="maintenance-primary-button maintenance-primary-button--activate"
              disabled={
                mutationBusy ||
                commandUncertain ||
                !activationReady ||
                activationReason.trim().length === 0 ||
                approvalReference.trim().length === 0 ||
                activationConfirmation !== expectedActivationConfirmation
              }
            >
              {activationOperation === "ACTIVATE" ? (
                <Send size={16} />
              ) : (
                <RotateCcw size={16} />
              )}
              {commandBusy ? "提交中" : `Execute ${activationOperation}`}
            </button>
          </form>
        </section>
      )}

      {maintenance.sessionMode === "operate" && (
        <section className="maintenance-command-panel" aria-label="维护窗口操作">
          <header>
            <div>
              <span>OPERATE UI MODE</span>
              <h2>{snapshot.window ? "Close maintenance window" : "Open maintenance window"}</h2>
            </div>
            <StatusPill label="SERVER 403 IS AUTHORITATIVE" tone="warn" />
          </header>
          <p>
            选择操作会话只控制控件可见性，不伪造 principal permission。本窗口 Open/Close POST 仍由服务端
            <code>map.maintenance.operate</code> 校验。
          </p>

          {!snapshot.window ? (
            <form onSubmit={submitOpen}>
              <label>
                <span>Reason</span>
                <textarea
                  value={openReason}
                  onChange={(event) => setOpenReason(event.target.value)}
                  maxLength={1024}
                  required
                  disabled={mutationBusy || commandUncertain}
                />
              </label>
              <label>
                <span>Change reference</span>
                <input
                  value={changeReference}
                  onChange={(event) => setChangeReference(event.target.value)}
                  maxLength={256}
                  required
                  disabled={mutationBusy || commandUncertain}
                />
              </label>
              <label className="maintenance-command-panel__confirm">
                <span>
                  精确输入 <code>{expectedOpenConfirmation}</code>
                </span>
                <input
                  value={openConfirmation}
                  onChange={(event) => setOpenConfirmation(event.target.value)}
                  autoComplete="off"
                  spellCheck={false}
                  disabled={mutationBusy || commandUncertain}
                />
              </label>
              <button
                className="maintenance-primary-button maintenance-primary-button--pause"
                disabled={
                  mutationBusy ||
                  commandUncertain ||
                  openReason.trim().length === 0 ||
                  changeReference.trim().length === 0 ||
                  openConfirmation !== expectedOpenConfirmation
                }
              >
                <PauseCircle size={16} />
                {commandBusy ? "提交中" : "Open window / Pause admission"}
              </button>
            </form>
          ) : (
            <form onSubmit={submitClose}>
              <div className="maintenance-command-panel__fence">
                <Database size={17} />
                <span>
                  expectedActive 已从本页最新严格快照捕获：
                  {snapshot.active
                    ? `${snapshot.active.mapVersionId} / generation ${snapshot.active.activationGeneration}`
                    : "null（期望仍无 DB ACTIVE）"}
                  <br />
                  runtimeVerificationId 自动绑定：
                  {snapshot.runtimeVerification.verificationId ?? "null"}
                </span>
              </div>
              {closeBlockedByRuntimeVerification && (
                <div className="maintenance-alert maintenance-alert--error" role="alert">
                  <ServerOff size={18} />
                  <div>
                    <strong>
                      {runtimeVerificationExpired
                        ? "Close blocked：runtime verification 已过期"
                        : "Close blocked：当前 generation 尚未完成 runtime verification"}
                    </strong>
                    <span>
                      {runtimeVerificationExpired
                        ? "使用新 key 重新执行 Map Service LIVE_PROBE；不需先重复 reload，probe 失败时再处理 reload。"
                        : "先完成外部受控 reload、Map Service LIVE_PROBE 与 Adapter 外部证据记录。"}
                    </span>
                  </div>
                </div>
              )}
              <label>
                <span>Close reason</span>
                <textarea
                  value={closeReason}
                  onChange={(event) => setCloseReason(event.target.value)}
                  maxLength={1024}
                  required
                  disabled={
                    mutationBusy ||
                    commandUncertain ||
                    closeBlockedByRuntimeVerification
                  }
                />
              </label>
              <label>
                <span>External verification reference</span>
                <input
                  value={verificationReference}
                  onChange={(event) => setVerificationReference(event.target.value)}
                  maxLength={256}
                  required
                  disabled={
                    mutationBusy ||
                    commandUncertain ||
                    closeBlockedByRuntimeVerification
                  }
                />
                <small>它是外部记录引用，不是 instance ACK 或 online rollout 证明。</small>
              </label>
              <label className="maintenance-command-panel__confirm">
                <span>
                  精确输入 <code>{expectedCloseConfirmation}</code>
                </span>
                <input
                  value={closeConfirmation}
                  onChange={(event) => setCloseConfirmation(event.target.value)}
                  autoComplete="off"
                  spellCheck={false}
                  disabled={
                    mutationBusy ||
                    commandUncertain ||
                    closeBlockedByRuntimeVerification
                  }
                />
              </label>
              <button
                className="maintenance-primary-button"
                disabled={
                  mutationBusy ||
                  commandUncertain ||
                  closeBlockedByRuntimeVerification ||
                  closeReason.trim().length === 0 ||
                  verificationReference.trim().length === 0 ||
                  closeConfirmation !== expectedCloseConfirmation
                }
              >
                <PlayCircle size={16} />
                {commandBusy ? "提交中" : "Close window / Resume admission"}
              </button>
            </form>
          )}
        </section>
      )}

      <section className="maintenance-history-grid">
        <article className="panel maintenance-history">
          <header className="panel__header">
            <div>
              <h2>Maintenance window history</h2>
              <small>durable newest-first records</small>
            </div>
            <History size={18} />
          </header>
          {readModel.windows.length === 0 ? (
            <div className="empty-state">暂无维护窗口记录</div>
          ) : (
            <div className="maintenance-table-wrap">
              <table className="data-table">
                <thead>
                  <tr>
                    <th>Status / window</th>
                    <th>Open</th>
                    <th>Close</th>
                  </tr>
                </thead>
                <tbody>
                  {readModel.windows.map((window) => (
                    <tr key={window.windowId}>
                      <td>
                        <StatusPill
                          label={window.status}
                          tone={window.status === "OPEN" ? "warn" : "neutral"}
                        />
                        <code>{shortId(window.windowId)}</code>
                      </td>
                      <td>
                        <strong>{window.changeReference}</strong>
                        <span>{window.openedBy} · {displayTime(window.openedAt)}</span>
                        <small>{window.openReason}</small>
                      </td>
                      <td>
                        {window.status === "CLOSED" ? (
                          <>
                            <strong>{window.verificationReference}</strong>
                            <span>{window.closedBy} · {displayTime(window.closedAt)}</span>
                            <small>{window.closeReason}</small>
                            {window.runtimeVerificationId && (
                              <code>
                                runtime verification {shortId(window.runtimeVerificationId)}
                              </code>
                            )}
                          </>
                        ) : (
                          <span>—</span>
                        )}
                      </td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          )}
        </article>

        <article className="panel maintenance-history">
          <header className="panel__header">
            <div>
              <h2>Activation event history</h2>
              <small>read-only ACTIVATE / ROLLBACK ledger</small>
            </div>
            <History size={18} />
          </header>
          {readModel.events.length === 0 ? (
            <div className="empty-state">暂无激活事件</div>
          ) : (
            <div className="maintenance-table-wrap">
              <table className="data-table">
                <thead>
                  <tr>
                    <th>Operation</th>
                    <th>Target</th>
                    <th>Actor / time</th>
                  </tr>
                </thead>
                <tbody>
                  {readModel.events.map((event) => (
                    <tr key={event.activationEventId}>
                      <td>
                        <StatusPill
                          label={event.operation}
                          tone={event.operation === "ACTIVATE" ? "good" : "warn"}
                        />
                        <span>generation {event.generation}</span>
                      </td>
                      <td>
                        <strong>{event.target.mapVersion}</strong>
                        <code>{shortId(event.target.mapVersionId)}</code>
                        <small>
                          source {shortSha(event.target.sourceSha256)} · manifest{" "}
                          {shortSha(event.target.manifestSha256)}
                        </small>
                      </td>
                      <td>
                        <strong>{event.activatedBy}</strong>
                        <span>{displayTime(event.createdAt)}</span>
                        <small>{event.reason ?? "no reason recorded"}</small>
                      </td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          )}
        </article>

        <article className="panel maintenance-history maintenance-runtime-verification-history">
          <header className="panel__header">
            <div>
              <h2>Runtime verification receipt history</h2>
              <small>
                configured-Site newest-first audit · server-evaluated freshness
              </small>
            </div>
            <History size={18} />
          </header>
          {readModel.runtimeVerifications.length === 0 ? (
            <div className="empty-state">暂无 runtime verification receipt</div>
          ) : (
            <div className="maintenance-table-wrap">
              <table className="data-table">
                <thead>
                  <tr>
                    <th>Freshness / receipt</th>
                    <th>Runtime identity</th>
                    <th>Verifier / evidence</th>
                    <th>System boundary</th>
                  </tr>
                </thead>
                <tbody>
                  {readModel.runtimeVerifications.map((verification) => (
                    <tr key={verification.verificationId}>
                      <td>
                        <StatusPill
                          label={verification.fresh ? "FRESH" : "EXPIRED"}
                          tone={verification.fresh ? "good" : "bad"}
                        />
                        <code>{shortId(verification.verificationId)}</code>
                        <span>
                          verified {displayTime(verification.verifiedAt)}
                        </span>
                        <span>
                          fresh until {displayTime(verification.freshUntil)}
                        </span>
                        <small>
                          server policy {verification.freshnessMaxAgeSeconds}s
                        </small>
                      </td>
                      <td>
                        <strong>
                          generation {verification.expectedActive.activationGeneration}
                        </strong>
                        <code>
                          map {shortId(verification.expectedActive.mapVersionId)}
                        </code>
                        <code>
                          command {shortId(verification.activationCommandId)}
                        </code>
                        <code>window {shortId(verification.windowId)}</code>
                        <small>
                          source {shortSha(verification.expectedActive.sourceSha256)} ·
                          manifest{" "}
                          {shortSha(verification.expectedActive.manifestSha256)}
                        </small>
                      </td>
                      <td>
                        <strong>{verification.verifiedBy}</strong>
                        <span>{verification.reason}</span>
                        <code>
                          Adapter EXTERNAL_REFERENCE:{" "}
                          {verification.adapterEvidenceReference}
                        </code>
                      </td>
                      <td>
                        <strong>{verification.mapServiceInstanceId}</strong>
                        <span>Map Service: system LIVE_PROBE</span>
                        <small>
                          Adapter system ACK: false · adapterAckCollected=false
                          <br />
                          onlineRolloutPerformed=false
                        </small>
                      </td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          )}
        </article>
      </section>
    </section>
  );
}

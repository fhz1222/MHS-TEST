import { useCallback, useEffect, useRef, useState } from "react";
import {
  activeIdentityFence,
  catalogIdentityFence,
  closeMapMaintenanceWindow,
  createMapRuntimeVerification,
  createMapMaintenanceIdempotencyKey,
  executeMapActivationCommand,
  loadMapMaintenanceReadModel,
  MapMaintenanceApiError,
  openMapMaintenanceWindow,
  runtimeVerificationAllowsClose,
  runtimeVerificationNeedsProbe,
  serializeCloseMapMaintenanceWindow,
  serializeMapActivationExecution,
  serializeMapRuntimeVerification,
  serializeOpenMapMaintenanceWindow,
  type MapActivationExecutionExpectation,
  type MapActivationExecutionReceipt,
  type MapActivationOperation,
  type MapMaintenanceReadModel,
  type MapMaintenanceWindowMutationReceipt,
  type MapRuntimeVerificationExpectation,
  type MapRuntimeVerificationReceipt
} from "./mapMaintenance";

const REQUEST_TIMEOUT_MS = 15_000;

export type MapMaintenanceSessionMode = "readonly" | "operate";
export type MapMaintenanceSessionPhase =
  | "idle"
  | "authenticating"
  | "authenticated";
export type MapMaintenanceCommandPhase =
  | "idle"
  | "submitting"
  | "succeeded"
  | "failed"
  | "uncertain";

interface PendingMapMaintenanceAttemptBase {
  idempotencyKey: string;
  rawBody: string;
  label: string;
  principal: string;
  siteCode: string;
}

interface PendingOpenAttempt extends PendingMapMaintenanceAttemptBase {
  operation: "open";
  windowId: null;
}

interface PendingCloseAttempt extends PendingMapMaintenanceAttemptBase {
  operation: "close";
  windowId: string;
}

interface PendingActivationAttempt extends PendingMapMaintenanceAttemptBase {
  operation: "activate" | "rollback";
  windowId: string;
  expectation: MapActivationExecutionExpectation;
}

interface PendingRuntimeVerificationAttempt
  extends PendingMapMaintenanceAttemptBase {
  operation: "verify";
  windowId: string;
  expectation: MapRuntimeVerificationExpectation;
}

export type PendingMapMaintenanceAttempt =
  | PendingOpenAttempt
  | PendingCloseAttempt
  | PendingActivationAttempt
  | PendingRuntimeVerificationAttempt;

export type MapMaintenanceCommandReceipt =
  | {
      kind: "window";
      operation: "open" | "close";
      data: MapMaintenanceWindowMutationReceipt;
    }
  | {
      kind: "activation";
      operation: MapActivationOperation;
      data: MapActivationExecutionReceipt;
    }
  | {
      kind: "runtime-verification";
      operation: "verify";
      data: MapRuntimeVerificationReceipt;
    };

interface RunningCommand {
  attempt: PendingMapMaintenanceAttempt;
  controller: AbortController;
}

interface TimedRequest {
  controller: AbortController;
  clear: () => void;
  timedOut: () => boolean;
}

function timedRequest(): TimedRequest {
  const controller = new AbortController();
  let timeoutReached = false;
  const timeout = globalThis.setTimeout(() => {
    timeoutReached = true;
    controller.abort();
  }, REQUEST_TIMEOUT_MS);
  return {
    controller,
    clear: () => globalThis.clearTimeout(timeout),
    timedOut: () => timeoutReached
  };
}

export function mapMaintenanceErrorMessage(reason: unknown): string {
  if (reason instanceof MapMaintenanceApiError) {
    return `${reason.code}: ${reason.message} (${reason.requestId})`;
  }
  return reason instanceof Error ? reason.message : "Map Runtime Control 请求失败";
}

export function isDefinitiveMaintenanceRejection(reason: unknown): boolean {
  return (
    reason instanceof MapMaintenanceApiError &&
    reason.status >= 400 &&
    reason.status < 500 &&
    reason.status !== 408 &&
    reason.status !== 425
  );
}

export function isAuthenticationRejection(reason: unknown): boolean {
  return (
    reason instanceof MapMaintenanceApiError &&
    (reason.status === 401 || reason.status === 403)
  );
}

function attemptMatchesReadModel(
  attempt: PendingMapMaintenanceAttempt,
  readModel: MapMaintenanceReadModel | null
): boolean {
  return (
    readModel?.snapshot.principal === attempt.principal &&
    readModel.snapshot.siteCode === attempt.siteCode
  );
}

export function useMapMaintenance() {
  const [sessionPhase, setSessionPhase] =
    useState<MapMaintenanceSessionPhase>("idle");
  const [sessionMode, setSessionMode] =
    useState<MapMaintenanceSessionMode>("readonly");
  const [sessionError, setSessionError] = useState<string | null>(null);
  const [readModel, setReadModel] = useState<MapMaintenanceReadModel | null>(null);
  const [refreshing, setRefreshing] = useState(false);
  const [refreshError, setRefreshError] = useState<string | null>(null);
  const [commandPhase, setCommandPhase] =
    useState<MapMaintenanceCommandPhase>("idle");
  const [commandError, setCommandError] = useState<string | null>(null);
  const [pendingAttempt, setPendingAttempt] =
    useState<PendingMapMaintenanceAttempt | null>(null);
  const [receipt, setReceipt] = useState<MapMaintenanceCommandReceipt | null>(
    null
  );

  const tokenRef = useRef<string | null>(null);
  const sessionPhaseRef = useRef(sessionPhase);
  const sessionModeRef = useRef(sessionMode);
  const readModelRef = useRef(readModel);
  const readRequestRef = useRef<TimedRequest | null>(null);
  const readGenerationRef = useRef(0);
  const commandRef = useRef<RunningCommand | null>(null);
  const commandGenerationRef = useRef(0);
  const pendingAttemptRef = useRef<PendingMapMaintenanceAttempt | null>(null);

  sessionPhaseRef.current = sessionPhase;
  sessionModeRef.current = sessionMode;
  readModelRef.current = readModel;
  pendingAttemptRef.current = pendingAttempt;

  const resetCommand = useCallback(() => {
    commandRef.current?.controller.abort();
    commandGenerationRef.current += 1;
    commandRef.current = null;
    pendingAttemptRef.current = null;
    setPendingAttempt(null);
    setCommandPhase("idle");
    setCommandError(null);
    setReceipt(null);
  }, []);

  const clearSession = useCallback(() => {
    // A request may already have committed even when its response has not
    // arrived. Never let logout destroy the only in-memory copy of its exact
    // key/body replay identity.
    if (commandRef.current || pendingAttemptRef.current) return false;
    readRequestRef.current?.controller.abort();
    readRequestRef.current?.clear();
    readRequestRef.current = null;
    readGenerationRef.current += 1;
    tokenRef.current = null;
    setSessionPhase("idle");
    setSessionMode("readonly");
    setSessionError(null);
    setReadModel(null);
    setRefreshing(false);
    setRefreshError(null);
    resetCommand();
    return true;
  }, [resetCommand]);

  const authenticate = useCallback(
    async (token: string, requestedMode: MapMaintenanceSessionMode) => {
      const retainedAttempt = pendingAttemptRef.current;
      if (commandRef.current) {
        setSessionError("维护命令仍在提交中，不能替换认证会话");
        return false;
      }
      if (retainedAttempt && requestedMode !== "operate") {
        setSessionError("结果未知的命令只能在操作会话中用原 key/payload 重放");
        return false;
      }
      readRequestRef.current?.controller.abort();
      readRequestRef.current?.clear();
      const request = timedRequest();
      readRequestRef.current = request;
      const generation = ++readGenerationRef.current;

      tokenRef.current = null;
      if (!retainedAttempt) resetCommand();
      setSessionPhase("authenticating");
      setSessionMode(requestedMode);
      setSessionError(null);
      setReadModel(null);
      setRefreshError(null);

      try {
        const loaded = await loadMapMaintenanceReadModel(
          token,
          request.controller.signal
        );
        if (generation !== readGenerationRef.current) {
          return false;
        }
        if (
          retainedAttempt &&
          !attemptMatchesReadModel(retainedAttempt, loaded)
        ) {
          tokenRef.current = null;
          setSessionPhase("idle");
          setReadModel(null);
          setSessionError(
            `结果未知的命令属于 ${retainedAttempt.principal} / ${retainedAttempt.siteCode}；` +
              "必须使用相同 principal 与 Site 上下文重新认证"
          );
          return false;
        }
        tokenRef.current = token;
        setReadModel(loaded);
        setSessionPhase("authenticated");
        if (retainedAttempt) {
          setCommandPhase("uncertain");
          setCommandError(
            "认证上下文已恢复；请使用保留的原 Idempotency-Key/payload 重放"
          );
        }
        return true;
      } catch (reason) {
        if (generation !== readGenerationRef.current) return false;
        tokenRef.current = null;
        setSessionPhase("idle");
        setReadModel(null);
        setSessionError(
          request.timedOut()
            ? "认证读取超时；Bearer token 未保留，请重新输入"
            : mapMaintenanceErrorMessage(reason)
        );
        return false;
      } finally {
        request.clear();
        if (readRequestRef.current === request) readRequestRef.current = null;
      }
    },
    [resetCommand]
  );

  const refresh = useCallback(async () => {
    const token = tokenRef.current;
    if (!token || sessionPhaseRef.current !== "authenticated") return false;

    readRequestRef.current?.controller.abort();
    readRequestRef.current?.clear();
    const request = timedRequest();
    readRequestRef.current = request;
    const generation = ++readGenerationRef.current;
    setRefreshing(true);
    setRefreshError(null);

    try {
      const loaded = await loadMapMaintenanceReadModel(
        token,
        request.controller.signal
      );
      if (
        generation !== readGenerationRef.current ||
        tokenRef.current !== token
      ) {
        return false;
      }
      const retainedAttempt = pendingAttemptRef.current;
      if (
        retainedAttempt &&
        !attemptMatchesReadModel(retainedAttempt, loaded)
      ) {
        tokenRef.current = null;
        setReadModel(null);
        setSessionPhase("idle");
        setSessionMode("readonly");
        setSessionError(
          `认证上下文不再匹配待确认命令的 ${retainedAttempt.principal} / ` +
            `${retainedAttempt.siteCode}；原 key/payload 仍保留`
        );
        setCommandPhase("uncertain");
        setCommandError(
          "principal 或 Site 已漂移；恢复原上下文并重新认证后才能重放"
        );
        return false;
      }
      setReadModel(loaded);
      return true;
    } catch (reason) {
      if (generation !== readGenerationRef.current) return false;
      const detail = request.timedOut()
        ? "刷新超时，页面保留上一次严格快照"
        : mapMaintenanceErrorMessage(reason);
      if (isAuthenticationRejection(reason)) {
        tokenRef.current = null;
        setReadModel(null);
        setSessionPhase("idle");
        setSessionMode("readonly");
        setSessionError(`${detail}；内存中的认证会话已清除`);
        if (pendingAttemptRef.current) {
          setCommandPhase("uncertain");
          setCommandError(
            `${detail}；原 Idempotency-Key 与 payload 已保留，请用同一 principal 重新认证后重放`
          );
        } else {
          resetCommand();
        }
      } else {
        setRefreshError(detail);
      }
      return false;
    } finally {
      request.clear();
      if (generation === readGenerationRef.current) setRefreshing(false);
      if (readRequestRef.current === request) readRequestRef.current = null;
    }
  }, [resetCommand]);

  const executeAttempt = useCallback(
    async (attempt: PendingMapMaintenanceAttempt) => {
      const token = tokenRef.current;
      const replayingUnknownAttempt = pendingAttemptRef.current === attempt;
      if (
        !token ||
        sessionPhaseRef.current !== "authenticated" ||
        sessionModeRef.current !== "operate"
      ) {
        setCommandPhase(replayingUnknownAttempt ? "uncertain" : "failed");
        setCommandError(
          replayingUnknownAttempt
            ? "原 key/payload 仍保留；请先用相同 principal/Site 建立操作会话"
            : "当前不是已认证的操作会话"
        );
        return false;
      }
      if (!attemptMatchesReadModel(attempt, readModelRef.current)) {
        if (replayingUnknownAttempt) {
          tokenRef.current = null;
          setReadModel(null);
          setSessionPhase("idle");
          setSessionMode("readonly");
          setSessionError(
            `待确认命令固定到 ${attempt.principal} / ${attempt.siteCode}；` +
              "当前认证上下文已清除"
          );
          setCommandPhase("uncertain");
          setCommandError("认证上下文不匹配；原 key/payload 仍保留，未发送重放请求");
        } else {
          setCommandPhase("failed");
          setCommandError("当前严格快照与待提交命令的 principal/Site 不一致");
        }
        return false;
      }

      commandRef.current?.controller.abort();
      const request = timedRequest();
      const generation = ++commandGenerationRef.current;
      commandRef.current = { attempt, controller: request.controller };
      pendingAttemptRef.current = attempt;
      setPendingAttempt(attempt);
      setCommandPhase("submitting");
      setCommandError(null);
      setReceipt(null);

      try {
        let loaded: MapMaintenanceCommandReceipt;
        if (attempt.operation === "open") {
          loaded = {
            kind: "window",
            operation: "open",
            data: await openMapMaintenanceWindow(
              token,
              attempt.idempotencyKey,
              attempt.rawBody,
              request.controller.signal
            )
          };
        } else if (attempt.operation === "close") {
          loaded = {
            kind: "window",
            operation: "close",
            data: await closeMapMaintenanceWindow(
              token,
              attempt.windowId,
              attempt.idempotencyKey,
              attempt.rawBody,
              request.controller.signal
            )
          };
        } else if (attempt.operation === "verify") {
          loaded = {
            kind: "runtime-verification",
            operation: "verify",
            data: await createMapRuntimeVerification(
              token,
              attempt.windowId,
              attempt.idempotencyKey,
              attempt.rawBody,
              attempt.expectation,
              request.controller.signal
            )
          };
        } else {
          loaded = {
            kind: "activation",
            operation: attempt.expectation.operation,
            data: await executeMapActivationCommand(
              token,
              attempt.windowId,
              attempt.idempotencyKey,
              attempt.rawBody,
              attempt.expectation,
              request.controller.signal
            )
          };
        }
        if (
          generation !== commandGenerationRef.current ||
          commandRef.current?.attempt !== attempt
        ) {
          return false;
        }
        commandRef.current = null;
        pendingAttemptRef.current = null;
        setPendingAttempt(null);
        setReceipt(loaded);
        setCommandPhase("succeeded");
        setCommandError(null);
        void refresh();
        return true;
      } catch (reason) {
        if (
          generation !== commandGenerationRef.current ||
          commandRef.current?.attempt !== attempt
        ) {
          return false;
        }
        commandRef.current = null;
        const detail = request.timedOut()
          ? "请求超时，服务端是否已经提交命令未知"
          : mapMaintenanceErrorMessage(reason);
        if (isDefinitiveMaintenanceRejection(reason)) {
          if (replayingUnknownAttempt) {
            if (isAuthenticationRejection(reason)) {
              tokenRef.current = null;
              setReadModel(null);
              setSessionPhase("idle");
              setSessionMode("readonly");
              setSessionError(`${detail}；内存中的认证会话已清除`);
            }
            setCommandPhase("uncertain");
            setCommandError(
              `${detail}；这是结果未知命令的重放，原 Idempotency-Key 与 payload 继续保留`
            );
          } else {
            pendingAttemptRef.current = null;
            setPendingAttempt(null);
            setCommandPhase("failed");
            setCommandError(detail);
            if (
              reason instanceof MapMaintenanceApiError &&
              reason.status === 401
            ) {
              tokenRef.current = null;
              setReadModel(null);
              setSessionPhase("idle");
              setSessionMode("readonly");
              setSessionError(`${detail}；内存中的认证会话已清除`);
            } else if (
              reason instanceof MapMaintenanceApiError &&
              (reason.status === 404 ||
                reason.status === 409 ||
                reason.status === 412)
            ) {
              // Window conflicts and expectedActive CAS rejection mean the
              // advisory read model is stale. Reload all four read resources.
              void refresh();
            }
          }
        } else {
          // A network/timeout/5xx or malformed success can follow a committed
          // write. Keep these exact bytes and the exact key for safe replay.
          setCommandPhase("uncertain");
          setCommandError(
            `${detail}；结果未知，只能使用同一 Idempotency-Key 与原始 payload 重放`
          );
        }
        return false;
      } finally {
        request.clear();
      }
    },
    [refresh]
  );

  const openWindow = useCallback(
    async (reason: string, changeReference: string) => {
      const snapshot = readModelRef.current?.snapshot;
      if (!snapshot) {
        setCommandPhase("failed");
        setCommandError("缺少已认证的严格快照");
        return false;
      }
      if (snapshot.window) {
        setCommandPhase("failed");
        setCommandError("严格快照中已有 OPEN 维护窗口，请刷新并使用关闭流程");
        return false;
      }
      if (pendingAttemptRef.current) {
        setCommandError("已有结果未知的命令；请先按原 payload 重放");
        return false;
      }
      try {
        const attempt: PendingMapMaintenanceAttempt = {
          operation: "open",
          windowId: null,
          idempotencyKey: createMapMaintenanceIdempotencyKey("open"),
          rawBody: serializeOpenMapMaintenanceWindow({
            reason,
            changeReference
          }),
          label: `PAUSE ${snapshot.siteCode}`,
          principal: snapshot.principal,
          siteCode: snapshot.siteCode
        };
        return await executeAttempt(attempt);
      } catch (reason_) {
        setCommandPhase("failed");
        setCommandError(mapMaintenanceErrorMessage(reason_));
        return false;
      }
    },
    [executeAttempt]
  );

  const closeWindow = useCallback(
    async (reason: string, verificationReference: string) => {
      const snapshot = readModelRef.current?.snapshot;
      const window = snapshot?.window;
      if (!snapshot || !window || window.status !== "OPEN") {
        setCommandPhase("failed");
        setCommandError("严格快照中没有可关闭的 OPEN 维护窗口");
        return false;
      }
      if (
        !runtimeVerificationAllowsClose(snapshot.runtimeVerification)
      ) {
        setCommandPhase("failed");
        setCommandError(
          snapshot.runtimeVerification.status === "EXPIRED"
            ? "当前 runtime verification 已过期；必须先重新执行服务端 LIVE_PROBE，不能恢复准入"
            : "当前 activation generation 尚未完成受控重载验证，不能恢复准入"
        );
        return false;
      }
      if (pendingAttemptRef.current) {
        setCommandError("已有结果未知的命令；请先按原 payload 重放");
        return false;
      }
      try {
        const attempt: PendingMapMaintenanceAttempt = {
          operation: "close",
          windowId: window.windowId,
          idempotencyKey: createMapMaintenanceIdempotencyKey("close"),
          rawBody: serializeCloseMapMaintenanceWindow({
            reason,
            verificationReference,
            expectedActive: activeIdentityFence(snapshot.active),
            runtimeVerificationId:
              snapshot.runtimeVerification.verificationId
          }),
          label: `RESUME ${snapshot.siteCode} ${window.windowId}`,
          principal: snapshot.principal,
          siteCode: snapshot.siteCode
        };
        return await executeAttempt(attempt);
      } catch (reason_) {
        setCommandPhase("failed");
        setCommandError(mapMaintenanceErrorMessage(reason_));
        return false;
      }
    },
    [executeAttempt]
  );

  const verifyRuntime = useCallback(
    async (adapterEvidenceReference: string, reason: string) => {
      const snapshot = readModelRef.current?.snapshot;
      const window = snapshot?.window;
      const active = snapshot?.active;
      const runtimeVerification = snapshot?.runtimeVerification;
      const activationCommandId = runtimeVerification?.activationCommandId;
      if (!snapshot || !window || window.status !== "OPEN" || !active) {
        setCommandPhase("failed");
        setCommandError(
          "严格快照中没有可验证的 OPEN 维护窗口和 ACTIVE identity"
        );
        return false;
      }
      if (
        !runtimeVerification ||
        !runtimeVerificationNeedsProbe(runtimeVerification) ||
        !activationCommandId
      ) {
        setCommandPhase("failed");
        setCommandError("当前严格快照没有待验证的 activation command");
        return false;
      }
      if (pendingAttemptRef.current) {
        setCommandError("已有结果未知的命令；请先按原 payload 重放");
        return false;
      }

      try {
        const expectedActive = activeIdentityFence(active);
        if (!expectedActive) {
          throw new Error("runtime verification 缺少 expectedActive fence");
        }
        const expectation: MapRuntimeVerificationExpectation = {
          activationCommandId,
          expectedActive,
          adapterEvidenceReference,
          reason,
          siteCode: snapshot.siteCode,
          windowId: window.windowId,
          verifiedBy: snapshot.principal,
          expectedMapVersion: active.mapVersion,
          expectedCompilerVersion: active.compilerVersion
        };
        const attempt: PendingRuntimeVerificationAttempt = {
          operation: "verify",
          windowId: window.windowId,
          idempotencyKey: createMapMaintenanceIdempotencyKey("verify"),
          rawBody: serializeMapRuntimeVerification(expectation),
          label: `VERIFY ${snapshot.siteCode} ${active.activationGeneration}`,
          principal: snapshot.principal,
          siteCode: snapshot.siteCode,
          expectation
        };
        return await executeAttempt(attempt);
      } catch (reason_) {
        setCommandPhase("failed");
        setCommandError(mapMaintenanceErrorMessage(reason_));
        return false;
      }
    },
    [executeAttempt]
  );

  const executeActivation = useCallback(
    async (
      operation: MapActivationOperation,
      reason: string,
      approvalReference: string
    ) => {
      const snapshot = readModelRef.current?.snapshot;
      const window = snapshot?.window;
      const readiness =
        operation === "ACTIVATE"
          ? snapshot?.actions.activate
          : snapshot?.actions.rollback;
      if (!snapshot || !window || window.status !== "OPEN") {
        setCommandPhase("failed");
        setCommandError("严格快照中没有可执行地图切换的 OPEN 维护窗口");
        return false;
      }
      if (
        !readiness ||
        !readiness.eligible ||
        !readiness.artifactReady ||
        !readiness.target
      ) {
        setCommandPhase("failed");
        setCommandError(`${operation} readiness 已变化或当前被阻断，请刷新后复核`);
        return false;
      }
      if (pendingAttemptRef.current) {
        setCommandError("已有结果未知的命令；请先按原 payload 重放");
        return false;
      }

      try {
        const target = catalogIdentityFence(readiness.target);
        const expectedActive = activeIdentityFence(snapshot.active);
        const expectedPublished = snapshot.currentPublished
          ? catalogIdentityFence(snapshot.currentPublished)
          : null;
        const expectation: MapActivationExecutionExpectation = {
          operation,
          target,
          expectedActive,
          expectedPublished,
          approvalReference,
          reason,
          siteCode: snapshot.siteCode,
          windowId: window.windowId,
          executedBy: snapshot.principal
        };
        const commandName = operation === "ACTIVATE" ? "activate" : "rollback";
        const attempt: PendingActivationAttempt = {
          operation: commandName,
          windowId: window.windowId,
          idempotencyKey: createMapMaintenanceIdempotencyKey(commandName),
          rawBody: serializeMapActivationExecution(expectation),
          label: `${operation} ${snapshot.siteCode} ${readiness.target.mapVersion}`,
          principal: snapshot.principal,
          siteCode: snapshot.siteCode,
          expectation
        };
        return await executeAttempt(attempt);
      } catch (reason_) {
        setCommandPhase("failed");
        setCommandError(mapMaintenanceErrorMessage(reason_));
        return false;
      }
    },
    [executeAttempt]
  );

  const retryPending = useCallback(async () => {
    const attempt = pendingAttemptRef.current;
    if (!attempt || commandRef.current) return false;
    // Re-read the authenticated principal and configured Site immediately
    // before a replay. A service restart may have changed either mapping.
    if (!(await refresh()) || pendingAttemptRef.current !== attempt) return false;
    return executeAttempt(attempt);
  }, [executeAttempt, refresh]);

  const dismissCommandResult = useCallback(() => {
    if (commandRef.current || pendingAttemptRef.current) return;
    setCommandPhase("idle");
    setCommandError(null);
    setReceipt(null);
  }, []);

  const abandonPendingAttempt = useCallback(() => {
    if (commandRef.current || !pendingAttemptRef.current) return false;
    pendingAttemptRef.current = null;
    setPendingAttempt(null);
    setCommandPhase("idle");
    setCommandError(null);
    setReceipt(null);
    return true;
  }, []);

  useEffect(
    () => () => {
      readRequestRef.current?.controller.abort();
      readRequestRef.current?.clear();
      commandRef.current?.controller.abort();
      readGenerationRef.current += 1;
      commandGenerationRef.current += 1;
      tokenRef.current = null;
    },
    []
  );

  return {
    sessionPhase,
    sessionMode,
    sessionError,
    readModel,
    refreshing,
    refreshError,
    commandPhase,
    commandError,
    pendingAttempt,
    receipt,
    authenticate,
    clearSession,
    refresh,
    openWindow,
    closeWindow,
    executeActivation,
    verifyRuntime,
    retryPending,
    abandonPendingAttempt,
    dismissCommandResult
  };
}

export type MapMaintenanceController = ReturnType<typeof useMapMaintenance>;

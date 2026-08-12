import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import {
  isCurrentPublishReview,
  loadMapCandidateReview,
  MapCandidateReviewApiError,
  publishMapCandidate,
  type CompiledMapCandidateIdentity,
  type MapCandidatePublishReceipt,
  type MapCandidateReview
} from "./mapCandidateReview";

export type MapCandidateReviewPhase = "idle" | "loading" | "ready" | "failed";
export type MapCandidatePublishPhase =
  | "idle"
  | "publishing"
  | "published"
  | "failed"
  | "uncertain";

interface ReviewSnapshot {
  key: string;
  review: MapCandidateReview;
}

interface PublishAttempt {
  controller: AbortController;
  coreKey: string;
  key: string;
  label: string;
}

function message(reason: unknown): string {
  return reason instanceof Error ? reason.message : "候选地图请求失败";
}

function publishFailureMessage(reason: unknown): string {
  if (reason instanceof MapCandidateReviewApiError) {
    return `${reason.code}: ${reason.message} (${reason.requestId})`;
  }
  return message(reason);
}

export function isDefinitivePublishRejection(reason: unknown): boolean {
  return (
    reason instanceof MapCandidateReviewApiError &&
    reason.status >= 400 &&
    reason.status < 500 &&
    reason.status !== 408 &&
    reason.status !== 425
  );
}

export function candidateKey(
  candidate: CompiledMapCandidateIdentity | null
): string {
  if (!candidate) return "";
  return JSON.stringify([
    candidate.mapVersionId,
    candidate.siteCode,
    candidate.mapVersion,
    candidate.mapName,
    candidate.status,
    candidate.sourceSha256,
    candidate.compilerVersion,
    candidate.manifestSha256
  ]);
}

export function candidateCoreKey(
  candidate: CompiledMapCandidateIdentity | null
): string {
  if (!candidate) return "";
  return JSON.stringify([
    candidate.mapVersionId,
    candidate.siteCode,
    candidate.mapVersion,
    candidate.mapName,
    candidate.sourceSha256,
    candidate.compilerVersion,
    candidate.manifestSha256
  ]);
}

export function useMapCandidateReview(
  candidate: CompiledMapCandidateIdentity | null,
  onCatalogRefresh: () => void
) {
  const [reviewPhase, setReviewPhase] =
    useState<MapCandidateReviewPhase>("idle");
  const [reviewKey, setReviewKey] = useState("");
  const [reviewSnapshot, setReviewSnapshot] =
    useState<ReviewSnapshot | null>(null);
  const [reviewError, setReviewError] = useState<string | null>(null);
  const [publishPhase, setPublishPhase] =
    useState<MapCandidatePublishPhase>("idle");
  const [publishReceipt, setPublishReceipt] =
    useState<MapCandidatePublishReceipt | null>(null);
  const [publishError, setPublishError] = useState<string | null>(null);

  const reviewController = useRef<AbortController | null>(null);
  const publishAttempt = useRef<PublishAttempt | null>(null);
  const reviewRequestGeneration = useRef(0);
  const publishRequestGeneration = useRef(0);
  const uncertainCoreKey = useRef<string | null>(null);
  const refreshRef = useRef(onCatalogRefresh);
  const candidateRef = useRef(candidate);
  const reviewSnapshotRef = useRef(reviewSnapshot);
  const publishPhaseRef = useRef(publishPhase);

  refreshRef.current = onCatalogRefresh;
  candidateRef.current = candidate;
  reviewSnapshotRef.current = reviewSnapshot;
  publishPhaseRef.current = publishPhase;

  const key = candidateKey(candidate);
  const coreKey = candidateCoreKey(candidate);
  const previousCoreKey = useRef(coreKey);

  const load = useCallback(async () => {
    const selected = candidateRef.current;
    const selectedKey = candidateKey(selected);
    const selectedCoreKey = candidateCoreKey(selected);
    if (!selected) {
      reviewController.current?.abort();
      reviewRequestGeneration.current += 1;
      setReviewKey("");
      setReviewPhase("idle");
      setReviewSnapshot(null);
      setReviewError(null);
      return;
    }

    reviewController.current?.abort();
    const controller = new AbortController();
    reviewController.current = controller;
    const generation = ++reviewRequestGeneration.current;
    setReviewKey(selectedKey);
    setReviewPhase("loading");
    setReviewSnapshot(null);
    setReviewError(null);

    try {
      const loaded = await loadMapCandidateReview(selected, controller.signal);
      if (
        controller.signal.aborted ||
        generation !== reviewRequestGeneration.current ||
        candidateKey(candidateRef.current) !== selectedKey
      ) {
        return;
      }
      setReviewSnapshot({ key: selectedKey, review: loaded });
      setReviewPhase("ready");

      if (
        (publishPhaseRef.current === "failed" ||
          publishPhaseRef.current === "uncertain") &&
        uncertainCoreKey.current !== null &&
        uncertainCoreKey.current === selectedCoreKey
      ) {
        // A fresh strict review resolves a response-loss ambiguity from the
        // catalog. PUBLISHED is terminal; VALIDATED is safe to confirm again.
        setPublishPhase(
          loaded.impact.candidate.status === "PUBLISHED" ? "published" : "idle"
        );
        setPublishError(null);
        uncertainCoreKey.current = null;
      } else if (publishPhaseRef.current === "failed") {
        setPublishPhase("idle");
        setPublishError(null);
      }
    } catch (reason) {
      const stale =
        controller.signal.aborted ||
        generation !== reviewRequestGeneration.current ||
        candidateKey(candidateRef.current) !== selectedKey;
      // Promise.all rejects on the first failed review request. Abort its
      // sibling immediately so a failed preview cannot leave impact running.
      controller.abort();
      if (stale) return;
      setReviewSnapshot(null);
      setReviewPhase("failed");
      setReviewError(message(reason));
    } finally {
      if (reviewController.current === controller) {
        reviewController.current = null;
      }
    }
  }, []);

  useEffect(() => {
    const priorCoreKey = previousCoreKey.current;
    previousCoreKey.current = coreKey;
    const activeAttempt = publishAttempt.current;

    if (activeAttempt && activeAttempt.key !== key) {
      activeAttempt.controller.abort();
      publishRequestGeneration.current += 1;
      publishAttempt.current = null;
      uncertainCoreKey.current = activeAttempt.coreKey;
      setPublishPhase("uncertain");
      setPublishReceipt(null);
      setPublishError(
        `${activeAttempt.label} 的 Publish 已发出，但 catalog identity 在回执前变化；` +
          "结果未知，请先刷新并核对原 candidate。"
      );
      refreshRef.current();
    } else if (
      priorCoreKey !== coreKey &&
      uncertainCoreKey.current === null
    ) {
      uncertainCoreKey.current = null;
      setPublishPhase("idle");
      setPublishReceipt(null);
      setPublishError(null);
    }

    if (!candidateRef.current) {
      reviewController.current?.abort();
      reviewRequestGeneration.current += 1;
      setReviewKey("");
      setReviewPhase("idle");
      setReviewSnapshot(null);
      setReviewError(null);
      return;
    }

    void load();
    return () => {
      reviewController.current?.abort();
      reviewRequestGeneration.current += 1;
    };
  }, [coreKey, key, load]);

  useEffect(
    () => () => {
      reviewController.current?.abort();
      publishAttempt.current?.controller.abort();
      reviewRequestGeneration.current += 1;
      publishRequestGeneration.current += 1;
    },
    []
  );

  const publish = useCallback(async () => {
    const selected = candidateRef.current;
    const snapshot = reviewSnapshotRef.current;
    const selectedKey = candidateKey(selected);
    const selectedCoreKey = candidateCoreKey(selected);
    if (publishAttempt.current) return;
    if (
      !selected ||
      !snapshot ||
      snapshot.key !== selectedKey ||
      !isCurrentPublishReview(snapshot.review, selected) ||
      publishPhaseRef.current !== "idle"
    ) {
      setPublishPhase("failed");
      setPublishError("Catalog candidate 或 impact 已变化，请重新评估后再 Publish");
      return;
    }

    const controller = new AbortController();
    const generation = ++publishRequestGeneration.current;
    const attempt: PublishAttempt = {
      controller,
      coreKey: selectedCoreKey,
      key: selectedKey,
      label: `${selected.siteCode} / ${selected.mapVersion}`
    };
    publishAttempt.current = attempt;
    uncertainCoreKey.current = null;
    reviewController.current?.abort();
    reviewRequestGeneration.current += 1;
    setReviewKey(selectedKey);
    setReviewSnapshot(null);
    setReviewPhase("idle");
    setReviewError(null);
    setPublishPhase("publishing");
    setPublishReceipt(null);
    setPublishError(null);

    try {
      const receipt = await publishMapCandidate(snapshot.review, controller.signal);
      if (
        controller.signal.aborted ||
        generation !== publishRequestGeneration.current
      ) {
        return;
      }
      if (candidateKey(candidateRef.current) !== selectedKey) {
        uncertainCoreKey.current = selectedCoreKey;
        setPublishPhase("uncertain");
        setPublishError(
          `${attempt.label} 的 Publish 回执到达时 catalog identity 已变化；` +
            "已忽略该回执，请刷新 catalog 核对。"
        );
        refreshRef.current();
        return;
      }
      setPublishReceipt(receipt);
      setPublishPhase("published");
      refreshRef.current();
    } catch (reason) {
      if (generation !== publishRequestGeneration.current) return;
      if (controller.signal.aborted) {
        uncertainCoreKey.current = selectedCoreKey;
        setPublishPhase("uncertain");
        setPublishError(
          `${attempt.label} 的 Publish 已中止等待，但服务端结果未知；请刷新 catalog 核对。`
        );
        refreshRef.current();
        return;
      }
      setReviewSnapshot(null);
      setReviewPhase("idle");
      if (isDefinitivePublishRejection(reason)) {
        // Contractual 4xx responses reject before mutation. A timeout, 5xx,
        // transport loss, or invalid 2xx receipt can occur after commit.
        uncertainCoreKey.current = null;
        setPublishPhase("failed");
      } else {
        uncertainCoreKey.current = selectedCoreKey;
        setPublishPhase("uncertain");
      }
      setPublishError(publishFailureMessage(reason));
      refreshRef.current();
    } finally {
      if (publishAttempt.current === attempt) {
        publishAttempt.current = null;
      }
    }
  }, []);

  const currentReview =
    reviewKey === key && reviewSnapshot?.key === key
      ? reviewSnapshot.review
      : null;
  const currentReviewPhase = reviewKey === key ? reviewPhase : "idle";
  const publishAllowed =
    currentReviewPhase === "ready" &&
    publishPhase === "idle" &&
    isCurrentPublishReview(currentReview, candidate);

  return useMemo(
    () => ({
      reviewPhase: currentReviewPhase,
      review: currentReview,
      reviewError,
      publishPhase,
      publishReceipt,
      publishError,
      publishAllowed,
      reload: load,
      publish
    }),
    [
      currentReview,
      currentReviewPhase,
      load,
      publish,
      publishAllowed,
      publishError,
      publishPhase,
      publishReceipt,
      reviewError
    ]
  );
}

import { AlertTriangle, CheckCircle2, RefreshCw, XCircle } from "lucide-react";
import type { MapDraftState } from "../map/draftTypes";

export function MapDraftIssues({
  state,
  onIssueSelect
}: {
  state: MapDraftState;
  onIssueSelect?: (path: string) => void;
}) {
  if (state.phase === "validating") {
    return (
      <section
        className="draft-validation draft-validation--idle"
        aria-busy="true"
        aria-live="polite"
      >
        <RefreshCw className="spin" size={18} />
        <div>
          <strong>正在校验当前 revision</strong>
          <p>等待服务端 Compiler 返回权威结果…</p>
        </div>
      </section>
    );
  }

  if (state.phase === "failed" && state.requestError) {
    return (
      <section className="draft-validation draft-validation--error" role="alert">
        <XCircle size={18} />
        <div><strong>校验请求失败</strong><p>{state.requestError}</p></div>
      </section>
    );
  }

  if (!state.validation) {
    return (
      <section className="draft-validation draft-validation--idle" aria-live="polite">
        <div>
          <strong>尚未校验当前 revision</strong>
          <p>服务端 Compiler 是唯一权威；编辑会立即废止旧结果与预览。</p>
        </div>
      </section>
    );
  }

  const errorCount = state.validation.issues.filter(
    (issue) => issue.severity === "ERROR"
  ).length;
  const warningCount = state.validation.issues.length - errorCount;

  return (
    <section
      className={`draft-validation ${
        state.validation.valid
          ? "draft-validation--valid"
          : "draft-validation--invalid"
      }`}
      aria-live="polite"
    >
      <header className="draft-validation__header">
        {state.validation.valid ? <CheckCircle2 size={18} /> : <AlertTriangle size={18} />}
        <div>
          <strong>{state.validation.valid ? "当前 revision 有效" : "当前 revision 无效"}</strong>
          <p>{errorCount} errors · {warningCount} warnings</p>
        </div>
      </header>
      {state.validation.issues.length > 0 && (
        <ol className="draft-issue-list">
          {state.validation.issues.map((issue, index) => (
            <li
              className={`draft-issue draft-issue--${issue.severity.toLowerCase()}`}
              key={`${issue.severity}:${issue.code}:${issue.path}:${index}`}
            >
              {onIssueSelect ? (
                <button
                  className="draft-issue__target"
                  onClick={() => onIssueSelect(issue.path || "/")}
                  title="在结构化编辑器中定位对象"
                >
                  <div>
                    <strong>{issue.severity} · {issue.code}</strong>
                    <code>{issue.path || "/"}</code>
                  </div>
                  <p>{issue.message}</p>
                </button>
              ) : (
                <>
                  <div>
                    <strong>{issue.severity} · {issue.code}</strong>
                    <code>{issue.path || "/"}</code>
                  </div>
                  <p>{issue.message}</p>
                </>
              )}
            </li>
          ))}
        </ol>
      )}
    </section>
  );
}

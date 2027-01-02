// Why fw finds a problem and the smallest change that fixes it, as fw explain tells of its code: folded under the
// problem. Nothing for a problem without such a code.
import type { Problem } from "../shared/protocol";

export function ProblemWhy({ problem }: { problem: Problem }) {
  if (!problem.cause) return null;
  return (
    // The row goes to what the problem is about; reading why does not
    <details className="problem-why" data-problem-why={problem.code} onClick={(e) => e.stopPropagation()}>
      <summary>Why, and how to fix it</summary>
      <div>{problem.cause}</div>
      {problem.suggestion && <pre>{problem.suggestion}</pre>}
    </details>
  );
}

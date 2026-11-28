// The graph page's one connection to the extension host (§4.9), and the page's CSP reports
import type { FromWebview } from "../../shared/protocol";

declare function acquireVsCodeApi(): { postMessage(message: FromWebview): void };
export const host = acquireVsCodeApi();

document.addEventListener("securitypolicyviolation", (e) =>
  host.postMessage({ type: "csp", directive: e.effectiveDirective, blocked: e.blockedURI }));

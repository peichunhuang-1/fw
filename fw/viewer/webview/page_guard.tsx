// What the page shows when drawing it fails (the editor's pages have the same: fw/editor/webview/page_guard.tsx).
// Without it React takes the whole page away and leaves the tab black, with nothing said there or in a log.
import type { ErrorInfo, ReactNode } from "react";
import { Component } from "react";
import type { FromPage } from "../src/protocol";

type Tell = (e: Extract<FromPage, { op: "pageError" }>) => void;

const STACK_LINES = 12; // enough to find the component; a minified stack goes on for hundreds
const lines = (s: string | null | undefined) =>
  (s ?? "")
    .split("\n")
    .map((l) => l.trim())
    .filter(Boolean)
    .slice(0, STACK_LINES)
    .join("\n");

// Errors outside drawing (a handler, a promise) leave the page as it is: they are only told, each once, since a
// handler that fails while playing fails again with every message
export function tellPageErrors(tell: Tell) {
  const told = new Set<string>();
  const once = (message: string, stack: string | undefined) => {
    if (told.has(message)) return;
    told.add(message);
    tell({ op: "pageError", message, stack: lines(stack) });
  };
  window.addEventListener("error", (e) => {
    // The browser's own notice of a layout that took one more round: no error of the page
    if (!e.message.startsWith("ResizeObserver loop")) once(e.message, (e.error as Error | undefined)?.stack);
  });
  window.addEventListener("unhandledrejection", (e) => once(String(e.reason), (e.reason as Error | undefined)?.stack));
}

export class PageGuard extends Component<{ tell: Tell; children: ReactNode }, { error: Error | null }> {
  state: { error: Error | null } = { error: null };

  static getDerivedStateFromError(error: unknown) {
    return { error: error instanceof Error ? error : new Error(String(error)) };
  }

  componentDidCatch(error: unknown, info: ErrorInfo) {
    const e = error instanceof Error ? error : new Error(String(error));
    this.props.tell({
      op: "pageError",
      message: `drawing failed: ${e.message}`,
      stack: `${lines(e.stack)}\n${lines(info.componentStack)}`,
    });
  }

  render() {
    if (!this.state.error) return this.props.children;
    return (
      <div className="app">
        <div className="warn-banner">
          <span>
            This page could not be drawn: {this.state.error.message}. The recording is not changed. The details are in
            Output, "fw viewer".
          </span>
          <button id="page-retry" onClick={() => this.setState({ error: null })}>
            Draw again
          </button>
        </div>
      </div>
    );
  }
}

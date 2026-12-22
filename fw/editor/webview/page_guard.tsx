// What a page shows when drawing it fails. Without it React takes the whole page away and leaves the tab black, with
// nothing said there or in the extension's log.
import type { ErrorInfo, ReactNode } from "react";
import { Component } from "react";

export type PageError = { type: "pageError"; message: string; stack: string };

const STACK_LINES = 12; // enough to find the component; a minified stack goes on for hundreds
const lines = (s: string | null | undefined) =>
  (s ?? "")
    .split("\n")
    .map((l) => l.trim())
    .filter(Boolean)
    .slice(0, STACK_LINES)
    .join("\n");

// Errors outside drawing (a handler, a promise) leave the page as it is: they are only told
export function tellPageErrors(tell: (e: PageError) => void) {
  window.addEventListener("error", (e) => {
    // The browser's own notice of a layout that took one more round: no error of the page
    if (e.message.startsWith("ResizeObserver loop")) return;
    tell({ type: "pageError", message: e.message, stack: lines((e.error as Error | undefined)?.stack) });
  });
  window.addEventListener("unhandledrejection", (e) =>
    tell({ type: "pageError", message: String(e.reason), stack: lines((e.reason as Error | undefined)?.stack) }),
  );
}

export class PageGuard extends Component<
  { tell: (e: PageError) => void; children: ReactNode },
  { error: Error | null }
> {
  state: { error: Error | null } = { error: null };

  static getDerivedStateFromError(error: unknown) {
    return { error: error instanceof Error ? error : new Error(String(error)) };
  }

  componentDidCatch(error: unknown, info: ErrorInfo) {
    const e = error instanceof Error ? error : new Error(String(error));
    this.props.tell({
      type: "pageError",
      message: `drawing failed: ${e.message}`,
      stack: `${lines(e.stack)}\n${lines(info.componentStack)}`,
    });
  }

  render() {
    if (!this.state.error) return this.props.children;
    return (
      <div className="page">
        <div className="banner banner-error" id="page-error">
          <span>
            This page could not be drawn: {this.state.error.message}. The file is not changed. The details are in
            Output, "fw".
          </span>
          <button className="tool" id="page-retry" onClick={() => this.setState({ error: null })}>
            Draw again
          </button>
        </div>
      </div>
    );
  }
}

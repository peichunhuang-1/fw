// What a page shows when drawing it fails. Without it React takes the whole page away and leaves the tab black, with
// nothing said there or in a log.
import type { ErrorInfo, ReactNode } from "react";
import { Component } from "react";

export type TellError = (message: string, stack: string) => void; // the extension: it writes the log

const STACK_LINES = 12; // enough to find the component; a minified stack goes on for hundreds
const lines = (s: string | null | undefined) =>
  (s ?? "")
    .split("\n")
    .map((l) => l.trim())
    .filter(Boolean)
    .slice(0, STACK_LINES)
    .join("\n");

// Errors outside drawing (a handler, a promise) leave the page as it is: they are only told, each once, since a
// handler that fails on every message would fill the log
export function tellPageErrors(tell: TellError) {
  const told = new Set<string>();
  const once = (message: string, stack: string | undefined) => {
    if (told.has(message)) return;
    told.add(message);
    tell(message, lines(stack));
  };
  window.addEventListener("error", (e) => {
    // The browser's own notice of a layout that took one more round: no error of the page
    if (!e.message.startsWith("ResizeObserver loop")) once(e.message, (e.error as Error | undefined)?.stack);
  });
  window.addEventListener("unhandledrejection", (e) => once(String(e.reason), (e.reason as Error | undefined)?.stack));
}

interface Props {
  tell: TellError;
  safe: string; // what the failure did not touch: "The file is not changed"
  log: string; // the output channel tell writes to
  children: ReactNode;
}

export class PageGuard extends Component<Props, { error: Error | null }> {
  override state: { error: Error | null } = { error: null };

  static getDerivedStateFromError(error: unknown) {
    return { error: error instanceof Error ? error : new Error(String(error)) };
  }

  override componentDidCatch(error: unknown, info: ErrorInfo) {
    const e = error instanceof Error ? error : new Error(String(error));
    this.props.tell(`drawing failed: ${e.message}`, `${lines(e.stack)}\n${lines(info.componentStack)}`);
  }

  override render() {
    if (!this.state.error) return this.props.children;
    return (
      <div id="page-error" role="alert">
        <span>
          This page could not be drawn: {this.state.error.message}. {this.props.safe}. The details are in Output, "
          {this.props.log}".
        </span>
        <button type="button" id="page-retry" onClick={() => this.setState({ error: null })}>
          Draw again
        </button>
      </div>
    );
  }
}

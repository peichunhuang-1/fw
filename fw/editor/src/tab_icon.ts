// The icon of a canvas's tab, drawn as the pages draw theirs. VS Code gives a file's tab the icon of its kind, and that
// of YAML, a "!", reads as an error.
import * as vscode from "vscode";
import type { IconName } from "../../shared/ui_icons";
import { ICON_SHAPES } from "../../shared/ui_icons";

export function tabIcon(name: IconName): { light: vscode.Uri; dark: vscode.Uri } {
  const shapes = ICON_SHAPES[name].map(({ tag, ...attributes }) => {
    const written = Object.entries(attributes).map(([k, v]) => ` ${k}="${v}"`);
    return `<${tag}${written.join("")}/>`;
  });
  const drawn = (colour: string) => {
    const svg =
      `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" color="${colour}" fill="none" ` +
      `stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round">${shapes.join("")}</svg>`;
    return vscode.Uri.parse(`data:image/svg+xml;base64,${Buffer.from(svg).toString("base64")}`);
  };
  return { light: drawn("#424242"), dark: drawn("#c5c5c5") };
}

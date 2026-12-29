// Text helpers the editor and the viewer share; nothing here needs Node, so the webviews use it too

// What is before the first sep in s, or all of s when there is none: s.split(sep)[0], typed as the string it is
export function beforeFirst(s: string, sep: string): string {
  const at = s.indexOf(sep);
  return at < 0 ? s : s.slice(0, at);
}

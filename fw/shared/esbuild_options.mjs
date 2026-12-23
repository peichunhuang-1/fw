// What the builds of the three extensions share (their esbuild.mjs)

// Code that Node runs: the extension host's, and the tests'
export const node = (target, external = []) => ({
  bundle: true,
  platform: "node",
  format: "cjs",
  target,
  external: ["vscode", ...external],
  sourcemap: true,
});

// A page in a webview; the CSS it imports lands next to it, under the same name
export const page = (entry, outfile) => ({
  bundle: true,
  platform: "browser",
  format: "iife",
  target: "es2022",
  jsx: "automatic",
  nodePaths: ["node_modules"], // what ../shared imports is the extension's
  minify: true,
  metafile: true,
  define: { "process.env.NODE_ENV": '"production"' },
  entryPoints: [entry],
  outfile,
});

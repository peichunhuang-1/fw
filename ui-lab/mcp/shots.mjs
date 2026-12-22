// The pictures of a run, for the people who review it (the MCP server keeps one per trace line, see server.mjs).
//
//   node shots.mjs pick <findings.md>   copy the pictures the findings file shows into its folder, next to it:
//                                       findings/03-x.md links ![..](03-x/0053-drag.jpg), and
//                                       0053-drag.jpg comes from the shots folder of the trace its header names
//   node shots.mjs sheet [trace.jsonl]  write index.html in the run's shots folder: every line of the trace with its
//                                       picture, the marks between them (default: the newest trace)
import fs from "node:fs";
import os from "node:os";
import path from "node:path";

const OUT = path.join(process.env.LAB_DIR ?? path.join(os.homedir(), "fw-ui-lab"), "out");
const shotsOf = (trace) => trace.replace(/trace-([^/]+)\.jsonl$/, "shots-$1");
const die = (m) => {
  console.error(m);
  process.exit(1);
};

function pick(findings) {
  if (!findings || !fs.existsSync(findings)) die("usage: node shots.mjs pick <findings.md>");
  const text = fs.readFileSync(findings, "utf8");
  const trace = text.match(/^Trace:\s*(\S+\.jsonl)/m)?.[1]?.replace(/^~/, os.homedir());
  if (!trace) die(`${findings}: no "Trace: <...trace-*.jsonl>" line in the header`);
  const from = shotsOf(trace);
  const stem = path.basename(findings, ".md");
  const dir = path.join(path.dirname(findings), stem);
  const wanted = [...text.matchAll(/!\[[^\]]*\]\(([^)\s]+)\)/g)].map((m) => m[1]);
  let copied = 0,
    missing = 0;
  for (const link of wanted) {
    if (!link.startsWith(stem + "/")) {
      console.error(`! ${link}: a picture of this file links ${stem}/<name>`);
      missing++;
      continue;
    }
    const name = link.slice(stem.length + 1);
    const to = path.join(dir, name);
    // Always copied: a re-run rewrites the same findings file, and 0053-drag.jpg of the last run is another picture
    const src = path.join(from, name);
    if (!fs.existsSync(src)) {
      console.error(`! ${link}: not in ${from}`);
      missing++;
      continue;
    }
    fs.mkdirSync(dir, { recursive: true });
    fs.copyFileSync(src, to);
    copied++;
  }
  // Pictures no longer linked go: the folder holds what the file shows, nothing more
  const linked = new Set(wanted.map((l) => l.slice(stem.length + 1)));
  let removed = 0;
  if (fs.existsSync(dir))
    for (const f of fs.readdirSync(dir))
      if (!linked.has(f)) {
        fs.rmSync(path.join(dir, f));
        removed++;
      }
  const size = fs.existsSync(dir)
    ? fs.readdirSync(dir).reduce((s, f) => s + fs.statSync(path.join(dir, f)).size, 0)
    : 0;
  console.log(
    `${wanted.length} linked, ${copied} copied, ${removed} removed, ${missing} missing; ${dir} ${Math.round(size / 1024)} KB`,
  );
  if (missing) process.exit(1);
}

const esc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" })[c]);

function sheet(trace) {
  if (!trace) {
    const all = fs.existsSync(OUT)
      ? fs
          .readdirSync(OUT)
          .filter((f) => /^trace-.*\.jsonl$/.test(f))
          .sort()
      : [];
    if (!all.length) die(`no trace in ${OUT}`);
    trace = path.join(OUT, all.at(-1));
  }
  const dir = shotsOf(path.resolve(trace));
  const lines = fs
    .readFileSync(trace, "utf8")
    .split("\n")
    .filter(Boolean)
    .map((l) => JSON.parse(l));
  const rows = lines.map((e, i) => {
    const n = i + 1;
    const { shot: _shot, ...args } = e.args ?? {};
    const what = e.tool === "mark" ? `<b>${esc(e.args.note)}</b>` : esc(JSON.stringify(args));
    const extra = [
      e.target && `→ ${esc(e.target)}`,
      e.covered && `<span class=bad>covered by ${esc(e.covered)}</span>`,
      e.failed && `<span class=bad>failed: ${esc(e.failed)}</span>`,
      ...(e.errors ?? []).map((x) => `<span class=bad>${esc(x)}</span>`),
    ]
      .filter(Boolean)
      .join("<br>");
    const img =
      e.shot && fs.existsSync(path.join(dir, e.shot))
        ? `<a href="${esc(e.shot)}"><img loading=lazy src="${esc(e.shot)}"></a>`
        : "";
    return (
      `<tr id=L${n} class=${esc(e.tool)}><td><a href=#L${n}>${n}</a><br><small>${esc(e.t.slice(11, 19))}</small></td>` +
      `<td><code>${esc(e.tool)}</code> ${what}${extra ? `<br>${extra}` : ""}</td><td>${img}</td></tr>`
    );
  });
  const html = `<!DOCTYPE html><meta charset=utf-8><title>${esc(path.basename(trace))}</title>
<style>body{font:14px system-ui;margin:1em}table{border-collapse:collapse;width:100%}td{border-top:1px solid #ccc;padding:6px;vertical-align:top}
td:first-child{width:4em}td:last-child{width:50%}img{width:100%;border:1px solid #999}tr.mark{background:#fff6d5}
tr.look td:last-child,tr.look{color:#888}.bad{color:#b00}code{font-weight:bold}</style>
<h1>${esc(path.basename(trace))}</h1><p>${lines.length} lines. Line numbers are those of the trace (the findings cite them).</p>
<table>${rows.join("\n")}</table>`;
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, "index.html"), html);
  console.log(path.join(dir, "index.html"));
}

const [cmd, arg] = process.argv.slice(2);
if (cmd === "pick") pick(arg);
else if (cmd === "sheet") sheet(arg);
else die("usage: node shots.mjs pick <findings.md> | sheet [trace.jsonl]");

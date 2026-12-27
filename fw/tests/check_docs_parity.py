#!/usr/bin/env python3
"""Bilingual documentation parity (fw/docs/ vs fw/docs/en/) and cross-language protocol constant checks.

Checks:
1. Every Markdown page under fw/docs/ (Chinese) has an exact counterpart under fw/docs/en/ (English).
2. Each pair has matching heading hierarchy (outside fenced code blocks) and matching fenced code block counts.
3. Relative Markdown links resolve to existing files (skipping external submodules or repo-root dirs absent in
   isolated container copies).
4. Binary stream framing constants in fw/include/fw/detail/stream_queue.hpp match fw/viewer/src/core/agent_stream.ts
   when viewer sources are present in the checkout.

usage: check_docs_parity.py <fw_source_dir>
"""

import pathlib
import re
import sys

FW_SRC = pathlib.Path(sys.argv[1]).resolve()
DOCS_ROOT = FW_SRC / "docs"
REPO_ROOT = FW_SRC.parent

failures = 0


def check(ok: bool, msg: str) -> None:
    global failures
    if not ok:
        failures += 1
        print(f"FAIL: {msg}")


def doc_stats(text: str):
    in_code = False
    headings = []
    fences = 0
    for line in text.splitlines():
        if line.strip().startswith("```"):
            in_code = not in_code
            fences += 1
        elif not in_code and re.match(r"^#{1,6}\s", line):
            headings.append(len(line.split()[0]))
    return headings, fences // 2


# 1. File parity
en_files = sorted(p.relative_to(DOCS_ROOT / "en") for p in (DOCS_ROOT / "en").rglob("*.md"))
zh_files = sorted(
    p.relative_to(DOCS_ROOT) for p in DOCS_ROOT.rglob("*.md") if p.relative_to(DOCS_ROOT).parts[0] != "en"
)
en_set, zh_set = set(en_files), set(zh_files)
check(
    zh_set == en_set,
    f"zh/en file mismatch: only_zh={sorted(str(p) for p in zh_set - en_set)} "
    f"only_en={sorted(str(p) for p in en_set - zh_set)}",
)

# 2. Structure & relative links
link_re = re.compile(r"\[[^\]]*\]\(([^)#]+)(#[^)]*)?\)")
has_ui_lab = (REPO_ROOT / "ui-lab" / "README.md").exists()
has_diffbot = (FW_SRC / "examples" / "diffbot_fw" / "CMakeLists.txt").exists()
has_orb = (FW_SRC / "examples" / "orb_slam3_fw" / "CMakeLists.txt").exists()

for rel in sorted(zh_set & en_set):
    zp = DOCS_ROOT / rel
    ep = DOCS_ROOT / "en" / rel
    zt = zp.read_text(encoding="utf-8")
    et = ep.read_text(encoding="utf-8")
    zh_h, zh_c = doc_stats(zt)
    en_h, en_c = doc_stats(et)
    check(zh_h == en_h, f"{rel}: heading hierarchy differs (zh={len(zh_h)} vs en={len(en_h)})")
    check(zh_c == en_c, f"{rel}: fenced code block count differs (zh={zh_c} vs en={en_c})")

    for md, text in ((zp, zt), (ep, et)):
        in_code = False
        for lineno, line in enumerate(text.splitlines(), 1):
            if line.strip().startswith("```"):
                in_code = not in_code
                continue
            if in_code:
                continue
            for m in link_re.finditer(line):
                target = m.group(1).strip()
                if not target or target.startswith(("http://", "https://", "mailto:")):
                    continue
                resolved = (md.parent / target).resolve()
                # Skip links into optional submodules / repo-root dirs when not checked out in this tree
                if not has_diffbot and "examples/diffbot_fw" in target:
                    continue
                if not has_orb and "examples/orb_slam3_fw" in target:
                    continue
                if not has_ui_lab and target.endswith("ui-lab/README.md"):
                    # Still verify the relative depth reaches REPO_ROOT / ui-lab, not FW_SRC / ui-lab!
                    expected = (REPO_ROOT / "ui-lab" / "README.md").resolve()
                    check(
                        resolved == expected,
                        f"{md.relative_to(FW_SRC)}:{lineno}: link '{target}' resolves to {resolved}, not {expected}",
                    )
                    continue
                check(
                    resolved.exists(),
                    f"{md.relative_to(FW_SRC)}:{lineno}: broken relative link '{target}' (resolved {resolved})",
                )

# 3. Cross-language binary stream framing parity (when viewer/ is in this checkout)
stream_hpp = FW_SRC / "include" / "fw" / "detail" / "stream_queue.hpp"
agent_stream_ts = FW_SRC / "viewer" / "src" / "core" / "agent_stream.ts"
if stream_hpp.exists() and agent_stream_ts.exists():
    hpp_text = stream_hpp.read_text(encoding="utf-8")
    ts_text = agent_stream_ts.read_text(encoding="utf-8")
    m_cpp_budget = re.search(r"kStreamBudget\s*=\s*([^;]+);", hpp_text)
    m_ts_budget = re.search(r"FRAME_PAYLOAD_LIMIT\s*=\s*([^;]+);", ts_text)
    check(bool(m_cpp_budget and m_ts_budget), "could not locate kStreamBudget / FRAME_PAYLOAD_LIMIT")
    if m_cpp_budget and m_ts_budget:
        cpp_val = eval(m_cpp_budget.group(1), {"__builtins__": {}})
        ts_val = eval(m_ts_budget.group(1), {"__builtins__": {}})
        check(
            cpp_val == ts_val,
            f"stream budget mismatch: C++ kStreamBudget={cpp_val} vs TS FRAME_PAYLOAD_LIMIT={ts_val}",
        )
    m_cpp_head = re.search(r"kStreamHeader\s*=\s*([^;]+);", hpp_text)
    m_ts_head = re.search(r"#head\s*=\s*Buffer\.alloc\((\d+)\)", ts_text)
    check(bool(m_cpp_head and m_ts_head), "could not locate kStreamHeader / #head Buffer.alloc")
    if m_cpp_head and m_ts_head:
        cpp_h = eval(m_cpp_head.group(1), {"__builtins__": {}})
        ts_h = int(m_ts_head.group(1))
        check(cpp_h == ts_h, f"stream header mismatch: C++ kStreamHeader={cpp_h} vs TS #head={ts_h}")

if failures:
    print(f"{failures} failure(s)")
    sys.exit(1)
print(f"ok ({len(zh_set)} bilingual doc pairs checked)")

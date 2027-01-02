#!/usr/bin/env python3
"""fw's commands and their options, in the usage and in commands.md, zh and en.

  check_commands_doc.py <fw> <fw's source folder> [<fw_container>]

What fw reads comes from its source. UNITS names, for each command, the functions that read its arguments; in them,
each comparison of an argument with an option ("--json", "-o") is an option the command reads, and each comparison
of sub with a word ("set") is one of its subcommands. Then, in the usage (fw help <command>, and fw_container's when it
is given) and in the code block of docs/reference/commands.md and docs/en/reference/commands.md:
- each command has its lines, and each of its subcommands is on one of them;
- each option a command reads is on one of its lines, and each option on its lines is one it reads.
In commands.md, --root may be in a note instead: the paragraph with `--root <project>` that names the command.

It fails too when fw help lists a command that UNITS does not have, or when a function that UNITS does not list
compares an argument with an option: a new command, or a new function that reads options, is added to UNITS.
"""

import re
import subprocess
import sys
from pathlib import Path

# command -> the functions that read its arguments (tools/fw/*.cpp, src/rec.cpp)
UNITS = {
    "manifest": ["manifest"],
    "packages": ["packages"],
    "pack": ["read_pack_options"],
    "check": ["check"],
    "explain": ["explain"],
    "launch": ["launch"],
    "sim world": ["sim_world"],
    "new": ["new_project"],
    "docs": ["docs", "docs_generate", "docs_list", "docs_show"],
    "doctor": ["doctor"],
    "completion": ["completion"],
    "help": ["main", "print_command_help"],
    "skill": ["skill"],
    "robots": ["robots", "robots_diff", "robots_sync"],
    "scaffold": ["scaffold", "scaffold_struct", "scaffold_adapter", "scaffold_spec"],
    "spec": ["spec"],
    "types": ["types"],
    "params": ["params", "params_edit"],
    "ps": ["ps"],
    "stop": ["stop"],
    "stats": ["stats"],
    "tap": ["tap"],
    "crashes": ["crashes"],
    "build": ["build"],
    "graph": ["graph"],
    "tree": ["tree"],
    "data": ["data"],
    "bt": ["bt", "bt_trace_command"],
    "rec": ["rec_command"],
}
CONTAINER = "fw_container"  # its own program: tools/fw_container.cpp, read_options()
# Options a program reads that are not written for people: what fw itself passes
INTERNAL = {
    CONTAINER: {
        "--child": "the inner process, started by the outer one",
        "--child-target": "the state the inner process goes back to after a restart",
        "--ros-args": "ROS's own arguments follow: ros2 launch adds them",
    },
}
COMMON = "--root"

# A function's first line, at the left margin: <type> <name>(
SIGNATURE = re.compile(r"^(?:static\s+|inline\s+)?[A-Za-z_][\w:]*(?:<[^;{}()\n]*>)?[ *&]+(\w+)\([^;\n]*$", re.M)
COMPARED = re.compile(r'(?:[=!]=\s*|strcmp\([^,()]*,\s*)"(--?[a-z][a-z0-9-]*)"')
SUBCOMMAND = re.compile(r'\bsub\s*[!=]=\s*"(\w+)"')
OPTION = re.compile(r"(?<![\w-])(--[a-z][a-z0-9-]*|-[a-z])(?![\w-])")

problems = []


def functions(text):
    """name -> its text, from its first line to the next function's"""
    starts = [(m.start(), m.group(1)) for m in SIGNATURE.finditer(text) if m.group(1) not in ("if", "for", "while")]
    out = {}
    for i, (at, name) in enumerate(starts):
        end = starts[i + 1][0] if i + 1 < len(starts) else len(text)
        out[name] = out.get(name, "") + text[at:end]
    return out


def command(unit):
    return unit if unit == CONTAINER else "fw " + unit


def entries(lines):
    """Each command's text: its line ('fw ...', after a 'usage:'), with the indented lines after it. A line that
    starts with '(' is a note, to the next command's line."""
    out, current = [], None
    for line in lines:
        text = line.strip()
        if text.startswith("usage:"):
            text = text[len("usage:") :].strip()
        if text.startswith(("fw ", CONTAINER + " ")) or text in ("fw", CONTAINER):
            current = [text]
            out.append(current)
        elif text.startswith("("):
            current = None
        elif current is not None and text:
            current.append(text)
    return [" ".join(e) for e in out]


def unit_of(entry):
    if entry.split()[0] == CONTAINER:
        return CONTAINER
    words = entry.split()[1:]
    for unit in sorted(UNITS, key=len, reverse=True):
        if words[: len(unit.split())] == unit.split():
            return unit
    return None


def subcommands_in(entry, unit):
    """The words after 'fw <unit>': 'diff | commit | discard' is three"""
    rest = re.sub(r"\s*\|\s*", "|", entry).split()[1 + len(unit.split()) :]
    return set(rest[0].split("|")) if rest else set()


def check(label, lines, units, reads, subcommands, root_noted):
    by_unit = {}
    for e in entries(lines):
        unit = unit_of(e)
        if unit is None:
            problems.append(f"{label}: '{e[:60]}': fw has no such command")
        else:
            by_unit.setdefault(unit, []).append(e)
    for unit in units:
        es = by_unit.get(unit, [])
        if not es:
            problems.append(f"{label}: {command(unit)} is not there")
            continue
        written = set().union(*(set(OPTION.findall(e)) for e in es))
        for o in sorted(reads[unit] - written - set(INTERNAL.get(unit, {}))):
            if not (o == COMMON and root_noted(unit)):
                problems.append(f"{label}: {command(unit)} reads {o}, and its lines do not have it")
        for o in sorted(written - reads[unit]):
            problems.append(f"{label}: {command(unit)} does not read {o}, and its lines have it")
        for s in sorted(subcommands.get(unit, set()) - set().union(*(subcommands_in(e, unit) for e in es))):
            problems.append(f"{label}: {command(unit)} {s} is not there")
    return by_unit


def output_of(code, *cmd):
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    if r.returncode != code:
        problems.append(f"{' '.join(cmd)}: exit code {r.returncode}, not {code}")
    return r.stdout + r.stderr


def code_block(text):
    m = re.search(r"^```text\n(.*?)^```", text, re.M | re.S)
    return m.group(1).splitlines() if m else []


def main():
    if len(sys.argv) not in (3, 4):
        print(__doc__.splitlines()[2].strip())
        return 2
    fw, source = sys.argv[1], Path(sys.argv[2])
    container = sys.argv[3] if len(sys.argv) == 4 else None

    funcs = {}
    for path in sorted((source / "tools/fw").glob("*.cpp")) + [source / "src/rec.cpp"]:
        for name, text in functions(path.read_text()).items():
            funcs[name] = funcs.get(name, "") + text
    reads, subcommands = {}, {}
    for unit, names in UNITS.items():
        text = ""
        for name in names:
            if name not in funcs:
                problems.append(f"UNITS: {command(unit)}: no function {name} in tools/fw/*.cpp or src/rec.cpp")
            text += funcs.get(name, "")
        reads[unit] = set(COMPARED.findall(text))
        subcommands[unit] = set(SUBCOMMAND.findall(text))
    listed = {name for names in UNITS.values() for name in names}
    for name, text in funcs.items():
        if name not in listed and (m := COMPARED.search(text)):
            problems.append(
                f"{name}() compares an argument with {m.group(1)}: UNITS does not say whose command it reads"
            )
    run = re.findall(r"^  ([a-z]+) ", output_of(0, fw, "help"), re.M)
    for c in sorted(set(run) - {u.split()[0] for u in UNITS}):
        problems.append(f"fw {c}: fw help lists it, and UNITS does not have it")
    for c in sorted({u.split()[0] for u in UNITS} - set(run)):
        problems.append(f"UNITS: fw {c}: fw help does not list it")
    options = functions((source / "tools/fw_container.cpp").read_text()).get("read_options", "")
    reads[CONTAINER] = set(COMPARED.findall(options))
    if not reads[CONTAINER]:
        problems.append("tools/fw_container.cpp: no read_options() that reads options")

    usage = "".join(output_of(0, fw, "help", c).split("\n\n")[0] + "\n" for c in run)
    units = list(UNITS)
    if container:
        usage += output_of(2, container)
        units.append(CONTAINER)
    check("usage", usage.splitlines(), units, reads, subcommands, lambda unit: False)

    for doc in ("docs/reference/commands.md", "docs/en/reference/commands.md"):
        text = (source / doc).read_text()
        block = code_block(text)
        if not block:
            problems.append(f"{doc}: no ```text block")
            continue
        prose = [p for outside in text.split("```")[0::2] for p in outside.split("\n\n")]  # outside the code blocks

        def root_noted(unit, prose=prose):
            return any(f"`{COMMON} <project>`" in p and f"`fw {unit.split()[0]}" in p for p in prose)

        check(doc, block, list(UNITS) + [CONTAINER], reads, subcommands, root_noted)

    for p in problems:
        print("FAIL", p)
    n = sum(len(v - set(INTERNAL.get(k, {}))) for k, v in reads.items())
    print(
        f"commands_doc: {len(reads)} commands, {n} options; usage{' (with fw_container)' if container else ''}, "
        f"commands.md zh and en: {'ok' if not problems else f'{len(problems)} problem(s)'}"
    )
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())

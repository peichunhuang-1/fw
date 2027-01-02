#!/usr/bin/env python3
"""What fw says about wrong arguments, and where it cannot run: the mistakes people make at the command line.

  check_cli_arguments.py <fw> <scratch folder>

From each command's own usage (fw help <command>), in an empty folder with an empty home:
- --help after any command and subcommand prints its usage, exit code 0;
- an option there is not, one with no value after it, and one argument too many are named on the first line, then come
  the usage's lines of that command alone; exit code 2;
- a command that works on a project says that there is no package.xml.
Nothing is written. And the completion of bash offers the commands, their subcommands and options.
"""

import os
import re
import shutil
import subprocess
import sys

from checks import check, finish

fw, scratch = os.path.abspath(sys.argv[1]), sys.argv[2]
shutil.rmtree(scratch, ignore_errors=True)
here, home = os.path.join(scratch, "here"), os.path.join(scratch, "home")
os.makedirs(here)
os.makedirs(home)
env = dict(os.environ, HOME=home, PATH=os.path.dirname(fw) + os.pathsep + os.environ["PATH"])
env.pop("XDG_DATA_HOME", None)
env.pop("FW_RUNTIME_DIR", None)


def run(*args, **kw):
    return subprocess.run(
        [fw, *args], capture_output=True, text=True, timeout=60, cwd=here, env=env, stdin=subprocess.DEVNULL, **kw
    )


def refused(args, why, command):
    """fw with args stops with "fw <command>: <why>", then the usage's lines of command and no other's"""
    r = run(*args)
    lines = r.stderr.splitlines()
    ok = (
        r.returncode == 2
        and not r.stdout
        and len(lines) > 1
        and lines[0] == f"fw {command}: {why}"
        and lines[1].startswith("usage: fw ")
        and all(entry_is_of(line, command) for line in lines[1:] if re.match(r"(usage: |       )fw ", line))
    )
    check(ok, f"fw {' '.join(args)}: exit code {r.returncode}, stdout {r.stdout!r}, stderr:\n{r.stderr}")


def entry_is_of(line, command):
    words = line.replace("usage: ", "", 1).split()[1:]
    return all(w in words[i].split("|") for i, w in enumerate(command.split()))


# "fw spec show <file>..." -> "spec show"; "fw params diff|commit|discard ..." -> three
def commands_of(entry):
    names = [""]
    for word in entry.split()[1:]:
        if not re.fullmatch(r"[a-z]+(\|[a-z]+)*", word):
            break
        names = [f"{n} {w}".strip() for n in names for w in word.split("|")]
    return names


r = run("help")
names = re.findall(r"^  ([a-z]+) ", r.stdout, re.M)
check(r.returncode == 0 and {"new", "check", "launch", "spec", "rec", "sim"} <= set(names), f"fw help: {r.stdout}")
tried = 0
for name in names:
    r = run("help", name)
    check(r.returncode == 0 and r.stdout.startswith(f"usage: fw {name}") and not r.stderr, f"fw help {name}: {r}")
    check(run(name, "--help").stdout == r.stdout, f"fw {name} --help is not what fw help {name} prints")
    entries = re.split(r"\n {7}(?=fw )", r.stdout.split("\n\n")[0].replace("usage: ", "", 1))
    for entry in entries:
        for command in commands_of(entry):
            if command in ("help", "completion bash", "completion zsh"):
                continue  # help and completion take a word, not options
            args = command.split()
            h = run(*args, "--help")
            check(h.returncode == 0 and h.stdout.startswith(f"usage: fw {name}"), f"fw {command} --help: {h}")
            refused([*args, "--no-such-option"], "unknown option '--no-such-option'", command)
            for option in re.findall(r"(?<![\w-])(--?[a-z][a-z-]*) <", entry):
                if (command == "scaffold" and option != "--spec") or option == "--tree":
                    continue  # scaffold's kinds have options of their own: below; --tree says what the file is
                refused([*args, option], f"{option} needs a value", command)
                tried += 1
check(tried > 40, f"only {tried} options tried")

refused(["packages", "x"], "unexpected argument 'x'", "packages")
refused(["check", "a.graph.yaml", "b.graph.yaml"], "unexpected argument 'b.graph.yaml'", "check")
refused(["rec", "show", "one", "two"], "unexpected argument 'two'", "rec show")
refused(["scaffold", "x", "--kind", "driver", "--period"], "--period needs a value", "scaffold")
refused(["scaffold", "x", "--kind"], "--kind needs a value", "scaffold")
refused(["scaffold", "x", "--kind", "blok"], "there is no kind 'blok'", "scaffold")
refused(["scaffold", "X", "--kind", "params", "--field"], "--field needs a value", "scaffold")
refused(["scaffold", "x/Y", "--kind", "adapter", "--bogus"], "unknown option '--bogus'", "scaffold")
refused(["new"], "name the project", "new")
refused(["launch", "--no-run"], "name the graph file", "launch")
refused(["check", "--stdin", "a.graph.yaml"], "--stdin, --stdin-files and --tree go with --json", "check")
refused(["check", "--json", "--explain", "a.graph.yaml"], "--explain is for people: not with --json", "check")
refused(["explain"], "name a code, or --list for all of them", "explain")
refused(["spec", "shwo"], "there is no 'shwo': schema, check, show, list or apply", "spec")
refused(["spec", "apply", "a.cpp", "--rename", "a"], "--rename a: it takes <old>=<new>", "spec apply")
refused(["params"], "set, diff, commit, discard or edit?", "params")
refused(
    ["params", "set", "config://a.yaml#/k"], "name the parameter, config://<file>#/<key>, and its value", "params set"
)
refused(
    ["data", "restore", "data://m.yaml"], "say which with --backup <n> (fw data backups lists them)", "data restore"
)
refused(
    ["data", "restore", "data://m.yaml", "--backup", "latest"],
    "--backup latest: it takes a number of fw data backups",
    "data restore",
)
refused(["sim", "world", "--timeout", "soon"], "--timeout soon: it takes seconds, to 3600", "sim world")
refused(["sim"], "its subcommand is world", "sim")
refused(["rec", "prune"], "say what goes: --older-than or --keep", "rec prune")
refused(["rec", "prune", "--keep", "-1"], "--keep -1: it takes a number of recordings", "rec prune")
refused(["rec", "rm", "x", "--older-than", "2d"], "unknown option '--older-than'", "rec rm")
refused(["completion", "fish"], "unsupported shell 'fish' (expected bash or zsh)", "completion")

r = run()
check(r.returncode == 2 and "launch" in r.stderr and not r.stdout, f"fw alone: {r}")
r = run("lunch", "a.graph.yaml")
check(r.returncode == 2 and r.stderr.startswith("fw: unknown command 'lunch'") and "  launch " in r.stderr, f"{r}")

# Outside a project: said in one line, and nothing is written
for args in (
    ["pack"],
    ["docs", "generate"],
    ["skill", "--update"],
    ["scaffold", "thing", "--kind", "algorithm"],
    ["scaffold", "Gains", "--kind", "params", "--field", "kp:double=0.5"],
    ["spec", "list"],
    ["robots", "migrate"],
    ["params", "diff"],
    ["params", "set", "config://a.yaml#/kp", "-0.5"],  # a value may start with -
    ["params", "edit", "config://a.yaml", "kp=1"],
    ["data", "backups", "data://m.yaml"],
    ["rec", "list"],
    ["rec", "show", "x"],
):
    r = run(*args)
    check(
        r.returncode in (1, 2) and "package.xml" in r.stderr and len(r.stderr.splitlines()) == 1 and not r.stdout,
        f"fw {' '.join(args)} outside a project: {r}",
    )
for args in (["launch", "none.graph.yaml"], ["check", "none.graph.yaml"], ["launch", "--no-run", here]):
    r = run(*args)
    check(r.returncode == 1 and args[-1] in r.stderr, f"fw {' '.join(args)}: {r}")
check(os.listdir(here) == [], f"files were written: {os.listdir(here)}")


# ---- Completion in bash: what TAB offers after these words ----
def offered(*words):
    script = (
        'eval "$(fw completion bash)"; COMP_WORDS=("$@"); COMP_CWORD=$(($# - 1)); _fw_complete; echo "${COMPREPLY[*]}"'
    )
    r = subprocess.run(["bash", "-c", script, "bash", *words], capture_output=True, text=True, timeout=60, env=env)
    check(r.returncode == 0 and not r.stderr, f"completion of {words}: {r}")
    return set(r.stdout.split())


check(set(names) <= offered("fw", ""), "completion: the commands")
check(offered("fw", "la") == {"launch"}, "completion: fw la")
check(offered("fw", "launch", "--pro") == {"--profile"}, "completion: fw launch --pro")
check(offered("fw", "launch", "gra") == set(), "completion: a file's name is left to bash")
check({"schema", "check", "show", "list", "apply"} == offered("fw", "spec", ""), "completion: fw spec")
check({"set", "diff", "commit", "discard", "edit"} == offered("fw", "params", ""), "completion: fw params")
check(offered("fw", "help", "do") == {"docs", "doctor"}, "completion: fw help do")
check("type_mismatch" in offered("fw", "explain", "type"), "completion: fw explain type")
check("fw/bool" in offered("fw", "docs", "show", "fw/b"), "completion: fw docs show fw/b")
r = subprocess.run(
    ["bash", "-c", 'eval "$(fw completion bash)"; complete -p fw'], capture_output=True, text=True, timeout=60, env=env
)
check("-o default" in r.stdout and "-F _fw_complete" in r.stdout, f"completion: complete -p fw: {r}")
# zsh's has the same quotes and blocks: bash reads it too, without running it
r = subprocess.run(["bash", "-n"], input=run("completion", "zsh").stdout, capture_output=True, text=True, timeout=60)
check(r.returncode == 0 and not r.stderr, f"completion zsh: {r}")

finish()

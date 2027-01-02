"""What the checks of fw graph edit and fw tree edit share (check_fw_graph.py, check_fw_tree.py).

- cases: a fixture file of texts, operations, and what becomes of the text, as a diff. Each goes through --json, as the
  editor sends it, and through the command line where one operation can be written there; both give the same file.
  Every operation and every parameter must be in a case. After a change that is meant: --update, then read the diff.
- comments: no edit loses a comment but of what it takes out (the rules in tools/fw/yaml_text.hpp), on files with
  comments everywhere such a file can have them.
- command: what the command does with its arguments, files and errors, and that a refused edit leaves the file alone.
- keys: fixtures/<graph|tree>_keys.yaml: what the file can say, an operation can write.
- listed: fixtures/<graph|tree>_operations.json, which the editor's tests compare with what they send, is what fw has.
"""

import difflib
import json
import pathlib
import re
import shutil
import subprocess
from collections import Counter

import yaml
from checks import check


def op(name, /, **args):
    return {"op": name, **args}


def read(path):
    return path.read_bytes().decode()


def write(path, text):
    path.write_bytes(text.encode())
    return path


def changes(before, after):
    return "\n".join(difflib.unified_diff(before.split("\n"), after.split("\n"), "", "", "", "", 0, ""))


def tall(text):
    """The same file, with every text that is a value on its line written under a >-, and the comment after it there"""
    out = []
    for line in text.split("\n"):
        m = re.fullmatch(r"(( *)(?:- )?(?:[\w./]+: )?)([A-Za-z/~][^\"'{}\[\]#]*?)( +#.*)?", line)
        if (
            m
            and (m[1].endswith(": ") or m[1].endswith("- "))
            and ": " not in m[3]
            and isinstance(yaml.safe_load(m[3]), str)
        ):
            out += [f"{m[1]}>-{m[4] or ''}", f"{m[2]}    {m[3]}"]
        else:
            out.append(line)
    return "\n".join(out)


def on_one_line(text):
    """The same file, each of its keys on one line: its value in { } or [ ]; None: there is no such, or all of it is
    in one { }"""
    try:
        data = yaml.safe_load(text)
    except yaml.YAMLError:
        return None
    if not isinstance(data, dict) or not data or text.lstrip().startswith("{"):
        return None
    flow = {"default_flow_style": True, "sort_keys": False, "width": 1 << 30, "allow_unicode": True}
    # {k: v} without its { }
    out = "".join(yaml.safe_dump({k: v}, **flow).rstrip("\n")[1:-1] + "\n" for k, v in data.items())
    return out if yaml.safe_load(out) == data else None


def meaning(text):
    """What the file says; PyYAML reads no tab in a text without quotes"""
    return yaml.safe_load(text.replace("\t", " "))


def without_comments(text):
    """Of a text whose comments are all #@<names>"""
    text = re.sub(r"(?m)^ *#@.*\n", "", text)
    return re.sub(r" *#@.*", "", text)


def written(kind, v):
    """A value as the command line takes it; None: it cannot say this one"""
    if v is None:
        return ""
    if kind == "flag":
        return "true" if v else "false"
    parts = []
    if kind == "list":
        parts = v
        out = ",".join(v)
    elif kind == "map":
        parts = [x for pair in v.items() for x in pair]
        out = ",".join(f"{a}={b}" for a, b in v.items())
    elif kind == "edges":
        parts = [e[k] for e in v for k in ("from", "to")]
        out = ",".join(f"{e['from']}->{e['to']}" for e in v)
    else:
        return str(v) if str(v) != "" else None
    return None if not parts or any("," in p or p == "" for p in parts) else out


class Lines(yaml.SafeDumper):
    pass


Lines.add_representer(
    str, lambda d, s: d.represent_scalar("tag:yaml.org,2002:str", s, style="|" if "\n" in s else None)
)
Lines.add_representer(dict, lambda d, v: d.represent_mapping("tag:yaml.org,2002:map", v.items()))


def owners(tag):
    return [tag[2:], *(n.split(".")[0] for n in re.split("[,>]", tag[2:]))]


class EditCheck:
    """what: graph or tree; arguments: <fw> ... <source dir> <scratch dir> [--update]; env: of every fw it runs"""

    def __init__(self, what, fw, source, scratch, update, env=None):
        self.what, self.fw, self.source, self.update, self.env = what, fw, pathlib.Path(source), update, env
        # it is emptied: not a folder these tests are in, as one argument too many would make it
        assert pathlib.Path(scratch).resolve() not in pathlib.Path(__file__).resolve().parents, scratch
        shutil.rmtree(scratch, ignore_errors=True)
        self.here = pathlib.Path(scratch)
        self.here.mkdir(parents=True)
        self.fixtures = self.source / "tests" / "fixtures"
        self.operations = {o["op"]: o for o in json.loads(self.run("operations", "--json").stdout)}
        self.kinds = {name: {p["name"]: p["kind"] for p in o["parameters"]} for name, o in self.operations.items()}

    def run(self, *args, stdin="", env=None):
        return subprocess.run(
            [self.fw, self.what, *map(str, args)],
            input=stdin.encode(),
            capture_output=True,
            cwd=self.here,
            env=env or self.env,
        )

    def asked(self, args, stdin):
        r = self.run(*args, "--json", stdin=json.dumps(stdin))
        check(r.returncode == 0 and not r.stderr, f"{args}: {r.returncode} {r.stderr.decode()}")
        return json.loads(r.stdout)

    def edited(self, text, ops, file=None):
        return self.asked(["edit", file or f"a.{self.what}.yaml"], {"text": text, "ops": ops})

    def cases(self, answer=None, file_of=None):
        """answer(case, text): what --json gives for a case that is not ops on a file; file_of(case): its file's name"""
        file_of = file_of or (lambda case: f"a.{self.what}.yaml")
        path = self.fixtures / f"{self.what}_edits.yaml"

        def given(case, text):
            return self.edited(text, case["ops"], file_of(case)) if "ops" in case else answer(case, text)

        groups = yaml.safe_load(path.read_text())
        seen = {name: set() for name in self.operations}
        typed = restyled = 0
        for group in groups:
            before = group["text"]
            for case in group["cases"]:
                got = given(case, before)
                now = {"error": got["error"]} if "error" in got else {"changes": changes(before, got["text"])}
                if "subgraph" in got:
                    now["file"] = got["subgraph"]
                if self.update:
                    for k in ("error", "changes", "file"):
                        case.pop(k, None)
                    case.update(now)
                asked_for = {k: v for k, v in case.items() if k not in ("error", "changes", "file")}
                what = f"{group['about']}: {json.dumps(asked_for)}"
                want = {k: case[k] for k in ("error", "changes", "file") if k in case}
                check(now == want, f"{what}\n--- wanted\n{want}\n--- got\n{now}")
                for other in {tall(before), on_one_line(before) or before} - {before}:
                    restyled += 1
                    two = given(case, other)
                    # the lines an error names are others there
                    errors = [re.sub(r"\(line \d+\)", "", r.get("error", "")) for r in (got, two)]
                    same = errors[0] == errors[1] and all(
                        meaning(got.get(k, "")) == meaning(two.get(k, "")) for k in ("text", "subgraph")
                    )
                    check(same, f"{what}: written as\n{other}\n--- wanted\n{got}\n--- got\n{two}")
                for o in case.get("ops", []):
                    seen[o["op"]] |= o.keys() - {"op"}
                if len(case.get("ops", [])) == 1:
                    typed += self._typed(what, case["ops"][0], before, file_of(case), now)
        if self.update:
            head = path.read_text().split("\n- about:")[0]
            text = yaml.dump(groups, Dumper=Lines, sort_keys=False, width=1 << 30, allow_unicode=True)
            path.write_text(head + "\n" + text)
        for name, kinds in self.kinds.items():
            check(not kinds.keys() - seen[name], f"{name}: no case gives {sorted(kinds.keys() - seen[name])}")
        print(
            f"{sum(len(g['cases']) for g in groups)} cases, {typed} of them on the command line too, "
            f"{restyled} on the same file in another style"
        )

    def _typed(self, what, o, before, name, now):
        """The same on the command line, on a file"""
        args = {k: written(self.kinds[o["op"]][k], v) for k, v in o.items() if k != "op"}
        if None in args.values():
            return False
        file = write(self.here / name, before)
        r = self.run("edit", file, o["op"], *(f"{k}={v}" for k, v in args.items()))
        if "error" in now:
            check(r.returncode == 1 and now["error"] in r.stderr.decode(), f"{what}: on the command line: {r}")
            check(read(file) == before, f"{what}: refused, and the file changed")
        else:
            check(r.returncode == 0, f"{what}: on the command line: {r}")
            check(changes(before, read(file)) == now["changes"], f"{what}: on the command line:\n{read(file)}")
        return True

    def comments(self, texts, cases):
        """Each comment says what owns it (#@<names>): an edit may lose it only if it takes out one of those names.
        texts: a file in several styles; cases: [(operations, the names they take out)]"""
        for text in texts:
            same = yaml.safe_load(text) == yaml.safe_load(without_comments(text))
            check(same, f"the file means the same without comments\n{text}")
        for ops, takes_out in cases:
            worked = 0
            for text in texts:
                for eol in ("\n", "\r\n"):
                    what = f"comments: {json.dumps(ops)}"
                    got = self.edited(text.replace("\n", eol), ops)
                    bare = self.edited(without_comments(text), ops)
                    check(
                        ("error" in got) == ("error" in bare),
                        f"{what}: works or fails as without comments: {got} {bare}",
                    )
                    if "error" in got or "error" in bare:
                        continue
                    worked += 1
                    now = got["text"]
                    check(now.count("\n") == now.count(eol), f"{what}: lines end as the file's do")
                    now = now.replace("\r\n", "\n")
                    check(
                        yaml.safe_load(now) == yaml.safe_load(bare["text"]),
                        f"{what}: means what it means without\n{now}",
                    )
                    lost = Counter(re.findall(r"#@\S+", text)) - Counter(re.findall(r"#@\S+", now))
                    for tag in lost:
                        check(
                            any(o in takes_out for o in owners(tag)),
                            f"{what}: {tag} is gone, and nothing that owns it was taken out\n{now}",
                        )
            check(worked > 0, f"comments: {json.dumps(ops)}: it worked on no file: {self.edited(texts[0], ops)}")
        commented = {o["op"] for ops, _ in cases for o in ops}
        check(commented == self.kinds.keys(), f"no comment case for {sorted(self.kinds.keys() - commented)}")

    def keys(self):
        """fixtures/<graph|tree>_keys.yaml: each key a file may have is written by the operations it names, or it says
        why by none"""

        def at(data, path):
            for k in path:
                if isinstance(data, dict):
                    data = data.get(k)
                elif isinstance(data, list) and isinstance(k, int) and k < len(data):
                    data = data[k]
                else:
                    return {}
            return data if isinstance(data, dict) else {}

        for place, of in yaml.safe_load((self.fixtures / f"{self.what}_keys.yaml").read_text()).items():
            name = "a.subgraph.yaml" if of.get("subgraph") else None
            for key, how in of["keys"].items():
                what = f"{self.what}_keys.yaml: {place}: {key}"
                if isinstance(how, str):
                    check(len(how) > 20, f"{what}: why no operation writes it")
                    continue
                file, ops = (how["file"], how["ops"]) if isinstance(how, dict) else (of["file"], how)
                check(key not in at(yaml.safe_load(file), of["at"]), f"{what}: it is there before")
                got = self.edited(file, ops, name)
                check("error" not in got, f"{what}: {got}")
                if "error" not in got:
                    check(key in at(yaml.safe_load(got["text"]), of["at"]), f"{what}: not there after\n{got['text']}")

    def command(self, plain, change, done, rename, other):
        """plain: a file's text; change: an operation on it, written as done; rename, other: one that changes a name,
        and one that needs the new name; with the old it is refused"""
        file = write(self.here / f"g.{self.what}.yaml", plain)
        name = next(k for k in change if k != "op")

        # Several operations: each on what the one before left, or nothing of them
        want = self.edited(plain, [rename, other])
        r = self.run("edit", file, "--ops", "-", stdin=json.dumps([rename, other]))
        check(r.returncode == 0 and r.stdout.decode() == f"{file}: changed\n", f"--ops -: {r}")
        check(read(file) == want["text"] != plain, read(file))
        write(file, plain)
        ops = write(self.here / "ops.json", json.dumps([change, other]))
        r = self.run("edit", file, "--ops", ops)
        check(r.returncode == 1 and "operation 2 of 2: " in r.stderr.decode(), f"the second refused: {r}")
        check(read(file) == plain, "the first of two is not written when the second is refused")
        write(ops, json.dumps([change]))
        before = file.stat().st_mode
        r = self.run("edit", file, "--ops", ops)
        check(r.returncode == 0 and read(file) == done != plain, f"--ops <file>: {r}")
        check(file.stat().st_mode == before, "the file keeps its mode")
        when = file.stat().st_mtime_ns
        write(ops, "[]")
        r = self.run("edit", file, "--ops", ops)
        check(r.returncode == 0 and "nothing to change" in r.stdout.decode(), f"nothing to change: {r}")
        check(file.stat().st_mtime_ns == when, "a file with nothing to change is not written")

        # --json reads and writes no file
        r = self.run(
            "edit", f"not/there.{self.what}.yaml", "--json", stdin=json.dumps({"text": plain, "ops": [change]})
        )
        check(json.loads(r.stdout) == {"text": done}, f"--json: {r}")
        check(self.edited(plain, []) == {"text": plain}, "no operations: the text as it is")
        check(self.edited("\ufeff" + plain, [change])["text"] == "\ufeff" + done, "the byte order mark stays")

        given = [f"{k}={v}" for k, v in change.items() if k != "op"]
        for args, says in [
            ([], f"the {self.what} file"),
            (["edit"], f"the {self.what} file"),
            (["edit", file], "one operation"),
            (["edit", file, change["op"], *given, "--ops", ops], "one operation"),
            (["edit", file, "--json", change["op"]], "stdin"),
            (["edit", file, "--json", "--ops", ops], "stdin"),
            (["edit", file, "--nope"], "--nope"),
            (["edit", file, "--ops"], "--ops"),
            (["nope"], "nope"),
            (["operations", "x"], "x"),
            (["new"], f"the {self.what} file"),
            (["new", "a.yaml"], f".{self.what}.yaml"),
            (["new", self.here / f"n.{self.what}.yaml", "more"], "more"),
        ]:
            r = self.run(*args)
            check(
                r.returncode == 2 and (args == [] or says in r.stderr.decode()),
                f"{args}: a usage error about {says}: {r}",
            )
        for args, says in [
            (["edit", file, "fly"], f"fw {self.what} operations"),
            (["edit", file, change["op"], *given, "via=c"], "'via=c'"),
            (["edit", file, change["op"], "x"], "x"),
            (["edit", file, change["op"], given[0], given[0]], name),
            (["edit", self.here / f"no.{self.what}.yaml", change["op"], *given], "cannot read"),
            (["edit", file, "--ops", self.here / "no.json"], "cannot read"),
            (["edit", file, "--ops", file], "not JSON"),
        ]:
            was = read(file)
            r = self.run(*args)
            check(r.returncode == 1 and says in r.stderr.decode(), f"{args}: an error about {says}: {r}")
            check(read(file) == was, f"{args}: the file is as it was")
        for stdin, says in [
            ("", "stdin"),
            ("{", "stdin"),
            (json.dumps({"ops": []}), "stdin"),
            (json.dumps({"text": plain, "ops": {}}), "op"),
            (json.dumps({"text": plain, "ops": [{"op": "fly"}]}), "fly"),
            (json.dumps({"text": plain, "ops": [{}]}), "op"),
            (json.dumps({"text": plain, "ops": [{**change, name: []}]}), name),
            (json.dumps({"text": plain, "ops": [{**change, "via": "c"}]}), "via"),
            (json.dumps({"text": "a: [", "ops": [change]}), "not valid YAML"),
            (json.dumps({"text": "- a\n", "ops": [change]}), "map"),
        ]:
            r = self.run("edit", f"a.{self.what}.yaml", "--json", stdin=stdin)
            check(r.returncode == 0 and says in json.loads(r.stdout).get("error", ""), f"--json {stdin}: {says}: {r}")

        # operations: each with what it takes
        shown = self.run("operations").stdout.decode()
        for name, o in self.operations.items():
            check(name in shown and o["about"] in shown, f"fw {self.what} operations shows {name}")
            for p in o["parameters"]:
                check(p["name"] in shown, f"fw {self.what} operations shows {name} {p['name']}")

    def new(self, *args, env=None):
        """new: a file that is not there, in a folder that is made; returns its text"""
        file = self.here / "graphs" / "deep" / f"made.{self.what}.yaml"
        r = self.run("new", file, *args, env=env)
        check(r.returncode == 0 and r.stdout.decode() == f"wrote {file}\n", f"new: {r}")
        text = read(file)
        r = self.run("new", file, *args, env=env)
        check(r.returncode == 1 and "is there already" in r.stderr.decode(), f"new over a file: {r}")
        check(read(file) == text, "the file that is there stays")
        write(self.here / "a_file", "")
        r = self.run("new", self.here / "a_file" / f"x.{self.what}.yaml", *args, env=env)
        check(r.returncode == 1 and "a_file" in r.stderr.decode(), f"new where no folder can be: {r}")
        return text

    def listed(self):
        file = self.fixtures / f"{self.what}_operations.json"
        now = list(self.operations.values())
        if self.update:
            file.write_text(json.dumps(now, indent=1) + "\n")
        check(json.loads(file.read_text()) == now, f"{file.name} is not what fw says: --update writes it")

"""Every field of a box's statistics (include/fw/container.hpp) is in what fw_agent and the editor are sent
(src/stats_json.cpp), under its own name.

usage: check_stats_json.py <source dir>
"""

import pathlib
import re
import sys

from checks import check, finish

source = pathlib.Path(sys.argv[1])
header = (source / "include/fw/container.hpp").read_text()
writer = (source / "src/stats_json.cpp").read_text()


def fields(struct):
    """The names a struct declares, in order."""
    body = re.search(rf"^struct {struct} {{\n(.*?)^}};", header, re.M | re.S)
    if body is None:
        return []
    text = re.sub(r"//.*", "", body.group(1))
    names = []
    for statement in text.split(";"):
        statement = re.sub(r"\{[^{}]*\}|<.*>|= *[^,]+", "", " ".join(statement.split()))
        if not statement:
            continue
        first, *more = statement.split(",")
        names += [first.split()[-1], *(m.strip() for m in more)]
    return names


# Each part of the writer that writes one struct, and the name it gives the struct's value
parts = re.findall(r"\[\]\(const (\w+)& (\w+)\)|^std::string \w+\(const (\w+)& (\w+)\)", writer, re.M)
structs = {a or c: b or d for a, b, c, d in parts}
check("PortStats" in structs and "BoxStats" in structs and "LatencyStats" in structs, f"the structs written: {structs}")
for struct in sorted(set(re.findall(r"^struct (\w+Stats|\w*Health\w*) {", header, re.M)) | {"ProcessThreadStats"}):
    declared = fields(struct)
    check(declared, f"no fields found in struct {struct}")
    value = "b.process_threads" if struct == "ProcessThreadStats" else structs.get(struct)
    check(value is not None, f"stats_json.cpp does not write {struct}")
    if value is None:
        continue
    for field in declared:
        uses = set(re.findall(rf'\.\w+\("(\w+)",[^"]*?\b{re.escape(value)}\.{field}\b', writer))
        if field in ("safe_stops", "process_threads"):  # an object of its own, made beside it
            uses = set(re.findall(rf'"({field})"', writer))
        check(uses & {field, field + "_ns"}, f"stats_json.cpp writes {struct}::{field} as {sorted(uses) or 'nothing'}")

finish()

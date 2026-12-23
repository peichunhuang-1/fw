#!/bin/bash
# The release gate "compat" (RELEASING.md): the projects' released .deb, built with an earlier fw of this minor
# version, must install on this fw and still work. Inside the base image under test, as root, with the .deb at /debs:
#   docker run --rm -v <dir with .deb and this script>:/debs:ro <image> bash /debs/compat.sh
# apt-get install of each (its Depends names the fw it works with), fw packages says ok for each, and fw check of
# each graph it installed.
# Until X.Y.0 is final its ABI may still change, and a project can only build on a pre-release that exists: on a
# pre-release of X.Y.0, a pre-release .deb with an earlier FW_ABI_VERSION is said to need a rebuild and left out. The
# final X.Y.0 refuses it like any other.
set -eo pipefail
step() { echo "== $*"; }
shopt -s nullglob
DEBS=(/debs/*.deb)
[ ${#DEBS[@]} -gt 0 ] || {
    echo "compat.sh: no .deb in /debs"
    exit 1
}

FW=$(dpkg-query -W -f='${Version}' fw-humble)
step "install ${DEBS[*]##*/} on fw $FW"
# again while Ubuntu's mirror is syncing ("Mirror sync in progress?"), as everywhere else
for i in 1 2 3 4 5; do
    apt-get update > /tmp/update.log 2>&1 && break
    [ "$i" = 5 ] && {
        tail -5 /tmp/update.log
        exit 1
    }
    sleep 15
done
DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends "${DEBS[@]}" > /tmp/apt.log 2>&1 \
    || {
        tail -30 /tmp/apt.log
        echo "compat.sh: apt refused them: they do not declare this fw"
        exit 1
    }
set +u
source /opt/ros/humble/setup.bash
source /opt/fw/setup.bash

step "fw packages"
fw packages --json > /tmp/packages.json
python3 - /tmp/packages.json "$FW" /tmp/rebuild "${DEBS[@]}" << 'EOF'
import json, re, subprocess, sys
index = json.load(open(sys.argv[1]))
by_name = {p["package"]: p for p in index["packages"]}
fw_may_change = re.fullmatch(r"\d+\.\d+\.0~rc\.\d+", sys.argv[2])
rebuild = open(sys.argv[3], "w")


def only_older(detail):
    """The two ABI tags differ in FW_ABI_VERSION alone, and the package's is the earlier one."""
    m = re.search(r"\((\d+)/(\S+)\) != current fw ABI \((\d+)/(\S+)\)", detail or "")
    return bool(m) and m[2] == m[4] and int(m[1]) < int(m[3])


bad = 0
for deb in sys.argv[4:]:
    version = subprocess.run(["dpkg-deb", "-f", deb, "Version"], capture_output=True, text=True, check=True).stdout
    files = subprocess.run(["dpkg-deb", "--contents", deb], capture_output=True, text=True, check=True).stdout
    names = {line.split("/share/")[1].split("/")[0] for line in files.splitlines() if "/share/" in line and "/fw_manifest.json" in line}
    for name in sorted(names):
        p = by_name.get(name)
        status = p["abi_status"] if p else "missing"
        print(f"{name}: {status}" + (f" ({p['abi_detail']})" if p and p.get("abi_detail") else ""))
        if status == "mismatch" and fw_may_change and "rc." in version and only_older(p["abi_detail"]):
            print(f"::warning::{name} {version.strip()} has to be built on fw {sys.argv[2]}: the ABI changed")
            print(deb, file=rebuild)
            continue
        bad += status != "ok"
sys.exit(1 if bad else 0)
EOF

step "fw check of the installed graphs"
for deb in "${DEBS[@]}"; do
    grep -qxF "$deb" /tmp/rebuild && continue
    for g in $(dpkg -L "$(dpkg-deb -f "$deb" Package)" | grep -E '/graphs/[^/]+\.graph\.yaml$'); do
        fw check "$g"
    done
done
echo COMPATIBLE

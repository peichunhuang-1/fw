#!/bin/bash
# The style of the code: clang-format; prettier and eslint; ruff; shfmt and shellcheck. Each at the version pinned here
# (requirements.txt, package-lock.json), so that every machine and CI say the same.
#   lint/lint.sh [--fix] [cpp] [ts] [py] [sh]      all four when none is named
# --fix writes what the tools can: the layout, the order of the imports, the simple rules.
# The first run installs the tools in lint/.venv and lint/node_modules: it needs python3 with venv, and npm.
set -eo pipefail
cd "$(dirname "$0")/.."

format=(--dry-run --Werror) write=(--check) diff=(--diff) shell=(-d) fix=()
kinds=()
for a in "$@"; do
    case "$a" in
    --fix) format=(-i) write=(--write) diff=() shell=(-w) fix=(--fix) ;;
    cpp | ts | py | sh) kinds+=("$a") ;;
    *)
        sed -n '2,6s/^# \{0,1\}//p' lint/lint.sh >&2
        exit 2
        ;;
    esac
done
[ ${#kinds[@]} -gt 0 ] || kinds=(cpp ts py sh)

if [ ! -e lint/.venv/installed ] || [ lint/requirements.txt -nt lint/.venv/installed ]; then
    python3 -m venv lint/.venv
    lint/.venv/bin/pip install --quiet --disable-pip-version-check -r lint/requirements.txt
    touch lint/.venv/installed
fi
if [ ! -e lint/node_modules/.package-lock.json ] || [ lint/package-lock.json -nt lint/node_modules/.package-lock.json ]; then
    (cd lint && npm ci --no-audit --no-fund --silent)
fi
PATH="$PWD/lint/.venv/bin:$PWD/lint/node_modules/.bin:$PATH"

bad=0
# on "<files>..." <tool> <args>...: the tool on this repository's files (not the submodules'), also those not yet added
on() {
    local patterns=()
    while [ "$1" != : ]; do
        patterns+=("$1")
        shift
    done
    shift
    echo "== $1${2:+ $2}"
    git ls-files -z --cached --others --exclude-standard -- "${patterns[@]}" | xargs -0 "$@" || bad=1
}

for k in "${kinds[@]}"; do
    case "$k" in
    cpp) # fw/.clang-format; third_party/ and tests/fixtures/ turn it off
        on '*.cpp' '*.hpp' : clang-format "${format[@]}"
        ;;
    ts)
        on '*.ts' '*.tsx' '*.mjs' : eslint -c lint/eslint.config.mjs --max-warnings 0 "${fix[@]}"
        on '*.ts' '*.tsx' '*.mjs' '*.css' 'package.json' '*/package.json' : prettier --log-level warn "${write[@]}"
        ;;
    py)
        on '*.py' : ruff check --quiet "${fix[@]}"
        on '*.py' : ruff format --quiet "${diff[@]}"
        ;;
    sh)
        on '*.sh' : shfmt -i 4 -bn -sr "${shell[@]}"
        on '*.sh' : shellcheck
        ;;
    esac
done
[ "$bad" = 0 ] || {
    echo "lint: not clean (lint/lint.sh --fix writes the layout; the rest is by hand)" >&2
    exit 1
}

#!/bin/bash
# Which of ci.yml's jobs a change needs (CONTRIBUTING.md, "What CI runs"). Reads the changed paths on stdin, one per
# line (git diff --no-renames --name-only), and prints the switches for $GITHUB_OUTPUT; on stderr, what it saw.
#   git diff --no-renames --name-only origin/main... | .github/ci_changes.sh pull_request
#   .github/ci_changes.sh all < /dev/null        everything (a run by hand)
# pull_request: amd64 only, never the example projects. push (to main): arm64 too, and the example projects, where
# the change reaches them. A path that no rule below names runs everything: a new place is checked until a rule
# says otherwise.
#   cpp       C++ build (a warning fails it) and ctest, in fw-dev
#   ctest     ctest's arguments: empty for every test, "-L docs" when only what the docs' tests read changed
#   arches    the C++ job's architectures, a JSON list
#   deb       the .deb, installed and run in a plain ROS 2 Humble (accept.sh)
#   editor    the editor's and the viewer's typecheck, unit tests and .vsix
#   examples  diffbot_fw and orb_slam3_fw built and tested on this fw
#   lint      the style of the code (lint/lint.sh)
set -eo pipefail
EVENT=${1:?ci_changes.sh pull_request|push|all}
case "$EVENT" in pull_request | push | all) ;; *)
    echo "ci_changes.sh: unknown event $EVENT" >&2
    exit 2
    ;;
esac

# The kind of change a path is
kind() {
    case "$1" in
    # The checks themselves, and what every job builds with: everything
    .github/workflows/ci.yml | .github/ci_changes.sh | fw/docker/*) echo all ;;
    # What fw installs that the editor's tests read as well (lint/test_scripts.py finds every such read): code, editor
    fw/include/fw/sim_protocol.hpp | fw/src/units.cpp) echo protocol ;;
    # What fw installs: its build, its tests, its package, and the projects on it
    fw/src/* | fw/include/* | fw/tools/* | fw/fw_msgs/* | fw/cmake/* | fw/CMakeLists.txt | fw/third_party/*) echo code ;;
    # ctest compares them with fw's C++ (viewer_fixture, agent_messages, fw_graph, fw_tree) or runs fw on them, and the editor's
    # and the viewer's tests read them
    fw/viewer/test/fixtures/* | fw/tests/fixtures/agent_messages.json | fw/tests/fixtures/*_operations.json | fw/tests/fixtures/*_keys.yaml | fw/tests/fixtures/rules/* | fw/tests/fixtures/ekf_nav/graphs/*) echo fixtures ;;
    fw/tests/* | fw/bench/* | fw/examples/*.cpp | fw/examples/*.hpp | fw/examples/demo/*) echo tests ;;
    # The pages the editor's tests read as well: the commands, and the defaults of a graph's settings
    fw/docs/en/reference/commands.md | fw/docs/reference/graph-file.md | fw/docs/en/reference/graph-file.md) echo pages ;;
    # What the docs' tests read (ctest label docs in fw/CMakeLists.txt)
    fw/docs/* | fw/examples/tutorial.yaml) echo docs ;;
    fw/editor/* | fw/viewer/* | fw/host/* | fw/shared/*) echo editor ;;
    # The example projects' commits (submodules): in no other job's checkout
    fw/examples/diffbot_fw | fw/examples/orb_slam3_fw | .gitmodules) echo examples ;;
    # Nothing builds or tests them: plans and notes, the UI lab (run by hand), agents' settings, CI's bots; and
    # release.yml, which a dry run tries (RELEASING.md)
    docs/* | ui-lab/* | .claude/* | .github/dependabot.yml | .github/workflows/release.yml | .gitignore | .mcp.json | LICENSE) echo none ;;
    # Only the style's rules, and what editors and git blame read
    lint/* | .prettierrc.json | ruff.toml | .shellcheckrc | fw/.clang-format | .editorconfig | .git-blame-ignore-revs) echo none ;;
    *) if [[ $1 != */* && $1 == *.md ]]; then echo none; else echo unknown; fi ;; # *.md at the top: notes
    esac
}

# Whether lint.sh reads the path, or its rules are in it
styled() {
    case "$1" in
    *.cpp | *.hpp | *.ts | *.tsx | *.mjs | *.css | *.py | *.sh | */package.json) return 0 ;;
    lint/* | .prettierrc.json | ruff.toml | .shellcheckrc | *.clang-format) return 0 ;;
    *) return 1 ;;
    esac
}

declare -A count=() first=()
lint=false
if [ "$EVENT" = all ]; then
    count[all]=1 first[all]="(everything was asked for)"
else
    while IFS= read -r path; do
        [ -n "$path" ] || continue
        k=$(kind "$path")
        count[$k]=$((${count[$k]:-0} + 1))
        [ -n "${first[$k]:-}" ] || first[$k]=$path
        ! styled "$path" || lint=true
    done
fi
[ ${#count[@]} -gt 0 ] || echo "- no file changed" >&2
for k in "${!count[@]}"; do echo "- $k: ${count[$k]} file(s), such as ${first[$k]}" >&2; done
has() {
    for k in "$@"; do [ -n "${count[$k]:-}" ] && return 0; done
    return 1
}
on_main() { [ "$EVENT" != pull_request ]; }

cpp=false ctest="" arches='["amd64"]' deb=false editor=false examples=false
if has all unknown code protocol tests fixtures; then
    cpp=true
elif has docs pages; then
    cpp=true ctest="-L docs"
fi
on_main && has all unknown code protocol tests && arches='["amd64","arm64"]'
has all unknown code protocol && deb=true
has all unknown editor fixtures pages protocol && editor=true
on_main && has all unknown code protocol examples && examples=true
has all unknown && lint=true
printf 'cpp=%s\nctest=%s\narches=%s\ndeb=%s\neditor=%s\nexamples=%s\nlint=%s\n' \
    "$cpp" "$ctest" "$arches" "$deb" "$editor" "$examples" "$lint"

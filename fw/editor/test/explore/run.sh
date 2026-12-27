#!/bin/bash
# Bombadil on the editor's pages: it clicks, drags, types and drops at random, and explore.spec.ts says what has to hold
# in every state it reaches. Behind the page is the real extension with the real fw, without VS Code (host.ts).
# After a build of the editor, with FW_BIN_DIR as for its tests; in the container: docker/test_editor.sh --explore.
#
#   test/explore/run.sh [--seconds 60] [--seed 1] [--out <folder>] [file...]
#
# file: of test/manual/graphs, <name>.graph.yaml, .subgraph.yaml or .tree.yaml; without one, a few of each kind.
# --out keeps for each file: the trace (npx bombadil browser inspect <trace>), what was done, and the file as it was left.
# A run is not the same twice (the seed is of the answers host.ts gives), and bombadil's --reproduce goes another way
# after some actions: what was done says how to come to the same point by hand, or in a unit test.
set -euo pipefail
cd "$(dirname "$0")"
seconds=60 seed=1 out=
while [[ ${1:-} = --* ]]; do
    case "$1" in
    --seconds) seconds=$2 ;;
    --seed) seed=$2 ;;
    --out) out=$(realpath "$2") ;;
    *)
        sed -n '6,11s/^# \{0,1\}//p' "$0" >&2
        exit 2
        ;;
    esac
    shift 2
done
files=("$@")
[ ${#files[@]} -gt 0 ] || files=(
    17_empty.graph.yaml 03_two_boxes.graph.yaml 20_resources.graph.yaml 24_control_loop.graph.yaml
    25_subgraph.graph.yaml subgraphs/25_filter.subgraph.yaml trees/23_nav.tree.yaml
)
: "${FW_BIN_DIR:?the folder of a build of fw}"
browsers=${FW_EXPLORE_CACHE:-node_modules/.cache/browsers}
npm ci --no-audit --no-fund --silent
CHROME=$(npx browsers install chrome-headless-shell@159.0.8154.112 --path "$browsers" --format '{{path}}')
export CHROME
how=(--headless --chrome-variant headless-shell --exit-on-violation --time-limit "${seconds}s")
[ "$(id -u)" != 0 ] || how+=(--no-sandbox) # in a container, as test/run.ts

work=$(mktemp -d)
trap 'kill $(jobs -p) 2> /dev/null || true; rm -rf "$work"' EXIT
cmake --install "$FW_BIN_DIR" --component fw_sample --prefix "$work/sample" > /dev/null
# The fw the extension starts: the real one, and a crash is written down. No build: colcon only fails.
mkdir "$work/bin"
cat > "$work/bin/fw" << END
#!/bin/bash
"$FW_BIN_DIR/fw" "\$@" || {
    code=\$?
    [ \$code -lt 128 ] || echo "fw \$* ended with \$code" >> "\$FW_EXPLORE_PROJECT/crashed"
    exit \$code
}
END
printf '#!/bin/sh\necho "no build in the explorer" >&2\nexit 1\n' > "$work/bin/colcon"
chmod +x "$work/bin/"*
mkdir -m 700 "$work/run"
export XDG_RUNTIME_DIR=$work/run FW_AGENT_IDLE=3

bad=0 port=${PORT:-8321}
for file in "${files[@]}"; do
    name=$(basename "$file" .yaml)
    project=$work/$name
    cp -R ../manual "$project"
    # shellcheck disable=SC2016  # the setup.bash's text
    printf 'export PATH="%s:%s:$PATH" AMENT_PREFIX_PATH="%s" ROS_DISTRO=humble FW_EXPLORE_PROJECT="%s"\n' \
        "$work/bin" "$FW_BIN_DIR" "$work/sample" "$project" > "$project/install/setup.bash"
    echo "== $file"
    node ../../dist/test/explore/host.js "$port" "$project" "graphs/$file" "$seed" > "$work/$name.txt" &
    host=$!
    curl -sf --retry 50 --retry-connrefused --retry-delay 1 -o /dev/null "http://127.0.0.1:$port/shim.js"
    code=0
    npx bombadil browser test "${how[@]}" --output-path "$work/$name.trace" "http://127.0.0.1:$port/" explore.spec.ts \
        > "$work/$name.log" 2>&1 || code=$?
    [ $code = 0 ] || { bad=1 && tail -40 "$work/$name.log"; }
    kill $host
    wait $host || bad=1
    cat "$work/$name.txt"
    if [ -n "$out" ]; then
        cp "$work/$name.trace" "$work/$name.log" "$out/" || true
        cp "$project/explored.log" "$out/$name.done.log"
        cp "$project/explored.yaml" "$out/$name.left.yaml"
    fi
    port=$((port + 1))
done
exit $bad

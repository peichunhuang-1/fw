# 機器人開發框架計畫（以 ROS 2 為底層）

> 狀態：M1–M9、2026-11-13 的審視修正與 2026-11-16 的程式碼審視皆已結案，程式碼於 `fw/`（詳見 §0.1）
> 底層：ROS 2 Humble（Ubuntu 22.04，arm64 / amd64；之後可遷移至 Jazzy）
> 主要語言：C++17（GCC 11）
> 最後整理：2026-11-20（原 `robot-framework-plan.md` 依章拆成本資料夾的檔案；`fw-ui-improvement-plan.md` 併入為附錄 F，`issue_report.md` 移到 `docs/plans/issues/`）

本計畫是 fw 的設計規格、開發紀錄與交接文件，三者合一。規則以本計畫為準；與程式或教學不一致時，先視為本計畫或程式的錯誤來處理，不要默默擇一。各檔內的「本文件」指整份計畫。

本檔是計畫的入口（原 §0 交接摘要）。章節編號沿用拆檔前的 §編號；章節與檔案的對應見 §0.2。程式碼與它印出的訊息不引用這些編號（2026-12-23 起，見 [CONTRIBUTING.md](../../../CONTRIBUTING.md)「Comments」）：哪一塊程式由哪一節規定，查 §0.3 的表。

---

## 0. 交接摘要

### 0.1 現況（2026-11-20）

| 項目 | 狀態 |
|---|---|
| M1–M6、M8、M9、「M6 / M8 補充」 | 已結案，已在 `main` |
| M7 | 已結案，但只做了量測；`fw freeze`、gRPC / WebSocket adapter、自訂 IDL 移至 §8 |
| 2026-11-13 審視與長測的修正 | 已結案，已在 `main`（§6「審視與長測」） |
| 使用文件 | 2026-11-15 拆成 `fw/docs/` 下的範例教學（依序）、概念與參考，入口 `fw/docs/README.md`；範例專案原為 `fw/examples/ekf_nav/`，2026-12-06 起範例教學改為 `orb_slam3_fw` 與 `diffbot_fw`（git submodule，`fw/examples/`），`ekf_nav` 移為測試夾具 `fw/tests/fixtures/ekf_nav/`。2026-11-21 補上英文版 `fw/docs/en/`（結構與中文版逐頁對應），文件隨框架安裝於 `share/fw/docs`（`fw docs --path`），`fw new` 產生指向它的 Claude Code skill `.claude/skills/fw/SKILL.md` |
| 介面改進第一批 | 2026-11-14 實作（§6「介面改進第一批」），已 commit 2026-11-15；教學的截圖尚未重截 |
| 介面改進第二批 | 2026-11-15 實作（§6「介面改進第二批」），已 commit 2026-11-15；教學的截圖尚未重截 |
| 2026-11-16 程式碼審視 | 已結案（§6「程式碼審視」）：風格、重複程式、`fw_agent` 連線上的幾個缺陷；功能與架構沒有變動 |
| 同機快速連線（`link: shm`、profile） | 2026-11-18 起於 branch `perf/shm-link` 實作（§6「同機快速連線」），驗證後併回 `perf/ros-ingress-on-workers` |
| 樹的 EOS 狀態機（2026-11-20） | 已修正並在 `main`：讀資源的樹經 `trigger` 餵給寫入者時 job 不結束（問題報告 `docs/plans/issues/2026-11-20-tree-eos-reader-hang.md`），§6「樹的 EOS 狀態機」 |
| 尚未開始的功能 | 編輯器的參數表單、GPU 資源預算、多機、批次處理（§6 末的 TODO）。動工前先討論設計 |
| 介面改進計畫 | 附錄 F；第一、二批已實作，其餘待決（附錄 F 的 1.1） |
| 未結事項 | §8：待決事項、審視留下的小項、「可能的 bug」表、問題報告 |

### 0.2 文件與章節

外層的 `docs/` 是**對本專案的計畫與規劃**（給開發與維護框架的人）；`fw/docs/` 是**框架怎麼用**（給使用框架的人）。

| 文件 | 內容 | 讀者 |
|---|---|---|
| `docs/plans/framework/`（本資料夾） | 設計規則、里程碑紀錄、待決事項、介面改進計畫 | 開發與維護框架的人 |
| `docs/plans/issues/` | 一次失敗或問題一個檔：多數是 CI 或壓測的偶發失敗，也有使用者回報的問題；每個檔在 [07-08-risks-open-items.md](07-08-risks-open-items.md) 有一列（[docs/plans/README.md](../README.md)） | 開發框架的人 |
| `docs/plans/<日期>-gitnexus-plan-*.md` | 單一變更的實作計畫（GitNexus plan），定案的規則仍要寫回本計畫 | 開發框架的人 |
| `fw/docs/README.md`、`fw/docs/en/README.md` | 使用教學的入口（中文、英文，逐頁對應）：`example/`（A 線從空資料夾做出 `orb_slam3_fw`，B 線做出 `diffbot_fw`）、`concepts/`、`reference/`；範例教學以介面操作為主線，圖片在 `fw/docs/img/`（`<章>-*.png`，取自 ui-lab 的執行，[ui-lab/README.md](../../../ui-lab/README.md)） | 使用框架的人 |
| `fw/examples/orb_slam3_fw/`、`fw/examples/diffbot_fw/` | 範例教學的兩個專案（git submodule） | 兩者 |
| `fw/tests/fixtures/ekf_nav/` | 原本的教學範例，現為測試夾具；長測（§6「審視與長測」、2026-12-06 長測）所用的專案 | 開發框架的人 |
| `fw/editor/test/manual/README.md` | 編輯器與 viewer 中自動測試碰不到、需手動確認的項目 | 開發框架的人 |

本計畫的章節與檔案：

| 章 | 內容 | 檔案 |
|---|---|---|
| §0 | 交接摘要：現況、文件、程式碼位置、建置與驗證、工作方式、容易踩到的地方 | 本檔 |
| §1–§3 | 目標、架構分層、底層選型 | [01-goals-architecture.md](01-goals-architecture.md) |
| §4.1–§4.2 | algorithms：描述子與執行後端；所有權與零複製 | [04-01-algorithms.md](04-01-algorithms.md) |
| §4.3 | 執行與觸發模型（時間戳記、錯誤處理、環、EOS 與 job 模式、同機快速連線） | [04-03-execution.md](04-03-execution.md) |
| §4.4 | 共享狀態：快照、`fw::TiledMap`、`fw::Shared<T>`、`fw::File` | [04-04-shared-state.md](04-04-shared-state.md) |
| §4.5–§4.6 | 型別系統與 IDL；內建演算法 | [04-05-types-builtins.md](04-05-types-builtins.md) |
| §4.7 | drivers | [04-07-drivers.md](04-07-drivers.md) |
| §4.8 | filesystem 與參數系統 | [04-08-filesystem-params.md](04-08-filesystem-params.md) |
| §4.9 | components：圖形化編輯器 | [04-09-editor.md](04-09-editor.md) |
| §4.10–§4.12 | 融合與可觀測性、除錯控制介面與 `fw_agent`、transport | [04-10-fusion-agent-transport.md](04-10-fusion-agent-transport.md) |
| §4.13 | behavior block（行為樹子系統） | [04-13-behavior-tree.md](04-13-behavior-tree.md) |
| §5 | 橫切關注點：生命週期、健康狀態、統計、發布形式、CLI、優先權、ABI | [05-cross-cutting.md](05-cross-cutting.md) |
| §6 | 里程碑 M1–M8、「M6 / M8 補充」、介面改進第一、二批 | [06-milestones-m1-m8.md](06-milestones-m1-m8.md) |
| §6 | 里程碑 M9：行為樹的回放與 tap 內容的檢視 | [06-milestones-m9.md](06-milestones-m9.md) |
| §6 | 審視與長測、程式碼審視、同機快速連線、樹的 EOS 狀態機、尚未開始的 TODO | [06-reviews-and-todo.md](06-reviews-and-todo.md) |
| §7–§8 | 風險與對策；待決事項、審視留下的小項、可能的 bug、問題報告 | [07-08-risks-open-items.md](07-08-risks-open-items.md) |
| 附錄 A–D | 註冊 API、圖描述檔的鍵、載入時檢查、實作約定 | [appendix-a-d.md](appendix-a-d.md) |
| 附錄 E | ORB-SLAM3 移植筆記（另一個專案的工作，使用者自行進行中） | [appendix-e-orbslam3.md](appendix-e-orbslam3.md) |
| 附錄 F | 介面改進計畫（原 `fw-ui-improvement-plan.md`，2026-11-14 起） | [appendix-f-ui-improvement.md](appendix-f-ui-improvement.md) |

§4 與 §5 中帶日期的「補定」是該日加入的規則，效力與其他規則相同。§4.13 的實作規則與 §6 的里程碑是當時的紀錄，其中提到的 `usage.md`、`api_guide.md`、`orbslam3_tutorial.md` 已於 2026-11-14 合併為 `fw/docs/tutorial.md`（舊檔最後存在於 commit `880163e`），`tutorial.md` 又於 2026-11-15 拆成 `fw/docs/` 下的 `example/`、`concepts/`、`reference/`（commit `e6a87c4`）；紀錄中的章節編號指的是當時的檔案，可由 git 歷史取回。本計畫在 2026-11-20 之前是單一檔案 `robot-framework-plan.md`，舊的歷史以 `git log --follow` 查不到，要查該檔名。

相關的線上文件（皆早於 M8，內容未再更新）：

- ORB-SLAM3 使用範本（資料夾結構、編輯器畫面、程式碼）：https://claude.ai/artifact/H5V3WaZkXoe23SvzBsxyfX
- 感測融合走查（16 個常見演算法對照本計畫的規則，58 項定案的來由）：https://claude.ai/artifact/MeXzHQHAUVKNZ2gke6Ku7j

### 0.3 程式碼位置

「設計」是規定這塊程式的章節，或 [docs/plans/](../) 下的計畫。

| 內容 | 位置 | 設計 |
|---|---|---|
| 註冊巨集、block 的描述子、公開標頭 | `fw/include/fw/`（`register.hpp`、`descriptor.hpp`、`detail/`） | §4.1、附錄 A |
| 訊息與所有權 | `fw/include/fw/msg.hpp`、`type_id.hpp`、`detail/wire_codec.hpp` | §4.2、§4.5 |
| 排程、佇列、資源、呼叫、生命週期 | `fw/src/container.cpp` 是 `Container` 本身；`Container::Core` 的型別在 `container_core.hpp`，方法在 `container_<部分>.cpp` | §4.3、§5 |
| EOS 與 job 模式 | `fw/src/container_eos.cpp`、`tree_eos.hpp` | §4.3「EOS」、[2026-11-20 樹的 EOS](../2026-11-20-gitnexus-plan-tree-eos-state-machine.md) |
| group、致動者、device | `fw/src/container_groups.cpp`、`fw/include/fw/device.hpp` | §4.3「groups」、§4.7、[致動者與 group](../2026-11-25-plan-effector-and-group.md)、[device](../2026-11-26-plan-device.md) |
| 共享狀態：資源、tiled map、working set | `fw/include/fw/resource.hpp`、`tiled_map.hpp`、`working_set.hpp`、`file.hpp` | §4.4 |
| 載入時檢查（R1–R6 等） | `fw/src/validate.cpp` | 附錄 C |
| 圖描述檔、子圖、樹檔的解析 | `fw/src/graph_file.cpp`、`subgraph_file.cpp`、`tree_file.cpp` | 附錄 B、§4.13、[子圖](../2026-12-07-plan-subgraph-followup.md) |
| URI、filesystem plugin、檔案監看 | `fw/src/sources.cpp`、`plugin.hpp`、`file_watch.cpp` | §4.8 |
| 參數與資料檔 | `fw/src/params.cpp`、`param_file.cpp`、`pending.cpp`；`data_file.cpp`（`data::atomic_write` 是唯一的原子寫入） | §4.8 |
| 行為樹：執行器、檢查、BT.CPP XML | `fw/src/bt_exec.*`、`bt_plan.hpp`、`tree_check.cpp`、`container_trees.cpp`、`bt_xml.*` | §4.13 |
| 跨框、ROS 邊界、Lifecycle、同機快速連線 | `fw/src/ros/box_node.cpp`、`envelope.cpp`、`shm_ring.*`；`fw/fw_msgs/` | §4.3「同機快速連線」、§4.12、§5 |
| 模擬世界（sim target、lockstep） | `fw/include/fw/sim_protocol.hpp`、`fw/src/sim_target.cpp`、`sim_bridge.hpp`、`ros/sim_world.cpp`、`ros/sim_types.cpp` | [Isaac Sim](../2026-11-26-plan-isaac-sim.md)、`fw/docs/reference/sim-protocol.md` |
| robot.yaml 與硬體 | `fw/src/robot_file.cpp`、`robot_plugin.cpp`、`robots_root.hpp` | [Isaac Sim](../2026-11-26-plan-isaac-sim.md)、[assets root](../2026-12-20-plan-assets-root.md) |
| tap、錄製、session、行為樹的回放 | `fw/src/container_taps.cpp`、`tap_ring.hpp`、`ros/tap_recorder.cpp`、`recording.*`、`rec.*` | §4.10、§6 M9 |
| 統計、`fw_agent`（暫存、崩潰紀錄、控制通道） | `fw/src/stats.hpp`、`stats_json.cpp`、`agent.cpp`；`fw/tools/fw_agent.cpp` | §4.11、§5 |
| 行程框的監看與重啟 | `fw/tools/fw_container.cpp` | §5 |
| 優先權與執行緒 | `fw/src/priority.cpp`、`threads.*` | §5 |
| CLI：一個指令一個檔 | `fw/tools/fw/<指令>.cpp`，共用的在 `cli.hpp`；`fw new` 的範本 `fw/tools/templates/` 在建置時嵌入 | §5 |
| 由 spec 產生與修改程式碼 | `fw/tools/fw/spec*.cpp`、`scaffold*.cpp` | [block 編輯器](../2026-11-30-plan-block-editor.md)、[spec](../2026-11-30-plan-block-editor-spec.md) |
| manifest、套件、`fw pack` | `fw/src/manifest.cpp`、`package_index.cpp`、`package_deps.cpp`；`fw/tools/fw/pack.cpp`；`fw/cmake/FwBlocks.cmake` | §5、[UX 與打包](../2026-12-03-plan-ux-and-packaging.md) |
| 型別文件 | `fw/src/doc_engine.*`、`fw/tools/fw/docs.cpp`、`fw/tools/fw_docgen.cpp` | [UX 與打包](../2026-12-03-plan-ux-and-packaging.md) |
| 各函式庫與工具共用的文字輔助 | `fw/src/text.hpp`（只有標頭，`fw::internal`） | — |
| 編輯器 | `fw/editor/`：`src/` 是 extension host（圖 `graph_editor.ts`、樹 `tree_editor.ts`、block 與型別 `spec_editor.ts`，前兩者共用 `canvas_session.ts`）；`webview/` 是頁面；兩邊都用的在 `shared/` | §4.9、附錄 F |
| viewer | `fw/viewer/`（`src/core/` 不依賴 VS Code） | §6 M9、§4.9 |
| 主機端啟動器 | `fw/host/` | [assets root](../2026-12-20-plan-assets-root.md) |
| 打包、映像、驗收、CI 的腳本 | `fw/docker/`、`.github/` | [發行與 CI](../2026-12-15-plan-release-ci.md) |
| 測試 | `fw/tests/`（`test_*.cpp` 是 ctest；`check_*.py` 是端對端；`fixtures/agent_messages.json` 是 `fw_agent` 送給 editor、viewer 的訊息欄位，三邊的測試都與它比對） | §0.4 |
| 量測程式（Release，不是 ctest） | `fw/bench/`（`run_bench.py` 執行、`compare_bench.py` 比較） | [benchmark](../2026-12-03-plan-benchmark-and-performance.md)、`fw/docs/reference/benchmarks.md` |

### 0.4 建置與驗證

每次修改框架後，三個環境都要通過：macOS 一般建置、macOS TSan、Linux（含 ROS）。

| 環境 | 做法 |
|---|---|
| macOS（不含 ROS） | `cd fw/build && PATH=/opt/homebrew/bin:$PATH cmake --build . && PATH=/opt/homebrew/bin:$PATH ctest --timeout 300` |
| macOS TSan | 同上，建置目錄為 `fw/build-tsan` |
| Linux，一次性 | `docker run --rm --cap-add SYS_NICE --ulimit rtprio=99 -v "$PWD/fw:/src:ro" fw-dev:humble bash /src/docker/test.sh [ctest 參數]`（編譯警告即失敗：`FW_WARNINGS_AS_ERRORS`） |
| Linux，提交前的全部檢查 | `fw/docker/test_all.sh [--e2e] [ctest 參數]`：在 `fw-dev:humble` 內建置並跑 ctest（建置留在這個 checkout 專用的 volume，只重建改過的部分），再在主機上跑 editor 與 viewer 的 typecheck 和 unit；`--e2e` 再加上 VS Code 端對端（`test_editor.sh`） |
| Linux，反覆使用 | 常駐容器 `fwdev`（映像 `fw-dev:humble`，`fw/` 唯讀掛在 `/src`，`fw_msgs` 先建在 `/ws`）。容器內的腳本把 `/src` 複製到 `/w/src`、以 Ninja 建在 `/w/b`，再執行 `ctest --timeout 300 -j6`。容器不在時依此重建 |
| editor、viewer 單元與 VS Code 測試 | `cd fw/editor && npm test`、`cd fw/viewer && npm test`；VS Code suite 執行前要 `unset ELECTRON_RUN_AS_NODE` |
| editor、viewer 的 Linux 端對端 | `docker run --rm --shm-size=1g -v fw-editor-cache:/cache -v "$PWD":/src:ro fw-dev-editor:humble bash /src/docker/test_editor.sh --all`（在 `fw/` 下執行） |
| 手動看畫面 | 依 `fw/editor/test/manual/README.md`；兩個擴充功能一起試時 `code --extensionDevelopmentPath="$PWD/fw/editor" --extensionDevelopmentPath="$PWD/fw/viewer" <專案>` |
| 本機的基底映像 `fw-humble:<版本>` | `fw/docker/build_base.sh`（含 `.deb`、兩個 `.vsix`），`fw/docker/accept_base.sh` 驗收。發行版是 `ghcr.io/peichunhuang-1/fw-humble:<版本>`，專案預設用它；要讓專案改用本機建的，在主機設 `FW_IMAGE=fw-humble:<版本>` 再 `Dev Containers: Rebuild Container`，並清掉 `build install log` |
| `.deb` 打包與驗收 | `fw/docker/package.sh`、`fw/docker/accept.sh`（在乾淨的 `ros:humble-ros-base` 內；執行時一律指定 `--platform`） |
| 教學的範例 | 在各自的 devcontainer 內：`orb_slam3_fw` 照 A5 執行 job 評估（ATE 0.2013 m）、A6 以子圖執行一次；`diffbot_fw` 照 B6 對 `systems/diffbot_slam.graph.yaml` 執行 `fw check --target sim`。測試夾具 `ekf_nav` 的循環見 §6 |

要注意的事：

- 測試與 ctest 一律加逾時，步驟以 `&&` 串接；macOS 沒有 `timeout` 指令。
- 版本號寫在 `fw/CMakeLists.txt`、`fw/editor/package.json`、`fw/viewer/package.json`，三者必須相同，`build_base.sh` 會檢查。
- 測試失敗一次、重跑就通過時，先保留 `Testing/Temporary/LastTest.log`，再記入 §8「可能的 bug」，不要當成雜訊。
- 改了 `fw_agent` 送給 editor、viewer 的訊息欄位（`fw/tools/fw_agent.cpp`、`Container::stats_json`）時，`agent` 測試會指出與 `fw/tests/fixtures/agent_messages.json` 不同；確認是有意的修改後以 `FW_WRITE_AGENT_FIXTURE=1 ./test_agent` 重寫它，再讓 `fw/editor`、`fw/viewer` 的 `npm run test:unit` 指出 TypeScript 型別（`agent_client.ts`、`agent_stream.ts`）要跟著改的欄位。fixture 沒有涵蓋的部分：`remote_in`、`remote_out`、`calls`、`taps`、`resources`、`trees` 的元素，`Tappable.period`，框與 agent 之間的訊息，以及 TypeScript 送往 C++ 的請求。
- 長時間測試的做法見 §6「審視與長測」：以 `ekf_nav` 反覆執行「建置 → 現場執行並錄製 → 改參數 → 重播評估 → 強制終止 → 修復錄製檔」的循環，並監看各框的記憶體、執行緒與 fd。

#### 發佈

fw 與兩個範例專案都由 GitHub Actions 在推上發行 tag（`vX.Y.Z`、預發行 `vX.Y.Z-rc.N`）時發佈：`.deb`、`.vsix` 與 `SHA256SUMS` 放在各自 repo 的 GitHub Release，fw 的多架構基底映像放在 GHCR（`ghcr.io/peichunhuang-1/fw-humble:<版本>`）。步驟見 [RELEASING.md](../../../RELEASING.md)，規則與決定見 [2026-12-15-plan-release-ci.md](../2026-12-15-plan-release-ci.md)。以前在本機逐一架構建置、推到 Docker Hub、再 `docker tag` 回 `fw-humble:<版本>` 的做法已不使用：`fw new` 產生的 `FROM` 直接寫發行映像。

ui-lab 用的專案 `.deb` 也從 Release 下載：`ui-lab/lab.sh up --deb orb_slam3_fw[@<版本>]`（見 `ui-lab/README.md`）。

發行流程不含 VS Code Marketplace（`.vsix` 放在 Release 與映像裡）。手動上架 Marketplace 的做法與注意事項留在下面：

```bash
# Marketplace。.vsix 與 CPU 架構無關，用 arm64 那次的產物即可
cd fw/editor
npx vsce login <publisher>                 # 貼上 Azure DevOps 的 PAT（Organization: All accessible organizations，Scope: Marketplace › Manage）
npx vsce publish --packagePath ../build-base/arm64/fw-editor.vsix
npx vsce publish --packagePath ../build-base/arm64/fw-viewer.vsix
npx vsce show <publisher>.fw-editor        # 確認版本
```

- 第一次發佈前，要先在 https://marketplace.visualstudio.com/manage 建立 publisher。`package.json` 的 `publisher` 必須是這個 ID；目前用的 publisher 是 `fw`。換 publisher 的話擴充功能的 ID 就不再是 `fw.fw-graph-editor`，文件裡的 ID 要一起改。
- 擴充功能名稱（`package.json` 的 `name`）原為 `fw-editor`、`fw-viewer`，2026-11-23 誤在 Marketplace 上 Remove，名稱永久保留不能再用，故改為 `fw-graph-editor`、`fw-recording-viewer`；顯示名稱 `fw graph editor`、`fw recording viewer` 也一併被保留（發佈時回「display name is taken」），改為 `fw Graph Editor for ROS 2`、`fw Recording Viewer for ROS 2`。不要對已發佈的擴充功能按 Remove，要下架用 Unpublish。ID 寫死的地方：`editor/src/viewer_link.ts` 的 `VIEWER_ID`、`viewer/src/extension.ts` 的 `editorThere`，以及兩邊測試裡的 `getExtension` / `packageJSON.name`。`.vsix` 檔名未改。
- `vsce login` 之外，也可以用環境變數 `VSCE_PAT`，或加 `-p <PAT>`。
- 同一個版本號只能發佈一次。要重發，就把三處版本號一起加一，重跑 `build_base.sh`，映像也要重推。
- 目前兩個擴充功能都沒有 README，Marketplace 頁面會是空的。打包時用了 `--allow-missing-repository --skip-license`，所以也沒有 repository 與 LICENSE。

### 0.5 工作方式

每一步都依同一個流程：提出帶編號的項目與建議 → 逐點確認 → 把定案寫進本文件 → 實作 → 三個環境的測試 → 回報（指出哪些是實作時自行決定的）。尚未定義或互相矛盾的地方先提出來討論，不在實作中自行繞過。

設計上一貫的原則：

- **框架不猜。** 預設值保守；門檻與策略由使用者決定，框架提供覆寫的方式（例如 `MAX_WAIT(fw::unbounded)`），不替使用者設寬限值或自動降級。
- **使用者是工程師。** 清楚的警示加上「去改程式」是可以接受的答案。
- **第三方函式庫的不當行為在 block 的包裝層改掉**，不只靠文件提醒（§5）。
- **分層要乾淨。** 例如 `fw::File` 是資源，不是各演算法各自處理的檔案邏輯。
- **一開始就用對的資料結構。** 可避免的低效率不算「設計決定」。

程式碼的註解、錯誤訊息與警示一律使用英文，設計文件使用中文（附錄 D）。

錯誤回報的慣例（2026-11-16 定案；既有程式已照此分，新程式碼照做）：

| 情況 | 寫法 |
|---|---|
| 解析與設定期的錯誤、呼叫端寫錯（不存在的 port、在不允許的地方呼叫） | 丟例外 |
| 執行期會正常失敗的操作（檔案 I/O、系統呼叫、權限） | 回傳 `std::string`：空字串代表成功，否則是原因；結果走參考參數（例如 `atomic_write`、`restore_backup`、`abi_mismatch`） |
| 純判斷 | 回傳 `bool` |
| 熱路徑（排程、收送訊息） | 自己不丟例外，只接使用者 handler 丟出的 |

例外只用在不該發生的事，不當成正常流程的回傳值：沒丟時幾乎沒有成本，丟的時候是微秒級而且時間不固定。建構子與第三方函式庫（yaml-cpp、`std::sto*`）只能丟例外，所以每個執行緒的進入點都要接住（`AgentLink` 的連線執行緒曾因此讓行程框結束）。

### 0.6 實作時容易踩到的地方

| 情況 | 說明 |
|---|---|
| GCC 11 | 捕捉變數的巢狀泛型 lambda 會造成編譯器內部錯誤；改用多載的函式樣板 |
| Linux 的 `--as-needed` | 沒有任何符號被引用的函式庫會被丟掉（`fw_graph` 曾因此消失），所以有 `fw::register_config_source()` |
| Humble 的 callback group | 要在節點加入 executor 之前建立，節點 spin 期間不可銷毀 |
| `FW_DETAIL_REGISTER` | 樣板引數含逗號時要多包一層括號 |
| 升 ABI 版本 | plugin 與手動測試用的範例（`build/manual_sample`）要重建並重新安裝，否則 `fw check` 失敗 |
| 修改 `fw_msgs` 的 `.msg` | `fwdev` 內要重新複製 `/ws/src/fw_msgs` 並以 colcon 重建 |
| editor、viewer 的 `.vscodeignore` | 是允許清單；`dist/` 下新增的檔案要加進去（`build_base.sh` 會檢查） |
| React Flow | 選取交給 React Flow 管理（受控的 `selected` 會無限迴圈）；重新排版時保留 `measured`；`nodesDraggable={false}` 會吃掉雙擊 |
| mcap 的位元組 | Linux 與 macOS 的 zstd 版本不同，壓縮後不相同；比對解壓後的內容。Attachment 要設定 `logTime` / `createTime` |
| 框架的 tick 時間 | 以系統時鐘標記；測試中供 `--at` 使用的資料時間戳記也要用系統時鐘 |
| 新增範例 block | `fw/tests/check_manifest_ros.py` 的清單要一併更新 |
| Humble 的 `ros2 launch` | 只有 SIGINT 會依序停止子行程；SIGTERM 會留下所有框（§5「`fw launch` 的停止」） |
| GitNexus | 索引過舊時 impact 的結果沒有檔名與種類（`type: ""`），風險一律偏高：先 `node .gitnexus/run.cjs analyze --index-only` 再看。`rename` 只在 MCP 有（CLI 沒有），C++ 只改得到定義，宣告與呼叫以文字搜尋補上。標頭只索引 `.hpp` / `.hh` / `.hxx`，`.inl` 不在索引內 |
| macOS 的檔案系統不分大小寫 | 只改大小寫的改名（`ekf/` → `Ekf/`）git 不會察覺，索引留著舊名；Linux 上取出的就是舊名。改名要用 `git mv` 分兩步，或 `git rm --cached` 後重新 `git add` |

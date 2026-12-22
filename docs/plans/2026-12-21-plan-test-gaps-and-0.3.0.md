# 計劃：補上沒測的、0.3.0 的 PR 與預發布（2026-12-21）

> 狀態：進行中。順序依使用者的指示：先 fw_sim 的 CI，再 PR 與預發布，最後補測其餘沒測的。有些測試要等 PR 或發布才做得了（release.yml、arm64、範例專案、升級路徑），所以放在後面。

## 起點

- fw：分支 `test/isaac-stages-in-ctest` 在 `origin/main` 之上 18 個 commit，含 assets-root（F0–F3）、Cyclone DDS 預設、Isaac 的六個階段進 ctest、s7 的兩個測試 race 與停止值時間戳的修正。版本仍是 0.2.1。都沒 push。
- fw_sim：本機 `main` 比 `origin/main` 多 45 個 commit（S0–S2、lidar、Cyclone、start 的 log），分支 `fix/checks-clean` 再 5 個（pip 安裝、ruff、pyright、3.9）。沒有 CI、沒有 tag。
- 範例專案 diffbot_fw、orb_slam3_fw：各有 `chore/fixed-assets-root` 一個 commit，等 fw 的預發布。

## 1. fw_sim 的 CI

fw_sim 的 lint 與型別檢查漂掉（ruff 21 個錯、format 從沒乾淨過、pyright 217 個錯）、pip 安裝壞掉、3.9 上 `RayPattern` 一 import 就錯，都是因為沒有 CI。分支 `ci/github-actions`（在 `fix/checks-clean` 之上）。

| Job | 跑什麼 | 備註 |
|---|---|---|
| checks | `scripts/check.sh`：TS typecheck、eslint、prettier、單元測試（含 mock e2e），Python 單元測試、ruff、pyright | `CI` 有設時，少了 ruff 或 pyright 是錯，不是略過 |
| python 3.9 | `requires-python >= 3.9`：在 3.9 安裝、import 每個模組、跑單元測試 | 這次的 `Union` 錯就在這裡被抓到 |
| contract | `tests/check_contract.py` 對 fw 的 `sim-protocol.md`（中英），也比對 `shared/constants.ts` 的 robots 根目錄與主機資產資料夾 | fw 的 ref 是 workflow 的 `FW_REF`；fw 的 PR 合併前是它的分支，合併後改回 `main` |
| peers | `tests/check_peers.sh`（見 3 的 #7） | |
| mujoco e2e | `npm run test:mujoco-e2e`，`MUJOCO_GL=osmesa`，CPU | |
| ~~vscode~~ | `tests/test_vscode.sh`（真的 VS Code） | **不在 CI**：它要一個 Isaac 世界；在 runner 上 18 項過 7 項、11 項 `no-image`。本機跑（fw_sim 的 CONTRIBUTING.md） |
| fw-robots | `tests/check_fw_robots.sh`（見 3 的 #8） | 2026-12-22 加 |

1 的程式在 fw_sim 分支 `ci/github-actions`（2026-12-21）：本機照 CI 的方式跑過 checks（TS 102、Python 186、ruff、pyright 0 錯）、3.9（186 項，46 項略過）、乾淨容器裡的 MuJoCo e2e（osmesa）、contract、peers。

不在 CI：Isaac（要 GPU，本機 `tests/check_fw_sim.sh` 與 fw 的 `isaac_smoke.sh`）、Genesis（映像 18 GB，超過 runner 的磁碟；把這次手動的 smoke 收成 `tests/check_genesis.sh`，本機跑）、macOS/Metal（沒有 Mac）。這些寫進 fw_sim 的貢獻文件：哪些 CI 跑、哪些本機跑、什麼時候該跑。

GitHub 上要使用者做的：fw_sim 的 `main` 加 ruleset，要求 `ci` 通過才能合併（同 fw 的 RELEASING「Once」第 6 項）。

## 2. PR 與預發布

1. **fw_sim PR**：本機 `main` 的 45 個 commit + `fix/checks-clean` + CI，一個 PR 到 `main`。CI 綠了由使用者合併。
2. **fw PR（功能）**：`test/isaac-stages-in-ctest` 一個 PR。它動到 `fw/docker/`、RMW、sim 協定，所以合併前在分支上跑完整的 CI（`gh workflow run ci.yml --ref <branch>`：arm64、範例專案），並對 `release.yml` 做 dry run（它加了 fw-host）。合併前 `fw/docker/stress.sh` 全部通過。
3. **fw PR（版本）**：`fw/docker/bump_version.sh 0.3.0`（minor：機器人根目錄、RMW 預設、sim 協定都變了），fw-host 的版本照 RELEASING 手動決定。合併後等 `main` 的 CI（含 arm64 與範例）綠。
4. **tag `v0.3.0-rc.1`**：使用者推（tag 只有使用者能建，RELEASING）。之後看 Actions > release。
5. **範例專案**：先合併它們的 `chore/fixed-assets-root`，再各自 bump-fw 到 `0.3.0-rc.1`，出 `-rc`。fw 的 submodule 等兩邊的正式版。

合併由使用者做，tag 由使用者推或明說要 Claude 推；PR、分支、CI 的觸發與監看由 Claude 做。

進度（2026-12-22）：1–4 完成。fw_sim #1、fw #26、#27 已合併，`main` 的 CI 全綠（arm64、範例在內），`v0.3.0-rc.1` 在 `e4b88e7`，已發布。5：diffbot_fw #6、orb_slam3_fw #8 等合併（從 GitHub 的 `main` 開新分支；兩個本機的 `chore/fixed-assets-root` 不再用）。

## 3. 補測

| # | 沒測的 | 怎麼測 | 依賴 |
|---|---|---|---|
| 1 | fw-host 的完整流程（New project → docker pull → `fw new`） | **已做（2026-12-22）**：[ui-lab/findings/09](../../ui-lab/findings/09-host-new-upgrade.md)，對 `0.3.0-rc.1` 的發布檔；找到的三個問題已修，在 rc.2 | rc.1 |
| 2 | 0.2 → 0.3 的升級（`fw robots migrate` 在真的舊專案上） | **已做（2026-12-22）**：`ACCEPT_FROM=<0.2.1 映像> fw/docker/accept_base.sh <rc.1 映像>`：舊映像建專案並 build，改 `FROM`、migrate（另一個專案有自己的 `/robots` 與別的 mount）、舊 build 直接跑、重建後整套驗收。通過；release.yml 也跑（從最新的前一個正式版）。`FW_ABI_VERSION` 兩版都是 13，abidiff 相容，所以舊 build 是 `ok` | rc.1 |
| 3 | 範例專案在 0.3 的 base 上 | **已做**：分支 CI 的 examples job；升到 rc.1 的 PR：diffbot_fw #6（migrate 改的 devcontainer）、orb_slam3_fw #8 | 2.2 |
| 4 | arm64 + Cyclone | **已做**：`main` 的 arm64 job、rc.1 的 arm64 建置與驗收 | 2.2 |
| 5 | release.yml 帶 fw-host | **已做**：dry run 與 rc.1；Release 有 `fw-host-0.1.0.vsix` | 2.2 |
| 6 | fw_sim 的常數對 fw | **已做**：`check_contract.py` 也讀 `shared/constants.ts` 的 `ROBOTS_ROOT`、`HOST_ASSETS_REL` 對文件（fw 的測試把文件對 `sim_protocol.hpp`） | 1 |
| 7 | `sim-protocol.md` 的 Cyclone peers 設定（沒有 multicast 的網路） | **已做（2026-12-21）**：fw_sim `tests/check_peers.sh`，mock 世界與 `check_world.py` 在兩個容器、Cyclone 關掉 multicast：有 multicast 找得到（對照）、沒有 peers 找不到、兩邊設 peers 找得到；進 CI | — |
| 8 | 兩邊一起：fw_sim 加機器人，fw 容器在 `/robots` 看到 | **已做（2026-12-22）**：fw_sim `tests/check_fw_robots.sh`：擴充功能自己的 `importAsset` 匯入 rover，`fw new` 的 devcontainer 掛載，`fw robots list` 看到它（valid、commit 相同）、唯讀、圖以 `/robots/rover` 引用它通過 `fw check`；進 fw_sim 的 CI | rc.1（0.2.1 的映像沒有 `fw robots`） |
| 9 | quickstart 的指令沒有測試跑；它的 check_world 範例用的是 Fast DDS | **已做（2026-12-21）**：改用 `ros_client_image.sh`（Cyclone），照文件對 Isaac 測試世界跑：OK；pip 安裝由 CI 的 3.9 job 照文件跑 | — |
| 10 | Python 3.9 | **已做**：CI（1），`check_imports.py` 在修正前的 3.9 上失敗 | 1 |
| 11 | Genesis 沒有 repo 內的 e2e | **已做**：`tests/check_genesis.sh`（與 MuJoCo 同一個測試），本機 GPU 通過（41 s） | — |
| 12 | bench_world 的 RTF 最低 0.152 | **查過（2026-12-21）**：重跑兩次（共 65 秒，含當時的順序：ROS 客戶端連上又離開），最低 0.982，是開始後的第一秒。沒重現，可能是當時同機的負載；`bench_world.py` 改為印出最慢那一秒在什麼時候 | — |

不測：macOS/Metal（沒有 Mac）；Fast DDS 對 Cyclone 的確定性 ctest（已決定不做）。

不是測試、但還沒做的計劃項：assets-root 計劃的選填欄位 `world_dir`、`robot_git_commit`。不進 0.3.0，留在那份計劃。

## 清理（2026-12-21 做過的）

刪掉的：fw 的 `fw-rmw` worktree 與分支 `test/other-rmw`（它的兩個 commit 已在分支上，內容相同）；fw_sim 已合進 `main` 的三個分支與 `fw_sim-main` worktree；沒有任何版本會用到的舊 `fw-sim-mujoco`、`fw-sim-genesis` 映像（雜湊不是任何分支的 Dockerfile 與 requirements）、Fast DDS 重現用的映像；volume `fw-isaac-ctest`、`fw-test-ci-tidy`（沒有 checkout 用它們）。

留著、發布後再刪：`fw-dev:humble-cyclone`、`fw-dev-editor:humble-cyclone`（Cyclone 的 dev 映像，`main` 合併前測試用）、`python:3.9-slim`（CI 的 3.9 job 綠了以後）。

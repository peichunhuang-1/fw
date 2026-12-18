# 二進位發行、版本與 CI/CD（fw、diffbot_fw、orb_slam3_fw）

> 狀態：2026-12-15 定案（與使用者逐項確認），2026-12-18 完成：fw `v0.2.0`、diffbot_fw 與 orb_slam3_fw `v0.1.0` 已發佈，fw 的 submodule 指向兩者的 `v0.1.0`。規則以本檔 §3 為準，框架計畫 §5「發布形式」（[05-cross-cutting.md](framework/05-cross-cutting.md)）摘要並指向這裡。維護者的操作步驟在 [RELEASING.md](../../RELEASING.md)。這件事的目的是讓 ui-lab 能以發行版測試（`lab.sh up --deb`），CI 是附帶的成果。

## 1. 背景

- 所有二進位都在開發者的機器上手動產生：`fw/docker/build_base.sh` 建出本機映像 `fw-humble:<版本>`（單一架構）、`.deb` 與 `.vsix`；專案以 `fw pack` 打包，`.devcontainer/Dockerfile` 寫 `FROM fw-humble:0.1.0`，只有自己建過 fw 的機器才有這個名稱。
- fw 在多次 ABI 變更中都維持 `0.1.0`，同一個版本號已不代表同一份東西。三個 repo 都沒有 CI。
- ui-lab 任務 08 需要「orb_slam3_fw 的 `.deb`」，目前沒有可取得的地方。

## 2. 決定

| 項目 | 決定 |
|---|---|
| CI/CD | GitHub Actions；產物放 GitHub Releases（`.deb`、`.vsix`）與 GHCR（映像）。GitLab 評估後不採用：GitLab.com 免費方案把 artifacts、registry、packages 都算進每個 namespace 的 10 GiB，Debian registry 仍是實驗功能 |
| 觸發 | 只有發行 tag 會發佈：`vX.Y.Z`、預發行 `vX.Y.Z-rc.N`；commit 與 PR 只跑檢查 |
| repo 可見度 | 三個都先維持私有；所有需要認證的地方都設計成可選，日後公開不必改流程 |
| repo 關係 | 各自發行（獨立 tag 與 Release）；專案以 `.devcontainer/Dockerfile` 的 `FROM` 釘住 fw 的確切版本；fw 的 submodule 指標是一起發行過的組合 |
| 專案 `.deb` 對 fw 的相依 | 同一次版內的範圍：`fw-humble (>= <建置時的 fw>), fw-humble (<< <下一個次版>~)`，取代原本的精確釘選 |
| 專案映像 | 暫不發行；只發 `.deb` |
| 第一個版本 | `v0.2.0`（先 `v0.2.0-rc.1`） |
| runner | 預設 GitHub 代管；工作的 `runs-on` 讀 repo 變數 `RUNNER_AMD64`／`RUNNER_ARM64`，換成自架 runner 不必改 workflow |
| 讀取其他 repo 的憑證 | fine-grained PAT（只讀兩個專案 repo 的 Contents），存為 fw 的 secret `EXAMPLES_TOKEN`；日後要自動開 bump PR 時改用 GitHub App |
| ABI 檢查 | 修補版的 `abidiff` 檢查一開始就嚴格（不相容即失敗） |
| CI 預算 | PR 只跑 amd64；`main` 與 tag 跑兩種架構；artifacts 保留 1–3 天（免費方案的 artifacts 與 Packages 共用 500 MB；Release 檔案與 GHCR 映像不計入） |

## 3. 規則

1. **版本來源**：fw 為 `fw/CMakeLists.txt` 的 `project(fw VERSION X.Y.Z)`，editor 與 viewer 的 `package.json` 必須相同（`fw/docker/version.sh` 檢查）；專案為 `package.xml` 的 `<version>`。tag 的 `X.Y.Z` 與來源不同時，發行失敗。
2. **預發行**：tag `vX.Y.Z-rc.N`，Debian 版本 `X.Y.Z~rc.N`（排在 `X.Y.Z` 之前），映像 tag `X.Y.Z-rc.N`，Release 標為 pre-release。檔名裡的 `~` 寫成 `-`。
3. **相容規則（0.x 期間）**：修補版不改 ABI 與 block 用到的 API；任何不相容都進新的次版。強制點：`bump_version.sh` 與 `release.yml` 比對 `FW_ABI_VERSION` 與 `vX.Y.0`，`abi_check.sh`（`abidiff`）比對函式庫。
4. **專案 `.deb` 的相依**：下限取已安裝 `fw-humble` 套件的版本（`dpkg-query`；不是以套件安裝時取 `FW_VERSION`），上限 `<< X.(Y+1)~`（`~` 讓下一個次版的預發行版也被排除）。`fw pack --verify` 檢查兩端。
5. **映像名稱**：發行映像 `ghcr.io/peichunhuang-1/fw-humble:<版本>`（CMake `FW_IMAGE_REPO`、`FW_IMAGE_TAG`；`fw new` 寫入專案的 `FROM`，editor 的 `fw.baseImage` 預設亦同）；本機建置仍是 `fw-humble:<版本>`。專案的 `Dockerfile` 以 `ARG FW_IMAGE` + `FROM ${FW_IMAGE:-<發行映像>}` 讓主機的 `FW_IMAGE` 改用本機建置，不必改檔。
6. **發行前的閘門**（`release.yml`，全部通過才推映像與建 Release）：tag 在 `main` 上、版本尚未發佈、ABI（修補版）、`accept.sh`（乾淨 ROS 2 Humble 安裝 `.deb`）、`accept_base.sh`（映像作為專案的開發容器）、compat（該次版已發行的專案 `.deb` 裝到新 fw 上，`fw packages` 為 ok、`fw check` 其安裝的圖）。
7. **專案的檢查**統一由 fw 安裝的 `/opt/fw/share/fw/project_ci.sh` 執行（colcon build、colcon test、`fw check`、可選 `fw pack --verify`），所以專案以它所釘選的 fw 的方式受檢。帶 CTest 標籤 `gpu` 的測試在 CI 中略過（`--gpu` 才跑）。
8. 已發佈的版本不重發；Release 開啟 immutable，先建 draft、檔案到齊後才發佈。

## 4. 檔案

| 位置 | 內容 |
|---|---|
| `fw/docker/version.sh` | 版本（檢查三處一致）、`--tag`（CI 用：deb／image 版本）、`--abi [ref]` |
| `fw/docker/bump_version.sh` | 設定新版本；ABI 變了就拒絕修補版 |
| `fw/docker/package.sh` | `FW_DEB_VERSION`（預發行），以 `FW_IMAGE_TAG` 建置 |
| `fw/docker/package_vsix.sh`、`base_context.sh` | 自 `build_base.sh` 抽出；本機與 CI 共用 |
| `fw/docker/ci_dev_image.sh` | CI 的 fw-dev：`ghcr.io/<owner>/fw-dev:humble-<Dockerfile 雜湊>-<arch>`，拉取或建置 |
| `fw/docker/ci_examples.sh` | 兩個範例專案在指定 fw 映像上的建置與測試 |
| `fw/docker/compat.sh`、`abi_check.sh` | 發行閘門 |
| `fw/tools/project_ci.sh` | 安裝為 `/opt/fw/share/fw/project_ci.sh` |
| `fw/tools/fw/pack.cpp` | 相依範圍（`fw_pin`）與 `--verify` |
| `.github/workflows/ci.yml`、`release.yml` | fw 的 CI 與發行 |
| 專案的 `.github/workflows/ci.yml`、`release.yml`、`bump-fw.yml` | 專案的 CI、發行、移動 fw 釘選 |
| `RELEASING.md` | 維護者步驟與一次性的 GitHub 設定 |

## 5. 階段與進度

| 階段 | 內容 | 狀態 |
|---|---|---|
| 1 | 腳本重整、`fw pack` 相依範圍、映像名稱、`versioning.md`／`tools-agent.md`（中英） | 完成（2026-12-15） |
| 2 | fw `ci.yml` | 完成；PR 與 `main` 上實跑 |
| 3 | fw `release.yml` | 完成；`v0.2.0-rc.2`、`v0.2.0` 發佈（rc.1 在發佈前失敗，未發佈） |
| 4 | 兩個專案（`FW_IMAGE`、workflows、orb 的 `gpu` 標籤） | 完成；兩者釘選 fw `0.2.0`，`v0.1.0-rc.2`、`v0.1.0` 發佈 |
| 5 | 文件（A0、b1、debugging）、`RELEASING.md`、本檔；之後寫回框架計畫 §5 | 完成（§5 與框架計畫 README 的「發佈」於 2026-12-18 更新） |
| 6 | ui-lab `lab.sh up --deb <name>[@<版本>]` 由 Release 下載（任務 08） | 完成（PR #14）；下載已對真的 GitHub 驗證，裝進 ui-lab 容器的整段尚未跑過 |

## 6. 驗證紀錄（2026-12-15，本機 amd64）

- `fw_new`、`fw_pack` 測試通過；`fw pack` 產生 `Depends: fw-humble (>= 0.1.0), fw-humble (<< 0.2~), …`。
- 以假套件驗證 apt：0.2.1 建置的專案 `.deb` 在 fw 0.2.0、0.3.0~rc.1、0.3.0 上被拒，在 0.2.1、0.2.2 上可安裝。
- 重整後的 `build_base.sh` 建出映像，`accept_base.sh` 為 `ACCEPTED`；`fw new` 產生 `FROM ${FW_IMAGE:-ghcr.io/peichunhuang-1/fw-humble:0.1.0}`。
- `bump_version.sh`：ABI 改變後拒絕 `0.2.1`、接受 `0.3.0`。`abi_check.sh`：增加符號通過、移除符號失敗。
- `ci_examples.sh`：diffbot_fw 通過；`project_ci.sh --pack` 打包 diffbot_fw，`compat.sh` 安裝後 `ok`、圖檢查通過。
- editor 單元測試 221 項通過；兩個 repo 的 workflows 通過 actionlint，腳本通過 shellcheck。
- **已修正**（orb_slam3_fw 的 PR，`v0.1.0` 之前）：orb_slam3_fw 在 amd64 上曾有 3 項測試失敗，與本變更無關，屬專案本身：`types_so3_test`（`|RtR - I|` 為 1.11e-15，門檻 `< 1e-15`）、`orb_matcher_epipolar_test`（match() 在暖機後仍配置記憶體）、`orb_local_mapping_imu_init_test`（`viba2: gba points (relative): 0.307 > 0.01`）。修好之前，fw 的 `examples` 工作與 orb 的 amd64 CI 會失敗。

## 7. 尚未做的（2026-12-18）

- ui-lab：`lab.sh up --deb orb_slam3_fw` 把下載的 `.deb` 裝進 ui-lab 容器的整段尚未跑過（任務 08 時會用到）。
- 兩個專案的 `bump-fw.yml` 從未執行過；過去移動釘選都是手動改。fw 升次版前先手動觸發一次。
- `release.yml` 的防護（tag 與版本不符、tag 不在 `main`、修補版改了 ABI、版本已存在）沒有以測試用的 tag 實際驗證過；`bump_version.sh`、`abi_check.sh` 只在本機驗過。
- 分支保護與 rulesets 在免費方案的私有 repo 無法使用（API 回 403），`RELEASING.md` 的第 6 步目前做不到；`main` 必須過 CI、只有維護者能推 `v*` tag 都只靠自律。
- `fw/tools/project_ci.sh` 的 `rosdep update` 沒有重試（apt、`docker pull` 已有）。
- `threads` 測試在 CI 偶發失敗（[06-reviews-and-todo.md](framework/06-reviews-and-todo.md)），macOS 的 `task_threads` 待查證。
- fw 沒有 LICENSE；兩個專案是 GPL-3.0-only，orb 的 `.deb` 含 ORBvoc。公開前要決定。
- 以後：fw 發行後自動開專案的 bump PR（PAT 或 GitHub App）、簽章的 apt repo、orb 的開發映像、執行用映像、Marketplace／Open VSX、1.0 之後以主版號表示不相容。

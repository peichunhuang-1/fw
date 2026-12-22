# 設計與分期計畫：機器人與世界的固定根目錄

> 狀態：2026-12-21 **定案**；**已實作，待合併與發行**（2026-12-21）：`fw` 端 F0–F3 在分支 `feat/assets-root`，`fw_sim` 端 S0–S2 在 `fw_sim` 的分支 `feat/fixed-assets-root`，兩個範例專案的 `chore/fixed-assets-root` 跟著改；`fw` 升到 `0.3.0` 並發行後，範例專案再更新 `FROM` 與 submodule（[RELEASING.md](../../RELEASING.md)）。對應 [2026-12-20 中長期計畫](2026-12-20-plan-roadmap.md) 第 2 組。已完成 `fw` 與 `../fw_sim` 雙邊程式碼探查，所有設計決策皆已由使用者逐點確認。依 [RELEASING.md](../../RELEASING.md)，`fw` 端變更歸屬下一個 minor 版本（`0.3.0`）。

## 1. 定案摘要與核心分工

### 1.1 定案決策總表

| 項目 | 定案內容 |
|---|---|
| **責任邊界** | **`fw` 只讀不管（Read-only consumer）**；**`fw_sim` 全權管理與修改所有機器人與世界資產**。`fw` 不檢查 world、不寫入 `/robots`、不在編輯器做資產管理面板。 |
| **主機固定根目錄** | **`~/.local/share/fw/assets/`**，下分 `robots/` 與 `worlds/`（不與 `FW_RUNTIME_DIR` 的 `~/.local/share/fw/<pkg>` 撞名；測試／CI 可用 `FW_ASSETS_DIR` 覆寫）。 |
| **`fw` 容器掛載** | 僅將 `~/.local/share/fw/assets/robots` 以 **`readonly`** 掛載至 **`/robots`**，不掛載 `/worlds`。`initializeCommand` 預先建立主機 `robots/` 與 `worlds/` 並確保 `o+rx` 權限（供 Isaac Sim UID 1234 讀取）。 |
| **`fw_sim` 安裝範圍** | 經查證 `../fw_sim/extension/package.json`（純 TypeScript、僅相依 `yaml`、支援 `isaac \| genesis \| mujoco \| mock \| remote`），`fw_sim` 可安裝在任意電腦上管理資產，僅實際啟動 GPU 模擬器需要對應硬體。 |
| **本機安裝流程與 `fw-host`** | 新增極薄、與 `fw` 版本完全解耦的本機擴充功能 **`fw-host.vsix`**（`extensionKind: ["workspace", "ui"]`），負責管理多版本 `fw`、`fw: New project` 與升級專案版本，**本機從此不再需要安裝 `fw-editor.vsix`**（容器內自動安裝同版 `fw-editor` / `fw-viewer`）。 |
| **版控與 Git LFS** | `fw_sim` 強制依賴 `git` 與 `git-lfs`（`fw-humble` 映像不需要 `git-lfs`）。本機資料夾匯入時若自身無 `.git`，強制 `git init -b main` + 自動 `git lfs install --local` + 預設 `.gitattributes` + 自動 initial commit。GitHub / GitLab 免費方案預設皆開啟 LFS（無須進後台設定）。 |
| **平台優先序** | **Linux 優先**，保留 **macOS** 支援（POSIX `sh` / `$HOME` 皆自然相容）；不考量 Windows 主機。 |

### 1.2 雙邊分工表

| 面向 | `fw`（容器內／框架端） | `fw_sim`（主機端／模擬器端） |
|---|---|---|
| **主機目錄** | 唯讀 `~/.local/share/fw/assets/robots` | 讀寫 `~/.local/share/fw/assets/{robots,worlds}` |
| **容器內掛載** | `/robots`（`readonly`） | `/robots`（`readonly`）、單一開啟的世界掛載至 `/scene`（沿用既有 `IN_CONTAINER.scene`） |
| **格式驗證** | 沿用既有 `robot.yaml` 檢查（`fw::parse_robot_file`），**不檢查 world** | 完整驗證 `robot.yaml`（`FW_ROBOT = 1`）與 `world.yaml`（既有 `FW_WORLD_SUPPORTED = [1, 2]`） |
| **UI 介面** | 圖畫布 Robot 節點移除 `Set robots root…` / `robots root: not set`；舊容器未掛載時顯示警告與一鍵升級 `.devcontainer` | 主機端提供完整 Robots & Worlds 資產管理介面：Clone、本機匯入、版控、Fetch、刪除 |

---

## 2. 雙邊現況探查紀錄

### 2.1 `fw` 現況

| 模組 | 檔案 | 現況 |
|---|---|---|
| 協定常數 | [sim_protocol.hpp](../../fw/include/fw/sim_protocol.hpp)、[fw_sim_mock.py](../../fw/tools/fw_sim_mock.py)、[robots_root.ts](../../fw/editor/src/robots_root.ts) | 定義 `robots_root = "/robots"`；[check_sim_protocol.py](../../fw/tests/check_sim_protocol.py) 與 [unit.ts](../../fw/editor/test/unit.ts) 驗證 C++ / Python / TS / 中英 `sim-protocol.md` 同步 |
| 開發容器範本 | [devcontainer.json.in](../../fw/tools/templates/new/devcontainer.json.in)、[new.cpp](../../fw/tools/fw/new.cpp) | 無 `initializeCommand`、`mounts` 行預設被註解；`diffbot_fw` 同此範本；`orb_slam3_fw` 使用 [compose.yaml](../../fw/examples/orb_slam3_fw/.devcontainer/compose.yaml) + [detect_gpu.sh](../../fw/examples/orb_slam3_fw/.devcontainer/detect_gpu.sh) |
| 機器人解析 | [graph_file.cpp](../../fw/src/graph_file.cpp#L1160-L1220)、[robot_file.cpp](../../fw/src/robot_file.cpp)、[robot_plugin.cpp](../../fw/src/robot_plugin.cpp) | 支援相對路徑（`../robots/diffbot`）與 `/robots/<kind>`；`/robots` 下強制資料夾名稱等於 `robot.yaml` 的 `name:`（`[a-z0-9_]+`）；`robot://` 嚴格唯讀 |
| CLI | [robots.cpp](../../fw/tools/fw/robots.cpp)、[doctor.cpp](../../fw/tools/fw/doctor.cpp)、[main.cpp](../../fw/tools/fw/main.cpp) | 僅 `fw robots root [<host folder> \| --json]`，以字串比對改寫 `devcontainer.json`；[check_commands_doc.py](../../fw/tests/check_commands_doc.py) 強制 CLI、usage 與中英 `commands.md` 一致 |
| 編輯器與建專案 | [graph_editor.ts](../../fw/editor/src/graph_editor.ts#L1456-L1626)、[world.tsx](../../fw/editor/webview/graph/world.tsx)、[new_project.ts](../../fw/editor/src/new_project.ts)、[project_create.ts](../../fw/editor/src/project_create.ts) | `fw-graph-editor` 為 `extensionKind: ["workspace"]`。目前本機為了 `fw: New project` 必須安裝整份 `fw-editor.vsix`（[a0-start.md](../../fw/docs/example/a0-start.md)）；畫布 Robot 節點顯示 `robots root: not set` 與 `Set robots root…` |

### 2.2 `../fw_sim` 現況（2026-12-21 實查）

| 模組 | 檔案（`../fw_sim/`） | 現況與關鍵發現 |
|---|---|---|
| 跨平台擴充功能 | `extension/package.json` | 純 TypeScript（僅 `yaml` 執行期相依），支援 `isaac \| genesis \| mujoco \| mock \| remote`，可裝於任意 Linux / macOS 電腦。目前 `extensionKind: ["workspace"]`（跑在本機 VS Code 視窗時即在本機執行，直接存取主機檔案系統與原生 OS 對話框） |
| 既有 `robotsRoot` | `extension/src/settings.ts`、`extension/src/robot_root.ts`、`extension/src/docker.ts` | 目前透過設定 `fwSim.robotsRoot`（預設空字串）指定主機資料夾並唯讀掛載至 `/robots`。**關鍵細節**：`checkReadable()` 檢查目錄與檔案對「其他使用者」可讀（`chmod o+rx`、`chmod -R o+rX`），因為 Isaac Sim 容器以 UID `1234` 執行！ |
| 既有 `world.yaml` 契約 | `extension/src/shared/constants.ts`、`extension/src/world/schema.ts` | 已完整定義：`WORLD_FILE = "world.yaml"`、`FW_WORLD_SUPPORTED = [1, 2]`、`NAME = /^[a-z0-9_]+$/`，頂層鍵含 `fw_world`、`name`、`physics_dt`、`geo_origin`、`ground`、`light`、`libraries`、`objects`、`robots`、`views`、`layout`。開啟世界時由 `docker.ts` 將該世界資料夾唯讀掛載至 `/scene`（`IN_CONTAINER.scene`） |
| 既有 3D 物件庫 | `extension/src/assets/store.ts`、`extension/src/assets/installer.ts` | 已有全域 3D 物件庫（props/furniture），預設位於 `~/.local/share/fw_sim/libraries`，唯讀掛載至 `/assets/global`，並已實作 `installFromGit` / `updateLibrary` / `uninstallLibrary`。與本計畫的「世界（`worlds/`）與機器人（`robots/`）」概念不同，兩者互不衝突 |

---

## 3. 固定根目錄與掛載設計

### 3.1 主機固定路徑與目錄結構

```text
~/.local/share/fw/assets/
├── robots/
│   ├── diffbot/          # 獨立 git repo；robot.yaml (fw_robot: 1, name: diffbot) + 自動 Git LFS
│   └── rover/            # 獨立 git repo；robot.yaml (fw_robot: 1, name: rover) + 自動 Git LFS
└── worlds/
    └── warehouse/        # 獨立 git repo；world.yaml (fw_world: 1|2, name: warehouse) + 自動 Git LFS
```

- **權限規則（對齊 Isaac Sim UID 1234）**：`robots/`、`worlds/` 目錄本身須具 `o+rx`（`0755`），其下每個機器人與世界資料夾須具 `o+rX`；`initializeCommand` 與 `fw_sim` 匯入／clone 時自動設定，避免使用者手動跑 `chmod`。
- **磁碟空間覆寫**：若系統碟空間不足，使用者可在主機將 `~/.local/share/fw/assets` symlink 至大容量硬碟；測試與 CI 使用環境變數 `FW_ASSETS_DIR` 覆寫。

### 3.2 協定常數（SSOT）

```cpp
// fw/include/fw/sim_protocol.hpp
inline constexpr const char* robots_root = "/robots";
inline constexpr const char* host_assets_rel = ".local/share/fw/assets";
```

- `fw/tools/fw_sim_mock.py`、`fw/editor/src/robots_root.ts`、`fw/tests/check_sim_protocol.py`、`fw/editor/test/unit.ts` 與中英 `sim-protocol.md` 同步比對這組常數。

### 3.3 `fw` 開發容器範本與路徑解析

**`fw/tools/templates/new/devcontainer.json.in`**（僅唯讀掛載 `/robots`，Linux 優先、POSIX 相容 macOS）：

```jsonc
{
  "name": "@NAME@",
  // FW_IMAGE: the base image instead of fw's release that Dockerfile names (a fw built on this machine); unset, the release
  "build": { "dockerfile": "Dockerfile", "args": { "FW_IMAGE": "${localEnv:FW_IMAGE}" } },
  "remoteUser": "fw",
  // Ensure the shared robots/worlds folders exist on the host (readable by simulator containers) before Docker mounts /robots.
  "initializeCommand": "mkdir -p \"${localEnv:HOME}/@HOST_ASSETS@/robots\" \"${localEnv:HOME}/@HOST_ASSETS@/worlds\" && chmod o+rx \"${localEnv:HOME}/@HOST_ASSETS@/robots\" \"${localEnv:HOME}/@HOST_ASSETS@/worlds\"",
  "runArgs": [
    // Add this robot's devices here, for example "--device=/dev/ttyUSB0"
    "--network=host",
    "--ipc=host",
    "--cap-add=SYS_NICE",
    "--ulimit=rtprio=99"
  ],
  "mounts": [
    "source=${localEnv:HOME}/@HOST_ASSETS@/robots,target=@ROBOTS@,type=bind,readonly"
  ],
  "customizations": { "vscode": { "extensions": ["/usr/local/share/fw/fw-editor.vsix", "/usr/local/share/fw/fw-viewer.vsix", "anthropic.claude-code"] } }
}
```

**`compose.yaml` 專案（如 `orb_slam3_fw`）**：
- `.devcontainer/detect_gpu.sh` 補上建立與 `chmod o+rx` 主機目錄（`mkdir -p "$HOME/.local/share/fw/assets/robots" "$HOME/.local/share/fw/assets/worlds" && chmod o+rx ...`）。
- `.devcontainer/compose.yaml` 的 `volumes:` 加上 `- ${HOME}/.local/share/fw/assets/robots:/robots:ro`。

**`fw` 讀取 `/robots/<name>` 的解析規則**（`fw/src/graph_file.cpp`）：
1. 若設有環境變數 `FW_ASSETS_DIR`：`/robots/<rest>` 對應至 `$FW_ASSETS_DIR/robots/<rest>`（測試與 CI 用）。
2. 在容器內（`/.dockerenv` 或 `/run/.containerenv` 存在）：直接讀取 `/robots/<rest>`；若 `/robots` 不存在（舊版 `devcontainer.json`），報錯並提示執行 `fw robots migrate`（或編輯器的一鍵 `Update .devcontainer…`）後 Rebuild Container。
3. 在非容器的原生 Linux / macOS 主機（如 Jetson / Pi 5 實機）：優先讀 `/robots/<rest>`（若存在），否則透明改讀 `$HOME/.local/share/fw/assets/robots/<rest>`。
4. 專案內相對路徑（如 `diffbot_fw` 的 `path: ../robots/diffbot`）維持不變，完全向下相容。

---

## 4. 資產管理與 Git LFS 規格（`fw_sim` 端實作）

> 本節為 `fw_sim` repo 管理 `~/.local/share/fw/assets/{robots,worlds}` 的完整契約；`fw` 不實作寫入或版控。

### 4.1 目錄與檔案契約

- **1 個獨立 git repo = 1 個機器人或 1 個世界**，平鋪於根目錄第一層：
  - 機器人：`~/.local/share/fw/assets/robots/<name>/`，根層必有 `robot.yaml`（`fw_robot: 1`、`name: [a-z0-9_]+`），資料夾名稱必須等於 `name:`。
  - 世界：`~/.local/share/fw/assets/worlds/<name>/`，根層必有 `world.yaml`（`fw_world: 1 | 2`、`name: [a-z0-9_]+`），資料夾名稱必須等於 `name:`（對稱機器人規則）。

### 4.2 Git LFS 強制依賴與零設定自動化

- **免費額度與遠端條件（2026-12-20 查證官方文件）**：
  - **GitHub Free / Pro**：每月免費 **10 GiB 儲存 + 10 GiB 下載流量**（單檔上限 2 GB）；預算預設 **\$0**，不會意外扣款，超額只會暫停 LFS 上傳／下載至次月重置。
  - **GitLab Free (SaaS)**：每專案免費 **10 GiB**（與一般 git 共用）；自架 GitLab / Gitea / Forgejo 無上限。
  - **遠端無需手動設定**：GitHub 與 GitLab 對所有新建 repo 皆**預設啟用 Git LFS**。
- **本機全自動（使用者免跑 `git lfs install`、免手寫 `.gitattributes`）**：
  - `fw_sim` 強制檢查系統已安裝 `git` 與 `git-lfs`（缺少時在介面給出明確安裝指令）。
  - 強制 `git init` 時自動執行 `git lfs install --local`（只寫該 repo 的 `.git/config`，不修改使用者全域 `~/.gitconfig`）並自動寫入預設 `.gitattributes`（若原目錄尚無 `.gitattributes`）：
    ```gitattributes
    *.usd   filter=lfs diff=lfs merge=lfs -text
    *.usdc  filter=lfs diff=lfs merge=lfs -text
    *.usdz  filter=lfs diff=lfs merge=lfs -text
    *.stl   filter=lfs diff=lfs merge=lfs -text
    *.obj   filter=lfs diff=lfs merge=lfs -text
    *.dae   filter=lfs diff=lfs merge=lfs -text
    *.fbx   filter=lfs diff=lfs merge=lfs -text
    *.ply   filter=lfs diff=lfs merge=lfs -text
    *.glb   filter=lfs diff=lfs merge=lfs -text
    *.bin   filter=lfs diff=lfs merge=lfs -text
    *.png   filter=lfs diff=lfs merge=lfs -text
    *.jpg   filter=lfs diff=lfs merge=lfs -text
    *.jpeg  filter=lfs diff=lfs merge=lfs -text
    *.exr   filter=lfs diff=lfs merge=lfs -text
    *.hdr   filter=lfs diff=lfs merge=lfs -text
    *.dds   filter=lfs diff=lfs merge=lfs -text
    ```
    （純文字如 `*.yaml`、`*.urdf`、`*.sdf`、`*.usda` 維持一般 git 追蹤，方便 diff。）
  - 執行 `git clone` 時，當次命令帶入 `-c filter.lfs.process="git-lfs filter-process" -c filter.lfs.required=true -c filter.lfs.clean="git-lfs clean -- %f" -c filter.lfs.smudge="git-lfs smudge -- %f"`，clone 完成後立即執行 `git lfs install --local`；使用者即使從沒設過全域 LFS，也不會拿到 130-byte pointer 檔。
  - 當遠端回傳 LFS 額度錯誤（403 / 507 / bandwidth quota exceeded）時，UI 顯示白話說明（GitHub Free 每月 10 GiB 額度上限）。

### 4.3 從遠端拉取（Clone）

1. 在同掛載點建立暫存目錄 `<root>/.fw-tmp-<pid>-<rand>/`（保證 `rename` 原子性、失敗自動清理）。
2. 以 `GIT_TERMINAL_PROMPT=0` 與自動 LFS filter 參數執行 `git clone`（支援 `--branch` / tag / commit SHA），完成後執行 `git lfs install --local`。
3. 驗證 `robot.yaml`（或 `world.yaml`）並取出正規名稱 `<name>`。
4. 檢查 `<root>/<name>` 不存在（已存在則清除暫存、拒絕覆蓋，提示改用 Fetch / Pull 或先刪除）。
5. 設定 `chmod -R o+rX`（確保容器 UID 1234 可讀）並原子 `rename(staging, <root>/<name>)`。

### 4.4 從本機資料夾搬進來（Import）與強制 `git init`

1. 驗證來源目錄與 `robot.yaml` / `world.yaml`，取得 `<name>`；禁止來源已位於固定根目錄內或與既有項目撞名。
2. 只檢查**來源資料夾自身**的 `.git`（絕不往上找父目錄 `.git`，避免匯入 `diffbot_fw/robots/diffbot` 時誤認專案的 `.git`）：
   - **無 `.git`**：複製到 staging → 自動執行：
     - `git init -b main`
     - `git lfs install --local` + 寫入預設 `.gitattributes`（若無）
     - `git add -A && git commit -m "Initial import of <name>"`（未設 `user.name`/`user.email` 時僅對本次帶 `-c user.name="fw" -c user.email="fw@local"`）
   - **`.git` 是目錄（獨立 repo）**：完整複製（含歷史、分支、tags、remotes）到 staging，並補執行 `git lfs install --local`。
   - **`.git` 是檔案（submodule / worktree）**：以 `git clone --no-hardlinks <source> <staging>` 轉為獨立自足 repo，並執行 `git lfs install --local`。
3. 設定 `chmod -R o+rX` 並原子 `rename(staging, <root>/<name>)`。
4. **Copy vs Move**：預設 Copy（安全不破壞來源），提供可選 Move（確認步驟 3 成功後才刪來源；來源位於父 git working tree 內時額外跳出警告）。

### 4.5 `fw_sim` 介面：版控、Fetch 與刪除

使用者不需知道 `~/.local/share/fw/assets/` 的位置，在 `fw_sim` 側邊欄集中管理 `Robots` 與 `Worlds`：

- **檢視狀態**：名稱、branch / detached SHA、dirty 修改數、ahead / behind、remote URL（或 `local only`）、驗證狀態（`robot.yaml` / `world.yaml` 錯誤直接顯示）。
- **取得**：`Clone from Git URL…`、`Import from Local Folder…`（本機原生 OS 資料夾對話框）、`Create New World…`（直接建立在 `worlds/<name>` 並自動 `git init` + LFS）。
- **開啟與編輯**：點擊項目可直接開啟該世界（或開啟 `robot.yaml` / `world.yaml` 編輯），編輯完直接在同一側邊欄 Commit。
- **遠端同步**：`Fetch`（單一／全部，`git fetch --all --prune`，不動 working tree）、`Pull (--ff-only)`（dirty 或歷史分歧時明確拒絕不自動 merge）、`Push`、`Set Remote URL…`。
- **本地版控**：`Commit Changes…`、`Discard Local Changes…`（二次確認）、`Switch Branch / Tag / Commit…`（含開新分支）、`History / Log`、`Tag`。
- **刪除**：刪除前檢查 (1) 未提交修改、(2) 未推送 commit、(3) 無 remote（本機唯一副本）、(4) 目前模擬世界正使用該資產；強制 modal 列出風險並確認後才刪除。

---

## 5. 本機啟動擴充功能 `fw-host`（超輕量、多版本管理、幾乎免更新）

解決既有痛點：「本機只為了執行一次 `fw: New project`，必須先在本機手動安裝整份 2 MB 的 `fw-editor.vsix`，進容器後本機那份完全閒置且容易版本脫節」。

### 5.1 設計原則：為什麼它幾乎一輩子不用更新

`fw-host`（`fw/host/`，套件 ID `fw.fw-host`，產物 `fw-host.vsix`）只做**與 `fw` 內部版本無關的本機端薄層動作**：
- **零第三方執行期相依**：僅使用 `vscode` API 與 Node.js 內建模組（`child_process`、`https`、`fs`、`path`、`os`），打包大小 < 50 KB。
- **`extensionKind: ["workspace", "ui"]`**（0.2.0 起；原為 `["ui"]`）：跑在有 Docker 的機器上，不進容器。原本只寫「永遠跑在使用者本機端，不進容器」，沒有考慮 Remote SSH：專案與 Docker 在遠端主機時，VS Code 會拒絕把只限 `ui` 的擴充功能裝到那裡。`workspace` 在前，兩邊都裝時才會用主機上的那一份。
- **零專案範本、零寫死版本號**：建立專案完全委派給使用者挑選的 `ghcr.io/peichunhuang-1/fw-humble:<tag>` 映像內的 `fw new <name>`。
- **穩定契約**：`fw-host` 唯一依賴的三個穩定介面是 (1) OCI 映像名稱 `ghcr.io/peichunhuang-1/fw-humble:<tag>`（可由設定覆寫）、(2) 映像內的 `fw new <name>`、(3) GitHub Releases API；從 `0.2.x`、`0.3.x` 到 `1.x`、`2.x` 都無需更新 `fw-host` 本體。

### 5.2 功能清單

| 指令 | 說明 |
|---|---|
| **`fw: New project…`** | 1. 動態查詢可用的 `fw` 版本：合併本機既有 Docker 映像（`fw-humble:*`、`ghcr.io/.../fw-humble:*`）與 GitHub Releases（短暫快取、離線時自動退回本機映像與手動輸入 tag）。<br>2. 讓使用者選 **fw 版本**（預設最新穩定版，亦可選特定版本、`-rc.N`、本機自建 `fw-humble:<ver>` 或自訂 tag）→ 原生對話框選 **父資料夾** → 輸入 **專案名稱**。<br>3. 執行 `docker run --rm --user <uid>:<gid> -v <parent>:/w -w /w <image> fw new <name>`（缺映像時顯示拉取進度）。<br>4. 建立完成後直接詢問 **Open & Reopen in Container**（開啟專案並觸發 Dev Containers，容器內自動安裝該版本的 `fw-editor.vsix` 與 `fw-viewer.vsix`）。 |
| **`fw: Manage fw Versions / Images…`** | 列出本機已拉取的 `fw-humble` 映像與 GitHub 最新穩定版；支援一鍵 **Pull 新版本**、**刪除舊版閒置映像**，清楚掌握多版本共存狀態。 |
| **`fw: Upgrade Project's fw Version…`** | 選取本機專案資料夾，讀取 `.devcontainer/Dockerfile` 目前的 `FROM` 版本，讓使用者挑選目標版本並更新 `FROM`（提示依 [upgrade-fw.md](../../fw/docs/guides/upgrade-fw.md) 清 `build install log`、跑 `fw skill --update` 並 Rebuild Container）。 |
| **選配自我更新提示** | 若未來發佈至 VS Code Marketplace，直接由 VS Code 原生自動更新；未上架前可由設定選擇性檢查 GitHub Releases 是否有新版 `fw-host`（預設極度節制、不打擾，亦可關閉）。 |

### 5.3 重整後的整體安裝流程

| 位置 | 舊流程（0.2.x） | 新流程（0.3.0+） |
|---|---|---|
| **本機 VS Code** | 手動下載並安裝 `fw-editor-<ver>.vsix`（每次升版還得重裝）+ `fw-viewer` + `fw_sim` | 裝一次 **`fw-host.vsix`**（跨版本通用、幾乎免更新）+ **`fw_sim`**（管資產與模擬；可裝在任意電腦）+ 選裝 `fw-viewer.vsix`（僅容器外回放 `.mcap` 用）。**本機不再安裝 `fw-editor.vsix`！** |
| **開發容器內** | `devcontainer.json` 自動裝映像內 `fw-editor.vsix` + `fw-viewer.vsix`；但 `/robots` 未掛載，需手打主機路徑再 Rebuild | `devcontainer.json` 自動裝同版 `fw-editor.vsix` + `fw-viewer.vsix`，且**自動建立並唯讀掛載 `/robots`**，開箱即用免 Rebuild |

> `fw-editor` 仍保留 `fw.newProject` 作為容器內（或原生 Linux 直接裝 `fw` 環境）的備援或導向說明，確保不破壞既有測試；本機文件（`a0-start.md`、`b1-robot-sim.md`）全面改導向 `fw-host`。

---

## 6. `fw` 端只讀變更規格

### 6.1 `fw` CLI（只讀查詢與舊專案遷移）

- **`fw robots root [--json]`**：保留指令以維持相容，但**不再接受自訂主機路徑**；輸出固定主機相對路徑、容器路徑 `/robots` 與目前掛載狀態（`mounted_ro` / `mounted_rw` / `unmounted` / `host_native`）。傳入路徑參數時說明已改用固定根目錄，引導使用 `fw robots migrate`。
- **`fw robots list [--json]`**：輕量唯讀列出 `/robots` 下所有機器人（`name`、路徑、`robot.yaml` 驗證狀態、git commit/dirty），供終端機與 AI Agent 查詢。
- **`fw robots migrate [--root <project>]`**：將舊專案的 `.devcontainer/devcontainer.json`（註解掉或指到自訂路徑的 `/robots` mount）更新為固定根目錄的 `initializeCommand` + `readonly` mount（若是 `compose.yaml` 專案則印出要加入的片段不硬猜覆寫）。
- **`fw doctor [--json]`**：新增 `/robots` 掛載狀態檢查（容器內未掛載時給 warning 並提示 `fw robots migrate`）。
- 同步更新 `main.cpp`、`doctor.cpp`（help / completion）、[check_commands_doc.py](../../fw/tests/check_commands_doc.py) 與中英 `commands.md`。

### 6.2 `fw` 編輯器介面（只改畫布 Robot 節點）

- **不新增**任何資產管理側邊欄。
- **畫布 Robot 節點**（[world.tsx](../../fw/editor/webview/graph/world.tsx)、[graph_editor.ts](../../fw/editor/src/graph_editor.ts)）：
  - 移除 `robots root: not set` 與 `Set robots root…` 按鈕，以及命令面板的 `fw.setRobotsRoot`。
  - **Add robot… / Change robot…**：列出 `/robots/*` 機器人、執行中世界實例、專案內 `A robot.yaml…`（若 `/robots` 空無一物，列表提示「在 `fw sim` 中 clone 或匯入機器人」）。
  - **舊專案未掛載警告**：僅當容器內 `/robots` 不存在且圖引用 `/robots/<name>` 時顯示 `not mounted` 與一鍵 **Update `.devcontainer`…**（呼叫 `fw robots migrate` 並提議 Rebuild Container）。

---

## 7. 分期實作與驗證計畫

### 7.1 `fw` repo（本 repo）

| 期別 | 主題 | 核心交付 | 驗證 |
|---|---|---|---|
| **F0** | **協定常數、容器範本與路徑解析** | 1. [sim_protocol.hpp](../../fw/include/fw/sim_protocol.hpp) 新增 `host_assets_rel`；同步 `fw_sim_mock.py`、`robots_root.ts`、`check_sim_protocol.py`、`unit.ts`。<br>2. 更新 [devcontainer.json.in](../../fw/tools/templates/new/devcontainer.json.in)（`initializeCommand` 建 `robots/` 與 `worlds/` 並 `chmod o+rx`；`mounts` 僅唯讀掛載 `/robots`）。<br>3. [graph_file.cpp](../../fw/src/graph_file.cpp) 補上 `FW_ASSETS_DIR` 與非容器原生主機 `/robots/<name>` 透明對應。 | `check_sim_protocol.py`、`check_fw_new.py`、`accept_base.sh`、`test_sim` |
| **F1** | **只讀 CLI 與 `fw doctor`** | 1. [robots.cpp](../../fw/tools/fw/robots.cpp) 實作 `fw robots root [--json]`（只讀狀態）、`fw robots list [--json]`、`fw robots migrate [--root <project>]`。<br>2. [doctor.cpp](../../fw/tools/fw/doctor.cpp) 加上 `/robots` 掛載檢查與 help/completion。<br>3. 更新 [check_commands_doc.py](../../fw/tests/check_commands_doc.py)。 | `test_sim`、`check_fw_new.py`、`check_commands_doc.py` |
| **F2** | **編輯器 Robot 節點清理 + `fw-host` 擴充功能** | 1. `fw/editor` 移除 `Set robots root…` / `robots root: not set`，新增舊容器未掛載一鍵 `Update .devcontainer…`。<br>2. 新增 `fw/host/`（`fw-host.vsix`，`extensionKind: ["workspace", "ui"]`，零第三方相依）：實作多版本 `fw: New project…`、`fw: Manage fw Versions / Images…`、`fw: Upgrade Project's fw Version…`。<br>3. 整合 `fw-host.vsix` 至 `package_vsix.sh`、`ci.yml`（`editor` job + `.github/ci_changes.sh`）、`release.yml`（隨 Release 發佈，不需放進容器映像）。 | `fw/editor` typecheck、unit、e2e（`test_editor.sh`）；`fw/host` typecheck、unit 測試（版本列表解析、Docker 引數、Dockerfile `FROM` 升級） |
| **F3** | **雙語文件與範例專案** | 1. 中英文同步更新 `sim-protocol.md`、`commands.md`、`concepts/sim.md`、`a0-start.md`、`b1-robot-sim.md`、`upgrade-fw.md`；規則寫回 `docs/plans/framework/`。<br>2. 更新 `diffbot_fw`、`orb_slam3_fw` 的 `.devcontainer/` 與 `ekf_nav` 測試夾具。 | `fw/docker/test_all.sh --e2e`、`fw/docker/stress.sh`、`check_fw_docs.py`、`check_tutorial.py` |

### 7.2 `fw_sim` repo（`../fw_sim`，另行實作）

| 期別 | 主題 | 核心交付 | 驗證 |
|---|---|---|---|
| **S0** | **固定根目錄切換** | 1. `settings.ts` / `robot_root.ts` / `docker.ts` 預設改用 `~/.local/share/fw/assets/robots`（與 `worlds`），移除強制手動設定 `fwSim.robotsRoot` 與 `fwSim.setRobotsRoot`（保留 `FW_ASSETS_DIR` 供測試）。<br>2. 啟動前自動確保目錄存在與 `chmod o+rx`；保留 `IN_CONTAINER.robots = "/robots"` 與 `IN_CONTAINER.scene = "/scene"`。 | `npm run check`、Docker 掛載單元測試、既有 e2e |
| **S1** | **資產與 Git LFS 引擎** | 實作 §4 完整引擎：強制檢查 `git` + `git-lfs`、`clone`（自動 LFS filter + `git lfs install --local` + 原子 staging + `chmod -R o+rX`）、`import`（Copy 預設 / 可選 Move + 僅查自身 `.git` + 強制 `git init -b main` + 預設 `.gitattributes` + 初始 commit + submodule/worktree 處理）、`fetch` / `pull --ff-only` / `push` / `commit` / `discard` / `checkout` / `log` / `tag` / `remote` / 安全 `rm`。 | 新增獨立 unit / integration 測試（使用暫存 `FW_ASSETS_DIR` 與本地 bare git + LFS repo 測試所有操作與風險保護） |
| **S2** | **`fw_sim` 資產管理 UI 與協定對接** | 1. 在 `fw sim` 側邊欄新增 **Robots** 與 **Worlds** 管理區塊（無須先開世界資料夾亦可用，沒 GPU 電腦同樣可用）：顯示版控狀態、Clone / Import / Create World、Fetch / Fetch All、Pull / Commit / Switch / Push / Set Remote / Delete。<br>2. 點擊 World 可直接開啟該世界並啟動模擬；點擊 Robot 可編輯 `robot.yaml` 或匯入當前世界。<br>3. （可選）`/fw_sim/world` 新增 `world_dir` 與 `robot_git_commit` 選填欄位。 | `fw_sim` unit + mock e2e + 與 `fw` dev container 雙邊實測（`fw_sim` 新增／修改 robot，`fw` 容器內 `/robots` 即時看到） |

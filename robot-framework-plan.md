# 機器人開發框架計畫（以 ROS 2 為底層）

> 狀態：M1–M9、2026-11-13 的審視修正與 2026-11-16 的程式碼審視皆已結案，程式碼於 `fw/`（詳見 §0.1）
> 底層：ROS 2 Humble（Ubuntu 22.04，arm64 / amd64；之後可遷移至 Jazzy）
> 主要語言：C++17（GCC 11）
> 最後整理：2026-11-16

本文件是 fw 的設計規格、開發紀錄與交接文件，三者合一。規則以本文件為準；與程式或教學不一致時，先視為本文件或程式的錯誤來處理，不要默默擇一。

---

## 0. 交接摘要

### 0.1 現況（2026-11-16）

| 項目 | 狀態 |
|---|---|
| M1–M6、M8、M9、「M6 / M8 補充」 | 已結案，已在 `main` |
| M7 | 已結案，但只做了量測；`fw freeze`、gRPC / WebSocket adapter、自訂 IDL 移至 §8 |
| 2026-11-13 審視與長測的修正 | 已結案，已在 `main`（§6「審視與長測」） |
| 使用文件 | 2026-11-15 拆成 `fw/docs/` 下的範例教學（依序）、概念與參考，入口 `fw/docs/README.md`；範例專案 `fw/examples/ekf_nav/` |
| 介面改進第一批 | 2026-11-14 實作（§6「介面改進第一批」），已 commit 2026-11-15；教學的截圖尚未重截 |
| 介面改進第二批 | 2026-11-15 實作（§6「介面改進第二批」），已 commit 2026-11-15；教學的截圖尚未重截 |
| 2026-11-16 程式碼審視 | 已結案（§6「程式碼審視」）：風格、重複程式、`fw_agent` 連線上的幾個缺陷；功能與架構沒有變動 |
| 同機快速連線（`link: shm`、profile） | 2026-11-18 起於 branch `perf/shm-link` 實作（§6「同機快速連線」），驗證後併回 `perf/ros-ingress-on-workers` |
| 尚未開始的功能 | effector、編輯器的參數表單、GPU 資源預算、多機、批次處理（§6 末的 TODO）。動工前先討論設計 |
| 未結事項 | §8：待決事項、審視留下的小項、「可能的 bug」表 |

### 0.2 文件與章節

| 文件 | 內容 | 讀者 |
|---|---|---|
| 本文件 | 設計規則、里程碑紀錄、待決事項 | 開發與維護框架的人 |
| `fw/docs/README.md` | 使用教學的入口：`example/`（從空資料夾依序做出 `ekf_nav`）、`concepts/`、`reference/`；範例教學以介面操作為主線，圖片在 `fw/docs/img/`，重做截圖的腳本在 `fw/docs/tours/` | 使用框架的人 |
| `fw-ui-improvement-plan.md` | 介面改進計畫：2026-11-14 以使用者角度操作編輯器與 viewer 時記下的缺口與建議，尚未排入里程碑 | 開發框架的人 |
| `fw/examples/ekf_nav/` | 教學的範例專案，也是 2026-11-13 長測所用的專案 | 兩者 |
| `fw/editor/test/manual/README.md` | 編輯器與 viewer 中自動測試碰不到、需手動確認的項目 | 開發框架的人 |

本文件的章節：

| 章 | 內容 |
|---|---|
| §1–§3 | 目標、架構分層、底層選型 |
| §4 | 各層的設計規則（4.1–4.13） |
| §5 | 橫切關注點：生命週期、健康狀態、統計、發布形式、CLI、優先權、ABI |
| §6 | 里程碑：各步驟的範圍、實作時補定的規則、量測結果 |
| §7 | 風險與對策 |
| §8 | 待決事項、審視留下的小項、可能的 bug |
| 附錄 A–D | 註冊 API、圖描述檔的鍵、載入時檢查、實作約定 |
| 附錄 E | ORB-SLAM3 移植筆記（另一個專案的工作，使用者自行進行中） |

§4 與 §5 中帶日期的「補定」是該日加入的規則，效力與其他規則相同。§4.13 的實作規則與 §6 的里程碑是當時的紀錄，其中提到的 `usage.md`、`api_guide.md`、`orbslam3_tutorial.md` 已於 2026-11-14 合併為 `fw/docs/tutorial.md`（舊檔最後存在於 commit `880163e`），`tutorial.md` 又於 2026-11-15 拆成 `fw/docs/` 下的 `example/`、`concepts/`、`reference/`（commit `e6a87c4`）；紀錄中的章節編號指的是當時的檔案，可由 git 歷史取回。

相關的線上文件（皆早於 M8，內容未再更新）：

- ORB-SLAM3 使用範本（資料夾結構、編輯器畫面、程式碼）：https://claude.ai/artifact/H5V3WaZkXoe23SvzBsxyfX
- 感測融合走查（16 個常見演算法對照本計畫的規則，58 項定案的來由）：https://claude.ai/artifact/MeXzHQHAUVKNZ2gke6Ku7j

### 0.3 程式碼位置

| 內容 | 位置 |
|---|---|
| 排程、佇列、EOS、資源、tap | `fw/src/container.cpp` |
| 載入時檢查（R1–R6 等，附錄 C） | `fw/src/validate.cpp` |
| 圖描述檔的解析 | `fw/src/graph_file.cpp` |
| URI 與 plugin 的展開 | `fw/src/sources.cpp` |
| 行為樹：樹檔、執行器、BT.CPP XML | `fw/src/tree_file.*`、`fw/src/tree_check.cpp`、`fw/src/bt_exec.*`、`fw/src/bt_xml.*` |
| 跨框、ROS 邊界、Lifecycle | `fw/src/ros/box_node.cpp` |
| 錄製與 session | `fw/src/ros/tap_recorder.cpp`、`fw/src/rec.cpp` |
| 行程框的監看與重啟 | `fw/tools/fw_container.cpp` |
| 參數暫存、崩潰紀錄、控制通道 | `fw/tools/fw_agent.cpp`、`fw/src/agent.cpp`、`fw/src/pending.cpp` |
| 檔案的原子寫入、資料檔的備份與還原 | `fw/src/data_file.cpp`（`data::atomic_write` 是唯一的實作，`pending.cpp` 與 `ros/fs_writers.cpp` 都呼叫它） |
| 參數檔與 plugin 檔案的監看 | `fw/src/file_watch.cpp` |
| 各函式庫與工具共用的文字輔助（讀檔、JSON 字串） | `fw/src/text.hpp`（只有標頭，`fw::internal`） |
| CLI、`fw new`、`fw scaffold` | `fw/tools/fw.cpp` |
| 註冊巨集與公開標頭 | `fw/include/fw/` |
| 專案的建置（`fw_add_blocks`） | `fw/cmake/FwBlocks.cmake` |
| 跨框信封等訊息 | `fw/fw_msgs/` |
| 打包、映像、驗收 | `fw/docker/` |
| 編輯器 | `fw/editor/`（主體 `src/graph_editor.ts`、`graph_run.ts`；畫布 `webview/main.tsx`、樹分頁 `webview/tree.tsx`） |
| viewer | `fw/viewer/`（`src/core/` 下的 `replay.ts`、`live.ts`、`bt.ts`、`mcap.ts`、`agent_stream.ts`） |
| 測試 | `fw/tests/`（`test_*.cpp` 為 ctest；`check_*.py` 為端對端；`fixtures/agent_messages.json` 是 `fw_agent` 送給 editor、viewer 的訊息欄位，三邊的測試都與它比對） |
| 量測程式（Release，不是 ctest） | `fw/bench/`（`bench_fusion`、`bench_hot`、`bench_send`） |

### 0.4 建置與驗證

每次修改框架後，三個環境都要通過：macOS 一般建置、macOS TSan、Linux（含 ROS）。

| 環境 | 做法 |
|---|---|
| macOS（不含 ROS） | `cd fw/build && PATH=/opt/homebrew/bin:$PATH cmake --build . && PATH=/opt/homebrew/bin:$PATH ctest --timeout 300` |
| macOS TSan | 同上，建置目錄為 `fw/build-tsan` |
| Linux，一次性 | `docker run --rm --cap-add SYS_NICE --ulimit rtprio=99 -v "$PWD/fw:/src:ro" fw-dev:humble bash /src/docker/test.sh [ctest 參數]` |
| Linux，反覆使用 | 常駐容器 `fwdev`（映像 `fw-dev:humble`，`fw/` 唯讀掛在 `/src`，`fw_msgs` 先建在 `/ws`）。容器內的腳本把 `/src` 複製到 `/w/src`、以 Ninja 建在 `/w/b`，再執行 `ctest --timeout 300 -j6`。容器不在時依此重建 |
| editor、viewer 單元與 VS Code 測試 | `cd fw/editor && npm test`、`cd fw/viewer && npm test`；VS Code suite 執行前要 `unset ELECTRON_RUN_AS_NODE` |
| editor、viewer 的 Linux 端對端 | `docker run --rm --shm-size=1g -v fw-editor-cache:/cache -v "$PWD":/src:ro fw-dev-editor:humble bash /src/docker/test_editor.sh --all`（在 `fw/` 下執行） |
| 手動看畫面 | 依 `fw/editor/test/manual/README.md`；兩個擴充功能一起試時 `code --extensionDevelopmentPath="$PWD/fw/editor" --extensionDevelopmentPath="$PWD/fw/viewer" <專案>` |
| 基底映像 `fw-humble:0.1.0` | `fw/docker/build_base.sh`（含 `.deb`、兩個 `.vsix`），`fw/docker/accept_base.sh` 驗收。改了框架或擴充功能後要重建，既有專案再 `Dev Containers: Rebuild Container` 並清掉 `build install log` |
| `.deb` 打包與驗收 | `fw/docker/package.sh`、`fw/docker/accept.sh`（在乾淨的 `ros:humble-ros-base` 內；執行時一律指定 `--platform`） |
| 教學的範例 | 在 `fw-humble:0.1.0` 內對 `fw/examples/ekf_nav` 執行 `colcon build`、四張圖的 `fw check`，並照範例教學的最後一步（`fw/docs/example/10-replay.md`）錄製、重播、評估一次 |

要注意的事：

- 測試與 ctest 一律加逾時，步驟以 `&&` 串接；macOS 沒有 `timeout` 指令。
- 版本號寫在 `fw/CMakeLists.txt`、`fw/editor/package.json`、`fw/viewer/package.json`，三者必須相同，`build_base.sh` 會檢查。
- 測試失敗一次、重跑就通過時，先保留 `Testing/Temporary/LastTest.log`，再記入 §8「可能的 bug」，不要當成雜訊。
- 改了 `fw_agent` 送給 editor、viewer 的訊息欄位（`fw/tools/fw_agent.cpp`、`Container::stats_json`）時，`agent` 測試會指出與 `fw/tests/fixtures/agent_messages.json` 不同；確認是有意的修改後以 `FW_WRITE_AGENT_FIXTURE=1 ./test_agent` 重寫它，再讓 `fw/editor`、`fw/viewer` 的 `npm run test:unit` 指出 TypeScript 型別（`agent_client.ts`、`agent_stream.ts`）要跟著改的欄位。fixture 沒有涵蓋的部分：`remote_in`、`remote_out`、`calls`、`taps`、`resources`、`trees` 的元素，`Tappable.period`，框與 agent 之間的訊息，以及 TypeScript 送往 C++ 的請求。
- 長時間測試的做法見 §6「審視與長測」：以 `ekf_nav` 反覆執行「建置 → 現場執行並錄製 → 改參數 → 重播評估 → 強制終止 → 修復錄製檔」的循環，並監看各框的記憶體、執行緒與 fd。

#### 發佈

基底映像推到 Docker Hub，兩個擴充功能推到 VS Code Marketplace。兩邊都用同一次 `build_base.sh` 的產物，映像裡的 `.vsix` 與 Marketplace 上的才會是同一份。以下指令在 `fw/` 的上一層執行；`NS` 是 Docker Hub 的帳號或組織，`V` 是 `fw/CMakeLists.txt` 的版本。

```bash
NS=<docker hub 帳號>; V=0.1.0
docker login

# build_base.sh 用的建置映像（本機沒有才要建）；擴充功能的相依套件
docker build -t fw-dev:humble fw/docker
docker build --platform linux/amd64 -t fw-dev:humble-amd64 fw/docker
(cd fw/editor && npm ci) && (cd fw/viewer && npm ci)

# 每個架構建置、驗收、加上架構後綴推上去。build_base.sh 兩次都標成 fw-humble:$V，第二次會蓋掉第一次，所以每次建完立刻改名推送
fw/docker/build_base.sh arm64 && fw/docker/accept_base.sh \
  && docker tag fw-humble:$V $NS/fw-humble:$V-arm64 && docker push $NS/fw-humble:$V-arm64
fw/docker/build_base.sh amd64 && fw/docker/accept_base.sh \
  && docker tag fw-humble:$V $NS/fw-humble:$V-amd64 && docker push $NS/fw-humble:$V-amd64

# 合成一個多架構的標籤，docker pull 時依主機架構取用
docker buildx imagetools create -t $NS/fw-humble:$V $NS/fw-humble:$V-arm64 $NS/fw-humble:$V-amd64
docker buildx imagetools inspect $NS/fw-humble:$V        # 要列出 linux/arm64 與 linux/amd64

# 本機的 fw-humble:$V 現在是 amd64，換回本機架構的那份
docker pull $NS/fw-humble:$V && docker tag $NS/fw-humble:$V fw-humble:$V
```

- amd64 需要 `fw-dev:humble-amd64`。在 Apple Silicon 上是模擬執行，建置與驗收都慢很多。
- 使用者拉下來之後要 `docker tag $NS/fw-humble:$V fw-humble:$V`。原因是 `fw new` 產生的 `.devcontainer/Dockerfile` 固定寫 `FROM fw-humble:<版本>`（`fw/tools/fw.cpp` 的 `kDevDockerfile`），而 `fw.baseImage` 設定只決定由哪個映像執行 `fw new`。

```bash
# Marketplace。.vsix 與 CPU 架構無關，用 arm64 那次的產物即可
cd fw/editor
npx vsce login <publisher>                 # 貼上 Azure DevOps 的 PAT（Organization: All accessible organizations，Scope: Marketplace › Manage）
npx vsce publish --packagePath ../build-base/arm64/fw-editor.vsix
npx vsce publish --packagePath ../build-base/arm64/fw-viewer.vsix
npx vsce show <publisher>.fw-editor        # 確認版本
```

- 第一次發佈前，要先在 https://marketplace.visualstudio.com/manage 建立 publisher。`package.json` 的 `publisher` 必須是這個 ID；目前寫的是 `fw`，多半已被占用，改了之後擴充功能的 ID 就不再是 `fw.fw-editor`，文件裡的 ID 要一起改。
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
| GitNexus | `fw/tools/fw.cpp` 的多數符號 impact 分析回報 UNKNOWN，要再以文字搜尋確認。標頭只索引 `.hpp` / `.hh` / `.hxx`，`.inl` 不在索引內，所以 `container.cpp` 沒有拆成 `.inl` |
| macOS 的檔案系統不分大小寫 | 只改大小寫的改名（`ekf/` → `Ekf/`）git 不會察覺，索引留著舊名；Linux 上取出的就是舊名。改名要用 `git mv` 分兩步，或 `git rm --cached` 後重新 `git add` |

---

## 1. 目標

建立一套以「資料流」為核心的機器人開發框架，讓開發者：

1. 只需寫**純函式形式的演算法**與**驅動程式**，不需接觸 ROS 2 API（編譯仍需 ROS 2 環境與固定工具鏈）
2. 透過**圖形化 block 編輯器**串接 drivers、algorithms、filesystem，完全不寫程式
3. 以 **installed package**（header + 函式庫，§5 發布形式）取得框架，不需閱讀框架原始碼
4. 在同行程內預設**零複製**，並由開發者自行決定是否複製
5. 對外通訊（ROS 2、Web、gRPC 等）集中在 **transport 層**翻譯，內部保持抽象

**非目標**：確定性執行與逐訊息一致的重播。實際運行本身即非確定性，重播用於重現輸入資料。

---

## 2. 架構分層

| 層 | 職責 | 使用者是否撰寫 |
|---|---|---|
| **filesystem** | 以 root 資料夾為基準管理 config、map 等檔案；參數以「檔案路徑 + YAML key」定址；可擴充 plugin | 框架提供 YAML 參數 plugin，使用者可自寫 plugin |
| **drivers** | 讀取感測器、mcap 檔或既有 ROS topic，以輸出埠送給演算法；只有輸出埠 | 是（放在 `$project_root/drivers/`） |
| **algorithms** | 純函式 in/out，可在 class 內暫存狀態；輸入來源為 driver、filesystem、其他 algorithm 的輸出，或共享資源（§4.4） | 是；框架內建 if/gate、基本運算等 |
| **components** | 決定 block 間連線、行程配置（行程框）與對外暴露內容 | 否，以圖形編輯器完成 |
| **transport** | 將內部型別翻譯為外部訊息（目前只提供 ROS 2；protobuf、JSON 等未實作，§8） | 視需求撰寫轉換規則 |

**ROS 2 的角色**：行程框**內部**由框架自行排程與傳遞資料（§4.3、§4.10）；ROS 2 負責行程框**之間**的通訊（同一台機器上的框之間可改走框架自己的共享記憶體連線，§4.3「同機快速連線」）、driver 生態、生命週期、時鐘、rosbag2/mcap 與工具鏈。

---

## 3. 底層選型紀錄

| 候選 | 結論 | 主要理由 |
|---|---|---|
| **ROS 2** | ✅ 採用 | ARM 平台成熟、驅動生態完整、rosbag2 支援 mcap（Humble 需 `rosbag2_storage_mcap` 並指定 storage，Jazzy 起為預設）、支援 Type Adaptation、Lifecycle Node、工具鏈完整 |
| Apollo Cyber RT（minhanghuang/CyberRT CMake 版） | ❌ | 社群維護者單人；ARM 平台（Jetson、RK3588）有崩潰與節點被丟棄問題；跨機器 RTPS 收不到資料；退出時 segfault；訊息綁 protobuf |
| dora-rs | ❌ | C++ 為 Tier 2 支援，整合需 Rust 工具鏈 |
| NVIDIA Holoscan | ❌ | 偏 NVIDIA 平台，圖以程式碼組成，改圖需重編譯 |
| copper-rs | ❌ | 僅支援 Rust，圖為編譯期靜態 |

---

## 4. 各層設計

### 4.1 algorithms：描述子與執行後端

使用者寫法：

```cpp
void detect(const Image& img, const DetectorParams& p, Boxes& out) { ... }

FW_REGISTER_ALGORITHM(detect,
    INPUTS(("image",  Image,          trigger),
           ("params", DetectorParams, latest)),
    OUTPUTS(("boxes", Boxes)));
```

註冊巨集**只產生純描述子**，不直接產生 ROS Node：

- 從函式簽名以模板推導埠型別，巨集只補埠名稱與觸發策略
- 描述子內容：埠、型別、觸發策略、參數 schema、共享資源存取宣告、型別擦除後的呼叫轉接
- 寫入全域 registry，供 manifest 輸出與各執行後端使用

同一份描述子可由不同後端執行：

| 後端 | 用途 |
|---|---|
| **執行期融合**（預設） | `fw_container` 依圖檔把行程框內的 block 直接串接（§4.10 A） |
| **編譯期融合**（選用；未實作，§8） | 產生器把行程框子圖產生為單一 `.cc`，供編譯器 inline（§4.10 B） |

不提供單一 block 的 ROS component 後端：要單獨執行某個 block 時，放進只有它的行程框，所有埠接到 ROS 邊界即可。

有狀態演算法允許以 class 形式註冊（`FW_REGISTER_ALGORITHM_CLASS`），框架呼叫其 `operator()`（只有一個資料處理函式時）或註冊時宣告的成員函式（見下方「處理函式的宣告」）。class 成員為該 block 私有，不對其他 block 開放；需共享的狀態一律經輸出埠或共享資源（§4.4）。

- **可選輸出**：輸出參數宣告為 `fw::Optional<T>&` 時，未設值即不產生訊息（下游不觸發），語意同 Gate
- **轉送輸入**：輸出參數可宣告為 `Msg<T>&` 或 `fw::Optional<Msg<T>>&`，把收到的 `Msg<T>` 原樣轉給下游（零複製，參考計數 +1）
- **處理函式的宣告**（`USES` / `EMITS`）：
  - **資料處理函式**：`ON`（單一 trigger 埠）、`ON_SYNC`（一組 sync 埠）、`ON_PERIOD`、`SYNC_TIMEOUT`、`CALLS` 的回應處理函式、`SERVES`
  - **只有一個資料處理函式**時，可沿用一般函式或 class `operator()` 的寫法：觸發來源寫在 `INPUTS`（單一 trigger 埠或一組 sync 埠）或 `PERIOD`。這只是**簡寫**，等同一個 `USES` 全部 latest 埠與資源、`EMITS` 全部輸出的處理函式；本文件其餘規則一律以處理函式為單位敘述，對簡寫同樣適用
  - **兩個以上資料處理函式**時，每個處理函式都必須明確宣告：`USES(...)` 列出它讀取的 latest 埠、存取的資源、可呼叫的呼叫埠；`EMITS(...)` 列出它可能送出的輸出。沒有列出的一律不可使用（最小權限）。此時 `INPUTS` 只能放 latest 埠，寫 trigger / sync 埠即編譯期報錯並提示改用 `ON` / `ON_SYNC`
  - 多個獨立 trigger 埠，或 trigger 埠、sync 組、`PERIOD` 兩者以上並存時，即屬「兩個以上資料處理函式」，未改用上述宣告時編譯期以 `static_assert` 報錯
  - 一個 block 至多一組 sync 埠（`ON_SYNC` 或單一處理函式寫法的 sync `INPUTS`）；`SYNC_TIMEOUT` 只能搭配這組 sync 埠
  - 未觸發的埠不會被當成 latest 重送：`USES` 只能引用 latest 埠、資源、呼叫埠，不能引用其他處理函式的觸發埠
  - 同一 latest 埠可被多個處理函式 `USES`；同一輸出可被多個處理函式 `EMITS`
  - `EMITS` 的輸出參數宣告為 `T&` 表示每次必定送出，`fw::Optional<T>&` 表示可不送出
  - 宣告了卻沒有任何處理函式 `USES` 的 latest 埠、沒有任何處理函式 `EMITS` 的輸出，編譯期報錯
  - 只有在 `USES` 列出該呼叫埠的處理函式中可以 `ctx.call()`；其他處理函式呼叫時視為執行期錯誤，依一般 block 例外處理（呼叫埠名稱為字串，無法於編譯期檢查）

  ```cpp
  FW_REGISTER_ALGORITHM_CLASS(AtlasApply,
      ON(("ba",   BaResult,   trigger), &AtlasApply::on_local_ba, USES("atlas"), EMITS("version")),
      ON(("corr", Correction, trigger), &AtlasApply::on_loop,     USES("atlas"), EMITS("version")),
      RESOURCES(("atlas", Atlas, write)),
      OUTPUTS(("version", MapVersion)));

  FW_REGISTER_ALGORITHM_CLASS(Rtabmap,
      INPUTS(("params", RtabParams, latest)),
      RESOURCES(("db", fw::File, read_write)),
      OUTPUTS(("map_data", MapData), ("map_to_odom", TransformStamped)),
      ON_SYNC((("rgb", Image), ("depth", Image), ("odom", Odometry)), &Rtabmap::on_frame,
              USES("params", "db"), EMITS("map_data", "map_to_odom")),
      SERVES(("reset", Reset), &Rtabmap::on_reset, USES("db")),
      ON_CONFIGURE(&Rtabmap::on_configure, USES("params", "db")),
      OPTIONS(SYNC_EXACT));
  ```

  - **執行期介面 `fw::Context&`**：任何處理函式（含一般函式形式與生命週期回呼）可在**第一個參數**宣告 `fw::Context& ctx`，依型別辨識、不對應任何埠，提供 `ctx.call()`、`ctx.report()`、`ctx.threads()`；不需要時不宣告。下表的參數順序接在它之後
  - **參數順序**（依位置對應，型別於編譯期檢查；`USES` 中的呼叫埠只授權、不產生參數）：

    | 處理函式 | 參數 |
    |---|---|
    | `ON` | 觸發輸入 → `USES` 依序 → `EMITS` 依序 |
    | `ON_SYNC` | 各 sync 輸入依序 → `USES` → `EMITS` |
    | `SYNC_TIMEOUT` | 各 sync 埠的 `fw::Optional<const T&>` → `USES` → `EMITS` |
    | `ON_PERIOD`、`ON_EOS` | `USES` → `EMITS` |
    | `CALLS` 回應處理函式 | `const fw::Reply<Srv>&` → `USES` → `EMITS` |
    | `SERVES` | `const Srv::Request&` → `fw::Responder<Srv>` → `USES` → `EMITS` |
    | `ON_CONFIGURE` / `ON_ACTIVATE` / `ON_DEACTIVATE` / `ON_CLEANUP` | `USES`（資源，及接到「保證初值」來源的 latest 埠，§4.8） |

  - **生命週期回呼**：`ON_CONFIGURE`、`ON_ACTIVATE`、`ON_DEACTIVATE`、`ON_CLEANUP` 有宣告才呼叫，不依成員名稱偵測；`USES` 只能是資源，以及接到「保證初值」資料來源（§4.8）的 latest 埠（取得的是初值），沒有 `EMITS`。`ON_EOS` 可 `USES` latest 埠與資源（不含呼叫埠）並 `EMITS` 輸出。生命週期回呼不算資料處理函式，可與單一處理函式的寫法並用
- **定時處理函式**：`ON_PERIOD(33ms, &Ekf::on_timer, USES(...), EMITS(...))` 可與 `ON` 並用，例如量測進來只排進內部佇列、計時器觸發時再依時間處理並輸出（robot_localization 的寫法）；只有定時觸發的 block 仍可直接宣告 `PERIOD`。`ON_PERIOD` 的時鐘、模擬時間跳躍與 `catchup` 語意同 `PERIOD`
- **重入**：同一 block 預設同一時間只執行一個實例，排程器以旗標控制；執行中再被觸發的資料依輸入埠佇列策略等待（§4.3）。確定可並行的函式於註冊時加上 `OPTIONS(FW_REENTRANT)`，編譯期即標記於描述子，排程器不檢查該旗標。只允許用於**單一資料處理函式**的 block（一般函式或 class 皆可；class 的成員在並行呼叫間共用，執行緒安全由使用者負責，例如 configure 後唯讀的模型）；多個資料處理函式時編譯期報錯——需要「查詢與更新並行」時，把共享狀態做成 `fw::Shared` 資源並拆成多個 block
  - 不重入的範圍是**整個 block 實例**：同一 block 的所有處理函式（`ON`、`ON_SYNC`、`ON_PERIOD`、`SYNC_TIMEOUT`、呼叫的回應處理、`SERVES`、`ON_EOS`）與生命週期回呼彼此互斥，不會同時執行，成員變數不需自行上鎖
  - 代價：某個處理函式執行很久時，其他埠的資料只能等待。框架偵測這種**跨處理函式阻塞**，見 §4.3

### 4.2 所有權與零複製：由簽名決定

行程框內由框架直接傳遞 `shared_ptr`，所有權規則由簽名決定：

| 使用者簽名 | 框架傳遞方式 | 行為 |
|---|---|---|
| `const T&`（借用） | `shared_ptr<const T>` | 零複製，多下游共享 |
| `Msg<T>`（持有，可存入成員） | `shared_ptr<const T>` | 零複製，參考計數 +1 |
| `T`（取值，可修改） | 複製一份 | 框架負責複製；若為唯一下游可改為移交所有權 |

- 經埠流動的資料一律為 `const`，型別系統防止共享修改造成的資料競爭
- 可修改的共享狀態只能透過正式的共享資源 API（§4.4），不經由埠
- 跨行程框時序列化，見 §4.5

### 4.3 執行與觸發模型

每個輸入埠宣告觸發策略：

| 策略 | 行為 |
|---|---|
| `trigger` | 有新資料即執行演算法 |
| `latest` | 不觸發，執行時取最新值 |
| `sync` | 多埠依時間戳對齊後觸發；預設 Approximate（規則見下方「`sync` 的配對規則」），`OPTIONS(SYNC_EXACT)` 改為 Exact |

- 單一 `trigger` 埠（或一組 `sync` 埠）有資料即執行，該處理函式 `USES` 的 latest 埠取最新值；多個資料處理函式時依宣告分派（§4.1）
- **定時觸發**：block 可宣告 `PERIOD(10ms)`，依 ROS 2 時鐘週期執行（支援模擬時間），此時輸入埠通常皆為 `latest`；模擬時間跳躍（如快速重播）時預設只觸發一次並跳過錯過的週期，宣告 `PERIOD(1s, catchup)` 則逐一補發
- **一個輸入埠只接一條上游連線**（不支援 fan-in）；多個上游時開多個輸入埠，或以內建 `Merge` 合併（§4.6）。M3 後再次確認維持此定案：同源的多個輸入也各開一個埠；每個輸入埠的 EOS 即其唯一上游的結束（§4.3），埠的佇列、統計與 `input_timeout` 也都以單一來源為前提
- **佇列策略**：每個輸入埠可宣告佇列深度與滿時策略，如 `("window", LocalBaProblem, trigger, QUEUE(1, drop_oldest))`（`drop_oldest` / `drop_newest`）；預設深度 1、保留最新；`sync` 埠需暫存多筆才能配對，預設深度 10；圖描述檔可針對實例覆寫
  - **逐筆資料流**：每筆都不能丟的輸出（IMU、輪速計等積分型資料）於輸出埠宣告 `STREAM(n)`，例如 `OUTPUTS(("imu", ImuSample, STREAM(100)))`，`n` 為建議佇列深度：
    - 連到未指定深度的輸入埠時，該輸入自動採用深度 `n`
    - 輸入埠明確指定的深度小於 `n` 時（如 1），編輯器與 `fw_container` 載入時皆警示（圖描述檔可能是手寫的）
- **資料的狀態**：佇列中的每筆資料（觸發輸入、sync 組、呼叫的回應、`SERVES` 的請求）處於以下狀態之一；處理順序、阻塞偵測、`lossless` 與 EOS 都依此判斷，不另立規則：

  | 狀態 | 條件 |
  |---|---|
  | 可執行 | 所屬處理函式的條件都已滿足，只等排程 |
  | 受阻 | 等待外部條件：sync 組尚未配對，或所屬處理函式用到的 `latest` 埠沒有值 |
  | 執行中 | 處理函式正在執行 |

  - **處理順序**：同一 block 的可執行資料依**到達順序**跨所有埠先進先出處理，不依埠的宣告順序；受阻的資料不阻擋其他資料，留在自己的佇列依佇列策略處理，條件滿足後轉為可執行
  - **阻塞偵測**只計可執行狀態下的等待（見下）
  - **閒置**：靜止，且 tap 佇列已清空（§4.10）。`lossless` driver 與 job 模式的結束判定看閒置；排空只看靜止，tap 佇列另外處理（見第 2 步之後）
  - **靜止**：整個行程框沒有可執行或執行中的資料，且沒有進行中的呼叫（瞬間狀態，由排程器判定）。**進行中的呼叫**指提供者已取走請求、尚未回應的呼叫（含存起 `Responder` 稍後回應）；請求仍在提供者佇列中受阻時屬於受阻資料，不算進行中，排空時依下方第 2 步回 `abandoned`
  - **排空（drain）**：源頭不再送入新資料後，把框內資料處理完。EOS 與 deactivate 共用同一程序：
    1. 可執行的資料照常處理，產生的新資料在框內繼續處理；進行中的呼叫等到回應或逾時
    2. 框內**靜止**後，剩下的受阻資料才確定不會再轉為可執行（latest 可能由框內其他 block 產生，靜止前不能判定）。**先做還會產生資料的收尾，每做一項就回到第 1 步**，全都做不了時才丟棄：
       - a. 未配對的 sync 組若宣告了 `SYNC_TIMEOUT` 且它可執行，逐組交給它
       - b. 受阻的 `SERVES` 請求回 `abandoned`（呼叫者的回應處理函式可能送出其他受阻資料等待的 latest）
       - c. 其餘受阻資料丟棄並記錄警示；丟棄不產生資料，排空到此結束
       - 必定結束：a 不會循環，因為 sync 埠不在環上（R3，呼叫連線也算邊），排空時源頭與 `PERIOD` 已停；b 只在回應處理函式收到 `abandoned` 仍重試時重複，這與正常運作時的無限重試相同，由 `stop_timeout` 結束，錯誤訊息指出一再重新呼叫的 `CALLS` 埠
    3. 之後依情況呼叫 `ON_EOS` 或 `ON_DEACTIVATE`
  - 框架只保證到達順序。需要依**時間戳記**排序的融合（延遲量測、多感測器 collator）由演算法自行緩衝排序，文件提供範例
- **跨處理函式阻塞偵測**：排程器記錄每筆資料的入列時間、開始執行時間，以及等待期間占用 block 的是哪個處理函式。每個統計視窗（`stats_window`，預設 1 s）結束時評估一次：若某個 `trigger` 埠的等待時間 p95 超過該埠的**容許等待時間**，且主要是被**同一 block 的其他處理函式**占用，即發出警示，例如：

  ```
  [warn] estimator: on_imu(imu) allowed wait 5.0 ms, p95 wait 38.0 ms over 200 samples / 1.0 s, occupied by on_features (mean 40.0 ms); consider splitting the high-rate work into its own block (§5)
  ```

  `allowed wait` 為預設容許等待時間（平均到達間隔）；埠宣告了 `MAX_WAIT(t)` 時改標 `MAX_WAIT`，表示門檻由使用者給定

  - **容許等待時間由使用者決定**，框架只提供預設值：未宣告時取該埠的平均到達間隔（假設資料應在下一筆到達前處理完）
  - **樣本數**：使用預設容許等待時間的埠，要累積到 `detection_min_samples` 筆（預設 20，p95 能排除單一極端值的最少筆數）才判定；不足時延到後續視窗繼續累積，平均到達間隔以同一段時間計算。明確宣告 `MAX_WAIT(t)` 的埠由使用者給定門檻，有樣本即判定。低頻或事件型的埠（如迴路閉合、`/initialpose`）未宣告 `MAX_WAIT` 時通常累積不到門檻，不會以不規則的到達間隔誤判；要監看時宣告 `MAX_WAIT`。不設啟動寬限期：啟動時真實的排隊照實回報
  - 警示註明判定所用的樣本數與時間跨度
  - 可逐埠宣告 `ON(("imu", ImuSample, trigger), &F::on_imu, MAX_WAIT(20ms))`；只緩衝、不在意延遲的埠宣告 `MAX_WAIT(fw::unbounded)` 永不警示
  - 整個 block 不需要此偵測時，於註冊宣告 `OPTIONS(MAX_WAIT(fw::unbounded))`；逐埠宣告優先於 block 宣告；圖描述檔可針對實例覆寫

  只計可執行狀態下的等待（受阻期間沒有其他處理函式占用）。警示記錄於日誌、計入執行統計並由編輯器標示於該 block；不改變健康狀態（是否視為錯誤由使用者以 `ctx.report` 決定）。單一處理函式本身太慢造成的排隊與丟棄，由一般的丟棄次數與延遲統計呈現。等待時間與到達間隔皆以實際時間計算；`lossless` 重播時到達間隔由 driver 控制、不反映現場，不做此偵測
- **`sync` 的適用範圍與逾時**：`sync` 要等所有埠都對齊才觸發，少一路時整個 block 停止執行。只用於嚴格成對、缺一半就沒有意義的資料（如雙目左右影像）；少一路仍可運作的融合改用 `ON` 搭配 `latest` / `fw::Optional`，由演算法自行判斷資料新舊
  - 可宣告逾時處理函式：某埠已有資料、超過時限仍等不到可配對的資料時呼叫，參數為各 `sync` 埠的 `fw::Optional<const T&>`（已到的有值、未到的為空），呼叫後這組不完整的資料移出佇列：

    ```cpp
    FW_REGISTER_ALGORITHM_CLASS(Fusion,
        OUTPUTS(("dets", Detections)),
        ON_SYNC((("img", Image), ("cloud", PointCloud)), &Fusion::on_pair, EMITS("dets")),
        SYNC_TIMEOUT(200ms, &Fusion::on_sync_timeout, EMITS("dets")));

    void Fusion::on_sync_timeout(fw::Optional<const Image&> img,
                                 fw::Optional<const PointCloud&> cloud,
                                 fw::Optional<Detections>& dets);   // 可回報健康狀態、記錄，或自行降級輸出
    ```

    逾時以 ROS 時鐘計算（支援模擬時間）。未宣告 `SYNC_TIMEOUT` 時沒有逾時，未配對的資料依佇列策略淘汰並計入統計
- **`sync` 的配對規則**（M5 定案）：
  - **Approximate**（Y1）：任一埠每進一筆就重算，看各埠佇列頭組成的候選組，其時間差為最大與最小時間戳記之差。只有時間戳記最舊的那一埠往前才可能變近，因此比較它的下一筆：往前後時間差變小，跳過最舊的一筆（計入未配對）並繼續；變大（「時間變遠」），目前這組就是最好的，送出。時間差為 0 時立即送出；最舊那一埠還沒有下一筆時等待。每筆資料最多用一次，每筆到達的攤銷成本為 O(埠數)。兩埠時為全域最佳；三埠以上時間差不一定單峰，可能停在局部最小
  - **Exact**：所有埠都有同一時間戳記時立即送出；有完整組送出時，比它舊的資料計入未配對
  - **`SYNC_SLOP(t)`**（Y2，選用，無預設值，只用於 Approximate）：候選組時間差超過 t 時，最舊的一筆不可能再配對（其他埠之後的資料只會更晚），立即計入未配對。未宣告時沒有上限；組內時間差一律計入統計 `sync_span`
  - **時間戳記不遞增**（Y4）：同一埠不大於前一筆的資料丟棄，計入 `sync_out_of_order` 並警示一次，不自動排序。activate 與 ROS 時鐘倒退時重設配對狀態，殘留資料計入未配對
  - **還沒配成過就丟資料**（2026-11-06 定案）：activate 後尚未形成任何一組，就有資料被丟棄（未配對或佇列溢出）時，警示一次，提示檢查各埠的時間戳記。配對不起來的 block 只是不被呼叫，沒有這條警示就完全看不出來。組形成之後的跳過是常態（Y7），不警示；中途才斷掉由 `input_timeout` 抓；宣告 `SYNC_TIMEOUT` 的 block 自行處理未配對的資料，不警示
  - **配對成功但 latest 沒有值**（Y5）：這組移入 block 的就緒組佇列，狀態為受阻，到達順序以配對完成的時間為準；深度為各 sync 埠深度的最小值，滿時丟最舊的並計數
  - **逾時的計時與組成**（Y6）：每筆以到達時的 ROS 時鐘起算；最早到達的資料為錨點，到時後組成一組：Exact 只取與錨點同時間戳記的資料；Approximate 取各埠的佇列頭，有 `SYNC_SLOP` 時超出範圍的留在佇列。每次逾時交出一組，其餘資料各自計時。組成的一組各埠都有值時（只差確認用的下一筆）交給 `ON_SYNC`，不算逾時
  - **被跳過的資料不交給 `SYNC_TIMEOUT`**（Y7）：只計入未配對。速率不同時跳過是常態；`SYNC_TIMEOUT` 只由逾時與排空觸發
  - **排空與 EOS**（Y8）：不會再有新資料時，配對器先把等待確認的完整組交給 `ON_SYNC`，其餘依逾時的組法逐組交給 `SYNC_TIMEOUT`，沒有宣告或不可執行時走排空第 c 步。某一埠已 EOS 即視為該埠沒有下一筆，可提前確定配對；block 結束仍要所有 sync 埠都 EOS
  - **阻塞偵測**（Y9）：`ON_SYNC` 可宣告 `MAX_WAIT(t)`，以組為單位偵測
  - **統計**：`PortStats` 的 `sync_unmatched`、`sync_out_of_order`；`BoxStats::syncs` 的組數、逾時次數、`ready_dropped`、`span`。組的等待時間記在第一個 sync 埠。佇列溢出沿用 `dropped`
  - **實作**：配對規則為純函式（`src/sync_match.hpp`），sync 埠的資料本身不可執行，只有組才進排程；`SYNC_TIMEOUT` 在描述子中是 `kind == data`、與 `ON_SYNC` 同一組觸發埠，R1 / R6 與 EOS 判定因此不需另外處理
- **呼叫連線（call）**：需要「發出請求、等回應再繼續」時使用，圖內 block 之間與外部 ROS service（§4.7）共用同一套 API：

  ```cpp
  FW_REGISTER_ALGORITHM_CLASS(PoseInit,
      ON(("gnss", NavSatFix, trigger), &PoseInit::on_gnss, USES("align")),   // 內部 ctx.call("align", req)，不阻塞
      CALLS(("align", NdtAlign, MAX_INFLIGHT(1), TIMEOUT(2s)), &PoseInit::on_align));

  FW_REGISTER_ALGORITHM_CLASS(NdtMatcher,
      SERVES(("align", NdtAlign), &NdtMatcher::serve), ...);

  void PoseInit::on_align(const fw::Reply<NdtAlign>& r);   // r.request()、r.ok()、r.response() / r.error()
  void NdtMatcher::serve(const NdtAlign::Request& req, fw::Responder<NdtAlign> res);  // 可當場 res.reply()，或存起來稍後回應
  ```

  - **每次呼叫恰好一個回應**：成功，或 `failed`（提供者以 `res.fail(message)` 回報失敗，如 §4.8 寫入失敗）/ `timeout` / `unavailable` / `busy` / `abandoned` 其中之一，由框架保證，呼叫者不會無限等待。deactivate 時進行中的呼叫隨排空完成（§5）；唯一例外是排空超過 `stop_timeout` 而重啟整個行程，此時行程內的一切隨之消失
    - 提供者回應太晚：呼叫者已收到 `timeout`，遲到的回應丟棄並計入統計
    - 請求還在提供者佇列中就逾時：移出佇列、提供者不會收到（不做白工，也不會在呼叫者以為失敗後才產生副作用），計入統計；它也不再佔用佇列空間，有效的請求不會被擠掉
    - 提供者沒回應就丟掉 `Responder`（或 block 被銷毀）：框架自動回 `abandoned`
    - `abandoned` 表示提供者已放棄這個請求，不應重試；`timeout` / `busy` 才適合重試，且應有次數上限（文件說明）
    - 請求在排空時仍受阻而被丟棄（見「資料的狀態」）：同樣回 `abandoned`
  - **逾時以實際時間計算**（時鐘原則，見下方「時鐘」）。預設 1 s，可宣告 `TIMEOUT(...)`
  - **同時進行的呼叫數**：`MAX_INFLIGHT(n)`（預設 1），超過時立即回 `busy`。提供者的請求佇列長度因此有上限（各呼叫者 `MAX_INFLIGHT` 之和），請求不會因佇列滿而被丟棄（在佇列中就逾時的請求會移出，見上方）
  - **圖上是一條「呼叫者 → 提供者」的連線**，回應不另成一條：R1 / R6 將它視為該方向的 trigger 連線。因此呼叫連線構成的環（A 呼叫 B、B 又呼叫 A）在載入時即被 R1 擋下，不會出現互等到逾時的情況
  - 一個 `CALLS` 埠只能接一個提供者（同「輸入埠只接一條上游」，§4.3）；一個提供者可服務多個呼叫者；block 不可呼叫自己；呼叫連線限同一行程框（跨框改用 `ros_service_in` / `out`）
  - `ctx.call()` 與 `res.reply()` 比照輸出，於函式返回後才送出（R4）；在處理函式以外（如使用者自己的執行緒）呼叫 `res.reply()` 時立即送出，此時沒有處理函式在執行、也不持鎖，R4 要防止的重入與持鎖觸發不會發生；`on_align`、`serve` 都是處理函式，適用不重入、到達順序、`MAX_WAIT`、`USES` / `EMITS`；`ctx.call()` 只能在 `USES` 該呼叫埠的處理函式中使用（§4.1）
  - 不提供同步呼叫（呼叫中等待回應會占住 worker，互相呼叫時死結）
  - `fw::Reply` 附帶原請求，呼叫者據此對應狀態；時間戳記見「時間戳記」
  - 呼叫者在等待期間照常處理其他輸入；它重複「收到回應就再呼叫」時，速率受 `MAX_INFLIGHT` 與對方處理速度限制，文件提醒
  - **巢狀呼叫的逾時**：提供者自己也呼叫別人時（A → B → C），若 A→B 的 `TIMEOUT` 不大於 B→C 的 `TIMEOUT`，A 會先逾時、B 的結果白算；編輯器與 `fw_container` 載入時沿呼叫鏈檢查並警示（`ros_service_in` 也是呼叫者）
  - **適用範圍**（文件說明）：呼叫連線用於粗粒度請求（對齊、存檔、重定位，每秒數次以內）；每次運算要做上千次的細粒度查詢（碰撞檢查、距離查詢）每次都經排程器往返，應改以資源讀取（`fw::Shared` read / `NONBLOCKING`）
- **行程框內**：由框架自有排程器實作上述語意，不經過 rclcpp；執行緒模型為**混合式，以分派為主**：
  - 每個行程框有一組 worker pool（數量可於圖描述檔設定）；每個 driver 有獨立執行緒
  - driver 的 `emit` 與 `PERIOD` / `ON_PERIOD` 觸發**一律分派**至 worker pool，driver 執行緒只負責 IO
  - block 執行完畢後，**第一個可執行的下游直接在同一執行緒接續執行**，其餘下游分派至 worker pool；串成直線的鏈享有 inline 低延遲，分叉處並行
  - 若該下游為不重入且正在執行中，則不接續，資料依其輸入埠佇列策略等待
  - 若該下游已有更早到達的可執行資料（處理順序規則），或取不到其宣告的資源鎖（§4.4），同樣不接續，改為排入佇列
  - 沒有下游可接續而 block 自己還有下一筆可執行時，同一執行緒接著跑它；連續 16 次後若 pool 裡有工作在等，改為排到 pool 尾端（2026-11-13）。否則每次執行完都還有下一筆的 block（每次 tick 都再要求 tick 的 `Repeat(-1)` 樹、進來的速度不低於處理速度的輸入）會一直佔住該 worker，已排進 pool 的其他工作永遠輪不到；`workers: 1` 時整個框停住
  - **在 worker 上等資源**（2026-11-13）：`ON_EOS`、行為樹結束時的 halt、重啟時的生命週期回呼不經由 claim，而是在 worker 上等到資源為止。claim 一成立就持有資源，但它的工作可能還在 pool 裡排隊；所有 worker 都在這樣等時（`workers: 1` 時只要一個）那份工作永遠不會執行，框鎖死。因此 worker 進入等待時 pool 補一條替身執行緒（套用同樣的框優先權）接手 pool 裡的工作，原 worker 拿到資源後替身做完手上那件就離開。只用於框的 worker pool；plugin 的寫入執行緒不補（它的回呼必須留在同一條執行緒上）
    - 2026-11-16 補定：替身是框架自己的執行緒，行程執行緒數的檢查（下方「執行緒預算」的執行期檢查）要扣掉執行中的替身。原本沒扣：兩個以上的 worker 同時在等資源、而且等過一個 `stats_window` 時，框會印出 `exceeds its thread budget`，把人引向 OpenMP 之類不相干的方向（讀程式發現，以 `threads` 的 `a_stand_in_is_not_a_thread_over_the_budget` 重現：修正前 3/3 失敗）。統計中的 `process_threads.current` 也因此不含替身。替身離開時先減計數、執行緒才真的結束，中間有極短的時間多算一條
    - 較乾淨的做法（未做，下次改到這一帶時再評估）：讓 `ON_EOS`、halt、重啟的回呼也成為 claim 處理的待執行工作（如同 `tick_pending`），和一般工作排同一個 FIFO 等待名單、不占 worker，替身與 1 ms 的輪詢就都不需要。要動到 EOS 與重啟的時序
- **跨行程框**：邊界轉為 ROS 2 pub/sub，接收端再進入框架排程器
  - topic 名稱 `/fw/<來源框>/<block>/<port>`，每個輸出埠一個 topic；同一輸出接到多個框時共用該 topic，各接收框各自訂閱（依用途最多兩個，見 QoS）
  - **跨框 topic 的型別為 fw 信封 `fw_msgs/msg/Envelope`**：信封時間戳記、序號、內容型別名稱、內容（原型別 `.msg` 形式的 CDR 序列化）。信封與內容各自完整保留，`header` 原樣傳遞，任何具 `.msg` 形式的型別都能跨框（不要求含 Header）。接收端核對內容型別名稱，不符（兩框的 block 版本不一致）時依 `type_mismatch` 計入統計並記錄
  - **序號**：每個 publisher 從 1 起遞增；接收端看到缺口即計入「傳輸遺失」（best_effort 連線丟了多少筆因此可見）；每筆信封另帶送出端行程的 **run id**（M4 S8），run id 改變表示送出端行程重啟，接收端重新起算，不計遺失；送往 latest 埠的 subscription 不計缺口（latest 只取最新一筆，略過的不算遺失，不論 QoS）
  - `/fw/<box>/...` 跨框 topic 屬框架內部，外部 ROS 工具看到的是信封型別；要以原型別觀察或錄製內部資料用 tap，其 topic 為 `/fw/tap/<box>/<block>/<port>`，原型別（§4.10）。`tap` 因此不可作為行程框名稱。與外部節點互通的 topic（ROS 輸入、transport 對外）一律為原型別
  - 序列化在執行完處理函式的 worker 上進行（與框內送出同一時機，R4），每個跨框輸出的序列化時間計入統計；之後如有需要再改為每框一條送出執行緒
  - 圖描述整張圖（所有行程框），每個 `fw_container` 讀同一份圖、只執行自己的行程框
  - **QoS 由連線宣告推導**：接到 **latest 埠**（不論上游是否宣告 `STREAM`，latest 優先）→ reliable、transient_local、depth 1（保留最後一筆，比照 `/tf_static`：接收框比上游晚啟動或重啟時，仍能拿到最後一筆，不會因上游很少送而永遠沒有值）；上游輸出宣告 `STREAM(n)` → reliable、depth n；其餘 → best_effort、depth 與接收端佇列深度相同；`mode: job` 一律 reliable（見 EOS）；圖描述檔可逐連線覆寫。DDS 層與接收端佇列的深度一致，`STREAM` 的「每筆都要」不會在進入框架前失效
    - 同一輸出接到多個框時共用一個 publisher：任一連線需要 reliable 即用 reliable（reliable 的 publisher 也與 best_effort 的 subscriber 相容），depth 取各連線最大值，任一連線接 latest 埠即用 transient_local（volatile 的 subscriber 與之相容，只是不收歷史）；每條連線的 subscription 各自依規則推導。一律 keep_last
    - 接收端依用途最多兩個 subscription：送往 latest 埠的用 transient_local，只送進 latest 埠，於 activate 時建立、deactivate 時釋放（每次啟用都重新取得上游最後一筆，停用期間被拒收的更新因此不會遺失）；送往 trigger / sync 埠的用 volatile，configure 時建立。同一輸出在同一接收框同時接了兩種埠時才會有兩個，避免重啟後過期的那一筆觸發處理函式；兩者各自追蹤序號，新建立時重新起算，不計遺失
    - 圖上把接 latest 埠的連線覆寫為 best_effort 時警示：DDS 不保證 best_effort 能把歷史送給後加入的訂閱者，後啟動的框可能拿不到值
    - 送出端每個輸出的 DDS writer 保留最近 depth 筆序列化內容（只接 latest 埠時為 1 筆），不隨接收框數增加；同一輸出也接了 `STREAM(n)` 或較深的佇列時，後啟動的 latest 訂閱者會一次收到這些歷史，latest 埠只留最後一筆，結果仍正確；兩框都重啟時，上游重新送出前下游仍沒有值
    - 文件說明：大型狀態（地圖等）優先同框以快照 / `fw::Shared` 零複製存取；需要跨框時送局部、降解析度的版本或變更事件，代價主要在每次的序列化與傳輸。跨框輸出統計每筆序列化大小（總量、最大值），可據此找出過大的輸出。activate 後上游的最後一筆要等 DDS 配對完成才會到達，第一次啟動時用到該 latest 埠的處理函式會受阻一小段時間，屬預期行為（受阻時間計入統計）
    - 覆寫只存在於圖（程式碼宣告預設、圖覆寫，同佇列與 `MAX_WAIT` 的「圖 > 埠 > block」），不回寫程式碼，編輯器顯示實際生效的 QoS 與其來源。加強（best_effort → reliable、加大 depth）允許；削弱 `STREAM(n)` 的保證（改為 best_effort 或 depth 小於 n）為載入錯誤，要削弱須改程式碼（接 latest 埠的連線除外：latest 本來就只取最新一筆，見附錄 C）
- **同機快速連線 `link: shm`**（2026-11-18 定案，§6「同機快速連線」）：跨框連線可改走框架自己的共享記憶體 ring，不經 DDS。仍是兩個行程，框的隔離（崩潰、優先權、生命週期、函式庫、單框重啟）不變。動機：`ekf_nav` 的感測器資料（265 筆/秒）一筆的傳輸成本，Mac VM 上 rclcpp / Fast DDS 約 209 µs、ring 約 51 µs，延遲 p50 205 µs → 79 µs；ring 剩下的幾乎只有跨行程的那一次喚醒
  - **宣告**：連線長格式的 `link: shm | ros`。沒寫的跨框連線依這次執行的 **profile**：`dev`（預設）走 ros、`prod` 走 shm；寫了就固定，不隨 profile。profile 是執行的設定，不寫在圖裡：`fw launch --profile dev|prod`；產生的 launch 檔有 launch 參數 `profile`，預設為產生時給的值（`ros2 launch <file> profile:=dev` 可臨時切換），由它傳給每個 `fw_container --profile`。編輯器的 Run 一律 dev。profile 只決定這一件事；要讓 prod 改變其他行為須另外定案並寫在這裡
  - **只限同一台機器**：跨機台之後由 transport 層交握（§4.12），不經此路徑
  - `link` 只能寫在兩個框之間的連線上，寫在框內連線、URI 或 ROS 邊界上為載入錯誤。`fw check --profile` 印出每條跨框連線實際用的傳輸
  - **兩種傳輸的語意相同，只換傳輸**：ring 的每一格存的就是信封的位元組（時間戳記、序號、run id、型別名稱、內容），接收端走同一段程式（序號與遺失、run id、型別核對、EOS、統計、經 IngressLane 在 worker 上反序列化）。flow（EOS 狀態）照舊走 DDS
  - **ring**：送出端擁有，每個輸出一條（接到多個框也只寫一次）；每個接收端（框 × 用途，同上方 subscription 的規則）在 ring 上有自己的登記與讀取位置。寫滿覆寫最舊的，送出端從不等接收端，卡住或崩潰的接收端不影響送出端。深度為連線推導的 depth，等同 DDS 的 keep_last(depth)；同機沒有傳輸遺失，reliable 與 best_effort 結果相同。被覆寫而沒讀到的，以序號缺口計入傳輸遺失
  - **沒有大小上限**：訊息超過格子大小時，送出端換一段新的資料區，格子至少加倍、且不小於該訊息（以 4 KB 為單位），並在舊資料區標記它的結尾，接收端讀完即換過去；兩種 profile 因此都沒有大小限制。一個輸出占用「深度 × 最大訊息大小」的 `/dev/shm`，pages 在建立時就保留（`posix_fallocate`），`/dev/shm` 不夠時是一個錯誤（記錄、該筆遺失），不是之後寫入時的 SIGBUS。容器內 `/dev/shm` 預設 64 MB，但 `fw new` 的開發容器以 `--ipc=host` 執行，用主機的 `/dev/shm`（`--shm-size` 此時被忽略，2026-11-18 實測：6.8 GB 對 64 MB），範本不必改；1080p 影像 `STREAM(8)` 約 50 MB（2026-11-18 實作補定：原本格子一律以 2 的次方加倍，同一個測試要 64 MB，fwdev 的 `/dev/shm` 放不下）
  - **latest（transient_local）**：接收端 activate 時從 ring 的最後一筆開始讀；非 latest 從登記當下的位置開始，不收登記之前的資料（同 volatile）
  - **交握**（2026-11-18 實作補定：改由 flow 帶，不另開 `/fw/<box>/links`）：每個輸出在 `fw_msgs/msg/FlowOutput` 多兩個欄位，`over_ros`（是否在 DDS 上送）與 `ring`（ring 的名稱，沒有時為空）。接收框本來就訂閱每個送出框的 flow（reliable、transient_local、depth 1），不必多一個 topic 與它的 entity。有 ring 的框在 configure 時就發一次 flow（原本只在 activate 與 EOS 時），job 的接收框才能在 activate 前接上。接收端自己的 doorbell 名稱寫在 ring 上它那一格，送出端看到就開啟。送出端行程重啟時 ring 名稱改變（新的 flow），接收端換過去，序號依 run id 重新起算（同 DDS）。接收端比對每個輸入：自己走 shm 而對方沒有 ring，或自己走 DDS 而對方 `over_ros` 為否，即兩邊的 profile 不同：記錄錯誤，收到這條連線的 block health 為 error（source `ros`），不會悄悄收不到；兩個方向都由接收端發現。`/dev/shm` 不可用時 configure 失敗並說明，不退回 DDS（框架不猜）
  - **喚醒**：每個接收框一個 doorbell（共享記憶體中的 futex 字）；送出端寫完一筆，接收端正在睡時才喚醒它。有 shm 輸入的框多一條 shm 收件執行緒：醒來後取出各 ring 的新資料，交給該輸入的 IngressLane（同 DDS 從資料執行緒進來）。這條執行緒屬框架（同 tap 執行緒），不計入執行緒預算
  - **job 模式**：「等接收框都就緒」看接收端在 ring 上的登記；結束前「等已送出的被收到」看各接收端的讀取位置，上限同為 `eos_timeout`
  - **清理**（2026-11-18 實作補定：名稱帶 pid 與 ROS domain，不帶 run id）：segment 名稱為 `/fw.<uid>.d<ROS_DOMAIN_ID>.<box>.<pid>.<n>.<ring|data|bell>`。外層行程知道內層的 pid（run id 是內層自己抽的），內層結束後即刪除該 pid 的 segment；新的內層 configure 時刪除同一框、其行程已不存在的 segment。domain 在名稱裡：ctest 平行跑的測試各在自己的 domain，同名的框不會互刪。物件（ring、doorbell）釋放時刪除自己的 segment
  - **job 的 activate 與 flow**（2026-11-18 實作時發現）：`Container::activate` 持有 lifecycle 鎖呼叫 `before_start`（等接收框就緒），而資料執行緒的 flow callback 在 `apply_flow` 裡讀 `state()` 要同一把鎖，於是 activate 期間到達的 flow 卡住資料執行緒。走 DDS 時 `before_start` 不靠 flow，看不出來；shm 的接收端要從 flow 取得 ring 才接得上，兩框互相送資料的 job 會互等到 `connect_timeout`（`ros_eos_fuzz_shm` 的 seed 1025）。`apply_flow` 改讀不等待的 `state_now()`（核心的狀態改為 atomic）：activate 期間到達的 EOS 狀態由 `on_activate` 結束時再套用一次（原本就有）
  - 不做（之後另議）：接收端在被喚醒的執行緒上直接執行處理函式，再少一次交接
- 時鐘：統一走 ROS 2 時鐘（支援 `use_sim_time`），重播 mcap 時使用模擬時間。**原則**：與資料語意有關的時間（時間戳記、`PERIOD` / `ON_PERIOD`、`SYNC_TIMEOUT`、`input_timeout`）用 ROS 時鐘；防止卡死的逾時與效能量測（呼叫 `TIMEOUT`、`stop_timeout`、跨框 EOS 逾時 `eos_timeout`、阻塞偵測）用實際時間，因為模擬時間在 `lossless` 下會凍結

#### 時間戳記

**唯一依據為 `Msg<T>` 信封上的時間戳記**。型別內的 `header` 是**訊息內容**，框架在框內與跨框都不修改它；兩者可以刻意不同（如 `header.stamp = 0` 表示查最新 TF、`header` 存感測器硬體時鐘），只有在與外部 ROS 節點的邊界依明確設定互相轉換：

- driver 於 `emit` 時設定（感測器取樣時間）
- 處理函式的輸出預設繼承**觸發它的那筆資料**的時間戳記；沒有觸發資料的取當下 ROS 時鐘時間。使用者可明確覆寫（`Msg<T>&` 輸出搭配 `fw::make_msg`）：

  | 觸發來源 | 輸出的時間戳記 |
  |---|---|
  | trigger 埠 | 該筆輸入 |
  | sync 組 | 第一個宣告的 sync 埠的時間戳記（Y3）；各埠自己的時間戳記以 `Msg<T>::stamp()` 讀取 |
  | `SYNC_TIMEOUT` | 已到資料中最早者 |
  | `CALLS` 回應 | 回應的時間戳記（即原請求的） |
  | `SERVES` 請求 | 請求的時間戳記 |
  | `PERIOD` / `ON_PERIOD`、`ON_EOS` | 當下的 ROS 時鐘時間（`lossless` 重播的 `ON_EOS` 即最後一筆資料的時間）；`catchup` 補發的觸發為各自原本排定的時間 |

- 呼叫連線：請求繼承呼叫當下觸發輸入的時間戳記，回應繼承請求的時間戳記
- 以 `Msg<T>` 轉送的訊息保留原本的信封（含時間戳記），不繼承觸發輸入的時間戳記
- **讀取輸入的時間戳記**：輸入參數宣告為 `Msg<T>`（或 `const Msg<T>&`）時可呼叫 `stamp()`；`latest` 埠可宣告為 `fw::Optional<Msg<T>>`（無值時為空）。`const T&` 仍為最簡寫法，不需要時間戳記時使用
- `latest` 上的事件型回饋（如重定位結果）每次執行都會讀到同一筆，演算法以時間戳記判斷是否為新值；文件提供範例
- ROS 邊界（外部節點）進入：ROS 輸入埠逐埠設定 `stamp`
  - `header`（含 header 的型別預設）：取 `header.stamp`；為 0 時**丟棄**，計入 `zero_stamp`、警示一次並回報 degraded（訊息提示改用 `header_or_receive`）。不自動改用接收時間：那是替使用者猜，且會悄悄混用兩種時鐘
  - `header_or_receive`：取 `header.stamp`，為 0 時改用接收當下的 ROS 時鐘（明確接受混用）
  - `receive`：接收當下的 ROS 時鐘；不含 header 的型別只能用它（因此是其預設，不需設定），含 header 的型別也可選用。不採用 DDS 的 source timestamp（發送端系統時間，`use_sim_time` 下錯誤）
  - 不含 header 的型別設定 `header` / `header_or_receive` 為載入錯誤；`header` 內容原樣保留
- ROS 邊界對外送出：ROS 輸出埠設定 `stamp: envelope`（含 header 的型別預設，以信封時間戳記寫入 `header.stamp`）或 `stamp: message`（保留處理函式寫入的值）；不含頂層 header 的型別設 `envelope` 為載入錯誤。實作見 §4.12
- 跨行程框與 tap 錄製不經過 `header`：信封時間戳記另外攜帶（§4.3 跨行程框、§4.10），訊息內容原樣傳遞
- 讀資料時間用 `Msg<T>::stamp()`；`header.stamp` 是使用者自己的欄位，框架不保證它等於信封時間戳記
- 框架內的 `sync`、延遲統計只看信封；無 `header` 的型別同樣適用

#### 錯誤處理

- 排程器維持**單一集中呼叫點**，所有 block 經此呼叫，以便日後加入錯誤處理
- 捕捉 block 拋出的例外，記錄後跳過該次執行，並計入 block 健康狀態（§5）
- 出錯後的處理（回報、重啟、整框停止）依圖描述檔的 `on_error` 設定（§5）
- 後期：watchdog、deadline 監控（於同一呼叫點加入）
- 段錯誤無法於框架層處理，只能靠行程框隔離；崩潰後的處理見 §5 `on_crash`

#### 輸出送出時機與 latest 無值

- 輸出一律在**函式返回、釋放資源鎖之後**才送出；不會在呼叫中遞迴觸發下游，也不會在持鎖狀態下觸發下游
- `latest` 埠尚未收到任何資料時，**用到它的處理函式**預設不執行，等它用到的 `latest` 埠皆有值，期間觸發資料處於「受阻」狀態（見「資料的狀態」）；其他處理函式照常執行。以下兩種例外：
  - 埠宣告 `INIT(value)` 初始值
  - 參數宣告為 `fw::Optional<const T&>` 或 `fw::Optional<Msg<T>>`，無值時為空，由演算法自行處理

#### 環

允許圖中有環（迴路閉合、回饋控制、ack 等）。`fw_container` 載入時與編輯器皆做靜態檢查：

| 規則 | 防止的問題 |
|---|---|
| R1 環上至少一條 `latest` 連線 | 無限觸發 |
| R2 環上的 `latest` 埠必須有 `INIT`，或每個 `USES` 它且位在環上的處理函式都宣告為 `fw::Optional`（`const T&` 或 `Msg<T>`）；違反時報錯，並提示到該 block 的註冊加上 `INIT` 或改參數型別。由「保證初值」的 filesystem 資料來源（§4.8）餵入的 `latest` 埠視為已初始化（activate 時必定先送出初值，見 §5），不需 `INIT` | 啟動時互相等待（死鎖） |
| R3 `sync` 埠不可在環上 | 永遠對不齊 |
| R4 輸出於返回後送出（見上） | 重入遞迴、持鎖觸發下游 |
| R5 不提供阻塞式佇列策略；環上連線可能丟資料時（如佇列深度 1）編輯器警示 | 背壓死鎖、回饋事件遺失 |
| R6 EOS 判定只看 `trigger` / `sync` 連線，以輸出埠為單位；等待圖（含 `ON_EOS` / `PERIOD` 送出的輸出）有環即載入錯誤（見下方 EOS） | 結束時互相等待 |

- **以處理函式為單位分析**：R1–R3 中「輸入 → 輸出」的邊，只在「由該輸入觸發的處理函式 `EMITS` 該輸出，或 `USES` 該呼叫埠」時成立。R6 的 EOS 判定同樣以處理函式（輸出埠）為單位：以 block 為單位時，R1 允許的「回饋送到另一個處理函式」會讓兩個 block 互等
- 編譯期融合同樣以 `latest` 連線切開環後排序
- 回饋資料過時（例如根據舊地圖算出的修正量）由演算法處理；輸出繼承觸發輸入的時間戳記，接收端可據此判斷

#### 結束訊號（EOS）與 job 模式

- driver 呼叫 `ctx.eos()` 送出 EOS（例如 mcap 讀完、資料集讀完），沿連線往下游傳遞
- 跨行程框：資料 topic 為 fw 信封（§4.3），EOS 走控制 topic `/fw/<box>/flow`，以目前狀態標明各連線是否已結束及最後一筆的序號；接收端收到該序號的那筆才視為結束（資料與控制為不同 topic，到達順序不保證）。job 模式下跨框連線使用 reliable QoS；任何模式都以逾時作為保險（service 模式的 best_effort 連線可能丟資料，最後一筆收不到時逾時結束並記錄）
- **判定規則**：只看 `trigger` / `sync` 連線，`latest` 連線一律不計（參數來源等永遠不會送出 EOS）：
  - block 的所有 trigger / sync 上游皆送出 EOS 後，依「資料的狀態」的排空程序處理完自己的佇列，再呼叫其 `ON_EOS` 處理函式收尾（存檔、輸出結果；可 `USES` / `EMITS`，§4.1）
    - `ON_EOS` 用到的 latest 埠沒有值時不呼叫它（框架不補值）：block 健康狀態轉為 error 並記錄原因；`mode: job` 以非零結束碼結束
  - 沒有 trigger / sync 上游的 block（`PERIOD`、只有 latest 輸入）：等所有資料源頭皆送出 EOS、框內所有佇列清空且沒有進行中的呼叫後才結束
  - 呼叫連線：呼叫者等自己發出的呼叫都收到回應才呼叫 `ON_EOS`；提供者在所有呼叫者都送出 EOS、手上的 `Responder` 都已回應（或逾時）後才收尾
  - 共享資源：寫入者的 `ON_EOS` 先於讀取者
  - 一般處理函式的環已由 R1 排除，`ON_EOS` / `PERIOD` 送出的輸出所成的環由 R6 載入檢查排除，判定一定會結束
- 所有 block 完成 `ON_EOS` 且行程框閒置（tap 已錄完）後，行程框結束；圖描述檔可設定 `mode: job`（全部結束即退出行程）或 `mode: service`（預設，常駐）
- 用途：離線批次處理（如 HBA）、mcap 重播結束時輸出軌跡與評估結果
- **源頭是否會結束**：只有呼叫 `ctx.eos()` 的 driver（mcap、資料集）會結束；即時感測器 driver、ROS 輸入、`tf_in`、`ros_service_in`、filesystem 資料來源永不送出 EOS。`mode: job` 卻接有永不結束的觸發源頭時，編輯器與載入時警示
- **不停的迴圈接在依來源規則結束的 block 之後**（2026-11-14）：沒有需等待的處理函式的 block（例如只有 `PERIOD`）要等框內來源都結束且框靜止才結束；樹裡每次 tick 都再要求 tick 的迴圈讓框一直不靜止，而迴圈要等上游結束才被 halt，兩邊互等，框不結束。迴圈會不會自己停（子節點失敗或成功）從樹檔看不出來，自己會停的迴圈是合理用法且實測會正常結束，所以載入時只警示（任何模式，code `endless_loop`），不報錯。條件：樹沒有 `tick: period`；有 `num_cycles: -1` 的 `Repeat`、`num_attempts: -1` 的 `RetryUntilSuccessful` 或 `KeepRunningUntilFailure`，且其子樹內沒有會等待的節點（`Sleep`、`Delay`、`WaitValueUpdate`、stateful 的 leaf；等待期間框是靜止的）；樹的結束經等待圖接到一個依來源規則結束、且其來源會結束的 block（含樹本身沒有接任何 trigger 的情況）。訊息指出迴圈節點與那個 block，建議給迴圈上限、加會等待的子節點，或給那個 block 一個 trigger 輸入。測試：`eos_fuzz` 的 `a_loop_without_a_limit_behind_a_period_block`（會停的、會等的實際跑到結束；不會停的只驗證警示）
- **永遠不會被呼叫的 `ON_EOS`**：等待鏈（R6 的等待圖；沒有需等待的處理函式的 block，其結束節點等待同框所有觸發源頭與跨框的 trigger 輸入，框內沒有任何觸發源頭時永不結束）接到 ROS 輸入、`ros_service_in` 或沒有觸發源頭的框的 block，其 `ON_EOS` 永遠不會被呼叫（例如提供 `/finish_trajectory` 的 `SERVES` 處理函式要等所有呼叫者做完，而 `ros_service_in` 永不結束）。任何模式都於載入時警示，訊息列出整條等待鏈；框架不替使用者結束它們。內建的寫入器（`out://`、`state://`）也有 `ON_EOS`，但只在等待鏈上沒有已被警示的 block 時才警示（2026-11-16）：接在已警示的 block 後面時，原因已經說過了，而且它在 cleanup 時一樣會關檔；單獨出現時，它是資料永不結束（job 不會自己結束）的唯一訊號。測試 `ros_writers` 的 `writer_on_eos_warning`。文件說明：要在資料結束時存檔或做最終優化，另存一份不含這些源頭的 job 圖，或把收尾放進 `ON_DEACTIVATE`（停止時一定會呼叫）
- **`PERIOD` 隨 block 結束而停止**：block 結束時先停止 `PERIOD` 再呼叫 `ON_EOS`，結束後不再觸發。只在 `ON` 緩衝、在 `ON_PERIOD` 才處理的 block（如 robot_localization 的濾波更新、LIO-SAM `loop_closure` 的最後一次搜尋），最後一段資料要在 `ON_EOS` 裡處理完（文件說明）
- **實作規則（M3 定案）**：
  - **以輸出埠為單位判定**（與 R1 同為處理函式層級；以 block 為單位時，R1 允許的「修正回饋送到另一個處理函式」會讓兩個 block 互等）。一個輸出在所有可能 `EMITS` 它的處理函式都做完時結束：
    - 一般處理函式：它的 trigger / sync 輸入都已收到 EOS，且佇列中沒有它的資料
    - `CALLS` 回應處理函式：`USES` 該呼叫埠的處理函式都做完，且呼叫都已回應
    - `SERVES` 處理函式：所有呼叫者對它的呼叫埠都已做完，且沒有尚未回應的請求
    - `PERIOD` / `ON_PERIOD` 與 `ON_EOS` 送出的輸出：block 結束時才結束
  - 輸入埠的 EOS 即其上游輸出結束（一個輸入埠只有一條上游，§4.3）；沒有接上游的 trigger 埠不需等待
  - **block 結束**：`PERIOD` 以外的處理函式都做完，且受阻資料收尾完畢（對該 block 套用排空的 a / b / c 步驟。時機：受阻資料等的 latest 埠，其上游輸出已結束、沒有接上游、或上游是 ROS 輸入時，值不會再來，立即收尾；上游是框內仍在執行的 block（含只送 latest 的 driver）時一直等它，因為之後仍可能送值；跨框的 latest 無法得知，等框內所有觸發源頭都結束且框**靜止**才收尾）→ 停止 `PERIOD`、呼叫 `ON_EOS`（時間戳記為當下 ROS 時鐘）、結束其餘輸出。沒有任何需等待的處理函式的 block（只有 `PERIOD` 或只有 latest 輸入）等框內所有觸發源頭（接到 trigger / sync 埠的 driver 與 ROS 輸入，框內或別框的埠都算；`ros_service_in`；跨框 trigger 輸入）都結束且框靜止。只接 latest 埠的源頭不算，跨框也一樣（只接別框 latest 埠的 ROS 輸入或即時 driver 不會讓自己的框結束不了），與 `mode: job` 的警示同一標準；**框沒有任何源頭時永不結束**（如心跳，跑到被停止）
  - **R6 的載入檢查**：以「輸出 → 它等待的輸入 / 呼叫者」建立等待圖（沒有需等待的處理函式的 block，其結束等待同框的觸發源頭與跨框 trigger 輸入的上游輸出；源頭本身不等待任何東西），有環即載入錯誤，訊息列出環上各段並提示改為 latest 或不從 `ON_EOS` / `PERIOD` 送出該輸出。一般處理函式的環已由 R1 排除；仍可能形成環的是 `ON_EOS` / `PERIOD` 送出的輸出。M4 的資源（寫入者先於讀取者）加入同一張等待圖
  - driver：`ctx.eos()` 後再 `emit` 為錯誤（拋出例外），之後返回 `run()` 為正常結束。未呼叫 `ctx.eos()` 即結束（error）時視為「資料流帶錯誤結束」，照樣往下游送 EOS；設 `on_error: restart` 且仍會重啟時不送，放棄重啟時才送
  - `ON_EOS` 用到的 latest 沒有值而不呼叫、拋出例外、或 block 因重啟失敗沒有實例時：block 為 error，照樣結束並往下游送 EOS
  - deactivate 期間不再呼叫新的 `ON_EOS`（停止不是資料流結束），執行中的照常完成；再次 activate 時 EOS 狀態全部重設（driver 重新執行 `run()`，等於重新跑一輪）
  - **跨框**：每個框以 `/fw/<box>/flow` 發布**目前狀態**（`fw_msgs/msg/Flow`：每個跨框輸出是否已結束及最後一筆的序號），reliable、transient_local、depth 1，狀態改變時與每次 activate 時重新發布（activate 時只重設「已結束」；序號跨輪累計不歸零，接收端拿它和信封序號比對）。只保留目前狀態而非事件歷史：transient_local 的歷史由送出端行程自己保存，晚加入的接收端收到的必為活著的送出端的最新狀態，不會收到上一輪的 EOS。接收端看到序號等於回報序號的那筆資料，且該筆已送進框內（或被拒收）之後，即視為該連線結束（EOS 不會超前最後一筆資料）（中間遺失的照常計入傳輸遺失）；最後一筆本身遺失時，於行程框設定 `eos_timeout`（實際時間，預設 5 s）後結束並記錄缺少的筆數。送出端開始新的一輪時，接收端已結束的 block 不會恢復，需重新 activate（文件說明）。**送出端行程重啟**（M4 S8 定案）：每個行程（`fw_container` 內層）啟動時產生 64-bit 隨機 run id，寫入每筆信封（`Envelope` 欄位順序 `stamp, seq, run, type, payload`，三個 8-byte 欄位在前）與 Flow 的每個輸出（回報 (run, 最後序號)）。接收端以 (run, 序號) 比對：只在收到 run 相同、序號等於回報值的那筆（已送進框內或被拒收）時結束，其他 run 的資料不影響 EOS 判斷；否則等 `eos_timeout`。M3 以「回報序號小於已見序號」推斷重啟的規則刪除，原本「新一輪結束序號剛好等於舊的已見序號」的缺口因此補上。mcap 中的舊格式信封 channel 依 schema 的訊息定義判斷（定義中沒有 `run` 即以舊排列解碼，run 視為 0）；新錄的檔一律為新格式job 模式下所有跨框連線為 reliable
  - **job 的跨框起跑**（M6 定案）：Flow 與資料的歷史都隨送出端行程消失，接收端若比送出端的結束還晚就緒，資料與 EOS 都收不到。因此 `mode: job` 的框在 activate 時依序：開始收資料但先不執行處理函式（跨框的 trigger / sync 訂閱也改在此時建立，所以「配對到」即代表對方能收資料）→ 等每個跨框 trigger / sync 輸出與 Flow 都配對到圖上所有接收框 → 才開始執行處理函式、啟動計時器與 driver。訂閱先於等待，框之間互相有連線也不會互等；中間框在等下游時收到的資料留在佇列。等待上限為行程框設定 `connect_timeout`（實際時間，預設 30 s），逾時則 activate 失敗（結束碼 1）並列出沒就緒的框；等待中收到停止訊號則正常結束。結束時，deactivate 後等已送出的資料與 Flow 都被確認收到（上限 `eos_timeout`，逾時記錄警告）才關閉。「每個 block 都結束」（`eos_done()`）要等所有跨框輸出的結束都已交給 Flow 才成立：結束先在 EOS 鎖內記下、鎖外才送出，若行程在兩者之間就看到全部結束而關閉，最後那筆 Flow 會因 publisher 已關而沒送出，接收端永遠等不到該輸出的 EOS（2026-11-11 修，`fw_job` 偶發卡住，main 上既有）。Flow 的狀態取得與送出在同一把鎖內依序進行：Flow 只留最後一筆（KeepLast(1)），兩個執行緒各自送出時，先取得、後送出的舊狀態會蓋掉新的（例：`relay.out` 已結束，最後一筆卻說未結束），接收端同樣永遠等下去（同日修，同一個偶發卡住的另一個原因）。latest 連線不等：其訂閱本來就在 activate 之後才建立，互等會卡住；送出端若先結束，接收端的 latest 埠沒有值，依 `ON_EOS` 的既有規則報錯而不會卡住
  - **框結束**：所有 block 結束且框閒置。`mode: service` 留在 active；`mode: job` 由 `fw_container` 依序 deactivate、cleanup 後結束，結束碼 0（全部正常）或 4（任一 block 為 error）。job 模式的 launch 檔在任一框以非零結束碼結束時停止所有框
  - 之後加入時的約束：每個 block 的收尾與 deactivate 的排空共用同一組函式（M5 的 sync / `SYNC_TIMEOUT` 兩邊同時生效）；資源的等待關係加入同一張等待圖（M4）；編譯期融合須通過同一組 EOS 測試（M7）；`lossless` 重播的 `ON_EOS` 時間戳記為最後一筆資料的時間（M3 mcap driver）
  - 已知成本（2026-11-13 review E9）：任一來源結束後（`eos_any`），每個 handler 跑完都會取全框的 `eos_mu`、把所有 block 掃到不再變化（`eos_eval`），等於所有 worker 在這裡排成一列。job 模式只影響收尾；service 模式下只要一個來源先結束（bag 播完、driver 只送有限筆），狀態會持續到停止。實測（`bench_hot eos`：4 條鏈、每條 5 個 block、4 個 worker）一個無關的 driver 結束後吞吐量剩 28%（Linux）到 36%（macOS）。可能的做法：先只在「這個 block 有上游已結束」時才呼叫，再改成只重算受影響的 block。動之前要先補齊各種結束情況的測試（`ON_EOS`、等全框靜止才結束的 block、跨框輸出），確認結束時機不變
    - 2026-11-13 已做第一步：handler 完成後只在該 block 可能讓 EOS 前進時才評估（`eos_may_move`：有輸入已結束或沒有上游，或有 call、serve、資源、sync、行為樹、沒有資料 handler、不是 algorithm）。`bench_hot eos` 一個 driver 結束後回到 100%。重啟完成（成功，或到 `max_restarts` 放棄）也會自己評估一次，不再依賴其他 handler 的完成。融合型 block 仍整框評估；「只重算受影響的 block」等有實際案例再做
    - 2026-11-13 第二步：handler 完成後只評估該 block，call 結束後只評估呼叫端和提供者（`eos_eval_at`），有變化才評估整框。依據是：別的 block 的評估從它讀到的東西都在 `eos_mu` 下、只在評估時改變。`bench_hot eos` 中間換成融合 block、帶資源的 block、會 call 服務的 block，有來源結束後分別是 94–98%、97–98%、84–90%（只做第一步時 33–51%）；結束的輸入或來源變多、同一個框反覆啟用停用，都不會更慢。框閒置而 EOS 尚未完成時另外整框評估一次：漏掉的評估只會讓結束變晚，不會卡住
    - 同時修正的結束規則：handler 的佇列裡還有能執行的資料、或被擋住但 latest 值還可能來的資料（含 reply、request、sync 組）時不算完成，它的輸出不結束；確定等不到的才算完成，照舊在 block 結束時丟棄並警告。ROS 輸入的 latest 要等所有來源結束且框靜止才放棄。跨框的 latest（2026-11-14）：接收框也訂閱該送出框的 Flow，對方回報那個輸出已結束、且回報的最後一筆已送進框內（或一筆都沒送過，或等到 `eos_timeout`）時，就視為這個值不會再來，等它的資料照「確定等不到」處理；latest 訂閱在每次 activate 重新建立並重新收到對方的最後一筆，所以「已看到的序號」每次 activate 歸零。對方一直沒回報結束時（行程已不在、或是舊版）仍照原規則，等本框所有來源結束且框靜止才放棄。latest 訂閱略過的筆數不算遺失，`eos_timeout` 到期也只記一則警告、不計入遺失。原本只有後者這條規則，框與框互相有資料往來時會互等：框 B 等框 A 一個已結束、從沒送過值的輸出，B 的另一個來源在 A，而 A 在等 B。重啟失敗到 `max_restarts` 而沒有 instance 的 block，佇列裡的資料在 EOS 時丟棄並警告，block 結束（`ON_EOS` 不呼叫，記為 error）；它若是提供者，佇列裡的 request 立刻回 `abandoned`，不等呼叫端逾時
    - 驗證工具：環境變數 `FW_EOS_CHECK`（測試用）讓框在每個跳過整框評估的地方、以及每次變成閒置時實際評估整框，若還能前進就印出 block 並中止；設成檔案路徑時把檢查次數寫進去。`eos_fuzz` 以固定種子產生隨機圖（鏈、融合、等 latest、call、資源、sync、PERIOD、途中重啟的 block；driver 在不同時間結束；部分圖停用後再啟用跑第二輪），檢查框一定結束、每個 `ON_EOS` 剛好一次且之後沒有 handler、資料筆數不少（PERIOD 與兩個不同來源的 sync 之後筆數無法預知，只檢查結束）（`FW_FUZZ_N`、`FW_FUZZ_SEED`）；行為樹（每筆 tick 一次、停在 RUNNING 的葉節點由結束 halt、`Repeat(-1)`、`AsyncSequence`、帶資源、途中重啟）與檔案系統 plugin（寫入埠當終點、保證初值當 latest 來源）也在其中。跨框另有 `ros_eos_fuzz`（需 ROS）：2 到 3 個框，job 與 service 各半，檢查每個框都結束、`ON_EOS` 剛好一次、框與框之間沒有遺失、筆數不少。半數的圖讓框排成一直線，另一半讓框與框互相有資料往來。一個已知會互等、產生器因此避開的組合：靠來源規則結束的 block（只有 PERIOD）下游接 `Repeat(-1)` 樹，前者等框靜止，後者在輸入結束前不停 tick；載入時警示（上面「不停的迴圈」一條）。注意來源規則要等框靜止：PERIOD 比它的下游處理得快時框永遠不靜止，靠來源規則結束的 block 就不會結束

#### block 內部執行緒

框架無法阻止 block 自行開執行緒，因此採「宣告 + 預算 + 偵測」：

- 註冊時宣告：`OPTIONS(THREADS(4))`，預設 1（不開額外執行緒）。n 是 block 執行時**總共**可用的執行緒數，含執行它的那條 worker，額外的是 n−1 條；可重入 block 的多次同時執行共用這份預算
- 圖描述檔可針對實例覆寫：`gba: { algorithm: global_ba, threads: 2 }`（至少 1）；`ctx.threads()` 回傳覆寫後的值
- **`fw::parallel_for(ctx, begin, end, fn [, grain])`**（建議寫法）：每個 block 一個 n−1 條執行緒的池，第一次呼叫時建立、cleanup 時銷毀；呼叫端也參與運算（`THREADS(1)` 即循序執行，同時呼叫不會死結）；巢狀呼叫在內層循序執行；切塊拋出的例外保留第一個，全部結束後在呼叫端重新拋出
- `ctx.threads()` 也可供 OpenMP / TBB 設定，但文件說明：libgomp 為每條呼叫它的執行緒各保留一組執行緒，block 在不同 worker 上執行時 OpenMP 的執行緒可能累積到 worker 數 ×（n−1），`omp_set_num_threads` 限制不了；偵測會提示改用 `fw::parallel_for`
- 預算檢查：目標機器核心數由圖描述檔的 `cores` 宣告（對應 `GraphSpec::cores`，未設時取本機核心數並於訊息註明）；**worker 數 + Σ(THREADS − 1)**（`THREADS` 已含執行它的 worker，不重複計算；driver、計時器、tap、DDS 執行緒多在等待，不計入）超過核心數時，編輯器與啟動時警示，逐框與全部框合計各檢查一次（目前假設所有框在同一台機器）
- **configure 時偵測**（一律開啟；同一行程有多個框時停用，理由同下方的整體檢查）：建立 block 實例、`ON_CONFIGURE`、`ON_ACTIVATE` 本來就逐一循序執行，前後各讀一次行程的執行緒數，增加量超過 n−1 時警示並指出 block（如在建構子或 `ON_CONFIGURE` 建立自己的執行緒池）
- **執行中的整體檢查**（一律開啟）：每個統計視窗讀一次整個行程的執行緒數（Linux `/proc/self/status`，macOS mach `task_threads`），以 activate 完成後的數量為基準，增量超過「宣告了但基準時還沒建立的執行緒數」時警示（`fw::parallel_for` 的池算進該 block 自己的 `THREADS`，否則用了池的 block 還能再自開 n−1 條而不被發現）「行程框超出執行緒預算」，不指出來源，訊息列出常見來源（OpenMP、OpenCV `cv::parallel_for_`、TBB 等多在第一次使用時建立）；只在剛超過時警示，回到預算內後再超過才再警示
  - 一個行程內有多個行程框時（測試，或使用者自行建立多個 `Container`；正式部署為一框一行程）無法區分各框的執行緒，此檢查停用並記錄一次
  - DDS 可能在 activate 後建立執行緒而誤報：只警示、附上實際數字與預算，不設寬限值（那是替使用者猜）
- 不做「第一次執行獨占行程框」的偵測：它會序列化排程，且第二次才建立、或在背景建立的執行緒都抓不到，整體檢查已涵蓋
- 統計：每個 block 的 threads、`parallel_for` 池大小、configure 時偵測到的增量；每個框的行程執行緒數、基準、預算

### 4.4 共享狀態

大型、需多方存取的狀態（如 RAM 中的地圖）提供兩種正式用法（快照與 `fw::Shared<T>`，共用同一套 copy-on-write 型別 `fw::TiledMap`）；另有由 filesystem 層提供的檔案資源 `fw::File`（見本節末）：

| | 快照（COW 型別經輸出埠流動） | `fw::Shared<T>` |
|---|---|---|
| 模型 | 不可變快照，切塊 copy-on-write | 可原地修改的共享資源，讀寫鎖 |
| 寫入者 | 單一 | 多個 |
| 傳遞 | 經一般輸出埠流動 | 宣告為資源埠，不流動 |
| 範圍 | 僅限同一行程框（行程內型別）；跨框需由 block 另行輸出可序列化版本（§4.5） | 僅限同一行程框 |
| 適用 | 讀多寫少、更新局部（建圖 → 定位／規劃） | 多寫入者、高頻原地更新（大型稠密 voxel 融合） |

#### 快照：COW 型別經輸出埠流動

```
v1 ──► [tile0][tile1][tile2][tile3]     每個 tile = shared_ptr<const Tile>
v2 ──► [tile0][tile1'][tile2][tile3]    只複製被改的 tile，其餘共用
```

- **沒有獨立的 `Snapshot` 型別**（M4 S5 定案）：輸出埠本來就以指標傳 `Msg<const T>`，快照即「COW 型別的值從輸出埠送出、讀取端以 `latest` 取用」。同一個型別（如 `VoxelGrid`）可作為資源、block 輸出、地圖 plugin 輸出，型別 ID 一致，下游不需區分來源
- 寫入者（通常是 block 自己持有的成員）修改後以 `out = map_` 送出：複製只複製索引的根，tile 共用；之後再修改時才複製被改到的 tile
- 讀取者持有中的舊版本在放開前不會被釋放，無需鎖
- 單一寫入者由結構保證（一個輸出只屬於一個 block、fan-in 禁止），不另做檢查；下游收到後修改再送出是新的一條系譜
- 多個來源要更新同一份狀態時，建議模式為「各來源輸出編輯指令 → 單一 owner block 合併」；若無法如此拆分，改用 `fw::Shared<T>`（可搭配 `versioned`）

#### `fw::TiledMap<Key, Tile, Hash>` 與 COW 型別（M4 S5 定案）

```cpp
fw::TiledMap<Key, Tile, Hash = std::hash<Key>>
const Tile* find(const Key&) const;     // 唯讀
fw::TileRef<Tile> edit(const Key&);    // 需要時先複製 tile；不存在時預設建構；以 ->、[]、set() 使用
bool erase(const Key&);
std::size_t size() const;
void for_each(fn(const Key&, const Tile&)) const;
void for_each_changed(const TiledMap& older, fn) const;   // 共用的子樹直接跳過，成本與差異成正比

struct VoxelGrid { double res; fw::TiledMap<Idx3, Block> tiles; };
FW_COW_TYPE(VoxelGrid, res, tiles);     // 列出全部成員，依宣告順序
```

- **稀疏的 key → tile**：tile 大小由使用者的 `Tile` 型別決定（如 `std::array<Voxel, 16*16*16>`），座標換算成 key 由使用者處理，框架不提供網格 helper
- **索引為持久化 hash trie（32 叉）**：複製整張 map 為 O(1)；寫入一個 tile 複製 O(log₃₂ n) 個索引節點加該 tile，成本與寫入範圍成正比、不隨地圖大小增加
- **複製時兩邊換新 token**：每個 TiledMap 帶擁有者 token，tile 與索引節點記錄建立它們的 token；`edit()` 遇到同 token 的直接原地改，否則先複製再蓋上自己的 token（同一次修改中同一 tile 只複製一次）。複製時副本與來源都換新 token（atomic），因此使用者結構的預設複製建構即正確，同一份處理函式在 `writer_pref`（原地）與 `versioned`（改副本）下都能用，`fw::Write<T>` 型別不變
- 文件說明：
  - 不小心的複製（傳值給 helper、`auto m = map_;`）會讓來源之後每個改到的 tile 多複製一次（每個 tile 一次，不累積）
- **`fw::TileRef<Tile>`**：`edit()` 不回傳 `Tile&`，回傳只有 `->`、`[]`、`set()` 的 TileRef（沒有 `*`，寫不出 `auto& t = *ref`）。每次使用都比對 map 的 epoch，失效後使用即拋例外（錯誤，於寫入前擋下，走處理函式的 `on_error`）。失效條件：map 被複製、指派、move、`erase`、銷毀；框架在資源寫入的處理函式返回時（`versioned` 發布前、`writer_pref` 放鎖時）使其失效，因此取自資源的 TileRef 只在該次呼叫內有效。`edit` 其他 key 不會使它失效（tile 各自配置，路徑複製只動索引節點）
- API 不提供 tile 的 `shared_ptr`：要留住舊 tile 唯一的方式是複製 map
- **`FW_COW_TYPE(T, 成員...)`**：宣告使用者結構為 COW 型別，須依宣告順序列出全部成員。編譯期檢查：每個成員只能是 `fw::TiledMap`、另一個 COW 型別或 trivially copyable 型別（純數值、`std::array` 等）；以成員位移與 `sizeof` 的排列比對漏列的成員。因此 `std::vector` 成員（每次寫入整份複製）、`vector<TiledMap>`（構造後才建立的 map）、自製的 `shared_ptr` 共用都在編譯期擋下。`fw::TiledMap` 本身即為 COW 型別
  - 檢查不到的：漏列的成員剛好落在對齊空隙且小於 8 位元組（只可能是純數值，不留住資料）
- registry 記錄型別是否為 COW 型別，manifest 的型別資訊一併列出
- `fw::TfBuffer` 已是不可變值，維持現有實作與 API

#### `fw::Shared<T>`：多寫入者共享資源

```cpp
void fuse(const Cloud& c, fw::Write<VoxelGrid> map) { map->insert(c); }
void plan(const Pose& p, fw::Read<VoxelGrid> map, Path& out) { ... }

FW_REGISTER_ALGORITHM(fuse,
    INPUTS(("cloud", Cloud, trigger)),
    RESOURCES(("map", VoxelGrid, write)),
    OUTPUTS());
```

- 資源在圖上為獨立節點，由行程框持有，configure 時建立，可由 filesystem plugin 載入初始內容與持久化
- 存取模式在註冊時宣告（`read` / `write`）；**框架在呼叫處理函式前依宣告取鎖、返回後釋放**（只取該處理函式 `USES` 的資源），使用者不直接操作鎖（`fw::File` 不上鎖，見本節末）
- 同一 block 存取多個資源時，框架依全域固定順序取鎖，避免死結
- **取鎖由排程器在分派時進行**：排程器分派 block 前先嘗試取得其宣告的所有鎖，取不到就把該 block 延後（掛在資源的等待名單上），worker 轉去執行其他工作；資源釋放時再由排程器喚回等待者。等鎖的 block 不占用 worker 執行緒
  - `writer_pref` 的公平性由排程器維持：有寫入者在等待名單上時，新到的讀取者排在其後
- 鎖粒度預設為整個物件；型別可提供區域鎖介面（如依 tile 上鎖），框架據宣告的存取區域取鎖
- **鎖策略**（資源宣告時選擇）：

  | 策略 | 讀取端 | 寫入端 | 適用 |
  |---|---|---|---|
  | `writer_pref`（預設） | 最多等一次短的寫入 | 不會飢餓 | 寫入皆為短操作 |
  | `versioned` | 永不阻塞，取得最近一次發布的**完整版本**（可能稍舊） | 寫入者之間排隊；每次寫入複製被改的 tile 後發布新版本 | 讀取端重視即時、資料可切塊（voxel、格點地圖） |

  `versioned` 要求 COW 型別（`fw::TiledMap` 或 `FW_COW_TYPE`，不是則載入錯誤）；寫入者經 `fw::Write<T>` 取得的是最新版本的 COW 副本，而非原地修改
  - **複製成本**：只複製單次寫入改到的 tile，未改動的 tile 新舊版本共用，舊版本在最後一個讀取者釋放後以參考計數回收；成本與單次寫入範圍成正比，不隨地圖大小或執行時間累積。同一次函式呼叫內的多次修改合併為一個版本，同一 tile 只複製一次；tile 大小由 `Tile` 型別決定
  - 文件說明：會一次改寫大範圍的資源（如迴路閉合後整張地圖修正）改用 `writer_pref`，或在演算法設計上避免大範圍改寫（如以子圖位姿表達修正，tile 內容不動）；大範圍改寫很少發生時，也可以接受該次整份複製，換取讀取端永不等待（ORB-SLAM3 的評估見 `fw/docs/orbslam3_atlas_cow.md`）
  - 框架統計各資源被舊版本或副本留住的 tile 數，設了 `max_retained_tiles` 時超過即警示（見下方 S5 實作規則）

  另可於 block 註冊時宣告非阻塞讀取 `RESOURCES(("atlas", Atlas, read, NONBLOCKING))`：參數型別為 `fw::Optional<fw::Read<T>>`，寫入者持鎖時不等待、參數為空，由演算法自備替代方案。適用任何資料結構（如指標交錯的 Atlas），不需複製

  ```yaml
  resources:
    atlas: { type: Atlas, policy: writer_pref }
    grid:  { type: VoxelGrid, policy: versioned }
  ```
- 可選擇輸出「版本變更」事件埠，讓讀取者以 `trigger` 在資源更新後執行
- **`versioned` 實作規則**（M4 S5 定案）：
  - **讀取者**：永不等待、不進等待名單；處理函式開始時固定最新發布版本（`shared_ptr<const T>`），整次呼叫看到同一版，返回後放開；`fw::Read<T>` 型別不變。`NONBLOCKING` 讀取接到 `versioned` 資源允許、參數一定有值、不警示
  - **寫入者**：沿用 FIFO 等待名單，只與其他寫入者互斥；取得最新版本的 COW 副本，返回後發布（替換目前版本）再送出 `.version`。全取或不取時，`versioned` 的讀不占任何鎖，寫占寫入者位置；生命週期回呼、重啟、寫入者先於讀取者結束照 S4 規則
  - **例外**：`versioned` 不發布副本，整次寫入等於沒發生；`writer_pref` 會留下改了一半的內容（文件說明兩者差別）
  - **生命週期回呼**：與資料處理函式一樣經全取或不取取鎖（轉換期間沒有資料流動，鎖一定可取）；`versioned` 的寫入同樣在成功時發布，但不送版本事件（同 S4：生命週期的寫入不送 `.version`）
  - **留住的 tile 統計**（只用於統計與警示，不影響生命週期：tile 仍由參考計數回收）：每個 tile 建立時記到建立它的 map 的帳戶，只記一次；複製出的 map 拿新帳戶。框架依 `FW_COW_TYPE` 的成員清單，在構造資源後與每次發布前把資源的所有 map 綁到資源帳戶，發現某成員的 tile 屬外來帳戶（整張指派 / move / swap 進來）時整批改記到資源（O(n)）。歸屬跟著 map 走，與執行緒、範圍無關
    - `current` = 目前版本的 tile 數（各成員 `size()` 加總）；`retained` = 記在資源帳戶、但不在目前版本中的 tile（被舊版或副本留住），兩者皆精確
    - 位元組數 = tile 數 × `sizeof(Tile)`，標示為近似值（Tile 內部的 heap 不計）；索引節點不計
    - 另列全框的 TiledMap tile 總數（block 自己送出的快照不歸給資源，總數仍精確）
    - 警示：資源設了 `max_retained_tiles: N` 才發出，無預設值；只在剛超過時警示，回到門檻內後再超過才再警示
- **實作規則**（M4 S4 定案）：
  - **圖上的寫法**：資源宣告在行程框的 `resources:` 下（`atlas: { type: Atlas }`），以連線接到 block 的資源埠（`atlas -> tracking.atlas`）；讀或寫由 block 的 `RESOURCES` 決定。資源與 block 共用名稱空間。資源埠未接、型別不符、跨框、一個 block 的兩個資源埠接到同一資源為載入錯誤。S4 以 `T` 的預設建構產生初始內容；`store:` 見下方 `fw::File` 的實作規則（M4 S7）
  - **參數**：`read` 對應 `fw::Read<T>`、`write` 對應 `fw::Write<T>`（不符為編譯期錯誤）；單一處理函式的簡寫依 INPUTS、RESOURCES、OUTPUTS 的順序；`NONBLOCKING`（只限 read）為 `fw::Optional<fw::Read<T>>`
  - **取鎖**：處理函式執行前取得它 `USES` 的所有鎖，全部取得或一個都不拿（取到一半即放回），不會拿著部分鎖等其他鎖，因此不會死結；取不到時工作掛在該資源的等待名單上，worker 去做別的事，資源釋放時依名單順序重試。處理函式返回後先放鎖再送輸出。鎖為框架自己的計數器（需要試取與等待名單）
  - **公平性**：等待名單依到達順序（FIFO）。比等待中的寫入者先到的讀取者先執行，後到的排在寫入者後面；讀寫雙方都不會被餓死
  - **生命週期**：configure 時於所有 block 之前建立，cleanup 時於所有 block 之後銷毀；block 重啟時資源保留；生命週期回呼可 `USES` 資源並照樣取鎖
  - **與 EOS、排空的互動**：等鎖算未完成的工作（框不會因此被判定為靜止）。處理函式內沒有會等待的操作（`ctx.call()` 為非同步、`fw::parallel_for` 不取鎖），例外時照樣放鎖，因此鎖一定會被放開；唯一的例外是處理函式卡住不返回，與資源無關，屬 watchdog（§8），deactivate 受 `stop_timeout` 限制
  - **版本事件埠**：每個資源自帶輸出 `<資源>.version`（`fw::ResourceVersion`，遞增版本號），寫入的處理函式放鎖後送出，時間戳記沿用該次寫入的觸發時間戳記；可接到 trigger 埠。所有寫入者結束後才結束；寫入者 → 版本 → 寫入者算環上的邊
  - **寫入者先於讀取者結束**：加入 R6 等待圖（讀取者的結束等待所有寫入者的結束），因此互相讀寫成環（A 寫 R1 讀 R2、B 寫 R2 讀 R1）、寫入者被自己資源的版本埠觸發，都在載入時報錯；寫入者永不結束時，讀取者的 `ON_EOS` 永遠不會被呼叫的警示同樣適用。互相讀寫的環若之後證明需要，再考慮讓資源埠選擇不參與 EOS 排序
  - **統計**：每個資源的讀 / 寫取得次數、等鎖時間與持有時間（直方圖，含最大值）；不設持有太久的門檻（框架不猜），由編輯器顯示
  - manifest 列出 block 的 `RESOURCES`（名稱、型別、讀寫、`NONBLOCKING`）
  - 實作要點：同時鎖住涉及的所有資源的內部鎖（依位址固定順序）後一次決定「全取或排隊」，別人看不到短暫持有又放回的鎖，不會漏掉喚醒；喚醒在放開 block 鎖之後統一處理；排隊中的 block 若已不能執行（停止、重啟、資料被丟棄）即離開名單，不擋住後面的人；`ON_EOS` 與重啟時的生命週期回呼不經分派，於執行時依同一名單等待取鎖
- 跨行程框存取由編輯器擋下；需跨行程共享時，由某個 block 定期匯出可序列化版本
- 注意：鎖在整個函式呼叫期間持有；長時間持有會延後其他存取者，避免長時間持有資源是使用者的責任，框架不做阻擋，文件需說明

#### `fw::File`：檔案資源（函式庫自行讀寫檔案時）

有些函式庫在運算中途同步讀寫自己的檔案（如 RTAB-Map 的 sqlite 資料庫：偵測到迴路時，在同一次 `process()` 內從資料庫讀回舊節點），無法改經寫入埠。此時由 filesystem plugin 提供檔案資源，演算法只拿來用：

```cpp
FW_REGISTER_ALGORITHM_CLASS(Rtabmap, ...,
    RESOURCES(("db", fw::File, read_write)),       // 只宣告需要一個可讀寫的檔案，不含 URI
    ON_CONFIGURE(&Rtabmap::on_configure, USES("params", "db")));

void Rtabmap::on_configure(const RtabParams& p, fw::File& db) { rtabmap_.init(p, db.path()); }
```
```yaml
resources:
  db: { plugin: "data://maps/site.db", create_if_missing: true, backup_on_open: true, keep: 5 }
  # 重播用的圖：db: { plugin: "data://maps/site.db", copy_on_open: true }   不會改到原檔
```

- **分工**：plugin 負責檔案管理（URI 轉路徑、建立資料夾、不存在時建立或報錯、開啟前備份、改用複本、收尾後封存與清理）；演算法只把路徑或 handle 交給函式庫，不含任何檔案管理邏輯
- **備份與還原**：
  - `backup_on_open` 保留最近 N 份（`keep: 5`），存於 plugin 管理的備份資料夾（`<檔案>.backups/`，不放 `.fw/`），檔名含時間戳記
  - 輪替時**永遠保留最新一份 clean 備份**，不計入 N：否則連續崩潰重啟 N 次後，備份會全是 after_crash，好的版本被輪替掉
  - plugin 在使用者全部正常收尾（cleanup / EOS 完成）後寫入「正常關閉」標記；每份備份因此標示為 **clean**（上次正常關閉）或 **after_crash**（上次未正常關閉，檔案可能寫到一半）
  - 開檔時發現上次未正常關閉：依 `after_crash` 設定處理，預設 `use_as_is`（照用並回報 degraded，框架不猜測）；設 `restore_last_clean` 則自動改用**最新一份 clean 備份**，並記錄被替換的檔案
  - plugin 型別可提供驗證函式（如 sqlite 的 `PRAGMA integrity_check`）；有驗證時，「最新一份 clean」改為「最新一份 clean 且驗證通過」；全部不通過則 configure 失敗並回報 error
  - 手動還原：`fw data backups <uri>` 列出各備份的時間與標示，`fw data restore <uri> --backup <n>` 還原；只能在使用該檔案的行程框都停止時執行，由 `fw_agent` 替換檔案（執行中檔案歸 plugin 所有，見 §4.8）
- 只接受路徑的函式庫用 `path()`；接受 handle 的可使用更具體的型別（如記憶體映射檔 `fw::Mmap<T>`）
- **獨占以靜態檢查保證，不在執行期上鎖**：函式庫會在任意時間、甚至自己的執行緒讀寫檔案，逐次呼叫上鎖沒有意義。同一 URI 在整張圖中只能有一個 `read_write` 使用者，可有多個 `read` 使用者；由編輯器與 `fw_container` 載入時檢查（與 §4.8「同一資料 URI 單一寫入者」為同一條規則）
- **生命週期**：資源在 configure 時先於使用它的 block 準備好，生命週期回呼以 `USES` 取得資源（如上例的 `ON_CONFIGURE`）；所有使用者 `ON_EOS` / cleanup 完成後，plugin 才封存與釋放
- 函式庫內部的 IO 是否阻塞，框架無法控制，由 block 自行負責；能用寫入埠的情況（只在結束時存檔）優先使用寫入埠
- 函式庫在檔案中另存參數時（如 RTAB-Map 可從資料庫載入上次的參數），block 包裝層必須關閉該行為，參數只來自 `config://`（見 §5 第三方函式庫整合原則）
- 跨行程框：各行程框以各自的資源節點綁定同一 URI，獨占規則跨框一併檢查
- **實作規則**（M4 S7 定案，F1–F13）：
  - **宣告**（F1）：`read` 對應 `const fw::File&`、`read_write` 對應 `fw::File&`；`fw::File` 用 `write` / `NONBLOCKING`、`fw::Shared` 用 `read_write` 為編譯期錯誤。不上鎖、不進等待名單、沒有 `.version` 埠、不加入「寫入者先於讀取者結束」；任何處理函式皆可 `USES`。介面只有 `path()`、`uri()`
  - **圖上寫法**（F2）：資源寫 `plugin:` 即為 `fw::File`，與 `type:` 同寫為錯誤；`plugin` 目前只接受 `data://`（自訂檔案 plugin 暫不提供）；`data://` 接到一般埠為錯誤
  - **資料夾**（F3）：URI 以 `/` 結尾為資料夾，備份與複本為整個資料夾的遞迴複製
  - **`fw::Mmap<T>`**（F4）：延後，有實際需求再做
  - **狀態標記**（F5）：`<檔案>.backups/state.json`（`state: open / clean`、`box`、`pid`、`since`），未開備份也建立；configure 時寫 `open`，所有使用者 cleanup 完成後寫 `clean`；block 重啟不改標記。實作時決定：沒有 `state.json`（第一次由 fw 管理）視為 clean；任一使用者 cleanup 拋出例外，或 configure 中途失敗，都不寫 clean（下次依 `after_crash` 處理）；只有 `read` 使用者時不寫標記
  - **開檔順序**（F6）：讀標記 → `backup_on_open` 時備份目前檔案（依標記標 clean / after_crash，崩潰時的檔案因此保留）→ after_crash 時依設定：`use_as_is` 照用並轉 degraded；`restore_last_clean` 改用最新一份 clean（且驗證通過）的備份，沒有可用備份則 configure 失敗並回報 error。備份檔名 `<YYYYmmdd-HHMMSS>-<clean|after_crash><副檔名>`，先寫 `.partial` 再改名
  - **選項組合**（F7，皆為載入錯誤）：`restore_last_clean` 需要 `backup_on_open`；`copy_on_open` 不可與 `backup_on_open`、`after_crash`、`create_if_missing` 同用；只有 `read` 使用者的資源不可寫 `backup_on_open`、`after_crash`、`create_if_missing`
  - **`keep`**（F8）：`backup_on_open` 時必填，框架不猜預設值
  - **`copy_on_open`**（F9）：複本在 `<檔案>.backups/copy-<box>-<start>`，cleanup 時刪除，崩潰留下的複本於下次開檔時刪除；使用者拿到複本，可為 `read_write`；複本不計入原檔的單一寫入者檢查（原檔只被讀）
  - **驗證函式**（F10）：`FW_REGISTER_FILE_VALIDATOR("sqlite", fn)`（`fn(path)` 回傳成功或錯誤字串）寫在 block 函式庫；圖上明寫 `validate: sqlite`，不依副檔名猜；名稱未註冊為載入錯誤；只用於挑選還原的備份；框架不內建 sqlite 驗證
  - **跨框**（F11）：選項只寫在 `read_write` 那一框的綁定，`read` 框只能寫 `plugin:`；`read` 框開檔時檔案不存在為 configure 錯誤。已知限制：跨框沒有啟動順序，寫入框建立或還原檔案時，另一框的讀取者可能看到舊檔或不存在，文件說明、框架不處理
  - **`fw data`**（F12）：`fw data backups <uri>`、`fw data restore <uri> --backup <n>` 經 `fw_agent` 執行，專案根同 `fw params`；每個容器連上時回報它持有的 `fw::File` 實際路徑，有連線中的容器持有即拒絕；還原前先把目前檔案備份一份（標示依 `state.json`）
  - **資源的 `store:`**（F13）：`atlas: { type: Atlas, store: "data://maps/atlas.bin", backup_on_open: true, keep: 3 }`。型別以 ADL 提供 `fw_save(const T&, const std::filesystem::path&)` / `fw_load(T&, const std::filesystem::path&)`，註冊資源埠時編譯期偵測（同 `cow_ops`），沒有卻寫 `store:` 為載入錯誤。configure 時載入（不存在時需 `create_if_missing` 才以預設建構，否則錯誤）；cleanup 時於所有使用者結束後儲存（`.partial` → fsync → 改名），`versioned` 存最後版本。整檔原子寫入，崩潰不會留下半寫的檔案，因此 `after_crash` 不適用（寫了為錯誤），`backup_on_open` / `keep` 照用。執行中定期或手動存檔暫不提供（需另設觸發埠）。實作時決定：configure 失敗或有使用者 cleanup 拋出例外時不儲存（警示），檔案維持上次的內容

### 4.5 型別系統與 IDL

ROS 2 topic 只能傳遞以 `.msg` 定義、有序列化程式碼的型別。以下情況需要序列化：

1. 連線跨行程框
2. 錄製為 mcap（§5 可觀測性）
3. 經 transport 對外

做法：

- **前期以 `.msg` 作為 IDL**：使用者直接使用 ROS 產生的 struct 作為內部型別，不需轉換
- 重型別由框架提供 **Type Adaptation（REP 2007）** 轉接，同行程內傳原生型別，序列化時才轉換：
  - 影像：`fw::Image { cv::Mat mat; std::string encoding; std::string frame_id; }` 轉接 `sensor_msgs/Image`（轉換以 `cv_bridge` 實作，獨立目標，找到 OpenCV 與 `cv_bridge` 時才建置）；`cv::Mat` 本身沒有 `encoding` 與 `frame_id`，跨框會遺失資訊，因此只能作為行程內型別
  - 點雲：以 `sensor_msgs/PointCloud2` 為主要型別，行程內同樣零複製；PCL（`pcl::PointCloud<T>`）轉接視需要再做
- **型別識別**：埠的型別檢查與型別擦除後的轉換以穩定的型別 ID 進行，不依賴 `typeid`（分別 `dlopen` 的 `.so` 之間不可靠）
  - `.msg` 型別（含 `.srv` 的 Request / Response）自動取得 ID，不需註冊，ID 為 ROS 完整名稱（`sensor_msgs/msg/Image`、`std_srvs/srv/SetBool_Request`），與 `ros2 topic info`、mcap 記錄的型別字串一致；對 `.msg` 型別使用 `FW_REGISTER_TYPE` 為編譯期錯誤
  - 其餘型別以 `FW_REGISTER_TYPE(Atlas, "slam/Atlas")` 註冊；名稱不可含 `/msg/`、`/srv/`（避免與 `.msg` 撞名，編譯期檢查）
  - 有 `.msg` 形式的自訂型別以第三個參數宣告：`FW_REGISTER_TYPE(fw::Image, "fw/Image", sensor_msgs::msg::Image)`；轉換沿用 ROS 標準的 `rclcpp::TypeAdapter` 特化（REP 2007），未提供時編譯期錯誤
  - 行程內型別可改以第三個參數宣告**檢視**，供 tap 使用：`FW_REGISTER_TYPE(slam::Atlas, "slam/Atlas", VIEW(slam_msgs::msg::AtlasSummary, &atlas_summary))`，轉換函式為 `void atlas_summary(const slam::Atlas&, slam_msgs::msg::AtlasSummary&)`（同 TypeAdapter 的方向與參數順序）。檢視是單向、可有損的（如只取關鍵幀位姿、轉成 `visualization_msgs/MarkerArray` 給 RViz），型別仍是行程內型別：不可跨框、tap 錄下的內容不能重播回原型別。`.msg` 形式與檢視擇一宣告
- **行程內型別**：沒有 `.msg` 形式（不是 `.msg` 型別、也未以 `FW_REGISTER_TYPE` 宣告 `.msg` 形式）的型別即為行程內型別，由框架自動判定，不需標記：`slam/Atlas`、`cv::Mat`、`fw::TiledMap` 與 COW 型別、內建數值型別（`fw/int32` 等）皆是。行程內型別不可跨行程框；宣告了檢視才可 tap（錄製 / 發佈檢視內容）。需重播或跨行程時，由 block 另行輸出可序列化版本
- **跨框型別**：須具 `.msg` 形式（行程內型別不可跨框，載入時檢查）；信封時間戳記由 fw 信封另外攜帶，不要求型別含 Header（§4.3）。描述子仍記錄 `.msg` 形式最上層是否含 `std_msgs/Header header`（巢狀欄位中的 Header 不算），供 ROS 邊界 `stamp: envelope` 使用
- 自訂 IDL 產生器（同時產生 C++ 結構、`.msg`、TypeAdapter、protobuf/JSON）延至 transport 階段，視需要再做

### 4.6 內建演算法

| 名稱 | 語意 |
|---|---|
| `fw/Gate` | 輸入 `in`（trigger）、`when`（bool，latest）；輸出 `out`。`when` 為 true 才轉送，否則**不產生訊息** |
| `fw/Switch` | 輸入同 `Gate`；輸出 `on_true`、`on_false`，依 `when` 擇一送出，未選中的路徑**不產生訊息** |
| `fw/Select` | 輸入 `when`（bool，trigger）、`a`、`b`（latest）；輸出 `out`。`when` 每到一筆就輸出選中的值，下游一定觸發 |
| `fw/Merge` | 輸入 `a`、`b`（trigger）；輸出 `out`。依到達順序轉送，用來合併多個上游（更多路時串接），全部 EOS 才結束 |
| 算術 | `fw/Add`、`Sub`、`Mul`、`Div` |
| 比較 | `fw/Eq`、`Ne`、`Lt`、`Le`、`Gt`、`Ge`，輸出 bool |
| 邏輯 | `fw/And`、`Or`、`Not`（bool） |
| `fw/Compare` | 與參數值比較：輸入 `a`（trigger）、`k`（參數埠，欄位 `value`，可熱更新）；輸出 `out`（bool）。比較方式由圖上的 `op: lt / le / gt / ge / eq / ne` 指定 |

- **泛型埠**：框架內建 `.so` 編譯時使用者型別尚不存在，無法事先實例化 `Gate<OrbFeatures>`。`Gate` / `Switch` / `Select` 不讀資料內容，以型別擦除實作，只轉送指標；描述子的埠型別可為型別變數 `T`，載入與接線時依連線決定並檢查一致。型別檢查在載入時完成，執行期成本僅為指標複製
- 基本運算需讀取數值，只支援框架內建的數值型別
- **實作規則**（M5 定案）：
  - 泛型埠只供框架內部使用（Z1），暫不開放使用者註冊泛型 block；內建 block 編入 `libfw_core`，不另做 `.so`，圖上寫 `algorithm: fw/Gate`
  - 轉送時保留原信封與時間戳記（同 `Msg<T>` 轉送）
  - `when` 沒有值時資料受阻（一般規則）。圖上可對實例宣告 `init: { when: true }`（Z3），效果同埠的 `INIT`，R2 視為已初始化；只能用於內建 block 的 `when` 埠
  - **型別變數的解析**（Z4）：載入時沿連線傳遞直到沒有變化（內建 block 可相接）；衝突或解析不出來都是載入錯誤。解析後，具體埠的 `type`、`wire`、`codec`、`view` 複製到該實例調整後的描述子，跨框與 tap 不需特別處理。`STREAM(n)` 同樣穿過泛型 block 傳遞，否則下游會變成深度 1 而悄悄丟資料。`fw manifest` 顯示型別變數 `T`
  - **實作**（M5 S3 定案）：每個實例一個型別變數；兩個泛型埠相連即併成一組（union-find），接到具體埠就決定該組的型別，近線性於 block 與連線數；解析出的型別連同 `init:` 寫入 `Model::owned` 中該實例自己的描述子，之後的檢查、跨框與 tap 看到的就是一般的埠。URI 連線（`gate.out -> out://x`、`state://x -> gate.in`）在建立 plugin 前用同一套解析，型別由該實例的其他連線決定，決定不了為載入錯誤
  - **`STREAM(n)` 的傳遞**：輸出的 `n` 為各 **trigger 輸入**上游之和（一筆觸發輸入最多產生一筆輸出）；沒宣告 `STREAM` 的 trigger 輸入以預設深度 1 計，全部都沒宣告則不傳遞；latest 輸入不計（`Select` 的 `a` / `b` 不影響，只看 `when`）。依上游到下游的順序計算一次，線性；環上的 block 算不到，但全 trigger 的環本來就被 R1 擋下
  - **`Select`**：`a`、`b` 都要有值才執行（一般規則），未選中的一路沒有值時同樣受阻；因此 `when` 一旦可執行就一定有輸出
  - **`fw manifest`**：不帶參數的合併文件多一個頂層 `builtin` 陣列列出內建 block，埠型別顯示 `T`；各套件自己的 manifest 不變
  - **基本運算**（Z5）：數值運算只接受 int32、int64、float32、float64；埠為 `a`（trigger）、`b`（latest），兩者型別相同，不做隱式轉換；`Not` 只有 `a`。型別集合封閉，載入時依解析出的型別選定函式
  - **邊界行為**（Z6）：整數除以零不輸出並回報 degraded；整數溢位定義為環繞；浮點數依 IEEE 754
  - **`fw/Compare`**（Z7）：`value` 為 float64，整數輸入與它的比較是精確的（不先轉成 float64）；`op` 在載入時檢查，不可熱更新
  - **實作**（M5 S4 定案）：T 解析後，內建 block 依型別選定函式（描述子的 `specialize`），執行期沒有型別分派。輸出沿用 `a` 的時間戳記；`b` 沒有值時 `a` 依一般規則等待。比較運算與 `fw/Compare` 的 `out` 是具體的 `fw/bool`，`And`、`Or`、`Not` 全部是 `fw/bool`；這些 block 同樣傳遞 `STREAM(n)`
  - **除以零**：degraded 維持到下一次除法成功，同一段連續的除以零只回報一次；最小值 / -1 環繞成最小值（硬體會當掉，不交給硬體）
  - **`fw/Compare` 的 `k`**：`value` 沒有 `DEFAULT`（門檻值由圖提供），`k` 未接為載入錯誤。float32 輸入無損轉成 float64 後比較，因此 `0.1f` 與 `0.1` 不相等；`value` 為 NaN 時只有 `ne` 成立

### 4.7 drivers

- 放置於 `$project_root/drivers/<name>/`，資料夾名稱即 driver 名稱
- 以 `FW_REGISTER_DRIVER` 宣告輸出埠與參數；driver 只有輸出埠，不接其他 block 的輸入
- **參數**：只能綁定 filesystem plugin 的資料來源（`config://`、`calib://` 等），於 configure 時交給 `run(ctx, params)`；需熱更新時以 `ctx.params()` 取最新值
- **主動式**：框架為每個 driver 配置獨立執行緒，driver 自行跑迴圈並呼叫 `emit()`：

  ```cpp
  void run(fw::DriverContext& ctx, const CamParams& p) {
      while (ctx.ok()) {          // deactivate / shutdown 時轉為 false
          auto frame = cam.read();
          ctx.emit("image", std::move(frame), stamp);
      }
  }
  ```

  阻塞式讀取需能於 deactivate 時返回（設定逾時或由 `ctx` 提供的停止通知中斷）
- **結束**：資料有限的 driver（如讀檔）呼叫 `ctx.eos()` 後返回 `run()`，視為正常結束；未呼叫 `ctx.eos()` 即返回或拋出例外，視為錯誤，依 `on_error` 處理（§5）
- **時間戳記來源**：
  - fw tap 錄製的 channel（channel metadata 標示）：`publish_time` 即信封時間戳記，直接使用；`header` 為原內容，可能刻意與信封不同，不採用
  - 其他 bag：有 `header.stamp` 時使用之；否則使用訊息的 `publish_time`（`ros2 bag record` 錄的 bag 其值等於記錄時間），`publish_time` 為 0 時使用 bag 記錄時間
  - fw 信封型別的 channel（以 `ros2 bag record` 錄下的 `/fw/...` topic）：自動解開，以內容型別送出，信封時間戳記取自信封
  - ROS 輸入：見 §4.3「時間戳記」的 ROS 邊界
- **既有 ROS 2 節點的資料**：比照 mcap driver 提供固定埠模板，各埠對應的 topic 名稱在圖描述檔綁定（block 實例的 `topics`；§4.8「接到哪裡」的分界）：

  ```cpp
  FW_REGISTER_ROS_INPUT(velodyne_in, OUTPUTS(("points", PointCloud2)));
  ```
  - **邊界 block**：ROS 輸入 / 輸出、`tf_in` / `tf_out`、`ros_service_in` / `out` 在圖上與一般 block 相同（有埠、屬於某個行程框），但沒有處理函式；核心只把它們的埠列為端點，由 ROS 層建立 subscription / publisher / service，核心仍不依賴 ROS
  - 埠型別須有 `.msg` 形式（含 TypeAdapter 型別），編譯期檢查；接收時 executor callback 只取出序列化的位元組，反序列化在框的 worker 上依序進行後送入（同跨框接收，§8「ROS 邊界的執行緒」），信封時間戳記依埠的 `stamp` 設定（§4.3「時間戳記」）
  - 逐埠設定：topic、`stamp`、QoS（預設 reliable / volatile / depth 10，即 rclcpp 預設，可覆寫 reliability、depth、durability）
  - 與外部 publisher 的 QoS 不相容時（如對方是 best_effort 的感測器 driver），以 rclcpp 的 incompatible QoS 事件警示、計入統計並回報 degraded，否則「收不到資料」看不出原因
  - 統計：received、zero_stamp、malformed、not_active、qos_incompatible
- **TF 輸入**：拆成兩個 block，重播時以 mcap driver 的 TFMessage 埠取代 `tf_in`（埠一致可互相替換）
  - `tf_in`：ROS 輸入，輸出 `tf`、`tf_static`（`tf2_msgs/TFMessage`），QoS 同 tf2_ros 的 listener
  - `tf_buffer`：一般演算法 block，輸入 `tf`、`tf_static`，輸出行程內型別 `fw::TfBuffer`，演算法以 `latest` 讀取；行程內型別不可跨框，因此每個用到它的行程框各一份
  - `fw::TfBuffer` 為不可變的值：每條 parent→child 邊的歷史切成小塊，更新時只複製最後一塊（快照做法），讀取的 block 拿到該時刻一致的 TF 樹。不使用 `tf2::BufferCore`（可變、無法便宜複製）；`fw::TiledMap` 完成後維持現有實作（M4 S5 決定，改寫沒有好處）
  - 查詢 `lookup(target, source, time)` 語意比照 tf2：`time = 0` 為兩者共同的最新時間，線性內插與 slerp；失敗回傳原因（未知 frame、不相連、超出時間範圍）。參數 `cache` 預設 10 s（tf2 預設）
  - 每筆 TFMessage 更新一次，信封時間戳記取該筆中最新的 transform 時間；只有 static 時取接收當下的 ROS 時鐘
  - 用於接入只以 TF 發布的資料（如只發 odom→base_link TF 的底盤）；框架內的感測器外參仍以 `calib://` 為準
- **ROS service**：外部 service 經內建 block 接入呼叫連線（§4.3），圖內外使用同一套 API：
  - `ros_service_in`：提供 ROS service 伺服端，收到外部請求後**代為呼叫**圖內 `SERVES` 的 block，回應送回外部呼叫者（rclcpp 延遲回應，不卡住 executor）。永不送出 EOS（同 ROS 輸入）
    - 有一個 `CALLS` 埠 `call`；圖上的 `timeout` **必須設定**（ROS 端沒有可沿用的預設，不替使用者猜），`max_inflight` 預設同一般 `CALLS`；沿呼叫鏈的逾時檢查涵蓋它
    - 請求的信封時間戳記為接收當下的 ROS 時鐘
    - 外部 ROS service 沒有錯誤通道，非 ok 的結果（failed / timeout / unavailable / busy / abandoned，含行程框未啟用、deactivate 中）：註冊時有提供 `on_error(CallStatus, const std::string&, Srv::Response&)` 則由它填好回應後送出（如 `std_srvs/Trigger`、`ResponseStatus` 的 `success` 欄位）；未提供則**不回應**，計入 `unanswered`，載入時警示一次。不回預設建構的 Response（對呼叫者看似成功）
    - deactivate 開始後新到的請求依上一條處理；已在處理中的請求隨排空完成並正常回應
  - `ros_service_out`：本身是 `SERVES` 的 block（埠 `serve`），以 `async_send_request` 把呼叫轉為非同步的外部 ROS 呼叫
    - 外部 service 未就緒時立即回 `unavailable` 並回報 degraded，連上後恢復 ok
    - 不經 `Responder`：呼叫送到 `ros_service_out` 時由核心直接交給 ROS 層，外部回應或逾時時直接結束該呼叫；外部 service 持有呼叫期間與提供者取走請求相同，計入靜止判定
    - 呼叫者先逾時：晚到的回應依既有規則計入 late，並以 `remove_pending_request` 清除 client 端的待處理項
  - 比照 ROS 輸入模板：service 型別在註冊時固定（埠型別須在編譯期確定才能做型別檢查），service 名稱在圖描述檔綁定（block 實例的 `service`）：

    ```cpp
    FW_REGISTER_ROS_SERVICE_IN(initialize_in, autoware_adapi_v1_msgs::srv::InitializeLocalization, &fill_error);
    FW_REGISTER_ROS_SERVICE_OUT(global_loc_out, hdl_global_localization::srv::QueryGlobalLocalization);
    ```
  - 兩者的埠與圖內 block 一致，可互相替換（例如重播時以自寫的模擬 block 取代 `ros_service_out`）；`ros_service_in` 也可直接接 `ros_service_out`（代理外部 service）
  - service 型別相關的操作（建立 server / client、送出、`on_error`）在 block 的 `.so` 中產生，經描述子以不透明指標提供，核心不依賴 ROS
  - 統計：`requests`、`unanswered`（`ros_service_in`）、`unavailable`（`ros_service_out`）；呼叫本身照常計入 `CALLS` 統計
  - 行程框的啟用 / 停用仍走 Lifecycle 標準 service（§4.11），不經此機制
- mcap 讀取器視為一種 driver，底層直接使用 mcap 函式庫（`mcap_vendor`，與 tap 錄製相同；Humble 的 rosbag2 讀取介面不提供 `publish_time` 與 channel metadata，重播 fw tap 需要兩者），只支援 `.mcap`（`.db3` 以 `ros2 bag convert` 轉換）。框架提供**固定埠模板**，使用者只宣告埠，埠本身在編譯期固定，不支援動態埠；讀哪個檔案（URI）與各埠對應的 topic 在圖描述檔綁定，播放行為（`rate`、`lossless`）是參數：

  ```cpp
  FW_REGISTER_MCAP_DRIVER(slam_bag,
      OUTPUTS(("left", fw::Image), ("right", fw::Image), ("imu", ImuSample)));
  ```
  ```yaml
  bag: { driver: slam_bag, file: bags://corridor.mcap,
         topics: { left: /cam/left, right: /cam/right, imu: /imu } }
  # 播放參數（rate、lossless）與其他 driver 一樣以連線接到參數埠（M4）：
  #   edges: [ config://drivers/slam_bag.yaml -> bag.params ]
  ```

  - **播放模式**：預設依 bag 記錄時間即時播放（`rate` 可調）。`lossless: true` 時，driver 等行程框內沒有待處理工作才送出下一筆，可在不丟資料的前提下以最快速度跑完（離線評估、job 模式）。保證範圍是可執行的資料；受阻的資料依佇列策略處理並計入統計（§4.3「資料的狀態」）。流量控制放在資料源頭而非佇列，driver 不在任何環上，不違反 R5
    - 「沒有待處理工作」即 §4.3 的閒置（靜止且 tap 佇列已清空，錄製因此不會在 `lossless` 下丟資料；重播速度受錄製速度限制）：受阻資料不計入（它等的可能正是下一筆輸入，計入的話 driver 會永遠等下去）；進行中的呼叫計入（含經 `ros_service_out` 的外部呼叫）
    - 實作約束：上游送出 latest 時，排程器先更新下游處理函式是否可執行，再把上游的工作標記為完成，避免 driver 在兩者之間誤判靜止
    - `lossless` 只保證該 driver 所在行程框不丟資料；下游若在其他行程框仍可能丟棄，job 圖建議使用單一行程框
      - 2026-11-13 補定：driver 開啟 `lossless` 時，若它有輸出跨框，執行期印一則警告（列出哪些輸出、哪個 topic，並建議放進同一框）。跨框背壓（接收框處理完才放行）是另一個案子。2026-11-13 決定：暫時只警告。跨框背壓（需要接收框回報進度的通道與在途上限，還要決定接收框沒起來時等多久）不做，修正成本太高；要不丟就把 driver 和它餵的 block 放在同一框
      - 2026-11-13 補：接收框在跨框輸入結束（EOS）時報告丟了幾筆，一條輸入只報一次，沒丟就不報。分三類列出：路上遺失（信封序號的缺口，以及 `eos_timeout` 內沒到的）、被拒收（框未啟用、型別不符、格式錯誤）、輸入佇列滿而丟棄（列出各 block.port 的筆數）。數字是最終值：輸入結束後不會再有資料，且輸入沒有 fan-in。`latest` 輸入只留最新一筆，不算丟失。發送端的啟動警告改為指向這則報告
    - `lossless` 強制使用模擬時間：真實時間下 `PERIOD` 會持續產生工作，行程框永遠不會靜止
    - 文件說明：`lossless` 重播時各 block 都跑完才送下一筆，執行時序與現場不同（現場會丟資料、會有處理延遲），適合驗證演算法結果，不適合評估即時效能
  - **送出順序**：多個 topic 依 **bag 記錄時間**（接收時間）排序送出，重現現場的到達順序與延遲（如 GNSS 晚到的量測）；送出的 `Msg<T>` 信封時間戳記仍依上方「時間戳記來源」規則
  - **每張圖只用一個 mcap driver**：資料分在多個檔案（如 LiDAR 與相機分開錄製）時，以 `file: [a.mcap, b.mcap]` 交給同一個 driver，依 bag 記錄時間合併送出
  - **必須使用模擬時間**：圖上有 mcap driver 卻未設 `use_sim_time: true` 為載入錯誤（時間戳記來自 bag，時鐘卻是系統時間時，資料年齡與依時間戳記的判斷都不成立，沒有非這樣用不可的情況）。mcap driver 依記錄時間發布 `/clock`，並直接設定本框的時鐘（本框不必繞經 DDS；其他框照常經 `/clock` 更新）
  - **M3 的實作規則**：
    - 圖上綁定：`file`（一個或多個；`bags://` 對應專案的 `bags/`，§5）、`topics`（埠 → topic，每個埠必須綁定）、`params`（`config://`）。只有 mcap driver 可寫 `file` / `topics`；其他 driver 的 `params` 隨 M4
    - 播放參數：M4 的參數系統之前，由 mcap driver 自己的最小讀取器讀 `params` 指向的 YAML（`rate`，大於 0，預設 1.0；`lossless`，預設 false；不認得的鍵為錯誤），M4 改由參數系統提供時 YAML 檔不變
    - configure 時檢查：topic 不在檔案中（列出檔案中的 topic）、型別與埠不符、tap 錄的是 `VIEW`（檢視型別無法還原為原型別）、參數檔錯誤 → configure 失敗；檔案中未綁定的 topic 忽略
    - `lossless` 期間不計資料年齡；`ON_EOS` 的時間戳記為最後一筆送出資料的時間
    - 有 header 的型別若 `header.stamp` 為 0，視為沒有時間，依序改用 `publish_time`、記錄時間（tap channel 不受影響，用 `publish_time`）

### 4.8 filesystem 與參數系統

- **定址**：統一 URI，例如 `config://sensors/lidar.yaml#/extrinsic/rotation`；前綴決定由哪個 plugin 處理
- **plugin 機制**（M4 定案，不用 pluginlib）：以註冊巨集宣告（與 block 同一套），放在 `filesystem/plugins/`，由 `fw_add_blocks()` 收集進 package 的 `.so`，寫進 manifest，經 ament index 發現、依 manifest 只載入用到的 `.so`、做同一套載入時檢查與 ABI 版本檢查。理由：pluginlib 不知道埠型別，仍須另做型別註冊（資訊重複兩處），且需另寫 XML、錯誤要到執行期才發現；代價是 `ros2 plugin list` 看不到，現成的 pluginlib plugin 須包一層（filesystem plugin 是框架專屬介面，不會有現成 plugin 符合）。plugin 內部實作自由，但對外能力必須註冊為具型別的埠，框架依宣告得知各埠角色，不猜測：`OUTPUTS` 為資料來源、`INPUTS` 為寫入埠（trigger 輸入，plugin 因此是 EOS 的下游；`ON_EOS` 等背景寫入完成才返回，即「寫完才結束」）、`SERVES` 為寫入確認：
  - **資料來源型**（參數、標定、地圖）：圖上為輸出埠，演算法當一般輸入使用
  - **輸入驅動型**（如依 pose 提供周邊地圖）：有輸入埠的資料來源，見下方 disk–RAM 共構
- **請求 / 回應**：使用呼叫連線（§4.3）。定期執行、只需讀最新結果的請求者，也可用一般連線表達，其中一條須為 `latest`（否則違反 R1）
- **執行期形式**：每個 (URI, 行程框) 一個框內節點，統計與健康狀態照一般 block 處理，名稱為 URI（同一 URI 用在多個框時為 `URI@框名`）；輸出不計資料年齡（參數與檔案不是感測資料）。plugin 在所有 block configure 之前 configure、activate 之前 activate，deactivate / cleanup 在 block 之後。只接 latest 埠的來源不是觸發源頭，不影響框的結束（§4.3）
- **plugin 的寫法**（M4 定案）：比照 algorithm 的 class 形式，生命週期回呼相同；`config://` 為框架內建

  ```cpp
  struct VocabPlugin {
      void on_configure(fw::PluginContext& ctx) { ctx.emit("vocab", load_orb_vocabulary(ctx.path())); }  // path()：解析後的實際路徑
  };
  FW_REGISTER_FS_PLUGIN(VocabPlugin, PREFIX("vocab"),
      OUTPUTS(("vocab", ORBVocabulary, GUARANTEED)),     // GUARANTEED：configure 完成時必定有值（保證初值）
      ON_CONFIGURE(&VocabPlugin::on_configure));
  ```
- **`config://` 的輸出型別由連線決定**：輸出埠為泛型，型別取自接到的參數埠的 `FW_PARAMS` 結構；同一 URI（含片段）接到不同結構的埠為載入錯誤（改用不同片段）
- **前綴即資料夾名稱**（M4 定案）：`<prefix>://x` 一律對應 `<專案根目錄>/<prefix>/x`（`config://` → `config/`、`bags://` → `bags/`、`vocab://` → `vocab/`），plugin 只宣告前綴，不能另指資料夾；看到 URI 就知道檔案在哪。兩個 plugin 宣告同一前綴為載入錯誤；所有訊息附上解析後的實際路徑
- **URI 片段**：`#/a/b` 為 JSON Pointer，指到 YAML 內的子樹，型別驗證針對片段進行
- **多輸出的 plugin**：只有一個輸出時連線直接寫 URI；有多個時寫 `map://site.pbstream:snapshot -> loc.map`（`:` 後為埠名稱），沒寫埠名或埠名不存在為載入錯誤並列出可用的埠。URI 的路徑不可含 `:`
- **plugin 的參數埠**（M4 S9，G9）：plugin 也可宣告 `PARAMS(T)`（latest 埠 `params`），以 `ctx.params<T>()` 取值，與 driver 相同；圖上為 URI 接 URI：`config://ws.yaml -> maps://site/:params`（終點不寫埠名時即 `params`）。終點 URI 在多個行程框各有實例時，每個實例各接一份（參數來源每框一份）。其他 URI 接 URI 的連線仍為錯誤
- **背景執行緒送出**：回呼拿到的 `PluginContext&` 只在該次回呼內有效；plugin 自己的執行緒以 `ctx.keep()` 取得可跨執行緒使用的 `std::shared_ptr<PluginContext>`，有效到該 plugin 的 `ON_CLEANUP` 返回為止（plugin 須在此之前停止自己的執行緒）
- **參數埠沒接連線**：`FW_PARAMS` 的每個欄位都有 `DEFAULT` 時取預設值（值完全來自程式碼明寫的 `DEFAULT`）；有欄位沒有 `DEFAULT` 時為載入錯誤，列出缺少的欄位
- **參數的連線**：algorithm 與 driver 一律以連線接到參數埠（`config://orb.yaml -> orb_l.params`），圖上只有一種寫法。algorithm 的參數埠是 latest 輸入；driver 以 `PARAMS(T)` 宣告參數埠，程式以 `ctx.params<T>()` 取最新值（回傳 `Msg<T>` 快照（唯讀），持有期間不變，要新值再呼叫一次，不會在一次迴圈中途看到半套參數）。兩者都隨熱更新換新值。自動更新的 member 綁定暫不提供：會繞過 `USES`，且對 driver 與 `FW_REENTRANT` 不安全；需要時再加，不影響既有 APIblock 實例沒有 `params` 鍵（寫了即為未知鍵錯誤）
- **參數來源每框一份**：參數類來源（`config://`、`calib://` 等）在每個用到它的行程框中各建一份實例，參數連線永遠在框內（`FW_PARAMS` 結構不是 `.msg`，無法跨框）；調參時由 `fw_agent` 送往所有持有該 URI 的行程框
- **生命週期回呼的 latest 埠**：`ON_CONFIGURE` / `ON_ACTIVATE` 執行時資料還沒開始流動，`ON_DEACTIVATE` / `ON_CLEANUP` 時也不保證每個埠都收到過值。因此生命週期回呼 `USES` 的 latest 埠若不是接保證初值的來源，必須宣告為 `fw::Optional`（沒有值時為空），否則為載入錯誤並說明原因
- **保證初值**：資料來源型 plugin 的型別宣告 configure 完成時是否必定有值（參數來源、`calib://`、`map://`、`vocab://` 等是；`state://` 與輸入驅動型不是）。接到這類來源的 latest 埠：R2 豁免（§4.3）、activate 時先於 driver 送出（§5）、可被 `ON_CONFIGURE` / `ON_ACTIVATE` 等生命週期回呼 `USES`（§4.1）。filesystem 資料來源先於 block configure
- **大型資料 plugin 全系統一份**：地圖工作集、詞袋等大型資料 plugin 只能有一個實例，避免記憶體與 IO 加倍；plugin 以 `ONE_INSTANCE` 宣告，同一實際路徑（解開 symlink）在整張圖（所有行程框、所有 URI 寫法）只能有一個實例，由編輯器與 `fw_container` 載入時檢查（M4 S9，G8）；其輸出為行程內型別，用到它的 block 必須與它同框（跨框的行程內型別規則已擋下）
- **參數即資料**：參數不使用 ROS 參數機制。`config://` 節點讀取使用者格式的 YAML，以輸出埠送出，演算法以 `latest` 輸入接收，型別由 `FW_PARAMS` 宣告；使用者不需撰寫 `ros__parameters` 格式
- **唯一真值**：參數值只來自 YAML 檔（與執行中的暫存層），圖描述檔與 launch 只綁定 URI，不能覆寫參數值
- **「接到哪裡」在圖、「怎麼運作」在參數**：資料 URI、外部 topic 與 service 名稱描述 block 接到哪裡，屬於圖描述檔（與 `expose` 同類）；裝置設定、播放速率等行為才是參數。外部名稱改變等於改接線，需重啟行程框，不適用參數的熱更新與暫存層
- **執行中熱更新**：plugin 監看檔案變更 → 送出新值 → 下游以 `latest` 取得
- **熱更新的實作**（M4 S2 定案）：
  - 每個行程框一條監看執行緒（一般排程，不影響即時性），從 configure 到 cleanup 都監看；inactive 時照常更新 latest 值（不觸發處理），activate 後 block 即拿到最新值
  - **以「寫入已完成」的事件判斷，不靠等待時間**：Linux 監看檔案所在的資料夾（編輯器「寫暫存檔再改名」後原檔已不存在），只在 `IN_CLOSE_WRITE`（寫入者關檔）與 `IN_MOVED_TO`（改名完成）時讀檔，寫多久都不影響；檔案經 symlink 放在其他磁碟時，連結與實際檔案的資料夾都監看。讀檔前後各取一次大小與修改時間，不同即表示讀的期間被改了而重讀（相同不代表沒改）。**不以大小、修改時間、inode 判斷內容是否改變**：Linux 的檔案時間粗粒度，同一個 tick 內寫入相同大小的新內容，三者全都不變（M4 S5 發現並修正）。監看在 plugin 讀檔**之前**就開始，configure 結束前收到的事件先記下，configure 完成後補送，因此讀檔之後的變更不會漏掉。macOS（只用於開發）沒有關檔事件，輪詢 500 ms，連續兩次大小與修改時間不變才讀
    - 2026-11-16 補定（程式碼審視 B2）：資料夾加不進 inotify 時（資料夾還不存在，或使用者的 watch 用完，後者 `errno` 為 `ENOSPC`），不再無聲地失去熱更新：stderr 印出 `fw: <路徑> is checked for changes every 500 ms instead of being watched: <原因>`（`ENOSPC` 時附上調高 `fs.inotify.max_user_watches` 的提示），該路徑改為每 500 ms 輪詢，大小與修改時間連續兩次相同才視為寫完（與 macOS 的做法相同）。其餘路徑照常走 inotify。測試：`reload` 的 `a_file_whose_folder_cannot_be_watched_is_polled`
  - 剩下框架擋不住的情況（文件說明）：寫入工具分多次「開檔、寫、關檔」才寫完，而中間某次關檔時內容恰為合法但不完整的 YAML，中間值可能被套用；建議原子存檔，`fw params set` / commit 由 `fw_agent` 寫檔，一律原子寫入
  - 同一檔案只解析一次（以檔案內容為快取鍵），各片段共用；每個 plugin 實例只比對自己的片段（標準文字比對，只改註解或排版不重送），有變才送
  - 失敗（使用者直接改檔）：YAML 語法錯或驗證不過時保留舊值、該實例轉 degraded 並附所有錯誤（含行列號）；檔案被刪除時保留舊值、轉 degraded；改好或重新出現後恢復並送出新值。同一組錯誤只記一次日誌
  - 新值以 latest 送出（時間戳記為當下 ROS 時鐘），處理函式下次被呼叫時才拿到，不會在執行中途改變；driver 下次呼叫 `ctx.params<T>()`。`ON_CONFIGURE` 不重跑：只在 configure 用到的參數（如模型路徑）熱更新不生效，需重新 configure（文件說明，框架無法得知哪些欄位只在 configure 用到）
  - 使用者 plugin 以選用的 `ON_FILE_CHANGED(&Cls::fn)` 接收變更：有宣告的才監看其 `ctx.path()`，變更時呼叫（與該 plugin 的生命週期回呼互斥），plugin 自行重讀並 `ctx.emit`；沒宣告的（如只載入一次的詞袋）不監看
  - 重算生效值集中在一處：S2 只有 YAML 的值，S3 再疊上暫存層，監看流程不變
- **檔案與記憶體的同步**：生效值 = YAML 值疊上暫存層（暫存層優先）。任何變更（檔案被修改、線上修改進暫存層、commit、discard）都只做同一件事：重算生效值，與上次送出的比較，有變才送出。commit 寫回 YAML 後重算的值與記憶體相同，不重送；discard 後回到 YAML 的值並送出；重新啟動只讀 YAML
- **線上修改只經官方 API**：編輯器與 CLI 不直接寫 YAML，而是送「URI#/路徑 = 值」給 `fw_agent`（`fw params set config://cam.yaml#/fx 612.5`；M6 的 VS Code extension 經 unix socket 用同一 API）。`fw_agent` 依 manifest 中的 `FW_PARAMS` schema 檢查型別、`RANGE`、群組，不合法當場拒絕並附原因，合法才進暫存層並熱更新；寫檔只發生在 commit，只替換該 key 的文字
- **型別驗證**：演算法註冊時宣告參數結構，啟動時自動驗證 YAML，編輯器據此產生參數表單。configure 時驗證失敗為載入錯誤（列出檔名、行列號、欄位、期望與實際值）；熱更新時（使用者直接改檔）失敗則保留舊值、該來源轉 degraded 並附訊息，檔案改對後恢復，不送出半套參數
- **大型資源**：plugin 統一作為「快照提供者」，輸出 COW 型別（如含 `fw::TiledMap` 的地圖型別），與建圖演算法輸出相同型別，下游不需區分來源

#### disk–RAM 共構（資料大於 RAM）

採**推送式工作集**，演算法不自行從 disk 拉取：

```
pose ──► [Map plugin] ──► 快照（只含已載入 RAM 的 tiles）──► 定位／規劃
            │  依 pose 預載周邊 tiles、LRU 淘汰
            ▼
          disk（tile 檔）
```

- plugin 在背景執行緒做 IO 與預載，輸出的快照只含已在記憶體中的 tile；演算法不會因 disk IO 阻塞
- 缺少的 tile 明確標示為「不在工作集」，由演算法決定處理方式
- 淘汰：從工作集移除；仍被舊快照持有的 tile 由參考計數留住，放開後才釋放（API 不提供 tile 的 `shared_ptr`，§4.4）
- 寫回：tile 不可變，變更過的 tile 於背景寫回 disk（write-behind），存檔不需暫停系統
- **實作規則**（M4 S9 定案，G1–G9）：
  - **形式**（G1）：框架不內建工作集 plugin，而是提供函式庫 helper `fw::WorkingSetLoader<Key, Tile, Hash>`，放在使用者 plugin 類別中當成員；helper 負責背景 IO 執行緒、預載、預算、淘汰、髒 tile 寫回、送出快照。tile 檔格式與「周邊」的定義由使用者提供（框架不猜）：
    ```cpp
    using MapWS = fw::WorkingSet<Idx2, Tile>;
    FW_REGISTER_TYPE(MapWS, "app/MapWS");
    struct WsParams { std::size_t max_tiles; };   // FW_PARAMS，max_tiles 無 DEFAULT
    struct MapPlugin {
        fw::WorkingSetLoader<Idx2, Tile> ws;
        void on_configure(fw::PluginContext& ctx) {
            fw::WorkingSetLoader<Idx2, Tile>::Options o;
            o.max_tiles = ctx.params<WsParams>()->max_tiles;
            o.file = [](const Idx2& k) { return std::to_string(k.x) + "_" + std::to_string(k.y) + ".tile"; };
            o.read = &read_tile;     // Tile read_tile(std::istream&)
            o.write = &write_tile;   // void write_tile(const Tile&, std::ostream&)
            ws.start(ctx, "map", std::move(o));
        }
        void on_focus(fw::PluginContext&, const Pose& p) { ws.want(keys_around(p)); }   // 依優先順序排好的 key
        void on_edits(fw::PluginContext&, const TileEdits& e) { for (auto& [k, t] : e.tiles) ws.apply(k, t); }
        void on_eos(fw::PluginContext&) { ws.flush(); }
        void on_cleanup(fw::PluginContext&) { ws.stop(); }
    };
    FW_REGISTER_FS_PLUGIN(MapPlugin, PREFIX("maps"), ONE_INSTANCE, PARAMS(WsParams),
        ON(("focus", Pose, trigger, QUEUE(1, drop_oldest), COALESCE), &MapPlugin::on_focus),
        ON(("edits", TileEdits, trigger, QUEUE(64, drop_newest)), &MapPlugin::on_edits),
        ON_EOS(&MapPlugin::on_eos), OUTPUTS(("map", MapWS)),
        ON_CONFIGURE(&MapPlugin::on_configure), ON_CLEANUP(&MapPlugin::on_cleanup));
    ```
  - **圖上的寫法**（G2）：`pose -> maps://site/:focus`、`maps://site/:map -> loc.map`（latest）、`config://ws.yaml -> maps://site/:params`。URI 以 `/` 結尾為資料夾，tile 檔在其中（`file(key)` 回傳相對路徑）。輸出不是 `GUARANTEED`
  - **輸出型別**（G3）：`fw::WorkingSet<Key, Tile, Hash>` 本身即 COW 值（內含兩張 `fw::TiledMap`：tile 與狀態），沒有另外的快照型別。`find(key)` → `const Tile*`；`state(key)` → `loaded`（在 RAM）/ `loading`（要求了、還在讀）/ `absent`（disk 上沒有）/ `failed`（讀取失敗）/ `outside`（不在要求範圍）；`size()`、`for_each`、`for_each_changed`。使用者以 `FW_REGISTER_TYPE` 給它型別名稱（行程內型別，可宣告 `VIEW`）
  - **送出時機**（G4）：一批載入（或套用的編輯、淘汰）完成後送出一次，同一批合併為一個版本；一批 = 載入佇列清空，或已累積 `batch` 個 tile（選項，預設 16）。時間戳記為當下 ROS 時鐘，不計資料年齡
  - **預算**（G5）：`max_tiles` 必填（建議來自參數埠），框架不設預設值。超過時從不在目前要求範圍內的 tile 依 LRU 淘汰；要求範圍本身超過預算時只載入優先順序在前的 `max_tiles` 個，轉 degraded 並警示一次，回到預算內後恢復。讀取者持有的舊快照照樣留住 tile
  - **寫回**（G6）：採「編輯指令 → 單一 owner」模式（§4.4）：建圖演算法輸出 tile 的變更，接到 plugin 的寫入埠，handler 以 `ws.apply(key, tile)` / `ws.erase(key)` 套用，語意為整個 tile 取代；被套用的 tile 標為髒，背景寫回。髒 tile 寫完才能淘汰；寫入失敗時轉 degraded、保留為髒，1 秒後重試，其他髒 tile 照常寫回（失敗的 tile 無法淘汰，期間可能超過 `max_tiles`，統計標示）。`flush()`（`ON_EOS`）與 `stop()`（cleanup）寫完所有髒 tile 並 fsync 後才返回，因此「寫完才結束」沿用 §4.8 的寫入埠
  - **tile 檔的崩潰安全**（G7）：tile 檔由 helper 讀寫（使用者的 `read(std::istream&)` / `write(const Tile&, std::ostream&)` 只處理內容），每個 tile 先寫 `.partial`、fsync 再改名，單一 tile 不會寫到一半；`erase` 刪除該檔。文件說明：崩潰時 disk 上可能新舊 tile 並存（不做 journal）
  - **全系統一份**（G8）：plugin 宣告 `ONE_INSTANCE`（見上方「大型資料 plugin 全系統一份」）
  - **參數**（G9）：plugin 的 `PARAMS(T)` 與 `ctx.params<T>()`（見上方「plugin 的參數埠」）
  - **執行緒**：每個 helper 一條 IO 執行緒，依序處理：擋住淘汰的髒 tile → 依優先順序載入 → 其餘髒 tile；`want()` 與 `apply()` 只登記並喚醒它，不做 IO，因此 plugin 的寫入執行緒不會被 disk 擋住。淘汰順序為一條串列（不在要求範圍內、在記憶體中的 tile，最久沒被要求或修改的在前），取淘汰對象、移動、移除皆為 O(1)；髒 tile 另存集合，載入以游標前進，`want()` 的成本只與新舊要求範圍的大小成正比，與工作集大小無關。讀取失敗轉 degraded，該 key 標為 `failed`，下次 `want()` 不再包含它之後重新要求才重試
  - **統計**：`ws.stats()`（`loaded`、`loading`、`dirty`、`loads`、`writes`、`evictions`、`failures`、`over_budget`）；健康狀態經 `ctx.report`
  - **決定於使用者之外**（實作時決定，見回報）：helper 與值型別分開命名（`WorkingSetLoader` / `WorkingSet`）；`failed` 狀態；`batch` 預設 16

#### 參數結構

參數結構於註冊時宣告，用於 YAML 驗證、編輯器表單與存檔規則。**群組**同時是 UI 分組與存檔的最小單位：

```cpp
FW_PARAMS(CameraParams,
    GROUP("intrinsic", PERSIST(ask),
          FIELD(fx, RANGE(0, 5000)), FIELD(fy, RANGE(0, 5000)),
          FIELD(cx), FIELD(cy)),
    GROUP("extrinsic", PERSIST(ask),
          FIELD(rotation), FIELD(translation)),
    GROUP("debug", PERSIST(never),
          FIELD(draw_features, DEFAULT(false), DESC("在影像上畫出特徵點"))));
```

- `FIELD`：成員名稱即 YAML key（可另指定），選填 `DEFAULT`、`RANGE`、`DESC`。型別限數值、bool、string、固定長度陣列、`std::vector` 與巢狀 `FW_PARAMS`，其他型別為編譯期錯誤（寫回 YAML 時才能表達）。YAML 中有結構沒有的 key 為錯誤（附 did you mean）；缺少沒有 `DEFAULT` 的欄位為錯誤
- 不寫 `GROUP` 的欄位歸入預設群組（`PERSIST(ask)`）
- `PERSIST(ask)`：預設，執行中的變更需經使用者確認才寫檔
- `PERSIST(never)`：只在執行期有效（除錯開關等）；此類群組沒有 commit，演算法提案一律立即生效
- `APPLY(immediate)`：演算法提出的值不等 commit 即生效（預設為 commit 後生效，見下方）
- 參數不提供自動寫檔（狀態類資料見 §4.8 `state://`）

#### 執行中變更與存檔

**YAML 檔為真值，執行中的變更先進暫存層（pending）**：

```
YAML 檔（真值）──載入──► 生效中的參數 ◄── 暫存層 ◄── 編輯器即時調參
                                           ◄── 演算法提出的值（標定結果等）
                              │
                   使用者檢視差異、勾選群組
                              ▼
                      批次寫回 YAML（commit）
```

- 編輯器與 CLI 的變更立即生效（熱更新），但不寫檔
- **演算法提出的值預設 commit 後才生效**（例如線上標定的外參，未經審核不套用）；群組可宣告 `APPLY(immediate)` 讓提案立即生效，用於演算法自行調整、可隨時捨棄的參數
- 暫存層對同一 key 只保留最新值（每幀提案的演算法不會堆積大量紀錄），差異畫面顯示「YAML 值 → 最新暫存值」
- 同一群組必須一起存或一起捨棄（例如外參旋轉與平移）
- 批次確認：編輯器「未儲存的參數變更」面板依群組列出 `檔案 / key / 舊值 → 新值`，勾選後一次寫回；CLI 對應 `fw params diff`、`fw params commit --group <name>`、`fw params discard`
- 暫存層落地於 `.fw/pending/`：機器人關機時無人可確認，下次開編輯器或 CLI 時再審，不在關機時要求互動
- **重新啟動不套用暫存變更**：YAML 永遠是真值；啟動時若有未審的暫存變更，於編輯器與 CLI 提示
- **檔案擁有者**：`fw_agent` 是參數 YAML、`.fw/pending/`、`.fw/history/` 的唯一寫入者（圖描述檔與版面檔由 VS Code 或使用者手動編輯，§4.9）；容器內的參數提案經 unix socket 交給 `fw_agent`，`fw params` CLI 亦經由 `fw_agent`
- 衝突：暫存期間檔案被外部修改時，差異畫面標示衝突，不直接覆蓋
- 寫檔前備份舊版本至 `.fw/history/`，可退回
- 演算法提出的值：filesystem plugin 可有「參數提案」輸入埠，提案同樣進入暫存層等待確認，生效時機見上方
  - 參數提案埠同樣是 EOS 的下游：收到 EOS 後，plugin 等 `fw_agent` 回報已寫入 `.fw/pending/` 才算收尾，`mode: job` 不會在提案送達前退出；連不上 `fw_agent` 時逾時，提案內容完整記入行程框日誌以免遺失
- 寫回時只修改對應 key 的文字，保留使用者的註解與格式（M4 S3 定案）：純量（任何引號風格）與單行 flow 清單原地替換；跨行的 block 清單改寫成單行 flow 清單（清單內的註解消失，commit 時明確告知）；YAML 中沒有的 key（原本用 `DEFAULT`）在所屬 map 最後加一行，縮排對齊同層。寫入前重新解析確認結果正好是預期的值，不符即放棄、檔案不動；原子寫入（暫存檔加改名），舊檔備份到 `.fw/history/`
- **暫存層的存放與驗證**（M4 S3 定案）：存在 `<專案>/.fw/pending/<config 下的相對路徑>.yaml`，每筆為檔案層級的 key 路徑（如 `/left/kp`）、新值、建立暫存時 YAML 的原值。commit 時 YAML 的值已不等於原值（有人直接改了檔案）即為衝突：該群組拒絕 commit，`diff` 標示，須先 discard 或重新 set。`fw params set` 時 agent 把套用後的片段送給持有該 URI 的容器，以 block 自己的 `FW_PARAMS` 解碼器試解，全部接受才進暫存層並熱更新，否則回傳錯誤；因此 `set` 只能改執行中的框正在使用的 URI（沒有框在用時提示直接編輯檔案），`diff` / `commit` / `discard` 不需要容器。CLI：`fw params set <uri>#/路徑 <YAML 值>`、`diff`、`commit [--group g] [<uri>]`、`discard [--group g] [<uri>]`；`PERSIST(never)` 的群組只生效，`diff` 標示「不存檔」，`commit` 跳過。容器 configure 時，它讀的檔案有未審的暫存變更即提示
- 演算法的參數提案埠是 plugin 的輸入埠，與 S6 的寫入埠同一套機制，隨 S6 實作
- **參數提案埠的實作**（M4 S6）：同一 URI 有讀取端也有提案時為同一個實例（`config:<型別>+propose`，讀取端改用它）。框內以 `FW_PARAMS` 的 schema 把提案轉成各欄位的 YAML 值，與生效值比對，只把不同的 key 連同群組、persist、是否立即生效交給 `fw_agent`；agent 寫入 `.fw/pending/`（暫存項目多一個 `applied` 旗標：`false` 為等待 commit 的提案），立即生效的推給所有讀該檔的框，其餘 commit 寫回 YAML 後經熱更新生效；`fw params diff` 標示「proposed by an algorithm: takes effect when committed」。框內等 agent 回報最多 5 秒（框架內部的逾時，非使用者設定）
- **參數提案埠的實作規則**（M4 S6 定案）：提案埠是 `config://` 自己的寫入埠：`calib.extrinsics -> config://cam.yaml#/extr`（進入 URI 的連線即接到提案埠，不影響「只有一個輸出時直接寫 URI」）。型別為送出端的 `FW_PARAMS` 結構，須與同一 URI 讀取端的結構相同（否則載入錯誤）。提案送出整個片段的值，`fw_agent` 與生效值比對，只把有變的 key 放進暫存層（同群組一起處理），生效時機依上方規則。EOS 時等 `fw_agent` 回報已寫入 `.fw/pending/` 才結束；連不上時逾時並把提案完整記入日誌。沒有 `fw_agent` 的 `Container`（測試）提案埠轉 degraded（「沒有 fw_agent」），不靜默丟棄。放在 `config://` 本身而非另開前綴：同一檔案只有一個入口，看到 URI 就知道提案落在哪裡

#### 資料檔輸出（地圖、軌跡、狀態）

參數以外的檔案（存檔的地圖、位姿圖、軌跡、評估結果、上次位姿等）**經 filesystem plugin 的寫入埠**輸出，block 不自行決定路徑、不直接開檔；函式庫必須在運算中自行讀寫檔案時，改用 `fw::File` 資源（§4.4）：

```
pose_graph ──ON_EOS 輸出 PoseGraphFile──► [out://maps/site/] ──► disk
amcl ──每 2 s 輸出 Pose──► [state://amcl_last_pose] ──► disk ──latest──► amcl（下次啟動）
```

- 路徑由 URI 決定，圖描述檔綁定，與參數同樣可在編輯器中看見與更換；寫入格式由 plugin 決定（框架提供通用的 `out://`：`.msg` 型別序列化為 mcap / YAML，其他型別由使用者以 plugin 擴充）
- 寫入在 plugin 的背景執行緒進行，block 不因 IO 阻塞；EOS 時 plugin 寫完才結束（plugin 也是 EOS 的下游）
- **需要寫入確認時**：寫入埠是送出即不管，block 不知道何時真正寫好。寫入 plugin 另提供 `SERVES`，block 以呼叫連線寫入，plugin 寫入並 fsync 後才回應（失敗時以 `res.fail()` 回 `failed`）；例如「存檔」service 據此在檔案確實寫好後才回覆呼叫者：

  ```cpp
  CALLS(("save", fw::WriteFile<TsdfMap>, TIMEOUT(30s)), &MapSaver::on_saved)
  ```
- **狀態不是參數**：`state://` 寫入即生效、不經暫存層、不需確認，下次啟動直接讀取；參數則維持暫存層與 commit 流程
  - 第一次執行時檔案不存在、沒有值，讀取端應宣告 `fw::Optional`（`state://` 不是「保證初值」來源，不適用 R2 豁免）
- 同一資料檔只能有一個寫入者（寫入埠或 `read_write` 的 `fw::File`），由編輯器與 `fw_container` 載入時檢查；以**解析後的實際路徑**（解開 symlink）比對，不是 URI 字串：前綴即資料夾名稱，不同前綴只有經 symlink 才會指到同一個檔案（如把大型資料放到其他磁碟時），但仍須擋下
- **寫入 plugin 的實作規則**（M4 S6 定案）：
  - **寫法**：寫入埠以 `ON(("pose", Pose, trigger, QUEUE(256, drop_newest)), &Cls::on_pose)` 宣告，處理函式為 `void fn(fw::PluginContext&, const T&)` 或 `(fw::PluginContext&, fw::Msg<T>)`，沒有 `USES` / `EMITS`；可有 `ON_EOS(&Cls::fn)`（`void fn(fw::PluginContext&)`：flush、fsync、關檔）；寫入確認為 `SERVES(("save", fw::WriteFile<T>), &Cls::on_save)`（`void fn(fw::PluginContext&, const fw::WriteFile<T>::Request&, fw::Responder<fw::WriteFile<T>>)`）
  - **執行**：每個有寫入埠或 `SERVES` 的 plugin 實例由框架配一條**寫入執行緒**執行這些處理函式（不占 worker），plugin 在其中同步寫檔；寫入埠的資料與 `SERVES` 的請求依到達順序處理，因此存檔請求反映它之前送出的所有資料。與該 plugin 的生命週期回呼、`ON_FILE_CHANGED` 互斥。佇列中未寫的資料算框內未完成的工作：deactivate 的排空等它們寫完（受 `stop_timeout` 限制）
  - **佇列**：plugin 的寫入埠必須明寫 `QUEUE`（否則編譯期錯誤），框架不猜預設值；任何丟棄都使該 plugin 轉 degraded（附丟棄次數）；宣告 `COALESCE` 的埠（只關心最新值，配 `QUEUE(n, drop_oldest)`）被新值取代的資料計為「合併」（`coalesced`），不算丟棄、不轉 degraded（M4 S6 補充，避免與 `state://` 的合併語意矛盾；框架不猜，由宣告說明）。圖上可在進入 URI 的連線覆寫：`- { from: slam.traj, to: "out://traj.mcap", queue: 4096 }` 或 `queue: { depth, policy }`（同 block 的 `queue:`）；連線終點是 block 時寫 `queue` 為錯誤，改用該 block 的 `queue:`（每個埠只有一種設定方式）。fan-in 禁止，每個寫入埠只有一條連線，不會有歧義
  - **連線**：進入 URI 的連線接到其寫入埠；寫入埠多於一個時以 `uri:port` 指定（同 S1 的 R1）。呼叫連線 `saver.save -> out://maps/site.yaml:save`
  - **EOS**：寫入埠是 trigger 輸入，plugin 節點是 EOS 的下游（加入 R6 等待圖）；所有上游結束且佇列寫完後，於寫入執行緒呼叫 `ON_EOS`，返回後 plugin 才結束，job 模式等它
  - **寫入失敗**（磁碟滿、權限）：plugin 以 `ctx.report` 轉 degraded / error；內建 plugin 轉 degraded 附 errno 訊息，該筆丟棄並計數，後續照寫
  - **統計**：寫入筆數、位元組、丟棄筆數、佇列深度最大值、每筆寫入耗時（直方圖）、最後一次錯誤
  - **單一寫入者**：寫入埠、`SERVES` 寫入（S7 起含 `read_write` 的 `fw::File`）依解開 symlink 後的實際路徑比對；同一寫入 URI 在兩個框各有實例亦為錯誤（建議從同一框寫入）；`state://` 的讀與寫是同一個實例，不算兩個寫入者
- **`out://`**（M4 S6 定案）：格式由副檔名決定，只接 `.msg` 型別（其他格式或行程內型別為載入錯誤，提示自寫 plugin）
  - `.mcap`：每筆附加，zstd 壓縮，channel 以來源埠命名（`slam.traj`），schema 同 tap 錄製；`ON_EOS` 或 cleanup 時寫入索引並關檔
  - `.yaml`：每筆以原子寫入把整個檔案換成最新值（評估結果、最後一次輸出）
  - 寫到 `<檔名>.partial`，關檔時改名（崩潰時留下 `.partial`）；同名舊檔被取代。URI 可用 `{start}`（configure 時的系統時間 `YYYYmmdd-HHMMSS`）與 `{box}`：`out://runs/traj-{start}.mcap`
  - 預設佇列 `QUEUE(1024, drop_newest)`（保留連續的開頭），可於連線覆寫
  - 寫入確認：`.yaml` 寫入並 fsync 後回應；`.mcap` 附加該筆並把 chunk flush 到磁碟後回應
- **`state://`**（M4 S6 定案）：同一 URI 有寫入埠與輸出（`amcl.pose -> state://amcl_last_pose`、`state://amcl_last_pose -> amcl.init`）
  - 輸出只送 configure 時讀到的值（上一次執行留下的），執行中的寫入不從輸出送出，語意單純、不會自己餵自己
  - 只接 `.msg` 型別；檔案為 ROS 序列化（CDR）加記錄型別名稱的檔頭，每次寫入原子寫入並 fsync；檔案不存在時沒有值（讀取端用 `fw::Optional`），型別不符或損壞時轉 degraded 並附原因、不送值
  - 預設佇列 `QUEUE(1, drop_oldest)` 加 `COALESCE`（寫得慢時合併為最新狀態，不轉 degraded），可於連線覆寫；提案埠同樣是 `COALESCE`
- **`fw::WriteFile<T>`**：服務型別，回應 `{ std::string path }`（實際寫入的路徑）；plugin 寫入並 fsync 後 `reply()`，失敗 `fail()`。請求以 `fw::WriteFile<T>::Request{value}` 建立，寫入端以 `req.value()` 取得 `const T&`（M4 S6 實作時決定：請求內部存值的共享指標與其序列化方式，依型別在載入時建立的內建 writer 不知道 `T` 也能寫入）
- **內建 writer 的實作**（M4 S6）：`out://`、`state://` 需要 rmw 序列化、mcap 與 `.msg` 定義，放在 ROS 函式庫（fw_ros），以 writer factory 依寫入的型別建立（每型別一份；`state://` 的來源 factory 與 writer factory 產生同一份）；純核心建置（macOS 開發）沒有這兩個前綴。`fw` CLI 在 ROS 建置中連結它們，`fw check` 看得到。寫入埠的序列化方式在執行時取自來源輸出（每個寫入埠只有一條連線）；`.yaml` 用 ROS 為訊息產生的 `to_yaml`
- **`PluginContext` 的寫入用介面**（M4 S6）：`source(port)`（來源 `block.port` 與其輸出描述）、`now()`（框的 ROS 時鐘）、`wrote(bytes)`（統計）；`path()` 已代入 `{box}` / `{start}`。plugin 的寫入埠沒接連線不警示（內建 writer 同時有 `in` 與 `save`，只用其一是常態）
- **資源的 `store:`**：M4 S7 與 `data://` 一起定案，見 §4.4 `fw::File` 的實作規則（F13）
- `fw_agent` 只擁有參數檔與 `.fw/`，資料檔由容器內的 plugin 寫入，兩者的檔案範圍不重疊；唯一例外是行程框停止時的手動還原（`fw data restore`），此時沒有 plugin 持有該檔案

### 4.9 components：圖形化編輯器

- 讀取 **manifest（JSON）** 取得所有可用 driver、algorithm、filesystem 項目、共享資源及其埠與參數
- 拖拉 block、拉線連接埠；型別不符時即時提示
- **行程框**：同一框內的 block 由同一個 `fw_container` 執行（框架直接傳遞、零複製）；跨框連線標示為「會序列化」
- 檢查規則以附錄 C 為準，`fw_container` 載入時做同一套檢查；編輯器另顯示各處理函式的 `USES` / `EMITS`
- 指定哪些輸出要暴露給 transport 層
- **產出**：圖描述檔 + ROS 2 launch 檔（每個行程框一個 `fw_container` 行程；不含 `fw_agent`，由容器確保它在跑，§4.11；不含參數值），改圖不需重新編譯
- 可將行程框「凍結」為編譯期融合（§4.10 B；未實作，§8）
- **替換 block**：埠名稱與型別相容時一鍵替換（例如相機 driver ↔ mcap driver），live 與重播版各存一份圖描述檔，不做圖檔繼承
- 「未儲存的參數變更」面板（§4.8）
- 支援為尚未存在的 block 產生原始檔骨架（`.cpp`，含註冊巨集），使用者只填函式本體；既有檔案不覆蓋

manifest 產生方式：提供 `fw manifest` 工具，載入所有 `.so` 後輸出 registry 內容；建置時亦自動輸出 manifest JSON（由 `fw_add_blocks()` 安裝至 `share/<pkg>/fw_manifest.json`，見 §5「專案結構」）。只能在特定平台編譯的 block（如僅有 arm64 版 SDK 的 driver）不會出現在其他平台的建置中，編輯器的 extension host 跑在目標機器上（見下），直接以 `fw manifest` 讀取該機器的 manifest。

#### VS Code extension 架構（M6 定案）

編輯器是 VS Code extension（`fw/editor/`，TypeScript + React Flow），不做獨立網頁版。遠端一律經 VS Code Remote（SSH / Dev Container），框架不開任何網路連接埠。

```
webview（React Flow，畫面）
   ⇅ postMessage
extension host（Node；extensionKind: workspace，跑在專案所在的機器或容器內）
   ├ unix socket（§4.11 現有協定）⇄ fw_agent ⇄ fw_container
   └ 子行程：fw check --json、fw manifest、fw launch
```

- **圖檔**：以 `CustomTextEditor` 開啟 `*.graph.yaml`，文件即真值；復原、未存標記、存檔、外部變更偵測由 VS Code 處理。改圖以 JS `yaml` 的 Document API 轉成文字編輯，保留註解與順序
- **版面**：節點座標存於版面檔（`foo.graph.yaml` 對應 `foo.graph.layout.json`，內容為 `{ "version": 1, "nodes": { 名稱: {x, y} } }`，鍵排序、座標取整數，git diff 乾淨；建議納入版本控制），不進圖檔（hash 與未知鍵檢查不受影響）；版面檔遺失或對不上時自動排版，不是錯誤（S4 定案）
  - 拖完節點就直接寫版面檔，與圖檔的存檔無關（不把內容沒變的圖檔標成未存）；代價是復原不了移動
  - 沒有座標的節點才自動排版；另有「重新排版」按鈕。在畫布上做的第一個改動會把所有節點目前的位置一併寫入，否則新連線會讓自動排的節點跳動；只改文字時維持自動排版
  - 名稱要等圖檔存檔才從版面檔移除，復原刪除或改名時節點回到原位
- **改圖只動相關的行**（S4 定案）：以 Document API 找位置，再對那幾行做文字編輯，不重新輸出整份檔案（`String(doc)` 會破壞對齊），其他行逐字元不變。新連線一律加在 `edges` 尾端、寫成 `- a.out -> b.in`；刪除 `a.out -> [b.x, c.x]` 的其中一條時只移除該目標
- **行程框**（S5 定案）：框的大小由成員（block、資源）的外框算出，不存座標，版面檔格式不變；URI 畫在框外（同一個 URI 可能接到多個框）。只有標題列可以拖動，拖了整框一起移；框內空白處穿透，照常平移畫布
  - 移框：放開時游標落在另一個框裡，就把 block 或資源移到那個框（改圖檔、可復原、不另外確認），拖曳時目標框亮起；拖到空白處只移動位置。跟著 block 的資源不自動搬，違反規則由 `fw check` 報告。復原只放回原來的框，座標不變（移動復原不了）
  - 工具列「New box」新增框，雙擊框名改名，選取標題列按 Delete 刪框及框內的 block、資源與它們的連線和 tap（可復原）。空框畫成佔位框，放在所有框下方；最後一個 block 移走後框仍保留（框上可能有設定）
  - 框的設定（`workers`、`priority` 等）不做表單，以文字編輯
  - 跨框連線畫成虛線，游標移上去顯示會序列化；只比較兩端所在的框，不重寫規則
- **自動排版**（S5 定案）：整張圖由左到右分欄，每個框占一條橫帶（框不重疊），URI 在最上方的橫帶。只有個別節點沒座標時放在該框同一欄的最下面，不保證不重疊。欄內預設照檔案順序，換個順序能減少交叉時才換（依上下游埠的平均高度排序，只動沒座標的節點；有座標的不動，順序只在排版時決定，不存）
- **連線高亮**：游標在節點、埠或連線上時，相關的線加粗顯示在節點之上，其他線變淡；沒有游標時改看選取的節點與連線；埠只帶出自己的線。只影響顯示。沒有相關的線時不變淡，拉新連線時暫停。線本身不避開節點（直角走線與繞線討論過，先不做）
- **規則標示**（S5 定案）：`fw check` 的結果標到畫布，錯誤紅、警告黃：block、資源與框為外框加數量徽章，連線與埠改變顏色，游標移上去看完整訊息。畫布右上角的按鈕列出所有問題，點項目移到該位置並選取（Problems 面板點進來沒有行號，靠它定位）。經過 URI 的環，URI 那一段的連線在圖內是 plugin 實例的名稱，對不上檔案裡的寫法，不會標出
- **CPU 預算**（S5 定案）：`fw check --json` 輸出 `budget`（`cores`、`cores_declared`、`total`、每框的 `workers` 與 `threads`），前端不重算；框標題顯示執行緒數，工具列顯示 `總數 / cores`，超過標紅，沒寫 `cores` 時註明是本機核心數；圖解析不過（如型別不符）時沒有 `budget`，工具列不顯示
- **詳情面板**（S5 定案）：選取 block 時顯示每個處理函式的觸發埠、`USES`、`EMITS`、`CALLS`、資源，以及 `THREADS`、`reentrant`，資料來自 manifest
- **面板**（S4 定案）：開圖時跑 `fw manifest`，依 package 與種類分組。setup script 或 install 下的 `fw_manifest.json` 變更時重讀 manifest 並重跑 `fw check`；`fw manifest` 失敗時以橫幅說明，畫布照常。`fw_manifest.json` 以每秒比對時間戳記的方式發現（`install/share/*/` 與 `install/*/share/*/`，只看 setup script 所在資料夾），不用 VS Code 的遞迴檔案監看：它在 Linux 容器內不觸發（S6a 發現）；連續兩次相同才算建置結束。manifest 的輸入與輸出埠帶 `generic`（型別為該實例的 `T`），前端據此放行
  - 新 block 看放下的位置（S5）：放在框內進那個框；放在框外時，檔案沒有框就建立 `main`，已有框則詢問新框名稱，取消就不新增。名稱自動產生（`not_1`）；只寫種類鍵，必填項（如 `fw/Compare` 的 `op:`）不猜預設值，由 `fw check` 報告
  - 資源從面板新增，寫入所選框的 `resources:`。URI 不進面板：在埠上按右鍵「連接 URI…」，輸入後寫成連線（URI 節點靠連線存在）
- **埠**（S4 定案）：依 manifest 顯示全部的埠，游標移上去看型別。manifest 裡找不到的 block 只畫連線用到的埠並標示；manifest 沒有、但連線用到的埠照畫並標紅，連線不消失
- **拉線**（S4 定案）：兩端都是具體型別且不同時拒絕並提示兩邊的型別；任一端為泛型即放行。其他規則（如 fan-in）交給 `fw check`
- **刪除與改名**（S4 定案）：Delete 鍵刪除 block、資源或連線，雙擊名稱改名；`edges`、`taps` 與版面一併更新，刪 block 時也移除它的連線與 tap
- **檢查**：`fw check --json` 由 extension host 以子行程執行，從 stdin 讀尚未存檔的內容（路徑仍需給定，用於找專案根目錄），debounce 約 300 ms。agent 不 `dlopen` 使用者的 `.so`，block 崩潰只影響該子行程。前端只在拉線當下比對型別是否相同，其他規則不重寫，以 `fw check` 為準
- **診斷**：`LoadReport` 改為結構化的 `Diagnostic { severity, code, message, line, column, blocks, ports, edges, boxes, resources }`，原有文字訊息不變；`code` 只給編輯器要個別處理的規則（R1–R6、`type_mismatch`、`stream_depth`、`call_chain`、`file_writer` 等），其餘為空。環的規則（R1、R3、R6）列出環上的連線；埠層級的問題（R2、R5、`stream_depth`、`unconnected`）列出埠（`block.port`）及接到它的連線；`call_chain` 列出兩條呼叫連線，`file_writer` 列出兩個寫入端的連線（S5）。編輯器據此標示 block 與連線，並列入 VS Code 的 Problems 面板
- **檢查沒跑成時**（S3 定案）：`fw check` 崩潰、逾時（30 s）、找不到 `fw`、輸出格式版本不符、setup script 不存在或失敗，都在畫布頂端的橫幅說明原因，並清掉先前的診斷（舊結果可能已不成立）；畫布照常顯示。setup script 出現或變更、`fw.setupScript` 改變時自動重新檢查。文字不是合法 YAML 時畫布保留上一張可解析的圖並以橫幅提示，行號由 `fw check` 放進 Problems。關閉該圖的最後一個分頁時清除其診斷
- **畫布只讀圖檔的形狀，不做第二套解析**（S3 定案）：指到檔案裡沒有的 block 的連線不畫，由 `fw check` 報告。從 Problems 點進去會開在畫布（沒有行的概念），因此編輯器標題列提供「以文字開啟」（`fw.openAsText`）；問題標在 block 與連線上，並可從畫布的問題清單定位（S5）
- **測試**（S3 定案）：`fw/editor` 的 `npm test` 含型別檢查、不需 VS Code 的單元測試，以及在真實 VS Code 內的整合測試（`@vscode/test-electron`，首次下載約 1 GB 到 `.vscode-test/`，對真實 `fw check`）。頁面只在 extension 的測試模式才回應探測訊息，正式版不含此路徑的行為
- **子行程的環境**：`fw check`、`fw manifest`、`fw launch` 都需要專案的建置結果（`AMENT_PREFIX_PATH`），因此 extension host 以 VS Code 視窗的環境再 source `install/setup.bash` 取得環境，快取後於該檔變更時更新（`colcon build` 後不必重開視窗）。路徑為 VS Code 設定 `fw.setupScript`，預設相對工作區的 `install/setup.bash`；專案位於較大的 workspace 內時由使用者改設定。檔案不存在時提示先 build
- **啟停（整張圖）**（S6 定案）：工具列 Run / Stop。extension host 以上述環境執行 `fw launch <圖>`（自己的 session），輸出寫到專案的 `.fw/launch/<圖>-<路徑 hash>.log`（每次 Run 清空，資料夾內有 `.gitignore`），由 Pseudoterminal 跟著檔案顯示在終端面板：不用 pipe，因為圖要活過視窗重載，pipe 關閉會影響還在寫的行程。在終端按 Ctrl-C 等同 Stop，關閉終端只關畫面、圖繼續跑；文件有未存變更時先問「存檔並啟動 / 取消」，不自動存檔。一個 extension host 共用一條 agent 連線：agent 不在就在背景啟動，斷線重連，連不上時以橫幅說明、畫布照常
  - 狀態只看 agent（依 `graph` 比對這張圖）：未執行、啟動中、執行中、停止中；`fw launch` 在框出現前結束就回到未執行，輸出留在終端
  - 停止時對 `launch_pid` 送 SIGINT（由 `fw launch` 轉送給 `ros2 launch`，沿用既有的排空與升級流程），停止中按鈕停用、不重複送訊號。`fw launch` 以環境變數 `FW_LAUNCH_PID` 傳給容器，容器於 `hello` 回報，視窗重載後可據此接回並停止，輸出也從檔案接回（`.pid` 檔與回報的值相同才接，別處啟動的 `fw launch` 沒有輸出可看）；送訊號前以 `ps` 確認該 PID 仍是 `fw launch`，不是就拒絕並說明（框可能比啟動者活得久，號碼可能已被別的行程使用）；直接以 `ros2 launch` 啟動的圖沒有此值，編輯器只顯示狀態、不提供停止
  - 執行中圖的 sha256 與編輯中的文字不同時顯示黃色提示：執行中的不是這份，重啟才生效
  - 單框啟用 / 停用沿用 Lifecycle service（§4.11），編輯器不提供按鈕；改圖後重啟整張圖
- **即時統計**（S6 定案）：有開圖的分頁才訂閱。畫布只放少量資訊：框標題顯示 lifecycle 狀態，block 顯示健康狀態，有丟資料的連線變色、游標移上去看速率與丟棄數；詳細數字放詳情面板（含 sync 埠的未配對數 `unpaired`；跳過是常態，所以不讓連線變色）。速率由前端以前後兩次的差值計算。不做歷史曲線與 log 檢視器
  - **實作規則**（S6b）：時間取 extension host 收到的時刻（頁面被擋住時計時不準）；只有一筆、換了 PID 或計數倒退（重新 configure）時速率未知，顯示 `–`。agent 斷線時數字全部收掉，不留舊值
  - 連線的數字取接收埠（`PortStats`，跨框也是）；變色的條件是自行程啟動累計 `dropped` + `discarded` + 跨框的 `lost` 大於 0，不是「此刻正在丟」：丟過一次就留著，游標移上去看目前速率與各項數字。`coalesced` 不算丟棄（§4.8）。`lost` 是整個訂閱的數字，同框多個輸入接同一輸出時各自都顯示。連到 URI 的線對到該框的 plugin 實例（`uri` 或 `uri@box`），有寫 `uri:port` 就看該埠，沒寫就加總實例的所有埠（統計分不出寫入埠與 serve 埠）；資源連線沒有佇列，沒有數字
- **tap 開關**（S6 定案）：在詳情面板的每個輸出上，只切換執行中的狀態、不改圖檔（要保留就寫進 `taps:`）；資源 tap 的 `period` 以輸入框詢問，不猜預設值。編輯器事先拿不到不可 tap 的原因，因此按下被拒後顯示原因，並停用該開關到下次啟動
  - **實作規則**（S6b）：每個輸出有 `record`、`publish` 兩個開關，只在框為 active / inactive 時顯示。被拒只停用按下的那一個（`record` 可能只是框沒有 `tap_record`，`publish` 仍可用），「下次啟動」指該框換了 PID。開關先顯示要求的值，等統計一致才改看統計；agent 沒回覆成功就回到原值。選取資源時詳情面板顯示其統計與開關；`period` 統計裡沒有，因此同一行程內記住輸入過的值，開第二個開關不再問，由圖檔 `taps:` 開啟的則要問
- **崩潰紀錄**（S6 定案）：agent 寫入 `agent_dir()/crashes.jsonl`（上限 50 筆，因為框崩潰後若沒有連線，agent 60 秒就結束，只存記憶體會遺失），訂閱回覆附上。工具列顯示這張圖的筆數與清單（框、pid、時間）。agent 只看得到斷線，沒有結束碼或原因，要看終端輸出
  - **實作規則**（S6c）：每筆 `{box, pid, graph, time}`，`time` 為 agent 看到斷線的時刻（epoch 秒）。agent 自己因超過上限而斷開的框不算崩潰（`box_down.crashed` 為 false，日誌另外說明，框可能還在跑、會再連回來）；其他沒有 `bye` 就斷線的都算，包含被 `kill -9` 或停止升級流程殺掉的框。連上 agent 之前就崩潰的框（`AgentLink` 建立之前）不會留下紀錄。上限 50 筆是全部的圖合計，最舊的先丟。讀檔時略過讀不懂的行並重寫檔案，寫不進去只記日誌，不影響 agent。檔案在 `agent_dir()`，通常重開機就消失（`XDG_RUNTIME_DIR` 或 `/tmp`）。工具列只在有紀錄時顯示 `N crashes`，清單新的在前。清單內的 Clear 清除這張圖的紀錄（`clear_crashes {graph}`，不確認、不影響其他圖），agent 改寫檔案並推送 `crashes_cleared {graph}`，開著同一張圖的其他視窗一起更新
- **未儲存的參數變更面板**（S6 定案）：在畫布工具列，依檔案與群組勾選，顯示舊值 → 新值與 `PERSIST(never)`、衝突等標記，批次 commit / discard，被拒的項目顯示原因。暫存是整個專案共用的，面板會列出其他圖的參數並註明。參數修改表單不在 M6（見 TODO），改值用 `fw params set`
  - **實作規則**（S6d）：一個群組是（檔案、片段、群組名稱），面板以 `commit` / `discard {root, units: [{file, scope, group}]}` 精確指定；原本的 `file` / `scope` / `group` 欄位以空字串表示「全部」，無法單獨指定預設群組，CLI 仍用它們、行為不變。`units` 為空時什麼都不選。同一次請求內，同一檔案的多個群組只改一次檔、在 `.fw/history/` 留一份備份
  - 暫存有變（`set`、提案、實際寫入或捨棄了內容的 commit / discard）時，agent 推送 `pending_changed {root}` 給訂閱者，`fw params` 在終端機的改動也會更新面板。編輯器收到後重新問 `diff`，最多每 250 ms 一次（演算法可能每幀提案）；另外在連上 agent、開啟分頁、打開面板、儲存 YAML 時也問一次。YAML 被編輯器以外的程式修改時 agent 不知道，衝突標記要到打開面板或 commit 被拒時才更新
  - 預設不勾選任何群組（commit 改檔，discard 改變執行中的值）；檔案列的勾選框一次切換該檔所有群組。Commit 只送 `PERSIST(never)` 以外的群組，只勾到這類群組時按鈕停用；Discard 都可送。commit / discard 都不再跳確認。被拒的群組保持勾選並顯示原因；寫回的附註（如清單改為單行、註解消失）顯示到面板關閉為止
  - 群組內有任一行衝突即標示整組（群組須一起存）；演算法提案（`applied: false`）標示於該行。「不屬於這張圖」的判斷：檔案不在這張圖的 `config://` URI 中，同時排在後面
  - 已知限制：commit 寫入的是當下暫存的最新值，每幀提案的演算法可能在畫面更新與按下按鈕之間又改了值；實際寫入的值以回覆與 `.fw/history/` 為準
- **替換 block**（S6 定案）：右鍵選單列出候選；目前有接線的埠新 block 都要有，且型別相同或為泛型，不相容的列出但不可選並附原因。只改種類那一行，名稱與其他設定不動，多出來的鍵由 `fw check` 報告
  - **實作規則**（S6e）：入口是 block 的右鍵選單「Replace block...」，清單用 VS Code 的 QuickPick（可搜尋），相容的排前面。QuickPick 沒有停用的列，因此不相容的列標上圖示與原因，按 Enter 不關閉、不做事。比對時，埠本身有具體型別就用它；泛型或 manifest 沒有這個 block 時，改用連線另一端的型別（可能有多個，都要相符）；另一端是 URI 時沒有資訊，只比埠名。呼叫埠與 serve 埠比「request -> response」，資源比資源型別；輸入側的候選含 serve 與資源埠，輸出側含呼叫埠。沒接線的埠（含 `taps:` 用到的輸出）不算，由 `fw check` 報告。種類可以跨（driver 換 algorithm），鍵名隨候選改變；還原用編輯器的 undo。M8 S6e 起樹檔也是候選、tree block 也能被換（§4.13 E2）
- **匯出**（S6 定案）：指令執行 `fw launch --no-run`，在圖旁產生 launch 檔，未存變更的處理同 Run；圖描述檔本身就是檔案，不另外匯出
  - **實作規則**（S6e）：指令 `fw: Export the launch file`，在命令面板與編輯器標題列的「…」選單。成功時以通知顯示路徑，失敗時在畫布上方的橫幅顯示原因（有多個錯誤時顯示第一個與其餘數量）。圖執行中也可匯出；`fw new` 的 `.gitignore` 忽略 `graphs/*.launch.py`，要納入版本控制須自行調整
- **block 骨架**（S6 定案）：範本放在 `fw` CLI 的子命令（與 `fw new` 同樣只有一份），既有檔案不覆蓋。入口為面板的「New block…」與 manifest 找不到的 block 的右鍵選單；右鍵時埠名取自連線、型別取自另一端，不知道的型別寫成無法編譯的 TODO，不猜
  - **實作規則**（S6e）：`fw scaffold <name> --kind algorithm|driver [--input 埠[=型別]]... [--output 埠[=型別]]... [--resource 埠[=型別]]... [--root 專案]`，檔案為 `algorithms/<name>/<name>.cpp` 或 `drivers/<name>/<name>.cpp`（`fw_add_blocks()` 自動收集，不改 CMake，重建後 manifest 輪詢會讓它出現在面板）。專案由目前資料夾往上找 `package.xml`
  - 能確定 C++ 名稱的型別只有內建 `fw/bool`、`fw/int32`、`fw/int64`、`fw/float32`、`fw/float64`、`fw/string` 與 `<pkg>/msg/<Name>`（一併 include，並以註解說明 CMake 與 `package.xml` 要補的項目，不改這兩個檔）；其他寫成 `TODO_<型別>`，沒有型別時為 `TODO_type`，`FW_REGISTER_TYPE` 的 C++ 名稱與標頭無從得知，不猜
  - 同樣不猜、寫成無法編譯的 TODO：兩個以上輸入各自的 `trigger` / `latest`（只有一個輸入時為 `trigger`）、資源的讀寫模式、沒有輸入時的 `PERIOD`。呼叫埠不產生 `CALLS` / `SERVES`，當成型別未知的一般埠，由使用者改寫
  - 拒絕且不寫檔：名稱不是 C++ 識別字、同一 block 的埠同名（框架本來就禁止）、driver 有 `params` 以外的輸入或有資源、檔案已存在。右鍵選單只在 manifest 找不到該 block 時出現；`ros` 與 `transport` 沒有自己的原始檔，按下時說明。面板的「New block…」問種類與名稱，以 `in` / `out` 兩個 TODO 型別的埠示範寫法（driver 只有 `out`），名稱已在 manifest 就拒絕（block 名稱全域唯一）；成功後在旁邊開啟檔案
- **端對端測試**（S6 定案）：macOS 建置沒有 ROS 與 `fw_container`，VS Code 整合測試以真的 `fw_agent` 配假的框與假的 `fw launch`；另有 `docker/Dockerfile.editor`（`fw-dev` 加 Node、xvfb 與 VS Code 需要的函式庫）與 `docker/test_editor.sh`，跑少量真實端對端測試（真的 `fw launch`、統計、tap、`kill -9` 留下崩潰紀錄、Stop），`--all` 另跑有替身的那套
- **開發環境**：`fw new` 產生 `.devcontainer/`：薄 Dockerfile（`FROM` 基底映像）與 `devcontainer.json`，`runArgs` 預設 `--network=host --ipc=host --cap-add SYS_NICE --ulimit rtprio=99`，裝置由使用者自行加入。基底映像每個 fw 版本一份（ROS 2 + fw，arm64 / amd64）。本機沒有 fw 時，extension 以 `docker run <基底映像> fw new` 建立專案（`--user` 為本機使用者），範本只有一份
  - devcontainer 是預設而非必要：Remote-SSH 連到原生安裝的機器同樣可用，找不到 `fw` 時明確報錯。macOS 的 Docker 在 VM 內，host network 碰不到實體感測器，只用於開發與重播；接硬體時 Remote-SSH 到機器人
  - 正式部署仍為 `ros2 launch`，不依賴 VS Code
  - **實作規則**（S7）：
    - 基底映像 `fw-humble:<版本>`（`docker/Dockerfile.base`）由 `ros:humble-ros-base` 裝上 `.deb` 而成，並放入 `/usr/local/share/fw/fw-editor.vsix`。`docker/build_base.sh [arm64|amd64]` 依序產生 `.deb`、`.vsix`、映像，只建一種架構（同一台機器上兩種架構共用同一個標籤，後建的蓋過先建的）；`docker/accept_base.sh` 為驗收。entrypoint 載入 ROS 與 fw，互動 shell 由 `/etc/bash.bashrc` 載入
    - 容器內的使用者為 `fw`（uid 1000，免密碼 sudo），`devcontainer.json` 以 `remoteUser` 指定，Linux 主機上 Dev Containers 會把 uid 調成與本機相同，專案檔案不會變成 root 的
    - `fw new` 把自身版本寫進 `.devcontainer/Dockerfile` 的 `FROM`。extension 版本與 `project(fw VERSION)` 相同（單元測試與 `build_base.sh` 都檢查），`fw.baseImage` 可覆寫映像名稱
    - extension 隨映像提供：`devcontainer.json` 的 `extensions` 指向映像內的 `.vsix`，不需要 marketplace。本機視窗要用「fw: New project」時則手動安裝同一個 `.vsix`
    - 「fw: New project」問資料夾與名稱：`PATH` 上有 `fw` 就用它，否則 `docker run --user <本機使用者> <映像> fw new`，兩者都沒有時明確報錯；成功後開啟該資料夾，是否 Reopen in Container 由使用者決定
    - 專案資料夾本身就是 colcon 的工作區（在其中 `colcon build`，`fw.setupScript` 預設的 `install/setup.bash` 即在此）。開啟容器時不自動建置
    - 專案的 `.gitignore` 排除 `.fw/`（這台機器的暫存參數、歷史與執行輸出）與 `graphs/__pycache__/`。`runArgs` 不含 `SYS_PTRACE`，要用 gdb 時自行加入（`fw/docs/reference/debugging.md`）
- **分發**：M6 為本地建置的基底映像與 `.vsix`。預計供內部團隊使用，registry 與 extension 上架方式待定（§8）

### 4.10 融合

#### A. 執行期融合（預設）

- `fw_container` 載入各 `.so`，從 registry 取得描述子，依圖描述檔中該行程框的子圖，在記憶體內直接串接
- 框內連線直接傳遞 `shared_ptr<const T>`；trigger、latest、sync、Gate 等語意由框架排程器實作
- 只有跨框連線建立 ROS 2 pub/sub（`link: shm` 的連線改為共享記憶體 ring，§4.3「同機快速連線」）
- 每個行程框為一個 LifecycleNode，框內 block 經描述子取得 configure / activate 等回呼
- 保留「改圖不需重新編譯」；每條邊的成本為一次間接呼叫

#### B. 編譯期融合（選用；未實作）

> 現況：M7 只做了量測（§6），結論是目前不值得做；`fw freeze` 列在 §8。以下是當初的設計方向。

- `fw freeze graph.yaml --box=<name>`：將行程框子圖產生為單一 `.cc`，以框架模板串成直接呼叫，讓編譯器 inline
- 適用 kHz 等級控制迴圈；代價為該框改圖需重新編譯
- 需演算法以原始碼或 header 提供才能 inline；僅有 `.so` 時效益接近 A

#### 可觀測性

框內連線不是 ROS topic，`ros2 topic echo` 看不到。框架提供 **tap**：可選擇將內部資料同步發佈至 ROS 2 或錄製至 mcap，只在開啟時序列化。
- **tap 的對象是輸出埠**（`block.port`）而不是連線：同一輸出接到多個輸入時資料相同，不重複錄製。driver、ROS 輸入的輸出也可 tap；跨框連線在來源框 tap；未接任何連線的輸出也可 tap
- **設定**：圖上的 `taps`（`{ output, record, publish }`）為初始狀態，不可 tap 時為載入錯誤；執行中以 `Container::set_tap(output, {record, publish})` 切換（M6 的控制通道使用它），不可 tap 時拒絕並回傳原因，與載入檢查同一套
- 可 tap 的輸出：型別具 `.msg` 形式（錄完整內容），或行程內型別宣告了檢視（錄檢視內容，§4.5）。`fw::Shared<T>` 是資源、不經輸出埠流動，以下方的資源 tap 觀測
- 不可 tap 時一律說明原因與改法：圖描述檔的 `taps` 於載入時報錯、控制通道的 tap 請求被拒並回傳原因、編輯器停用該輸出的 tap 開關並以相同訊息提示，例如 `output 'map.atlas' carries the in-process type 'slam/Atlas' (no .msg form); to tap it, declare a view: FW_REGISTER_TYPE(slam::Atlas, "slam/Atlas", VIEW(SomeMsg, &to_msg))`；另有「該 block 不含 ROS 編譯」「輸出不存在」「設了 `record` 但行程框沒有 `tap_record`」
- **名稱**：發佈的 topic 與錄製的 channel 皆為 `/fw/tap/<box>/<block>/<port>`（不用跨框的 `/fw/<box>/<block>/<port>`：同名掛兩種型別，DDS 會衝突），重播時名稱一致
- **執行緒與佇列**：worker 在送出輸出時（block 仍占用，順序即執行順序）只檢查旗標並把訊息指標放入行程框的 tap 佇列（**無鎖**有界佇列，configure 時配好 `tap_queue` 格：送出端以原子操作取得一格寫入，不等待任何執行緒，tap 執行緒被中斷或優先權較低都不會擋住 worker，即時行程框因此沒有優先權反轉；只有佇列真的滿了才丟棄並計數。送出端取得一格後被中斷時，tap 執行緒等它寫完才往下處理，延後的只是錄製）；每框一條 tap 執行緒做檢視轉換、序列化（錄製與發佈共用一份）、寫 mcap、publish。tap 不反壓資料流
    - 2026-11-17 補定（與對照實作比較 CPU 時發現）：tap 執行緒原本每 5 ms 醒來檢查佇列，補償送出端不取鎖的通知可能漏接，框裡沒有任何 tap 也一樣（每框約 0.3% 的單核）。改為以號誌喚醒：tap 執行緒要睡之前先設「睡眠中」旗標、再看一次佇列，送出端放入後看到旗標才 post（`sem_post` / `dispatch_semaphore_signal`，不取鎖、不阻塞，兩邊以 seq_cst 原子操作確保不漏接）。tap 執行緒只在有錄製時每 100 ms 醒來一次（`tap_tick`），其餘時間只由送出與停止喚醒。2026-11-17 再補：原本 `tap_tick` 在框存在期間一直每 100 ms 呼叫（沒有錄製也是），改為收到 tap 的訊息後才開始、`tap_tick` 回報錄製檔已沒有待寫的內容（chunk 已收尾、緩衝已寫出）就停，下一筆 tap 的訊息再開始
  - 佇列上限 `tap_queue`（行程框設定，預設 256 筆；存的是指標，但會占住影像等大物件），滿了丟棄並計入 `tap_dropped`、警示一次
  - tap 佇列中的項目屬於「未完成的工作」：計入閒置判定（§4.3），`lossless` driver 等錄完才送下一筆，job 模式等錄完才結束。tap 執行緒不依賴框內資料、每項必定結束（錄完或失敗計數後移除），不會讓 driver 永遠等待，也不在任何環上
  - deactivate：框內排空（只看靜止）完成後，在剩餘的 `stop_timeout` 內等 tap 佇列清空，等不完則丟棄並計數、警示，照常完成；tap 不會造成 `restart_required`。tap 丟棄的是觀測紀錄，不算已進框的資料（§5）
  - 文件說明：tap 佇列持有訊息參照，tap 開啟時取值參數的下游不再是唯一持有者，大型資料可能由移交改為複製（§4.2）；tap 統計標示此影響
- 檢視轉換只在 tap 開啟時執行，於 tap 的背景執行緒進行（框內資料不可變，交出不需複製），不延後排程；轉換拋出的例外計入 tap 統計並記錄，不影響資料流
- **mcap 錄製**：
  - 行程框設定 `tap_record: true` / `false`（M9 S1 起；M4 S6 的 `out://` URI 寫法為載入錯誤，訊息指出改法）：錄製檔固定為 `out/runs/<session>/<box>-<run>.mcap`（session、檔名規則見 §6 M9 R1、R2、S1-9、S1-10；放其他磁碟以 symlink）；寫到 `.partial`，關檔時改名；每次 configure 後第一筆錄製時建檔，建檔時寫入 metadata `fw_run` 與 attachment（圖檔、樹檔、manifest 片段，S1-11），cleanup 時關閉並寫入索引；沒有錄製就不建檔。session 不可用（`FW_SESSION` 的資料夾不存在）時報錯、不錄製，publish 照常。錄製本身維持 tap 執行緒的實作；plugin 路徑可用 `{session}`
  - zstd chunk 壓縮；行程異常結束時已寫入的 chunk 可用 `mcap recover` 救回
    - 2026-11-13 補定（長測發現：跑 30 秒後 SIGKILL，低流量的框救回 0 筆）：chunk 的收尾條件是「寫滿 768 KB」或「開啟超過 1 秒」先到者為準。流量大的框先寫滿，檔案與原本相同；流量小的框每秒收尾一次，異常結束最多丟最後約 1 秒。由 tap 執行緒約每 100 ms 檢查（`Container::Options::tap_tick` → `TapRecorder::flush_older`）；錄製檔改由自己的 sink 直接寫 `.partial` 的 fd（mcap 內建的檔案 sink 無法要求 flush）。只做到寫入核心（行程崩潰不丟），沒有 fsync（整機斷電仍可能丟）。1 秒目前是常數 `kRecordingChunkAge`，是否開放成圖檔的鍵待定
  - schema 為 `ros2msg`：由 ament index 讀 `share/<pkg>/msg/*.msg`，遞迴展開依賴型別（與 rosbag2 相同的 `MSG: pkg/Type` 格式）；找不到定義時照常錄製並警示一次（Foxglove 無法解碼）
  - `log_time` 為寫入當下的 ROS 時鐘、`publish_time` 為信封時間戳記（為負時寫 0 並計入 `stamp_invalid`），`sequence` 每個 channel 遞增；channel metadata 標示 `fw_tap=1`、`fw_box`、`fw_block`、`fw_port`、`fw_type`（埠型別），檢視另標 `fw_view=1`（重播時據此以 `publish_time` 為信封時間戳記，並拒絕把檢視當原型別重播，§4.7）；訊息內容（含 `header`）原樣錄製，不覆寫
  - 多個行程框各自一個檔案，重播時以 `file: [a.mcap, b.mcap]` 合併（§4.7）；執行中新開的 tap 在已開啟的檔案新增 channel
- **發佈至 ROS 2**：原型別（或檢視型別）、內容原樣，QoS reliable / volatile / depth 10（`ros2 topic echo`、RViz 預設以 reliable 訂閱，best_effort 的 publisher 會不相容），於 tap 執行緒 publish，供觀察
- **統計**：每個 tap 的 `queued`、`recorded`、`published`、`dropped`、`failed`、`bytes`；行程框的 mcap 路徑與大小
- **資源 tap**（M4 S9 定案，T1–T8）：
  - **圖上的寫法**（T1）：`taps: [{ resource: atlas, period: 1s, record: true, publish: false }]`；`period` 必填（框架不猜），`output` 與 `resource` 只能擇一，`period` 只用於 `resource`。topic 與 channel 為 `/fw/tap/<box>/<資源>`（資源與 block 共用名稱空間，不會撞名），channel metadata 另標 `fw_resource`
  - **可 tap 的條件**（T2）：同輸出 tap，資源型別需有 `.msg` 形式或宣告 `VIEW`，否則載入錯誤並附宣告 `VIEW` 的寫法；`fw::File` 不可 tap
  - **取值**（T3）：在 tap 執行緒進行。`versioned` 固定最新發布版本，不擋任何人；`writer_pref` 經 FIFO 等待名單取讀鎖（與一般讀取者同樣排隊，計入資源的讀取與持有統計），COW 型別於鎖內 O(1) 複製後立即放鎖、在鎖外轉換，非 COW 型別在轉換與序列化期間持有讀鎖、會擋住寫入者（文件說明）；tap 持有讀鎖期間算未完成的工作（等它的 block 不會讓行程框被判定為靜止）
  - **時鐘**（T4）：依行程框的 ROS 時鐘（同 PERIOD，重播時跟著模擬時間），錯過的取樣直接跳過，時鐘倒退時重新起算；排程從 activate（或 `set_resource_tap`）當下起算，第一筆在一個 `period` 之後，還沒收到第一筆 `/clock` 時從收到後起算
  - **沒變就不取樣**（T5）：以資源的變更計數判斷，自上次取樣後沒有寫入（含生命週期回呼的寫入）即跳過，計入 `unchanged`
  - **時間戳記**（T6）：`publish_time` 為產生該版本的寫入的觸發時間戳記（同 `.version` 埠；生命週期回呼的寫入沒有觸發時間，為 0）；`log_time` 為寫入 tap 檔的當下
  - **結束時取樣**（T7）：資源結束（所有寫入者結束）時，若自上次取樣後有變更，補取一次，因此 job 模式錄到最終狀態；這一筆計入 tap 佇列（閒置判定）
  - **執行期開關**（T8）：`Container::set_tap` 也接受資源名稱與 `period`（`set_resource_tap(resource, record, publish, period)`）；只在 active 期間定期取樣；統計沿用 tap 統計，另加 `sampled`、`unchanged`

### 4.11 除錯控制介面與 fw_agent

控制分為兩種使用者，走不同通道：

| 使用者 | 操作 | 通道 |
|---|---|---|
| 工程師除錯（編輯器、CLI） | 執行統計、開關輸出的 tap、暫存參數 diff / commit、健康狀態 | unix socket（經 `fw_agent`；編輯器由 extension host 連線，§4.9） |
| 機器人上的其他程式 | 執行期啟用 / 停用行程框 | ROS 2 Lifecycle 標準 service（行程框本身即 LifecycleNode，不另做自訂 service） |

- 執行期由程式修改參數時，走 filesystem plugin 的「參數提案」輸入埠（§4.8），同樣進入暫存層
- 其他程式要對圖內演算法下指令（結束建圖、全域定位等），經 `ros_service_in` 呼叫圖內 `SERVES` 的 block（§4.3、§4.7），屬資料流的一部分，不是控制介面
- **`fw_agent`**：每台機器一個常駐程式；以 unix socket 與本機各 `fw_container`、CLI、編輯器溝通；負責參數 YAML、`.fw/pending/`、`.fw/history/`（為唯一寫入者；圖描述檔由 VS Code 或手動編輯，資料檔由容器內的 plugin 寫入，見 §4.8）、崩潰紀錄，以及在編輯器與容器之間轉發統計與 tap 開關；不開啟行程（啟停見 §4.9，重啟見 §5）。目前只支援單機
- **agent 的輸出不阻塞**（M6 定案）：agent 只有一條執行緒，每個客戶端有獨立的發送緩衝；未送出的資料超過 1 MiB 時略過統計（下一秒有新的），超過 16 MiB 即斷線，慢的客戶端不影響其他連線。等待容器回覆 `checked` 也不阻塞迴圈
  - 2026-11-16 補定（程式碼審視 B4）：二進位 frame 的長度欄位要檢查。長度小於 12（frame 的固定欄位）或內容超過 16 MiB（`kStreamBudget`，框端每個 channel 的預算，不會有更大的 frame）時，`take_message` 把訊息標為 `broken`，`fw_agent` 關閉該連線；viewer 的 `FrameParser.push` 同樣以 16 MiB 為上限，超過時回傳 `false`，`AgentStream` 關閉 socket 後照一般斷線處理。在此之前，一個壞的長度會讓接收端一直等資料並無限累積緩衝
  - 2026-11-16 補定（程式碼審視，最先修正的幾項）：框端 `AgentLink` 的連線執行緒把一則訊息的整個處理包在 `try` 內（yaml-cpp 與 `std::sto*` 只能丟例外），格式不對的訊息只記到 stderr 並略過；先前例外會穿出執行緒，讓整個行程框結束。`propose()` 送出期間持有連線的 `shared_ptr`，重連不會讓它寫到已關閉的 fd。editor 的 `AgentClient.close()` 會讓還在等回覆的請求以錯誤結束，不再懸著
- **統計推送**（M6 定案）：容器只在有編輯器訂閱時才每秒推送；`hello` 帶 pid、圖檔路徑、圖的 sha256、`FW_LAUNCH_PID`，agent 重啟後依容器重新連線的 `hello` 重建狀態。tap 開關轉給 `set_tap` / `set_resource_tap`，被拒時原樣傳回原因
  - **協定**（M6 S2 定案）：編輯器送 `subscribe`（回覆帶目前的框：`box`、`pid`、`graph`、`sha256`、`launch_pid`）/ `unsubscribe`、`tap {pid, output | resource, record, publish, period_s}`；框以 pid 指定（不同專案的框可能同名）。訂閱者另收到推送 `stats {box, pid, state, stats}`、`box_up {info}`、`box_down {box, pid, crashed, crash}`（`crash` 只在崩潰時附上，內容同崩潰紀錄）、`crashes_cleared {graph}`、`pending_changed {root}`（S6d）；訂閱回覆另帶 `crashes`（最舊的在前）；推送有 `op`、回覆沒有，回覆仍依請求順序。`stats` 含 `BoxStats` 全部欄位（健康狀態在內，時間以 ns 為單位、欄位名加 `_ns`），`state` 為 lifecycle 狀態；agent 不解析、原樣轉發。訂閱不分專案，由 extension 依 `graph` 篩選
- **`fw_agent` 的啟動與存活**（M4 S3 定案）：
  - 不放進 launch 檔：每台機器只有一個，若是某個 launch 的子行程，該 launch 停止時會連帶停掉其他專案正在用的 agent
  - **誰需要誰確保**：每個 `fw_container` 在 configure 時確保 agent 在跑（不存在就在背景啟動，保持連線）；`fw params`、編輯器亦同。崩潰記錄（S8）必須事先在場，因此不能只在有請求時才啟動。agent 掛掉時容器偵測到斷線即重新啟動並重連；單一實例以鎖檔保證；socket 為 `$XDG_RUNTIME_DIR/fw/agent.sock`，只有本人可讀寫
  - 容器不依賴 agent 也能執行（重新啟動只讀 YAML），agent 只負責線上修改、存檔與崩潰記錄（重啟由 `fw_container` 外層執行，§5）
  - **結束條件**：沒有任何連線、而且手上沒有待辦（進行中的檔案寫入），兩者同時成立持續 60 秒才結束；倒數中有人連線或出現新待辦即取消，條件再次成立時重新計時。結束時先關閉監聽 socket、釋放鎖檔再退出，此時來連線的一方連不上，自行啟動新的 agent
    - 2026-11-13 補定（review P10）：判定到期後、真的離開前，再以不等待的 `poll` 看一次監聽 socket；有連線在等（在最後一次 `poll` 之後連進來、還在 backlog 裡）就接下來並取消離開，否則關閉 socket 時它會被丟掉，客戶端看到的是「連上了，卻讀到 EOF」，也不會去啟動新的 agent。這只把空窗從最多 1 秒縮到幾微秒，所以一次性的客戶端還要自己補一次：`fw` 的 agent 請求（`fw params`、`fw data`）在讀到第一個回覆前連線被關掉時，重新連線（必要時啟動新的 agent）再送一次，只重試一次；連線還開著但沒有回覆（逾時）不重試。框的 `AgentLink` 本來就會重連。editor、viewer 沒有改（它們長時間連著，打開時剛好撞上的機率很低）
  - **崩潰的判斷不靠時間**：正常結束前容器先告知 agent，沒告知就斷線即崩潰（作業系統在行程結束時關閉其 socket），agent 立即處理；卡住而未崩潰屬 watchdog（§8）
  - 協定：unix socket 上一行一個 JSON 訊息（解析用 yaml-cpp）。容器連上後回報持有的 URI（路徑、片段、參數型別），agent 把暫存層的變動推給持有該 URI 的容器；多個客戶端時後寫覆蓋，每次變動推給所有連線中的客戶端
  - 每個框只疊上它連線期間被 set 的暫存（框連上時回報已套用的值，agent 依此記錄、重啟後亦可重建）：後來才啟動的框不因別人 commit / discard 而套用它啟動時沒有的暫存，與「啟動只讀 YAML」一致
  - agent 啟動後先關閉繼承來的所有檔案描述子（3 以上）：它由忙碌行程（如 `fw_container`）的執行緒啟動且長期存在，繼承到的 pipe / socket 會讓另一端一直等不到結束
  - **與 `ros2 launch` 的分工**（M4 S8 定案）：行程的重啟不由 agent 執行，而由 `fw_container` 外層（§5「行程框監看」）執行：外層是 launch 的子行程，內層崩潰時 launch 看到的行程不變，Ctrl-C / SIGTERM 照常經外層轉送。agent 只觀察：內層斷線且未道別即記錄為崩潰（供 `fw status` / 編輯器查詢）；外層與重啟不依賴 agent
- **權限**（M6 定案）：沒有網路連接埠，只有本人可讀寫的 unix socket；不需要 token。遠端經 VS Code Remote
- **圖一致性**：容器回報執行中的圖描述檔 hash，與編輯器開啟的版本不同時提示
- **不支援執行中改圖**：新增、移除 block 或改連線需重啟該行程框；參數可熱更新
- **不影響即時性**：控制請求在容器內獨立的低優先執行緒處理；統計在有編輯器訂閱時每秒推送一次
- **多客戶端**：同時修改同一參數時後寫覆蓋，並通知其他已連線的客戶端

### 4.12 transport

> 現況：只有 ROS 2 的對外送出（M2 完成）。gRPC / WebSocket adapter 與自訂 IDL 產生器未實作，列在 §8。

- 每個外部協定一個 adapter（ROS 2 msg、gRPC/protobuf、WebSocket/JSON），方向為對外送出；接收既有 ROS topic 見 §4.7 的 ROS 輸入模板
- ROS 2 對外送出：`FW_REGISTER_ROS_OUTPUT(name, INPUTS(("odom", Odometry, trigger)))`（埠照一般輸入埠寫出 `trigger`），topic、`stamp`、QoS 逐埠在圖上設定（同 ROS 輸入；durability 可設 transient_local，如 `/map`）。送出路徑同跨框：在遞送該訊息的執行緒上序列化並 publish（上游處理函式返回後的 worker，或跨框 / ROS 接收的執行緒），本身沒有佇列，埠上設定佇列或 `MAX_WAIT` 為載入錯誤
- `stamp: envelope`（§4.3「時間戳記」）不修改共享的不可變資料，依型別：
  - TypeAdapter 型別（`fw::Image`）：本來就要轉成 ROS 型別，直接寫在轉出的物件上，無額外成本
  - `header` 位置固定的 `.msg`（`header` 之前的最上層欄位皆為固定大小，由 rosidl introspection 判斷；`header` 是第一個欄位時必然成立，`sensor_msgs` / `geometry_msgs` / `nav_msgs` 皆是）：第一次送出時以該訊息的複本分別寫入兩個不同的特殊 stamp 並序列化，比對兩者找出 stamp 所在的 8 bytes 與 byte 順序（不假設 RMW 的編碼方式），之後每筆序列化後直接覆寫這 8 bytes。兩份結果長度不同、或差異不是正好一段連續的 8 bytes 時判定探測失敗
  - 其他（含探測失敗）：每筆複製一份、寫入 stamp 後再序列化
  - 信封時間戳記為負或超出 `int32` 秒數時該筆計入 failed
- 前期以 `.msg` 為來源；後期以 IDL 自動產生欄位一致的對外轉換程式（§4.5）
- 僅語意不同的映射（座標系、單位換算）需手寫
- 在圖上為最外圈的特殊 block
- **TF 輸出**：`FW_REGISTER_TF_OUTPUT(name, INPUTS(("odom", TransformStamped, trigger), ...))`，固定埠，Nav2 等以 TF 取得位姿的下游直接使用
  - 型別為 `geometry_msgs/TransformStamped`（本身帶 parent / child frame，可跨框），也接受 `tf2_msgs/TFMessage`
  - static 標在**埠**上（圖上逐埠 `static`）而不是連線上：每個輸入埠只有一條上游，兩者等價，連線因此不必帶只有 `tf_out` 用到的屬性
  - TransformStamped 預設 `stamp: envelope`；TFMessage 沒有頂層 header，只能 `message`
  - `/tf_static`：保留每個 child frame 最新的 static transform，每次重送完整集合（transient_local、depth 1，同 tf2_ros 的 StaticTransformBroadcaster），否則晚加入的訂閱者只收到最後一筆
  - `/tf`：reliable、depth 100（tf2 預設）；同一框內所有 `tf_out` 共用一個 `/tf` publisher

### 4.13 behavior block（行為樹子系統）

> 狀態：設計定案（2026-11-10），實作規則定案（2026-11-10，見「實作規則」），M8 已結案（2026-11-11）。節點語意以 BehaviorTree.CPP v4 為準，已對照 4.11.0 原始碼確認（M8 S0，見「節點語意（對照 BT.CPP 4.11.0）」）

內建的 `fw/Gate`、`Switch`（§4.6）不適合把狀態機拉到 block 層。behavior block 是一種特殊 block：對外和一般 block 一樣有輸入輸出、可放進大圖；內部用行為樹把**專為行為樹註冊的 algorithm**（以下稱 BT algorithm）串成子系統。原則是盡量符合 BT.CPP 的語意，只在它與資料驅動模型衝突的地方另訂規則。

**為什麼不直接嵌入 BehaviorTree.CPP 的執行器**（2026-11-16 補記；理由原本散在本節各處）：(1) fw 的 leaf 永遠不會被並行呼叫，而 BT.CPP 的 `Timeout` 等節點會在計時器執行緒上直接 halt 子節點；(2) tick 由資料（trigger、sync、wake）與框架計時器驅動，要與框的排程器、EOS、生命週期用同一套規則，BT.CPP 的 tick 迴圈與 `wake_up` 自成一套；(3) leaf 是 fw 的 block：有型別的埠（載入時檢查）、資源鎖與 `versioned` 資源、統計與 tap，blackboard 的值是 `Msg<T>`（零複製、帶時間戳記），BT.CPP 的 blackboard 與埠模型對不上。所以執行器自己實作（`fw/src/bt_exec.*`），語意逐節點對照 BT.CPP 4.11 的原始碼，並以 XML 匯入匯出和它互通。

#### 兩種 algorithm 在編譯期分開

| 原版 | fw 寫法 | 處理函式被呼叫的時機 | 可回傳 |
|---|---|---|---|
| `SyncActionNode` | `FW_REGISTER_BT_ACTION(fn, ...)` / `FW_REGISTER_BT_ACTION_CLASS(Cls, ..., ON_TICK(&Cls::fn))` | 每次被 tick | SUCCESS、FAILURE |
| `StatefulActionNode` | `FW_REGISTER_BT_ACTION_CLASS(Cls, ..., ON_START(&fn), ON_RUNNING(&fn), ON_HALTED(&fn))` | 從 IDLE 被 tick 時呼叫 start；RUNNING 中被 tick 時呼叫 running；被 halt 時呼叫 halted | SUCCESS、FAILURE、RUNNING（halted 回傳 `void`） |
| `ConditionNode` | `FW_REGISTER_BT_CONDITION(fn, ...)` / `FW_REGISTER_BT_CONDITION_CLASS(Cls, ..., ON_TICK(&Cls::fn))` | 每次被 tick | SUCCESS、FAILURE |

- 處理函式回傳 `fw::bt::Status`，不綁成員 enum。IDLE 與 SKIPPED 由框架設定，節點不能回傳；回傳不允許的狀態（如 Condition 回傳 RUNNING）視為 FAILURE 並計入錯誤統計
- **輸入一律 `latest`**，寫成 `trigger` / `sync` 為編譯期錯誤。`USES`、`EMITS`、`RESOURCES`、參數埠、`fw::Context&` 照一般 algorithm 的寫法；`ON_HALTED` 可 `USES` 與 `EMITS`（如依 goal id 送出取消）；halt 時一定呼叫，不論輸入有沒有值，所以它 `USES` 的輸入必須宣告為 `fw::Optional`（或 `fw::InOut`），寫成 `const T&` 為編譯期錯誤
- BT algorithm 只能放進樹，一般 algorithm 只能放在大圖，兩者混用為載入錯誤；manifest 註明種類，palette 依此分開
- **in-out 埠** `fw::InOut<T>`（對應 BT.CPP 的 `BidirectionalPort`，只限 BT algorithm）：讀改寫同一個 blackboard 鍵，直接在原處修改。該值仍被別人持有時（`Msg` 參考計數大於 1，例如已送出或被 tap），框架先複製一份再交給處理函式
- 首版只做上面三種。`ThreadedAction` 先不做：長時間的計算放在大圖的資料流 block，樹用 StatefulAction 當 client（start 送出請求、running 檢查結果輸入是否到了、halted 送出取消），比照 Nav2 的 action client。BT action 宣告 `CALLS` 也先不做

```cpp
class MoveTo {
 public:
  fw::bt::Status start(const Pose& goal, const Pose& pose, Cmd& cmd);
  fw::bt::Status running(const Pose& goal, const Pose& pose, fw::Optional<Cmd>& cmd);
  void halted(Cmd& cmd);  // send a stop command
};
FW_REGISTER_BT_ACTION_CLASS(MoveTo,
  INPUTS((goal, Pose, latest), (pose, Pose, latest)),
  OUTPUTS((cmd, Cmd)),
  ON_START(&MoveTo::start, USES(goal, pose), EMITS(cmd)),
  ON_RUNNING(&MoveTo::running, USES(goal, pose), EMITS(cmd)),
  ON_HALTED(&MoveTo::halted, EMITS(cmd)));
```

#### 沒有值的輸入

- 宣告為 `fw::Optional` 的輸入由節點自己處理（同 BT.CPP 的 `getInput()` 回傳 `Expected`）
- 宣告為 `const T&` 等於宣告「這個輸入一定要有」：tick 時該鍵沒有值，框架不呼叫處理函式、直接判 FAILURE，計入 `missing_input` 統計
- `fw::Optional` 輸出沒設值：不寫入該鍵、不送出，不影響回傳的狀態

#### 節點種類

| 類別 | 首版內建 |
|---|---|
| Control | `Sequence`、`AsyncSequence`、`SequenceWithMemory`、`ReactiveSequence`、`Fallback`、`AsyncFallback`、`ReactiveFallback`、`Parallel`、`ParallelAll`、`IfThenElse`、`WhileDoElse`、`Switch2`～`Switch6` |
| Decorator | `Inverter`、`ForceSuccess`、`ForceFailure`、`Repeat`、`RetryUntilSuccessful`、`KeepRunningUntilFailure`、`Timeout`、`Delay`、`RunOnce`、`SkipUnlessUpdated`、`WaitValueUpdate`、`SubTree` |
| Leaf | BT algorithm；內建 `AlwaysSuccess`、`AlwaysFailure`、`Sleep`、`SetBlackboard` |

- 不做：`Script`、`ScriptCondition`、`Precondition`（BT.CPP 的 `if` 是 script；改用 Condition leaf 加 `IfThenElse` / `Sequence`）、節點上的 pre / post condition（`_skipIf`、`_onSuccess` 等），因為它們是一套小語言，要另訂語法與型別檢查
- **節點語意（對照 BT.CPP 4.11.0，M8 S0）**：
  - SKIPPED 由 `SkipUnlessUpdated`、`RunOnce`（`then_skip`）產生。Sequence / Fallback 跳過它、全部 SKIPPED 時回傳 SKIPPED；Reactive 系列 halt 該子節點；Parallel 計入；Inverter / Force* / Repeat / Retry 原樣傳上。root 回傳 SKIPPED 不算完成，不送 `status`
  - `SwitchN` 有 N+1 個子節點，最後一個是 default；`variable` 沒有值時走 default。每次 tick 重讀 `variable`，前一次 RUNNING 的分支與這次不同時先 halt
  - `SequenceWithMemory`：子節點 FAILURE 時不重設索引，下次 tick 從失敗的子節點重跑；被 halt 時也不重設
  - `AsyncSequence` / `AsyncFallback`：同 Sequence / Fallback，但每個子節點同步完成後即回傳 RUNNING 並請求框架 tick
  - `Parallel`：`success_count` 預設 -1（全部）、`failure_count` 預設 1，負值為 N+t+1；已完成的子節點在 Parallel 結束前不再 tick。`ParallelAll`：`max_failures` 預設 1
  - `Timeout`：計時在子節點第一次 tick 之前開始；到期時排一次框架 tick，在該 tick 內 halt 子節點並回傳 FAILURE（BT.CPP 在計時器執行緒上直接 halt；fw 讓 leaf 永不被並行呼叫）。`duration: 0` 為不設逾時
  - `Delay`：第一次 tick 回傳 RUNNING 且不 tick 子節點，到期後的 tick 才 tick 子節點
  - `SkipUnlessUpdated` / `WaitValueUpdate`（`entry`）：比較鍵的寫入序號（每次寫入加一，值相同也加）；鍵沒有值視為沒更新；子節點 RUNNING 期間不檢查，直接 tick 子節點
  - `RunOnce` 與 `SkipUnlessUpdated` 記住的狀態不因 halt 重設，只在 activate 時重設
  - `SetBlackboard`：`value`（常值，或 `{key}` 複製另一個鍵，須同型別）、`output_key`（鍵名）；常值載入時轉成鍵的型別
  - ReactiveSequence / Fallback 有多個子節點 RUNNING 不擋（BT.CPP 預設亦不擋）
  - StatefulAction 被 tick 時若狀態已是 SUCCESS / FAILURE（父節點尚未重設），原樣回傳不呼叫處理函式
  - **參數名稱**：時間參數以 fw 為準，帶單位：`Timeout`、`Sleep` 用 `duration`，`Delay` 用 `delay`；XML 匯入匯出時與 `msec` / `delay_msec` 換算。其餘沿用 BT.CPP：`num_cycles`、`num_attempts`、`success_count`、`failure_count`、`max_failures`、`then_skip`、`entry`、`variable`、`case_1`…`case_N`、`value`、`output_key`
- halt 照原版（子節點由前到後、遞迴；StatefulAction 只在 RUNNING 時呼叫 halted）：父節點不再需要 RUNNING 中的子節點時（reactive 節點的條件改變、`Timeout` 到期、`Parallel` 已有結果、整棵樹停止）遞迴 halt。被 halt 的 StatefulAction 不再呼叫 running，改呼叫一次 halted，然後回到 IDLE
- **型別化的鍵與 enum**：`Switch` 的 case 與 `SetBlackboard` 的值是常值，載入時轉成鍵的型別。enum 以 `FW_ENUM(slam::TrackState, NOT_INITIALIZED, OK, RECENTLY_LOST, LOST)` 提供名稱對照表，case 寫的名稱不存在為載入錯誤

#### 對外埠與 tick

對外埠在樹檔的 `inputs:` / `outputs:` 宣告。**對外埠的名稱就是 blackboard 的鍵名**，不另外做對應。

| 對外輸入 | 到達時 |
|---|---|
| `latest` | 只更新鍵，不 tick |
| `trigger` | 更新鍵，然後 tick 一次；每筆一次 tick、依到達順序，不合併 |
| `sync` 組 | 配對成功時一次更新整組的鍵，然後 tick 一次；未配對的資料照 §4.3 的規則略過 |
| `wake` | 更新鍵，然後 tick 一次（同 trigger，`queue:` 必填）；但在 R1 / R6 / EOS 中視同 latest：不構成環、樹的結束不等它。用於回饋（action client 的結果、server 的回應） |

- **tick 的來源**：trigger 埠、sync 組、wake 埠、選用的 `tick: { period: t }`（只用在本來就以時間為主的樹，如定期監控），以及框架計時器（`Delay`、`Sleep`、`Timeout` 到期時補一次 tick，對應 BT.CPP 的 `emitWakeUpSignal`）。完全沒有 tick 來源是載入錯誤
- **沒有 `tickWhileRunning` 式的輪詢**：fw 是資料驅動，判斷「完成了沒」需要的資料應該接成 trigger，資料一來就 tick，running 自然被呼叫。root 停在 RUNNING、又沒有資料進來，和一般 block 等不到資料是同一回事，要逾時就照 BT 的做法套 `Timeout`。統計顯示 root 已 RUNNING 多久
- 高頻 trigger（如 100 Hz 的 `pose`）會讓樹以同樣的頻率 tick，閒置時也一樣。任務式的樹要在樹裡自己擋住重跑（例如 root 下放 `SkipUnlessUpdated(goal)`），框架不替你判斷
- **tick 一次只跑一個**：所有來源進同一個佇列依序執行，每次都從 root 開始。behavior block 對排程器而言是不可重入的 block，一次 tick 是一個工作；阻塞偵測以整個 tick 計時
- **trigger / wake 埠的佇列必須明寫**（`queue:`，同 plugin 寫入埠的規則，§4.8），沒寫是載入錯誤。溢出時每次 activate 警示一次並轉 degraded，附丟棄次數與提示：「tick 處理不及；只需要最新值時改用 latest 埠加 `tick: period`」。這條規則只用在 behavior block
- **對外輸出**：leaf 寫入一個對應對外輸出的鍵時，在該 leaf 返回後立刻送出（同一般處理函式的 `EMITS`）
- **時間戳記**（§4.3）：leaf 的輸出繼承觸發這次 tick 的那筆資料的時間戳記；sync 用第一個宣告的 sync 埠；`period` 與計時器觸發的 tick 用當下的 ROS 時鐘
- **條件判斷用資料的時間，不用時鐘**：例如「遺失超過 5 秒」比較的是這一幀的 `Msg<T>::stamp()` 與記在鍵裡的時間。這樣重播與 `lossless` 下的行為才和現場一致
- **root 完成之後**：照原版，root 回傳 SUCCESS 或 FAILURE 後整棵樹回到 IDLE，下次 tick 從頭開始，不另設 stop / hold 模式。內建對外輸出 `status`（`fw_msgs/msg/BtStatus`：結果與 tick 序號）只在 root 完成時送出一筆，RUNNING 不送；可以不接

#### blackboard

- 每個 behavior block 實例一份 blackboard。鍵只存最新值（`Msg<T>`，不複製），沒有佇列
- **型別**：共用同一個鍵的 leaf 埠、對外埠必須同型別，載入時檢查（BT.CPP v4 建樹時也做同樣的檢查）
- **內部鍵**：跨 tick 保留的狀態（如 `track_state`、`last_frame`）在樹檔的 `blackboard:` 段宣告型別與初值，例如 `track_state: { type: slam/TrackState, init: NOT_INITIALIZED }`。沒宣告的鍵由第一個寫入它的埠推出型別，初值是「沒有值」
- **remap 與常值**：埠的值寫成 `"{key}"` 是接到鍵，其他寫法是常值（同原版），沿用 `init:` 的 YAML 轉換，載入時檢查型別，轉換失敗為載入錯誤
- 宣告為 `const T&` 的輸入沒接鍵、沒填常值、也沒有 `INIT`：每次 tick 都一定 FAILURE，載入錯誤
- 多個 leaf 寫入同一個鍵是允許的，後寫的覆蓋先寫的

#### 共享資源

樹檔在 `resources:` 宣告 behavior block 的資源埠（名稱與型別），大圖上照一般資源接線（§4.4）。leaf 的 `RESOURCES` 依名稱接到這些資源埠，讀或寫由 leaf 的宣告決定。

| 策略 | 一個 tick 內 |
|---|---|
| `versioned` | **tick 開始時固定一個版本**：框架持有已發布版本的 `shared_ptr`，tick 結束才放開，tick 內所有讀它的 leaf 看到同一版。不複製任何資料，與單一處理函式現在的作法相同（§4.4「`versioned` 實作規則」），只是持有的時間從一次呼叫拉長到一次 tick；期間被新版本取代的 tile 由參考計數留到 tick 結束，計入 `retained` |
| `versioned` 的寫入 | leaf 照一般寫入者取得最新版本的 COW 副本，返回時發布。**同一個 tick 讀得到自己的寫入**：發布後，這個 tick 固定的版本改成剛發布的那版，後面的 leaf 看得到修改（也會看到其他寫入者在這之前發布的內容） |
| `writer_pref` | 排程器在分派 tick 時，依樹內所有 leaf 對該資源的存取（有任何寫入即為寫）一次取鎖，tick 結束才放。tick 中途不能等鎖（等鎖不占 worker 的規則，§4.4），所以不是逐 leaf 取鎖；代價是整個 tick 擋住寫入者，文件建議改用 `versioned` |

#### 檔案與在大圖上的寫法

- 樹檔放在 `graphs/trees/<name>.tree.yaml`，大圖上以 `tree:` 引入，和 `algorithm:` 一樣是一個 block：`nav: { tree: trees/nav.tree.yaml }`。同一個樹檔用兩次就是兩個實例，各有自己的 blackboard
- 樹內所有 leaf 都在 behavior block 所在的行程框執行
- 樹檔格式同圖檔：YAML、頂層 `version: 1`、不認得的鍵為載入錯誤並標出行列號，版面另存 `.layout.json`
- 每個節點有實例名稱，樹內唯一（預設 `MoveTo`、`MoveTo_2`，可改名），統計與 tap 依此命名，匯入匯出時對應 XML 的 `name` 屬性
- `SubTree` 引用另一個樹檔，埠來自該樹檔的對外介面；樹檔之間的引用有循環為載入錯誤

```yaml
version: 1
inputs:
  goal: { type: geometry_msgs/PoseStamped, mode: trigger, queue: { depth: 4, policy: drop_oldest } }
  pose: { type: geometry_msgs/PoseStamped, mode: trigger, queue: { depth: 1, policy: drop_oldest } }
outputs:
  cmd:  { type: geometry_msgs/Twist }
blackboard:
  attempts: { type: fw/int32, init: 0 }
tick: { period: 100ms }          # optional
root:
  Sequence:
    name: main                   # optional instance name
    children:
      - SkipUnlessUpdated: { entry: goal, child: { MoveTo: { goal: "{goal}", pose: "{pose}", cmd: "{cmd}" } } }
```

- 節點寫成 `{ 節點種類: { ... } }`。Control 的子節點放 `children:`（list），Decorator 的子節點放 `child:`；leaf 的埠與節點參數放在同一層。保留字只有 `name`、`child`、`children`，BT algorithm 的埠名用到它們為編譯期錯誤（M8 定案，附錄 B）

**與 BT.CPP XML 互通（盡量做到，不強求）**：

| 項目 | 匯入（XML → fw） | 匯出（fw → XML） |
|---|---|---|
| 樹的結構、Control / Decorator 及其參數（如 `num_attempts`、`msec`） | 一對一 | 一對一 |
| leaf 的 ID 與埠的 remap（`goal="{goal}"`） | ID 對到同名的 BT algorithm，埠名照用 | algorithm 名稱即 ID |
| 常值（`distance="1.5"`） | 載入時依埠的型別轉換 | 原樣輸出 |
| `SubTree` 及其 remap | 每個 `<BehaviorTree>` 存成一個樹檔 | 一個樹檔一個 `<BehaviorTree>` |
| 找不到同名 algorithm 的 leaf | 保留成佔位節點並標示錯誤，可用 `fw scaffold` 產生骨架 | — |
| `Script`、pre / post condition | 不支援，匯入時列出 | — |
| 對外埠、`tick`、`queue`、`blackboard:` 的型別 | 需要使用者補上 | 丟棄，並列出沒有匯出的資訊 |

#### 編輯器

- 大圖上是一般 block 的外觀；雙擊打開 `graphs/trees/xxx.tree.yaml`，在新的 editor 分頁編輯，操作與大圖一致（palette 拖入、右鍵選單、undo）
- **兩個分頁，同一份樹**：

  | | 控制分頁 | 資料分頁 |
  |---|---|---|
  | 顯示 | 父子結構，自動排版（由上往下；子節點順序即畫面順序，只能拖動插入或調換，不能自由擺放） | leaf、blackboard 鍵、對外埠之間的資料流 |
  | 編輯 | 新增或刪除節點、調換順序、Control / Decorator 的參數 | 埠的 remap（接線）、新增或改名鍵、常值 |
  | 執行中 | 每個節點的狀態（SUCCESS / FAILURE / RUNNING / IDLE，類似 Groot） | 每個鍵的目前值與更新次數、leaf 的統計（沿用大圖的連線數字） |

- 兩個分頁的選取與刪除同步，undo 共用一條歷史
- **節點只在控制分頁新增**（leaf 一定要有父節點）；palette 只出現在控制分頁，只列 BT algorithm 與內建節點
- **資料分頁裡鍵是節點**：接線是「寫入的埠 → 鍵 → 讀取的埠」，不是埠對埠，因為多個 leaf 可以寫同一個鍵，而且鍵本身會被 decorator 參考（如 `SkipUnlessUpdated(entry: goal)`）。對外埠是特殊標示的鍵。從埠拖到空白處會建立以該埠命名的鍵並接上；拖到既有的鍵上即接線，接上時檢查型別；沒接線的輸入埠在屬性面板填常值。版面照大圖的排版規則，存在 `.layout.json`
- `SubTree` 在資料分頁裡像一個 leaf；在控制分頁雙擊它就打開那個樹檔

#### 可觀測性與生命週期

- 每個 leaf 有一般 block 的統計與 tap，名稱為 `<behavior block>/<節點實例名稱>`；blackboard 的鍵可以 tap，寫法同資源 tap（§4.10）
- 行為樹特有的統計：每個節點的狀態與各狀態次數、`missing_input`、不允許的回傳狀態次數、root 目前 RUNNING 多久、trigger 佇列的丟棄次數
- **執行中的顯示**（M8 定案 2026-11-10，S4 / S6 實作）：
  - **同一份快照**（G1）：節點狀態、鍵的值與寫入次數放進該框的 `BoxStats`，與大圖統計同一筆推送（每秒一次）；大圖、樹分頁、子樹分頁永遠顯示同一刻
  - **分頁綁定實例**（G2）：從大圖雙擊 `nav` 開啟綁定實例 `nav`；從樹裡雙擊 SubTree 開啟綁定 `nav/approach`（分頁標題顯示實例路徑）；從檔案總管直接開啟則沒有執行資料，可從下拉選單選實例
  - **取樣看不到快速變化**（G3）：每個節點另推送「最後一次的結果」與「最後一次被 tick 的序號」；本輪 tick 跑到的節點以實色顯示、沒跑到的淡色（類似 Groot 的上一次 tick 路徑）
  - **逐 tick 紀錄**（G4，S4）：執行器在節點狀態改變時記下（節點索引、新狀態），tick 結束時若 tap 開著送出一筆 `fw_msgs/msg/BtTrace`（tick 序號、時間戳記、變化清單），沒開 tap 只多一次判斷；大圖 `taps:` 加 `{ trace: <behavior block>, record, publish }`，沿用 tap 佇列、mcap 錄製與發布；每次 activate 另送一筆 `fw_msgs/msg/BtTreeInfo`（索引 → 實例路徑、種類、樹檔 sha256）。編輯器的回放（時間軸）見 §6 M9
- **activate**：整棵樹為 IDLE；blackboard 清空後套用 `inputs:` 與 `blackboard:` 的 `init`（leaf 的 `INIT` 是該埠的後備值，不寫進鍵，S3 定案）
- **deactivate**：對整棵樹 halt（RUNNING 中的節點收到 `ON_HALTED`），然後清空 blackboard。這和一般 block 在 deactivate 時保留 latest 值（§5）不同，重新 activate 等於重新初始化

#### 實作規則（M8 定案 2026-11-10）

- **執行模型**：一個 behavior block 在 container 中是一個 `BlockRt`（`BlockKind::behavior`），樹的執行器在它裡面；leaf 不是 `BlockRt`。排程器只看到一個不可重入的 block，R1 / R6、EOS、lifecycle 沿用 block 層的機制；leaf 的統計與 tap 掛在該 block 底下
- **R1**：一次 tick 可能跑到任何 leaf，所以保守地視為「每個 trigger / sync 輸入 → 每個輸出」都有邊（同一個處理函式）。回饋要接 `wake`
- **leaf 的描述子**：沿用 `BlockDescriptor` 與 `build_block`，新增 `bt_kind`（action / stateful / condition）；`ON_TICK` / `ON_START` / `ON_RUNNING` / `ON_HALTED` 是新的 `HandlerKind`。`USES` / `EMITS` 的編譯期檢查、`Optional`、參數埠照舊，輸入非 latest 為編譯期錯誤。manifest 加 `bt_kind`，ABI 版本加一
- **leaf 的參數埠**（`PARAMS(T)`）是一個 latest 輸入，在樹檔 remap 到鍵；該鍵宣告為樹的對外輸入，由大圖的 `config://` 接入。沒接時照 R2 取 DEFAULT
- **`THREADS`**：behavior block 的需求取所有 leaf 的最大值（leaf 依序執行）
- **`writer_pref` 資源**（樹裡有 leaf 用到的話）：分派 tick 時一次取鎖，tick 結束才放（見上方「共享資源」）；文件建議改用 `versioned`
- **EOS**：所有 trigger 埠、sync 組都結束，且沒有 `tick: period` 時才結束；wake 與 latest 不等。順序是：跑完佇列中剩下的 tick → halt 整棵樹（RUNNING 的節點收到 `ON_HALTED`，其 `EMITS` 仍送出）→ 所有輸出送 EOS。未到期的 `Delay` / `Timeout` / `Sleep` 直接取消，不再補 tick，所以 EOS 時進行中的等待會被截斷；收尾放 `ON_DEACTIVATE` 或大圖的 `ON_EOS`。有 `period` 的樹永不結束（既有的「`ON_EOS` 永遠不會被呼叫」警示適用）
- **R6 等待圖**：結束節點等待 trigger / sync 輸入的上游；halted 的 `EMITS` 與 `status` 視同 `ON_EOS` 的輸出加入等待圖。只有 wake / latest 輸入的樹，比照「沒有需等待的處理函式的 block」，等同框的觸發源頭與跨框 trigger 輸入
- **不會返回的 tick**：`Repeat`、`RetryUntilSuccessful`、`SequenceWithMemory`、`AsyncSequence` / `AsyncFallback` 在子節點同步完成後回傳 RUNNING 並請求框架 tick，同 BT.CPP（其 Tree 一定設 wake_up）；`KeepRunningUntilFailure` 在 BT.CPP 靠 `tickWhileRunning` 輪詢、不發 wake，fw 沒有輪詢，所以它在子節點 SUCCESS 時也請求框架 tick（唯一與 BT.CPP 不同處）。因此 `-1`（無限次）也不會占住 worker，可被 halt 與 EOS 打斷
- **框架 tick 的合併**：第 k 次 tick 期間提出的請求（計時器到期、上述節點）由第 k+1 次 tick 滿足，不論其來源；下一個執行的是資料 tick 就不再另補。同 BT.CPP 的 wake flag
- **例外**：leaf 丟出例外時該 leaf 判 FAILURE，計入 exceptions 統計，健康照一般 block 轉 degraded。`on_error` 作用在整個 behavior block：`restart` 比照 algorithm 的重啟：halt（輸出照送）→ deactivate → cleanup → 新的 leaf 實例 → configure → activate（S4 定案）；`stop_box` 照舊
- **計時器**（`Delay`、`Sleep`、`Timeout`）用 ROS 時鐘，同 PERIOD，支援 sim time；時鐘往回跳時，所有計時器以當下時間重新起算
- **SubTree 的 blackboard**：子樹的對外 `inputs` / `outputs` 是它的介面，在父樹 remap 到父樹的鍵，載入時解析為**別名**（同一份儲存，不複製、不需同步）；父樹的鍵若是根樹的對外輸出，寫入的 leaf 返回後即送出。子樹的內部鍵每個實例一份。不做 `_autoremap`
  - 子樹的 `inputs` 在子樹內唯讀，leaf 寫入（含 `InOut`）為載入錯誤；`outputs` 可讀可寫
  - 同一個樹檔可當根樹也可當 SubTree；當 SubTree 時 `mode`、`queue`、`tick` 不起作用（tick 來自父樹），有寫則忽略並由 `fw check` 給 info 提示
- **`status` 輸出**：`fw_msgs/msg/BtStatus`：`uint8 result`（值同 `fw::bt::Status`：SUCCESS=2、FAILURE=3，.msg 內寫常數，S4 定案）、`uint64 tick_seq`、`uint64 root_ticks`（這一輪從 IDLE 到完成共 tick 幾次）
- **BT.CPP XML 互通**放在 C++ CLI：`fw bt import <xml> <dir>`、`fw bt export <tree.yaml>`，編輯器呼叫它；XML 以 tinyxml2 解析（Humble 的 `tinyxml2_vendor`，macOS 用 brew）

#### 註冊（M8 S1 定案 2026-11-10）

- **巨集**：`FW_REGISTER_BT_ACTION(fn, ...)`（函式即 `ON_TICK`）；`FW_REGISTER_BT_ACTION_CLASS(Cls, ...)` 只寫 `ON_TICK`，或 `ON_START` + `ON_RUNNING` + `ON_HALTED` 三者齊全（缺一為編譯期錯誤；StatefulAction 只有 class 形式）；`FW_REGISTER_BT_CONDITION(fn, ...)` / `FW_REGISTER_BT_CONDITION_CLASS(Cls, ..., ON_TICK(...))`
- **可用子句**：`INPUTS`（只限 latest 與 `inout`）、`OUTPUTS`、`RESOURCES`、`OPTIONS(THREADS(n))`、`ON_CONFIGURE` / `ON_ACTIVATE` / `ON_DEACTIVATE` / `ON_CLEANUP`。`ON`、`ON_SYNC`、`ON_PERIOD`、`PERIOD`、`ON_EOS`、`CALLS`、`SERVES`、`SYNC_TIMEOUT`、`FW_REENTRANT`、`MAX_WAIT`、`RESTART_PROCESS`、`SYNC_*` 為編譯期錯誤
- **Condition 不能有輸出、不能寫資源**（`OUTPUTS` 或 `write` 資源埠為編譯期錯誤）；要寫入就註冊成 Action
- **描述子**：`kind` 仍為 `algorithm`，另有 `bt_kind`（none / action / stateful / condition）；`HandlerKind` 新增 `bt_tick`、`bt_start`、`bt_running`、`bt_halted`；thunk 把回傳的狀態寫入 `Invocation::status`。回傳型別編譯期檢查（`fw::bt::Status`；halted 為 `void`）。ABI 8
- **輸入與輸出**：`const T&` 必須有值、`fw::Optional<T>` 可沒有值、`Msg<T>` 可讀時間戳記，`INIT` 照舊。輸出 `T&` 在處理函式返回時寫入鍵，不論回傳的狀態（同 BT.CPP 的 `setOutput`）；失敗時不寫就宣告 `fw::Optional<T>&`；丟出例外時一律不寫
- **`fw::InOut<T>`**：在 `INPUTS` 以 `(name, T, inout)` 宣告（只限 BT algorithm，一般 algorithm 為編譯期錯誤）；參數 `fw::InOut<T>&`，介面 `has_value()`、`*`、`->`、`emplace(...)`、`reset()`。鍵沒有值時照樣呼叫。返回時 `has_value()` 即寫回鍵（寫入序號加一），`reset()` 過則清掉鍵的值。列在 `USES` 即表示讀寫，不另列 `EMITS`。T 須可複製（編譯期檢查）
- **樹的對外輸入鍵在整棵樹內唯讀**（含根樹，B10a 的延伸）：leaf 寫入或以 `InOut` 接到它為載入錯誤
- **`FW_ENUM(T, "pkg/Name", 名稱...)`**：只用於全域範圍、只接受 `enum class`；同時註冊型別 ID 與名稱對照表；為框架內部型別，不能跨框
- **常值轉換依型別 ID 查表**（埠的常值、`blackboard: init`、`SetBlackboard: value`、`Switch` case 共用）：內建 `fw/bool`、`int32`、`int64`、`float32`、`float64`、`string` 與 `FW_ENUM` 型別（寫名稱）可作常值，也可作 `Switch` 的 `variable`；`FW_PARAMS` 型別可作常值（YAML map，沿用現有 decoder），不可作 `variable`；其他型別寫常值為載入錯誤（「這個型別沒有常值形式，請接到鍵」）。manifest 列出 enum 名稱
- **保留字埠名**：`name`、`child`、`children` 為編譯期錯誤
- **leaf 實例**：樹中每個 leaf 節點一個物件。leaf 的 lifecycle 函式隨 behavior block 的 lifecycle 依樹的前序呼叫；任一 leaf 的 configure 丟例外即 behavior block configure 失敗
- **manifest** 加 `bt_kind`、四種 handler、enum 表；大圖 palette 不列 BT algorithm（S6）；`fw scaffold` 產生 BT leaf 骨架移到 S5
- **實作時補定（S1，2026-11-10）**：
  - `ON_HALTED` 可 `USES`，一定呼叫；其輸入須為 `fw::Optional` / `fw::InOut`（編譯期檢查）
  - `fw::InOut` 在鍵是唯一持有者時原地修改：處理函式改到一半丟出例外，已做的修改留在鍵上（不寫回、寫入序號不變，但值已變）。要「例外時完全不變」的處理函式應先改本地副本、最後才寫入 `*io`。值仍被別人持有時拿到的是副本，例外時鍵不變
  - Condition 不能有 `inout` 埠（寫回鍵即輸出，同 D3）；lifecycle 回呼不能 `USES` inout 埠（寫回鍵只在 tick 內）
  - BT algorithm 的埠寫 `QUEUE`、`MAX_WAIT`、`COALESCE`、`STREAM` 為註冊錯誤（載入時回報）：鍵只存最新值，這些選項沒有作用
  - `INIT` 仍只限 latest 埠，`inout` 埠的初值寫在樹檔的 `blackboard:`
  - `FW_ENUM` 最多 24 個名稱，名稱與值都不可重複；另一個 .so 以相同內容註冊同一型別時沿用第一份，內容不同為註冊錯誤

#### 樹檔解析與載入時檢查（M8 S2 定案 2026-11-10）

- **兩階段**（同圖檔）：解析（`src/tree_file.cpp`：`parse_tree_file` / `parse_tree_text`）只看 YAML，檢查語法、不認得的鍵、內建節點參數、子節點數，不需 registry；載入時檢查（`src/tree_check.cpp`，由 `resolve` 呼叫）查 leaf 描述子：埠型別、常值、鍵、資源、循環。解析無誤才做載入時檢查
- **大圖上的表示**：`GraphSpec::Block` 的 `kind = "tree"`，帶 `std::shared_ptr<const TreeSpec>`（已展開 SubTree）；程式碼建圖用 `g.add_tree(name, TreeSpec)`
- **behavior block 的描述子**：載入時依樹檔的對外介面合成（`BlockKind::behavior`，新值加在最後，ABI 不變），存在 `Model::owned`，大圖既有的檢查（型別、fan-in、R1、R6、QoS、tap）照用：每個 trigger 埠一個處理函式、sync 組一個 `ON_SYNC`，皆 `EMITS` 全部輸出；wake 在描述子上視為 latest；另有內建輸出 `status`
- **S2 範圍**：`fw check`、`validate()` 完整檢查有樹的圖；`Container` configure behavior block 時報錯（S4 才執行），`fw launch` 照產生。`load_graph_libraries` 另納入樹（含 SubTree）中 leaf 的型別
- **路徑**：大圖 `tree:` 與 `SubTree` 的 `tree:` 都相對於 `graphs/`，須以 `.tree.yaml` 結尾，不可含 `..` 或以 `/` 開頭；`trees/` 是慣例不強制
- **SubTree 寫法**：`SubTree: { tree: trees/approach.tree.yaml, name: approach, goal: "{target}", speed: 0.5 }`，`tree`、`name` 以外的鍵是子樹的對外埠：`"{key}"` 為別名，輸入可填常值。沒寫的埠是該 SubTree 實例的私有鍵（輸入有 `init` 用 `init`，否則沒有值；輸出照寫但父樹看不到），不報錯
- **內建節點參數只收常值**（`num_cycles`、`num_attempts`、`duration`、`delay`、`success_count`、`failure_count`、`max_failures`、`then_skip`；時間帶單位）；指名鍵的參數除外：`Switch.variable`、`SkipUnlessUpdated` / `WaitValueUpdate` 的 `entry`（直接寫鍵名，不加大括號，同 BT.CPP；鍵須存在，型別不限）、`SetBlackboard` 的 `value`（可 `{key}`）與 `output_key`。BT.CPP 可 remap 這些參數，首版不做
- **子節點數**（解析時）：Decorator 恰 1；Control 至少 1；`IfThenElse` / `WhileDoElse` 2 或 3；`SwitchN` 恰 N+1 且 `case_1`…`case_N` 都要寫；leaf 不能有 `child` / `children`；`Parallel` 的 `success_count` / `failure_count` 換算後超出子節點數為錯誤（BT.CPP 在執行期才發現）
- **節點實例名稱**：樹檔內唯一；沒寫的依前序自動編號（`MoveTo`、`MoveTo_2`），手寫的先保留；限英數字與底線、字母開頭。SubTree 內的節點為 `<SubTree 實例>/<節點>`（如 `nav/approach/MoveTo`）
- **sync 組**：頂層 `sync: { slop: 20ms }` 或 `sync: { exact: true }`，有 sync 埠時必填；只能一組。不支援 `SYNC_TIMEOUT`（它是處理函式，樹檔沒有程式碼可呼叫）；逾時要處理就在大圖上游用一般 block。日後可加 `sync.timeout` 與內建鍵 `sync_timed_out`，不影響既有樹檔
- **`inputs` 的 `init`** 只限 latest；wake 不給初值（wake 帶資料，是事件：結果沒到就是沒有值）
- **名稱**：對外埠、鍵、資源名稱限英數字與底線。`status` 為保留字：對外輸出、對外輸入、`blackboard:` 宣告、remap 產生的鍵、`SetBlackboard.output_key`、資源都不能叫 `status`；規則在共用的載入時檢查，`fw check`、`fw_container`、編輯器（建立或改名鍵時即時擋）、`fw bt import` 都擋。leaf 自己的埠叫 `status` 不受限（remap 一定明寫）
- **`"{key}"`**：整個字串恰為 `{名稱}` 才是鍵，其餘為常值；`"{}"` 或名稱不合法為錯誤
- **型別名稱**：`type:` 寫型別 ID（manifest 顯示的字串），找不到為錯誤並附 did you mean
- **鍵的型別**：來自對外埠、`blackboard:` 宣告，或第一個寫入它的 leaf 埠（前序）；其他使用它的埠須同型別，不一致時列出兩邊的節點與埠。`SetBlackboard.output_key` 的型別須能由此確定（常值決定不了型別）；`value: "{key}"` 兩鍵須同型別
- **沒人寫也沒宣告的鍵**：接在 `const T&`、`Msg<T>` 輸入上為錯誤（每次 tick 一定 FAILURE），接在 `fw::Optional`（含 `fw::Optional<Msg<T>>`）輸入上為警示；都附 did you mean
- **leaf 埠沒寫**：`const T&` / `Msg<T>` 輸入有 `INIT` 用 `INIT`，否則錯誤；`fw::Optional` 輸入一律沒有值；輸出丟棄；`inout` 為錯誤；`PARAMS` 埠照 R2 取 DEFAULT（有欄位沒有 DEFAULT 為錯誤）
- **常值**：輸出與 `inout` 埠寫常值為錯誤；`PARAMS` 埠可填常值（YAML map）或接鍵；以 `decode_literal` 轉換，錯誤附行列號（標在該值上）
- **對外輸入唯讀**：leaf 寫入（含 `inout`、`SetBlackboard.output_key`）對外輸入鍵為錯誤，子樹內亦同
- **`Switch.variable`**：鍵型別須可作 variable；case 依該型別轉換，名稱不符附 did you mean
- **資源**：leaf 的資源埠預設接同名的樹檔資源，可寫 `atlas: "{map}"` 改接；型別須一致；子樹的 `resources:` 在 SubTree 節點上同樣 remap
- **tick 來源**：根樹沒有 trigger / sync / wake 也沒有 `tick.period` 為錯誤；trigger / wake 埠沒寫 `queue` 為錯誤
- **SubTree**：循環以 DFS 檢查，訊息列出整條鏈（`a.tree.yaml → b.tree.yaml → a.tree.yaml`），標在造成循環的 SubTree 節點；同一樹檔只解析一次（共用 `TreeSpec`），內部鍵每實例一份；當 SubTree 用的樹檔寫了 `mode` / `queue` / `tick` / `sync` 給 `Severity::info`（`fw check` 印 `note:`，`--json` 的 severity 為 `"info"`）
- **位置**：`Diagnostic` 加 `file`（空為大圖，樹檔為相對於 `graphs/` 的路徑），`--json` 加 `"file"`（`fw_check` 版本不變）；`Where` 加 `tree`、`nodes`（節點實例名稱）、`keys`；每個樹檔一張 positions 表（`node:`、`key:`、`input:` / `output:` / `resource:`），常值錯誤標在值上。子樹內的錯誤另在父樹的 SubTree 節點上附一則 info（「在 trees/x 中」），父樹的分頁才看得到
- **測試**：`tests/test_bt_tree.cpp`（每類解析錯誤、附錄 C 行為樹各項、SubTree 別名與循環），`fw check --json` 的 `file` 與行列號另以腳本檢查
- **實作時補定（S2，2026-11-10）**：
  - `inputs` 的 `mode` 可省略，預設 `latest`（不 tick，最保守）；否則每個當 SubTree 用的樹檔都得寫 `mode`，D3 的提示就永遠出現
  - `queue` 只用在 trigger / wake；sync 埠用一般 block 的預設（10），寫了 `queue` 為錯誤。大圖上 tree block 寫 `queue:` 為錯誤（佇列寫在樹檔）
  - E2 的提示改為每處一則：子樹有錯時，父樹的 SubTree 節點附一則 info；樹檔有錯時，大圖的 block 附一則 info（「錯誤在該檔案中」），不逐則複製
  - 位置直接記在 `TreeSpec` 的各結構上（節點、埠的值、宣告各有行列號），沒有另建 positions 表；診斷的 `where` 帶 `blocks`（用到該樹的 block）、`tree`、`nodes`（含 SubTree 前綴，如 `inc/scale`）、`keys`
  - 同一個樹檔被多個 block 或多個 SubTree 用到時只檢查一次、同一則訊息只報一次
  - 時間參數可寫不帶單位的 `0`（`Timeout: { duration: 0 }`，「不設逾時」），其他值須帶單位
  - 型別名稱查表的來源：內建常值型別、`FW_ENUM`、所有已註冊 block 的埠與資源埠的型別（registry 沒有獨立的型別表）；資源型別須出現在某個資源埠
  - 合成的描述子：名稱 `tree:<path>`；wake 為 latest、沒有佇列（S4 依樹檔處理）；內建輸出 `status` 型別 ID 為 `fw_msgs/msg/BtStatus`，`.msg` 與 codec 在 S4 補上，S2 時跨框接 `status` 會被當成行程內型別
  - 樹檔的錯誤使 `fw check` 失敗；`fw_container` configure 到 behavior block 時報錯（S4 前不執行）
  - 編輯器：`fw check --json` 帶 `file` 的診斷放到該樹檔（Problems 面板）；大圖畫布顯示 tree block 的埠要讀樹檔，留到 S6（S6e 已完成，見 E2）

#### 樹的執行器（M8 S3 定案 2026-11-10）

S3 只做執行器本身（不接 container），以假的 host 測試；S4 由 behavior block 的 `BlockRt` 實作 host。

- **編譯後的樹**（H1）：載入時檢查同時產生 `internal::TreePlan`，掛在 `GraphSpec::Block::plan`（與 behavior 描述子並列），執行器只讀它、不再解析。節點依前序攤平成陣列（索引即 `BtTrace` 的節點索引），每個節點記種類、參數、子節點索引；leaf 每個埠記接到的 slot 或已解碼的值（常值、未接的 `PARAMS` 埠的 DEFAULT）。SubTree 保留為只往下傳的節點（halt、統計、實例路徑的落點）
- **介面**（H2）：`src/bt_exec.{hpp,cpp}`（fw_core 內部）的 `TreeExec`：`configure()`、`activate()`、`set_input(input, AnyMsg)`、`tick(stamp)`、`halt(stamp)`、`deactivate()`、`cleanup()`、`next_deadline()`、`wants_tick()`、`clock_reset(now)`。container 端由 `TreeHost` 提供：`now()`（ROS 時鐘）、`emit(output, AnyMsg)`、`status(result, tick_seq, root_ticks)`、`resource(index, write)`、`context()`、`tracing()`
- **執行緒**（H3）：執行器不加鎖；host 保證一次一個 tick，`set_input` 不與 tick 同時呼叫
- **blackboard**（J1）：`vector<{AnyMsg 值, uint64 寫入序號}>`，以 slot 為索引，別名已在載入時解析成同一索引；每次寫入（含清除、對外輸入的 `set_input`）序號加一，值相同也加
- **leaf 的 `INIT` 是該埠的後備值**（J2）：鍵沒有值時這個 leaf 拿到自己的 `INIT`，鍵仍是空的；兩個 leaf 對同一鍵的 `INIT` 不衝突。activate 只套用 `blackboard:`、`inputs:` 的 `init`（含 SubTree 沒接的輸入的 `init` 與 SubTree 節點上的常值）
- **呼叫 leaf**（J3）：必要輸入（handler 的 `USES` 中非 `Optional`）沒有值 → 不呼叫、判 FAILURE、`missing_input` 加一；返回後依序寫入輸出、`InOut` 寫回，寫到根樹對外輸出的鍵立刻 `host.emit`。輸出的時間戳記為該 tick 的 stamp。丟出例外 → FAILURE、exceptions 加一、什麼都不寫；回傳不允許的狀態 → FAILURE、`bad_status` 加一
- **`InOut` 的複製**（J4）：是否複製由 S1 的 thunk 依 `use_count` 判斷；執行器傳給 leaf 的是鍵內 `AnyMsg` 的位址本身，不經暫存。同一個 leaf 把同一鍵同時接到 `InOut` 與另一個埠時，執行器在呼叫期間多持有一份參考，強制複製（否則原地修改會讓另一個參數在函式中途改變）
- **資源**（J5）：S3 只做 leaf 資源埠 → 樹的資源的對應，呼叫時向 `host.resource()` 取指標；每 tick 固定版本、COW 發布、`writer_pref` 取鎖在 S4
- **節點語意**（K1）照「節點語意（對照 BT.CPP 4.11.0）」與原始碼；control 結束時重設子節點（`resetChildren`），Decorator 回傳非 RUNNING 時重設已完成的子節點（BT.CPP `DecoratorNode::executeTick` 的保護）
- **halt**（K2）：由前到後、遞迴；StatefulAction 只在 RUNNING 時呼叫 `ON_HALTED`，其 `EMITS` 照常寫鍵並送出；時間戳記：tick 內的 halt 用該 tick 的 stamp，deactivate / EOS 的 halt 用 `host.now()`；`ON_HALTED` 丟例外計入統計，其餘節點照常 halt
- **root 回傳 SKIPPED**（K3）：不送 `status`，這一輪結束（`root_ticks` 歸零），下次 tick 照常
- **Switch**（K4）：case 載入時已解碼成鍵的型別，以 `literal_equal` 精確比較（float 亦精確相等，文件建議用整數或 enum）
- **記憶的狀態**（K5）：`RunOnce`、`SkipUnlessUpdated` / `WaitValueUpdate` 記住的序號只在 activate 重設；`SequenceWithMemory` 被 halt 不重設索引
- **計時器**（L1）：每個節點最多一個到期時間，執行器提供 `next_deadline()`（最早者），host 只排一個計時器；tick 內以 `now >= deadline` 判斷到期（`now` 每 tick 取一次）
- **時鐘往回跳**（L2）：`clock_reset(now)` 讓進行中的計時器以 `now` 重新起算整段時間
- **框架 tick 合併**（L3）：`TickQueue<T>`：資料 tick 先進先出，另有一個框架 tick 旗標；取出任何 tick 都清旗標（第 k 次期間的請求由第 k+1 次滿足，下一個是資料 tick 就不另補）。host 在 tick 後依 `wants_tick()`、計時器到期時呼叫 `request_framework()`；框架 tick 的 stamp 用 `host.now()`
- **EOS / deactivate**（L4）：清除所有到期時間；EOS 的完整順序在 S4
- **統計**（M1）：每個節點各狀態次數、最後結果、最後被 tick 的序號（G3）、`missing_input`、`bad_status`、exceptions；root 進入 RUNNING 的時間。relaxed atomic（同 `stats.hpp`），放進 `BoxStats` 在 S4
- **BtTrace**（M2）：`host.tracing()` 為真時記下（節點索引、新狀態）的變化，`take_trace()` 取走；組成訊息在 S4
- **leaf 的 lifecycle**（M3）：每個 leaf 節點一個實例，configure / activate / deactivate / cleanup 依前序；configure 丟例外即失敗（訊息附節點實例路徑）
- **測試**（M4）：`tests/test_bt_exec.cpp`，測試用 BT algorithm 加假的 host，每種內建節點一組情境，預期值依 BT.CPP 4.11 原始碼手寫
- **實作時補定（S3，2026-11-10）**：
  - `init` 算一次寫入（activate 後序號為 1）：`SkipUnlessUpdated` / `WaitValueUpdate` 的 `entry` 有 `init` 時，activate 後第一次 tick 會跑子節點
  - `KeepRunningUntilFailure` 的子節點回傳 SKIPPED 時照 BT.CPP 回傳 RUNNING，但不請求框架 tick（等下一次資料 tick）
  - `Timeout` 到期時子節點不是 RUNNING（只可能是上次 SKIPPED）：到期作廢、不判逾時，同 BT.CPP 計時器只 halt RUNNING 的子節點
  - `SetBlackboard` 以 `{key}` 複製而來源鍵沒有值：FAILURE、`missing_input` 加一（BT.CPP 丟例外）；複製保留來源值的時間戳記，常值用該 tick 的 stamp
  - tick 序號（`status.tick_seq`、BtTrace）在 activate 時歸零
  - leaf 的 `ON_ACTIVATE` 丟例外同 `ON_CONFIGURE`，`activate()` 丟出附節點路徑的例外（S4 照一般 block 的 activate 失敗處理）；`ON_DEACTIVATE` / `ON_CLEANUP` 的例外計入 exceptions、交給 `host.leaf_error`，其餘 leaf 照常呼叫

#### 接入 container（M8 S4 定案 2026-11-10）

- **結構**（N1）：`BlockRt` 加 `BehaviorRt`（`TreeExec`、`TreeHost` 的實作、快照），`inst` 為空。輸入、處理函式、sync、period 沿用 algorithm 的建構路徑（S2 合成的描述子），claim / run / 資源 / EOS 不分叉，只有執行處分到 tick
- **tick 佇列**（N2）：資料 tick 在既有的每埠佇列（各自的 `queue:` 深度、策略、丟棄統計），跨埠依全框到達序號取最早者；框架 tick 是一個額外的 tick 處理函式（同 PERIOD 的 pending 機制），取出任何 tick 都清掉它（L3）。S3 的 `TickQueue` 刪除
- **wake 與框架 tick**（N3）：wake 在執行期是有佇列的 trigger（佇列取自樹檔），它與框架 tick 的處理函式種類為 `bt_tick`，EOS 不等；描述子不變（wake 仍為 latest）。兩者的 `HandlerDesc` 由 `BehaviorRt` 持有，統計顯示為 `tick(wake:x)`、`tick(framework)`
- **latest 輸入**（N4）：到達時只更新最新值；tick 開始時，自上次 tick 後有新值的埠 `set_input` 一次（兩次 tick 之間到幾筆都只加一，對「有沒有更新」等價）。trigger / sync 的資料同樣先 `set_input` 再 tick
- **時間戳記**（N5）：trigger 用該筆；sync 用組的 stamp（第一個宣告的 sync 埠）；period 與框架 tick 用 ROS 時鐘
- **計時器**（N6）：每個 tick 結束時（worker 仍持有 block）抄下 `next_deadline()`，timer thread 到期就排框架 tick；sim time 同 PERIOD。時鐘往回跳時設旗標並排框架 tick，下一個 tick 在 worker 上先呼叫 `clock_reset(now)`（執行器只在 worker 上被碰）
- **輸出**（P1）：leaf 返回後立刻送出（tap、跨框、交給下游並 claim），下游可在 tick 進行中開始；已送出的輸出不因同一 tick 後面的失敗撤回（同 BT.CPP 的 `setOutput`）
- **`status` 與訊息**（P2、U1）：`fw_msgs` 加 `BtStatus`、`BtTrace`、`BtTreeInfo`，core 內手寫 CDR codec（不依賴 ROS），Linux 以 `rclcpp::Serialization` 逐 byte 比對。`BtStatus.result` 用 `fw::bt::Status` 的值。`BtTrace`：`uint64 tick_seq`、`int64 stamp`、`uint32[] node`、`uint8[] status`；`BtTreeInfo`：`string block`、`string tree`、`string sha256`、`string[] path`、`string[] kind`、`int32[] parent`（root 為 -1）
- **資源**（Q1）：tick 處理函式 `USES` 樹的所有資源（有 leaf 寫即為寫），claim 時全取或不取：`writer_pref` 的讀 / 寫鎖整個 tick 持有；`versioned` 讀在 claim 時固定版本（每 tick 一次 `shared_ptr` 複製，期間被換掉的 tile 留到 tick 結束，計入 `retained`）；`versioned` 寫在 claim 時占寫入者位置。leaf 的 lifecycle 以一個工作一次取全部
- **`versioned` 逐 leaf 發布**（Q2）：leaf 第一次以寫取用時從這個 tick 目前的版本做 COW 副本，返回後發布（送 `.version`），這個 tick 固定的版本換成新版；丟例外時丟棄副本。`TreeHost` 加 `leaf_done(node, ok)`。`writer_pref` 的寫入在 tick 結束送一次 `.version`
- **lifecycle**（R1）：configure / activate / cleanup 呼叫執行器的對應函式；configure、activate 失敗照一般 block。S2 的「behavior block 不執行」錯誤移除
- **deactivate**（R2）：drain 到 quiescent 後，對 root RUNNING 的樹各排一個 halt 工作（worker 上、持有資源、stamp 為 now），halted 的 `EMITS` 流到下游後再 drain；之後才呼叫 leaf 的 `ON_DEACTIVATE`、清空 blackboard。sources 停止後不再跑框架 tick、計時器不再觸發；佇列中的資料 tick 照常跑完
- **EOS**（R3）：所有 trigger 埠、sync 組結束且沒有 `tick: period` 時：跑完佇列中的資料 tick → **取消**待執行的框架 tick 與計時器（`AsyncSequence`、`Repeat` 等在最後一筆資料後未走完的部分被截斷，同 `Delay`）→ 持有資源 halt 整棵樹、送出輸出 → 所有輸出送 EOS。有 period 的樹不結束
- **例外**（R5）：leaf 在 tick 中丟例外計入該 block 的 exceptions，照一般 block 轉 degraded，每次記 log（`block 'nav' leaf 'main/MoveTo' threw: ...`）；`bad_status` 只計數，每次 activate 警示一次
- **佇列溢出**（R6）：trigger / wake 丟資料時每次 activate 警示一次並轉 degraded；健康來源新增 `ticks`（加在最後），activate 時清除
- **統計**（T1）：`BoxStats::trees`，每個 behavior block 一筆：樹檔路徑、sha256、tick 序號、root 狀態與 RUNNING 多久；`nodes[]`（路徑、種類、型別、狀態、最後結果、最後被 tick 的序號、各狀態次數、`missing_input` / `bad_status` / exceptions、leaf 的執行時間總和與最大值）；`keys[]`（名稱、型別、寫入次數、有無值、stamp、值的文字）。`stats_json` 加 `"trees"`
- **快照**（T2）：`stats()` 設請求旗標並回傳上一份；下一個 tick 結束時由 worker 產生（節點狀態與鍵同一刻）。樹閒置時（block 沒有在執行、沒有在重啟，框為 active）改排一個只產生快照、不 tick 的工作項，同樣獨占 block，所以停止 tick 的樹（EOS、輸入停了）下一次仍拿到最新的一份（M8 S6e 由 e2e 發現後補定）；這個工作項不算 handler 的呼叫次數。值的文字：常值型別用 `literal_text`，有 `to_yaml` 的 wire 型別截到 256 字元，行程內型別只寫型別
- **trace tap**（U2）：`taps: - { trace: nav, record, publish }`，topic `/fw/tap/<box>/nav/_trace` 與 `/fw/tap/<box>/nav/_tree_info`；每個 tick 一筆 `BtTrace`；`BtTreeInfo` 在每次 activate 與執行中打開 tap 時各送一筆（publish 用 transient_local depth 1）。執行中開關 `Container::set_trace_tap`，agent 有對應指令；編輯器 UI 在 S6
- **鍵的 tap**（U3）：`taps: - { key: nav/approach/target, record, publish }`（`<block>/<SubTree 路徑>/<鍵>`），每次寫入送一筆，topic `/fw/tap/<box>/nav/_key/approach/target`；型別規則同輸出 tap。`TreeHost` 加 `key_written(slot, msg)`，只對被 tap 的鍵呼叫
- **測試**（V2）：`tests/test_behavior.cpp`（container 層）；Linux 另測跨框 `status`、三種訊息的 CDR、`fw launch` 帶樹的端到端
- **文件**（V3）：`fw/docs/usage.md` 加 behavior block 一節
- **實作時補定（S4，2026-11-10）**：
  - `status` 的型別 ID 為 `fw/BtStatus`（C++ `fw::BtStatus`，`fw/bt_msgs.hpp`），.msg 形式 `fw_msgs/msg/BtStatus`；S2 暫定的 `fw_msgs/msg/BtStatus` 不能當 `FW_REGISTER_TYPE` 的名稱（`/msg/` 保留給 .msg 型別）。`BtTrace`、`BtTreeInfo` 同（`fw/BtTrace`、`fw/BtTreeInfo`）。型別可自帶 codec（`TypeName<T>::builtin_wire` 與 `codec()`），不需 ROS 也能跨框、tap
  - activate 時，block 持有的 latest 值（已接的上游送來的、未接 `PARAMS` 埠的 DEFAULT）在套用 `init` 後寫進鍵（序號再加一），與一般 block deactivate 後保留 latest 值一致；有 `init` 而從沒收過資料的埠不重寫
  - 框架 tick 的處理函式 `EMITS` 全部輸出（同 PERIOD / `ON_EOS`）：輸出在 block 結束時才送 EOS，EOS 時 halt 送出的輸出才到得了下游
  - `on_error: restart` 的載入檢查放寬到 behavior block（原本只限 algorithm / driver）
  - deactivate 只對 root 為 RUNNING 的樹排 halt 工作，排了就再 drain 一次
  - 鍵的 tap：用到該鍵的任一埠（樹的對外埠或 leaf 的埠）有 .msg 形式或檢視即可 tap；行程內型別為載入錯誤。`set_trace_tap` 打開時補送一筆 `BtTreeInfo`
  - 統計的快照另在 activate、deactivate 後各產生一份；`TreeStats::snapshot_tick` 標出快照來自哪個 tick
  - 健康來源 `ticks` 加在 `HealthSource` 最後（`kHealthSources` 為 7）
  - leaf 的 `bad_status` 每次 activate 只記一次 log；執行器自己的檢查失敗（不該發生的狀態）當成例外計入

#### BT.CPP XML 互通（M8 S5 定案 2026-11-10）

- **命令**（W1）：`fw bt import <xml> <dir> [--force] [--json]`、`fw bt export <tree.yaml> [-o <file>] [--json]`。`<dir>` 須在專案的 `graphs/` 底下（專案為往上找到的 `package.xml`，同 scaffold）；匯出的 `<tree.yaml>` 也須在 `graphs/` 底下。`--json` 輸出結構化報告（寫入的檔案、錯誤、警告、沒有轉過去的項目），給 S6 編輯器用；匯出沒給 `-o` 時 XML 寫到 stdout（`--json` 時 XML 放在報告的 `xml` 欄）
- **ID 為路徑，`/` 寫成 `__`**（W2，2026-11-11 改；原為「對 `graphs/` 的相對路徑」，BT.CPP 4.10 不接受 ID 含 `/`，子資料夾的樹匯出後讀不進）：匯出時 ID 為樹檔對 `graphs/` 的相對路徑去掉開頭的 `trees/` 與結尾的 `.tree.yaml`，`/` 寫成 `__`（`trees/common/approach.tree.yaml` → `common__approach`），根樹寫成 `main_tree_to_execute`；匯入時反過來，`ID="nav"` 存成 `<dir>/nav.tree.yaml`，`ID="common__approach"` 存成 `<dir>/common/approach.tree.yaml`。為了能還原，要匯出的樹檔路徑（資料夾與檔名）不可含 `__`，`/` 兩側也不可是 `_`（`a_/b` 與 `a/_b` 都會寫成 `a___b`，故 ID 含 `___` 為匯出錯誤），ID 含 BT.CPP 不接受的字元（`" & ' * . / : < > ? \ |` 與空白，實測 4.10）亦為匯出錯誤；兩個檔得到同一個 ID（`graphs/z.tree.yaml` 與 `graphs/trees/z.tree.yaml`）為匯出錯誤。匯入時 ID 含 `/`、`___`、空的段落（`a____b`、開頭或結尾的 `__`）或不能當檔名的字元為匯入錯誤，不自動改名。不同資料夾可有同名的樹檔；樹檔搬資料夾會改變它匯出的 ID。曾考慮「ID 即檔名、檔名全專案唯一」（子資料夾不能有同名樹）與單一 `_`（`a/b` 與 `a_b` 相撞、無法還原），未採用
- **沒寫 ID 的樹**（W5，2026-11-11）：BT.CPP 允許只有一棵樹時 `<BehaviorTree>` 不寫 ID。fw 匯入時，給的 XML 檔裡只有一個 `<BehaviorTree>`、它沒寫 ID、也沒有 include 進來的樹，就以 XML 的檔名（去掉 `.xml`）為 ID，並給警告說明；有多棵樹時沒寫 ID 為匯入錯誤，訊息說要補 `ID="..."`（它成為樹檔的檔名）
- **已存在的檔案**（W3）：預設任一目標檔已存在就一個都不寫（結束碼 1，同 scaffold）；`--force` 覆寫（「匯出 → Groot 編輯 → 匯入」的來回）。有任何錯誤時都不寫，所有錯誤一次列出；只有警告時照常寫
- **實作位置**（W4）：`src/bt_xml.{hpp,cpp}` 只編進 `fw` 執行檔與測試，不進 `fw_graph`（`fw_container` 與使用者的 block 不多出 tinyxml2 相依）；`package.xml` 加 `tinyxml2_vendor`，CMake `find_package(tinyxml2)`
- **只收 `BTCPP_format="4"`**（X1）：3 版或沒寫版本為匯入錯誤，提示用 Groot2 轉成 v4
- **節點寫法**（X2）：`<MoveTo .../>` 與 `<Action ID="MoveTo" .../>`（`Condition`、`Control`、`Decorator`、`SubTree` 同）都接受。`name` 對到實例名稱；重複或不是合法名稱（BT.CPP 常拿來寫說明文字，如 `"Go to goal"`）時改用預設名稱並列出。匯出一律寫 `name`
- **常值**（X3）：XML 屬性都是字串。匯入時 manifest 查得到埠的型別：`fw/string` 加引號，其他型別在可以不加引號時不加；查不到（leaf 不存在）：像數字或 bool 的不加引號，其他加引號。匯出原樣輸出；`FW_PARAMS` 的 map / list 常值放不進屬性，不匯出並列出
- **鍵**（X4）：`{key}` 照用，v4 的 `{=}` 展開成 `{埠名}`；`@key`（root blackboard）與不合法的鍵名為匯入錯誤
- **內建節點參數**（X5）：`msec` / `delay_msec` ↔ `duration` / `delay`（匯入寫成 `500ms`；匯出寫整數毫秒，不是整毫秒為匯出錯誤）。`Switch` 的 `variable` 兩邊都是 `{key}`；`SkipUnlessUpdated` / `WaitValueUpdate` 的 `entry` 與 `SetBlackboard` 的 `output_key` 匯入時去掉大括號，匯出時 `entry` 寫 `{key}`、`output_key` 寫鍵名（同 BT.CPP 文件）。內建參數接到鍵（`num_cycles="{n}"`）為匯入錯誤
- **SubTree**（X6）：`<SubTree ID="x" goal="{target}"/>` ↔ `SubTree: { tree: <路徑>, goal: "{target}" }`。`_autoremap="true"`：子樹的介面已知（見 Y3）時展開成同名 remap，不知道為匯入錯誤。`<include path="...">` 相對於該 XML 檔讀入，`ros_pkg` 為匯入錯誤
- **不支援的項目**（Y1，全部列出並附 XML 行號）：`Script` / `ScriptCondition` 留成佔位 leaf（種類照原名、`code` 留成常值，由 `fw check` 報沒有這個 BT algorithm）；不支援的 Control / Decorator（`Precondition`、`LoopInt`、`ManualSelector`、自訂的等：有子節點而不是內建節點）為匯入錯誤，留成佔位會改變結構；pre / post condition（`_skipIf`、`_failureIf`、`_successIf`、`_while`、`_onSuccess`、`_onFailure`、`_onHalted`、`_post`）為匯入錯誤，丟掉會改變行為；純資訊的屬性（`_description`、`_uid`、`_fullpath`）丟棄並列出
- **找不到的 leaf**（Y2）：對照 `fw manifest` 合併的 manifest（AMENT_PREFIX_PATH），找不到同名 BT algorithm 的 leaf 照原樣寫入（即佔位節點），報告附 `fw scaffold` 命令；XML 有 `<TreeNodesModel>` 時命令帶埠的方向與型別，沒有時只列埠名，方向由使用者填，不猜
- **樹的對外介面**（Y3）：根樹不寫 `inputs:`（BT.CPP 沒有對外介面，模式與 queue 只有使用者知道），報告列出「有節點讀、樹內沒有節點寫的鍵」作為候選，所以匯入的根樹會報「沒有 tick 來源」。子樹的介面名稱取所有 `<SubTree>` 呼叫的 remap 屬性加上 TreeNodesModel 的宣告；方向與型別先看 model，沒有就依子樹內節點在 manifest 的宣告推出（有節點寫為 output，只有讀為 input）；推不出型別寫 `type: TODO_type`（載入錯誤）
- **來回不失真**（Y4）：匯出時每個 `<BehaviorTree>` 內放一段 XML 註解 `<!-- fw: ... -->`，以 YAML 記 fw 才有的段落（`inputs`、`outputs`、`resources`、`blackboard`、`tick`、`sync`）；匯入時看到即原樣還原，此時不做 Y3 的推斷。BT.CPP 與 Groot 忽略註解；Groot 存檔是否保留註解要實測，不保留時退回 Y3
- **匯出的 TreeNodesModel**（Y5）：從 manifest 寫出用到的 BT algorithm 的埠（`input_port` / `output_port` / `inout_port`，`type` 為 fw 型別 ID）與子樹的介面；manifest 找不到的 leaf 不寫，列為警告。匯入時 model 的 `type` 含 `/` 即當成 fw 型別 ID
- **`fw scaffold` 的 BT leaf**（Z1）：`--kind bt_action|bt_stateful|bt_condition`，埠為 `--input`（latest）、`--inout`、`--output`，檔案為 `algorithms/<name>/<name>.cpp`；`bt_stateful` 一定是 class（`ON_START` / `ON_RUNNING` / `ON_HALTED`）；`bt_condition` 給 `--output` 或 `--inout` 為錯誤，`--resource` 照現有規則；匯入時 TreeNodesModel 的 C++ 型別名稱只轉 `double`、`float`、`int`、`int64_t`、`bool`、`std::string` 與 `pkg::msg::Name`，其他留給 scaffold 寫成 `TODO_`
- **測試**（Z2）：`tests/test_bt_xml.cpp`（對應表、時間換算、SubTree / include / autoremap、錯誤列表、`--force`、Y4 來回、匯出 → 匯入結構相等）；`check_fw_bt.py`（CLI 端到端，scaffold 出的 BT 骨架能編譯）；Linux 若 fwdev 有 BT.CPP 4.x，用它載入匯出的 XML，沒有就跳過
- **文件**（Z3）：usage.md 第 8 節加「與 BT.CPP / Groot 互通」
- **實作時補定（S5，2026-11-10）**：
  - fw 本身是一般 CMake 專案、沒有 `package.xml`：W4 改為 CMake 以 `find_path` / `find_library` 找 tinyxml2（Humble 的 `tinyxml2_vendor` 只是相依 `libtinyxml2-dev`，macOS 用 brew），`docker/Dockerfile` 加 `libtinyxml2-dev`；.deb 由 shlibs 自動相依 `libtinyxml2-9`。程式在 `fw_bt_xml`（靜態函式庫，不安裝），只連進 `fw` 與測試
  - 佔位 leaf（manifest 找不到）是警告不是錯誤：檔案照寫、結束碼 0，由 `fw check` 擋
  - 匯入的檔案第一行是註解 `# Imported from <xml> (BehaviorTree <ID>) by fw bt import`
  - 同一個檔被 include 兩次只讀一次；`<root>` 下不認得的元素為警告；`<SubTree>` 指到 XML 裡沒有的 ID 為警告，路徑照 W2 寫（該樹檔須已存在）；屬性名 `tree`（fw 的 SubTree 用來指檔案）與其他不認得的 `_` 屬性為匯入錯誤
  - 根樹的候選鍵只算方向確定的讀取（manifest 或 model 查得到的埠、內建節點的 `entry` / `variable` / `value`）；子樹介面上沒有節點用到、也沒有 model 的名稱當 input
  - Y4 的註解內容直接取樹檔裡這些段落的原文（含其中的註解）；原文含 `--`（XML 註解不能有）時不放註解、給警告並列為沒有轉過去的項目
  - 匯出時內建節點的參數全部寫出（含預設值，如 `Parallel` 的 `failure_count`）；`--json` 且沒給 `-o` 時 XML 放在報告的 `xml` 欄；樹檔有錯誤時不匯出（結束碼 1）
  - 樹檔不在 `graphs/trees/` 底下時 ID 是對 `graphs/` 的完整路徑（`z.tree.yaml` → `z`，`/` 同樣寫成 `__`）；兩個檔得到同一個 ID 為匯出錯誤
  - scaffold 的 BT 骨架：函式形式的輸出為 `T&`（不論回傳都寫入）；stateful 的三個處理函式輸出都是 `fw::Optional<T>&`，`halted` 的輸入是 `fw::Optional<const T&>`、不 `USES` 資源；保留字埠名（`name`、`child`、`children`）為錯誤

#### 編輯器（M8 S6 定案 2026-11-10）

名詞：**分頁**指 VS Code 的檔案分頁（大圖一個、每個樹檔一個）；**視圖**指同一分頁畫布上的畫法（控制、資料）。上方「編輯器」一節的「兩個分頁」即兩個視圖。

- **開啟**（K1）：CustomTextEditor `fw.tree`（`*.tree.yaml`），文件即真值，undo 用 VS Code 的文件 undo（兩個視圖共用一條）。控制 / 資料兩個視圖在同一分頁、工具列切換，選取在同一份 state 中同步。大圖雙擊 tree block 開該樹檔的分頁；樹圖雙擊 SubTree 開子樹檔的分頁，雙擊 leaf 開其 `.cpp`（同大圖雙擊 block）
- **綁定實例**（K2）：同一檔只有一個分頁，綁定由工具列下拉選單決定：從大圖雙擊 `nav` 開啟（或聚焦）並切到 `nav`；雙擊 SubTree 切到 `nav/approach`；分頁標題為 `nav.tree.yaml — nav/approach`。選單列出開著的圖中用到此樹檔的所有實例（含 SubTree 展開路徑）；從檔案總管開啟預設不綁定
- **執行資料**（K3，G1）：不另外訂閱，取該圖 session 收到的 `LiveSample`，框的 `trees[]` 中 `block` 為根實例者，子樹以節點 path 前綴篩選。執行中樹檔的 `sha256` 與目前文件不同時顯示橫幅「執行中的是另一版樹檔」，仍依名稱對應顯示
- **未存的樹檔也要檢查**（K4）：`fw check --json --stdin-files <graph>`，stdin 為 `{"graph": 文字, "files": {"<相對 graphs/ 的路徑>": 文字}}`，有給文字的檔案不讀磁碟。圖 session 在它用到的樹檔（含 SubTree）文件改變時重跑 check。樹分頁的問題取自綁定實例所屬圖的 check 結果中 `file` 為本檔者；沒有綁定時跑 `fw check --json --tree <file>`，只做解析（不知道是根樹還是子樹，不做載入時檢查）
- **樹的結構由 C++ 給**（K5）：`fw check --json` 加 `trees`：每個樹檔的節點（行列號、實例名稱、種類、類別）、對外介面與鍵的推得型別；預設名稱與鍵型別的規則只在 C++ 一份。解析失敗時編輯器顯示上一份成功的結果加橫幅（同大圖 parseError）。`fw_check` 格式版本不變（只加欄位）
- **控制視圖**（K7）：由上往下自動排版、不存座標；拖動只能插入某父節點的第 i 個位置或調換順序，Decorator 只收一個子節點，Control 的子節點數由 `fw check` 報告；刪除節點連同子樹；屬性面板編輯 Control / Decorator 參數。改檔沿用大圖的作法（Document API 找位置、只改相關的行）；flow 寫法的節點要插入子節點時改寫成多行
- **資料視圖**（K8）：鍵是節點、對外埠是特殊外觀的鍵；從埠拖到空白處建立以埠名命名的鍵並接上，拖到既有鍵即接線，接上時以 manifest 的埠型別對照 K5 的鍵型別即時檢查（最終由 `fw check` 決定）；鍵改名一併改所有 `"{key}"` 與 `entry` / `variable` / `output_key`，`status` 與不合法名稱即時擋；沒接線的輸入在屬性面板填常值；版面存 `foo.tree.layout.json`（格式同大圖，鍵為 leaf 實例名稱或 `key:<名稱>`）；SubTree 畫成 leaf，埠取自子樹的介面
- **palette**（K9）：只在控制視圖，列 BT algorithm 與內建節點；內建節點表（種類、類別、參數、哪些參數是鍵名、子節點數）由 `fw manifest` 輸出 `bt_builtins`（取自 `tree_nodes.hpp`）。大圖 palette 移除 BT algorithm，另加「tree」一組列出 `graphs/` 下的 `*.tree.yaml`，拖入寫 `{ tree: ... }`
- **大圖上的 tree block**（K10）：埠取自 K5 的 `trees`（對外 `inputs` / `outputs` / `resources` 與內建 `status`），標題旁有樹的圖示並顯示根狀態與 RUNNING 多久；check 沒有結果時照舊畫成沒有埠的 block
- **執行中的顯示**（K11，G3；參考 Groot2 的慣例，外觀照大圖風格）：節點顏色依 `status`：RUNNING 橘、SUCCESS 綠、FAILURE 紅、IDLE 灰、SKIPPED 淡藍或虛線框；小點標 `last_result`；`last_tick == snapshot_tick` 實色，其餘淡色。節點卡片上排種類與實例名稱，下列埠的 remap（`goal ← {goal}`、`cmd → {cmd}`，常值直接顯示）。控制視圖右側可收合的鍵表（名稱、值、寫入次數）；資料視圖的鍵顯示值（截短，游標移上去看全文）、寫入次數與 stamp，leaf 的數字同大圖詳情面板。agent 斷線時全部收掉
- **tap 開關**（K12）：沿用 M6 S6b 的規則；大圖選取 tree block 時詳情面板有 trace 的 `record` / `publish`，資料視圖選取鍵時有鍵的 tap；用 S4 已有的 agent 指令
- **XML**（K13）：命令 `fw: Import BehaviorTree.CPP XML...`（選 XML 與 `graphs/` 下的資料夾）、`fw: Export as BehaviorTree.CPP XML`（樹分頁標題列「…」），呼叫 `fw bt ... --json`，結果以通知顯示，錯誤與沒轉過去的項目寫到 Output 頻道；目標已存在時詢問是否 `--force`
- **測試**（K14）：`unit.ts`（插入、調換、刪除、remap、鍵改名、flow 轉多行）；`editor.test.ts`（開分頁、視圖切換與選取同步、undo、palette 拖入、SubTree 雙擊綁定；假 agent 推 `trees` 驗證顏色、淡色、鍵值）；`check_fw_check_json.py`（`--stdin-files`、`--tree`、`trees`）；`test_editor.sh` 真實跑一棵樹看節點狀態
- **實作時補定（S6a，2026-11-10）**：
  - `--stdin-files` 的 stdin 只收 `graph`、`files` 兩個鍵（JSON 以 yaml-cpp 讀），其他鍵或格式不對時結束碼 2；`--stdin` 與 `--stdin-files` 擇一；`--tree` 只收 `files`。未存的文字由 `TreeTexts`（`parse_tree_file` 的新參數、`parse_graph_text` 的 `unsaved_trees`）帶入，SubTree 也先查它再讀磁碟
  - `trees` 每個樹檔一筆（SubTree 包含在內，依路徑排序）：`path`、`sha256`、`inputs`（含 `mode`）/ `outputs` / `resources` / `blackboard`（`name`、`type`、行列號；欄位號為值的位置）、`nodes`（前序，`name`、`kind`、`class`、`builtin`、`parent`（root 為 -1）、行列號、SubTree 的 `tree`）、`keys`（鍵名 → 型別 ID，推不出的為空字串；載入時檢查沒跑時為 `null`，`--tree` 一律 `null`）。樹檔有解析錯誤時不列（編輯器保留上一份）；圖檔本身有錯時樹照列（`GraphFileResult::trees`）
  - 鍵型別記在 `LoadReport::tree_keys`（Checker 推完型別、檢查內建節點後收集，有錯也記）；同一子樹檔用兩次取先遇到的
  - 驗證：macOS 107/107；Linux fwdev 128/129，`fw_supervise` 在 `-j6` 全跑時失敗一次，單獨重跑 3 次皆過，原始輸出被重跑覆蓋未保留（與 S6a 的改動無關：S6a 不碰行程監管）。**2026-11-10 查明並修正**，三個原因：(1) RESTART_PROCESS 的框 cleanup 後，`fw_container` 內層行程在 `_Exit(3)` 前仍呼叫 `node->shutdown()`，lifecycle 狀態短暫為 finalized，cleanup 後立刻查狀態可能讀到（探測 5 輪有 3 輪看到）；改為要重啟的行程不做 shutdown，狀態只會是 unconfigured 或服務暫時不在；(2) 測試沒有自己的 agent，靠別的測試留在 `/tmp/fw-<uid>` 的 agent，且 cleanup 後立刻 GetState 可能落在重啟空窗；改為測試設自己的 `XDG_RUNTIME_DIR` 與 `FW_AGENT_BIN`，cleanup 以回覆的 `success` 判斷，之後的狀態由 `state_becomes` 等待；(3) `fw_agent` 結束時無條件刪 socket 路徑，資料夾被刪掉重建後（登出清掉 `XDG_RUNTIME_DIR`、測試清 scratch）會刪到新 agent 的 socket；改為 bind 時記下 inode，只刪自己的。另修 `fw params` 連不上 agent 時 abort（`agent_request` 失敗回傳的是有定義的 null 節點，`!r` 擋不住），改回傳未定義節點，印出原因、結束碼 1。測試：`check_fw_supervise.py` 加「沒有 fw_agent 時 fw params 回報原因」，`test_agent.cpp` 加 `an_agent_leaving_takes_only_its_own_socket`（舊版會失敗）。修正後 Linux `ctest -j6` 全套連跑 8 次皆 129/129，macOS 107/107
  - `fw manifest` 的 `bt_builtins`：`kind`、`class`、`children {min, max}`（max -1 為不限）、`params[] {name, form, required, default}`；`form` 為 `count` / `duration` / `flag` / `key`（鍵名，不加大括號）/ `key_ref`（`"{key}"`）/ `value`（常值或 `"{key}"`）/ `literal`（Switch 的 case）。表與參數資訊在 `tree_nodes.hpp`（`child_limits`、`param_info`），解析也改用它們判斷必填參數與子節點數，只有一份
- **實作時補定（S6b，2026-11-10）**：
  - 檔案：`src/tree_editor.ts`（`TreeEditor` / `TreeSession`，`GraphEditor.trees`）、`src/tree_edits.ts`（改檔）、`src/tree_model.ts`（文字 + `fw check` 的 `trees` → 畫面資料）、`src/tree_layout.ts`（排版與拖放位置）、`src/tree_protocol.ts`、`webview/tree.tsx` + `tree.css`（另一個 bundle：`dist/tree.js`）
  - 節點在畫面上以路徑（子節點索引，如 `1.0`）識別；結構取自目前的文字，名稱取自 `fw check`：兩者前序的種類序列相同才套用，否則沒寫 `name:` 的節點顯示「…」。此時從 palette 新增會被拒（「fw check has not named this tree's nodes yet」），因為新名稱可能與還不知道的隱含名稱相撞而讓別的節點改名
  - 改檔只動相關的行。節點以 flow 寫法（`{ ... }`）寫在路徑上、要加入或移除子節點時，路徑上的節點改寫成多行，其他子節點與設定保留原文字；Decorator 的新 `child:` 寫在下一行（block 寫法不能把 map 接在 `child:` 同一行）；沒有設定的目標節點寫成 `Kind:`（`Kind: {}` 等價）。移動 = 取節點原文字、刪除、插到新位置；不能移到自己裡面，root 不能移動。刪除時若同時選了祖先與子孫，只刪祖先
  - 值的寫法：使用者輸入的文字若 YAML 讀回來是同一個純量就照寫（`3`、`500ms`、`true`），否則加引號（`{goal}` → `"{goal}"`）；空白表示移除該鍵
  - 拖放：拖動卡片或從 palette 拖入時才顯示插入位置（子節點之間、可收子節點的節點下方），放開時取 160 px 內最近的位置；放在卡片上 = 插在它前面。原地不動的位置不算
  - 屬性面板：名稱（寫入 `name:`）、內建節點的參數（依 `bt_builtins`，選填的標出預設值）、leaf / SubTree 的埠（唯讀，接線在資料視圖）
  - 畫布上的問題：依診斷的 `nodes`（取最後一段名稱）標到卡片；解析錯誤沒有 `nodes`，標到該行或之前最後一個節點
  - Problems 面板：沒有開著的圖用到這個樹檔時，由樹分頁自己的 `--tree` 結果寫入；有的話以該圖的結果為準（含載入時檢查）
  - 從 palette 新增 SubTree 時以 QuickPick 選 `graphs/` 下的其他樹檔，寫成 `SubTree: { name: SubTree, tree: <路徑> }`
  - 大圖：雙擊 tree block 以 `fw.tree` 開啟樹檔（從圖檔文字讀 `tree:`，不改 `parseGraph`：其 impact 為 CRITICAL，K10 在 S6e 再改）；大圖 palette 不列 BT algorithm（`readManifest`，impact HIGH，只多了欄位與這項過濾）
  - 測試：core 的 sample package 加 BT condition `positive`（`check_manifest.py` 的清單跟著改）；`test/unit_tree.ts`（改檔、模型、排版）、`test/suite/tree.test.ts`（7 例：開啟與命名、大圖雙擊、palette、拖入與刪除、拖動與參數、SubTree 與原始檔、問題標記）
  - 建置的發現同大圖：每秒比對 install 下的 `fw_manifest.json`，連續兩次相同才重讀 manifest 並重跑 check
- **資料視圖細節（S6c 定案 2026-11-10）**：
  - **畫什麼**（D1）：leaf / SubTree 卡片（輸入在左、輸出在右；inout 左右各一個接點、對應同一個 remap；resource 埠在下緣）；參考鍵的內建節點畫成小卡片（SkipUnlessUpdated / WaitValueUpdate 的 `entry`、SetBlackboard 的 `output_key` 寫與 `value` 讀、SwitchN 的 `variable`），其他 Control / Decorator 不畫；鍵節點取自文字的 `inputs` / `outputs` / `blackboard` 宣告加上所有 remap 用到的名稱，`inputs` / `outputs` 外觀不同，隱含鍵顯示 K5 `keys` 的型別並標「推得」；樹的 `resources:` 畫成資源節點，沒寫 remap 的 resource 埠以虛線接到同名資源；SubTree 沒接線的埠是該實例自己的鍵，不畫線
  - **接線的寫法**（D2）：輸出 → 鍵、鍵 → 輸入都寫 `port: "{key}"`；一個埠一條線，接新的取代舊的（含常值）；內建節點依 `bt_builtins` 的 `form`：`key` 寫裸名、`key_ref` / `value` 寫 `"{key}"`；resource 埠接資源寫 `"{map}"`。選線按 Delete 移除該埠的 remap；內建節點必填的鍵參數只能改接
  - **型別檢查**（D3）：鍵的型別取宣告的 `type`，否則取 K5 `keys`；不知道（空字串或 null）時放行；不同就拒並說明（同大圖接線提示）；SetBlackboard 的 `value` 與 `output_key` 須同型；其餘交給 `fw check`
  - **建立鍵**（D4）：從埠拖到空白處，鍵名為埠名；同名鍵已存在且型別相符則直接接上，型別不符或為 `status` 時取最小未用的 `<埠名>_2`、`_3`…；新鍵是隱含的（只寫 remap），位置寫進版面檔。resource 埠拖到空白處在 `resources:` 加 `<埠名>: { type: <埠型別> }`
  - **鍵的屬性面板**（D5）：名稱、型別、出處（inputs / outputs / blackboard / 推得）、讀寫它的埠；blackboard 鍵可改 `type` / `init`；隱含鍵有「宣告到 blackboard」（型別預填推得的）；`inputs` / `outputs` 的鍵只能改名，`type` / `mode` / `queue` 在文字中改
  - **鍵改名**（D6）：本檔內改宣告的鍵名、所有恰為 `"{舊名}"` 的值、`entry` / `variable` / `output_key` 的裸名，以及版面檔的 `key:舊名`；不合法名稱、`status`、與其他鍵同名（會合併兩個鍵）即時擋；改 `inputs` / `outputs` 的鍵先跳確認框，說明其他檔（父樹的 SubTree remap、大圖的邊）不會跟著改，之後由 `fw check` 報出
  - **刪除**（D7）：選鍵按 Delete 刪宣告與所有 leaf / SubTree 對它的 remap；內建節點的必填參數用到它時拒絕並列出節點；資源節點同理；刪卡片同控制視圖（連子樹）
  - **常值**（D8）：選取 leaf / SubTree 時面板每個輸入埠一欄（兩個視圖都可編輯）：常值寫 `port: value`（S6b 的 `valueText` 規則），`{key}` 等於接線，空白移除；輸出、inout、resource 埠唯讀並說明；卡片上未接線的輸入顯示常值
  - **版面**（D9）：`foo.tree.layout.json`，格式同大圖；ID 為實例名稱（leaf、SubTree、內建節點）、`key:<名稱>`、`resource:<名稱>`。自動排版依「寫入 → 鍵 → 讀取」的最長路徑分欄，欄內照檔案順序（節點前序、鍵依宣告再依第一次出現），版面檔有的照存；另寫 `tree_data_layout.ts`，不做減少交叉的排序（大圖的那段在 `placeNodes`，其呼叫者 `parseGraph` impact 為 CRITICAL；需要時另行重構）。沒被 `fw check` 命名的節點不存位置；節點改名時版面條目跟著搬
  - **選取與切換**（D10）：兩個視圖共用選取（節點路徑或鍵 ID）；資料視圖沒畫的節點切過去即無選取；兩個視圖都能 Delete
  - **問題標記**（D11）：診斷的 `nodes` 標卡片，`keys` 標鍵節點
  - **測試**（D12）：unit（收集鍵、接線寫法含內建 form、新鍵命名、改名、拒絕刪除、排版分欄）；整合（拖到空白處建鍵、接既有鍵與型別不符被拒、改名、常值、版面寫入、視圖切換選取同步、刪鍵）
- **實作時補定（S6c，2026-11-10）**：
  - 檔案：`src/tree_data.ts`（讀樹檔開頭的段落、卡片 / 鍵 / 資源 / 接線、排版、接線與鍵名的檢查，網頁與擴充端共用）；改檔函式加在 `src/tree_edits.ts`（`connectPort`、`renameKey`、`removeKey`、`removeResource`、`addEntry`、`setEntryField`；`setNodeKey` 改寫 map 的部分抽成 `setInBody` 共用）；`TreeView.data` 由 `parseTree` 一起算（impact HIGH，呼叫者都在 `TreeSession`，原有輸出不變）
  - 畫面 ID：卡片沿用節點路徑（與控制視圖共用選取），鍵 `key:<名稱>`、資源 `resource:<名稱>`；把手：卡片 `in:<埠>` / `out:<埠>` / `res:<埠>`，鍵 `w`（寫入）/ `r`（讀取），資源 `u`
  - 內建節點的鍵參數只有 `output_key` 算寫入，`entry` / `variable` / `value` 算讀取；`value` 寫常值時不畫線
  - 「恰為 `"{名稱}"`」以 YAML 讀回的字串判斷（引號種類不拘）；鍵改名與刪鍵時，寫成 `"{map}"` 的 resource 埠不算鍵（資源與鍵分開命名）
  - 刪掉段落的最後一筆時寫成 `{}`（`blackboard:` 留空 YAML 讀成 null，`fw check` 會報不是 map）；新段落放在 `root:` 之前；flow 寫法或空的段落加入一筆時改寫成多行
  - 版面同大圖：畫布上的第一次改動（兩個視圖都算）先把資料視圖目前的位置全部固定再寫檔，避免接線時自動排版的節點移動；改名時舊條目保留到存檔（給 undo），存檔時清掉不存在的條目；檔案被外部改動時重讀
  - 宣告到 blackboard 時型別推不出來，以輸入框詢問
  - 測試：`unit_tree.ts` 加 7 例（共 89 例）；`tree.test.ts` 加 4 例（共 11 例：資料視圖與選取同步、拖到空白處建鍵與型別不符被拒及版面檔、鍵改名含介面確認與刪鍵、常值）
- **執行中的顯示細節（S6d 定案 2026-11-10）**：
  - **綁定選單**（L1）：工具列下拉選單列出開著的圖中用到本檔的實例，寫成「圖檔 · 實例路徑」（兩張圖可能都有 `nav`）；根實例取自大圖文字的 `tree:`，SubTree 展開路徑沿 K5 `trees` 中 SubTree 節點的 `tree` 往下找。大圖雙擊 tree block 綁該實例；樹圖雙擊 SubTree 綁「目前的綁定 + `/SubTree 名稱`」（目前沒綁定則新分頁也不綁定）；從檔案總管開啟不綁定。分頁標題 `nav.tree.yaml — nav/approach`。綁定的實例不見了（圖關了、block 或 SubTree 改名）不自動改綁，選單標「（已不在圖中）」、不顯示執行資料，等使用者重選。綁定時畫布上的問題標記改用該圖 check 結果中本檔的部分（含載入時檢查），沒綁定照舊用自己的 `--tree`；Problems 面板照 S6b
  - **執行資料**（L2）：圖 session 收到 `LiveSample` 時轉給綁在該圖的樹分頁；在該圖的框中找 `trees[].block` 為根實例者，節點取 `path` 前綴為 SubTree 路徑者（如 `approach/`），去掉前綴後依實例名稱對應。子樹介面上接到父樹鍵的名稱在執行期沒有自己的 slot（`approach.target: "{goal}"` 只有 `goal`），C++ 的 `BtPlanSlot` / `TreeKeyStats` 加 `aliases`（指向同一 slot 的其他實例名稱），`stats_json` 輸出；編輯器不自己解析 remap。`TreeStats` 加 `files: [{path, sha256}]`（root 與所有 SubTree 檔），與本檔目前文字的 sha256 不同時顯示橫幅「執行中的是另一版樹檔」（含未存的改動），仍依名稱對應顯示。`key_slot` 也認得別名（圖檔 `taps: - { key: nav/approach/target }` 與 agent 的鍵 tap 可用子樹的寫法）
  - **顏色**（L3）：外框色依 `status`（值同 `fw::bt::Status`）：RUNNING 橘、SUCCESS 綠、FAILURE 紅、IDLE 灰、SKIPPED 淡藍虛線框；右上角小點為 `last_result` 的顏色（`last_tick == 0` 不畫）；`last_tick == snapshot_tick` 實色、其餘淡色；兩個視圖的卡片都套用；沒有執行資料時照原樣
  - **remap 行**（L4，靜態）：控制視圖 leaf / SubTree 卡片在參數之下每個埠一行：讀 `goal ← {goal}`、寫 `cmd → {cmd}`、常值 `speed = 0.5`；沒接的埠不列
  - **鍵表**（L5）：只在綁定且有執行資料時；控制視圖右側可收合，欄位為名稱、值（截短、游標移上去看全文）、寫入次數；列本檔的鍵（宣告 + 隱含），名稱為本檔的寫法；收合狀態存在 webview state
  - **資料視圖與面板的數字**（L6）：鍵節點多一行值（截短、`title` 全文）、寫入次數、stamp 距今多久；`has_value` 為 false 顯示「（無值）」，行程內型別無文字顯示「（行程內型別）」。兩個視圖的屬性面板選取節點時另列 tick 次數與速率（前後兩筆樣本）、success / failure / running / skipped、`missing_input` / `bad_status` / exceptions，leaf 另有平均與最大執行時間（`formatRate` / `formatNs`）；選取鍵時列值全文、型別、寫入次數、stamp
  - **收掉**（L7）：agent 斷線、框結束（`liveGone`）、綁定改變時顏色、鍵表、數字、橫幅全部收掉，不保留最後一筆
  - **tap**（L8）：大圖選取 tree block 時詳情面板有 trace 的 `record` / `publish`（`tap {pid, trace: <block>}`）；資料視圖選取鍵時面板有鍵的 `record` / `publish`（`tap {pid, key: "<block>/<slot 名稱>"}`，用 L2 對到的 slot 正式名稱）；狀態取自 `TapStats`（`nav` + `_trace`、`nav` + `_key/<名稱>`）；沿用 M6 S6b：先顯示要求的狀態直到統計相同、被拒的開關到框下次啟動前維持關閉並顯示原因、只改執行中的狀態不改檔。樹分頁經由該圖的 session 送出並共用其 `refused` 表（`GraphSession.tap` 的 `kind` 加 `trace` / `key`）；行程內型別交給 agent 拒絕並顯示原因，不先擋
  - **測試**（L9）：C++ `test_behavior.cpp`（`aliases`、`files`、別名的鍵 tap）；unit（實例列舉含 SubTree、依前綴與 aliases 對應、sha256 橫幅、remap 行）；整合（假 agent 推 `trees`：顏色、淡色、小點、鍵表與資料視圖的值、雙擊 SubTree 綁定、斷線收掉、大圖 trace 開關與鍵 tap 的指令）；`test_editor.sh` 真實執行放在 S6e 驗收
- **實作時補定（S6d，2026-11-10）**：
  - 檔案：`src/tree_live.ts`（圖文字的 tree block、實例列舉、統計 → 某實例的節點與鍵、tap 請求的對應、stamp 文字；不依賴 vscode，網頁與測試共用）；`GraphSession` 加 `treeInstances`、`treeProblems`、`tapsRefused`，`tap` 改為回傳結果、供樹分頁共用（impact：`GraphSession` HIGH，只加方法、`tap` 對外行為不變；`runCheck` HIGH 未改，另加 `runGraphCheckFiles`）；`TreeSession` 加綁定與執行資料，`TreeEditor` 轉發圖 session 的事件
  - C++：`BtPlanSlot::aliases`（`finish_plan` 依各 SubTree scope 的 `keys` 收集，去重）、`TreePlan::files`（root 檔，再依前序每個 SubTree 檔一次）；`TreeKeyStats::aliases`、`TreeStats::files`（`TreeFileStats`）由此而來；`Core::key_slot` 與載入時的 `key_tap_problem` 先比正式名稱再比別名
  - tap 的對象一律用統計中 `taps` 的寫法（`nav._trace`、`nav._key/<slot>`），兩個網頁的「已要求」與被拒清單都以它為鍵；送給 agent 的請求由 `tapRequest` 轉成 `{trace: nav}` / `{key: "nav/<slot>"}`
  - 綁定選單是工具列的 `<select>`，第一項為「Not bound to an instance」（沒有開著的圖用到本檔時為「No open graph runs this tree」）；選單、問題標記與執行資料在圖 session 檢查完、圖文字改變、圖關閉時重算；圖關閉時丟掉已收到的樣本
  - **與 L6 不同處（已確認 2026-11-11：維持框的時鐘讀數）**：鍵的 stamp 顯示為框的時鐘讀數（秒，三位小數），不是「距今多久」：框的時鐘可能是模擬時間，編輯器無從得知它的「現在」
  - 鍵的值寫在鍵節點下方的列距內（鍵節點高度固定，排版不變）；鍵表的收合狀態存在 webview 的 `getState` / `setState`
  - **K4 未做的部分在此補上**：圖 session 的 check 改用 `--stdin-files`，帶入本專案 `graphs/` 下所有開著的樹檔文字（存了沒存都帶）；任何樹檔文件改變時，同專案開著的圖重跑 check；check 期間樹檔又改了則丟棄這次結果（改變本身會再觸發一次）
  - 測試：C++ `test_bt_exec.cpp`（plan 的 `aliases`、`files`）、`test_behavior.cpp` 加 `subtree_keys_have_aliases`（統計的 `aliases` / `files`、以子樹寫法開鍵的 tap 與載入時檢查；macOS 沒有 ROS，`fw/int32` 無法 tap，只驗證找得到鍵）；`unit_tree.ts` 加 4 例（共 93 例）；`tree.test.ts` 加 2 例（共 13 例：從大圖綁定、顏色 / 淡色 / 小點、鍵表、面板數字、橫幅、分頁標題、雙擊 SubTree 綁定子實例、框結束收掉；大圖 trace 開關、資料視圖鍵的 tap 與被拒原因）。整合測試直接呼叫 `GraphSession.liveSample` / `keepLive` 並替換 `agent.request`，沒有經過真的 agent；真實執行在 S6e 以 `test_editor.sh` 驗收
- **大圖、palette、XML（S6e 定案 2026-11-10）**：
  - **大圖 palette 的 tree 組**（E1）：palette 多一組「tree」，列專案 `graphs/` 下所有 `*.tree.yaml`（子樹檔也列：任何樹檔都能當根，框架不猜），以 FileSystemWatcher 跟著新增與刪除，不等 manifest。拖入寫 `<名稱>: { tree: <相對 graphs/ 的路徑> }`，名稱預設為檔名去掉 `.tree.yaml`，重名時用 `freshName`
  - **tree block 的埠**（E2，K10）：`parseGraph`（impact CRITICAL）只加不改：選用參數 `trees: TreeInfo[] = []`，`kind` 多 `"tree"`，`type` 為樹檔路徑。輸入取自 `inputs`（`mode` 對應 trigger，`GraphPort.trigger` 加 `"wake"`）、資源取自 `resources`、輸出取自 `outputs` 再加內建 `status`（`fw/BtStatus`）；推不出的型別（空字串）為 `null`。樹檔不在 check 結果裡時照舊畫成沒有埠的 block，tree block 不標「manifest 沒有」。**Replace**：tree block 可以被換，樹檔也是候選（樹換樹、樹與 algorithm 互換），候選樹檔的埠以 `fw check --json --tree <檔>` 取得，比對規則同 §4.9；改檔只改那一行（`algorithm: X` ↔ `tree: Y`）
  - **tree block 的標題**（E3）：名稱旁有樹的圖示；執行中外框色為根的狀態（同樹分頁 L3 的顏色），RUNNING 時顯示 `RUNNING 3.2 s`（`root_running_ns`：框時鐘上的一段長度，不是距今多久）
  - **匯入 XML**（E4，K13）：命令 `fw: Import BehaviorTree.CPP XML...`：選 XML 檔 → QuickPick 選 `graphs/` 或其下的資料夾 → `fw bt import --json`。目標已存在時 C++ 的 `report_json` 加結構化欄位 `exist: [...]`（不比對錯誤文字），編輯器詢問「覆寫這 N 個檔？」再加 `--force` 重跑。成功時通知「匯入 N 個樹檔」附「開啟」按鈕；errors、warnings、dropped、需要 scaffold 的 leaf 寫到 Output 頻道「fw」
  - **匯出 XML**（E5，K13）：命令 `fw: Export as BehaviorTree.CPP XML`，在樹分頁標題列「…」與命令面板；存檔對話框預設同資料夾的 `<名稱>.xml`；文件有未存改動時比照匯出 launch 檔先要求存檔（`fw bt export` 讀磁碟）；成功時通知路徑，失敗時通知並把錯誤寫到 Output
  - **真實執行**（E6）：`test_editor.sh` 的 e2e 加一張含 tree block 的圖，真的 `fw launch`，樹分頁綁到實例，等到節點上色、鍵出現值，並經真的 agent 開 trace tap 與鍵 tap（S6d 只以替換的 `agent.request` 驗證）；BT leaf 用 `fw_sample_ros` 中可 tap 型別的鍵
  - **測試**（E7）：unit（`parseGraph` 的 tree 埠與 `status`、沒有結果時沒有埠、palette 的樹檔清單、含樹檔的 Replace 候選）；整合（palette 拖入 tree、tree block 的埠可接線、標題的狀態與 RUNNING 秒數、Replace 成樹、匯入含已存在時詢問覆寫、匯出；對話框以測試用的 hook 替換）；C++ `fw bt import --json` 的 `exist`
  - **實作時補定（S6e）**：
    - e2e 的樹用 `fw_sample_ros` 既有的 `pose_ok`（輸入 `PoseStamped`），不新增 BT leaf；資料來自 `pose_burst`（20 筆後 EOS）
    - 候選樹檔的埠型別推不出（`null`）時比照泛型埠略過不比，由 `fw check` 報告；讀不到的樹檔列為不相容並附 `fw check` 的原因。Replace 仍需要 manifest（沒有時照舊提示）
    - `addBlock` 寫入的 `type` 一律以 YAML 純量規則加引號（樹檔路徑含 `/`、`.`）
    - 匯入的專案：前景是 fw 分頁時用它的專案；否則取含 `package.xml` 的工作區資料夾（多個時讓使用者選），沒有時通知並結束。目標資料夾不存在時建立
    - 根的 `root` 是「目前」的狀態，一輪跑完就回到 IDLE；因此大圖 tree block 比照樹分頁 L3，名稱右側多一個小點標根的 `last_result`（尚未 tick 過不畫）
    - e2e 發現 T2 的缺口：停止 tick 的樹拿不到新快照。改為閒置時排只產生快照的工作項（見 T2），C++ 測試 `snapshots_of_idle_and_busy_trees`（EOS 後仍看到 3 輪；tick 中被要求時仍由該 tick 結束時產生），既有兩例改為「要求 → 等閒置 → 讀」
- **M8 收尾（2026-11-11）**：
  - 自行審查 container 的 behavior block 排程（`BehaviorRt`、`ask_snapshot`、`halt_running_trees`、restart），修兩處並行問題：(1) EOS：`eval_block` 確認 `running == 0` 後放開鎖才由 `begin_finish` 取得 block，空窗內 T2 的快照工作項（或一般 block 的 claim）可能拿走 block，與 EOS 的 halt 同時碰同一棵樹；改為放開鎖前就設 `finishing`，`ask_snapshot` 不在 `finishing` 且未 `ended` 時排工作項。(2) `restart_instance` 不持 `b.mu` 換掉 `bt->exec`，計時器執行緒、`claim` 的 `has_handlers`、`ask_snapshot` 持鎖或不持 block 讀它；改為只經 `set_exec` 在 `b.mu` 下替換（舊的在鎖外銷毀），`halt_running_trees` 與 `ask_snapshot` 在鎖內、確認沒人持有 block 後才讀 `exec`。執行器本身（`bt_exec`）只在持有 block 時被碰，統計只走 atomic，沒有發現問題
  - Z2 的 BT.CPP 實測（`tests/bt_cpp_load.cpp` + `tests/check_bt_cpp_interop.py`，測試 `bt_cpp_interop`，有 `behaviortree_cpp` 時才建；`docker/Dockerfile` 加 `ros-humble-behaviortree-cpp`，4.10.0）：fw 匯出的樹（含每種內建節點、SubTree remap、manifest 的 leaf 與 TreeNodesModel）BT.CPP 能建樹並 tick 到 SUCCESS；BT.CPP 4.10.0 `examples/` 的 XML（`tests/bt_cpp_examples/`，附 MIT LICENSE）14 份能匯入、再匯出、再被 BT.CPP 建樹，主樹結果與原檔相同；另 9 份依 Y1 拒絕，各驗證訊息。葉節點以替代實作（回 SUCCESS、埠不限型別）代替
  - **實測發現、待決**（已寫進 usage.md §12 與 api_guide 13.8）：(a) **已修（2026-11-11）**：BT.CPP 4.10 不接受 `<BehaviorTree>` / `<SubTree>` 的 ID 含 `/`（亦禁 `.`、`:` 等），W2 對子資料夾樹檔的 ID（`common/approach`）匯出後 BT.CPP 讀不進 → W2 改為 `/` 寫成 `__`（`common__approach`）。(b) **已修（2026-11-11）**：BT.CPP 在只有一棵樹時允許 `<BehaviorTree>` 不寫 ID，fw 匯入要求 ID，官方範例 4 份因此被拒 → W5
  - 文件：`api_guide.md` 新增第 13 章（行為樹，範例在 `fw-humble:0.1.0` 實際建置執行），原 13–16 章改為 14–17；usage.md §12 刪除「樹分頁尚未實作」、加 Groot2 註解未驗證與 (a)(b)；`editor/test/manual/README.md` 加「M8 S6：樹分頁」與 `23_tree` 圖
  - 驗證（審查修正之後）：macOS ctest 107/107、TSan 107/107、Linux fwdev 130/130（含 `bt_cpp_interop`）、`test_editor.sh` e2e 7/7、editor unit 100/100；基底映像與 `.vsix` 重建，`accept_base.sh` ACCEPTED；`fw-dev:humble` 以新的 Dockerfile 重建
  - 結案後（2026-11-11）：(1) 實際 devcontainer 中樹分頁全黑：`editor/.vscodeignore` 是允許清單，漏了 `dist/tree.js` / `dist/tree.css`（VS Code 測試從原始碼跑，所以沒抓到）；已補，`docker/build_base.sh` 另檢查每個 `dist/*.js|css` 都在 `.vsix` 內。(2) 樹分頁工具列的 error / warning 數改為按鈕，展開逐條清單（同大圖，不列 info、不顯示行號）；點一列選取並聚焦它指到的卡片（歸屬與卡片上的標記相同），資料視圖另選取它指到的鍵。(3) 實機偶發的點擊延遲與拖曳黑屏列入 §8「可能的 bug」P1、P2
  - 收尾時發現、不屬 M8 的既有問題（待決）：(c) **已修（2026-11-11）**：用舊標頭建置的 plugin（ABI 7）被載入時 segfault，不是被 ABI 檢查拒絕：`Registry::add(BlockDescriptor)` 的符號名稱不隨 ABI 變，跨版面的結構以值傳入，比對 tag 前就已是未定義行為。修法：ABI 錨點符號（§5 ABI）。原提案為把 fw 型別放進 `inline namespace abi_v<N>`，實作時改用錨點：效果相同（版本不符的庫在 dlopen 即失敗，其程式碼一行都不執行），但只動 `descriptor.hpp` / `registry.cpp` / `loader.cpp`，不必改 99 個檔的命名空間，也不影響使用者自行前向宣告 fw 型別。限制：已建好的 ABI 8 以前的 plugin 沒有錨點引用，仍會在這次升級時當一次；之後每次升 ABI 都受保護。回歸測試：`test_loader` `older_abi_library_rejected_at_load`（引用 `fw_abi_v7` 的 plugin：載入失敗、未註冊、訊息含「built against fw ABI 7」）；(d) **已修（2026-11-11）**：`fw_container` 內層行程在 SIGINT 停止時偶發 SIGABRT / SIGSEGV（`check_fw_container.py` 在負載下約 1/10，舊程式碼亦同；core：`malloc_consolidate` 於 `~DomainParticipantFactory`，rmw listener thread 仍在 `__rmw_wait`）。根因是 `BoxNode::close_remote` 清掉 `ins_` / `ros_ins_` 前沒先放掉 subscription：callback 抓著自己的 In、In 握著 subscription，兩者互相留住，連帶 rmw node 與 DDS participant 活到行程結束，exit 時才由 Fast DDS 的靜態解構刪除，與仍在跑的 listener thread 相撞；被留下的 subscription 也仍在收訊息（cleanup 後再 configure 會多一份）。修法：`close_remote` 先 `in->sub.reset()`（正在跑的 callback 由 executor 持有 subscription，跑完才放）。另查到 rclcpp Humble 的 `GraphListener`（Context 的 sub-context）以 `GuardCondition` 反握 Context，Context 本身永不 fini，故「自建 Context」無效、未採用；participant 跟著最後一個 rmw node 刪除，不需 Context fini。回歸測試：`test_ros_boxes` `receiver_lifecycle`（cleanup 後 topic 無訂閱者）、`test_ros_boundary` `external_topics_end_to_end`（shutdown 後外部 publisher 無訂閱者），舊程式兩者皆失敗；負載下 `fw_container` 200/200。另：驗證時 `fw_launch` 偶發只列出一個框（未查明根因），測試改為自己的 `XDG_RUNTIME_DIR` + `FW_AGENT_BIN`（同 `fw_supervise` 的教訓），並在 15 s 內重新 subscribe 到兩個框都出現；`fw_job` 偶發卡住為 main 上既有的 EOS 競態，修法見 §4.3 job 的跨框起跑
- **步驟**：S6a C++（K4、K5、K9 的 manifest）→ S6b 樹分頁與控制視圖（K1、K7）→ S6c 資料視圖（K8）→ S6d 執行中的顯示與 tap（K2、K3、K11、K12）→ S6e 大圖、palette、XML（K9、K10、K13）
- **新增節點寫明名稱**（K6）：從 palette 新增的節點寫 `name: <種類>`，已被占用時取最小的未用編號（`MoveTo_2`、`MoveTo_3`…），之後不重新編號（同大圖寫入 `not_1`）；可雙擊改名。名稱若隱含，在前面插入同種類節點會讓後面的節點靜默改名，使 `taps:`、版面檔、統計對應與 XML 的 `name` 指錯節點。不用 UUID：名稱用在統計、log、tap topic 與 XML，須可讀；寫明的名稱已唯一（載入時檢查）且不隨位置改變。手寫樹檔省略 `name:` 時照舊依前序自動編號

#### 範例：ORB-SLAM3 的 Tracking

前提：Atlas 是 COW 型別（`FW_COW_TYPE`）、資源設為 `versioned`。改寫 Atlas 的評估與步驟見附錄 E。

原版 `Tracking::Track()`（`src/Tracking.cc:1794` 起）以 `mState` 在 NOT_INITIALIZED / OK / RECENTLY_LOST / LOST 之間切換，整段持有 `mMutexMapUpdate`。stereo-inertial 模式下，RECENTLY_LOST 不做重新定位，只用 `PredictStateIMU()` 推估再試 `TrackLocalMap()`，最多 5 秒；LOST 時地圖少於 10 個 keyframe 就重置目前的地圖，否則在 Atlas 開新地圖。

```text
Sequence (root)                                      ← tick once per matched frame + preint pair
├─ Fallback
│  ├─ Inverter ─ Condition NeedsMapRestart           ← imu_bad, stamp going backwards, gap > 1 s
│  └─ Action    RestartMap                           ← writes atlas: reset the active map or create a new one
└─ Switch4 (variable: {track_state}; 5th child = default)
   ├─ NOT_INITIALIZED → Action StereoInitialization  ← writes atlas: first keyframe; track_state = OK
   ├─ OK →
   │   Fallback
   │   ├─ Sequence
   │   │  ├─ Fallback
   │   │  │  ├─ Sequence [Condition HasVelocity, Action TrackWithMotionModel]
   │   │  │  └─ Action TrackReferenceKeyFrame
   │   │  ├─ Action TrackLocalMap
   │   │  └─ Action FinishFrame                       ← velocity, NeedNewKeyFrame → new_kf, last_frame, pose
   │   └─ Action MarkLost                            ← > 10 KF: RECENTLY_LOST and lost_since, else LOST
   ├─ RECENTLY_LOST →
   │   Fallback
   │   ├─ Sequence [Condition LostFor(< 5s), PredictStateIMU, TrackLocalMap, FinishFrame,
   │   │            SetBlackboard(track_state = OK)]
   │   └─ SetBlackboard(track_state = LOST)
   ├─ LOST → Action RestartMap
   └─ default → AlwaysFailure                       ← unreachable: all four states listed
```

- **對外介面**：sync 組 `frame` + `preint`；latest 的 `vocab`、`cam`、`lm_done`、`imu_bad`；資源 `atlas`（versioned）。輸出 `pose`、`state`、`new_kf`。和教學的 `Tracking` block 埠相同，大圖上可直接替換
- **內部鍵**：`track_state`（`FW_ENUM`，初值 NOT_INITIALIZED）、`last_frame`、`velocity`、`lost_since`、`ref_kf`；`current`（這一幀的位姿與配對）以 `fw::InOut` 在 `TrackWithMotionModel` → `TrackLocalMap` → `FinishFrame` 之間傳遞，不複製
- **用到的規則**：每個 tick 固定一個 Atlas 版本，`TrackWithMotionModel` 找到的 map point 到 `TrackLocalMap` 時一定還在；`StereoInitialization`、`RestartMap` 直接寫 Atlas，同一個 tick 後面的 leaf 看得到；`LostFor` 比較 `frame` 的 stamp 與 `lost_since`
- **效果**：「先試 motion model，不行再試 reference keyframe，再不行就判定遺失」成為看得見的 Fallback；每個 leaf 有自己的統計與 tap；之後加 localization-only 模式只要多一個 latest 輸入和一個 `IfThenElse` 分支
- **限制**：`Track()` 本質上是跨幀的狀態機，BT 擅長的是同一幀內依序嘗試、失敗就退回。狀態轉移仍由 leaf 寫 `track_state`（如 `MarkLost`），`Switch` 只讓分派看得見
- 同樣適合改成行為樹的還有 LocalMapping 的 IMU 初始化階段（約 2 s、5 s、15 s 的三次 visual-inertial BA）與 LoopClosing 的分支（同一張地圖的迴路 / 不同地圖的合併）。ORB 抽取、雙目匹配、預積分、local BA、`map_export` 是連續的資料流，留在大圖

---

## 5. 橫切關注點

- **生命週期**：每個行程框（`fw_container`）為 ROS 2 Lifecycle Node（configure → activate → deactivate → shutdown），統一處理參數載入失敗、感測器斷線；框內 block 經描述子收到對應回呼
- **生命週期語意**：
  - **deactivate 是正常停止，已進框的資料完整處理**：停止 driver、計時器與 `ros_service_in` 接收新請求 → 整個行程框排空（§4.3「資料的狀態」）→ 呼叫 `ON_DEACTIVATE`。停止源頭（含等待進行中的外部送入）、driver join 與排空合計受行程框 `stop_timeout` 限制（預設 5 s）；含長時間處理函式（全域 BA、最終優化）的行程框應自行調大
  - deactivate → activate：佇列已在排空時處理完；block 內部狀態與 `latest` 值保留，跨框的 latest 於 activate 時重新取得上游最後一筆（§4.3）；排空後仍被提供者持有的 `Responder` 失效（其呼叫者已收到逾時），activate 後不會收到舊呼叫的回應
    - 文件說明：保留的狀態可能已過時（如 ESKF 的上一筆時間、追蹤中的目標）；對時間敏感的演算法應宣告 `ON_ACTIVATE` 自行重置
  - **activate 順序**：filesystem 資料來源中已有初值者（「保證初值」的來源必定有，`state://` 有檔案時也有）先送出所有初值，再啟動 driver 執行緒與 `PERIOD` / `ON_PERIOD` 計時；block 第一次執行時這些值必定已到位
  - cleanup → configure（**乾淨重啟**）：框架銷毀所有 block 實例、共享資源、佇列與 `latest` 值，join 所有 driver 執行緒後重新建立，保證不殘留前一次的狀態
  - 同一行程內無法保證乾淨的情況，改為重啟整個行程（由 `fw_container` 外層重新啟動內層，見下方「行程框監看」）：停止源頭（含等待進行中的外部送入）、driver join 與排空未在 `stop_timeout` 內完成（執行緒無法強制終止；這是唯一會丟失已進框資料的停止方式，屬異常。tap 未錄完而丟棄的是觀測紀錄，不算已進框資料，也不會因此重啟，§4.10），或 block 宣告 `OPTIONS(RESTART_PROCESS)`（使用了無法由框架清除的全域 / static 狀態）
- **行程框崩潰**（段錯誤、被系統終止）：`fw_container` 外層監看內層，處理方式由圖描述檔逐框設定，預設只回報、不自動重啟；要自動重啟時，由使用者明確設計退避與上限：

  ```yaml
  boxes:
    vo:     { on_crash: report }                                         # 預設：回報 error，不重啟
    fusion: { on_crash: restart, restart_backoff: 2s, max_restarts: 3, restart_window: 10m }
  ```

  - 重啟走乾淨啟動流程（configure → activate），不保留崩潰前的狀態；需要接續的狀態由演算法寫入 `state://`（§4.8）
  - 超過上限即停止重啟並回報 error；其他行程框不受影響，收到它資料的 trigger 埠若設了 `input_timeout`，逾時即轉為 degraded
  - `mode: job` 下任一行程框崩潰且不再重啟時，整個 job 以失敗結束（非零結束碼），不會無限等待它的 EOS
  - **行程框監看**（M4 S8 定案，X1–X6）：
    - `fw_container` 分兩層：外層不初始化 ROS，以 fork + exec 執行同一支程式的內層（`--child`），轉送 SIGINT / SIGTERM，依 `on_crash` 重啟內層，並以內層的結束碼結束。外層被 SIGKILL 時內層一併結束：兩者以 socketpair 相連，內層讀到斷線即照 SIGTERM 正常停止（實作時決定：兩平台同一機制，不用 Linux 的 `PR_SET_PDEATHSIG`）
    - **崩潰**：內層被訊號終止，或以 0 / 1 / 3 / 4 以外的碼結束。結束碼 1（載入、啟動錯誤）不重啟（重啟也會再錯）
    - `on_crash: restart`：每次重啟前等固定的 `restart_backoff`（必填，不做指數退避）；`restart_window` 內超過 `max_restarts` 次即停止重啟，外層以結束碼 5 結束（寫入 `FW_LAUNCH_STATUS`，`fw launch` 與 job 模式因此看得出失敗）。實作時決定：`on_crash: report` 的崩潰同樣以結束碼 5 結束；退避中收到停止訊號即不再重啟，結束碼 5
    - 重啟後回到崩潰前最後一個穩定狀態（unconfigured / inactive / active，內層每次轉換後經 pipe 告知外層），由外層要求內層走到該狀態；`--autostart` 只影響第一次啟動
    - 結束碼 3（`stop_timeout` 內停不下來）：整體停止（收到 SIGINT / SIGTERM）時不重啟、照常結束；外部經 Lifecycle 要求的 deactivate 時一律重啟並回到 inactive，不受 `on_crash` 與上限影響（屬 §5 生命週期語意，不是崩潰處理）。文件說明：此時 deactivate 原本保留的 block 狀態不會保留
    - `RESTART_PROCESS`：含宣告它的 block 的框收到 cleanup 時內層以結束碼 3 結束，外層重啟後停在 unconfigured，外部再照常 configure。文件說明：重啟期間 Lifecycle service 短暫消失
- **block 健康狀態**：每個 block 有 `ok / degraded / error` 狀態，來源為框架自動偵測（各來源見下方「依來源記錄」與「自動偵測」）與 block 主動回報（`ctx.report(degraded, "imu timeout")`）。框架不猜測，出錯時的處理由圖描述檔逐 block 設定：

  ```yaml
  imu:      { driver: imu, on_error: restart, restart_backoff: 2s }  # 重新執行 run()
  tracking: { algorithm: tracking, on_error: stop_box }              # 整框轉入 error
  export:   { algorithm: map_export, on_error: report }              # 只回報（預設）
  fusion:   { algorithm: ekf, input_timeout: { imu: 50ms } }         # 50 ms 沒有 IMU 即 degraded
  ```

  - **依來源記錄**，block 的狀態為各來源中最差者，每個來源只清除自己：`report`（`ctx.report`）、`exceptions`、`driver`、`lifecycle`、`input`（`input_timeout`）、`ros`（QoS 不相容、`zero_stamp`、外部 service 未就緒）。統計列出狀態與每個非 ok 的來源及訊息；狀態改變時寫一次日誌
  - **自動偵測**：
    - 處理函式拋出例外 → degraded（「上個統計視窗內 N 次例外，最後一次：…」），一個完整統計視窗沒有例外即恢復。框架不設例外次數門檻（那是替使用者猜）：認為某種例外代表 block 已壞時，由使用者捕捉後 `ctx.report(error)`（文件說明）
    - driver 未呼叫 `ctx.eos()` 即返回 `run()` 或拋出例外 → error
    - `ON_DEACTIVATE` / `ON_CLEANUP` 拋出例外 → error（下次 `ON_CONFIGURE` 成功後恢復）
    - `input_timeout`（逐埠，只能設在 trigger / sync 埠）：activate 起、每筆資料到達時重新計時，超過即 degraded，資料到達即恢復；用 ROS 時鐘（重播暫停或放慢時不誤報）。該埠收到 EOS 或 block 已結束後停止計時，已逾時的 `input` 來源隨之清除（上游正常結束不是異常）
    - deadline 仍為後期項目（§8）
  - **對外**：行程框把健康狀態發布到 ROS 標準的 `/diagnostics`（`diagnostic_msgs/DiagnosticArray`，每個 block 一筆，ok / degraded / error 對應 OK / WARN / ERROR，附各非 ok 來源），狀態改變時立即發布、平時每秒一次；`rqt_robot_monitor` 等工具可直接顯示
  - **`on_error`** 在 block 進入 error 時觸發（degraded 不觸發）：
    - `report`（預設）：只回報
    - `stop_box`：整框自行 deactivate（正常停止、排空），停在 inactive、框的健康狀態為 error，`fw_container` 不結束（可由 Lifecycle 狀態與統計看出原因，外部可再啟用）；`mode: job` 以非零結束碼結束。stop 是處理已知問題的正常流程，與崩潰（`on_crash`）分開
    - `restart`：必須同時設 `restart_backoff`（載入錯誤，框架不替使用者決定等待時間）；選填 `max_restarts`、`restart_window`（同 `on_crash`；未設則不設上限，每次之間有退避），超過上限即停止重啟並維持 error。只在框 active 時進行
      - driver：退避後由新的 driver 執行緒重新執行 `run()`；deactivate 時取消（停止源頭）
      - algorithm：block 不再領取新工作（資料照常排隊）→ 退避 → 等目前的處理函式與其輸出結束（R4）→ 在 worker 上依序呼叫舊實例 `ON_DEACTIVATE`、`ON_CLEANUP`（例外只記錄）、解構，建構新實例、`ON_CONFIGURE`、`ON_ACTIVATE`（失敗算一次失敗的重啟，退避後再試）→ 清除舊實例的 `report` / `exceptions` / `lifecycle` 來源、恢復領取。重啟期間與處理函式互斥（佔住 block）。從決定重啟到完成計入「進行中的工作」，排空與 `lossless` 會等它
      - 保留：輸入佇列、latest 值、統計（另計 `restarts` 與 `restart_time`）、`fw::parallel_for` 的池；尚未被取走的請求留給新實例。舊實例持有的 `Responder` 解構時為 abandoned；舊實例發出的呼叫以實例世代辨識，其回應照常結算狀態與 `MAX_INFLIGHT`，但不交給新實例，計入 `orphaned`（回應佇列中舊世代的項目一併清除並計入）
      - deactivate 時尚在退避的重啟立即執行（跳過剩餘退避，排空由新實例處理；退避是為了避免執行中反覆空轉，停止時不需要）。重啟失敗而沒有實例時資料不被領取，依排空的「其餘受阻資料」丟棄並計數
      - 等目前的處理函式超過 `stop_timeout` 仍未結束即放棄這次重啟、之後不再嘗試、維持 error，提示只能重啟整個行程（`fw_container` 外層，§5）；卡住的處理函式若最後返回，block 以舊實例繼續
      - 恢復時佇列中項目的可執行起點重設為恢復當下，跨處理函式阻塞偵測不會把重啟時間算成被其他處理函式阻擋（等待時間統計因此不含重啟時間，文件說明）；重啟時不做 configure 時的執行緒偵測（其他 block 同時在執行，差值無法歸屬），由執行中的整體檢查涵蓋
      - 載入錯誤：宣告 `RESTART_PROCESS` 的 block（行程內重建不乾淨；cleanup 時整個行程重啟，見「行程框監看」）與 ROS 邊界 block（沒有實例）設 `restart`
- **可觀測性**：內部資料經輸出埠的 tap 可錄製為 mcap，形成「錄製 → 重播 → 除錯」閉環（重現輸入資料，不保證確定性）
- **執行統計**：計數器與直方圖以 atomic 更新（寫入在排程器既有的 block 鎖內，不另加鎖），讀取統計不取排程器的鎖，控制通道讀取不會延後排程；預設佇列會丟資料，統計讓丟棄不再無聲無息。內容：
  - 每個輸入埠：收到筆數、佇列溢出、排空丟棄；**等待時間**（可執行 → 開始執行，實際時間，即排程器造成的延遲）與**受阻時間**（到達 → 可執行，只計等過 latest 的資料），兩者分開
  - 每個輸出埠：送出筆數、**資料年齡**（送出時的 ROS 時鐘 − 信封時間戳記），包含框架之前的感測器與 driver 延遲；只在實際時間且時鐘與時間戳記同步時有意義，時間戳記被演算法覆寫、`Msg<T>` 轉送、`PERIOD` 輸出時意義不同（文件說明）；時間戳記晚於 ROS 時鐘時另計次數，不計入年齡；`lossless` 重播時不計（M3）
  - 每個處理函式：呼叫次數、例外次數、執行時間、合併與排空丟棄的 `PERIOD` 觸發
  - 每個 `CALLS` 埠：送出筆數、各種回應結果的次數、遲到的回應；每個 `SERVES` 埠：逾時後才輪到、未執行的請求
  - 跨框：每個跨框輸出的送出筆數、序列化失敗次數、序列化時間與序列化大小（總量、最大值）；每條跨框連線的收到筆數、傳輸遺失（序號缺口）、依原因的拒收（`not_active` 即 deactivate 期間拒收、`type_mismatch`）、反序列化失敗次數
  - 延遲以固定大小的對數直方圖統計平均、p95、最大值（解析度約 12%，記憶體固定）；樣本少於 20 筆時 p95 即最大值，顯示時附樣本數
  - **框架主動丟棄的資料一律依原因計入**：佇列溢出、sync 未配對、排空時的受阻資料、遲到的回應、逾時後才輪到的請求。編輯器將其標示於連線與 block 上
- **拆分粒度指引**（說明文件）：緊耦合的估測器（如 FAST-LIVO2 的 ESIKF，每幀共用完整狀態與地圖）做成單一 block，地圖為私有狀態；只在能帶來並行、重用、可觀測性或行程隔離時才拆分。**例外：高頻輸出與慢速計算不可放在同一 block**（如 IMU 傳播與 40 ms 的滑動視窗優化），否則高頻輸出被不重入擋住；拆成兩個 block，傳播端以 `latest` 讀取最新狀態。框架會以跨處理函式阻塞偵測（§4.3）提示。範例專案比文件更有說服力，以 ORB-SLAM3、LeGO-LOAM、FAST-LIVO2 範本示範
- **發布形式**：框架以 **installed package** 發布（例如 `.deb`，安裝至 `/opt/fw`，提供 arm64 與 amd64 兩種架構），使用者看不到也不需要框架原始碼。內容包含 header、函式庫、CMake config（`find_package(fw)`）、`fw` CLI（`new` / `manifest` / `editor` / `launch` / `params` / `data`）、`fw_container` 執行檔、內建 block 與 filesystem plugin。使用者專案以 `fw new <name>` 產生骨架，專案內不含任何框架檔案
  - **安裝內容**（M3）：套件 `fw-humble`（版本同 `project(fw VERSION)`，架構隨建置機器），全部裝在 `/opt/fw`：`bin/fw`、`bin/fw_container`、`lib/`（`libfw_core` 等，RPATH 指向 `/opt/fw/lib`）、`include/fw/`、`share/fw/cmake/`（`find_package(fw)` 匯入 `fw::core` / `fw::ros` / `fw::tf` / `fw::image` / `fw::fw`（CLI）並提供 `fw_add_blocks()`）、內建 block（以 ament index `fw_blocks` 登記，manifest 於打包時產生）、`fw_msgs`（跨框信封與 EOS 狀態，同一前綴）與 `setup.bash`。不寫入 `/opt/ros`，移除套件後 `/opt/fw` 不留檔案
  - **環境**：`source /opt/ros/humble/setup.bash && source /opt/fw/setup.bash`，再 source 專案的 `install/setup.bash`。`setup.bash` 只在前面加上 `PATH`、`LD_LIBRARY_PATH`、`AMENT_PREFIX_PATH`、`CMAKE_PREFIX_PATH`（與 `fw_msgs` 的 Python 路徑），重複 source 不重複加入；`ROS_DISTRO` 不是 `humble` 時報錯。同一內容另裝為 `local_setup.bash`（colcon 依 `AMENT_PREFIX_PATH` 找各前綴的 `local_setup.*`）
  - **相依**：`ros-humble-ros-base` 與 `dpkg-shlibdeps` 由 ELF 推出的系統函式庫套件。以 `cmake --install` 安裝至暫存目錄後由 `dpkg-deb` 打包（`docker/package.sh`）；arm64 / amd64 各在該架構的 `fw-dev:humble` 中建置
  - **驗收**（`docker/accept.sh`）：乾淨的 `ros:humble-ros-base` 容器（無框架原始碼）→ `apt install` 套件 → `fw new demo` → colcon 建置 → `fw check` 兩張範例圖 → `fw launch` 服務範例（以背景工作啟動，SIGINT 被 shell 忽略的情況下送 SIGINT，30 秒內結束、結束碼 0）與 job 範例（自行結束，結束碼 0）→ `apt remove` 後 `/opt/fw` 不留執行檔
  - **連結**：ament 的 `<pkg>_LIBRARIES` 會重複列出同一批型別支援函式庫，GNU ld 因此連結數分鐘；框架與 `fw_add_blocks()` 連結前先去除重複（不影響執行效能）
- **`fw new <name> [--path <dir>]`**：在 `<dir>/<name>`（預設目前資料夾）產生 ament_cmake package：`package.xml`（相依 `fw`）、`CMakeLists.txt`（`find_package(fw)` + `fw_add_blocks()`）、`.gitignore`、範例 driver `drivers/example_count/`（數到 20 後 `eos()`）與 `drivers/example_pulse/`（每 500 ms 一筆直到停止）、範例 algorithm `algorithms/example/`（`ExamplePrint`，`ON_EOS` 印出筆數）、`graphs/example.graph.yaml`（service）與 `graphs/example_job.graph.yaml`（job），以及空的 `types/`、`params/`、`config/`、`bags/`；M6 起另有 `.devcontainer/`（§4.9）。名稱須為合法 ROS package 名稱；目標資料夾存在且不是空的時不寫入任何檔案（結束碼 1）
- **專案結構**（使用者不指定任何路徑，只依下列規則放置；不另設專案設定檔）：
  - 專案是一個 ament_cmake package，由 `fw new <name>` 產生 `package.xml` 與 `CMakeLists.txt`（`find_package(fw)` + `fw_add_blocks()`）
  - 程式碼放在固定資料夾，`fw_add_blocks()` 不帶參數自動收集，新增檔案不需改 CMake；其他資料夾不收集：`drivers/<name>/`（資料夾名稱即 driver 名稱）、`algorithms/`（子資料夾自由，block 名稱來自註冊巨集）、`types/`、`params/`、`filesystem/plugins/`
  - 資料 URI 前綴對應固定資料夾（前綴即資料夾名稱，§4.8：`config://` → `config/`、`bags://` → `bags/`）；大型資料放在其他磁碟時以 symlink 放進對應資料夾，框架不提供路徑設定（M4 確認）
  - 圖描述檔放在 `graphs/`，副檔名 `*.graph.yaml`。**執行時的專案根目錄**＝從圖描述檔往上找到的第一個 `package.xml` 所在資料夾；資料 URI 相對它解析，參數存檔（§4.8）寫回的也是這裡的 YAML，不是 install 目錄的複本。`fw_container` 啟動時依圖的位置自行推出，launch 檔不另外記錄
  - 以 colcon 建置，執行前 source `install/setup.bash`（ROS 標準流程）
  - **block 函式庫的定位**：`fw_add_blocks()` 建出 `.so` 並安裝至 `lib/<pkg>/`、產生該 package 的 manifest（`share/<pkg>/fw_manifest.json`）、在 ament index 登記資源類型 `fw_blocks`。`fw_container` 從 ament index 找出所有登記的 package，依 manifest 只載入圖中用到的 block 所在的 `.so`（載入時檢查作用於整張圖）。找不到 block 時報錯並列出搜尋過的 package；同名 block 出現在兩個 package 時報錯；`dlopen` 後該 `.so` 未註冊 manifest 所列的 block（manifest 過期）時報錯並提示重新建置
  - block 可來自其他 fw package（同 workspace 或 underlay），block 名稱須全域唯一
  - 部署：把專案資料夾放到機器上（如 git clone）→ 建置 → source → `fw launch`，不需修改任何路徑
- **`fw` CLI**：單一 C++ 執行檔，功能為子命令（`manifest` 需 `dlopen` block，`launch` 與 `fw_container` 共用圖解析器與載入時檢查）。M3 實作 `manifest`、`check`、`launch`、`new`；`params`、`data` 隨 M4；`scaffold` 隨 M6（§4.9）；不提供 `fw editor`（編輯器是 VS Code extension，§4.9）
- **`fw_container`**：`fw_container --graph <file> --box <name> [--autostart] [--profile dev|prod]`（profile 見 §4.3「同機快速連線」，預設 dev）。讀圖並推出專案根目錄 → 依 ament index 與 manifest 載入全圖用到的 `.so` → 整張圖的載入時檢查（錯誤即以結束碼 1 離開）→ 建立 LifecycleNode（依 `use_sim_time`）→ 兩個 SingleThreadedExecutor，各一條執行緒（2026-11-17 起，見 §8「ROS 邊界的執行緒」）：控制執行緒跑節點的預設 callback group（生命週期與參數服務），資料執行緒跑其餘的 entity（共用一個 group）。兩條都由 `fw_container` 自己建立，全部建好才 configure，建好的時點是確定的、不靠逾時或計數；否則同時建立的執行緒會被 configure 時偵測算到 block 頭上。SIGINT / SIGTERM 時 deactivate → cleanup → shutdown，結束碼 0；deactivate 超過 `stop_timeout` 時結束碼 3（需重啟整個行程，§5 生命週期）。M4 S8 起分為外層（監看、重啟、轉送訊號）與內層（`--child`，實際的行程框），`on_crash` 停止重啟時結束碼 5（§5「行程框監看」）
- **`fw manifest`**（不帶參數）：依 `AMENT_PREFIX_PATH` 合併所有登記 `fw_blocks` 的 package，輸出 `{"fw_manifest": 1, "packages": [...]}`；同名 block 出現在兩個 package 時結束碼 1
- **`fw launch` 的停止**：`ros2 launch` 是 `fw launch` 的子行程（自己的行程群組），`fw launch` 收到 SIGINT / SIGTERM 時轉送給它；啟動它時把 SIGINT / SIGTERM 恢復為預設處理（shell 的背景工作、`nohup` 等繼承「忽略 SIGINT」，Python 的 `ros2 launch` 繼承後會忽略轉送的停止）
  - 2026-11-13 補定（長測發現）：`fw launch` 收到 SIGINT、SIGTERM、SIGHUP（終端機關閉、SSH 斷線）一律以 **SIGINT** 送給 `ros2 launch`：Humble 的 `ros2 launch` 只有 SIGINT 會依序停止子行程，收到 SIGTERM 會直接結束並留下所有框。啟動時 SIGHUP 已被忽略（`nohup`）則維持忽略。Linux 上以 fork + `prctl(PR_SET_PDEATHSIG, SIGINT)` + exec 啟動 `ros2 launch`，`fw launch` 被 SIGKILL 時圖也會停；macOS 無此機制，維持 `posix_spawn`。`fw_launch` 測試涵蓋 SIGTERM、SIGHUP、SIGKILL
- **`fw bt import <xml> <dir>` / `fw bt export <tree.yaml>`**（M8 S5）：BT.CPP XML 與樹檔互轉，規則見 §4.13「BT.CPP XML 互通」
- **`fw check <graph>`**：只做解析與整張圖的載入時檢查，不啟動；供 CI 與 `fw launch` 產生前使用。`fw check --json <graph>`（M6）輸出結構化診斷、可由 stdin 讀內容，供編輯器使用（§4.9）
- **行程框優先權**（`priority`）：
  - `nice: n`（-20–19，負值需權限）：一般排程中多分 CPU，仍會被其他程式中斷
  - `realtime: n`（SCHED_FIFO，1–99）：執行緒可執行時立即搶占所有一般程式，只有更高優先權的即時執行緒與硬體中斷能插隊（軟即時）；與 `nice` 擇一。選填 `cpus: [..]`（綁定核心，搭配開機參數 `isolcpus`，系統設定由文件說明）、`lock_memory: true`（`mlockall`，避免換頁）
  - 套用於 worker、driver、計時器與 executor 執行緒（executor 在已設定的執行緒上啟動，其執行緒繼承）；`fw::parallel_for` 池與 block 自開的執行緒自動繼承。tap、統計、控制通道與 DDS 內部執行緒維持一般排程
  - 沒有權限（無 `CAP_SYS_NICE` 或 rtprio 限額）時為載入錯誤，訊息說明開啟方式（`limits.conf` 的 `rtprio`、Docker 的 `--cap-add SYS_NICE --ulimit rtprio=99`）；不默默降級。macOS 不支援 `realtime`、`cpus`、`lock_memory`（載入錯誤），`nice` 可用
  - 框架不保證延遲上限（硬即時）：需 PREEMPT_RT 核心、處理路徑不配置記憶體、支援優先權繼承的鎖，與 DDS 延遲無關於框架；文件說明
  - **框架內 worker 不等待一般執行緒**：tap 佇列無鎖（§4.10）；閒置計數（靜止判定、tap 佇列）以 atomic 計數，歸零的一方不取鎖即通知，等待端以 2 ms 短逾時重新檢查補償漏接的通知；健康狀態由框內執行緒寫入（彼此互斥），統計讀取不取鎖（不可變快照，無讀取者時才釋放舊快照）。其餘共用的鎖只在生命週期轉換時取用
  - **框架改不了的影響**（文件說明；都不影響結果正確性，只影響延遲，或在 CPU 被占滿時影響其他執行緒）：
    - DDS：即時 worker 送出（跨框、ROS 輸出）時與 DDS 內部執行緒（一般排程）共用 DDS 的鎖，送出可能延遲。即時執行緒占滿 CPU 時，同一行程的 DDS 接收、tap、控制通道執行緒拿不到 CPU：外部輸入晚到，best_effort 連線可能丟資料（計入傳輸遺失），tap 佇列滿而丟棄（計數），統計推送延遲。建議以 `cpus` 把框綁在部分核心、留核心給其他執行緒；即時處理函式不可忙等。Linux 預設保留 5% CPU 給一般執行緒（RT throttling），關閉它時忙等的即時執行緒可能卡住整台機器。DDS 執行緒的優先權依 RMW 設定（Cyclone DDS 可設定；Humble 的 Fast DDS 2.6 不支援）
    - 日誌：寫日誌取 rcutils 的鎖並寫到 stdout。框架的警示同一件事只寫一次、之後計數；使用者在即時處理函式中頻繁寫日誌會造成延遲
    - 記憶體配置：malloc 內部的鎖、大塊配置時的 mmap 會造成延遲抖動；`lock_memory` 只避免換頁，不避免配置本身（硬即時待辦，§8）
- **`fw launch <graph> [-o <file>] [--profile dev|prod]`**：profile 預設 dev，寫入產生的 launch 檔作為 launch 參數 `profile` 的預設值（§4.3「同機快速連線」）。先做與 `fw check` 相同的檢查（有錯誤即停，不產生檔案），在圖旁產生 `<name>.launch.py`（`-o` 可指定位置），再以 `ros2 launch` 執行：作為子行程（在自己的行程群組，終端機的 Ctrl-C 由 `fw launch` 轉送一次），每個框結束時把結束碼寫入 `fw launch` 指定的檔案（`FW_LAUNCH_STATUS`），`fw launch` 以其中最大的結束碼結束（全部為 0 時為 0；`ros2 launch` 本身恆為 0，job 失敗時外層因此看得出來）。產生的檔案也可直接 `ros2 launch`（§4.9 正式部署）：各框的結束碼只見於 log，部署時的狀態由 `fw_agent` 掌握（M4）
  - 每個行程框一個 `ExecuteProcess`：`fw_container --graph <圖> --box <框> --autostart --graph-sha256 <雜湊>`。`fw_container` 由 PATH 找、圖以相對 launch 檔的路徑表示，不含絕對路徑，隨專案搬移仍可用
  - 停止等待依各框 `stop_timeout` 加餘裕設定（`ros2 launch` 預設 5 s 後即送 SIGTERM，會打斷正常的排空）；不設 respawn（崩潰重啟由 `fw_container` 外層，§5）；一個框結束時其他框照常執行（job 模式的整體結束隨 EOS）
  - `fw_container` 比對 `--graph-sha256` 與目前的圖，不一致時結束碼 1 並提示重新執行 `fw launch`（避免改圖後沿用舊 launch 檔、新框沒有啟動卻無提示）；直接執行 `fw_container` 不帶此參數時不比對
  - 檔頭註明由哪個圖產生、不要手改、重新產生的指令
- **M4 之前的啟動**：`fw_container --autostart` 啟動後自行 configure → activate，產生的 launch 檔預設開啟；M4 S8 起 launch 檔仍沿用 `--autostart`（重啟後的狀態由外層恢復，§5「行程框監看」）；編輯器啟動整張圖見 §4.9。外部程式仍可經 Lifecycle 標準 service 啟用 / 停用（§4.11）
- **ABI**：採**固定工具鏈**，綁定 ROS 2 發行版的官方平台（目前為 Humble → Ubuntu 22.04 + GCC 11，arm64 與 amd64 各自建置；ABI 版本號含架構），不做 C ABI 邊界。描述子帶 ABI 版本號，`fw_container` 載入時版本不符即拒絕並明確報錯。**ABI 錨點**（2026-11-11）：`libfw_core` 只定義自身版本的 `extern "C"` 符號 `fw_abi_v<N>`（`FW_ABI_VERSION`，`kAbiVersion` 由它而來），`fw/descriptor.hpp` 讓每個 include 它的編譯單元以 `__attribute__((used))` 引用所屬版本的錨點；版本不同的庫在 dlopen（`RTLD_NOW`）時即因 undefined symbol 失敗，loader 把含 `fw_abi_v<N>` 的錯誤改報為「built against fw ABI N, the framework is ABI M; rebuild it with this framework version」。描述子內的 tag 檢查保留，負責架構與編譯器（版本相同時才走得到）；升 ABI 時改 `FW_ABI_VERSION`
- **第三方函式庫整合原則**：函式庫的行為違反框架設計（自帶參數儲存、自行決定檔案路徑、自開未宣告的執行緒、阻塞式等待外部資料等）且可以修改時（設定旗標、初始化參數、少量修改），**在 block 包裝層改掉**，不只靠文件提醒。例：RTAB-Map 以 `rtabmap_.init(params_, db.path(), /*loadDatabaseParameters=*/false)` 初始化。無法修改的才以文件說明，並在範本中示範
- **行程切分原則**：大資料、緊密串接、共用 `Shared` 資源的放同行程；控制與安全相關獨立行程並提高優先權；實驗性演算法隔離

---

## 6. 里程碑

### M1：描述子與執行期融合容器（已結案 2026-11-02）

含審查後的修正：阻塞偵測記憶體固定、`push` 與生命週期同步、延遲統計。

- [x] `FW_REGISTER_ALGORITHM` 巨集，從函式簽名推導埠型別，產生描述子並寫入 registry
- [x] `fw_container`：依子圖描述串接 block，框架排程器實作 `trigger` / `latest` / `PERIOD`
- [x] 輸入埠佇列策略、`STREAM(n)` 輸出埠與自動深度、跨埠到達順序 FIFO、預設不重入（範圍為所有處理函式，`FW_REENTRANT` 例外）、`fw::Optional<T>` 輸出
- [x] 多個資料處理函式的 `ON` 分派與 `USES` / `EMITS`（逐處理函式的 latest 無值判定、取鎖範圍）、`ON_PERIOD`、`ON_EOS` 與生命週期回呼宣告、`Msg<T>` 轉送輸出與 `stamp()`、`latest` 埠的 `fw::Optional<Msg<T>>`
- [x] `Msg<T>` 信封時間戳記與自動繼承；信封結構保留擴充空間（供日後 batch 等資訊使用，不破壞 ABI）
- [x] 輸出於返回後送出、`latest` 無值規則（`INIT`、`fw::Optional<const T&>` / `fw::Optional<Msg<T>>`）
- [x] 環的靜態檢查 R1、R2（錯誤）與 R5（警示）於 `fw_container` 載入時執行，以處理函式為單位；R4 為執行期行為（輸出於返回後送出）。R3 隨 sync 於 M5，R6 隨 EOS 於 M3（M1 以拒絕 sync 埠的方式暫時排除 R3）
- [x] 排程器單一呼叫點、例外捕捉
- [x] 主動式 driver 介面（`DriverContext`、`emit`）
- [x] 描述子 ABI 版本檢查
- [x] 型別 ID 與 `FW_REGISTER_TYPE`
- [x] 執行統計計數器（丟棄次數、執行時間、延遲）與跨處理函式阻塞偵測（`MAX_WAIT`）
- [x] 驗證三種簽名（`const T&` / `Msg<T>` / `T`）的所有權與零複製語意
- [x] 行程框 LifecycleNode 與 block 生命週期回呼；deactivate 排空、cleanup 與乾淨重啟（含 `stop_timeout` 逾時處理）
- [x] 範例：假 driver → 兩個 algorithm，於單一容器內執行

### M2：型別與 ROS 2 邊界（已結案）
- [x] `.msg` 作為 IDL（型別 ID 自動取得）；`fw::Image` 的 TypeAdapter（`cv_bridge`）；點雲以 `sensor_msgs/PointCloud2` 為主要型別，不需轉接
- [x] 跨行程框連線轉為 ROS 2 pub/sub，兩個 `fw_container` 互通；QoS 由連線宣告推導
- [x] `Container::push` 改回傳列舉（`accepted` / `not_active` / `no_such_port` / `type_mismatch`），跨框接收端依原因計入統計（`not_active` 即「deactivate 期間拒收」）
- [x] 輸出埠的 tap 與 mcap 錄製（`publish_time` 存信封時間戳記、tap 佇列計入閒置、`set_tap`）；行程內型別的 `VIEW` 檢視與不可 tap 時的原因說明
- [x] block 內部執行緒：`THREADS` 宣告與圖上覆寫、`ctx.threads()`、`fw::parallel_for`、預算檢查、configure 時偵測與執行中的整體檢查
- [x] 行程內型別判定（無 `.msg` 形式即行程內型別）
- [x] 跨框信封 `fw_msgs/msg/Envelope`（信封時間戳記、序號與傳輸遺失統計、內容型別、CDR 內容）；行程內型別不可跨框的載入檢查
- [x] 呼叫連線（`CALLS` / `SERVES`、`fw::Reply`、`fw::Responder`、逾時與 `MAX_INFLIGHT`、排空時的處理）與處理函式的 `fw::Context&`（`call` / `report` / `threads`）；EOS 規則隨 M3
- [x] ROS 邊界 block：`FW_REGISTER_ROS_INPUT` / `FW_REGISTER_ROS_OUTPUT`（`stamp` 設定、QoS 與不相容警示）、`tf_in` / `tf_buffer` / `tf_out`、`ros_service_in` / `ros_service_out`

### M3：manifest、圖描述檔與 launch（已結案）

實作順序：S1 manifest → S2 圖描述檔解析與 `fw_container` 主程式 → S3 launch 產生器 → S4 健康狀態與 `on_error` → S5 EOS 與 job 模式 → S6 模擬時間的 `PERIOD` → S7 mcap driver → S8 打包與 `fw new`

- [x] registry → `fw manifest` 輸出 JSON；建置時自動輸出（`fw_add_blocks()`，描述子帶原始碼位置，ABI 4）
- [x] 圖描述檔格式定案與解析（附錄 B）、`fw check`、合併的 `fw manifest`、`fw_container` 主程式（依 manifest 載入、callback group、`--autostart`）、行程框 `priority`、tap 佇列無鎖化、閒置計數與健康狀態讀取不取鎖
- [x] 圖描述檔 → ROS 2 launch 檔產生器（`fw launch`：每框一個 `fw_container`、依 `stop_timeout` 的停止等待、圖的 SHA-256 比對）
- [x] `FW_REGISTER_MCAP_DRIVER` 固定埠模板（mcap 函式庫）、即時 / `lossless` 播放模式（強制模擬時間）、依 bag 記錄時間合併送出、發布 `/clock`；fw tap channel 以 `publish_time` 為信封時間戳記、自動解開 fw 信封 channel；M4 前的播放參數讀取器；`lossless` 不計資料年齡
- [x] `PERIOD` 依 ROS 時鐘排程（`/clock` 喚醒）、模擬時間跳躍時的跳過 / `catchup`（排定時間為時間戳記）、向後跳躍重新起算、收不到 `/clock` 的警示
- [x] `ctx.eos()`、EOS 傳遞（以輸出埠為單位）、`ON_EOS`、`mode: job / service`（結束碼、launch）、`eos_timeout`、R6 等待圖檢查；跨框 EOS 控制 topic；R6（EOS 判定只看 trigger / sync 連線）；呼叫連線的 EOS 規則（呼叫者等自己的呼叫都收到回應才 `ON_EOS`，提供者等所有呼叫者 EOS 且 `Responder` 都已回應）
- [x] block 健康狀態（依來源記錄、例外、driver 結束、生命週期例外、`input_timeout`、`/diagnostics`）與 `on_error: report / restart / stop_box`（driver 與 algorithm 的重啟）
- [x] installed package 打包（`.deb`，arm64 / amd64，`docker/package.sh`）與 `fw new` 專案骨架；乾淨環境驗收（`docker/accept.sh`，兩種架構皆通過）

### M4：filesystem 與共享狀態（已結案）

實作順序：S1 URI、plugin 介面、`config://` 參數來源、`FW_PARAMS` 與 schema 驗證、保證初值 → S2 熱更新 → S3 `fw_agent` 核心、暫存層、YAML 寫回、`fw params` → S4 `fw::Shared<T>` 與排程器取鎖 → S5 `versioned` / `fw::TiledMap` / COW 型別（快照） → S6 寫入埠（`out://`、`state://`、`fw::WriteFile<T>`）→ S7 `fw::File` 與 `data://`、`fw data` → S8 `fw_agent` 重啟行程、run id → S9 disk–RAM 工作集（G1–G9）、資源 tap（T1–T8）

- [x] URI 定址與 plugin 介面（註冊巨集 + manifest，不用 pluginlib）：`FW_REGISTER_FS_PLUGIN`、`PluginContext`、URI 連線展開為框內節點、`uri:port`、前綴即資料夾、manifest 與套件索引的前綴對應（S1）
- [x] 內建 YAML 參數 plugin `config://`（以輸出埠送出參數，每個行程框各一份實例；片段、載入時解碼並列出所有錯誤）、driver 的 `PARAMS(T)` / `ctx.params<T>()`、參數埠未接時的 `DEFAULT`、生命週期回呼的保證初值檢查；mcap 播放參數改走參數埠（S1）
- [x] `fw_agent` 核心：unix socket、專案檔案唯一寫入者；由需要它的程式確保在跑（容器、`fw params`），不放進 launch 檔；閒置結束、崩潰（未道別即斷線）記錄（S3）
- [x] 行程重啟（`RESTART_PROCESS`、driver 執行緒無法收回時）由 `fw_container` 外層執行；行程框崩潰監看與 `on_crash: report / restart`（退避、上限、結束碼 5、回到崩潰前狀態）；agent 記錄崩潰（S8，X1–X6）
- [x] 信封與 Flow 加上行程的 run id（跨框 EOS 以 (run id, 序號) 比對，補上送出端重啟後「新一輪結束序號剛好等於舊的已見序號」的缺口，§4.3）；mcap 中舊格式信封 channel 的相容讀取（S8，X7–X8）
- [x] ROS 層 `fw_container` + `fw params` 端到端測試（S8，X9；`tests/check_fw_supervise.py`）
- [x] 熱更新與參數 schema 驗證：每框一條監看執行緒（Linux inotify 監看資料夾、`IN_CLOSE_WRITE` / `IN_MOVED_TO`；macOS 輪詢），同檔案解析一次、只送自己片段的變更，失敗保留舊值並轉 degraded，使用者 plugin 的 `ON_FILE_CHANGED`（S2）
- [x] `FW_PARAMS`：欄位、群組、`PERSIST` 宣告與 schema（manifest 的 `params`）；`PERSIST` 的存檔行為隨 S3 的暫存層（S1）
- [x] 參數暫存層、`.fw/pending/` 落地、批次 commit、衝突偵測、`.fw/history/` 備份（S3；演算法提案埠隨 S6）
- [x] `fw params set / diff / commit / discard`（S3）
- [x] 保留註解與格式的 YAML 寫回（寫後重新解析比對，不符即不寫）（S3）
- [x] 快照：`fw::TiledMap<Key, Tile, Hash>`（持久化 hash trie、token copy-on-write、`for_each_changed`）、`FW_COW_TYPE` 與成員編譯期檢查、registry / manifest 的 COW 標示（S5）
- [x] `fw::Shared<T>`：資源埠、排程器分派時取鎖（取不到即延後、不占 worker）、全取或不取、FIFO 等待名單、版本事件埠、寫入者先於讀取者結束、統計（S4；`versioned` 隨 S5，`store:` 隨 S7）
- [x] 鎖策略 `versioned`（讀取者固定版本不等待、寫入者 COW 副本與發布、例外不發布）、留住的 tile 統計與 `max_retained_tiles` 警示（S5）
- [x] `writer_pref`、非阻塞讀取（S4）
- [x] 資源 tap：`taps` 的 `resource` / `period`、tap 執行緒取樣（`versioned` 固定版本、`writer_pref` 經 FIFO 取讀鎖，COW 型別鎖內複製）、沒變不取樣、結束時補取、`set_resource_tap`（S9，T1–T8）
- [x] disk–RAM 工作集：`fw::WorkingSet` / `fw::WorkingSetLoader`、plugin 的 `PARAMS(T)` 與 URI 接 URI 的參數連線、`ctx.keep()`、`ONE_INSTANCE`（S9，G1–G9）
- [x] 資料檔寫入埠：plugin 寫入埠與寫入執行緒、連線上的 `queue` 覆寫、通用 `out://`（`.mcap` / `.yaml`、`.partial`、`{start}` / `{box}`）、`state://`（CDR）、EOS 時寫完才結束、單一寫入者（實際路徑）、統計、`tap_record` 取代 `tap_dir`、演算法參數提案埠（S6）
- [x] `fw::File` 檔案資源與 `data://` plugin（`create_if_missing`、`backup_on_open` 保留 N 份與 clean / after_crash 標示、`after_crash`、驗證函式、`copy_on_open`、資料夾）、靜態獨占檢查、生命週期回呼的資源參數；`fw data backups / restore`；資源 `store:`（S7，F1–F13 定案；`fw::Mmap<T>` 延後）
- [x] 寫入 plugin 的 `SERVES` 寫入確認（`fw::WriteFile<T>`）（S6）

### M5：內建演算法與同步（已結案）
設計於 2026-11-05 定案（Y1–Y9、Z1–Z7），步驟：S1 配對與 `ON_SYNC`、R3 → S2 `SYNC_TIMEOUT` 與排空 / EOS → S3 泛型埠與路由 block → S4 基本運算、`fw/Compare`。
- [x] S1：`sync` 觸發策略、配對器（Approximate、Exact、`SYNC_SLOP`）、`ON_SYNC`（含 `MAX_WAIT`）、就緒組佇列、統計；R3（sync 埠不可在環上，含 latest 連線與呼叫連線，`SYNC_TIMEOUT` 的 `EMITS` 也算邊）的載入檢查
- [x] S2：`SYNC_TIMEOUT` 逾時處理函式；排空第 2 步 a（交給 `SYNC_TIMEOUT`）；EOS 收尾
- [x] S3：`fw/Gate`、`Switch`、`Select`、`Merge`（泛型埠、型別擦除、`init:`）
- [x] S4：基本運算、`fw/Compare`（`op:`）

### M6：圖形編輯器與 fw_agent（已結案 2026-11-06）

自動測試碰不到的項目在試用中確認，清單見 `fw/editor/test/manual/README.md`。

實作順序：S1 agent 不阻塞輸出、結構化診斷、`fw check --json` → S2 容器控制通道 → S3 extension 骨架（先驗證 webview 內的 React Flow，再做 `CustomTextEditor`、Problems 面板）→ S4 block 面板、拖拉、拉線、版面 → S5 行程框與規則標示 → S6（S6a agent 連線與啟停 → S6b 即時統計與 tap → S6c 崩潰紀錄 → S6d 參數面板 → S6e 替換、匯出、骨架）→ S7 基底映像、`.devcontainer`、`.vsix`、驗收。

- [x] `fw_agent` 不阻塞輸出（每客戶端發送緩衝、`checked` 非同步；S1）
- [x] 結構化診斷（`Diagnostic`）、`fw check --json`（S1）
- [x] job 的跨框起跑與結束時確認（`connect_timeout`，修正 `fw_job` 偶發卡住，§4.3）
- [x] 容器控制通道：統計訂閱與推送、tap 開關、健康狀態、圖描述檔 hash、`FW_LAUNCH_PID`（S2）
- [x] VS Code extension 骨架：React Flow 在 webview CSP 下可用（不需 `unsafe-inline`）、`CustomTextEditor`、Problems 面板（S3）
- [x] 讀 manifest、面板、拖拉 block、拉線、型別比對、刪除與改名、資源與 URI、版面檔（S4）
- [x] VS Code extension：整張圖啟停（S6a）
- [x] 行程框、跨框成本標示、共享資源與行程內型別規則檢查（S5）
- [x] 環的規則檢查與標示、環上可能丟資料的連線警示、`STREAM` 輸出接到深度 1 的警示、呼叫連線規則與逾時鏈、資料檔單一寫入者、CPU 預算顯示（S5）
- [x] 匯出圖描述檔與 launch 檔、產生 block 骨架（S6e）
- [x] 替換 block（埠相容檢查）（S6e）
- [x] 未儲存的參數變更面板（依群組勾選、批次寫回）（S6d）
- [x] 崩潰紀錄查詢（S6c）：agent 保留有上限的最近崩潰紀錄，訂閱回覆附上，視窗重載後仍查得到（目前只有即時的 `box_down`）
- [x] 即時統計與 tap 開關（S6b）
- [x] 真實端對端測試：Linux 映像內的 VS Code，真的 `fw launch`、統計、tap、崩潰、停止
- [x] `.devcontainer` 範本與基底映像（`fw new`）、`.vsix` 打包與驗收（S7）

### M7：transport 與編譯期融合（已結案 2026-11-11，只做量測）
- 範圍（2026-11-11 定案）：ROS 2 對外送出已在 M2 完成（`ros` 種類的 `FW_REGISTER_ROS_OUTPUT` / `tf_out`）。gRPC、WebSocket adapter 與自訂 IDL 產生器不在 M7 做，等有具體的使用者，併入 §8「編輯器內的資料可視化」一起討論（外部網頁 / 工具可先經 rosbridge、foxglove_bridge 接 ROS 2 輸出，框架不開網路埠）。圖檔的 `transport` 種類與 `expose` 鍵保留（之後做 adapter 時要用），寫了仍為載入錯誤，訊息改為 `transport blocks (gRPC / WebSocket) are not implemented yet`
- [x] S0 量測執行期融合的成本，決定 `fw freeze` 是否值得做（`bench/bench_fusion.cpp`，Release，不是 ctest）
- [ ] ~~`fw freeze` 編譯期融合~~：依 S0 結果不做（2026-11-11），移至 §8，目標板實測後再評估
- [ ] ~~內部型別 IDL 與程式碼產生~~、~~gRPC、WebSocket adapter~~：移至 §8（見上）

#### S0 量測結果（2026-11-11）
同一個 Container、無 ROS；`push` → N 個轉送 block → sink，一次一筆，取中位數對 N 做線性擬合（斜率 = 每條框內邊，截距 = `push` 交給 worker）。數字為 ns，p50 / p99。

| 項目 | macOS（M 系列，8 核） | Linux（Docker Desktop VM，8 核） |
|---|---|---|
| 每條框內邊（同執行緒接續） | 323 | 754 |
| `push` → 第一個 worker（喚醒） | 2 839 | 11 847 |
| chain/32 端對端 | 13 250 / 26 458 | 35 875 / 47 417 |
| fan-out 第二個下游（分派到 worker） | 4 000 / 14 500 | 29 542 / 52 041 |
| 純 C++：函式指標 + 每跳一個 `shared_ptr`，32 跳 | 583 / 833 | 458 / 666 |
| 純 C++：inline，32 跳 | ≤ 42（時鐘解析度） | ≤ 42 |
| `PERIOD(1ms)` 抖動（\|相鄰間隔 − 1 ms\|） | 15 000 / 260 000–390 000 | 50 000 / 460 000–780 000 |
| 同一抖動，裸 OS 迴圈（`condition_variable::wait_until`） | 8 000 / 250 000–360 000 | 30 000 / 290 000–490 000 |
| 裸 OS 迴圈的晚到（實際喚醒 − 目標時間） | 210 000 / 320 000–400 000 | 610 000 / 860 000–930 000 |
| `PERIOD(1ms)` → 4 個 block → sink | 9 500–11 300 / 27 000–31 000 | 10 700–11 200 / 27 000–30 000 |

- 每條邊約 0.3–0.75 µs，是「函式指標 + 配置」的 20–40 倍；1 kHz 迴圈串 20 個 block 約 6–15 µs，占週期 0.6–1.5 %
- 主要成本不在邊：執行緒交接 3–12 µs（閒置時核心降頻，`PERIOD` 鏈約 10 µs）。編譯期融合只能省掉邊的成本
- **`PERIOD` 的抖動來自平台，不是框架**：裸 OS 迴圈用同一個等待原語，抖動與 `PERIOD` 相同量級；macOS 對一般執行緒的計時器有約 0.2 ms 的延後（timer coalescing），Docker Desktop VM 約 0.6 ms，且在 VM 內 `chrt -f 50`（SCHED_FIFO）也沒有改善（vCPU 由 hypervisor 排程）。框架另外多了約 20 µs 的中位數抖動（Linux VM；計時器執行緒 → worker 的第二次喚醒）。最初一版以「上一次 + 1 ms」算晚到、且 main 執行緒空轉，數字不正確，已改為量間隔
- 限制：Linux 數字來自 Docker Desktop VM，不代表 arm64 目標板；目標板上的量測併入 §8 硬即時的壓力測試
- 決定（2026-11-11）：不做 `fw freeze`（B1），移至 §8

### M8：behavior block（已結案 2026-11-11）

規則見 §4.13；設計與實作規則皆於 2026-11-10 定案。自動測試碰不到的項目見 `fw/editor/test/manual/README.md`。

- [x] S0 對照 BehaviorTree.CPP v4 原始碼確認 §4.13 引用的節點語意（halt 的順序、`Switch` / `SkipUnlessUpdated` / `WaitValueUpdate` / `Parallel` 門檻、`Repeat` / `Retry` 遇 RUNNING），有出入即修 §4.13
- [x] S1 註冊巨集（`FW_REGISTER_BT_*`、`ON_TICK` / `ON_START` / `ON_RUNNING` / `ON_HALTED`）、`fw::bt::Status`、`fw::InOut<T>`、`FW_ENUM`、manifest `bt_kind`、ABI（2026-11-10：`fw/bt.hpp`、`fw/enum.hpp`、`fw/literal.hpp` + `src/literal.cpp`；`tests/test_bt_register.cpp`、compile_fail 24 例；BT algorithm 放在大圖已是載入錯誤）
- [x] S2 樹檔解析與載入時檢查（附錄 C）、大圖的 `tree:` block、SubTree 別名與循環、`fw check --json` 位置（2026-11-10：`fw/tree_file.hpp` + `src/tree_file.cpp`（解析，fw_graph）、`src/tree_check.cpp`（`expand_trees`、合成描述子，fw_core）、`src/yaml_reader.hpp`（圖檔與樹檔共用）；`tests/test_bt_tree.cpp`、`check_fw_check_json.py` 加樹檔案例）
- [x] S3 樹的執行器（不接 container）：內建節點、blackboard、halt、`InOut` 複製條件、計時器介面、框架 tick 合併（2026-11-10：`src/bt_plan.hpp`（`TreePlan`，由 `tree_check.cpp` 產生，掛在 `GraphSpec::Block::plan`）、`src/bt_exec.{hpp,cpp}`（`TreeExec`、`TreeHost`、`TickQueue`）；`tests/test_bt_exec.cpp` 19 例）
- [x] S4 接入 container：對外埠（latest / trigger / sync / wake）、`queue` 必填、輸出、時間戳記、`status`、資源的每 tick 版本固定與取鎖、EOS / R1 / R6、lifecycle、`on_error`、統計與 tap、執行中的顯示資料（G1、G3）、`BtTrace` / `BtTreeInfo` 與 `taps: trace`（G4）（`src/container.cpp` 的 `BehaviorRt`、`src/bt_msgs.cpp`、`fw/bt_msgs.hpp`、`tests/test_behavior.cpp` 15 例，Linux 另有 rclcpp CDR 比對與 `fw launch` 的 job 端到端）
- [x] S5 `fw bt import` / `fw bt export`（BT.CPP XML）、`fw scaffold` 的 BT leaf（2026-11-10：`src/bt_xml.{hpp,cpp}`（`fw_bt_xml`，tinyxml2）、`tools/fw.cpp` 的 `bt` 與 `bt_scaffold_text`；`tests/test_bt_xml.cpp` 9 例、`tests/check_fw_bt.py`）
- [x] S6 編輯器（規則見 §4.13「編輯器（M8 S6 定案）」K1–K14，S6a–S6e）：控制 / 資料兩個視圖、palette、同步選取與 undo、節點狀態顯示（G1–G3：同一份快照、分頁綁定實例、最後結果與 tick 序號）（2026-11-11：`editor/src/tree_*.ts`（`tree_model`、`tree_files`、`tree_edits`、`tree_layout`、`tree_data`、`tree_live`、`tree_editor`、`tree_protocol`）、`editor/webview/tree.tsx` + `tree.css`、`editor/src/bt_xml.ts` + `bt_report.ts`，大圖的 `graph_model.ts`（tree block 的埠）、palette 與 Replace；C++ 端 `fw check --stdin-files` / `--tree` 與 `trees` JSON、`fw bt import --json` 的 `exist`、統計的 `aliases` / `files`、T2 閒置快照；`test/unit_tree.ts` + `test/unit.ts` 共 100 例、`test/suite/tree.test.ts` 16 例、`test_editor.sh` 的 e2e 7 例（含真的 `fw launch` 的 tree block）、`tests/test_behavior.cpp` 17 例；手動檢查清單在 `test/manual/README.md`）
- ORB-SLAM3 的 Tracking 改寫不在 M8：使用者在另一個專案重構 ORB-SLAM3，發現問題再回來修正本框架

#### M6 / M8 補充：介面先在圖上定（已結案 2026-11-13）

2026-11-12 提出並定案。

原則：**圖定框架，code 定細節**。block 的輸入輸出、樹的資料流與介面，都能只用編輯器的 UI 產生，不必打開文字模式，也不必靠 LLM 產生程式碼；block 內部怎麼實作才到程式碼編輯器去寫。產生的方式是確定性的：同樣的回答，得到同樣的檔案。

現況（2026-11-12 查證）：
- 大圖的 `+ New block`（`graph_editor.ts` `newBlock`）：algorithm / driver 只問名字，固定寫 `--input in --output out`；tree 寫出只有 `version: 1` 的空檔
- 樹編輯器的 New block：沒有埠的 BT leaf
- `fw scaffold` 已有 `--input/--output/--inout/--resource <port>=<type>`，但只認得 fw 原生型別、fw messages 表與 `pkg/msg/Name` 的 C++ 寫法；兩個以上輸入的角色、resource 讀寫、沒有輸入時的 `PERIOD`、不認得的型別都寫成 `TODO_`，產生的檔案一定編不過，所以進不了 palette（palette 只來自建置後的 manifest）
- 編輯器的 `manifest.ts` 不讀 manifest 的 `types`，UI 沒有型別來源
- 樹的資料視圖：`inputs` / `outputs` 只能看（「changed in the text」），只有 blackboard 的 `type` / `init` 能改，implicit 鍵只能宣告到 blackboard，不能新增樹的輸入輸出，沒有 `tick` / `sync` 的設定

**A. 型別清單（B、C 共用）**
- A1 `fw types --json` 是型別的唯一來源，編輯器不自己拼：fw 原生型別（`fw/bool` 等，標「不能跨框」）、fw messages 表、已建置 package 的 manifest `types`（含專案自訂的 `FW_REGISTER_TYPE`、`FW_ENUM`）、ROS 環境內的 `.msg`（掃 `AMENT_PREFIX_PATH` 下 `share/<pkg>/msg/*.msg`）。每項：型別 ID、來源分組、能否跨框、知道時附 C++ 寫法與 header
- A2 `FW_REGISTER_TYPE` 另記 `#T`（C++ 寫法）與註冊所在檔（`__FILE__`），manifest 輸出這兩項，scaffold 據以寫 include；註冊在 `.cpp` 時沒有可 include 的 header，仍寫 `TODO_`（框架不猜）。ABI 升版（2026-11-12 使用者同意）。實作時查證：registry 是否只收被 block 用到的型別（若是，尚未被任何 block 用到的自訂型別不在清單內，寫進文件）
- A3 型別選擇器：QuickPick，依 A1 的來源分組、可搜尋；最後一項「Other…」手打，由 `fw check` 驗證

**B. New block 的問答**
- B1 流程：kind → 名字 → 重複「加輸入 / 加輸出 / 加 resource / 完成」→ 埠名 → 型別（A3）→ 有兩個以上輸入時逐一選 trigger / latest / sync → resource 選讀或寫 → driver 或沒有輸入的 algorithm 填 period → algorithm 選函式或 class → `fw scaffold`。目標：問答消掉所有 `TODO_` 名字，**產生的檔案能直接編譯**，只留 `// TODO:` 註解（實作細節）。`fw scaffold` 為此加參數（如 `--input pose=T:latest`、`--resource map=T:read`、`--period 100ms`，確切寫法實作時定）
- B2 scaffold 完詢問「現在建置？」→ `colcon build --packages-select <package>` → 重新整理 manifest → 進 palette（2026-11-12 使用者選 a；不做未建置的暫存 palette 項目，palette 只有一個真相來源：建置後的 manifest）
- B3 建置完成後把新 block 放在按 New block 時的畫布位置（方便用，非必要）
- B4 樹編輯器的 New block（BT leaf）同一套問答：input / output / inout 與型別；condition 不提供 output（scaffold 既有的規則）
- B5 已存在的 block 不提供 UI 加埠：改埠宣告就是改 C++ 原始碼，屬於 code 的事（2026-11-12 使用者同意；列於 §8）

**C. 樹的資料視圖**
- C1 工具列與 Keys 表加「+ input」「+ output」：名字 → 型別（A3）→ input 選 `mode`（trigger / latest / sync / wake）→ trigger / wake 必填 `queue`（depth、policy）、選填 `init` → 寫入樹檔 header，畫布上出現 ▶ / ◀ 鍵卡片可直接拉線
- C2 鍵的細節面板可編輯 inputs / outputs 的 `type`、`mode`、`queue`、`init`，拿掉「changed in the text」
- C3 角色轉換：implicit / blackboard ↔ input / output；改到樹介面的操作沿用改名時的確認對話框（上層的樹與圖不跟著改，由 `fw check` 標出不合之處）
- C4 刪除 input / output 同樣要確認；實作時查證 `removeKey` 已處理這兩個 section
- C5 沒有選取時，細節面板顯示樹層級的 `tick.period` 與 `sync`（有 sync 埠時必填，對應的 `fw check` 錯誤可點過去）
- C6 從 leaf 的埠拉到空白處時，先選鍵的種類：區域鍵（implicit）/ blackboard / 樹輸入 / 樹輸出（目前一律 implicit）
- C7 樹檔 header 改變後，開著的大圖上該 tree block 的埠跟著更新（查證既有機制，補測試）

步驟：
- [x] S0 A1、A2：`fw types --json`、manifest 型別的 C++ 寫法與 header、ABI 升版（2026-11-12：`fw/type_id.hpp`、`fw/params.hpp`、`fw/descriptor.hpp`、`fw/register.hpp`、`src/manifest.cpp`、`tools/fw.cpp`；測試 `check_manifest.py`、`check_manifest_ros.py`、`test_bt_register`）
  - 查證結果：registry 沒有獨立的型別表，manifest `types` 只收已建置 block 的埠與 resource 用到的型別；尚未被任何 block 用到的自訂型別不在 `fw types` 清單內（S4 寫進文件；要用時先在選擇器選「Other…」手打）
  - 實作時補定：
    1. `FW_REGISTER_TYPE`、`FW_PARAMS` 的 `TypeName` 多 `cpp()`（`#T`）與 `file()`（`__FILE__`）；`TypeInfo` 與 input / output / resource 的描述子多 `type_cpp`、`type_file`；ABI 10。`.msg` 型別兩者皆空（C++ 名稱與 header 由 ID 推得）
    2. manifest `types` 每項多 `cpp`、`file`；`file` 在 package 內時為相對 package 根目錄的路徑（同 block 的 `source`），在外（如 fw 自己的標頭）照編譯時的路徑；`types` 另收 resource 埠的型別（原本只收 input / output）；manifest 格式版本仍為 1（只新增欄位）
    3. `fw types [--json] [--root <project>]`：`{"fw_types": 1, "types": [{id, source, group, wire, cpp, header, enum}], "errors": [...]}`。`source` 為 `fw`（原生數值型別）/ `fw_messages`（`fw/ros/msgs`）/ `package`（已建置 package，`group` 為 package 名稱）/ `ros`（`AMENT_PREFIX_PATH` 下 `share/<pkg>/msg/*.msg`，前面的 prefix 優先，只掃 `.msg`）；`wire` 為 null 即不能跨框。同一 ID 只出現一次，依上列順序先到者為準。package 的 manifest 讀不到時列進 `errors`，其餘照常輸出（exit 0）
    4. header 只在確定時給（框架不猜）：本專案 package（`--root` 的 `package.xml`）的型別、`file` 為相對路徑且是標頭檔（`.h` / `.hh` / `.hpp` / `.hxx`）時，`header` = `file`（`fw_add_blocks` 把 package 根目錄放進 include path）；註冊在 `.cpp`、或屬於其他 package（不知其 include path）時為 null，S1 的 scaffold 對這種型別照樣寫 `TODO_`
- [x] S1 `fw scaffold` 新參數；大圖的問答與建置（B1–B3）（2026-11-12：`tools/fw.cpp`；editor `src/new_block.ts`、`graph_editor.ts`、`protocol.ts`、`webview/main.tsx`；測試 `check_fw_scaffold.py`、`test/unit.ts`、`test/suite/editor.test.ts`）
  - 實作時補定：
    1. 寫法：`--input <埠>[=<型別>][:trigger|latest|sync]`、`--resource <埠>[=<型別>][:read|write]`、`--period <整數>ns|us|ms|s`（寫成 `std::chrono::milliseconds(100)` 等）；型別裡的 `::`（C++ 名稱）不算角色。`read_write` 不提供（只有 `fw::File` 用）。BT leaf 的 `--input` 只接受 `:latest`，不接受 `--period`，condition 不接受 `:write` 的 resource
    2. 沒寫角色時照舊：唯一的輸入、或 `--class` 的輸入是 trigger；函式形式有多個未寫角色的輸入仍寫 `TODO_trigger_or_latest`；resource 沒寫仍是 `TODO_read_or_write`
    3. 寫檔前依註冊規則（§4.1）擋下：函式形式恰好一個觸發來源（一個 trigger、一組 sync、或 `--period`），否則提示用 `--class`；sync 至少兩個；函式形式的 `--period` 只在所有輸入都是 latest（或沒有輸入）時；`--class` 至少要有一個來源
    4. `--class`：每個 trigger 輸入一個 `on_<埠>`、sync 一組 `on_synced`（`ON_SYNC`）、`--period` 一個 `on_period`（`ON_PERIOD`）；每個處理函式都 `USES` 所有 latest 輸入與 resource、`EMITS` 所有輸出（`fw::Optional`）。觸發輸入名為 `period` / `synced` 而與之撞名時為錯誤
    5. 本專案自訂型別：scaffold 取 `fw types` 中本 package 有 header 的型別，寫 `#include "<header>"` 與其 C++ 名稱（該 package 須已建置過一次）；註冊在 `.cpp` 的照樣 `TODO_`
    6. 檔頭「Each TODO_ name stops the build」只在檔內還有 `TODO_` 時寫
    7. 問答（B1）：唯一的輸入不問角色（trigger）；兩個以上逐一問，只選了一個 sync 時重問；resource 的讀寫在加埠結束後問；driver 的加埠選單為「Add parameters」（`params`，一次）與「Add an output」，period 可空（空：100ms）；algorithm 只有一個來源時才問函式或 class，多個時直接用 class。名稱與埠名在輸入框即驗證（C++ 名稱、不重複）
    8. 型別選擇器（A3）：依 `group` 分隔、可用 C++ 名稱搜尋、「in this box only」標不能跨框；「Other…」手打型別 ID（不可有空白與 `:`）
    9. 建置（B2）：檔內沒有 `TODO_` 才問「Build now」；需要 ROS 相依時訊息列出 `CMakeLists.txt` 該補的那行並多一個「Open CMakeLists.txt」（不自動改 `CMakeLists.txt` / `package.xml`）。`colcon build --packages-select <package.xml 的名稱>`，工作目錄為 setup script 所在資料夾的上一層，環境為 source 過 setup script 的；可取消、上限 30 分鐘，輸出到 Output「fw build」，失敗時顯示在 edit error
    10. 放置（B3）：按下 New block 時畫布可見範圍的中心（及該處的框）；建置後等 manifest 出現該 block（最多 20 秒）再照 palette 拖放的規則加入（名稱依 `freshName`，如 `my_filter_1`；中心不在任何框內時同拖放一樣問框名）
- [x] S2 BT leaf 的問答（B4）（2026-11-12：editor `src/new_block.ts`（BT leaf 的 kind）、新檔 `src/block_ui.ts`（型別選擇器與建置，自 `graph_editor.ts` 移出、兩個編輯器共用）、`tree_editor.ts`；測試 `test/unit.ts`、`test/suite/tree.test.ts`、`check_fw_scaffold.py` 加問答產生的三種參數組合）
  - 實作時補定：
    1. 加埠選單：action / stateful 為 input / output / inout / resource，condition 只有 input / resource（不寫入）；input 一律 `:latest`，不問角色、不問 period
    2. resource：action / stateful 問讀或寫，condition 一律 `:read` 不問
    3. 形式：action、condition 問函式或 class；stateful 本來就是 class（start / running / halted），不問
    4. 埠名另擋樹檔保留字 `name` / `child` / `children`（同 scaffold 的檢查），在輸入框即提示
    5. 建置同大圖（B2，同一段程式碼）；建好後**不放進樹**：樹的節點要有父節點，放哪裡由 palette 拖放決定，只提示「drag it from the palette into the tree」
- [x] S3 樹 header 的編輯（C1–C7）（2026-11-12：editor 新檔 `src/tree_header.ts`（問答，不依賴 vscode）；`tree_edits.ts` 加 `setEntryText`、`moveEntry`、`setTreeSetting`、`dropStaleSync`、`chain`；`tree_data.ts` 的 header 多讀 mode / queue / tick / sync（`TreeView.settings`）；`tree_editor.ts`、`tree_protocol.ts`、`webview/tree.tsx`；測試 `test/unit.ts`、`test/unit_tree.ts`、`test/suite/tree.test.ts`）
  - 實作時補定：
    1. C1 按鈕在工具列（兩個視圖都有）與 Keys 表（綁定執行中時才顯示）；回放唯讀時不顯示。問答：名字（輸入框即驗證：鍵名規則、不與既有鍵同名、不是 `status`）→ 型別（A3）→ input 的 mode → trigger / wake 問 queue 的 depth 與 policy（兩者都寫出）→ latest 問 init（可空）；sync 不問 queue / init。mode 一律寫出（含 latest）
    2. 第一個 sync 輸入出現而檔內還沒有 `sync:` 時，接著問 slop 或 exact 並一起寫入；最後一個 sync 輸入沒了（改 mode、改角色、刪除）時 `sync:` 一併拿掉（否則 fw check 報「sync applies to a tree with sync inputs」）
    3. C2：改 type 先確認（改到介面，同改名）；mode / queue / init 不確認（只影響樹內，上層接線不變）。mode 改成 trigger / wake 且原本沒有 queue 時問 queue；改成 latest / sync 時拿掉 queue；改成非 latest 時拿掉 init
    4. C3 角色選單：implicit / blackboard / tree input / tree output；轉入或轉出 input / output 先確認。變成 input 時問 mode 等（型別沿用；原有 init 且選 latest 時沿用）；變成 blackboard 時沿用型別與 init；變成 implicit 只拿掉宣告，沒有任何連線的鍵不能變 implicit（會消失，提示用 Delete）。原本的「Declare in blackboard」按鈕由角色選單取代
    5. C4 查證：`removeKey` 已涵蓋 inputs / outputs / blackboard 三段。刪 input / output 加確認，多選刪除時每個介面鍵各問一次
    6. C5：沒有選取時細節面板（兩個視圖）顯示 tick period（選填）；sync 區只在有 sync 輸入或檔內已有 `sync:` 時顯示，slop 與 exact 互斥（設一個即拿掉另一個）；duration 送出時驗證（同 fw：ns / us / ms / s / m / h，大於 0）。Problems 中 fw check 沒指名節點或鍵、訊息關於 sync / tick 的錯誤，點了清掉選取並標亮、聚焦對應欄位（以訊息文字判斷）
    7. C6：只在要建立新鍵時問（同名且型別相符的既有鍵照舊直接接上）；選項依埠方向：input 埠不列樹輸出、output 埠不列樹輸入、inout 四種都列；型別取埠的，不知道時以 A3 選；blackboard 不問 init（面板可填）
    8. C7 查證：既有機制已滿足（K4：大圖的 check 讀開著的樹檔未存檔文字，`outcome.trees` 變了即 reparse），未改碼，補 VS Code 測試
- [x] S4 `fw/docs/usage.md`、`fw/editor/test/manual/README.md`（2026-11-13：usage 第 5 節 scaffold 的角色 / `--period` / `fw types` 與「未被 block 用到的自訂型別不在清單」、第 9 節新增「只用 UI 定介面」、第 14 節速查；manual README 新增「M6 / M8 補充」14 項、S6c 第 3 項改用角色選單；另順手更新 `api_guide.md` 第 16 節的 scaffold 指令與說明）
- 測試：editor unit / VS Code、macOS build/ + build-tsan/、fwdev；`check_fw_scaffold.py` 在 fwdev 把問答的每種組合都實際編譯（保證「產生出來就能建置」）

#### 介面改進第一批（2026-11-14 定案並實作）

來源與逐項的現象見 `fw-ui-improvement-plan.md`（括號內是該文件的編號）。只改既有流程中會擋路的地方，不加新的畫面或狀態。

- 規則（取代上面「實作時補定」中相衝突的條目）：
  1. **建置檔的同步（D6，取代 S1 第 9 條的「不自動改」）**：`fw scaffold` 寫完原始檔後，把它用到的 ROS 套件補進 `CMakeLists.txt`（`find_package(<pkg> REQUIRED)` 加在 `fw_add_blocks()` 之前最後一個 `find_package` 之後；`fw_add_blocks` 的 `LIBRARIES` 補 `fw::ros`、`fw::image`、`${<pkg>_TARGETS}`，沒有 `LIBRARIES` 時加上，原本分行寫的維持分行）與 `package.xml`（`<depend>`，加在最後一個相依之後；任何一種 `*depend` 已有該套件就不加）。只加缺的，重跑不變；每加一項印一行 `fw scaffold: <檔>: added ...`。**不猜**：`CMakeLists.txt` 沒有恰好一個未註解的 `fw_add_blocks(...)`、或它之前沒有 `find_package` 時整個檔不動；專案自己的 `.msg` 型別不加任何東西（沒有 `rosidl_generate_interfaces` 時說明）。有任何一項沒做到，原始檔開頭照舊留下 `// CMakeLists.txt needs ...` 的註解，編輯器的通知也照舊多一個「Open CMakeLists.txt」；全部做到則沒有註解，通知改為列出加了什麼
  2. **放在框外（B16，取代 S1 第 10 條的「同拖放一樣問框名」與 §4.9 的拖放規則）**：圖上已有框時列出它們與「New box…」，選既有的框就放進去，選「New box…」才問名稱；圖上沒有框時仍是 `main`
  3. **Connect a URI（B8）**：圖上已有同方向的 URI（接輸入埠時列有連出的，接輸出埠時列有連入的）時先列出它們與「New URI…」；沒有時直接問。URI 節點的端點仍不可拉線
  4. **新節點的名稱（B7）**：從面板放下的 block 或資源，名稱直接進入編輯狀態（Enter / Esc 保留 `freshName` 給的名稱）。框的名稱不適用
  5. **型別選擇器（B1，補 S1 第 8 條）**：「Other…」永遠顯示（不受過濾影響），已輸入的過濾文字帶進型別 ID 的輸入框
  6. **New empty graph（B3）**：只問名稱（字母、數字、`_`、`-`；已存在則拒絕），檔案固定為 `<專案>/graphs/<名稱>.graph.yaml`；專案取自目前編輯中的檔案所在的 package，否則是工作區資料夾
  7. **旁邊的群組（B5）**：從畫布或樹分頁開啟的檔案放進已經存在的另一個編輯群組，沒有時才開新的
  8. **工具列與詳情（B11、D1）**：兩者在畫布右上同一欄由上往下排，詳情不會蓋住工具列；問題、崩潰、參數清單從工具列的下緣展開
  9. **algorithm 的參數（B4，補 S1 第 7 條）**：algorithm 的加埠選單也有「Add parameters」（一次），寫成名為 `params` 的 `latest` 輸入，不問角色
  10. **Build（A3）**：工具列的 Build 建置這個專案的 package，與 Build now 同一段程式（同樣的工作目錄、環境、輸出與上限），一次一個。它需要 source 得到的 setup script，所以**還沒建置過的新專案仍要先在終端機建置一次**（用哪個環境建第一次尚未定）
  11. **參數檔樣板（D2）**：雙擊 `config://` 的 URI 節點而檔案不存在時，若接它的埠有參數結構（manifest 的 `params`），詢問後以結構寫出檔案：每個欄位一行 `key: <DEFAULT>  # 型別, 範圍: 說明`，沒有 DEFAULT 的欄位不給值並標 `required`；巢狀結構縮排展開；URI 的 scope（`#/a/b`）成為上層的鍵；同一 scope 有多個結構時鍵取聯集、先出現的為準。檔案已存在時不覆寫
  12. **Live（B15 的一部分）**：執行中工具列多一個 Live，以這張圖呼叫 viewer 的 `fw.viewer.openLive`；viewer 沒有安裝時顯示在 edit error
  13. **viewer**：訊息、影像、3D 面板在游標之前沒有資料而該 topic 之後有資料時，提供「go to its first message」（B19）；時間軸上 channel 軌道的名稱可點，開啟該型別的第一種面板，名稱欄內的點擊不再移動游標（D4）；沒有面板時顯示一行提示；名稱超出欄寬時截斷（C1）；兩個以上「讀到被截斷處」的檔案合併成一行並列出檔名（C2，不稱為「錄製中」：只有 `fw rec show` 分得出來）；樹狀態列的時間帶正負號（C3）
  14. 其他：參數面板的 Commit / Discard 停用時 tooltip 說明要先勾選（B17′）；樹分頁綁定到執行中的實例時再 Fit 一次（B12）
- 程式：`tools/fw.cpp`（`add_build_needs`、`cmake_with`、`package_xml_with`）；editor `src/graph_editor.ts`、`block_ui.ts`、`new_block.ts`、`manifest.ts`、`protocol.ts`、`tree_editor.ts`、新檔 `src/params_template.ts`、`webview/main.tsx`、`style.css`、`tree.tsx`；viewer `webview/main.tsx`、`panels.tsx`、`style.css`
- 測試：`check_fw_scaffold.py`（新專案的樣子、重跑不變、分行的 LIBRARIES、認不得的 CMake、自己的訊息）；editor `test/unit.ts`（參數檔樣板、Add parameters、`scaffoldAdded`）、`test/suite/editor.test.ts`（框的選單、URI 的選單、放下即改名、工具列 Build）
- 未做（原因見 `fw-ui-improvement-plan.md` §7）：A4、A5（`fw scaffold --kind params / type` 的命令形式未定）、B2、D3、D5、C5、B10、B13，以及待確認的 B9、B20、C6

#### 介面改進第二批（2026-11-15 定案並實作）

承第一批的未定項。編號同 `fw-ui-improvement-plan.md`。

- 規則：
  1. **結構的樣板（A4、A5）**：`fw scaffold <Name> --kind params|type [--field <name>:bool|int|double|string[=<default>]]...`。`params` 寫 `params/<snake>.hpp`（struct 與 `FW_PARAMS`；有預設值的欄位寫 `DEFAULT`，沒有的欄位在設定檔必填），`type` 寫 `types/<snake>.hpp`（struct 與 `FW_REGISTER_TYPE(<pkg>::<Name>, "<pkg>/<Name>")`）。命名空間是 package 名（不是合法的 C++ 名稱時拒絕）；檔名的轉換同 rosidl（`EkfParams` → `ekf_params`）。產生的檔案沒有 `TODO_`，直接可編譯。不產生的東西：`RANGE`、`DESC`、`GROUP`、四種以外的欄位型別、`FW_COW_TYPE`、`fw_save` / `fw_load`。預設值的格式在寫檔前檢查（`int` 至多 9 位數；`double` 只收十進位小數，不收指數；`string` 不含控制字元），double 一律寫成帶小數點的字面值。同名的檔案或已有同 ID / 同 C++ 名稱的型別時拒絕，不寫任何東西。標頭檔不需要 CMake 或 package.xml 的變更
  2. **不問「是否作為資源」（A5，與原提案不同）**：已註冊的型別本身就能當資源，沒有另外的宣告
  3. **編輯器（A4、A5）**：`New block…` 的種類加 `parameters` 與 `type`；問名稱後反覆「Add a field」（名稱、型別、預設值）直到 Done；寫完開啟檔案並以通知說明它的型別 ID，不提供 Build now（沒有東西要建置）。樹編輯器的 `New block…` 不變
  4. **型別清單（B2）**：`fw types` 在已建置的 package 之後、ROS 訊息之前，加列專案 `params/`、`types/` 下標頭檔宣告的型別，group 為 `<package> (not built)`，`source` 仍是 `package`（因此 `fw scaffold` 會引入它的標頭檔）。判定方式是文字：一行以 `FW_PARAMS(` 或 `FW_REGISTER_TYPE(` 開頭（前面沒有空白），取第一個引數為 C++ 名稱；`FW_PARAMS` 的 ID 即 C++ 名稱，`FW_REGISTER_TYPE` 的 ID 取其後第一個字串。manifest 已有的 ID 以 manifest 為準。寫在別處、縮排、或包在其他巨集裡的宣告不會被列出，仍走「Other…」
  5. **ROS 邊界的必填項（D3）**：從面板放下 `ros:` block 時先問再寫：`ros_input` / `ros_output` 逐埠問 topic，輸入框預填 `/<埠名>`；manifest 的 `ros.defaults` 已給 topic 的埠與 `tf_output` 的型別不問。`ros_service_in` / `ros_service_out` 問 service 名稱（預填 `/<block 名>`），`ros_service_in` 另問 `timeout`（必填、無預填：框架不替外部 client 選，§4.7）。答案寫在同一行（`topics: { ... }`、`service: { name, timeout }`）。任何一題取消就不加入。名稱只檢查非空且不含空白。之後要改這些名稱仍在文字模式
  6. **launch 檔的位置（C5）**：`fw launch <graph>` 執行時，未給 `-o` 的 launch 檔寫到 `<專案>/.fw/launch/<name>.launch.py`（資料夾沒有 `.gitignore` 時寫入 `*`），`ros2 launch` 的 `__pycache__` 也因此不在 `graphs/`。`--no-run`（含編輯器的 Export the launch file）與不在專案內的圖，仍寫在圖旁。不同子資料夾中同名的圖共用同一個檔名（執行時每次重寫，不影響已啟動的 launch）
  7. **第一次建置（A3 的另一半，取代第一批第 10 條的粗體字）**：setup script 不存在時，Build 與 Build now 改以 `/opt/ros/$ROS_DISTRO/setup.bash` 的環境建置（`ROS_DISTRO` 取自 VS Code 視窗的環境）；沒有 `ROS_DISTRO` 或該檔不存在時顯示原因，不另外尋找。樹編輯器的 Build now 不變
- 決定先不做：D5（無行為樹的步進）、U2（停止後連到 session）
- 程式：`tools/fw.cpp`（`scaffold_struct`、`field_literal`、`declared_types`、`launch`）；editor `src/new_block.ts`（`askNewStruct`、`fieldDefaultProblem`）、`graph_editor.ts`（`newStruct`、`askRosBinding`、`firstBuildEnv`）、`manifest.ts`（`rosNeeds`）、`graph_edits.ts`（`addBlock` 的 `bind`）、`block_ui.ts`（`firstEnv`）
- 測試：`check_fw_scaffold.py`（兩種樣板的內容與可編譯、拒絕的情況、`fw types` 的列出、用到新結構的 block 可編譯）、`check_fw_launch.py`（執行時的 launch 檔位置）；editor `test/unit.ts`（欄位問答、`rosNeeds`、`addBlock` 的綁定）、`test/suite/editor.test.ts`（兩種新種類、放下 ROS 邊界、第一次建置）
- 2026-11-15 補修（commit 之後，實作時記下的三點）：
  1. **launch 檔的位置（改上面第 6 條）**：執行時的 launch 檔改寫到 `<專案>/.fw/launch/<圖在專案內的資料夾>/<name>.launch.py`（例如 `.fw/launch/graphs/nav_live.launch.py`），不同子資料夾中同名的圖不再共用檔名；`.gitignore` 仍在 `.fw/launch/`
  2. **「Other…」的型別 ID**：原本不接受 `:`，因此打不了參數結構的 ID（即 C++ 名稱，如 `nav::SimParams`）。改為 `:` 只能成對出現（`::`）；單獨的 `:` 仍擋下，因為 `fw scaffold` 把 `<埠>=<型別>:<角色>` 的最後一個單獨的 `:` 讀成角色（`new_block.ts` 的 `typeIdProblem`）
  3. **`(not built)` 型別的 wire**：`fw types` 讀 `FW_REGISTER_TYPE` 的第三個引數（可以折到下一行）：寫成 `<pkg>::msg::<Name>` 時 wire 為 `<pkg>/msg/<Name>`；`VIEW(...)` 或沒有第三個引數時為空（VIEW 只供 tap，本來就不能跨框，建置後 manifest 也是如此）；其他寫法（別名）照原文給出，不解析
- 2026-11-15 教學改為依序的範例教學（從空資料夾以 `fw-humble:0.1.0` 實際做一遍 `ekf_nav`，每一步建置、檢查、執行）時找到並修正的兩點：
- 2026-11-15（續）範例教學第 2–10 步在 VS Code 裡實際操作一遍（`fw/docs/tours/` 的 `s02a`–`s10a`，手寫的部分由 `code.py` 從教學的文字取出），截圖全部重拍，兩張動畫改為靜態圖。途中找到並修正：
  - `fw launch`：在終端機按 Ctrl-C 要等滿 `stop_timeout` 才被 SIGTERM 結束。`ros2 launch` 在終端機下把 Ctrl-C 視為已由終端機送給子行程而不再轉送，但它們在它自己的行程群組裡；改以 `--noninteractive` 啟動（`tools/fw.cpp`，`check_fw_launch.py` 加上經 pty 的情況）。
  - 範例的四個模擬 driver 每輪 `sleep_for(period)`，頻率低於設定值（Docker Desktop 上 200 Hz 只有約 150 Hz）；原因是每輪睡一個完整週期，工作時間與晚醒都加在週期上。`DriverContext` 加上 `sleep_period(period)`（語意同 `rclcpp::Rate`：等到上一次應醒的時刻加一個週期；落後超過一個週期就從現在重新起算，不補送），骨架、範例與文件改用它；`sleep_for` 語意不變。實測 200 Hz 得 199–202 /s、1000 Hz 得約 980–1000 /s。
  - Docker Desktop 的核心（linuxkit）沒有 `CONFIG_HIGH_RES_TIMERS`：每次睡眠晚醒 0.5–2 ms，期限已過的 `condition_variable::wait_until` 仍要等 1 ms。前者只有忙等能消除（1000 Hz 佔滿一顆核心），決定不做；同一個容器裡 ROS 2 的 `create_wall_timer` 與 `WallRate` 量到相同的頻率與間隔分佈（200 Hz：p1 3.4 ms、p99 7.1–7.4 ms；1000 Hz：p1 0.8 ms、p99 1.1–1.3 ms）；後者在 `sleep_period` 與框的計時器迴圈裡改為期限已過就不等。`PERIOD` 原本就以絕對時刻排程，頻率正確（1000 Hz 得約 970–994 /s，晚一整個週期的 tick 依設計略過）。
  - 編輯器：拖入 block 後名稱欄位沒有取得焦點（節點量測前是隱藏的，`autoFocus` 無效）；點擊的容許位移 3 px → 8 px（超過即成為拖動，不選取，詳情不出現）；改名的雙擊不再讓詳情一直關著；樹分頁開啟的檔案改開在分頁自己旁邊（原本以作用中的群組為準，第二個檔案會蓋住樹分頁）；空的樹拖入的第一個節點放在任何位置都成為根（原本只有畫布原點附近有效）；資料視圖的鍵限制寬度（長型別名稱會蓋到卡片）；Control 視圖綁定執行中的實例時不顯示 tick/sync 設定面板（連同 Keys 表會把畫布擠成一條）。
  - 教學：專案自己的 `.msg` 建置後就在型別清單裡，不必用 Other…；圖上已有 URI 時 **Connect a URI...** 先列出它們與「New URI…」；`record` 開關在框沒有 `tap_record` 時的訊息；第 7、8 步會先看到的 warning；第 10 步的片段縮排；重播與評估的圖改成教學五點修改的結果（範例專案同步）。
  - 未解決：資料視圖在一棵從空白畫起的樹上，節點全部排在同一欄，連線後不會重排；此時從輸出埠拉到輸出鍵，操作腳本沒有拉成（輸入方向可以）。雙擊開啟原始碼後回到圖上，詳情要再點一次才出現（「雙擊不開詳情」是原設計，見 §8 P1）。
  1. **已建置的參數型別沒有標頭**：`FW_PARAMS` 的型別被已建置的 block 使用後，manifest 的那一列沒有 `cpp` 與 `file`，而且蓋過了從 `params/` 標頭讀到的宣告；專案建置過之後再以同一個參數結構建立 block，骨架就得到 `TODO_<名稱>`。`collect_types` 改為：本專案已建置而沒有標頭的型別，取用宣告所在的標頭與 C++ 名稱（`check_fw_scaffold.py` 有對應的檢查）。
  2. **加入第二個自訂 `.msg` 後建置失敗**：`fw_add_blocks` 的 manifest 步驟載入剛建好的函式庫時，`LD_LIBRARY_PATH`（已 source 的 `install/`）先於函式庫的 RUNPATH，載到舊的 typesupport 函式庫而缺符號，建置失敗後 `install/` 又無法更新。`FwBlocks.cmake` 的這一步改為把本次建置的資料夾放在 `LD_LIBRARY_PATH` 最前面。
  3. **範例專案改成工具實際產生的形式**：命名空間與型別 ID 由 `nav` 改為 package 名 `ekf_nav`（`ekf_nav::SimParams`、`ekf_nav/Grid`）；每個參數結構、每個 block 各一個檔案（`params/sim_params.hpp`、`algorithms/Ekf/Ekf.cpp`）；型別拆成 `types/ekf_state.hpp`、`correction.hpp`、`goal.hpp`（可由介面產生）與手寫的 `scan.hpp`、`grid.hpp/.cpp`、`pose_graph.hpp/.cpp`。行為不變。
  - 尚未做：範例教學的截圖與 `fw/docs/tours/` 的腳本仍是舊專案的名稱（`nav::`）；畫布上的滑鼠操作這一輪沒有重新逐步操作。
- 順帶修正（樹編輯器，`webview/tree.tsx` 的 `TreeSettingsPanel`）：設定面板的焦點原本在 `exact` 改變時也會重新移動，此時 slop 欄位還顯示舊文字，失焦把舊值送回而蓋掉剛寫的 `exact: true`；改為只在點選問題時移動焦點。既有測試「with nothing selected the panel shows the tree's tick and sync」在本機因此必定失敗，修正後通過

### M9：行為樹的回放與 tap 內容的檢視（已結案 2026-11-12）

設計定案 2026-11-11；S0–S4 完成於同日，S5、S6 完成於 2026-11-12。

原為 TODO「行為樹的回放與整體可視化」，並承接 §8「編輯器內的資料可視化」中 tap 檢視的部分。

#### 評估（2026-11-11）

- 已有：`BtTrace`（每 tick 一筆，只記狀態有變的節點）、`BtTreeInfo`（每次 activate 一筆：索引 → 實例路徑、種類、parent、樹檔 sha256），與 key tap 一同錄進 mcap（`ros2msg` + `cdr`，zstd）
- 缺口：
  1. 只記變化：任意時刻的狀態要從最近的 `BtTreeInfo`（全 IDLE）一路套上來；執行中才打開 trace tap、或 tap 佇列丟過資料時，變化鏈接不上
  2. G3「本輪有被 tick」重現不了：被 tick 後仍回 RUNNING 的節點不在 trace 裡
  3. trace 沒有即時通道：tap 只到 ROS topic 與 mcap，extension host（Node）收不到 topic，只連得到 agent
  4. 鍵的值不在 trace 裡，只能從 key tap 的 channel 取
  5. 大圖統計（`BoxStats`）沒有錄進 mcap，大圖無法回放
- 外部工具：Foxglove 新版官方 binary 含閉源功能；開源的 v1 由 Lichtblick（MPL-2.0）延續。兩者都能直接開我們的 mcap、經使用者自行執行的 foxglove_bridge 看即時 topic（框架仍不開網路埠），但都沒有行為樹面板。TS 端讀 mcap 的 `@mcap/core`、`@mcap/browser`（MIT）、`@mcap/support`（壓縮）可用（S0-2 改為不依賴 `@mcap/support`，見 V3）；rosmsg 解碼套件 `@foxglove/rosmsg`、`@foxglove/rosmsg2-serialization`、`@foxglove/cdr` 亦為 MIT（S0 確認）

#### 定案（2026-11-11）

1. **範圍**：只做行為樹回放與 tap 內容的檢視；gRPC / WebSocket adapter 與自訂 IDL 留在 §8
2. **行為樹回放放在我們自己的 viewer**（不做 Foxglove 面板，之後需要再另做成 Foxglove extension）。另立開發標準「**錄製檔自足**」：只拿 mcap，不靠專案、不靠 extension 也能完整解讀（要記錄哪些內容見下方待決 D）
3. **tap 檢視 = V1 + V2**：V1 文件說明用 Foxglove / Lichtblick 開 mcap、接 foxglove_bridge；V2 在 VS Code 內做少量面板：數值欄位曲線、訊息樹、影像，3D 只做基礎點雲。這部分盡量與既有專案隔離，自成獨立的一包（形式見待決 V）
4. **資料來源**：先做錄下的 mcap（離線）；即時歷史經 agent 傳到編輯器（tap 的新目的地，見待決 L），同樣要有定期快照
5. **跳轉靠記錄端的 checkpoint**（不在 viewer 端自己算關鍵幀）；設計見待決 C
6. **`BtTrace` 新增 `uint32[] ticked`**（本 tick 被 tick 的節點），回放的實色與即時顯示（G3）同義。只新增欄位、不改既有欄位的意義；注意訊息型別的 hash 會變（新舊版本的 ROS 訂閱者不相容），舊 mcap 帶著自己的 schema，viewer 讀不到 `ticked` 時改以「本輪有變化」顯示並註明
7. **樹檔對不上**：sha256 相同時在原本的樹分頁以唯讀的回放模式顯示（SubTree 照 G2 可開啟 `nav/approach`）；若待決 D1（樹檔存成 mcap attachment）定案，回放一律用錄製檔內的樹檔，不再有對不上的情況；不依名稱硬對
8. **時間軸**：橫軸為 `BtTrace.stamp`（tick 的 ROS 時鐘，重播時即模擬時間）；逐 tick 前後步進、跳到選取節點的下一次變化、跳到下一次 root 完成（需錄了 `status` 輸出的 tap，否則該按鈕停用）、播放 / 暫停 / 速度；每次 activate 為一段，段落間標出斷點
9. **多個 block、多個檔案**：一次回放可開多個 mcap（同 §4.7 `file: [a, b]`）；每個 behavior block 一條時間軸，所有回放面板共用一個時間游標（由 viewer 持有）
10. **資料視圖的鍵**：有錄 key tap 就顯示當時的值，沒有則顯示「未錄製」；大圖統計不回放（限制，見待決 D5）
11. **CLI**：`fw bt trace <mcap> [--block <名稱>] [--at <時間>]` 以文字輸出某時刻的狀態，供沒有編輯器時使用，並作為 TS 重建結果的對照
12. **步驟**（待決項定案後再細分）：
   - [x] S0 授權確認；在 Node 讀我們錄的 mcap（zstd、cdr 解碼）；量一小時 trace 的檔案大小與索引時間
   - [x] S1 記錄端：checkpoint、`ticked`、key tap 補送、attachment / `fw_run` metadata、session 與固定錄製路徑（R1、R2、R4）
   - [x] S1b `fw bt trace`、`fw rec list|show|recover|rm|prune|note`（R5–R7、R9）
   - [x] S2 viewer：讀檔與時間軸
   - [x] S3 樹分頁的回放模式
   - [x] S4 曲線、訊息樹、影像、點雲面板
   - [x] S5 即時 stream
   - [x] S6 文件；測試（Linux e2e 產生 fixture mcap、TS 單元測試、VS Code suite）

#### 定案（第二批，2026-11-11）

- **C：checkpoint**
  - C1 新訊息 `fw_msgs/msg/BtCheckpoint`，獨立 channel `/fw/tap/<box>/<block>/_checkpoint`（與既有的 `_trace` 同樣以底線開頭，不與使用者的埠名相撞，S0-4；不在 `BtTrace` 加旗標）：跳轉時對該 channel 的訊息索引二分搜尋，再從該時間讀 trace，套用 `tick_seq` 較大的變化
  - C2 內容：每個節點的目前狀態、最後結果、最後被 tick 的序號（同 `BoxStats::trees`），與 root 自哪個 tick 起 RUNNING；不含鍵的值（見 D3）
  - C3 checkpoint 是 trace tap 的一部分，只在該 trace tap 開著（record / publish / stream 任一）時送：activate、每個週期、tap / stream 剛打開、剛丟過資料後的下一個 tick。沒開 tap 時什麼都不送、不錄；tap 剛打開時的 checkpoint 取自執行中本來就維護的節點狀態（G1 / G3 的同一份資料）
  - C4 週期寫在 trace tap 上：`taps: [{ trace: nav, record: true, checkpoint: 1s }]`，依 ROS 時鐘（同資源 tap 的 `period`）；不寫時預設 3s
  - C5 `tick_seq` 不連續即斷鏈，viewer 標示缺資料並等下一個 checkpoint
- **D：記錄內容（錄製檔自足）**
  - D1 樹檔原文（含所有 SubTree 檔）存成 mcap attachment，以 sha256 去重：每個錄製檔各自帶當次執行的樹檔（執行中不能改圖，一個檔只有一版），不另存跨檔的版本歷史；`BtTreeInfo` 保留並寫明索引順序
  - D2 圖用到的 block 的 manifest 片段存成 attachment（埠型別、`bt_kind`），範圍同 D1
  - D3 鍵的值：viewer 取該 key tap channel 在該時刻之前的最後一筆（開檔時掃描全檔，建每個 channel 的（時間, 位置）索引，大檔顯示進度；錄製端保留 mcap 的 message index，S0-3）；key tap 補送目前值：tap 剛打開時、activate 套用初值後各一次（初值寫入不經過 `key_written`，處理見 S1-7）
  - D4 圖檔存成 attachment，加 metadata `fw_run`（run id、fw 版本、ABI、box、是否 sim time）
  - D5 `BoxStats` 錄成 `/fw/stats/<box>`（mcap `json` 編碼），行程框設定 `stats_record: <週期>`，不寫不錄
  - D6 生命週期事件 `/fw/events/<box>`（json）：configure、activate、崩潰重啟、參數 commit / 熱重載，作為時間軸的分段與標記
  - D7 M9 做 D1–D4；D5、D6 寫進「錄製檔自足」標準，放 §8
- **V：獨立的一包**
  - V1 `fw/viewer/`：獨立 npm 套件與 VS Code extension，以唯讀 custom editor 開 `.mcap`，提供時間軸與曲線 / 訊息樹 / 影像 / 點雲（`PointCloud2` 的 xyz 與單一欄位著色）面板，不 import editor 的程式碼
  - V2 viewer 以 extension API 匯出時間游標與 channel 讀取，fw editor 樹分頁的回放模式呼叫它；沒裝 viewer 就沒有回放，其他不受影響
  - V3 rosmsg 解碼套件不是 MIT 系就自己寫 cdr 解碼（schema 都是 `ros2msg`，範圍有限）。S0 結果：都是 MIT，直接用 `@foxglove/rosmsg` + `@foxglove/rosmsg2-serialization`，不自己寫（S0-1）；mcap 用 `@mcap/core`（+ Node 端 `@mcap/nodejs`），chunk 解壓直接用 `@foxglove/wasm-zstd` 與 `@foxglove/wasm-lz4`（皆 MIT），不依賴 `@mcap/support`（它帶進 protobufjs、long，S0-2）；mcap 常見的 chunk 壓縮只有無壓縮、`lz4`、`zstd`，三者都支援（fw 的錄製都是 zstd，lz4 給外部工具錄的檔），其他壓縮名稱給明確錯誤
- **L：即時 stream**
  - L1 tap 新增第三個目的地 `stream`，經 agent 到編輯器，適用所有 tap
  - L2 agent 的 socket 加二進位 frame：內容為 CDR 原樣（與錄製同一份序列化結果，不另外序列化），schema 每個 channel 只送一次；JSON 行維持給控制與統計
  - L3 一般 tap 照 agent 的略過規則丟；trace 依 C5 偵測斷鏈後經 agent 請求補 checkpoint，容器下一個 tick 送出

- **R：錄製檔的管理**（2026-11-11 定案）
  - R1 **session**：一次 launch 一個。session id 由產生出的 launch 檔在啟動時算一次，以環境變數傳給所有容器（直接 `ros2 launch` 也有）；外層重啟內層時 session 不變、run id 照舊換；單獨跑 `fw_container`（沒有該環境變數）時容器自己產生。格式 `YYYYmmdd-HHMMSS_<圖名>`，同一秒撞名加 `-2`（以原子的 mkdir 保證不撞名，S1-10）
  - R2 **固定路徑**：tap 錄製一律寫到 `out://runs/<session>/<box>-<run>.mcap`，`tap_record` 改為 `true` / `false`（取代 §4.10 M4 S6 的 URI 寫法，舊寫法為載入錯誤）；`<run>` 讓同一 session 內重啟的檔案不互相取代；放其他磁碟照舊以 symlink（`out/` 或 `out/runs/`）。其他 `out://` 寫入者可用 `{session}` 放進同一資料夾
  - R3 **不另外維護索引檔**：清單讀每個 mcap 尾端的 summary（metadata 與 attachment 有索引）；`.partial` 沒有 summary，只讀檔頭與 metadata
  - R4 `fw_run` 另加：專案的 git commit 與是否有未提交改動（不是 git repo 則留空）、session id；圖、樹檔、manifest 片段的 sha256；清單比對專案目前的檔案，標示「錄製後已改過」
  - R5 CLI：`fw rec list [--graph <圖>] [--since <時間>] [--json]`（每個 session 的時間、圖、各框、長度、大小、git、狀態）、`fw rec show <session>`（檔案、各框的 run、樹的版本與和目前檔案的差異）
  - R6 狀態：完成；錄製中（`.partial` 且寫入的行程還活著）；中斷（`.partial` 但行程不在，提示 `fw rec recover <session>`）。判定與 recover 的做法見 S1b-5、S1b-6（取代原本的「經 agent 確認」與「呼叫 `mcap recover`」）
  - R7 清理：不自動刪除；`fw rec rm <session>`、`fw rec prune --older-than <時間> | --keep <N>`，拒絕錄製中的 session，先列出檔案與總大小，`--yes` 才執行
  - R8 viewer 側邊欄列出 sessions，點選即開啟該 session 的所有檔案（第 9 項）；viewer 自己讀 mcap summary、不呼叫 `fw`（錄製檔自足：複製到沒裝 fw 的機器也能用）；刪除與 recover 只在 CLI
  - 舊的錄製檔（沒有 `fw_run` 或不在 `runs/` 下）列為「無 session」，只顯示檔案時間

- **L4：stream 積壓**（2026-11-11 定案）：每個 channel 依位元組預算，超過時丟該 channel 最舊的，丟棄數顯示在 viewer；trace 不丟（斷鏈由 C5 / L3 處理）；容器 → agent、agent → 編輯器兩段同一規則
- **R9**（2026-11-11 定案）：`fw rec note <session> "<文字>"` 在 session 資料夾寫 `notes.md`，記下這次執行的目的（併入 S1b）

設計討論結束（2026-11-11）。

#### S0 量測結果（2026-11-11）

- **授權**：`@mcap/core` 2.4.0、`@mcap/nodejs`、`@foxglove/rosmsg` 5.0.5、`@foxglove/rosmsg2-serialization` 3.1.2、`@foxglove/cdr` 3.5.1、`@foxglove/wasm-zstd`、`@foxglove/wasm-lz4` 皆 MIT；間接依賴為 MIT、ISC（md5-typescript）、BSD-3（heap-js）、0BSD（tslib）。`@mcap/support` 另帶 protobufjs（BSD-3）、long（Apache-2.0），不使用（S0-2）
- **方法**：產生器以 fw 的 `TapRecorder` 寫檔（與 box 相同：zstd、`ros2msg`、`cdr`），`BtTrace` 的 CDR 與 `bt_trace_codec` 逐位元組相同；`BtTreeInfo` 走 fw 的 codec；`ticked` 與 checkpoint 以手寫 CDR 模擬。合成負載：每 tick 10% 機率改變 2–8 個節點，checkpoint 每 3 s。Node 端只用檔內的 schema 原文即可解出 `BtTrace` / `BtTreeInfo`；checkpoint 跳轉後重播的狀態與從頭重播相同
- **一小時的結果**（macOS、Node 23）：

  | 情境 | 檔案 | 開檔（summary） | 全檔解碼＋建索引 | 跳轉 | 單步 |
  |---|---|---|---|---|---|
  | 10 Hz、60 節點、有 ticked | 1.2 MB | 1.6 ms | 62 ms | 2.7 ms | 1.4 ms |
  | 100 Hz、60 節點、有 ticked | 11.1 MB | 2.7 ms | 411 ms | 3.0 ms | 1.5 ms |
  | 100 Hz、60 節點、無 ticked | 11.0 MB | 2.3 ms | 390 ms | 3.9 ms | 2.0 ms |
  | 100 Hz、200 節點、每 tick 都改變、ticked 30 個 | 16.9 MB | 2.6 ms | 506 ms | 2.7 ms | 1.3 ms |

- **觀察**：約一半的檔案是 mcap 未壓縮的 message index（每則 16 bytes，100 Hz 一小時 5.5 MB）；trace 內容壓縮後 5.6 MB，`ticked` 幾乎不增加大小（合成資料的 `ticked` 每 tick 相同，實際壓縮率會差一些）。建索引的 heap 最多約 34 MB（不含 key tap channel）。單步的成本主要是每次重新解壓整個 chunk：viewer 快取目前所在的 chunk
- **S0-5**：S0 暫用的 checkpoint 欄位為 `tick_seq, stamp, status[], result[], last_tick[], root_since`（依 C2），正式定義於 S1；200 節點每筆約 2 KB

#### S1 實作時補定（2026-11-11）

- S1-1 `ticked`：本 tick 內執行過 `exec(n)` 的節點（即 `last_tick == tick_seq`，含回 SKIPPED 者，同 G3 / `BoxStats`）；同一 tick 被 tick 多次只記一次，依首次被 tick 的順序；halt 不算
- S1-2 `fw_msgs/msg/BtCheckpoint`：`uint64 tick_seq, int64 stamp, uint8 reason（ACTIVATE=0, PERIOD=1, TAP_ON=2, RESYNC=3）, uint8[] status, uint8[] result, uint64[] last_tick, uint64 root_since`；表示第 `tick_seq` 個 tick 結束後的狀態，`stamp` 為該 tick 的 stamp；`root_since` 為 root 開始 RUNNING 的 tick 序號（0：不在 RUNNING）；activate 時送 `tick_seq = 0`、全 IDLE
- S1-3 tap 剛打開：不在 agent 執行緒讀執行器，比照 T2 snapshot：樹正在跑則於該 tick 結束時送，閒置則派工作項目在樹的執行緒上送；順序 `BtTreeInfo` → checkpoint（`BtTreeInfo` 的送出一併移到這裡）
- S1-4 丟資料：`_trace`、`_tree_info`、`_checkpoint` 任一因佇列滿被丟即設 resync，下一個 tick 結束時補 checkpoint（RESYNC）；丟的是 `_tree_info` 時一併重送；補送的也被丟則旗標保留
- S1-5 `checkpoint:` 只能寫在 trace tap、須大於 0（否則載入錯誤，附錄 C）；依 tick 的 stamp 計時，時鐘倒退重新起算；經 agent 打開的 trace tap 用圖檔該 tap 的週期，沒有則 3s
- S1-6 `_checkpoint` 的 publish QoS 同 `_tree_info`（transient_local、depth 1）
- S1-7 activate 的初值寫入不經過 `key_written`（套用已到達的輸入則會）：activate 期間暫停 `key_written`，結束後每個有值的 key tap 送一次；tap 剛打開的補送同 S1-3
- S1-8 behavior block 的 key tap：mcap publishTime 為寫入該值的 tick 的 stamp（activate 時為當時時間），viewer 以 publishTime 對齊 `BtTrace.stamp`；值本身的時間若重要，應為訊息自己的欄位（如 `header.stamp`），框架不另存
- S1-9 錄製檔名 `<box>-<run id 前 8 個 hex>.mcap`，同一行程第二次起的 configure 加 `-2`、`-3`；完整 run id 在 `fw_run`
- S1-10 session：環境變數 `FW_SESSION`；產生的 launch 檔啟動時以 `os.mkdir`（原子，已存在即失敗）建立 `out/runs/<session>`，撞名依序試 `-2`、`-3`，因此不會撞名；`out/runs` 以相對 launch 檔的路徑寫入（同 `GRAPH`）；launch 結束時 `os.rmdir`（只刪得掉空資料夾）；`fw rec list` 不列空資料夾。容器拿到 `FW_SESSION` 但資料夾不存在為錯誤：不錄製、報 error，publish 照常。單獨跑 `fw_container` 時自己以同樣的 mkdir 規則建立
- S1-11 configure 時讀入、固定，建檔時寫入：attachment `graph/<圖檔名>`（圖檔原文）、`trees/<相對 `graphs/` 的路徑>`（本框 behavior block 用到的樹檔含 SubTree，sha256 去重；2026-11-14 更正，原寫「專案內相對路徑」，與實作及 S3 的紀錄不符）、`manifest/<box>.yaml`（本框 block 與樹葉節點的型別：埠名、埠型別、`bt_kind`）；metadata `fw_run`：`run_id, session, box, fw_version, abi（如 9/arm64）, sim_time, git_commit, git_dirty, graph_sha256, tree_sha256（逗號分隔）, manifest_sha256`；git 資訊以 `git -C <root> rev-parse HEAD` 與 `git status --porcelain` 取得，非 git repo 或沒有 git 時留空、不報錯
- S1-12 `fw::BtTrace` 加欄位改變 layout：`FW_ABI_VERSION` 8 → 9
- 實作時另定（2026-11-11，待使用者確認）：
  - activate 時一併歸零每個節點的 `last_tick` 與 `last_result`：`tick_seq` 從 1 重新起算，舊值會讓 G3 在重新 activate 後誤標「本輪有被 tick」，也讓 checkpoint 的內容與 `tick_seq` 對不上
  - 樹檔 attachment 名稱為 `trees/<相對 graphs/ 的路徑>`，內容相同（sha256）只存第一個；`TreeSpec`、`GraphSpec` 保留讀到的原文，attachment 與解析時是同一份
  - manifest 片段格式：`box`、`blocks`（每個 block 的 `name`、`type`、`inputs`、`outputs`，埠為 `{name, type}`）、`leaves`（葉節點型別的 `type`、`bt_kind`、`inputs`、`outputs`）
  - session 只在需要時保留：框有 `tap_record: true`，或 plugin 路徑用了 `{session}`；單獨跑的容器結束時刪除自己保留的空資料夾
  - session 不可用時只報一次 error；之後要求錄製的 tap 仍照常 publish，不算失敗
  - 錄製檔不再做單一寫入者檢查（檔名依框、行程、configure 次數，不會重複）
  - `fw::process_run_id()`、`TapRecording`、`Container::tap_recording()` 移到 core（ROS 端沿用同一個 run id）；sha256 移入 `fw_core`
  - 非資料觸發的 checkpoint（activate、tap 剛打開且樹閒置）以系統時鐘的當下時間為 stamp；之後若資料 tick 的 stamp 比它早，視同時鐘倒退，週期重新起算

#### S1b 定案（2026-11-11）

- S1b-1 mcap 函式庫：`fw/third_party/mcap/` 放上游 mcap C++ 0.8.0（MIT，與 Humble 的 `mcap_vendor` 相同版本、header 逐字相同，含實作的 `.inl`）；有 ROS 時用 `mcap_vendor::mcap`，沒有時編入這份並連系統的 zstd / lz4（brew / apt）。`fw rec`、`fw bt trace` 在 macOS 也能用；解碼用 core 的 `bt_trace_codec` 等，不需要 ROS
- S1b-2 `fw bt trace` 的重建：取 `--at` 之前最後一個 checkpoint，依序套用 `tick_seq` 比它大且 stamp 不晚於 `--at` 的 trace：有變化的節點更新狀態；`ticked` 的節點 `last_tick` 設為該 `tick_seq`，最後結果依執行器的規則推得（見下方實作時另定）；root 由非 RUNNING 變 RUNNING 時記 `root_since`。`tick_seq` 不連續（C5）時標示缺資料，從下一個 checkpoint 接續。節點名稱與父子關係取自 `_tree_info`
- S1b-3 `fw bt trace <mcap> [--block <名稱>] [--at <秒>] [--json]`：`--at` 為自該 block 第一筆 trace 起算的秒數，不寫時取檔尾；不寫 `--block` 時列出所有 block。文字輸出首行為框 / block、`tick_seq`、stamp、第幾段 activate、root 自哪個 tick 起 RUNNING，接著依樹的縮排每個節點一行（狀態、最後結果、`last_tick`，本 tick 有被 tick 的加 `*`）。不顯示鍵的值（任意型別需要 schema 解碼，留給 viewer）。`--json` 作為 TS 重建結果的對照
- S1b-4 `fw rec list [--root <專案>] [--graph <圖名>] [--since <時間>] [--json]`：專案根目錄同其他指令（往上找 `package.xml`），掃描 `out/runs/*/`；每個 session 一行：session、開始時間、圖名、各框（如 `front×2`）、長度（summary 的訊息起訖）、大小、git（短 commit，未提交改動加 `*`）、狀態、「已改」（圖檔或樹檔的 sha256 與目前檔案不同）、notes 第一行。`--since` 接受 `2026-11-10`、`2026-11-10T08:00`、`2h`、`3d`。`out/` 其他地方的 mcap 與 `runs/` 下沒有 `fw_run` 的檔，列在最後的「無 session」，只顯示檔案時間
- S1b-5 錄製中的判定：錄製端寫檔期間對 `.partial` 持有 `flock`（獨佔）；`fw rec` 以非阻塞的共享鎖試取，拿不到為錄製中、拿得到為中斷。不經 agent：行程結束時作業系統自動放鎖，與 agent 是否在、`XDG_RUNTIME_DIR` 是否相同無關，也不改協定。NFS、macOS Docker Desktop 的掛載上 flock 不可靠（這兩種情況 agent 的 socket 也連不到）
- S1b-6 `fw rec recover <session>`：自己實作，不依賴 Go 的 `mcap` CLI：以 mcap 函式庫逐筆讀 `.partial`（chunk 自動解壓），schema、channel、message、metadata、attachment 依序重寫成有 summary 的 `<名>.mcap`，讀到壞掉的尾巴即停；成功才刪 `.partial`，印出救回的訊息數與丟棄的位元組數。錄製中的檔拒絕
- S1b-7 `fw rec show <session> [--json]`：各框各 run 的檔名、run id、大小、長度、狀態、各 channel 訊息數；fw 版本、ABI、git；圖檔與每個樹檔標「相同 / 已改 / 已不存在」（sha256 對照專案目前的檔案）；notes 全文
- S1b-8 session 參數：完整名稱或唯一前綴；前綴符合多個時錯誤並列出候選
- S1b-9 `fw rec rm <session> [--yes]` 刪除整個 session 資料夾（含 `notes.md` 與寫到 `{session}` 的 plugin 輸出）；`fw rec prune --older-than <時間> | --keep <N> [--graph <圖名>] [--yes]`：`--older-than` 依 session 名稱中的時間（解析不了用資料夾 mtime），`--keep` 保留最新 N 個；錄製中的 session 一律跳過並說明；沒加 `--yes` 只列出檔案與總大小並提示，結束碼 0
- S1b-10 `fw rec note <session> "<文字>"`：附加到 `notes.md`，格式 `- 2026-11-11 14:03 <文字>`，不覆蓋；session 資料夾不存在為錯誤
- S1b-11 測試：macOS / TSan 以 fixture writer 測重建（checkpoint 接續、斷鏈、多段 activate）、list / show / rm / prune / note / recover（截斷的 `.partial`）與鎖；Linux 在 `check_fw_launch` 加 `tap_record: true` 的 behavior block，launch 結束後實際跑 `fw rec list`、`fw rec show`、`fw bt trace`
- 實作時另定（2026-11-11，待使用者確認）：
  - 最後結果的推得：被 tick 的節點，取該 tick 內它最後一次被設成的非 IDLE 狀態；沒有變化時取 tick 前的狀態（例如再回 RUNNING），tick 前是 IDLE 則為 SKIPPED（執行器回 SKIPPED 時不改狀態）。halt 的 trace 與前一個 tick 同 `tick_seq`，不算斷鏈
  - 自我檢查：重建途中遇到 checkpoint（activate 以外、狀態已知、`tick_seq` 相同）就比對，`--json` 輸出 `checked` / `mismatched`，文字輸出在不符時警示；之後以 checkpoint 為準
  - `--at` 選段：取第一筆 trace 不晚於該時刻的最後一段；checkpoint 不以 stamp 篩選（非資料觸發的 checkpoint 用系統時鐘，S1 實作時另定），依檔內順序套用到停下的那筆 trace 為止；同一 tick 的 checkpoint 保留該 tick 的 `ticked`
  - 第一個 checkpoint 之前的 trace（tap 執行中才打開）狀態未知，不視為斷鏈
  - 指定 session 與 `fw rec list` 一樣略過空資料夾；「已改」也包含專案裡已不存在的圖檔或樹檔
  - recover 先寫 `<名>.mcap.recovering` 再改名，失敗時不留半個檔；recover 期間對 `.partial` 持獨佔鎖，同時跑兩個 recover 不會互相覆蓋
  - 錄製端在 mcap writer 開檔之前先建立並鎖住 `.partial`，改名之後才放鎖，任何時刻都不會看到活著的寫入者留下沒上鎖的 `.partial`
  - Linux 端的 e2e 放在 `check_fw_job`（job 會自己結束，錄製檔正常收尾），不放 `check_fw_launch`（它的「空 session 會被刪除」檢查保留）
  - 觀察：框架 tick（例如 `Repeat` 要求的）的 stamp 是系統時鐘，資料 stamp 不是系統時間時（測試、重播舊資料）兩者混在同一條時間軸上；這是 M8 原有行為，S2 viewer 的時間軸要注意

#### S2 定案（2026-11-11）

- 修正 S1b 的觀察：ROS 框裡框架 tick 用框的 ROS 時鐘（sim time 時即模擬時間），只有資料 stamp 不是框的時鐘時（重播舊資料而沒開 sim time、測試手寫 stamp）才會混用兩種時間
- S2-1 `fw/viewer/`：獨立 npm 套件與 VS Code extension（`fw-viewer`），工具鏈同 editor（esbuild、tsc、`node --test`、`@vscode/test-electron`、React 19），版本固定，不 import editor；依賴照 S0：`@mcap/core`、`@foxglove/rosmsg`、`@foxglove/rosmsg2-serialization`、`@foxglove/wasm-zstd`、`@foxglove/wasm-lz4`
- S2-2 讀檔、建索引、解碼在 extension host（Node，隨機存取），webview 只收要顯示的已解碼資料；讀檔、索引、解碼、BT 重建放 `src/core/`，不 import `vscode`，可直接單元測試
- S2-3 開檔：先讀 summary（channel、統計、`fw_run`、attachment 清單），再讀每個 chunk 的 message index 建每個 channel 的（logTime, chunk, offset）陣列，不解壓；沒有 summary / message index 的檔（`.partial`、外部工具錄的）逐筆掃全檔，讀到壞尾巴即停；超過 300 ms 顯示進度；解壓過的 chunk 以 LRU 快取（暫定 64 MB）
- S2-4 開啟方式：(a) 唯讀 custom editor `fw.mcap`（`*.mcap`、`*.mcap.partial`）；(b) 側邊欄「fw recordings」列出 workspace `out/runs/*` 的 session 與「無 session」的檔，只讀 summary、不呼叫 `fw`，點 session 即在同一回放面板開啟其所有檔（第 9 項）。`.partial` 標「未完成」並提示以 `fw rec show` 確認是否錄製中（Node 沒有 flock，不以 mtime 猜）
- S2-5 一個回放面板 = 一組檔案 + 一個時間游標（絕對時間 ns）；每個 behavior block 一條時間軸；一般 tap channel 也列出，S2 只顯示訊息密度（內容面板 S4）
- S2-6 時間：BT lane 用 `BtTrace.stamp`（第 8 項），一般 channel 用 mcap logTime；步進一律依檔內 `tick_seq` 順序，不依 stamp 排序；同一段內 stamp 倒退時在 lane 標「時鐘不一致」，不修正
- S2-7 時間軸：activate 分段與斷點、C5 缺資料區；前後一個 tick、播放 / 暫停、速度 0.25×–8×（依 stamp 實時）、跳到下一次 root 完成。**改第 8 項**：root 完成從 trace 推得（`ticked` 加最後結果的規則），不需要 `status` tap；只有沒有 `ticked` 的舊檔改用 `status` channel，兩者都沒有則停用。「跳到選取節點的下一次變化」S2 只提供 API，按鈕在 S3
- S2-8 TS 重建逐條移植 `rec.cpp` 的 replay 規則（最後結果、自我檢查、分段），與 `fw bt trace --json` 完全相同（第 11 項的對照）
- S2-9 匯出 API（V2，S3 使用）：`openReplay(files)`、游標 `cursor` / `setCursor` / `onCursor`、`blocks()`、`treeState(block, t)`、`nextChange(block, node, t)`、`readChannel(topic, t)`（該時刻之前最後一筆，D3）、`attachments()`，附 `apiVersion`，editor 見不相容版本即停用回放
- S2-10 S2 的 webview：時間軸，加上檔案與 `fw_run`、channel 清單（topic、型別、則數、起訖）、游標時刻各 block 的狀態（與 `fw bt trace` 相同的縮排文字樹，S3 前暫代並作為 S2 的驗證）
- S2-11 測試：C++ 小產生器寫 fixture mcap 與對應的 `fw bt trace --json` 預期結果到 `fw/viewer/test/fixtures/`（多段 activate、斷鏈、tap 執行中才打開、`ticked`），fixture 提交進 repo（< 100 KB；改 codec 時要重新產生）；TS 單元測試（索引、`.partial` 掃描、重建與預期 JSON 相同、chunk 快取）；VS Code suite 以 custom editor 開 fixture、開側邊欄 session；Linux e2e 產生 fixture 屬 S6

- 實作時另定（2026-11-11，待使用者確認）：
  - 一個 block 的 `_trace`、`_checkpoint`、`_tree_info` 依檔內位置（chunk 在檔內的位置、訊息在 chunk 內的位置）合併成同一條事件序列，與 `fw bt trace` 讀檔的順序相同
  - 跳轉：重建時保留每個 checkpoint 之後的狀態，任一時刻從它之前最後一個 checkpoint 接著套 trace，結果（含 checked / mismatched）與從段落開頭走起相同（以 `expected.json` 驗證）
  - 步進：從游標所顯示的 tick 起，取檔內順序的下一筆 stamp 晚於游標的 trace（上一步反之）；stamp 倒退時，倒退的那個 tick 會與前一個 tick 一起顯示（fixture 的 nav 第 2 段 tick 2、3）
  - 同一個 block 出現在多個檔（session 內重啟）時各自一條 lane，名稱加 `#2`、`#3`
  - 時間軸範圍取所有 channel 的 logTime 與 BT stamp 的聯集
  - 從 trace 推 root 完成：只計狀態已知的 tick（缺資料區內的不算）
  - 錄製檔的 schema 沒有原文時（錄製端找不到 .msg），fw 自己的 4 個 BT 型別用 viewer 內建的定義（由 `fw_msgs/msg` 複製）
  - API：`openReplay` 回傳 `ReplayHandle`（`cursor`、`setCursor`、`onCursor`、`blocks`、`treeState`、`nextChange`、`readChannel`、`attachments`），另有 `replays()`、`onDidChangeReplays` 讓 S3 找到已開啟的回放；時間一律為絕對 ns（bigint）
  - 播放由 extension host 以 25 Hz 推進游標；鍵盤 ← / → 步進、空白鍵播放 / 暫停
  - 側邊欄「fw recordings」放在檔案總管內，不另開 activity bar 圖示；`out/` 下的 mcap 變動時自動重新整理
  - fixture 的一致性另設 ctest `viewer_fixture`：以當下的 `fw bt trace` 讀已提交的 fixture，結果須與已提交的 `expected.json` 相同（C++ 端改了規則或 codec 會在這裡失敗）；重新產生：`build/gen_viewer_fixture fw_msgs/msg viewer/test/fixtures`
  - 沿用 C++ 的行為：樹的資訊取「停下位置之前最後一筆 `_tree_info`」，第 1 段走到底時會取到第 2 段開頭的那筆；同一個檔只有一版樹（D1），不影響結果
  - 驗證頁面：以 headless Chrome 截圖檢查過一次（不列入自動測試）

#### S3 定案（2026-11-11）

- S3-1 進入回放：樹分頁既有的實例下拉選單另列 viewer 中已開啟、含用到此樹檔之 block 的回放（「回放：<session> · front/nav」）；viewer 面板每條 block lane 有「開啟樹」，以指令 `fw.tree.openReplay` 開該樹檔的分頁並綁定（只靠指令 id，不 import editor；沒裝 editor 不顯示）
- S3-2 沒裝 viewer 或 `apiVersion` 不符：選單不列回放，其他照舊（V2）；版本不符在 Output 留一行
- S3-3 樹檔一律用錄製檔內的版本：專案檔的 sha256 與錄製檔相同時在原分頁顯示；不同或不存在時分頁顯示橫幅「錄製時的樹檔與目前的不同」與按鈕「開啟錄製時的版本」（**按按鈕才開**，不自動開），開成唯讀虛擬文件 `fw-replay:`（內容取自 attachment，同一個樹編輯器，標題標「(錄製檔)」）；SubTree 檔以各自 attachment 的 sha256 比對；舊檔沒有 attachment 且對不上時該選項停用並說明，不依名稱硬對
- S3-4 回放中唯讀：不顯示 block 面板，不能拖拉、拉線、改屬性；文字改了同一檔使 sha 不同時關掉回放顯示、改顯示 S3-3 的橫幅，改回即恢復
- S3-5 節點對應：`BtTreeInfo.path`（實例路徑）對 `fw check` 的節點名稱，同執行中的 `treeLive` 規則；虛擬文件以 `--stdin-files` 把錄製檔的樹檔放在其專案路徑上檢查（需要專案）
- S3-6 顯示沿用執行中的樣式：狀態著色、本 tick 沒被 tick 的淡色（`ticked`；舊檔沒有時改「本 tick 有變化」並註明）、上次結果圓點；`known=false` 整棵樹灰、橫幅「tick N 之後缺資料，等下一個 checkpoint」；節點詳情只有狀態、上次結果、最後被 tick 的序號（次數與耗時沒錄，顯示「—」）；root 顯示「RUNNING，自 tick N 起」
- S3-7 鍵的值：資料分頁的鍵取 `/fw/tap/<box>/<block>/_key/<slot>` 在游標時刻之前的最後一筆（值與 stamp），沒錄顯示「未錄製」；回放中沒有 tap 開關
- S3-8 樹分頁的時間列（**放在分頁**）：游標時刻、tick 序號、第幾段；前 / 後一個 tick、上 / 下一次 root 完成、選取節點的上 / 下一次變化、播放 / 暫停、速度；共用 viewer 的那一個游標（定案 9）
- S3-9 API 增補（v1 未發佈，`apiVersion` 維持 1）：`nextChange` 加 `dir`；`step(block, dir)`、`nextCompletion(block, dir)`；`play(speed)`、`pause()`、`playing()`；`onDidClose`
- S3-10 SubTree（G2）：回放中雙擊 SubTree 開它的分頁並綁到同一個回放的 `nav/approach`，樹檔依 S3-3
- S3-11 測試：editor 單元測試（狀態 → 樹分頁的顯示：配對、缺資料、沒有 `ticked`、sha 不符）；editor VS Code suite 同時載入 viewer 開 fixture（選單出現回放、步進後節點顏色、鍵的值、SubTree 綁定、sha 不符的橫幅與虛擬文件）；viewer suite 補新 API
- 實作時另定（2026-11-11，待使用者確認）：
  - 介面文字照 editor 其他部分用英文：標題標「(recorded)」、按鈕「Open the recorded version」、時間列的 `⇤ root` / `◀ change` / `◀ tick` 等；上方的中文是意思
  - 專案裡沒有該樹檔時（viewer 的「開啟樹」或雙擊 SubTree），直接開錄製檔內的唯讀版本：沒有可以混淆的對象，不另顯示按鈕
  - viewer 的「Open tree」放在面板裡每個 block 狀態表的標題列（不放在時間軸 SVG 的 lane 標籤上）；裝了 fw editor（`fw.fw-editor`）就顯示
  - 下拉選單只列 block 的樹檔等於此檔的回放（根樹）；SubTree 的實例只從父樹雙擊開，因為實例與檔案的對應要看父樹
  - SubTree 介面鍵對到父樹的哪個鍵，取父樹檔案裡該 SubTree 寫的 `x: "{goal}"`（不等 `fw check` 的埠清單）
  - 沒有 `ticked` 的舊檔：viewer 的 `TreeState` 加 `changed`（最後一個 tick 設了狀態的節點），以它顯示實色
  - API 另加 `id`、`onPlaying`、`topics()`，`blocks()` 多 `hasTicked`、`completions`（`apiVersion` 仍為 1）
  - editor 啟動時就啟用 viewer（取得回放清單與其變動）；viewer 不在或版本不符只在 fw 的 Output 留一行
  - 唯讀以「拖曳門檻無限大」實作：`nodesDraggable={false}` 會讓 React Flow 收不到雙擊（SubTree 打不開）
  - 鍵值的時間顯示錄製時的 logTime（box 的時鐘）
  - fixture：新增 `replay.mcap`（真實樹檔 + SubTree + key tap + 斷鏈）與它的兩個樹檔，`replay.mcap` 也列入 `expected.json` 與 TS 重建比對；並更正 attachment 名稱為 `trees/` + 相對 `graphs/` 的路徑（`trees/trees/x.tree.yaml`，同 `container.cpp`），S2 的 fixture 原本少了一層
  - editor 的 VS Code 測試在 `viewer/node_modules` 存在時先 build viewer 並一起載入；不存在則跳過回放的測試

#### S4 定案（2026-11-11）

- S4-1 面板放在回放面板內、時間軸下方的面板區：可新增、關閉、拖曳排序、調整高度，窄時一欄、寬時兩欄；全部跟著 viewer 的同一個游標（定案 9）
- S4-2 新增面板：channel 清單每列有「訊息」，schema 為 `sensor_msgs/msg/Image`、`CompressedImage` 另有「影像」，`PointCloud2` 另有「3D」；曲線從訊息樹的數值欄位「畫曲線」（新圖或加到已開的圖）
- S4-3 訊息樹：該 topic 在游標時刻之前的最後一筆（D3），標 logTime 與距游標多久；逐層展開，陣列只列前 50 個（「還有 N 個」），位元組陣列只顯示長度；多檔同 topic 依時間合併
- S4-4 曲線：欄位路徑如 `pose.position.x`、`covariance[0]`（整數、浮點、bool），一張圖多條線；host 解碼整個 channel（大檔顯示進度），超過約 20 萬點才以 min/max 分桶抽樣；橫軸為錄製時間（同時間軸），有游標線，點圖跳到該時刻；**用 uPlot**（1.6.32，MIT，約 50 KB、無依賴，為大量時間序列設計）的框選放大、雙擊恢復，所有曲線圖共用橫軸範圍
- S4-5 影像：`sensor_msgs/Image` 的 `rgb8`、`bgr8`、`rgba8`、`bgra8`、`mono8`、`mono16`、`16UC1`、`32FC1`（16 位元與浮點依該張 min/max 縮放成灰階並標範圍），其他編碼寫明名稱；`CompressedImage`（jpeg、png）由瀏覽器解碼；標尺寸、編碼、`frame_id`、stamp
- S4-6 點雲：**用 three.js**（0.186.1，MIT；0.187.0 未滿兩週）。`PointCloud2` 的 x / y / z（FLOAT32 / FLOAT64），選一個欄位以 turbo 色表著色（min/max 自動或手動）；旋轉、平移、縮放、回到俯視、點大小、格線與座標軸；不做 TF，只顯示 `frame_id`；big-endian 或不支援的欄位型別寫明原因；每面板最多 200 萬點，超過均勻抽樣並註明
- S4-7 傳輸：影像與點雲在 host 整理成 typed array（點雲為 xyz `Float32Array` + 著色欄位）再送；頁面畫完才回覆，host 只送最新的一張（新的蓋過舊的），播放時資料太大就跳格
- S4-8 編碼：ros2msg + cdr 之外也支援 mcap 的 `json`（D5 之後的 `/fw/stats`）；schema 沒附定義時寫「錄製檔沒有這個型別的定義」
- S4-9 API：`ReplayHandle.openPanel(kind, topic, field?)`（之後 editor 樹分頁的鍵可一鍵畫曲線），新增不改版號（`apiVersion` 1）
- S4-10 版面：**平常的調整記在這台電腦**（`workspaceState`）；按「儲存版面」才寫入專案檔 `graphs/<圖檔名>.viewer.json`（與圖檔、`.graph.layout.json` 同處，可進版控；`.fw/` 被 `fw new` 的 `.gitignore` 忽略，所以不放那裡），以錄製檔 `fw_run` / attachment 的圖檔名找到它。開啟時有個人版面用個人版面，否則用專案檔；提供「還原專案版面」；沒有專案（直接開別處的 mcap）時只有個人版面。面板以 topic 名稱記錄，該回放沒有的 topic 略過
  - 寫進專案檔的缺點（2026-11-11 討論）：個人偏好互相覆蓋、調整就產生 diff、沒有專案時無處可存；因此只在明確「儲存版面」時寫檔
- S4-11 fixture：產生器另寫 `sensors.mcap`：小張 `rgb8`、`mono16` Image、png 的 `CompressedImage`、帶 `intensity` 的 `PointCloud2`（float32 與 float64 各一）、巢狀含陣列的訊息、一個 json channel，schema 文字都在檔內
- S4-12 測試：單元測試（欄位路徑、曲線抽樣保留 min/max、每種影像編碼轉 RGBA、點雲欄位擷取與抽樣、json 解碼）；VS Code suite（開各種面板，檢查畫出的點數、像素尺寸、點雲點數；游標移動更新；版面還原；`openPanel`）；headless Chrome 截圖檢查一次

S4 實作時另定（2026-11-11，待確認）：
- **新增面板的位置**：channel 清單（檔案表）每列有按鈕；因檔案表平常收合，面板區上方另有「Panels」列（選 topic + 按鈕）。兩欄的門檻為頁面寬 1100 px
- **曲線**：
  - 整個 channel 只抽樣一次（每桶保留第一、最小、最大、最後一點，最多 20 萬點）；放大後不重新抽樣
  - 橫軸預設為整段回放（與時間軸對齊），雙擊回到整段，而不是資料範圍；移動不到 3 px 的點擊才算跳到該時刻（拖曳是框選）
  - 不同 topic 的線以 `uPlot.join` 對齊，缺值處連線
  - 解碼結果依 topic + 欄位快取，直到關閉回放；同一 topic 的多個欄位只解碼一次
- **訊息樹**：預設展開兩層；數值、bool、整數（含 64 位元）葉節點有「plot」，已有曲線圖時出現「new plot / into …」選單
- **影像**：
  - 另接受 `8UC1`（同 `mono8`）
  - `32FC1` 的 NaN 顯示為黑色，min/max 只看有限值；以像素放大（pixelated）縮放到面板大小
  - `CompressedImage` 依 `format` 字串含 png 或 jpeg / jpg 判斷
- **點雲**：
  - 預設著色欄位為 intensity，沒有時取第一個非 x/y/z 的欄位，再沒有則用 z；可選任一數值欄位或不著色（灰色）
  - 點大小以螢幕像素計（1–10，預設 3）
  - z 朝上：格線在 x-y 平面，20 m、每格 1 m，座標軸 1 m
  - 第一張時相機對準點雲的外接球；min/max 留空為自動；抽樣取等間隔的索引
- **傳輸**：
  - 頁面 3 秒內沒回覆畫完時，host 照樣送下一張
  - 同一筆訊息（同一位置）不重送
  - 曲線不受「畫完才送」限制，只在讀取時每 200 ms 送一次進度
- **版面**：
  - 個人版面以圖檔名為鍵，同一張圖的所有錄製檔共用；沒有圖檔 attachment 時以檔案路徑為鍵
  - 專案檔以 `**/graphs/**/<圖檔名>` 在工作區找到的第一個為準（略過 node_modules、.git、out、install、build），檔名 `<圖名>.viewer.json`，內容 `{version: 1, panels: [{kind, topic, series?, height, options?}]}`
  - 「儲存版面」與「還原專案版面」都會清掉個人版面，之後這台電腦跟隨專案檔
  - 本次回放沒有的 topic 的面板不顯示，但保留在儲存的版面裡；面板高度限 120–2000 px
- **API**：`openPanel` 會把該回放面板帶到前面（不搶焦點）；也接受 ROS 1 寫法的型別名稱（`sensor_msgs/Image`）
- **json**：不看 schema，以 `JSON.parse` 解碼
- **fixture**：
  - `sensors.mcap` 附 `graph/sensors.graph.yaml`，用來測專案版面檔
  - `/odd` channel 沒有定義，用來測錯誤訊息
  - `--check` 只比對 expected.json，不檢查 `sensors.mcap`
  - VS Code 測試的工作區把它放在 `data/`（不在 out/ 底下），既有的錄製檔清單測試因此不受影響
- **其他**：
  - `webview.js` 因 three.js 增為約 0.86 MB
  - `npm audit` 的 4 個 moderate 都在開發工具（glob、minimatch，經由 mocha、vsce），不打包進擴充套件，未處理

#### S5 定案（2026-11-12）

- S5-1 **viewer 自己連 agent**：只收資料的小客戶端（socket 路徑規則同 editor 的 `agent_client.ts`），不 import editor（V1）；agent 不在時不啟動它，只顯示「沒有執行中的圖」
- S5-2 **開啟**：側邊欄「fw recordings」上方另有「Live」區，依 agent 的 `box_up` / `box_down` 列出執行中的圖與框；點一張圖開一個即時面板，含該圖所有框。即時面板就是 S2–S4 的回放面板（時間軸、BT lane、四種面板），資料來源換成記憶體中的滑動視窗；游標預設跟著「現在」，拖到過去即停止跟隨，出現「回到即時」
- S5-3 **依需要開 stream**：面板開了某 topic（或樹分頁綁了某 block）才向 agent 要它的 stream，沒有人看時 agent 叫框關掉（同 `stats_on` / `stats_off`）；任何可 tap 的輸出、trace、key 都能 stream，不必先寫在 `taps:`；圖檔不能寫 `stream:`
- S5-4 **channel 清單**：即時面板列出框的所有可 tap 項目（輸出、trace、key、資源），來源為框在 `hello` 時送出的可 tap 清單（新增）加上統計中的 tap
- S5-5 **滑動視窗**：放在 extension host 記憶體，每個 channel 一份位元組預算（L4），超過丟最舊；預設每 channel 16 MB、合計 256 MB，VS Code 設定可改。BT 重建需要 checkpoint：丟到某 checkpoint 之前時，視窗起點移到下一個 checkpoint
- S5-6 **trace 的「不丟」**（L3 / L4 的解讀）：一般 channel 丟最舊；trace 不走「丟最舊」，超過預算時丟掉該 block 尚未送出的 trace 並請框補 RESYNC checkpoint（S1-4），viewer 依 C5 標示缺資料；容器 → agent、agent → viewer 兩段同一規則
- S5-7 **二進位 frame**：以首 byte 區分，JSON 行以 `{` 開頭，二進位 frame 為 `0x00` + `u32 長度` + `u32 channel id` + `i64 logTime` + CDR payload（little-endian）；某 channel 第一次送出前先送一行 `{op:"channel", id, box, pid, topic, type, schema, encoding}`，schema 每條連線每 channel 只送一次（L2）；channel id 由 agent 依每個客戶端重新編號
- S5-8 **框這一端**：tap thread 序列化之後，除了原本的 `tap_sink`（record / publish），另交給 AgentLink 的 stream 佇列（同樣依 channel 預算），由 AgentLink 的執行緒寫 socket，tap thread 不被擋；純核心建置（macOS）可 stream BT 型別（測試用），其他型別的 schema 原文靠 ROS 端找 `.msg`，在 Linux 驗證
- S5-9 **editor 樹分頁**：即時面板也出現在 viewer 的 `replays()`（標 live）；樹分頁的下拉選單另列「即時歷史：<圖> · front/nav」，沿用 S3 的回放綁定（時間列可往回拖）；原本以統計顯示的即時狀態不變、兩者並存；`apiVersion` 維持 1（v1 未發佈）
- S5-10 不提供把視窗存成 mcap，要留存用 `tap_record`
- S5-11 測試：C++ 容器 → agent → 測試客戶端（依需要開關、預算丟最舊、trace 超過補 checkpoint、多客戶端各自的預算），macOS / TSan；viewer 單元測試（frame 解析、滑動視窗）、VS Code suite 以假 agent（Node socket server 送 fixture 的 CDR）測即時面板、跟隨 / 停止跟隨、樹分頁綁定；Linux 實際 launch 一張圖，以 viewer 的客戶端收到 trace 與一般型別的 tap

S5 實作時另定（2026-11-12，待確認）：
- **連線時機**：viewer 只在側邊欄「Live」節點展開時、或有即時面板開著時連 agent（Live 預設收合）；一直連著會讓 agent 永遠不會閒置結束（§4.11 的 60 秒規則；editor 的 VS Code 測試因此發現）。連著時會 subscribe，所以各框照 §4.11 每秒送統計
- **預設 stream**：即時面板開啟時，自動 stream 該圖所有 behavior block 的 trace（時間軸的 lane 就是即時面板的主體）；手動取消後不再自動開。其他項目在面板的「N of M streamed」清單勾選，或開面板時自動開
- **資源**：stream 需要已有週期的資源 tap（圖檔 `taps:` 或 editor 開過），沒有時拒絕並說明，清單裡的勾選框停用；框架不猜週期
- **可 tap 清單**：框在 configure 之後才知道，因此不只放在 `hello`，變更時送 `tappable {items}`（agent 推給訂閱者，也放進 `box_json`）
- **開頭**：框裡某項 stream 剛打開時送 tree info + TAP_ON checkpoint（若同時在錄製，錄製檔裡也會多這一筆）；已經在 stream 的項目有新的觀看者、或 trace 在某一段丟了資料，agent 送 `resend {kind, name}`：trace 送 tree info + RESYNC checkpoint，key 送目前值，資源下一次取樣即使沒變也送
- **協定細節**：agent → 框 `stream {id, kind, name, on}`，回覆沿用 `tapped {id, error}`；框 → agent 的 `channel` 多帶 `tap`（框內編號）、`kind`、`name`、`trace`、`block`、`port`；frame 的 logTime 為框的時鐘在 tap 執行緒寫出時（同錄製檔的 log time），即時視窗裡 publishTime 等於 logTime（frame 不帶 envelope stamp）
- **框端預算**：每 channel 16 MB 固定（不開放設定）；VS Code 設定只管 viewer 視窗（`fw.viewer.live.channelBudgetMB` 16、`fw.viewer.live.totalBudgetMB` 256）。agent 讀 socket 的緩衝改為 64 KB；收到一半的 frame 時，box 連線的緩衝上限放寬到 16 MB + 一個 frame
- **視窗**：
  - 每 500 ms 有新資料才重建一次（BT 重建走過整個視窗；trace 解碼一次就留著），重送頁面的 init，曲線重算
    - 2026-11-13 補定（review E6）：BT 的時間軸改為跟著視窗更新，不再每次走過整個視窗。`LiveFile` 為每個行為 block 保留一份依到達順序排列的事件（`btEvents`），`BtBlock.sync` 只處理新到的事件與從前端丟掉的事件；丟掉前段後，留下的那一段從它的第一個 checkpoint 接續，結果與整個重建相同（單元測試以隨機事件與 fixture 逐項比對）。無法接續時（剩下的部分從 trace 開始、有訊息解不開）整個重建。實測 16 MB 的視窗（約 18 萬筆事件）每次更新由約 137 ms 降到約 2 ms。重送頁面的 init 與曲線重算不變
  - 一張圖一個即時面板；同一個 topic 在重連或框重啟後接在原本的 channel 後面
  - trace 修剪時保留最新的 tree info，丟到下一個 checkpoint 為止
- **跟隨**：seek、步進、跳 root、播放都會停止跟隨；「back to live」回到最新
- **editor**：下拉選單寫「live history <圖檔名> · front/nav」；即時面板沒有 attachment，樹檔 sha 不同時照 S3-3「舊檔沒有 attachment」的規則停用
- **測試**：
  - Linux e2e 用 Python 寫的客戶端（fwdev 沒有 Node），不是 viewer 的 TS 客戶端；TS 的 frame 解析由單元測試涵蓋。為此新增 sample driver `pose_drip`（每 50 ms 一筆，共 80 筆）
  - 樹分頁綁定以 viewer 的 API 驗證（viewer suite），editor 的 VS Code suite 沒有加測試
- **觀察**：只連 agent、不連 ROS，所以即時面板看得到所有可 tap 的東西，不必先寫在 `taps:`

#### S6 定案（2026-11-12）

S2–S5 已各自帶了 fixture、TS 單元測試與 VS Code suite；S6 補文件、viewer 的交付與真實環境的端對端測試
- S6-1 **使用手冊**：`usage.md` 第 9 章之後新增「回放與即時檢視」：開 `.mcap`、側邊欄的錄製清單、時間軸操作、四種面板與專案版面、Live 與即時面板（跟隨、back to live、勾選 stream、預算設定）、editor 樹分頁的回放下拉選單
- S6-2 **API 指南**：§11.7 tap 表加 `checkpoint`（trace tap，預設 3s）、`stream` 目的地（由 viewer 開關、不寫進圖檔）、key tap 補送；§13.7 加用 viewer 看 trace 與回放
- S6-3 **Foxglove / Lichtblick**（定案 3 的 V1）：放在 S6-1 那章的一節：直接開 mcap、使用者自行執行 foxglove_bridge 看 `/fw/tap/...`（框架不開網路埠）
- S6-4 **已知限制**：大圖統計不回放（D5、D6 在 §8）、舊 mcap 沒有 `ticked`、框端每 channel 16 MB 固定預算；未實測清單加 Dev Container 內實際操作 viewer
- S6-5 **viewer 的交付**：viewer 加 `.vscodeignore`（只帶 dist 與 wasm）與「dist 的每個 bundle 都在 .vsix 內」的檢查；`build_base.sh` 產出 `fw-viewer.vsix`，`Dockerfile.base` 放進 `/usr/local/share/fw/`，`fw new` 的 `devcontainer.json` 一併安裝，`accept_base.sh` 檢查它在 devcontainer 指定的位置
- S6-6 **版本**：viewer 的版本須與 fw、editor 相同，`build_base.sh` 不同就停止
- S6-7 **Linux 端對端**：`test_editor.sh` 另跑 viewer 的 e2e suite（真的 `fw launch`、`fw_container`、`fw_agent`）：Live 列出圖 → 即時面板的 trace lane → 錄製檔出現在 session 清單 → 開檔回放；viewer 的 TS 客戶端因此在真的 agent 上驗證
- S6-8 **fixture 過時檢查**：`viewer_fixture` 測試除了 `expected.json`，mcap 本身與 generator 的輸出不同也失敗（改了訊息定義忘了重產時抓到）
- S6-9 **全套驗證**：macOS、TSan、Linux 全套、viewer 與 editor 的所有 suite；結果記在此處，並更新 P7 的觀察

S6 實作時另定（2026-11-12，待確認）：
- **fixture 的比對**：`viewer_fixture` 在暫存資料夾重新產生全部 7 個檔，與已提交的比對，列出不同的檔名。mcap 比對解壓後的內容（依檔內順序的 header、schema、channel、每則訊息、attachment、metadata、statistics；不含索引的位移），不比對位元組：Linux 與 macOS 的 zstd 版本不同，同樣的內容壓出不同的位元組（Linux 上逐 byte 比對因此失敗）；`.partial` 檢查它是已提交 `front.mcap` 的前 55 %；樹檔與 `expected.json` 逐字比對。為此修正產生器：mcap 的 attachment 沒設 `logTime` / `createTime`（未初始化的值，`replay.mcap`、`sensors.mcap` 每次產生都不同），改為 0；fixture 已重新產生（只有這兩個欄位不同）
- **viewer 的 .vsix**：只帶 `dist/extension.js`、`webview.js`、`webview.css`、兩個 wasm 與 `package.json`（8 個檔、約 430 KB；不帶 source map）；`build_base.sh` 的檢查對兩個擴充功能都看 dist 的 `*.js`、`*.css`、`*.wasm`
- **.deb**：`package.sh` 的原始碼複本也排除 `viewer/`（與 `editor/` 相同，不帶 node_modules）
- **e2e 的形式**：viewer 自己的 `test/e2e`（`run.ts --e2e`），不放在 editor 的 e2e 裡；以 `--vsix` 解開打包好的 `.vsix` 載入，驗證的是交付的那一份。`test_editor.sh` 在 editor 的 e2e 之後跑它；`--all` 另跑兩者的替身 suite
  - 測試圖不是 job（`pose_drip` 80 筆之後框仍在），以 SIGINT 結束 `fw launch`；斷言錄到的最後一筆 pose 能解碼，不要求 80 筆都到（停止時才送到第 50 筆左右）
  - 容器的 Node 22.11 下 vsce 4.1.0 載入 ES module 失敗，`test_editor.sh` 打包時加 `NODE_OPTIONS=--experimental-require-module`（22.12 起不需要）；`build_base.sh` 在主機打包，不受影響
- **S6-9 發現並修正**：viewer 的「Save layout」以 `fs.writeFile` 直接寫 `graphs/<圖>.viewer.json`，檔案先被建立、內容後到，同時讀它的人（另一個視窗、git、測試）可能讀到空檔；VS Code suite 的版面測試 4 輪失敗 1 次（`Unexpected end of JSON input`）。改為寫暫存檔再 rename，修正後連跑 5 輪皆過
- **S6-9 另發現並修正**：viewer 的 VS Code 測試在 Linux 上 VS Code 一啟動就停住（沒有視窗、沒有 extension host，CPU 0，兩次皆同），原因是 `run.ts` 給的 `XDG_RUNTIME_DIR`（假 agent 用的資料夾）不存在，VS Code 本身也拿到它；改為先建立。macOS 不受影響，所以 S5 沒發現
- **驗證**（2026-11-12）：macOS `ctest` 109/109（第一輪 `period` 失敗一次，見 P8）；TSan `agent`、`behavior` 通過、沒有 race 警告；Linux fwdev 132/132；viewer 單元 14、VS Code 8（macOS 另以 .vsix 跑一次；版面修正後連 5 輪）；editor 單元 103、VS Code 73；Linux 容器：editor e2e 7、viewer e2e 1（3 輪）、viewer 替身 8、editor 替身 69（沒有 viewer 的 node_modules，跳過回放的 4 個）。`test_editor.sh --all` 沒有整支重跑一次，修正後是分段跑的
- **P7**：這輪 Linux 全套與 TSan 都沒有出現
- **macOS 也以 .vsix 跑過一次** viewer 的替身 suite（`run.js --vsix dist/fw-viewer.vsix`，8 passing），不列入 `npm test`
- **文件**：
  - usage.md 新章為第 10 章，原第 10–13 章順延為 11–14；api_guide 指向「除錯」的兩個連結原本就差一章（寫第 9 節），一併改為第 11 節
  - Foxglove / Lichtblick 一節的 foxglove_bridge 指令沒有在 fw 容器內實跑，標「未實測」
  - 介面上的字照實際的英文按鈕寫（`Save layout`、`back to live`、`Open tree`、`◀ tick`）

### 審視與長測（2026-11-13 進行，已結案 2026-11-14）

M9 結案後對整個框架做了一次審視，並以 `ekf_nav`（4 框 19 block，現為 `fw/examples/ekf_nav/`）做長時間測試。原本分開的審視計畫與長測報告整理於此；由此產生的規則已寫入 §4.3、§4.7、§4.10、§4.11、§5，下面只記範圍、結果與量測數字。尚未處理的項目列在 §8「審視留下的小項」。

#### 範圍

- 靜態閱讀：`container.cpp` 的排程、資源、EOS、tap、計時器；`agent.cpp`、`fw_agent.cpp`、`stream_queue.hpp`、`tap_recorder.cpp`、`fw.cpp`、`fw_container.cpp`、`file_watch.cpp`、`data_file.cpp`；viewer 的 `agent_stream.ts`、`live.ts`、`replay.ts`、`bt.ts`、`mcap.ts`
- 沒有深入看的：editor 的 webview（`main.tsx`、`tree.tsx`）；`validate.cpp`、`bt_exec.cpp`、`bt_xml.cpp`、`tf.cpp`、`rec.cpp` 的 prune 只看了相關片段
- 長測：4 小時 38 分，869 項檢查。受測的是修正前的程式，Linux 容器
  - 模擬使用者：`fw new`、建 block、六種故意的錯誤（打錯字、參數鍵錯、參數沒接、簽名錯、tap 型別錯、跨框接錯）、線上改參數、對 `fw launch` 送 SIGHUP 與 SIGKILL
  - 22 輪循環，每輪：重編、`nav_live` 執行 5 分鐘並錄製、線上改參數與復原、熱重載 GPS 設定、呼叫 reset 服務、正常停止、兩次 `lossless` 重播評估並比對、一般重播、匯出行為樹追蹤、執行 30 秒後整組 SIGKILL、`fw rec recover`、再啟動一次
  - 90 分鐘連續執行，每 15 分鐘讓 `mission` 框 abort 一次

#### 修正的問題

| 編號 | 問題 | 處置 |
|---|---|---|
| B1 | `fw launch` 收到 SIGHUP 或被 SIGKILL 後，整張圖留在背景繼續執行 | SIGINT、SIGTERM、SIGHUP 一律轉成 SIGINT；Linux 上 `fw launch` 被 SIGKILL 時圖也會停（§5「`fw launch` 的停止」）。`fw_launch` 測試涵蓋三種訊號 |
| B2 | 行程異常結束時，低流量框的錄製檔最後一段全部遺失（mcap 的 chunk 未寫滿就不落盤） | chunk 寫滿 768 KB 或開啟超過 1 秒即收尾（§4.10）。SIGKILL 後救回的筆數：`est` 0 → 約 1445、`mission` 0 → 約 2895（30 秒的資料幾乎全部）；檔案大 1.5%–8% |
| B3 | `lossless` 重播的資料跨框時靜默遺失 | 定案為警告：`lossless` 的 driver 有輸出跨框時於執行期警告；接收框在跨框輸入結束時回報遺失筆數（§4.7）。跨框背壓不做，成本太高 |
| P7–P10 | 四個偶發的測試失敗 | P7、P8、P9 是測試的問題，P10 是 `fw_agent` 閒置離開時的競速，皆已修（§8「可能的 bug」） |
| E1–E6 | agent、viewer、tap 路徑上的效能：緩衝區的 O(k²) 處理、每塊資料重新串接、時間軸的線性搜尋與整個重建、每筆訊息多餘的複製與配置、逐 frame 的 `send()` | 完成，對外行為不變。E1：100 B 的 frame 由 207 MB/s 到 14 GB/s；E2：5 MB 的 frame 由 13 ms 到 0.35 ms；E6：16 MB 的視窗每次更新由約 137 ms 到約 1.7 ms |
| E9 | 任一來源結束後，每個處理函式完成都整框評估 EOS，吞吐量剩 28%–36% | 分兩步改為只評估可能受影響的 block（§4.3「已知成本」）。有來源結束後的吞吐量：串接鏈 98%–99%、融合 block 94%–98%、帶資源 97%–98%、會 call 服務 84%–90% |
| (a)–(e) | E9 過程中發現的五個既有 EOS bug：重啟後不再評估 EOS；資料還在等 latest 時處理函式被當成已完成；重啟失敗而無實例時不結束；受阻的 reply / request 沒有標成可執行；`claim_inner` 與重啟之間的 data race | 已修，規則見 §4.3 |
| (f)–(h) | 把行為樹、plugin、跨框加入隨機圖測試後發現的三個既有問題：worker 等資源時全框鎖死；每次都還有下一筆的 block 佔住 worker；框與框互相有資料往來時跨框 latest 互等 | 已修，各有固定的回歸測試（§4.3） |
| — | 只有 `PERIOD` 的 block 下游接不停也不等待的迴圈（`Repeat(-1)` 等）時互等 | 規則本身的組合，不修；載入時警示 `endless_loop`（§4.3） |

#### 只量測、沒有修改的

| 編號 | 量測結果 | 結論 |
|---|---|---|
| E7 | 每次呼叫處理函式配置 6 次（寫入資源時 13 次），耗時 0.4–1.1 µs | 不做：1 kHz 的 block 每秒約 1 ms |
| E8 | 跨框送出時信封多一次複製：1 KB 0.1 µs、64 KB 1.6 µs、1 MB 24 µs、8 MB 398 µs | 有 MB 等級的跨框資料時再做 |
| E10 | 閒置的框每秒醒約 130 次（Linux），CPU 約 0.4% 核 | 不急；電池供電的機器上才需要處理 |

量測以 `bench_hot`（`allocs`、`eos`、`idle`）與 `bench_send` 在 Release 建置下進行。E8 不含 codec 序列化的時間。

#### 長測結果

| 項目 | 次數 | 結果 |
|---|---|---|
| 位姿輸出頻率 `/nav/pose` | 83 | 全部約 50 Hz |
| SIGKILL 之後再啟動 | 22 | 全部正常，49.90–50.14 Hz |
| 地圖輸出頻率 | 22 | 全部 0.500 Hz |
| reset 服務、線上改參數與 discard、熱重載 GPS 頻率 | 各 22–23 | 全部成功 |
| 正常停止（結束碼 0、無殘留行程、log 無錯誤） | 22 | 全部通過 |
| `lossless` 重播評估 | 44 | 全部完成，無遺失；每輪的兩次結果完全相同（更新次數、GPS 次數、最後位置到小數第 9 位） |
| 錄製檔狀態、備份輪替、store 檔完整 | 各 22 | 全部通過 |
| 六種故意的錯誤 | 各 1 | 都被擋下並給出訊息 |
| `fw launch` 收到 SIGHUP、SIGKILL | 各 1 | 失敗（B1，修正前的程式） |
| SIGKILL 後 `fw rec recover` | 22 | 成功，但低流量的框救回 0 筆（B2，修正前的程式） |

- 90 分鐘連續執行：`mission` 框 abort 6 次，每次都在 2 秒後重啟並回到 active；結束時 `fw launch` 的結束碼為 5，符合預期
- 資源（90 分鐘，開始 → 結束）：

  | 框 | RSS | 斜率 | 執行緒 | fd |
  |---|---|---|---|---|
  | `est` | 34.8 → 38.1 MB | +0.5 MB/h | 29 → 30 | 36 → 36 |
  | `io` | 32.6 → 29.9 MB | +0.2 MB/h | 24 → 24 | 31 → 31 |
  | `mission` | 31.6 → 35.5 MB | +5.2 MB/h | 26 → 26 | 35 → 35 |
  | `sense` | 31.8 → 28.8 MB | +0.3 MB/h | 29 → 29 | 33 → 33 |

  沒有看到洩漏。`mission` 的斜率包含 6 次重啟後各自的暖機，要確認它本身沒有成長需要一次不注入崩潰的長跑（§8）。`fw_agent` 全程 4.3 MB、1 條執行緒
- 11:37–13:28（循環 6–17）測試主機另有約 6.5 核的負載，檢查仍全數通過，但這段時間的時序數字不能視為正常條件下的結果
- 原始資料存於當時的暫存目錄，未納入版本控制

#### 修正後的驗證

| 套件 | 結果 |
|---|---|
| macOS 全套 ctest、TSan 全套 | 109/109、109/109 |
| Linux（fwdev）全套 ctest | 132/132 |
| viewer：型別檢查、單元測試、VS Code suite | 通過 |
| 隨機圖測試 `eos_fuzz`、`ros_eos_fuzz`，搭配 `FW_EOS_CHECK` | 通過（§4.3「驗證工具」） |

### 程式碼審視（2026-11-16）

對整個專案做了一次程式碼審視，順序為風格一致性、品質、潛在的 bug、可維護性、可擴充性、可讀性。前提是功能與架構不動，除非有嚴重問題；結果沒有任何規則或對外行為的改變，由此補上的規則在 §0.5（錯誤回報的慣例）、§4.8（inotify 加不進時改輪詢）、§4.11（frame 長度的檢查、連線執行緒接住例外）。

| 編號 | 內容 | 結果 |
|---|---|---|
| — | 框端 `AgentLink`：解析訊息的例外穿出連線執行緒，行程框因此結束；`propose()` 解鎖後以裸指標送出，與重連競速；解構時 `stop` 沒有在鎖內設定，關閉可能多等 1 秒 | 已修（§4.11） |
| — | editor 的 `AgentClient.close()` 沒有清掉等待中的請求，重開後回覆錯位一格，`subscribe` 等不到 | 已修：關閉時以錯誤結束 |
| — | `GraphSpec::tap` 的初始化在每個編譯單元觸發 `-Wmissing-field-initializers`；5 個檔缺 namespace 結尾的註解；幾個沒用到的變數與 `Channel::line` | 已修 |
| S1 | 沒有任何格式化工具的設定 | 新增 `fw/.editorconfig`（縮排、換行、檔尾）；不加 `.clang-format`：試過的設定都會改動 212 個檔中的 133 個 |
| S2 | `#include` 的順序 | 33 個檔改為「標準函式庫依字母 → `check.hpp` → `fw/...` → 同資料夾」 |
| S3 | CLI 錯誤訊息的前綴有好幾種 | 不改：是兩類刻意不同的寫法（`error:` / `warning:` / `note:` 是對使用者內容的診斷，`fw <子指令>:` 是指令本身失敗：用法、I/O） |
| S4 | editor 用 `private`、viewer 用 `#field` | 不改：viewer 的私有欄位與公開的存取函式同名，改了會衝突 |
| S5 | 5 處沒有 `class` 的 `enum` | 4 處改為 `enum class`（`SyncStep::Kind`、`Event::Kind`、`XmlParam::Kind`、`CallRecord::State`）；`sensor.hpp` 的那個是位元旗標，維持原狀 |
| S6 | `bt::Status` 的列舉值是大寫 | 不改：跟隨 BT.CPP |
| Q1 | 重複而且行為不同的輔助函式：`read_text` 4 份、原子寫檔 3 份、JSON 字串跳脫 2 份、`joined` 3 份等 | 文字類的移到 `fw/src/text.hpp`（共取代 13 處）；原子寫檔合併為 `data::atomic_write`（建立資料夾、寫 `<路徑>.partial`、fsync、改名、失敗時刪掉暫存檔、fsync 資料夾），`pending.cpp` 與 `ros/fs_writers.cpp` 的 `write_atomic` 只是呼叫它並把原因轉成例外 |
| Q2 | `files_dirty` 與 `AgentLink::files_changed()` 只寫不讀 | 移除 |
| Q3 | 錯誤回報的寫法有三種 | 定出 §0.5 的慣例；`abi_compatible(tag, &why)` 改為 `abi_mismatch(tag)`、`recording` 的 `session()` 改為回傳原因 |
| B1 | `fw params commit` 寫參數檔時不 fsync，斷電可能留下空檔 | 已修：改走 `data::atomic_write`（Q1） |
| B2 | inotify 加不進資料夾時，該檔案無聲地失去熱更新 | 已修（§4.8）。原先擔心的「不含資料夾的相對路徑」不會發生：呼叫端一律傳 `<專案根目錄>/...` |
| B3 | 沒有 `XDG_RUNTIME_DIR` 時用的 `/tmp/fw-<uid>` 不檢查擁有者 | 決定先不改（多人共用的機器才有風險） |
| B4 | 長度欄位不合理的 frame 會讓連線卡住，緩衝累積到 16 MiB 才斷線 | 已修（§4.11） |
| B5 | `std::sto*` 遇到過長的數字會丟例外（`fw rec` 的時間參數、備份檔名等 5 處） | 決定不改：要刻意的輸入才會發生 |
| B6 | `fw launch` 的子行程 pid 由訊號處理函式讀取，卻不是 atomic | 改為 `std::atomic<pid_t>`，與 `fw_container` 一致 |
| M1 | `container.cpp` 約 6400 行 | 不拆：拆成 `.inl` 會讓約 200 個成員函式離開 GitNexus 的索引（§0.6） |
| M2 | `fw_agent` 的訊息欄位在 C++、editor、viewer 三處各寫一次，改一邊時另外兩邊不會報錯 | 不改原始碼的結構，改以測試檢查：`fw/tests/fixtures/agent_messages.json` 記下實際送出的欄位，C++ 的 `agent` 測試與 editor、viewer 的單元測試各自與它比對（§0.4）。`fw_agent` 的 `handle()` 另改為查表分派（19 個 op） |
| M3 | Python 測試腳本只有一支有 shebang；`docs/tours/` 有 4 支 `.sh` 沒有 `set -e` | 拿掉那一個 shebang（都以 `python3 <檔>` 執行）；4 支補上 `set -e` |

驗證：macOS 110/110、macOS TSan 110/110、Linux（fwdev）134/134；editor 單元 114/114、VS Code suite 80/80；viewer 單元 19/19、VS Code suite 8/8；Linux 端對端（`test_editor.sh --all`）通過。editor 的 VS Code suite 有一個案例在審視之前就會失敗（期待骨架裡的 `ctx.sleep_for`，而 `e7763bb` 之後骨架寫的是 `ctx.sleep_period`），一併改了測試的期望值。

同日的第二輪審視（只讀程式碼、之後才對照本文件，看哪些寫法沒有說明就看不懂）：資源在 claim 時取鎖、健康狀態的不可變快照、2 ms 的短逾時、增量的 EOS 評估、plugin 與資源都展開成 block、跨框信封、自己實作的行為樹執行器、每框兩個行程、常駐的 `fw_agent`、編輯器的輪詢與以檔案追讀輸出，在本文件都有理由而且成立。由此改了三處：替身執行緒不計入執行緒預算的檢查（§4.3）、由 `fw launch` 啟動的框只印自己的警示（§8 U1）、§4.13 補上不嵌入 BT.CPP 的理由。沒有逐行讀的：`validate.cpp`、`bt_exec.cpp`、`tree_check.cpp`、`bt_xml.cpp`、`rec.cpp` 與兩個 webview。另外看到而沒有處理的：driver 的執行緒結束後行程執行緒數少一，之後某個 block 多開一條未宣告的執行緒不會被執行期檢查發現。

留下沒有處理的：`-Wmissing-field-initializers` 的警告；框端 `agent.cpp` 的 `handle()` 仍是一串 `if`；範例專案中 `algorithms/Ekf/`、`algorithms/Chaos/` 在 git 索引裡原本是小寫（macOS 上察覺不到，Linux 上取出後與教學及 `fw/docs/tours/code.py` 的路徑不符），已於同日更正。

### 同機快速連線（2026-11-18 起，branch `perf/shm-link`）

設計見 §4.3「同機快速連線」。緣由：2026-11-17 與不用框架的對照實作比 CPU，fw 四框比四行程多約 24%，全部放進一個框（對照實作也改成 component 同一行程、開 intra-process）則 fw 少約 25%（Mac VM：fw 7.75%、對照 10.3%）。差在跨框訊息本身，一筆的成本是框內連線的上百倍；只把 sense 併進 est 就省 31%，但會失去框的隔離。兩行程的 microbenchmark（ring + futex 對 rclcpp / Fast DDS）證實同機 ring 一筆約為 DDS 的 1/4。

- S1（完成）：`src/ros/shm_ring.{hpp,cpp}`，Linux 限定。`tests/test_shm_ring.cpp`（`shm_ring`，13 個 case）：順序、寫滿留最新、latest 與 volatile 的起點、搬到較大格子（含連搬兩次而接收端落後）、兩個讀取端、拆離、陌生的讀取端、doorbell 不漏喚醒（2 萬筆）、讀到一半被覆寫、另一個行程寫、清理
- S2（完成）：BoxNode（flow 帶 ring、shm 收件執行緒、latest 與 job 的對應、profile 不一致的 health、`links_attached()`）；`link` 與 `--profile` 經圖、`fw launch`、launch 檔、`fw_container`、`fw check`；`fw_container` 外層清理；載入時檢查（框內 / 呼叫 / URI 上的 `link`，共用一個訂閱的連線 `link` 不同）
- S3（完成）：`docs/concepts/boxes-ros.md`「同機快速連線」，參考的圖描述檔、指令、錯誤、已知限制
- S4：測試完成。ctest 的 `ros_boxes_shm`、`ros_eos_fuzz_shm`、`fw_container_shm`、`fw_supervise_shm`、`fw_launch_shm`、`fw_job_shm` 以 `FW_TEST_PROFILE=prod` 跑同一套（測試自己的原始 DDS 送出端的兩個 case 固定 dev）；新增 `cross_box_link`（boxes）、`edge_link`（graph_file）、`prod_sends_over_the_ring_only` 與 `boxes_of_different_profiles_are_an_error`（ros_boxes）。Linux fwdev 141/141、macOS 110/110、TSan 110/110；`ros_eos_fuzz` 兩種 profile 各 400 張圖、`ros_boxes_shm` 重複 3 次皆過，`/dev/shm` 無殘留。`ekf_nav`（四框不變，Mac VM，兩輪交替，各 60 s，單核 %）：無 tap 的 dev 17.4 / 17.1、prod 11.1 / 11.4（−35%）；有 tap（`nav_live`）dev 19.1 / 18.6、prod 13.4 / 13.4（−29%）；對照實作（四行程）14.2 / 13.7。prod 的四框比不用框架的四行程少約 19%，dev 與改動前（17.6 / 17.2）相同。穩定性（2026-11-18）：Linux 全套連跑 3 輪；每個核心一條忙迴圈下，`*_shm`、`shm_ring`、`ros_boxes`、`ros_eos_fuzz` 連跑 5 輪、`shm_ring` 再 30 輪，皆過。滿載時抓到 `shm_ring` 的測試本身有缺陷（不是 ring）：`a_writer_in_another_process` 的 ring 深度 64、寫 1000 筆，讀取端被追過而照設計略過幾筆後，等不到的那幾筆讓它永遠睡著；`the_doorbell_wakes_a_sleeping_reader` 也一樣。兩者改為深度不小於筆數（只有真的漏喚醒才會卡），子行程結束時再敲一次 doorbell，等待上限放寬為 20 s
- 驗證後併回 `perf/ros-ingress-on-workers`

### TODO：effector（致動器）
- [ ] 獨立的 effector 型別（馬達、機械手臂、雲台等），可接收命令輸入並回送回授；driver 維持只有輸出

### TODO：編輯器的參數修改表單
- [ ] 依 manifest 的 `FW_PARAMS` schema 在編輯器產生參數表單（§4.8）；M6 只有未儲存變更面板，改值用 `fw params set`

### TODO：GPU 資源預算
- [ ] 比照 `THREADS`，block 可宣告 GPU 使用（裝置、記憶體上限、stream 數）；行程框載入時檢查總量，超出時警示

### TODO：多機
- [ ] 行程框指定 `host:`，各機分別啟動所屬行程框（M6 起 agent 不開行程，啟動方式隨多機設計再定）

### TODO：批次處理（事後加入成本低，不影響既有 API）
- [ ] `fw::Stream<T>&` 輸出：一次呼叫輸出多筆，返回後依序送出，每筆繼承時間戳記
- [ ] 信封 `batch{id, index, count}`：由 `Stream` 產生，經一進一出的 block 自動繼承；跨框時由 fw 信封攜帶（`fw_msgs/msg/Envelope` 加欄位）
- [ ] 內建 `Collect` block：收齊同一 batch 的 count 筆後輸出；需有逾時或錯誤傳遞，避免資料遺失時永久等待

---

## 7. 風險與對策

| 風險 | 影響 | 對策 |
|---|---|---|
| 自有排程器需自行維護 | 開發與除錯成本增加 | M1 即以實測驗證；執行統計協助定位問題 |
| 框內連線不可被 ROS 工具觀察 | 除錯不便 | tap 機制可選擇發佈至 ROS 2 或錄製 mcap |
| 跨行程仍需序列化 | 大資料跨行程延遲高 | 行程切分原則；後期評估支援共享記憶體的 RMW（rmw_zenoh、iceoryx 系列） |
| `fw::Shared<T>` 鎖爭用 | 長時間演算法拖慢其他存取者 | 屬使用者責任，框架不阻擋；區域鎖介面；`versioned` 或非阻塞讀取保護即時讀取端；優先使用快照 |
| 排程不保證確定性 | 重播結果可能不完全一致 | 非目標：實際運行本身就不是確定性的，重播用於重現輸入資料，不保證逐訊息一致 |
| rclcpp 額外開銷 | 跨框的高頻連線不適合 | 高頻路徑放同一行程框，必要時用編譯期融合 |
| Humble 於 2027-05 EOL | 之後無安全更新 | 遷移成本主要在 CMake、套件版本、少量 rclcpp / rosbag2 API；ROS 依賴集中在邊界層與 mcap driver，控制遷移範圍 |
| 常見 C++ YAML 函式庫寫回時遺失註解 | 使用者的設定檔格式被破壞 | 寫回時只修改對應 key 的文字；M4 先驗證可行性 |
| C++ ABI 相容性 | 使用者端崩潰難除錯 | 固定工具鏈；描述子 ABI 版本檢查，不符即明確報錯 |
| 巨集與模板推導複雜 | 錯誤訊息難讀 | 以 `static_assert` 提供清楚錯誤；保持巨集表面簡單 |

---

## 8. 待決事項

- [ ] arm64 具體板子（Jetson / RK3588）與對應的壓力測試計畫
- [ ] RMW 選擇（發行版已定為 Humble）
- [x] 圖描述檔格式與版本管理：YAML，頂層必填 `version: 1`（M3 定案，附錄 B）
- [x] 編輯器技術選型：VS Code extension + React Flow（M6 定案，§4.9）
- [ ] 基底映像的 registry 與 extension 上架方式（預計供內部團隊使用，是否對外未定）
- [ ] 後期是否自訂 IDL（自訂、FlatBuffers 或持續沿用 `.msg`）
- [ ] `fw::Shared<T>` 區域鎖介面的設計
- [ ] 錯誤處理後期項目：watchdog、deadline
- [ ] 硬即時：PREEMPT_RT 核心實測（併入 arm64 板子的壓力測試；在板子上以 `bench/bench_fusion` 重量 M7 S0 的項目，含 `realtime` 行程框下 `PERIOD` 的抖動與裸 OS 迴圈的比較）、處理路徑不配置記憶體、支援優先權繼承的鎖
- [ ] `fw freeze` 編譯期融合（原 M7，2026-11-11 移來）：M7 S0 量得框內每條邊 0.3–0.75 µs，成本主要在執行緒交接與平台計時器，freeze 省不到；目標板實測後若邊的成本成為瓶頸再評估（設計待決：產生器如何取得處理函式的原始碼、凍結框支援的語意範圍、產物與載入方式、圖 hash 一致性）
- [ ] 是否需要 Python 撰寫 algorithm 的支援
- [ ] **（TODO，待討論後實作）編輯器內的資料可視化**（tap 內容的檢視與行為樹回放已移到 §6 M9，2026-11-11；以下 gRPC / WebSocket adapter 與 IDL 仍在此）：tap 已能錄製 / 發布（§4.10），但在 VS Code 內看不到內容。方向是結合 Foxglove，盡量重用其官方套件，在 extension 內另開一個 webview 顯示圖表或其他面板；原則是「能 tap 的就要能看」。待討論：重用哪些套件（授權、是否能脫離 Foxglove app 單獨嵌入）、資料來源（即時 `publish` 的 topic 或錄下的 `.mcap`）、webview 與 extension host 之間怎麼傳資料（沿用 §4.9 不開網路埠的原則）、型別解碼（`ros2msg` schema 已寫入 mcap）。同時討論原 M7 的 gRPC / WebSocket adapter 與自訂 IDL 產生器（2026-11-11 移來）：WebSocket 與 Foxglove 的資料通道重疊，對外網路埠的綁定與認證、序列化方式（rosidl introspection 轉 JSON / protobuf 或 IDL 產生）、慢客戶端的佇列一併決定
- [x] behavior block（行為樹子系統）：設計定案於 §4.13（2026-11-10），實作排在 M8（§6）
- [ ] behavior block 後續：`ThreadedAction`、BT action 宣告 `CALLS`、`Script` 系列是否要做
- [ ] 已存在 block 的介面修改（用 UI 加埠、改埠型別）：改的是 C++ 原始碼的埠宣告，屬於 code 的事，M6 / M8 補充 B5 決定不做（2026-11-12）；有需要再討論
- [x] Atlas 改成 COW 的風險 1（計算期間地圖已變）與風險 3（暫存欄位搬錯不易察覺）：對策定案於附錄 E.7（2026-11-10）

### 審視留下的小項（2026-11-13 提出，尚未處理）

介面（編輯器與 viewer）的缺口另記於 `fw-ui-improvement-plan.md`（2026-11-14），其中 B14、B15 即下表的 U1、U2。

| 編號 | 內容 | 狀態 |
|---|---|---|
| U1 | 載入警示洗版：每個框各印一次整張圖的警示，stderr 與 ROS log 各一次（4 個框的 `nav_live` 啟動時約一半的輸出是 `ON_EOS is never called`）。建議每個框只印屬於自己 block 的、只走一個管道；`ON_EOS is never called` 在 service 模式是否降為 `fw check --verbose` 才顯示，待決定 | 部分完成（2026-11-16）：由 `fw launch` 啟動的框（環境變數 `FW_LAUNCH_PID` 存在）只印與自己有關的警示，因為 `fw launch` 啟動前已印過整張圖的；單獨執行 `fw_container` 時照舊全印，錯誤一律全印。判斷依診斷的 `Where`：提到本框的 block（含埠、連線的任一端）、本框、本框的資源，或本框有行為樹時的樹檔診斷；什麼都沒指到的算整張圖的，只由 `fw launch` 印；分不清的 URI 算自己的（寧可多印）。跨框連線兩端的框各印一次、指到所有框的（執行緒總數）每框都印。測試 `boxes` 的 `a_launched_box_repeats_only_its_own_warnings`。**尚未做**：stderr 與 ROS log 各印一次、`ON_EOS is never called` 是否降級 |
| U2 | `fw launch` 啟動與結束時都不顯示錄到哪個 session。建議啟動時印 `recording to out/runs/<session>`，結束時印各檔大小與 `fw rec show` 的提示 | 未做 |
| U3 | `fw rec show` 把樹檔顯示成 `trees/trees/mission.tree.yaml`：attachment 名稱是 `trees/` 加上相對 `graphs/` 的路徑（M9 S1-11），而樹檔慣例放在 `graphs/trees/`。建議檔內名稱不動，顯示時還原成專案內的路徑 `graphs/trees/...` | 未做 |
| U4 | 處理函式參數順序寫錯時，一個錯誤觸發 4 個 `static_assert` 與一長串樣板訊息。建議第一個斷言失敗後讓後續的實例化短路 | 未做，優先度低 |
| E7、E8、E10 | 處理函式每次呼叫的小配置、跨框信封的多一次複製、閒置喚醒 | 已量測，暫不處理（§6「審視與長測」） |
| — | `PERIOD` 的時間戳記：沒有漏拍時是否改用排定的時間，讓模擬時間下的結果可重現（P8 的另一個選項，會改 §4.3 的時間戳記表） | 待決 |
| — | box 端 `AgentLink` 的 `send_mu` 是阻塞送出；`fw_agent` 卡住（例如被 SIGSTOP）時，從處理函式送參數提案的 worker 可能跟著卡住 | 讀程式時的疑點，未驗證，需要一個測試確認 |
| — | `mission` 框的記憶體在不注入崩潰的情況下是否成長 | 需要一次不注入崩潰的長跑 |
| — | 跨框背壓 | 決定暫時不做（§4.7）；`lossless` 的保證只及於 driver 所在的框 |

### 可能的 bug（偶發、未重現或根因未查明；2026-11-11 建立）

看過一兩次、之後沒再出現，或修了測試但沒證實根因的問題。再出現時先保留輸出（`ctest --output-on-failure`，或重跑前先複製 `Testing/Temporary/LastTest.log`），不要當成雜訊略過。

| # | 現象 | 出現條件 / 頻率 | 目前狀態與線索 |
|---|---|---|---|
| P1 | 樹分頁單擊節點，細節面板有時很晚才出現（大圖亦同，2026-11-15） | 使用者實機偶發（2026-11-11）；2026-11-15 以腳本重現兩種：點擊時位移超過 3 px 被當成拖動；雙擊（含改名）的第二下把詳情壓到下一次按下 | 2026-11-15 已改：容許位移 8 px、改名的雙擊不壓。**2026-11-20 使用者回報仍偶發，再改**：第二下按下（`detail >= 2`）不再直接壓到下一次按下，和第一下一樣最多等 200 ms；只有真的發生 `dblclick`（第二下放開）才壓。系統算成雙擊、卻沒有變成雙擊的第二下（太慢、滑成拖動）原本會讓細節一直不出現，看起來就是「單擊很慢」。樹分頁的細節改成浮在畫布上，出現時畫布不再變窄。未以真滑鼠驗證，待使用者確認。雙擊開檔後仍壓到下一次按下（原設計）。先前的紀錄：未修改。懷疑 `editor/webview/click_wait.ts`：按下時 `detail >= 2` 就把細節壓到下一次按下；可能的修法是最多等 200 ms，且只在真的 dblclick 後才壓。待使用者記下卡片種類、前一個動作、延遲多久 |
| P2 | 樹分頁從 palette 拖進節點時，所有卡片消失（黑屏），只剩放置標記 | 使用者實機偶發（2026-11-11），未在測試重現 | 已改：`tree.tsx` 的 `merge` / `keepDataState` 重新排版時保留 React Flow 量到的 `measured`（大圖 `main.tsx` 本來就這樣做）。沒有自動測試能證明，待實機確認不再出現 |
| P3 | macOS 全套 `ctest -j4` 1/42 失敗，測試名稱遺失 | M3 S2（2026-11-03），背景同時在跑 Docker Linux 建置；之後 16 次未再出現 | 未查明，推測是負載下的計時型測試逾時 |
| P4 | VS Code suite 的合成拉線沒寫入檔案，`until` 逾時（`a wire writes an edge...`、`a resource from the palette, wired...`） | 全套約 1/10，單跑 6/6 通過（2026-11-05 起） | 未查明；不知道真的滑鼠會不會遇到。單次失敗不要當成新的回歸 |
| P5 | `threads` 測試失敗：macOS `process_check_catches_later_threads`（thread-budget log 計數）、Linux `threads_created_at_configure_are_named`（`configure_created == 2`） | 都只在 `ctest -j6` 全套時各一次（2026-11-11），單跑皆通過。2026-11-16 在每個核心都有一個忙碌迴圈的情況下以 `--repeat until-fail:20` 重現：Linux 是 `process_check_catches_later_threads`（預期的 `3 thread(s) more` 沒有出現，`current - baseline` 也不是 3），macOS 是 `threads_created_at_configure_are_named`（`configure_created` 不是 2）；同樣條件下 Linux 另一次 20/20 通過，沒有額外負載時全套連跑（macOS 6 輪、Linux 5 輪）都通過 | **推定為量測方式對負載敏感（2026-11-16，讀程式得出，未以實驗證實）**：兩處都是「前後各讀一次整個行程的執行緒數再相減」（`configure_created`、`thread_baseline`），而同一個測試行程裡前一個案例的執行緒在 `join` 之後，核心端還要一小段時間才從計數中消失；負載高時這段時間落進量測區間，差值就少算。執行期的影響限於這兩項診斷訊息在啟動當下少算或沒印，不影響排程。沒有改程式也沒有改測試；要修的話，測試可以在每個案例開始前等執行緒數穩定 |
| P6 | `fw_launch` 只列出 `front` 一個框（資料其實已流經 front 與 back） | Linux 全套一次（2026-11-11），單跑 20/20 | 測試端已改（自己的 `XDG_RUNTIME_DIR` + `FW_AGENT_BIN`，15 s 內重新 subscribe 到兩框都出現），但根因未證實：可能是共用 agent，或 back 的 AgentLink hello 與 agent 啟動競速。2026-11-16：CPU 全滿下 `fw_launch` 20/20 通過，沒有再出現 |
| P7 | `behavior` 的 `checkpoints_and_key_resends` 在 `test_behavior.cpp:757` `CHECK(resync)` 失敗：佇列滿丟資料後，50 個 tick 內沒收到 RESYNC checkpoint | Linux 全套一次（M9 S3，2026-11-11）；fwdev 單跑 2/20、再 1/≤30 失敗；macOS 全套通過 | **已查明，測試本身的問題（2026-11-13）**：`tap_queue` 是 2，丟資料後每個 tick 送 3 筆（`_key/s`、`_trace`、補送的 checkpoint），checkpoint 只在 tap 執行緒恰好於其間取走一筆時才進得去；旗標保留、下個 tick 再試（符合 S1-4），測試只給 50 個 tick。fwdev 插樁實測 150 次：平均 15.3 個 tick 才成功，失敗 6 次（4%）。執行期不用改。測試已改：補送階段先關掉 `nav/s` 的 key tap，每個 tick 只剩 2 筆；修改後 fwdev 連跑 100/100 通過 |
| P8 | `period` 的 `simulated_time_runs_and_pauses` 在 `test_period.cpp:128` 失敗：模擬時鐘以 1 ms 步進推 100 ms 時，10 ms `PERIOD` 的 10 筆都有，但 stamp 不是 10 ms 的整數倍 | macOS `ctest -j8` 全套一次（M9 S6，2026-11-12）；單跑 5/5、隨後全套 109/109 皆過 | **推定為測試與計時器執行緒的競速（2026-11-13，未以實驗重現）**：非 `catchup` 的 tick 以計時器執行緒當下讀到的 ROS 時間為 stamp（§4.3），測試每 1 ms 推一次時鐘且不等該執行緒，負載高時讀到的是後面幾步。測試已改為斷言 stamp 落在該週期內。另一個選項（未採用，待決）：沒有漏拍時 stamp 用排定時間，讓模擬時間下的 `PERIOD` 可重現 |
| P9 | `agent` 測試中止（Subprocess aborted）：`a_viewer_watches_a_stream_while_anybody_watches` 一開始丟出未攔截的 `YAML::InvalidNode: first invalid key: "boxes"` | macOS 與 Linux 都有，機器忙時較常見：負載下新版 5/51、長測結束時的 Linux 全套 1 次（舊版程式） | **已查明並修正，測試輔助程式的問題（2026-11-13）**：`Viewer::reply()` 以 `r = *it` 取出回覆後 `lines.erase(it)`；`YAML::Node` 是參考語意，`erase` 把下一行指定到被刪的位置時連 `r` 一起改掉，所以 agent 的推送（`box_up`、`tappable`）剛好緊跟在回覆後面時，回傳的是那則推送。診斷輸出 4 次都印出帶 `op` 的推送，連線未關。改為 `YAML::Clone(*it)`，沒有回覆時印出原因；修改後負載下 60/60、fwdev 全套 132/132 通過。執行期不用改 |
| P10 | `fw_agent` 閒置到期離開的瞬間連進來的客戶端：連線成功，但沒有任何回覆（讀到 EOF） | 小實驗（2026-11-13）：閒置 1 秒的 agent，在到期前後 10 ms 內連線，舊版 7/80、新版 5/200 | **已修（2026-11-13）**：原因是 `Agent::run` 在最後一次 `poll` 回來後判定閒置就返回，之後才關監聽 socket，這段時間進到 backlog 的連線被丟掉。修法見 §4.11「結束條件」：agent 離開前再看一次 backlog，`fw` 的 agent 請求在第一個回覆前被關掉時重連一次。驗證：同一個小實驗 macOS 與 Linux 各 0/200；新測試 `fw_asks_again_when_the_agent_leaves_with_its_connection_unread`（假的 agent 只 listen 不 accept，等 `fw params diff` 進 backlog 後關掉），舊的客戶端失敗、新的通過。editor、viewer 沒有改 |
| P11 | `period` 的 `a_fixed_rate_holds_in_wall_time`（`test_period.cpp:253–254`）：200 Hz 跑 1 秒，`PERIOD` 只觸發 170–179 次（下限是 90%），macOS 上 `sleep_period` 也只有 184 次（下限 95%） | 2026-11-16，只在每個核心都有一個忙碌迴圈、同時 `ctest -j6` 時出現：macOS 1 次、Linux 2 次（都在 20 輪之內）；沒有額外負載時全套連跑（macOS 6 輪、Linux 5 輪）都通過。同日再一次：macOS TSan 全套與 Linux 的建置同時進行時（`sleep_period` 190、`PERIOD` 137），沒有 race 警告，之後單獨連跑 3 次通過 | **測試的門檻在 CPU 全滿時不成立，執行期照規則運作**：`PERIOD` 落後一整個週期（5 ms）就跳過那一拍（§4.3），CPU 被占滿時晚醒超過 5 ms 的次數超過一成；`sleep_period` 在 Linux 仍有 197–199 次。沒有改。這個測試是 `e7763bb` 加入的，門檻以一般負載為準；在很忙的機器上單次失敗不要當成回歸 |

---

## 附錄 A：註冊 API 速查

**註冊巨集**

| 巨集 | 用途 | 章節 |
|---|---|---|
| `FW_REGISTER_ALGORITHM(fn, ...)` | 純函式 block | §4.1 |
| `FW_REGISTER_ALGORITHM_CLASS(Cls, ...)` | 有狀態 block（`operator()` 或 `ON` 指定的成員函式） | §4.1 |
| `FW_REGISTER_DRIVER(run, PARAMS(T), OUTPUTS(...))` | 主動式 driver | §4.7 |
| `FW_REGISTER_MCAP_DRIVER(name, OUTPUTS(...))` | mcap 重播固定埠模板 | §4.7 |
| `FW_REGISTER_ROS_INPUT(name, OUTPUTS(...))` / `FW_REGISTER_ROS_OUTPUT(name, INPUTS(...))` | 既有 ROS topic 固定埠模板（接收 / 送出） | §4.7 §4.12 |
| `FW_REGISTER_TF_OUTPUT(name, INPUTS(...))` | TF 輸出固定埠模板 | §4.12 |
| `FW_REGISTER_ROS_SERVICE_IN(name, SrvType [, &on_error])` / `FW_REGISTER_ROS_SERVICE_OUT(name, SrvType)` | ROS service 接入呼叫連線 | §4.7 |
| `FW_COW_TYPE(T, 成員...)` | 宣告 COW 型別：依宣告順序列出全部成員，成員只能是 `fw::TiledMap`、COW 型別或 trivially copyable（編譯期檢查） | §4.4 |
| `FW_REGISTER_TYPE(T, "pkg/Name" [, RosMsg \| VIEW(RosMsg, &fn)])` | 非 `.msg` 型別的穩定型別 ID；第三個參數宣告其 `.msg` 形式（需 `rclcpp::TypeAdapter<T, RosMsg>` 特化），或供 tap 使用的單向檢視 | §4.5 §4.10 |
| `FW_PARAMS(T, GROUP(...), FIELD(...), ...)` | 參數結構（同時給型別 ID；用於全域命名空間） | §4.8 |
| `FW_REGISTER_FS_PLUGIN(Cls, PREFIX("x"), OUTPUTS(...), ON_CONFIGURE(&Cls::fn), ...)` | filesystem plugin（`x://` → `<專案根目錄>/x/`）；回呼為 `void fn(fw::PluginContext&)` | §4.8 |
| `FW_REGISTER_BT_ACTION(fn, ...)` / `FW_REGISTER_BT_ACTION_CLASS(Cls, ...)` | 行為樹的 action（SyncAction 用 `ON_TICK`；StatefulAction 用 `ON_START` / `ON_RUNNING` / `ON_HALTED`），只能放進樹（M8 S1） | §4.13 |
| `FW_REGISTER_BT_CONDITION(fn, ...)` / `FW_REGISTER_BT_CONDITION_CLASS(Cls, ...)` | 行為樹的 condition，只能回傳 SUCCESS / FAILURE（M8 S1） | §4.13 |
| `FW_ENUM(T, "pkg/Name", 名稱...)` | enum class 的型別 ID 與名稱對照表（最多 24 個名稱，名稱與值皆不可重複），供樹檔的 `Switch` case、`SetBlackboard` 與 `init` 以名稱寫常值（M8 S1） | §4.13 |

**註冊巨集內的子句**

| 子句 | 意義 | 章節 |
|---|---|---|
| `INPUTS((name, T, trigger / latest / sync, ...))` | 輸入埠 | §4.3 |
| `OUTPUTS((name, T [, STREAM(n)] [, GUARANTEED]))` | 輸出埠；`STREAM(n)` 逐筆資料流；`GUARANTEED`（只限 plugin）configure 完成時必定有值 | §4.3 §4.8 |
| `PARAMS(T)` | driver 的參數埠 `params`（latest，`T` 為 `FW_PARAMS` 結構）；algorithm 以型別為 `FW_PARAMS` 結構的 latest 輸入接收參數 | §4.7 §4.8 |
| `PREFIX("x")` | plugin 的 URI 前綴（即資料夾名稱；小寫字母、數字、`_`，`bags` 為內建） | §4.8 |
| `ONE_INSTANCE` / plugin 的 `PARAMS(T)` | plugin 全系統一份（依實際路徑）/ plugin 的參數埠 `params` | §4.8 |
| `ON((name, T, trigger), &Cls::fn [, MAX_WAIT(t)] [, USES(...)] [, EMITS(...)])` | trigger 埠的處理函式 | §4.1 |
| `ON_SYNC(((name, T), ...), &Cls::fn [, MAX_WAIT(t)] [, USES(...)] [, EMITS(...)])` | 一組 sync 埠的處理函式 | §4.1 §4.3 |
| `USES(name, ...)` / `EMITS(name, ...)` | 處理函式用到的 latest 埠、資源、呼叫埠 / 可能送出的輸出 | §4.1 |
| `ON_EOS(&Cls::fn [, USES] [, EMITS])`、`ON_CONFIGURE` / `ON_ACTIVATE` / `ON_DEACTIVATE` / `ON_CLEANUP(&Cls::fn [, USES(資源)])` | 生命週期回呼 | §4.1 §5 |
| `ON_PERIOD(t, &Cls::fn [, catchup] [, USES] [, EMITS])` / `PERIOD(t [, catchup])` | 定時處理函式 / 只有定時觸發的 block | §4.1 §4.3 |
| `SYNC_TIMEOUT(t, &Cls::fn [, USES] [, EMITS])` | `sync` 逾時處理函式 | §4.3 |
| `ON_TICK(&Cls::fn [, USES] [, EMITS])`、`ON_START` / `ON_RUNNING(&Cls::fn [, USES] [, EMITS])`、`ON_HALTED(&Cls::fn [, USES（輸入須為 fw::Optional）] [, EMITS])` | BT algorithm 的處理函式；輸入只能是 `latest` 或 `inout`（M8 S1） | §4.13 |
| `CALLS((name, Srv [, MAX_INFLIGHT(n)] [, TIMEOUT(t)]), &Cls::on_reply [, USES] [, EMITS])` | 呼叫者 | §4.3 |
| `SERVES((name, Srv), &Cls::serve [, USES] [, EMITS])` | 提供者 | §4.3 |
| `RESOURCES((name, T, read / write [, NONBLOCKING]))` | 共享資源；`fw::File` 用 `read` / `read_write` | §4.4 |
| 埠選項 `INIT(v)`、`QUEUE(n, drop_oldest / drop_newest)`、`MAX_WAIT(t / fw::unbounded)` | 初值、佇列、容許等待時間 | §4.3 |
| `OPTIONS(FW_REENTRANT, THREADS(n), RESTART_PROCESS, SYNC_EXACT, SYNC_SLOP(t), MAX_WAIT(t))` | block 層級選項 | §4.1 §4.3 |
| `GROUP(name, PERSIST(ask / never) [, APPLY(immediate)], FIELD(...))`、`FIELD(x [, DEFAULT(v)] [, RANGE(lo, hi)] [, DESC("...")] [, KEY("yaml_key")])` | 參數群組與欄位（`RANGE` 對清單逐元素檢查；不在 `GROUP` 內的欄位屬預設群組） | §4.8 |

**執行期型別與介面**

| 名稱 | 用途 | 章節 |
|---|---|---|
| `Msg<T>` | 信封（時間戳記 `stamp()`），持有 / 轉送零複製 | §4.2 §4.3 |
| `fw::Optional<T>&`（輸出）、`fw::Optional<const T&>` / `fw::Optional<Msg<T>>`（latest 輸入） | 可選輸出、無值輸入 | §4.1 §4.3 |
| `fw::Read<T>`、`fw::Write<T>`、`fw::Optional<fw::Read<T>>` | `fw::Shared<T>` 存取 | §4.4 |
| `fw::TiledMap<Key, Tile, Hash>`（`find`、`edit` → `fw::TileRef<Tile>`、`erase`、`size`、`for_each`、`for_each_changed`） | copy-on-write 切塊容器，快照與 `versioned` 資源共用 | §4.4 |
| `fw::File`（`path()`、`uri()`；`fw::Mmap<T>` 延後）、`FW_REGISTER_FILE_VALIDATOR(name, fn)`、`fw_save` / `fw_load`（`store:`） | 檔案資源 | §4.4 |
| `fw::Reply<Srv>`（`ok()`、`status()`、`request()`、`response()`、`error()`）、`fw::Responder<Srv>`（`reply()`、`fail()`，可移動、不可複製）、`fw::WriteFile<T>` | 呼叫連線、寫入確認 | §4.3 §4.8 |
| `fw::TfBuffer`（`lookup(target, source, time)`） | `tf_buffer` 的輸出 | §4.7 |
| `fw::DriverContext`：`ok()`、`sleep_for(d)`、`sleep_period(period)`（固定頻率的迴圈）、`emit()`、`eos()`、`params<T>()`（回傳 `Msg<T>` 快照） | driver | §4.7 §4.8 |
| `fw::PluginContext`：`uri()`、`path()`、`fragment()`、`root()`、`target()`、`emit()`、`report()`、`warn()`、`wrote()`、`now()`、`params<T>()`、`keep()` | filesystem plugin 的回呼 | §4.8 |
| `fw::WorkingSet<Key, Tile, Hash>`（`find`、`state`、`size`、`for_each`、`for_each_changed`）、`fw::WorkingSetLoader<Key, Tile, Hash>`（`start`、`want`、`apply`、`erase`、`flush`、`stop`、`stats`） | disk–RAM 工作集 | §4.8 |
| `fw::Context& ctx`（處理函式的第一個參數，選用）：`call()`、`report()`、`threads()`；`fw::parallel_for` | block 執行期 | §4.1 §4.3 §5 |
| `fw::bt::Status`（`SUCCESS`、`FAILURE`、`RUNNING`）、`fw::InOut<T>`（只限 BT algorithm 的讀改寫埠） | 行為樹（M8 S1） | §4.13 |
| `fw::BtStatus`（behavior block 的 `status` 輸出）、`fw::BtTrace`、`fw::BtTreeInfo`（`fw/bt_msgs.hpp`，.msg 形式在 `fw_msgs`）；`Container::set_trace_tap(block, record, publish)`、`set_key_tap("block/key", record, publish)`；`BoxStats::trees` | 行為樹（M8 S4） | §4.13 |
| 生命週期回呼（以 `ON_CONFIGURE` 等宣告，不依名稱偵測） | 可 `USES` 資源與 latest 埠（非保證初值來源須為 `fw::Optional`）；`ON_EOS` 另可 `EMITS` | §4.1 §4.8 §5 |

## 附錄 B：圖描述檔中已出現的鍵

格式為 YAML（M3 定案）：頂層必填 `version`，版本不認得即載入錯誤；**不認得的鍵一律為載入錯誤**並標出行列號（打錯字的鍵不會被悄悄忽略）；尚無執行者的鍵（M4 的資源）寫了即報錯並註明支援的里程碑；`on_crash: restart` 由 `fw_container` 外層執行（M4 S8）。以下為設計中已用到的內容：

寫法（M3 定案）：

```yaml
version: 1                 # 必填
ros_distro: humble         # 必填；與 fw_container 建置時的發行版不同即錯誤
boxes:                     # 必填，至少一個框
  slam:
    workers: 6
    stop_timeout: 60s
    blocks:                # block 實例名稱整張圖唯一
      cam:   { driver: stereo_camera }
      gate:  { algorithm: fw/Gate, init: { when: true } }   # init: 只限內建 block 的 latest `when` 埠（§4.6）
      near:  { algorithm: fw/Compare, op: lt }              # op: 只限 fw/Compare，lt / le / gt / ge / eq / ne（§4.6）
      orb_l: { algorithm: orb_extract, threads: 2,
               queue: { image: 1 },                      # 只改深度，策略沿用程式碼宣告（未宣告為 drop_oldest）
               max_wait: { image: 50ms } }
      lba:   { algorithm: local_ba, queue: { window: { depth: 1, policy: drop_newest } } }
      scan:  { ros: scan_in, topics: { scan: /scan } }   # 字串為簡寫，只綁定 topic
      odom:  { ros: odom_out, topics: { odom: { topic: /odom, stamp: message,
                                               qos: { reliability: best_effort, depth: 5 } } } }
      init:  { ros: initialize_in, service: { name: /localization/initialize, timeout: 2s } }
edges:
  - cam.left -> orb_l.image
  - match.frame -> [tracking.frame, preint.frame]
  - { from: tracking.pose, to: ros.pose, qos: { reliability: reliable, depth: 10 } }   # 跨框 QoS 覆寫
taps:
  - { output: orb_l.features, record: true, publish: false }
```

- 時間一律帶單位（`ns`、`us`、`ms`、`s`、`m`、`h`），只寫數字為錯誤
- 錯誤一次全部列出，每則附檔名與行列號（拼錯的鍵附「did you mean」提示，不自動更正）；解析無誤後才做附錄 C 的載入時檢查
- 來源為 URI 的連線（`config://...`）、`resources` 隨 M4，`file` 隨 M3 的 mcap driver；在此之前寫了即報錯並註明。參數一律以連線接到參數埠（§4.8），block 實例沒有 `params` 鍵

| 層級 | 鍵 | 章節 |
|---|---|---|
| 圖 | `version`、`ros_distro`、`use_sim_time`、`mode: service / job`、`cores`（目標機器核心數） | §4.3 §4.7 |
| 行程框 | `blocks`、`workers`、`priority`（`nice` 或 `realtime` / `cpus` / `lock_memory`，§5）、`stop_timeout`、`eos_timeout`、`connect_timeout`、`tap_record`（`true` / `false`，§6 M9 R2）、`tap_queue`、`stats_window`、`detection_min_samples`、`on_crash: report / restart`、`restart_backoff`、`max_restarts`、`restart_window` | §4.3 §5 |
| block 實例 | 種類鍵 `algorithm` / `driver` / `tree`（behavior block 的樹檔路徑，相對於 `graphs/`，§4.13）/ `ros`（ROS 邊界 block：ROS 輸入 / 輸出、`tf_in` / `tf_out`、`ros_service_in` / `out`）/ `transport`，須與註冊的種類一致、`topics` / `service`（外部名稱；ROS 邊界埠另有 `stamp`、`qos`、`static`（`tf_out`）；`ros_service_in` 的 `service` 另有 `timeout`（必填）、`max_inflight`）、`file`（mcap driver 的資料 URI）、`threads`、佇列深度、`MAX_WAIT`、`on_error: report / restart / stop_box`、`restart_backoff`、`max_restarts`、`restart_window`、`input_timeout`（逐埠）、`init`（內建 block 的 `when` 埠）、`op`（`fw/Compare`）| §4.3 §5 §4.6 |
| 資源 | `type`、`policy: writer_pref / versioned`、`max_retained_tiles`（只限 `versioned`）、`store`；`fw::File`：`plugin`（`data://` URI，`/` 結尾為資料夾）、`create_if_missing`、`backup_on_open`、`keep`（`backup_on_open` 時必填）、`after_crash: use_as_is / restore_last_clean`、`copy_on_open`、`validate` | §4.4 |
| 連線 | 端點、URI 來源與終點（URI 接 URI 只限參數來源接 plugin 的 `params`）、跨框 QoS 覆寫、`link: shm / ros`（只限跨框連線）、`queue`（只限終點為 URI 寫入埠） | §4.3 §4.8 |
| 其他 | `taps`（`output`、`resource`（須設 `period`）、`trace`（behavior block，可設 `checkpoint`，預設 3 s）或 `key`（`block/鍵`）擇一，`record`、`publish`）；`expose`（transport 對外名稱）屬於未實作的 transport（§8），解析器不認得它，block 的 `transport` 鍵則回報 `not implemented yet`；最上層寫 `resources` 是錯誤，訊息指出資源宣告在框內 | §4.10 §4.12 §4.13 |
| 樹檔（`graphs/trees/*.tree.yaml`，鍵名 M8 定案，M8 S2 解析） | `version`、`inputs`（`type`、`mode: trigger / latest / sync / wake`、trigger / wake 必填 `queue`、`init`）、`outputs`、`resources`、`blackboard`（`type`、`init`）、`tick`（`period`）、`sync`（`slop` 或 `exact`，有 sync 埠時必填）、`root`；`SubTree` 節點另有 `tree`（相對於 `graphs/`）；節點寫成 `{ 種類: { ... } }`，保留字 `name`（實例名稱）、`children`（Control）、`child`（Decorator），其餘為埠的 remap（`"{key}"`）、常值與節點參數；當 SubTree 時 `mode` / `queue` / `tick` 不起作用 | §4.13 |

## 附錄 C：載入時檢查（編輯器與 `fw_container` 共用同一套）

| 檢查 | 結果 | 章節 |
|---|---|---|
| 埠型別一致、泛型埠型別變數一致 | 錯誤 | §4.5 §4.6 |
| 跨框連線的型別須有 `.msg` 形式（行程內型別不可跨框）；呼叫連線不可跨框 | 錯誤 | §4.3 §4.4 §4.5 |
| block 指定的行程框不存在；行程框、block、埠名稱不能作為 ROS 名稱的一段（限英數字與底線、字母開頭） | 錯誤 | §4.3 |
| 圖上的跨框 QoS 覆寫削弱 `STREAM(n)`（best_effort 或 depth 小於 n）；接 latest 埠的連線不檢查（latest 只保留最後一筆，沒有佇列，同框內的規則） | 錯誤 | §4.3 |
| 圖上把接 latest 埠的跨框連線覆寫為 best_effort（後啟動的框可能拿不到值） | 警示 | §4.3 |
| `link` 寫在不是跨框的連線上（框內、URI、ROS 邊界） | 錯誤 | §4.3 |
| `taps` 指定的輸出不可 tap（行程內型別且未宣告檢視、不含 ROS 編譯、輸出不存在、`record` 但行程框無 `tap_record`） | 錯誤，訊息附宣告 `VIEW` 的寫法 | §4.10 |
| 行程框命名為 `tap`（與 `/fw/tap/...` 混淆） | 錯誤 | §4.3 §4.10 |
| R1 環上至少一條 `latest`；R2 環上 `latest` 有初值；R3 `sync` 不在環上（含 latest 連線；呼叫連線視為 trigger；`SYNC_TIMEOUT` 的 `EMITS` 也算邊；以處理函式為單位分析） | 錯誤（R2 附修改提示） | §4.3 |
| 多個 `trigger` 埠未以 `ON` 指定處理函式；一般函式形式同時有 `PERIOD` 與 trigger / sync 埠 | 編譯期 `static_assert` | §4.1 附錄 D |
| 一般函式形式的 block 沒有任何觸發來源（trigger / sync 埠或 `PERIOD`） | 編譯期 `static_assert` | 附錄 D |
| 多個資料處理函式時 `INPUTS` 含 trigger / sync 埠；`USES` / `EMITS` 引用不存在或不允許的名稱；latest 埠無人 `USES`、輸出無人 `EMITS`；兩組以上 sync | 編譯期錯誤 | §4.1 |
| 處理函式呼叫未 `USES` 的呼叫埠 | 執行期錯誤（依 block 例外處理） | §4.1 |
| 輸入埠接兩條以上上游（fan-in） | 錯誤 | §4.3 |
| 生命週期回呼 `USES` 的 latest 埠未接到「保證初值」來源，且不是 `fw::Optional`（四個回呼皆同） | 錯誤 | §4.1 §4.8 |
| URI 連線：前綴沒有對應的 plugin（列出已知前綴）；路徑為空、以 `/` 開頭、含 `..` 或 `:`；多輸出的 plugin 沒寫 `:port` 或埠名不存在；URI 是連線的終點；`bags://` 當成來源；圖沒有專案根目錄 | 錯誤 | §4.8 |
| `config://` 接到非參數埠；同一 URI 接到不同 `FW_PARAMS` 結構的埠 | 錯誤 | §4.8 |
| 參數檔：讀不到、片段不存在、YAML 語法錯誤、不認得的鍵（附 did you mean）、重複的鍵、缺少沒有 `DEFAULT` 的欄位、型別不符（加引號的數值也算）、超出 `RANGE`（全部列出，附檔名與行列號） | 錯誤 | §4.8 |
| 參數埠沒接連線且有欄位沒有 `DEFAULT` | 錯誤 | §4.8 |
| plugin 的 `GUARANTEED` 輸出在 `ON_CONFIGURE` 後沒有值 | configure 錯誤 | §4.8 |
| 兩個 plugin 宣告同一前綴；前綴不是合法資料夾名稱或為內建前綴；`GUARANTEED` 用在 plugin 以外；`FW_PARAMS` 有重複的鍵或群組 | 拒絕載入（registry 錯誤） | §4.8 |
| 多個資料處理函式的 block 宣告 `FW_REENTRANT` | 編譯期錯誤 | §4.1 |
| `INIT` 寫在 trigger / sync 埠上 | 編譯期錯誤 | §4.3 |
| 註冊巨集的子句、觸發策略、選項不是已知關鍵字（含埠型別有頂層逗號造成的錯位） | 編譯期錯誤，提示以 `using` 取別名 | 附錄 D |
| 資料檔單一寫入者（依實際路徑；同一寫入 URI 在兩個框）；`fw::File` 單一 `read_write` | 錯誤 | §4.4 §4.8 |
| plugin 寫入埠沒寫 `QUEUE` | 編譯期錯誤 | §4.8 |
| `ONE_INSTANCE` 的 plugin 同一實際路徑有兩個實例（兩個框、兩種 URI 寫法）；URI 接 URI 的終點不是 plugin 的參數埠 | 錯誤 | §4.8 |
| 資源 tap：資源不存在或不在本框、型別無 `.msg` 形式且未宣告檢視、`fw::File`、沒設 `period`、`period` 不大於 0、`output` 與 `resource` 同寫、`period` 用在輸出 tap、`record` 但行程框無 `tap_record` | 錯誤 | §4.10 |
| trace / 鍵的 tap（M8 S4）：block 不存在或不是 behavior block、鍵不存在（附 did you mean）、鍵的型別無 `.msg` 形式且未宣告檢視、寫了 `period`、一個 tap 寫了兩種對象、`record` 但行程框沒有 `tap_record: true` | 錯誤 | §4.13 |
| `checkpoint` 寫在 trace 以外的 tap、`checkpoint` 不大於 0（M9 S1）；`tap_record` 寫成 `out://` URI（M4 寫法） | 錯誤 | §6 M9 C4、R2 |
| 連線的 `queue` 用在終點不是 URI 寫入埠；`out://` 的副檔名不支援或型別不是 `.msg`；`state://` 型別不是 `.msg`；提案埠型別與同 URI 讀取端不同 | 錯誤 | §4.8 |
| 資源同寫 `type` 與 `plugin`；`plugin` 不是 `data://`；`data://` 接到一般埠；`restore_last_clean` 沒有 `backup_on_open`；`copy_on_open` 與 `backup_on_open` / `after_crash` / `create_if_missing` 同用；只有 `read` 使用者卻寫寫入選項；`backup_on_open` 沒寫 `keep`；`validate` 未註冊；跨框 `read` 綁定寫了 `plugin` 以外的鍵；`store:` 用在沒有 `fw_save` / `fw_load` 的型別或寫了 `after_crash` | 錯誤 | §4.4 |
| `policy: versioned` 用在非 COW 型別；`policy` 值不合法；`max_retained_tiles` 用在 `writer_pref` | 錯誤 | §4.4 |
| `FW_COW_TYPE` 漏列成員、順序不符、成員型別不是 `fw::TiledMap` / COW 型別 / trivially copyable | 編譯期錯誤 | §4.4 |
| 呼叫連線：單一提供者、同框、不可呼叫自己 | 錯誤 | §4.3 |
| 呼叫鏈逾時外層不大於內層 | 警示 | §4.3 |
| ROS 邊界 block：埠未綁定 topic、綁定不存在的埠、非邊界 block 寫了綁定；埠型別無 `.msg` 形式或不含 ROS 編譯；`stamp` 與方向或型別不符（無 header 卻設 `header` / `envelope`）；QoS depth 為 0；ROS 輸出埠上的佇列或 `MAX_WAIT` | 錯誤（型別無 `.msg` 形式、ROS 輸出埠設 latest / sync 為編譯期錯誤） | §4.3 §4.7 §4.12 |
| ROS 輸出埠未連線 | 警示 | §4.12 |
| `ros_service_in` 未設 `timeout`；service 名稱未設；非 service block 寫了 service 綁定；`ros_service_out` 設了 `timeout` / `max_inflight`（屬呼叫者）；service block 不含 ROS 編譯 | 錯誤 | §4.7 |
| `ros_service_in` 未提供 `on_error`（失敗時外部呼叫者收不到回應） | 警示 | §4.7 |
| `on_error: restart` 或 `on_crash: restart` 未設 `restart_backoff`；設在宣告 `RESTART_PROCESS` 的 block 或 ROS 邊界 block；`input_timeout` 設在 trigger / sync 以外的埠 | 錯誤 | §5 |
| `ON_SYNC` 少於 2 個埠；`SYNC_TIMEOUT` 搭配簡寫形式或沒有 `ON_SYNC`；`SYNC_SLOP` 與 `SYNC_EXACT` 並用 | 編譯期錯誤 | §4.3 |
| sync 埠沒有接上游 | 錯誤 | §4.3 |
| 內建 block 的型別變數衝突或解析不出來；數值運算接到非數值型別；`init:` 用在內建 block 的 `when` 埠以外；`fw/Compare` 的 `op:` 缺少或不合法、用在其他 block | 錯誤 | §4.6 |
| R6：EOS 等待圖有環（`ON_EOS` / `PERIOD` 送出的輸出經 trigger / sync 連線回到同一 block 等） | 錯誤 | §4.3 |
| `mode: job` 接有永不結束的觸發源頭（ROS 輸入、`tf_in`、`ros_service_in`） | 警示 | §4.3 |
| mcap driver：未設 `use_sim_time: true`；一張圖兩個以上；埠未綁定 topic；`file` 為空或非 `bags://`；非 mcap driver 寫了 `file` / `topics`；播放參數照一般參數檢查 | 錯誤 | §4.7 |
| `STREAM(n)` 接到明確設得更小的佇列；環上連線可能丟資料 | 警示 | §4.3 |
| `mode: job` 接有永不結束的資料源頭 | 警示 | §4.3 |
| 行為樹裡沒有次數上限、也不等待的迴圈（`Repeat` / `RetryUntilSuccessful` 的 -1、`KeepRunningUntilFailure`），而樹的結束要等一個依來源規則結束的 block（code `endless_loop`） | 警示 | §4.3 |
| worker 數 + Σ(`THREADS` − 1) 超過核心數（逐框與全部框合計）；圖上 `threads` 小於 1 為錯誤 | 警示 | §4.3 |
| 描述子 ABI 版本不符 | 拒絕載入 | §5 |
| BT algorithm 的輸入不是 `latest`；Condition 宣告 `ON_START` 等 stateful 子句；`fw::InOut` 用在 BT algorithm 以外 | 編譯期錯誤 | §4.13 |
| 行為樹（M8 S2 實作）：BT algorithm 放在大圖或一般 algorithm 放進樹；沒有任何 tick 來源；trigger 埠沒寫 `queue`；共用一個鍵的埠型別不一致；常值轉不成埠的型別；`Switch` case 不是 `FW_ENUM` 的名稱；`const T&` 輸入沒接鍵、沒填常值也沒有 `INIT`；節點實例名稱重複；`SubTree` 循環引用；leaf 的資源埠沒有對應的樹檔資源；wake 埠沒寫 `queue`；子樹的 `inputs` 被子樹內的 leaf 寫入（含 `InOut`）；BT algorithm 的埠名為 `name` / `child` / `children`（編譯期） | 錯誤 | §4.13 |
| 當 SubTree 使用的樹檔寫了 `mode` / `queue` / `tick`（不起作用） | 提示（`fw check`） | §4.13 |
| behavior block 的 trigger / wake 埠溢出（每次 activate 一次，轉 degraded） | 執行期警示 | §4.13 |

## 附錄 D：實作約定（M1 起）

| 項目 | 約定 |
|---|---|
| 程式碼語言 | 原始碼註解、編譯期與執行期錯誤訊息、警示一律使用英文；設計文件維持中文 |
| ROS 依賴範圍 | 核心（描述子、registry、排程器）不依賴 ROS 2，可在任何平台建置與測試；LifecycleNode、ROS 時鐘、pub/sub 為獨立目標，於 Humble 環境建置 |
| 時間戳記 | `fw::Time` 為 ROS 時鐘的 int64 奈秒，可與 `builtin_interfaces/Time` 無損互轉 |
| 函式參數順序 | 依位置對應，型別與宣告不符時編譯期報錯。第一個參數可選擇宣告 `fw::Context& ctx`（依型別辨識、不對應任何埠，§4.1），其餘順序接在它之後。單一處理函式：`INPUTS` 依序 → `RESOURCES` 依序 → `OUTPUTS` 依序；多個處理函式：見 §4.1 參數順序表 |
| 內建數值型別 ID | `fw/bool`、`fw/int32`、`fw/int64`、`fw/float32`、`fw/float64`、`fw/string`（皆為行程內型別） |
| `.msg` 型別的偵測 | 標頭以 `__has_include` 偵測 rosidl：有 ROS 的編譯單元才啟用 `.msg` 型別 ID，核心不依賴 ROS。rosidl 的型別名稱不是 `constexpr`，`fw::type_id<T>()` 為一般函式 |
| 埠的型別資訊 | 描述子中每個埠帶 `{ id, wire（.msg 形式的 ID，行程內型別為空）, stamped（.msg 形式最上層含 Header，供 ROS 邊界使用） }`；M2 起描述子 ABI 版本加一 |
| 多框圖 | `GraphSpec` 是整張圖的內部結構（M3 起由圖描述檔解析產出）：宣告行程框與各框設定（`workers`、`stop_timeout`、`stats_window`、`detection_min_samples`），每個 block 屬於一個框；`Container(graph, box)` 只執行該框，載入檢查作用於整張圖。未宣告任何框時全部 block 屬於同一個隱含的框（只限程式碼建圖的測試與範例；圖描述檔必須宣告 `boxes`） |
| 跨框收發 | 核心不依賴 ROS：跨框輸出於處理函式返回後交給送出介面，接收經 `push_any`；ROS 層（`BoxNode`）於 configure 建立 `rclcpp::GenericPublisher` / `GenericSubscription`、cleanup 時釋放。序列化函式在 block 的 `.so` 中產生（需知道實際型別，含 TypeAdapter 轉換），經描述子提供；不含 ROS 編譯的 block 其埠不能跨框（載入時說明） |
| `fw_msgs` | 信封等框架訊息型別為獨立的 ament 套件 `fw_msgs`（rosidl 產生），隨 installed package 發布；只供測試的訊息（如 header 位置不同的型別）放在 `fw/tests/fw_test_msgs`，不發布 |
| ROS 邊界的序列化 | `WireCodec` 的 `to_cdr` 可帶要寫入的 `header.stamp`、`from_cdr` 可取出 `header.stamp`（描述子 ABI 版本 3）。`header.stamp` 的位置每個型別探測一次並快取（§4.12） |
| ROS 邊界的執行緒 | 2026-11-17 起（與不用框架的對照實作比較 CPU 時改）：每個框兩條 executor 執行緒，各是一個 SingleThreadedExecutor。**控制執行緒**跑節點的預設 callback group（生命週期與參數服務）；`on_deactivate` 在這裡等排空最久到 `stop_timeout`，資料執行緒照常收訊息、回應 service，所以等待中的 block 拿得到它要的回應。**資料執行緒**跑其餘的 group：跨框輸入、ROS 輸入、service、flow、診斷與 EOS 計時器。跨框與 ROS 輸入的 callback 只解開信封的標頭（時間戳記、序號、run、型別名稱）、做序號與遺失的統計，然後把序列化的位元組（不複製）交給框；**反序列化在框的 worker 上**：每個輸入一條依序佇列，佇列有東西而沒有任務在處理時才送一個任務到 worker pool，任務依序取出、反序列化、投遞，一次最多 16 筆後重新排到 pool 尾端。同一輸入同時只有一個任務，順序不變；不同輸入在不同 worker 上並行，一張大影像不會卡住其他 topic。佇列中的每一筆從放入到投遞完都算未完成的工作（靜止判定、`lossless`、job、EOS）；「已看到」的序號在投遞之後才記，EOS 不會越過還在佇列裡的訊息，格式錯誤或型別不符的訊息也經同一條佇列依序記錄。佇列上限是該 subscription 的 QoS 深度，滿了丟最舊的，計入該輸入的 `dropped`（統計與輸入結束時的遺失警示）。`stamp: receive` 的接收時間在 callback 上取。反序列化因此占用框的 worker：大型輸入多的框要給夠 `workers`。原本（M3 起）是一個執行緒數為 `hardware_concurrency` 的 MultiThreadedExecutor，讓大訊息的反序列化彼此並行；但它每收到一筆訊息就在執行緒之間交接一次 wait set，`ekf_nav`（4 框，8 核）光這一項占約 2.8% 的單核（24.5% → 21.7%，縮成 2 或 4 條幾乎不變），而只縮成一條又會讓大訊息卡住其他 topic、讓 deactivate 與等待 service 回應的 block 互相卡住。資料執行緒的所有 entity（跨框與 ROS 輸入、service、client、flow、診斷與 EOS 計時器）共用一個 callback group：executor 只有一條執行緒，各自一個 group 不會並行，只會讓每次等待都要收集、掛上、拆下更多 guard condition（原本每個 subscription / service 各一個，依圖算上限預先建好；`ekf_nav` 約 0.9% 的單核）。這個 group 在 BoxNode 建構時（節點加入 executor 之前）建立、節點存在期間不銷毀：Humble 的 executor 不一定撿到 spin 中才建立的 group，且以原始指標持有其 guard condition，spin 中銷毀會存取已釋放的記憶體。資料 executor 以 `add_node` 加入節點，會跳過已綁到控制 executor 的預設 group。同一天再減的固定與每筆成本（`ekf_nav` 與對照實作的差距 6.1% → 4.1% 的單核）：序列化與反序列化用的型別支援每個型別只查一次（`rmw_serialize` / `rmw_deserialize` 收到 rosidl_typesupport_cpp 的 handle 時，每次都向它要 RMW 自己的型別支援，它每次都 `dlsym` 並格式化字串；改傳一個會記住答案的 handle，與 RMW 無關）；送出端的序列化緩衝每條執行緒重用，超過 64 KB 的用完即還；EOS 期限的計時器（50 ms）只在有輸入等待送出端的最後一筆時才開，原本一直跑；`fw_container` 主執行緒等停止的 pipe（訊號、外層行程消失立即喚醒），其餘的檢查（告訴外層的狀態、重啟）live 每 250 ms、job 每 50 ms，原本一律每 50 ms 醒來；AgentLink 對 agent 報告的檔案與可串流清單每秒比對一次，處理完 agent 的訊息後立即再比對，原本每 200 ms。大訊息（點雲 36 KB / 360 KB / 1.2 MB，10 Hz 跨框）不受影響，各省約 1～2%；差距隨訊息變大是 est 的 `TiledMap`（versioned 資源）讀寫比對照實作的 `unordered_map` 貴，與傳輸無關 |
| mcap 讀寫 | Humble 的 rosbag2 訊息結構只有一個時間（寫入時 `log_time` 與 `publish_time` 相同），tap 錄製與 mcap driver 因此直接使用 `mcap_vendor` 的 mcap 函式庫，schema / 編碼沿用 ROS 2 慣例（`ros2msg` + `cdr`），`ros2 bag` 與 Foxglove 照常可讀 |
| Linux 驗證環境 | `fw/docker/Dockerfile`：以 `ros:humble-ros-base` 為底，加上 `cv_bridge`、OpenCV、`rosbag2_storage_mcap` 等開發依賴；`fw/docker/test.sh` 建置 `fw_msgs`、`fw_test_msgs` 與 fw 並執行全部測試 |
| 不可重入 block 的輸出順序 | block 從執行開始到輸出全部送出（含跨框序列化）都維持占用，下一次執行不會搶先送出，下游與跨框序號因此依執行順序；阻塞偵測的忙碌時間只計處理函式本身 |
| `INIT(v)` 時間戳記 | 0 |
| 一般函式形式的觸發來源 | 恰好一個（單一 trigger 埠、一組 sync 埠或 `PERIOD`）；零個或多個皆為編譯期錯誤，多個時改用 `FW_REGISTER_ALGORITHM_CLASS` 搭配 `ON` / `ON_PERIOD` |
| `Msg<T>&` 輸出 | 用於轉送收到的訊息，或以 `fw::make_msg(v, stamp)` 明確指定時間戳記；未設值時拋出例外（依一般 block 例外處理），可能不輸出時改用 `fw::Optional<Msg<T>>&` |
| ABI 標記 | 版本號 + 架構 + 編譯器主版本（如 `1/arm64/gcc11`），三者皆須相符 |
| 註冊巨集的關鍵字 | 子句、觸發策略、選項不是全域巨集（以 token 黏接轉為內部巨集，不汙染命名空間）；每個位置都檢查是否為已知關鍵字，拼錯即編譯期報錯 |
| 埠型別的逗號 | 埠型別不可含頂層逗號（如 `std::map<K, V>`），須先以 `using` 取別名；錯位會被關鍵字檢查抓到並提示改法。`INIT(...)` 的值可含逗號（由 `INIT` 的括號保護） |
| M1 的子圖描述 | 圖描述檔格式於 M3 定案為 YAML（附錄 B），M1 先以程式碼中的 `GraphSpec` 結構建圖（測試與範例使用）；R1–R6 等載入時檢查作用於 `GraphSpec`，M3 的檔案解析產出同一結構 |
| `ON_PERIOD` 的語法順序 | `ON_PERIOD(t, &Cls::fn [, catchup] [, USES] [, EMITS])`：處理函式固定在第二個位置，選項在後（與 `ON` 一致）。前處理器無法分辨第二個參數是 `catchup` 還是 `&Cls::fn`（對 `&` 做 token 黏接會編譯失敗），因此 `catchup` 放在選項位置 |
| activate 內的順序 | `ON_ACTIVATE` → filesystem 來源送出初值（M4）→ 啟動計時器與 driver；block 在第一筆資料前完成重置 |
| `PERIOD` 的時鐘（M3 定案） | 依 ROS 時鐘排程：實際時間時換算成實際時間的等待；模擬時間時由 BoxNode 訂閱 `/clock`，每則喚醒計時器（mcap driver 自行發布時在行程內直接喚醒）。前一次觸發尚未執行時，新的觸發合併並計入統計（`coalesced_ticks`）；向前跳躍或落後超過一個週期時只觸發一次並跳過錯過的週期；宣告 `catchup` 時逐一補發（前一次執行完才發下一次，時間戳記為原本排定的時間，不合併）。向後跳躍（bag 重播、循環、系統校時往回調）時從新的時間重新起算、不補發並記錄一次；模擬時間尚未收到 `/clock`（時間為 0）時不觸發；activate 後 5 s（實際時間）仍未收到 `/clock` 時警示一次。呼叫逾時、`stop_timeout`、統計視窗、重啟退避、`eos_timeout` 仍為實際時間 |
| 跨處理函式阻塞偵測的視窗 | 每個 `stats_window`（預設 1 s）結束時評估一次；判定所需的樣本數規則見 §4.3。到達間隔只記筆數與首末時間，不保留每筆時間，記憶體固定 |
| 未連線的輸入 | 載入時警示：trigger 埠未連線（永不觸發）、latest 埠未連線且無 `INIT` 又被非 Optional 參數使用（處理函式永不執行） |
| 需要重啟行程時的容器 | `stop_timeout` 內未停止的執行緒無法收回；容器保留其內部狀態直到行程結束（不釋放，避免執行緒存取已釋放的記憶體），由 `fw_container` 外層重啟（M4 S8，§5） |
| 外部送入資料 | `Container::push("block.input", Msg<T>)` 由行程框外送入資料，M2 的跨框接收端與測試使用。只收 `Msg<T>`（由 `fw::make_msg` 建立），確保資料本體不是 const 物件，取值參數移交所有權時才合法（§4.2）。與生命週期同步：只在 active 時接收，deactivate 一開始即停止接收，與 cleanup 互斥。停止接收以旗標實作，push 在取鎖前後各檢查一次，deactivate 只需等待已進行中的少數 push（不受讀寫鎖偏向讀取端影響），這段等待計入 `stop_timeout`。M2 起 push 回傳列舉（`accepted` / `not_active` / `no_such_port` / `type_mismatch`），跨框接收端在回傳 `not_active` 時以「deactivate 期間拒收」計入統計 |
| 生命週期回呼拋出例外 | 可回復的轉換（`ON_CONFIGURE`、`ON_ACTIVATE`）失敗即中止轉換；無法回復的轉換（`ON_DEACTIVATE`、`ON_CLEANUP`，資料已排空、源頭已停）照常完成，例外記入日誌與該回呼的統計，交由健康狀態處理（M3） |
| 阻塞偵測的紀錄範圍 | 只在偵測會生效的埠上記錄（不可重入、兩個以上資料處理函式的 block 的 trigger 埠，且非 `MAX_WAIT(fw::unbounded)`），紀錄量以一個統計視窗為上限 |

---

## 附錄 E：ORB-SLAM3 移植筆記

這個附錄屬於另一個專案：把 ORB-SLAM3 改寫為 fw 專案（原始碼在 fw 之外，由使用者自行進行）。它留在這裡是因為 §4.13 的範例以它為前提，而且移植時遇到的框架問題會回到本文件。E.0–E.7 是「把 Atlas 改成 COW 型別」的流程（原 `fw/docs/orbslam3_atlas_cow.md`）；E.8 是移植演算法本體的筆記（原 `fw/docs/orbslam3_tutorial.md` 第 14 章，文中的章節編號指那份舊教學，block 的骨架也在其中，可由 git 歷史取回，最後存在於 commit `880163e`）。

### E.0 流程：把 ORB-SLAM3 的 Atlas 改成 COW 型別

> 狀態：評估完成，風險對策已定案，尚未開始（2026-11-10）
> 前提：§4.13 的 Tracking 範例假設 Atlas 是 COW 型別、資源設為 `versioned`
> 原始碼：`~/Desktop/ORB_SLAM3`（以下行號皆指這份）。成本數字是依資料結構推算的量級，**沒有實測**

原 ORB-SLAM3 教學（`orbslam3_tutorial.md`，2026-11-14 併入 `fw/docs/tutorial.md`，後者於 2026-11-15 拆分時這部分沒有留下；兩者都可由 git 歷史取回，見 §0.2）第 8 章的 Atlas 是普通 struct 加 `writer_pref`。這份文件說明怎麼把它改成 `FW_COW_TYPE`，好讓資源可以設成 `versioned`（§4.4）。內容依序是：為什麼要改、現況、目標結構、四個階段的步驟與驗收條件、成本、風險。

---

### E.1 為什麼要改

| | `writer_pref`（教學現況） | `versioned`（改完） |
|---|---|---|
| tracking 讀地圖 | local BA 寫回、迴路修正期間要等鎖 | 永不等待，讀最近一次發布的版本 |
| behavior block 的 Tracking 樹（§4.13） | 整個 tick 持有讀鎖，寫入者要等這一幀做完 | 每個 tick 固定一個版本，不持有鎖 |
| tracking 寫地圖（初始化、開新地圖） | 要拿寫鎖，會擋住其他讀取者，所以教學改成交給 `lm` | 直接寫，只與其他寫入者排隊 |
| BA 的輸入 | 要手動複製 local window 與姿態圖（教學第 9 章的兩個 TODO） | `problem.atlas = *atlas`，O(1)，GBA 跑幾秒都拿著同一個一致的快照 |
| 原版的同步機制 | 每個物件 3～4 把 mutex，加上 `mMutexMapUpdate`、`RequestStop` | 全部不需要 |

這件事和教學第 14 章「把 TODO 換成真的演算法」本來就要做的事（拿掉執行緒與 mutex）高度重疊，只是多了「指標改成 id」這一層。

---

### E.2 現況：一張指標網，而且讀取時也在寫

#### 2.1 指標互相引用

| 物件 | 指標欄位 | 位置 |
|---|---|---|
| `Atlas` | `mspMaps`、`mpCurrentMap`、`mvpCameras`、`mpKeyFrameDB`、`mpORBVocabulary` | `include/Atlas.h:144–160` |
| `Map` | `mspKeyFrames`、`mspMapPoints`、`mvpReferenceMapPoints`、`mpKFinitial`、`mpKFlowerID`、`mpFirstRegionKF`、`mvpKeyFrameOrigins` | `include/Map.h:140–175` |
| `KeyFrame` | `mvpMapPoints`、`mConnectedKeyFrameWeights`（`map<KeyFrame*,int>`，共視圖）、`mvpOrderedConnectedKeyFrames`、`mpParent` / `mspChildrens`（spanning tree）、`mspLoopEdges`、`mspMergeEdges`、`mPrevKF` / `mNextKF`、`mvpLoopCandKFs`、`mvpMergeCandKFs`、`mpMap`、`mpImuPreintegrated` | `include/KeyFrame.h:409–485` |
| `MapPoint` | `mObservations`（`map<KeyFrame*, tuple<int,int>>`）、`mpRefKF`、`mpReplaced`、`mpHostKF`、`mpMap` | `include/MapPoint.h:204–245` |
| `KeyFrameDatabase` | `mvInvertedFile`（詞 → `list<KeyFrame*>`） | `include/KeyFrameDatabase.h:91` |

**已經存在的 id 版本：** save/load 時，ORB-SLAM3 會把指標轉成 id 再轉回來（`PreSave` / `PostLoad`），對應的欄位是 `mvBackupMapPointsId`、`mBackupConnectedKeyFrameIdWeights`、`mvBackupChildrensId`、`mvBackupLoopEdgesId`、`mBackupObservationsId1/2`、`mBackupRefKFId`、`mvBackupInvertedFileId`。換句話說，id 版的結構定義已經有了，可以照抄。g2o 的頂點本來也是用 `mnId`。

#### 2.2 物件上的暫存欄位

各個演算法把這些欄位當成「這一輪的標記或暫存」，所以**讀取的過程中也在寫地圖**。COW 下，每一次寫都會觸發 tile 複製。

**`KeyFrame`（`include/KeyFrame.h:324–369`）**

| 用途 | 欄位 | 寫入者 |
|---|---|---|
| tracking 的去重標記 | `mnTrackReferenceForFrame` | Tracking（`UpdateLocalKeyFrames`） |
| 融合的去重標記 | `mnFuseTargetForKF` | LocalMapping（`SearchInNeighbors`） |
| local BA 的範圍標記 | `mnBALocalForKF`、`mnBAFixedForKF`、`mnBALocalForMerge`、`mnNumberOfOpt` | Optimizer |
| 位置辨識的查詢暫存 | `mnLoopQuery` / `mnLoopWords` / `mLoopScore`、`mnRelocQuery` / `mnRelocWords` / `mRelocScore`、`mnMergeQuery` / `mnMergeWords` / `mMergeScore`、`mnPlaceRecognitionQuery` / `mnPlaceRecognitionWords` / `mPlaceRecognitionScore`、`mbCurrentPlaceRecognition` | KeyFrameDatabase |
| GBA 的結果暫存 | `mTcwGBA`、`mTcwBefGBA`、`mVwbGBA`、`mVwbBefGBA`、`mBiasGBA`、`mnBAGlobalForKF` | Optimizer、LoopClosing |
| 地圖合併的暫存 | `mTcwMerge`、`mTcwBefMerge`、`mTwcBefMerge`、`mVwbMerge`、`mVwbBefMerge`、`mBiasMerge`、`mnMergeCorrectedForKF`、`mnMergeForKF`、`mfScaleMerge` | LoopClosing |

**`MapPoint`（`include/MapPoint.h:171–197`）**

| 用途 | 欄位 | 寫入者 |
|---|---|---|
| tracking 的投影暫存（每幀） | `mTrackProjX/Y`、`mTrackDepth`、`mTrackDepthR`、`mTrackProjXR/YR`、`mbTrackInView`、`mbTrackInViewR`、`mnTrackScaleLevel(R)`、`mTrackViewCos(R)` | Tracking（`SearchLocalPoints`、`Frame::isInFrustum`） |
| tracking 的去重標記（每幀） | `mnTrackReferenceForFrame`、`mnLastFrameSeen` | Tracking |
| BA、融合、迴路的標記 | `mnBALocalForKF`、`mnFuseCandidateForKF`、`mnLoopPointForKF`、`mnCorrectedByKF`、`mnCorrectedReference`、`mnBAGlobalForKF`、`mnBALocalForMerge` | LocalMapping、LoopClosing、Optimizer |
| GBA、合併的結果暫存 | `mPosGBA`、`mPosMerge`、`mNormalVectorMerge` | Optimizer、LoopClosing |

#### 2.3 Tracking 每一幀都寫地圖

- 計數：`IncreaseVisible` / `IncreaseFound`（`src/Tracking.cc:2093, 3013, 3357, 3379`）
- 暫存欄位：`src/Tracking.cc:2761–2767, 3444–3596`

這兩項不處理，COW 就沒有意義：tracking 每幀會複製幾千個點的 tile。

---

### E.3 目標結構

```text
Atlas (FW_COW_TYPE)
├─ maps:      TiledMap<MapId, MapInfo>          IMU initialized flags, BA1/BA2, origin KF, change index,
│                                               big-change index, merged_into (no member id sets: see the tile rules)
├─ map_kfs:   TiledMap<pair<MapId, KfId>, Empty>   which keyframes belong to which map, one entry per tile
├─ map_mps:   TiledMap<pair<MapId, MpId>, Empty>   same for map points
├─ keyframes: TiledMap<KfId, KeyFrameTile>      mutable part only, about 12 KB: pose, velocity, bias, map point ids,
│                                               connection weights, spanning tree, loop/merge edges, map_id
│             KeyFrameTile::preint = shared_ptr<const IMU::Preintegrated>   replaced (not changed) when the bias changes
│             KeyFrameTile::features = Msg<const KeyFrameFeatures>   keypoints, descriptors, BoW, grid: about 150 KB,
│                                                                    never changes after creation, shared, never copied
├─ points:    TiledMap<MpId, MapPointTile>      one point per tile: position, normal, descriptor, observations,
│                                               ref KF, bad / replaced, visible / found counters, map_id
├─ kfdb:      TiledMap<pair<WordId, Chunk>, Postings>   BoW inverted index, each postings chunk holds at most B
│                                                       keyframes (e.g. 64); appends touch only the last chunk
└─ current_map, next_kf_id, next_mp_id, version (trivially copyable)
```

```cpp
struct Atlas {
    fw::TiledMap<MapId, MapInfo> maps;
    fw::TiledMap<MapKf, Empty, MapKfHash> map_kfs;          // MapKf = pair<MapId, KfId>
    fw::TiledMap<MapMp, Empty, MapMpHash> map_mps;
    fw::TiledMap<KfId, KeyFrameTile> keyframes;
    fw::TiledMap<MpId, MapPointTile> points;
    fw::TiledMap<WordChunk, Postings, WordChunkHash> kfdb;  // WordChunk = pair<WordId, Chunk>
    MapId current_map = 0;
    std::uint64_t next_kf_id = 0, next_mp_id = 0, version = 0;
};
FW_COW_TYPE(slam::Atlas, maps, map_kfs, map_mps, keyframes, points, kfdb, current_map, next_kf_id, next_mp_id, version)
```

**最關鍵的一刀：KeyFrame 拆成「不會變的特徵」和「會變的狀態」。** 不拆的話，每次更新共視圖都要複製鄰居 KF 的整份特徵（約 20 × 150 KB）。原版 `KeyFrame.h:377–397` 那些 `const` 成員（`mvKeys`、`mvKeysUn`、`mvuRight`、`mvDepth`、`mDescriptors`、尺度表、相機內參）本來就不會變，加上建立後只算一次的 `mBowVec`、`mFeatVec`、`mGrid`，正好是切開的位置。

**tile 內容的規則（寫進型別的註解）：**
- **tile 的大小必須有上限，不能隨地圖變大而增長。** 第一次 `edit()` 一個 tile 時要整個複製它；tile 裡若有隨地圖增長的容器（例如「這張地圖所有 KF 的 id」、常見詞的整串 postings），每次寫入就是 O(n)，整段運行累計 O(n²)，比原版差一個量級。會增長的集合一律拆成「一筆一個 tile」（`map_kfs`）或固定大小的塊（`kfdb`）。KF 的共視邊、點的觀測數有自然上限，可以留在 tile 裡
- tile 必須是值語意：複製一份後，改副本不影響原本。可以有 `std::vector`、`std::map` 等容器，複製 tile 時會整份複製
- 指向不可變資料的 `Msg<const T>`（`shared_ptr<const T>`）可以放，例如 `features`
- **`cv::Mat` 是淺拷貝**：複製 tile 時，新舊版本共用同一塊像素或描述子資料。tile 裡的 Mat 只能整個替換（`desc = other.clone()`），不能改內容。原版 `MapPoint::ComputeDistinctiveDescriptors` 就是整個替換，但每個寫 Mat 的地方都要檢查
- 不可以有可變的裸指標或 `shared_ptr<T>`（非 const）。最容易踩到的是 `mpImuPreintegrated`：原版 `KeyFrame::SetNewBias` 會呼叫 `mpImuPreintegrated->SetNewBias(b)` 原地修改，`LocalMapping::InitializeIMU` 與 `Optimizer` 的慣性 BA 也是。照搬成 `shared_ptr<Preintegrated>` 的話，`edit()` 複製 tile 時只複製了指標，舊版本會跟著被改，而且不會有任何錯誤。正確的寫法是存成 `shared_ptr<const Preintegrated>`，換 bias 時複製一份、在副本上 `SetNewBias`、再整個換掉（教學[分塊地圖](fw/docs/concepts/tiled-map.md#tile-裡的指標)）。2026-11-20 起由框架在編譯時檢查：`TiledMap` 的 tile 須為 tile 型別，struct 以 `FW_TILE_TYPE` 宣告（`cv::Mat` 等以 `FW_TILE_UNCHECKED` 放行），`FW_COW_TYPE` 的成員也不可含指標
- 相機（`GeometricCamera*`，多型）與詞彙表不放進 Atlas：詞彙表已是 latest 輸入 `vocab`（教學第 8 章），相機改成 latest 輸入 `cam`，或放在 `MapInfo` 裡用值存參數

**big O：** 照上面的結構，每個操作的複雜度與原版相同，差的只有常數：
- 用 id 查 tile 是 O(log₃₂ n)，原版解指標是 O(1)。32⁴ 約 100 萬，實際最多 4～5 層，等同常數；熱迴圈用下面的快取指標就回到 O(1)
- 寫入一個物件：原版改一個欄位 O(1)；這裡是同一次寫入中第一次 `edit()` 時複製索引節點與整個 tile，O(log n + tile 大小)，之後同一次寫入再改它是原地改
- 迴路修正改寫整張圖：兩者都是 O(n)，這裡多一次複製，短時間內同時存在兩份地圖
- `KeyFrameDatabase::erase` 原版本來就是線性掃描 postings，分塊後不變；要更快可以在 KF 的 tile 記下它在每個詞的哪一塊

**讀取的成本與做法：** 用 id 查 tile，要走 32 叉 trie 3～4 層，每次約 50～100 ns，比解指標慢。`TrackLocalMap` 每幀要查幾千到上萬次，約多出 1 ms（幀預算 30～50 ms）。在同一個版本內，`find()` 回傳的 `const Tile*` 一直有效（版本被持有期間 tile 不會被釋放），所以熱迴圈前先查一次、存成指標重複用，效果等同原版的指標。

---

### E.4 步驟

每一步都要能單獨驗證，下一步才開始。驗收指標一律是 EuRoC 上的 ATE（絕對軌跡誤差），比較對象是第 0 步記下的基準。

#### 第 0 步：基準

1. 原版 ORB-SLAM3 跑 EuRoC 的 stereo-inertial（至少 MH_01、MH_03、MH_05、V1_02、V2_02，難易各半），每個序列跑 5 次
2. 記下每個序列 ATE 的中位數與範圍、keyframe 數、map point 數、迴路次數、每幀 tracking 時間的中位數與 p99
3. 存成 `bench/baseline.csv`，之後每一步都用同一個腳本產生同一種表

原版本身是非確定性的（多執行緒），所以比較的是「範圍有沒有重疊」，不是逐位相同。

4. **確定性 harness**（風險 3 的主要對策，見第 7 節）：讓原版依序執行，每次跑出逐位元相同的結果
   - 每幀呼叫 Tracking；產生新 KF 時同步跑一輪 LocalMapping（把 `LocalMapping::Run()` 迴圈的一輪抽成函式）；LoopClosing 同步跑，或先關掉
   - 固定亂數種子：原版只有 `TwoViewReconstruction.cc:81` 設過，PnP、Sim3 的 RANSAC 要補
   - 每幀輸出 state、inlier 數、位姿（原始 bit）、新增的 KF 與點的數量；每個 KF 輸出 local BA 的結果與剔除的點數
   - 跑兩次確認逐位元相同，存成 `bench/trace_baseline/`。約改 200～300 行原版程式

#### 第 1 步：暫存欄位搬出地圖（仍用指標）

逐一處理第 2.2 節表格的每一列，改成演算法自己的區域狀態：

| 原本的寫法 | 改成 |
|---|---|
| 去重標記：`pKF->mnTrackReferenceForFrame = mCurrentFrame.mnId` | 保留原版的幀號技巧，但陣列由演算法持有：`std::vector<FrameId> seen` 以 id 為索引（第 3 步前用 `mnId`），不用清空、O(1)，複雜度與原版相同 |
| BA 範圍標記：`mnBALocalForKF`、`mnBAFixedForKF` | Optimizer 內的 local / fixed 集合（`Map` 已有 `msOptKFs`、`msFixedKFs` 可參考） |
| 查詢暫存：`mnLoopQuery`、`mLoopScore` 等 | `KeyFrameDatabase::Detect*` 內的 `unordered_map<KeyFrame*, Score>` |
| 投影暫存：`mTrackProjX` 等 | Tracking 內以 map point 為鍵的 `unordered_map`，或與 `mvpLocalMapPoints` 平行的 vector |
| GBA / 合併的結果暫存：`mTcwGBA`、`mPosGBA` 等 | GBA 的結果結構（教學第 9 章的 `GlobalBaResult`），由 `apply` 一次寫回 |

**欄位依「誰寫、誰讀」分三類，搬法不同：**

| 類別 | 例子 | 搬法 |
|---|---|---|
| A. 一個函式內用完 | `mnFuseTargetForKF`（LocalMapping）、`mnLoopQuery` / `mnRelocQuery`（KeyFrameDatabase） | 演算法自己的區域狀態 |
| B. 同一輪、跨函式（其實是藏起來的參數或回傳值） | `mbTrackInView`、`mTrackProjX`：`Frame::isInFrustum` 寫，`ORBmatcher::SearchByProjection` 讀；`mnCorrectedByKF`：`LoopClosing` 寫，`Optimizer` 讀 | 一個「這一輪的 context」結構，當參數傳下去 |
| C. 跨模組（算與套用分開） | `mnBAGlobalForKF`、`mTcwGBA`、`mPosGBA`：`Optimizer` 算，`LoopClosing` / `LocalMapping` 套用並沿 spanning tree 傳播 | GBA 的結果結構（第 7 節風險 1 的「傳播」規則） |

死欄位直接刪掉：`mnLoopPointForKF`（只在 `MapPoint.cc` 初始化）、`mnNumberOfOpt`（只在 `KeyFrame.cc`）。

**迭代順序不能變：** 搬出來的集合只用來判斷「是否在裡面」，迭代仍走原本的 vector。改用 `unordered_set` 迭代會改變浮點運算的順序，harness 就無法逐位元比對。

**計數（第 2.3 節）：** `mnVisible` / `mnFound` 只給 `LocalMapping::MapPointCulling` 算 found / visible 比例用。改成 tracking 在本地累加，隨 `new_kf` 一起送出，由 `lm` 寫回地圖。行為差異是計數晚幾幀才反映到地圖上（下一個 keyframe 之前）。

**驗收：**
- harness 的輸出與 `bench/trace_baseline/` **逐位元相同**（計數延後寫回那一組除外：它會改變 `MapPointCulling` 的時機，所以放在最後單獨做，只用 ATE 驗收）
- ATE 範圍和基準重疊
- `grep` 確認第 2.2 節的欄位已全部從 `KeyFrame.h` / `MapPoint.h` 移除（不是只停止使用）
- 每幀 tracking 時間沒有明顯變慢

這一步最容易改出錯：搬錯通常不會崩潰，只會讓追蹤品質下降（例如去重用的狀態沒有每幀失效，或 `SearchLocalPoints` 兩段迴圈拿到不同份的「已配對」狀態）。所以每搬一組欄位就跑一次 harness，第一個不一致的幀就指出是哪一組搬錯。

#### 第 2 步：拆開 KeyFrame 的不可變部分（仍用指標）

1. 新增 `KeyFrameFeatures`，把第 3 節列的不可變成員搬進去；`KeyFrame` 持有 `std::shared_ptr<const KeyFrameFeatures>`
2. `Frame` → `KeyFrame` 的建構改成先建 `KeyFrameFeatures`
3. 存檔格式：`KeyFrameFeatures` 單獨序列化

**驗收：** harness 輸出與第 1 步逐位元相同；記憶體用量不增加。

#### 第 2.5 步：指標集合改成依 id 排序（仍用指標）

原版的 `std::set<KeyFrame*>`、`std::set<MapPoint*>`（`mspKeyFrames`、`mspChildrens`、`mspLoopEdges` 等）依位址排序，第 3 步換成 id 後順序一定會變。先在這一步把比較函式改成依 `mnId`，順序的改變集中在這裡。

**驗收：** ATE 範圍和基準重疊（順序變了，不能逐位元比對）；之後重新產生 harness 的基準 `bench/trace_ordered/`。

#### 第 3 步：指標改成 id，換成 COW 結構

1. 定義 `KfId`、`MpId`、`MapId`、`WordId`（強型別，不用裸的 `unsigned long`）
2. 依第 3 節建立 `Atlas`、`KeyFrameTile`、`MapPointTile`、`MapInfo`、`Postings`，欄位照抄第 2.1 節的 `mvBackup*` 結構
3. 改寫用到指標的模組（約 1.5～2 萬行，大多是機械式改寫：`pKF->GetPose()` → `atlas.keyframes.find(id)->pose`）：
   - `Tracking`、`LocalMapping`、`LoopClosing`
   - `Optimizer`、`G2oTypes`
   - `ORBmatcher`、`KeyFrameDatabase`、`Frame`
   - `MapPoint` / `KeyFrame` 的成員函式（多數改成以 `Atlas&` 為參數的自由函式）
4. 刪掉所有 mutex、`mMutexMapUpdate`、`RequestStop` / `Release` 協調
5. `PreSave` / `PostLoad` 不再需要；`fw_save` / `fw_load` 直接序列化 id 結構

**驗收：**
- harness 輸出與 `bench/trace_ordered/` 逐位元相同
- ATE 範圍和基準重疊
- `FW_COW_TYPE(slam::Atlas, ...)` 編譯通過（成員檢查由框架做）
- 規模測試：地圖從 100 個 KF 長到 1000 個時，每次插入 KF 的時間不隨之線性增加（抓「tile 隨地圖增長」的錯誤）
- 單元測試：複製 Atlas 後修改副本，原本的內容不變（每種 tile 各一個測試，特別是含 `cv::Mat` 的 `MapPointTile`）
- 每幀 tracking 時間增加不超過 2 ms（第 3 節的估計是約 1 ms）

#### 第 4 步：接上 fw

1. 圖上的資源改成 `atlas: { type: slam::Atlas, policy: versioned }`，先設 `max_retained_tiles` 觀察
2. 教學第 8、9 章的 TODO 換掉：tracking 直接寫（初始化、開新地圖）、BA 輸入改成整份 `*atlas`
3. Tracking 換成 behavior block（§4.13 的範例）

**驗收：**
- 在 fw 上跑同一組 EuRoC（mcap 重播，`lossless`），ATE 範圍和基準重疊
- 資源統計：`retained` 平時有上限，迴路修正後回落
- tracking 在資源統計裡的等鎖時間（`wait`）為 0

---

### E.5 寫入成本（推估）

| 寫入 | 頻率 | 改到的範圍 | 每次大約複製 |
|---|---|---|---|
| lm 插入 KF（建點、融合、剔除） | 每個 KF，約 2～3 Hz | 共視的約 20 個 KF、數千個點 | 1～2 MB（含索引節點） |
| Local BA 寫回 | 每個 KF | window 約 20 個 KF、約 3000 個點 | 約 1 MB |
| IMU 初始化與尺度修正 | 前 15 秒約 3 次 | 整張地圖（地圖還小） | 小 |
| 迴路修正、GBA、地圖合併 | 很少 | 幾乎整張地圖 | 1000 KF + 10 萬點約 30 MB，每次一份 |
| tracking 初始化、重置、開新地圖 | 很少 | 少量 | 小 |
| lm 寫回計數（第 1 步的做法） | 每個 KF | 上一段時間被看到的點 | 和插入 KF 重疊，幾乎不增加 |

平時的配置量約每秒幾 MB，只有迴路修正時尖峰一次。§4.4 對「一次改寫大範圍」的建議是改用 `writer_pref`；這裡的判斷是迴路修正很少發生，一次整份複製可以接受，換來 tracking 永不等鎖。這個判斷要在 arm64 板子上實測確認（§8 的壓力測試）。

舊版本由讀取者持有期間不會釋放：GBA 跑幾秒，這段時間舊版本整份留著，最壞情況是兩份地圖的記憶體。

---

### E.6 不在這份流程內

- 地圖大於 RAM（§4.8 的 disk–RAM 工作集）：ORB-SLAM3 的 Atlas 一般都放得進 RAM，之後真的需要再說
- 跨框讀 Atlas：照教學，由 `map_export` 定期匯出摘要
- localization-only 模式：結構上不影響，之後加在 Tracking 樹的分支

---

### E.7 風險與對策（2026-11-10 定案）

#### 風險 1：計算期間地圖已經變了

原版靠停住其他執行緒避免這個問題：`CorrectLoop` 先 `RequestStop` LocalMapping、`EmptyQueue()` 把佇列裡的 KF 先插入，並持有 `mMutexMapUpdate` 擋住 tracking；local BA 遇到迴路修正就設 `mbAbortBA` 中止。COW 下沒有人會被停住，改成寫回時處理。

**範圍：** 寫入者拿到的 COW 副本一定來自最新版本，所以在寫入函式裡算的東西不會過期。`lm` 的建點、融合、剔除都在寫入函式內，不受影響。會過期的只有在舊版本上算好、之後才寫回的結果。

**原則：** 在舊版本上算的結果都帶基準的 change index（放在 `MapInfo`），能用相對量就用相對量；寫回端依結果的種類，明確選「套用、重新錨定、丟棄」其中一種：

| 結果 | 寫回前可能發生的事 | 規則 | 原版的對應 |
|---|---|---|---|
| tracking 的 `new_kf` → `lm` | 迴路修正把 KF 移位；點被剔除或取代 | **重新錨定**：`new_kf` 帶相對 reference KF 的位姿，`lm` 用最新版本中 ref KF 的位姿換算世界座標；點 id 不存在或 bad 就跳過，被取代就改用取代它的點 | `EmptyQueue()`；`isBad()` / `GetReplaced()` |
| local BA 結果 → `apply` | 迴路修正或地圖合併 | **丟棄**：結果的 change index 比最新版本的舊就丟掉，計入統計；否則照常寫回，中途被刪的 KF 或點跳過 | `mbAbortBA` |
| 迴路修正 → `apply` | `lm` 又插入了 KF 和點 | **傳播**：快照之後才插入的 KF 沿 spanning tree 從父節點套用同一個修正，點跟著 reference KF | GBA 結束時的傳播（`LoopClosing.cc:2351`，與 `LocalMapping.cc:1330` 共用） |
| GBA 結果 → `apply` | 同上 | 照原版的傳播 | 同上 |
| tracking 的上一幀、速度 | 修正發生在兩個 tick 之間 | **照原版**：每個 tick 比較固定版本中的 change index 與上次看到的值，變了就設 `map_updated`，從上一個 KF 預測（`Tracking.cc:1746, 1890`），上一幀用 `mlRelativeFramePoses` 重新錨定（`:2781`） | 同左 |
| 地圖合併 | 地圖 id 改了 | `MapInfo` 加 `merged_into`，帶舊地圖 id 的結果沿著它找到新地圖 | 停住 LocalMapping、擋住 tracking |

真正新寫的只有第一列的重新錨定，其餘原版都有可參照的程式。

#### 風險 2：重構量大，數值不一定和原版一樣

第 4 節每一步的驗收（harness 逐位元比對，加上 ATE）。

#### 風險 3：暫存欄位搬錯，症狀不明顯

這些欄位實際上是函式之間借放在地圖物件上的參數與回傳值（第 1 步的 A / B / C 分類）。從類別刪掉欄位後，漏改的地方會編譯失敗，所以不會漏；風險是改得能編譯、能跑，但行為悄悄變了，只表現為 ATE 小幅變差，容易被原版本身的浮動蓋過。

**對策：** 第 0 步的確定性 harness 加上逐位元比對。第 1、2、3 步不改數學，輸出必須和基準完全相同，第一個不一致的幀直接指出搬錯的那一組。配合兩條規則：搬出來的集合不改變迭代順序；會改變順序的修改集中在第 2.5 步，單獨用 ATE 驗收。

### E.8 移植 ORB-SLAM3：把骨架換成真的演算法

> **這一章未實測。** 到第 13 章為止都跑過，但下面是讀 ORB-SLAM3 原始碼整理的改寫方向，沒有人真的做完過。做的過程中如果遇到框架不夠用的地方，請回報，不要繞過去。

#### 整理核心

把 `src/`、`include/`、`Thirdparty/` 放進 `libs/orbslam3_core/`，然後：

- **移除：** `System`、`Viewer`、`FrameDrawer`、`MapDrawer`，以及 `find_package(Pangolin)`。
- **移除：** 所有 `std::thread`、`Run()` 迴圈、`Settings` 讀檔（改成第 4 章的參數）。
- **注意編譯選項：** 上游的 `CMakeLists.txt` 在 Release 下用 `-march=native` 與 C++11。fw 用 C++17。**所有傳遞 Eigen 型別的程式碼（核心、Thirdparty、blocks）必須用相同的選項**，否則 Eigen 的對齊假設不一致，會在執行時莫名崩潰。在 `add_subdirectory` 與 `fw_add_blocks` 之前統一設定。
- **Thirdparty：** 上游把 DBoW2、g2o 編成 `.so`。用 `add_subdirectory` 加進來，靜態或動態的做法見第 2.4 節。

#### 跨執行緒呼叫怎麼改

這張表是工作量的核心。所有名稱都查過上游原始碼：

| 原版 | fw 中 |
|---|---|
| `mpLocalMapper->InsertKeyFrame()`（Tracking） | `tracking.new_kf` 輸出 |
| `mpLoopCloser->InsertKeyFrame()`（LocalMapping） | `lm.to_loop` 輸出 |
| `mpLocalMapper->AcceptKeyFrames()`、`KeyframesInQueue()` | `lm.done → tracking.lm_done` 回饋 |
| `mpLocalMapper->IsInitializing()` | 再加一條回饋，或放進 Atlas 由 `Read` 取得 |
| `mpLocalMapper->RequestStop()`、`isStopped()`、`Release()`、`EmptyQueue()`、`SetNotStop()` | **刪除**。原本要停下 LocalMapping 才能改地圖，現在 `apply` 的寫鎖本身就排除了 `lm` |
| `mMutexMapUpdate` | `fw::Write<Atlas>` |
| `mbAbortBA` | `lba` 佇列深度 1（差異見下） |
| `mbStopGBA`、GBA 執行緒 | `global_ba` block |
| `mpTracker->UpdateFrameIMU()`（LocalMapping、LoopClosing 呼叫） | **改別人的私有狀態，不能照搬。** 開一條 `latest` 回饋到 Tracking，由 Tracking 自己套用，以時間戳記判斷是不是新值 |
| `mpTracker->mState`、`mCurrentFrame`、`mLastFrame`、`GetLastKeyFrame()`、`GetMatchesInliers()` | **讀別人的私有狀態。** 需要的值放進 `KeyFrame` 訊息或 Atlas |
| `Map::GetLastBigChangeIdx()` | `apply.version → tracking.map_version` |
| Tracking 寫 Atlas：`StereoInitialization`（`AddKeyFrame`、`AddMapPoint`）、`CreateNewKeyFrame`（`new MapPoint`） | 新點放進 `KeyFrame` 訊息，由 `lm` 寫入 |
| `LocalMapping::InitializeIMU` | 長計算，同樣三段式：另開 `imu_init` block，`apply` 多一個 `ON` 寫回，並回饋給 Tracking |

#### 要拆開的函式

`Optimizer::LocalBundleAdjustment`、`LocalInertialBA`、`GlobalBundleAdjustemnt` 目前是一個函式做完三件事：從地圖建問題、最佳化、寫回。**要拆成三段**，這是最花工的部分：

| 階段 | 放在 | 鎖 |
|---|---|---|
| 從 Atlas 建 g2o 問題需要的資料（複製值，不留指標） | `lm`、`loop` | 持有 |
| 建 g2o graph 並最佳化 | `lba`、`gba` | 無 |
| 依 id 寫回，略過已刪除的物件 | `apply` | 持有 |

#### 和原版行為不同的地方

- **BA 不會被中止。** 原版 `mbAbortBA` 能讓執行中的 g2o 提早結束；這裡佇列深度 1 只丟「還沒開始」的 window，執行中的會跑完。需要的話限制迭代次數。
- **新迴路不會打斷 GBA。** 原版會中止舊 GBA 重來，這裡排隊。
- **物件層級的 mutex 要留著。** `KeyFrame::mMutexPose`、`MapPoint::mMutexFeatures` 等不要拿掉：Tracking 在**讀鎖**內呼叫 `IncreaseVisible()`、`IncreaseFound()`，這些會寫入物件，多個讀取者可能同時進行。
- **讀鎖持有時間。** Tracking 整次呼叫都持有讀鎖。寫入者會排隊等它，新的讀取者又排在寫入者後面（`writer_pref`）。如果發現 tracking 被拖慢，在編輯器看資源的等待統計，把寫入者的鎖內工作再拆小。

#### 每個 TODO 對應的上游位置

| block | 上游函式 |
|---|---|
| `orb_extract` | `ORBextractor::operator()`（`src/ORBextractor.cc`） |
| `stereo_match` | `Frame::ComputeStereoMatches`（`src/Frame.cc`） |
| `ImuPreintegrate` | `Tracking::PreintegrateIMU`、`IMU::Preintegrated`（`src/ImuTypes.cc`） |
| `Tracking` | `Tracking::Track`、`TrackWithMotionModel`、`TrackReferenceKeyFrame`、`TrackLocalMap`、`Relocalization`、`NeedNewKeyFrame`（`src/Tracking.cc`） |
| `local_mapping` | `LocalMapping::ProcessNewKeyFrame`、`MapPointCulling`、`CreateNewMapPoints`、`SearchInNeighbors`、`KeyFrameCulling`（`src/LocalMapping.cc`） |
| `local_ba` | `Optimizer::LocalBundleAdjustment`、`LocalInertialBA`（`src/Optimizer.cc`） |
| `loop_detect` | `LoopClosing::NewDetectCommonRegions`（`src/LoopClosing.cc`） |
| `global_ba` | `Optimizer::GlobalBundleAdjustemnt`、`FullInertialBA`（`src/Optimizer.cc`） |
| `AtlasApply` | `LoopClosing::CorrectLoop`、`MergeLocal`、`RunGlobalBundleAdjustment` 的寫回部分 |
| `fw_save`、`fw_load` | `System::SaveAtlas`、`LoadAtlas`（`src/System.cc`） |

**建議順序：** `orb_extract` → `stereo_match` → `ImuPreintegrate`（用第 12 章的重播固定輸入，每步都能比對上游的中間結果）→ `Tracking` + `local_mapping`（先不做 BA 與迴路，只驗證能持續追蹤）→ `local_ba` + `AtlasApply` → `loop_detect` + `global_ba`。每一步都有可以跑的圖，這正是骨架的價值。

# 設計與分期計畫：使用者體驗、套件管理與文件永續架構

> 狀態：2026-12-03 定案（已完成人類視角與容器內 AI Agent 視角的雙向審查）。**實作進度（2026-12-05）**：Phase 0（commit 56894ab）、Phase 1（commit 6b286f0）已完成；Phase 2A 已完成——`*.subgraph.yaml` 解析與展平（`fw/include/fw/subgraph_file.hpp`、`fw/src/subgraph_file.cpp`、`fw/src/graph_file.cpp`）、同圖多實例 `<inst>__` 前綴、巢狀與循環偵測、`ports.inputs/outputs/resources`、子圖內 `groups` 與私有 `resources`、`SubgraphOrigin` 溯源與 SHA-256 涵蓋、`fw check --json` 的 `subgraphs` / `instance_path` / `targets_checked`、子圖診斷碼與 `fw explain`（`tests/test_subgraph.cpp`、`tests/check_fw_check_json.py`、`tests/check_fw_explain.py`）。Phase 2B 已完成——實例級 `hardware:`（經 `robot://<r>/hardware` 連線到達的內部 block 合併欄位對應）與 `sim:`（經 `ports.sim` 綁定世界資源，支援巢狀）、`ports.calls` / `ports.serves` 導出、母圖 `taps:` 指向實例輸出埠與內部輸出（`<inst>/<block>.<port>`）、診斷的 `cause` / `suggestion` 欄位與 `fw check --explain`、`fw manifest` 的 `subgraph_interfaces`（`tests/test_subgraph.cpp`、`tests/check_fw_check_json.py`、`tests/check_manifest.py`）。Phase 3 已完成——`fw Library` 的 `Sub-graphs`、`Trees` 與 **Installed Packages**（版本、ABI、遮蔽；其 `Types` 開型別卡，子圖／樹唯讀開啟並可 `Copy to Project`），`manifestStamp()` 監看整個 `AMENT_PREFIX_PATH`；畫布上的子圖實例為折疊節點（埠與型別取自子圖檔），多實例自動命名，Palette 列出專案與已安裝套件的子圖與樹（`pkg://`），`SubTree` 選擇器亦同；`*.subgraph.yaml` 以子圖模式在圖畫布開啟（一個框、`ports:` 為邊界的 `port://` 節點，Expose／連線／刪除／改名寫回 `ports:`，原文縮排與註解不變；不另跑 `fw check` 與 Run）；`Extract to Subgraph…`；型別 Wiki 卡（`fw docs show --json --expand` 轉為 Markdown 預覽，可由 Library、埠的右鍵選單與 `fw: Show Type Doc…` 開啟）；`fw: Export Package (.deb)`（`fw pack --verify`）（`fw/editor/src/subgraph_files.ts`、`subgraph_view.ts`、`subgraph_extract.ts`、`type_doc*.ts`、`package_export.ts`，單元測試與 `test/suite/editor.test.ts`，手動清單見 `fw/editor/test/manual/README.md`）。Phase 4 第 1 項已完成——`fw new` 產生專案 `README.md`（建置、檢查、模擬、實機安全前置、升級後重建、打包）與 `package.xml` 的註解指引（`fw/tools/templates/new/README.md.in`、`tests/check_fw_new.py`），`fw/docs/concepts/versioning.md`（中英文）。2026-12-05 起範例改為子專案（git submodule），見[範例計畫](2026-12-05-plan-examples.md)：Phase 4 第 3 項由該計畫取代，第 2 項以新範例為素材。**2026-12-07 補充**：子圖不可放 ROS 邊界 block（`ros:`，各實例會共用同一組 topic／service 名稱）與 `robot://` 連線，兩者都經由接腳交給母圖（`subgraph_parent_key`）；同一個致動器被兩個以上的 block 綁定時報錯（不論同框、跨框或由子圖放置）；子圖畫布原本仍顯示機器人節點、Real | Sim 與 `Add robot…`（§2.4 要求隱藏，屬遺漏），已移除，Palette 與 `Extract to Subgraph…` 也不再接受 ROS 邊界 block。
>
> **已定案的核心設計決策**：
> 1. **`.deb` 預設安裝於 `/opt/ros/<ROS_DISTRO>`（如 `/opt/ros/humble`）**，套件命名採 ROS 慣例 `ros-<distro>-<pkg-kebab>`；安裝目錄（唯讀）與執行期寫入目錄（可寫 `FW_RUNTIME_DIR`）明確分離，讓一般 ROS 使用者環境只要 `source /opt/ros/humble/setup.bash` 即可獨立 `ros2 launch <pkg> ...`，同時由 `fw` 與編輯器自動探索。
> 2. **跨套件引用採用 `pkg://<pkg>/<rel>.subgraph.yaml` / `pkg://<pkg>/<rel>.tree.yaml` 作為型別／資產識別碼，實例名稱由使用者自訂**：同一張圖（甚至同一個 `box`）可放入兩個以上相同的 Sub-Graph 實例（各自命名如 `left_ctrl`、`right_ctrl`），展平時以實例名稱前綴隔離；實作分為 Phase 2A（核心展平 MVP）與 Phase 2B（硬體、`sim:`、`calls/serves`、`tap`）降低風險。
> 3. **文件生成統一採用 Doxygen XML + `tinyxml2` 與 `fw` 巨集／Manifest 融合**：Doxygen 負責 C++ 結構與註解擷取，編譯期註冊／`fw_manifest.json` 作為語意真相；生成器採無循環依賴的兩階段建置（獨立 `fw_docgen` 先產出 `builtin_types.inc` 再編譯 `fw` CLI）。
> 4. **CLI 可發現性、穩定診斷契約與任務導向入口**：補齊標準 `--help`／子命令 help／shell completion、`fw packages`（顯示 overlay 優先序與遮蔽）、版本化 `fw check --json` + `fw explain`、`fw new` 產出專案 `README.md`，以及任務導向 recipes。
> 5. **永續性（SSOT）**：所有內建型別、自訂型別、套件資產與文件皆從原始碼／標頭於建置期自動推導與產生，不仰賴人工或 AI 手動維護對照表。

---

## 0. 整體架構與五大支柱連動

```mermaid
flowchart TD
    subgraph SSOT["單一真相來源 (SSOT)"]
        H["C++ Headers<br/>(include/fw/**, types/, params/)"]
        B["Block Sources<br/>(algorithms/, drivers/, devices/)"]
        G["Graphs, SubGraphs &amp; Trees<br/>(*.graph.yaml, *.subgraph.yaml, *.tree.yaml)"]
    end

    subgraph Stage1["Stage 1: 獨立文件引擎 (無循環依賴)"]
        DOX["Doxygen XML + fw_docgen (tinyxml2)<br/>-&gt; builtin_types.inc &amp; docs_index.json"]
    end

    subgraph Build["Stage 2: 建置期自動產出 (CMake / fw_add_blocks)"]
        WIKI["ROS Message Wiki (MD / HTML)<br/>+ Manifest 語意融合"]
        MAN["fw manifest v2<br/>(blocks, bt, types+headers, subgraphs, trees, docs)"]
        LIB["lib&lt;pkg&gt;_fw_types.so (SHARED)<br/>lib&lt;pkg&gt;_fw_blocks.so (MODULE)"]
        HDR["include/&lt;pkg&gt;/types/ &amp; params/<br/>+ &lt;pkg&gt;Config.cmake + launch/ + config defaults"]
    end

    subgraph Pack["套件分發 (fw pack)"]
        DEB["ros-humble-&lt;pkg&gt;_ver_arch.deb<br/>(RO install -&gt; /opt/ros/humble)"]
    end

    subgraph Consume["消費端 (CLI / Runtime / ROS 2 / Editor / AI)"]
        IDX["PackageIndex + fw packages<br/>(AMENT_PREFIX_PATH overlay 優先序)"]
        RW["FW_RUNTIME_DIR (RW)<br/>(config overlay, out://, state://, data://)"]
        EXP["SubGraph Flattening Pass<br/>(GraphSpec -&gt; validate -&gt; fw_container)"]
        LAUNCH["ros2 launch &lt;pkg&gt; &lt;graph&gt;.launch.py"]
        ED["VS Code fw Editor<br/>(Palette, fw Library, Hover Wiki, SubGraph Tab)"]
        AI["AI Agent &amp; User CLI<br/>(--help, fw docs, fw packages, fw check --json, fw explain)"]
    end

    H --> DOX
    DOX --> WIKI
    H --> LIB
    H --> HDR
    B --> LIB
    B --> MAN
    G --> MAN
    G --> HDR
    WIKI --> MAN

    WIKI --> DEB
    MAN --> DEB
    LIB --> DEB
    HDR --> DEB
    G --> DEB

    DEB --> IDX
    DEB --> LAUNCH
    RW --> LAUNCH
    IDX --> EXP
    IDX --> ED
    IDX --> AI
    WIKI --> ED
    WIKI --> AI
```

---

## 1. 永續性架構契約（對應需求 4）

為確保後續在框架新增基礎功能（例如新增官方訊息、新 block 種類、新埠選項、新檢查規則）時皆能**自動支援**，不依賴人工或 AI 額外補丁，建立以下五條架構契約：

1. **消除硬編碼官方型別表（無循環依賴的兩階段 SSOT 生成）**
   - 現況痛點：`fw/tools/fw/scaffold.cpp` 中的 `fw_messages()` 為手動維護清單；若直接用正在建置的 `fw` CLI 生成 `builtin_types.inc` 則會產生首次建置循環依賴。
   - 改進方式：將文件與型別提取核心獨立為 `fw_doc_engine`（僅連結 `tinyxml2`、只有標頭的 nlohmann/json 與標準庫）及輕量建置工具 `fw_docgen`。在 `fw/CMakeLists.txt` 中先建置 `fw_docgen`，以 `CMAKE_CONFIGURE_DEPENDS` 監看 `include/fw/ros/msgs/*.hpp`、`include/fw/bt_msgs.hpp`、`include/fw/file.hpp` 等公開標頭，執行 Doxygen + `fw_docgen --builtin` 自動產生 `fw_generated/builtin_types.inc` 與 `share/fw/docs/`，再編譯連結 `fw_doc_engine` 的 `fw` CLI。
2. **Sub-Graph 於解析期展平（Zero-Duplication Semantics）**
   - Sub-Graph 在進入 `fw/src/validate.cpp` 與 `Container` 之前即展平為標準 `GraphSpec`。
   - 未來新增任何 block 種類、埠選項（`QUEUE`、`WATCHDOG`、`FW_HARDWARE` 單位、`sim:` 感測器、`tap`）或檢查規則時，Sub-Graph **無需重複實作驗證或排程即可自動繼承**。
3. **單一巨集驅動的 Manifest v2 與自動安裝**
   - 擴充 `fw/cmake/FwBlocks.cmake` 的 `fw_add_blocks()`，自動收集並安裝：公開標頭檔、可連結型別庫、子圖（`*.subgraph.yaml`）、行為樹（`*.tree.yaml`）、根圖與 launch 檔、預設 config 及 Doxygen 生成文件，並一併登錄於 `fw_manifest.json`（v2，向下相容 v1）。
   - 使用者在固定資料夾放入新檔案後，完全無需修改 `CMakeLists.txt` 或編輯器程式碼。
4. **AI 與編輯器皆查詢執行期穩定介面**
   - 透過標準化的 `--help`、`fw docs list/show --json`、`fw packages --json`、`fw manifest` 與版本化 `fw check --json`，AI Agent 與編輯器皆即時查詢當前環境（含官方新訊息與所有已安裝 `.deb` 套件），不仰賴靜態記憶或人工解析錯誤字串。
5. **防漂移契約測試（Oracle Tests）**
   - 比照既有 `fw_spec_complete`、`fw_spec_build`、`check_rules.py`，新增「官方型別文件完整性測試」、「Doxygen XML 邊界能力 fixture 測試」、「Sub-Graph 展平等價性測試」與「套件全生命週期測試」，任何漂移皆在 CI 直接攔截。

---

## 2. 支柱一：Sub-Graph 作為可重用 Block（對應需求 1）

### 2.1 檔案格式與單行程約束（`*.subgraph.yaml`）

- **檔名與位置**：
  - 本專案：`graphs/subgraphs/<name>.subgraph.yaml`（或 `graphs/` 底下任意 `*.subgraph.yaml`）。
  - 已安裝套件：`/opt/ros/<distro>/share/<pkg>/subgraphs/**/*.subgraph.yaml`。
- **嚴格單行程與無機器人約束**：
  - **禁止**的頂層鍵：`boxes`（禁止多行程）、`robots`（子圖不包含機器人 block）、`sim`（模擬世界設定歸母圖）、`mode`、`cores`、`use_sim_time`、`taps`。
  - **允許**的頂層鍵：
    - `version: 1`
    - `description`（選填，顯示於 Palette 與自動生成文件）
    - `blocks`（同單一 box 內的 block 宣告：`algorithm`、`driver`、`device`、`ros`、`tree`，亦支援巢狀 `subgraph` 並比照 `fw/src/tree_file.cpp` 進行循環引用偵測）
    - `resources`（子圖私有共享資源，實例化時自動加上實例前綴避免衝突）
    - `groups`（子圖內部的控制迴圈 group，展平後於母圖同一個 box 內執行）
    - `edges`（子圖內部 block／資源／URI 連線）
    - `ports`（對母圖暴露的邊界接腳定義）

### 2.2 邊界接腳、硬體進出與多實例設計

比照目前 `group` 的折疊接腳設計（`fw/editor/webview/group_view.ts`），但因 Sub-Graph 是可跨專案分發的獨立檔案，其對外接腳直接寫在 `.subgraph.yaml` 的 `ports:` 區段，且**型別與觸發模式完全從內部 block descriptor 自動推導**（不重複宣告型別）：

```yaml
# graphs/subgraphs/drive_loop.subgraph.yaml
version: 1
description: "Differential drive control loop (single-process subgraph)"
blocks:
  wheels: { device: WheelBus }
  speed:  { algorithm: SpeedPid }
  motors: { algorithm: WheelMotors }
groups:
  drive_loop: { period: 10ms, blocks: [wheels, speed, motors] }
edges:
  - wheels.speeds -> speed.speeds
  - speed.cmd     -> motors.cmd
  - motors.out    -> wheels.cmd
ports:
  inputs:
    target:    { to: speed.target }                    # 一般資料輸入 (Phase 2A)
    estop:     { to: motors.estop }                    # 緊急停止輸入 (Phase 2A)
    drive_cfg: { to: [wheels.params, speed.params] }   # 參數檔輸入，支援 1 對多扇出 (Phase 2A)
    hw:        { to: [speed.hw, motors.hw] }           # FW_HARDWARE 輸入，自動識別供母圖接 robot://<r>/hardware (Phase 2B)
  outputs:
    speeds:    { from: wheels.speeds }                 # 一般資料輸出 (Phase 2A)
  resources:                                           # 選填：接收母圖 box 內的共享資源 (Phase 2A)
    # grid:    { to: [match.grid, paint.grid] }
  calls: {}                                            # 選填：將內部 CALLS 埠導出 (Phase 2B)
  serves: {}                                           # 選填：將內部 SERVES 埠導出 (Phase 2B)
  sim:                                                 # 選填：內含 device/driver 時將模擬綁定埠導出給母圖 (Phase 2B)
    wheel_speeds: { bind: wheels.speeds }
    wheel_cmd:    { bind: wheels.cmd }
```

**實例名稱 vs. 子圖識別碼（支援同圖多實例）**：
在母圖 `boxes.<box>.blocks` 中，**鍵名（key）是使用者自訂的實例名稱**（在整張圖中唯一），而 `subgraph:` 的值（本地相對路徑或 `pkg://<pkg>/<rel>.subgraph.yaml`）則是**子圖定義的唯一識別碼（型別／UUID 角色）**。同一張圖、甚至同一個 `box` 內可同時放入多個相同子圖實例，各自擁有獨立命名、硬體欄位對應、模擬綁定、參數檔與連線：

```yaml
boxes:
  drive:
    workers: 2
    blocks:
      estop: { ros: estop_in, topics: { stop: /nav/estop } }
      left_ctrl:
        subgraph: pkg://ekf_nav/drive_loop.subgraph.yaml
        hardware: { max_speed: left_max_wheel }
        sim: { wheel_speeds: left_joints, wheel_cmd: left_wheels }
      right_ctrl:
        subgraph: pkg://ekf_nav/drive_loop.subgraph.yaml
        hardware: { max_speed: right_max_wheel }
        sim: { wheel_speeds: right_joints, wheel_cmd: right_wheels }
edges:
  - config://drive_left.yaml  -> left_ctrl.drive_cfg
  - config://drive_right.yaml -> right_ctrl.drive_cfg
  - robot://rover/hardware    -> [left_ctrl.hw, right_ctrl.hw]
  - mission.left_cmd          -> left_ctrl.target
  - mission.right_cmd         -> right_ctrl.target
  - estop.stop                -> [left_ctrl.estop, right_ctrl.estop]
  - left_ctrl.speeds          -> telemetry.left_speeds
  - right_ctrl.speeds         -> telemetry.right_speeds
```

**兩種硬體接線情境同時涵蓋**：
1. **純演算法子圖**（`device`/`driver` 位於母圖）：硬體感測器線由 `inputs:` 接進子圖、致動器命令線由 `outputs:` 接出子圖，硬體幾何／上限參數由 `robot://<r>/hardware -> <inst>.hw` 接進來。
2. **內含 `device`/`driver` 的控制子圖**：透過 `ports.inputs` 的 `FW_HARDWARE` 埠接收母圖 `robot://<r>/hardware`，並透過 `ports.sim` 將內部硬體埠導出給母圖的 `sim:` 綁定，不須在子圖放入機器人 block 即可完整支援 `real` 與 `sim` 雙 target。

### 2.3 核心實作（分兩階段交付以控管複雜度）

- **新增檔案**：`fw/include/fw/subgraph_file.hpp`、`fw/src/subgraph_file.cpp`。
- **Phase 2A（核心抽象 MVP）**：
  1. 解析 `.subgraph.yaml`：嚴格禁止 `boxes:`、`robots:`、`sim:`、`mode:`、`cores:`、`use_sim_time:`、`taps:`；支援本地相對路徑與 `pkg://<pkg>/<rel>.subgraph.yaml` 解析；支援巢狀 `subgraph` 與循環引用偵測。
  2. 支援 `ports.inputs`（含一般資料與 `config://` 參數 1 對多扇出）、`ports.outputs`、`ports.resources`（母框共享資源注入）、子圖內部 `groups` 與私有 `resources`。
  3. 於 `fw/src/graph_file.cpp` 執行展平：內部 block `b`、group `g`、私有 resource `r` 皆以 `<inst>__` 前綴併入母 block 所在的同一個 `box`（符合 `ros_segment` `[A-Za-z][A-Za-z0-9_]*` 規則，享有零複製傳遞）；若與母圖既有名稱撞名則報明確錯誤。
  4. 建立 `SubgraphOrigin` 溯源映射（展平名稱 → `{ instance_path, subgraph_file, inner_name }`），納入 `fw check --json` 診斷契約；`GraphFile::sha256` 涵蓋所有遞迴引用的 `.subgraph.yaml`。
- **Phase 2B（硬體、`sim:`、呼叫與 Tap 擴充）**：
  1. `FW_HARDWARE` 邊界自動識別與實例級 `hardware:` 欄位重對應合併。
  2. `ports.sim` 轉發至內部 `device`/`driver` 的模擬資源綁定，支援 `real` / `sim` 雙 target 檢查與執行。
  3. `ports.calls` 與 `ports.serves` 跨邊界導出。
  4. 母圖 `taps:` 支援 `<inst>.<exposed_output>` 與 `<inst>/<inner_block>.<port>`。

### 2.4 編輯器 UX（比照現有 `group` 體驗）

- **母圖畫布**（`fw/editor/src/graph_model.ts`、`fw/editor/webview/group_view.ts`）：
  - Sub-Graph 在 `box` 內顯示為單一折疊節點（`kind: "subgraph"`，專屬色條與來源套件標籤），列出所有對外接腳。
  - 從 Palette 拖曳同一個 Sub-Graph 多次時，自動透過 `freshName()` 產生唯一實例名稱（如 `drive_loop`、`drive_loop_2`），並可隨時重新命名。
  - `FW_HARDWARE` 接腳呈現硬體欄位填值狀態並可與母圖 Robot 節點拉線；執行期間於折疊節點彙總內部 block 健康狀態與統計。
- **子圖編輯與檢視分頁**（`fw/editor/src/graph_editor.ts`、`fw/editor/package.json`）：
  - 註冊 `*.subgraph.yaml` 使用 `fw.graph` Custom Editor（Subgraph 模式）：隱藏 `New box` 與 `Add robot`，四周顯示「對外邊界軌道（Boundary Pin Rail）」，比照 `group` 分頁的 Pin 勾選，點擊內部埠的 **Expose** 即寫入／移除 `.subgraph.yaml` 的 `ports:`。
  - 來自二進位安裝套件（`/opt/ros/<distro>/share/<pkg>/...`）的子圖雙擊開啟為**唯讀檢視分頁**（附「複製到本專案修改」操作）。
- **「Extract to Subgraph...」重構指令**：
  - 比照右鍵選單「New group...」，選取同一個 `box` 內的多個 block 後執行 **Extract to Subgraph...**，自動偵測跨邊界的所有連線（資料、`config://`、`robot://.../hardware`、資源），寫出新的 `graphs/subgraphs/<name>.subgraph.yaml` 並替換為單一 `subgraph:` 節點。

---

## 3. 支柱二：統一 Doxygen 驅動的文件自動生成與匯出（對應需求 3）

### 3.1 職責切分與無循環建置架構

> [!IMPORTANT]
> **語意真相邊界**：Doxygen 不是完整 C++ 編譯器。本設計明確切分職責：
> - **Doxygen XML 負責**：C++ 型別結構（`struct` / `enum` / `using` / 巢狀定義 / 成員型別與預設值）與所有註解（檔案註解、`///`、`/** */`、`///<`、`//`）。
> - **編譯期註冊與 `fw_manifest.json` 負責語意真相**：`TypeId`、ROS Wire `.msg`、Stamped 規則、`VIEW`、`FW_COW_TYPE` / `FW_TILE_TYPE`、`FW_PARAMS`（`DEFAULT`/`RANGE`/`UNIT`/`DESC`/`GROUP`/`PERSIST`/`APPLY`）、`FW_HARDWARE`（`UNIT`/`DESC`）、可用性與 `Used By` 反向索引。

**兩階段無循環建置（Bootstrap-Safe）**：
1. **`fw_doc_engine`（靜態庫）+ `fw_docgen`（獨立建置工具）**：僅依賴 `fw` 既有連結的 `tinyxml2`、只有標頭的 nlohmann/json（讀 JSON，2026-12-29 起；見 [roadmap](2026-12-20-plan-roadmap.md)「0.3.1 與 0.4.0」）與 C++ 標準庫，不依賴 `fw_graph` 或 `fw` CLI。
2. **Stage 1**：建置 `fw` 時先編譯 `fw_docgen`，對 `include/fw/**` 執行 Doxygen（產出 XML）+ `fw_docgen --builtin`，產生：
   - `fw_generated/builtin_types.inc`（供 `fw` CLI 編譯使用，徹底移除 `scaffold.cpp` 的硬編碼 `fw_messages()`）。
   - `share/fw/docs/docs_index.json` 與官方型別 Wiki（Markdown / HTML）。
3. **Stage 2**：編譯 `fw` CLI（連結 `fw_doc_engine` 以提供 `fw docs generate / list / show`），無任何首次建置循環依賴。

### 3.2 Phase 0 前置閘門：Doxygen XML 能力 Fixture 驗證

在正式撰寫完整生成器前，先建立一組涵蓋實務邊界條件的 C++ header fixture 測試，確認 Doxygen XML（`GENERATE_XML=YES`, `EXTRACT_ALL=YES`, `ENABLE_PREPROCESSING=YES`, `MACRO_EXPANSION=NO`）的實際輸出與 `fw` 融合規則：
- `FW_ROS_MESSAGE` / `FW_ROS_STAMPED_MESSAGE`（含 `geometry.hpp` 多變數同列宣告 `double x = 0, y = 0, z = 0;`）
- `using` 型別別名（如 `Covariance6 = std::array<double, 36>`）
- 巢狀 struct（如 `Path::StampedPose`、Service `Request`/`Response`）
- `FW_PARAMS` / `FW_HARDWARE` / `FW_ENUM` / `FW_DETAIL_BT_MSG`
- `#ifdef` / `#if` 條件編譯區塊（以編譯後 manifest 裁決該型別是否實際啟用）
- 混合註解風格（檔案頭 `//`、`///`、`/** */`、行尾 `// m` 與 `///<`）

### 3.3 ROS Message Wiki 風格輸出與 CLI / AI / 編輯器整合

由統一的 `docs_index.json`（Schema v1）產出：
- **Markdown Wiki（`share/<pkg>/docs/types/<Name>.md` + `index.md`）**：
  - **標頭資訊表**：Type ID、所屬套件、種類、C++ 名稱、`#include` 標頭路徑、CMake 連結目標、ROS Wire `.msg`、Stamped 規則（標明時間戳位於 envelope）、是否可跨行程。
  - **精簡定義（Compact Definition）**：類 `.msg` 風格，巢狀型別附超連結與註解。
  - **展開定義（Expanded Definition）**：遞迴展開巢狀型別（比照 `ros2 interface show`），讓使用者與 AI 一眼看清完整欄位階層。
  - **欄位明細表**：欄位名、C++ 型別、預設值、範圍（`RANGE`）、單位（`UNIT`）、群組／持久化設定、說明。
  - **最小 C++ 使用片段與 Used By 反向索引**（哪些 blocks / subgraphs / trees 使用此型別）。
- **靜態 HTML Wiki（`share/<pkg>/docs/html/`）**：離線可瀏覽、支援即時搜尋與巢狀型別跳轉。
- **CLI 指令**（擴充 `fw/tools/fw/docs.cpp`，保留既有 `fw docs --path`）：
  - `fw docs generate [--root <project>] [--out <dir>] [--format md|html|json|all]`
  - `fw docs list [--types] [--blocks] [--subgraphs] [--trees] [--package <pkg>] [--json]`
  - `fw docs show <id-or-name> [--expand] [--json]`
  - 查詢優先序（比照 `AMENT_PREFIX_PATH` overlay 規則）：本專案（含未建置標頭）→ workspace `install/` → `/opt/fw` → `/opt/ros/<distro>`（各套件 `share/<pkg>/docs/docs_index.json`）→ `fw` 官方內建文件。
- **系統依賴**：將 `doxygen` 納入 `fw/docker/Dockerfile.base` 與 `fw/docker/package.sh` 的 `Depends:`。
- **編輯器整合**：於 Graph / Tree / Spec Editor 與 `fw Library` 點擊或懸停於型別時，呼叫 `fw docs show <id> --json` 呈現 Wiki 卡片。

---

## 4. 支柱三：專案 `.deb` 封裝、執行期目錄分離與二進位探索（對應需求 2）

### 4.1 安裝路徑配置（唯讀 `/opt/ros/<ROS_DISTRO>`）vs. 執行期目錄（可寫 `FW_RUNTIME_DIR`）

專案匯出的 `.deb` 預設命名為 **`ros-<distro>-<pkg-kebab>_<version>_<arch>.deb`**，安裝前綴預設為 **`/opt/ros/<ROS_DISTRO>`**（支援 `--prefix` 覆寫），讓一般 ROS 環境 `source /opt/ros/humble/setup.bash` 後即可直接以 `ros2 launch <pkg> <graph>.launch.py` 獨立啟動，且能被 `fw` 與編輯器自動探索。

| 匯出內容 | 安裝路徑（唯讀，位於 `/opt/ros/<distro>` 下） | 用途與消費者 |
|---|---|---|
| Type / Param / Hardware 標頭 | `include/<pkg>/types/*.hpp`、`include/<pkg>/params/*.hpp` | 下游 C++ `#include "<pkg>/types/..."`、`fw scaffold` |
| 型別實作連結庫（若有 `types/*.cpp`、`params/*.cpp`） | `lib/lib<pkg>_fw_types.so` | 下游 `find_package(<pkg>)` 連結 `<pkg>::types` |
| Block / Driver / Device / 自訂 BT 節點庫 | `lib/<pkg>/lib<pkg>_fw_blocks.so` | `fw_container` / `fw check` 透過 `dlopen` 載入 |
| ROS `.msg` / `.srv` 介面（若有） | 標準 rosidl/ament 路徑 | ROS 2、`fw types` |
| Sub-Graph 檔 | `share/<pkg>/subgraphs/**/*.subgraph.yaml` | `fw check`、`fw launch`、編輯器 Palette |
| Behavior Tree 檔 | `share/<pkg>/trees/**/*.tree.yaml` | `fw check`、`fw launch`、編輯器 Palette 與 `SubTree` |
| 根圖與 ROS 2 Launch 檔 | `share/<pkg>/graphs/*.graph.yaml`、`share/<pkg>/launch/*.launch.py` | `ros2 launch <pkg> <graph>.launch.py` 獨立啟動 |
| 預設設定檔（唯讀模板） | `share/<pkg>/config/**` | 獨立啟動時的唯讀預設 `config://` 來源 |
| 生成文件（Wiki MD / HTML / JSON） | `share/<pkg>/docs/`（含 `docs_index.json`、`types/*.md`、`html/`） | `fw docs show/list`、AI Agent、編輯器預覽 |
| Manifest v2 與 Ament 索引 | `share/<pkg>/fw_manifest.json`、`share/ament_index/resource_index/fw_blocks/<pkg>` | `PackageIndex`、`fw packages`、編輯器 |
| CMake Package Config | `share/<pkg>/cmake/<pkg>Config.cmake` 等 | 下游 `find_package(<pkg> REQUIRED)` |

**唯讀安裝目錄與可寫執行期目錄分離規則（關鍵補強）**：
`/opt/ros/<distro>` 為 root 擁有且唯讀，獨立執行已安裝套件時**不可假設套件目錄可寫**。因此明確定義雙層路徑模型：
1. **開發工作區模式**（graph 位於可寫專案根目錄下，含 `package.xml`）：維持現行行為，`config://`、`out://`、`state://`、`data://`、`.fw/` 均在專案根目錄下。
2. **已安裝套件獨立執行模式**（graph 位於唯讀 prefix 如 `/opt/ros/<distro>/share/<pkg>/graphs/`）：
   - **可寫執行期根目錄 `FW_RUNTIME_DIR`**：預設為 `${XDG_DATA_HOME:-$HOME/.local/share}/fw/<pkg>`，可由環境變數 `FW_RUNTIME_DIR`、CLI `--runtime-dir <dir>` 或 `ros2 launch <pkg> <graph>.launch.py runtime_dir:=<dir>` 覆寫（啟動時自動建立並檢查寫入權限，無權限則明確報錯並提示設定 `runtime_dir`）。
   - **`config://` 讀取與覆寫（Copy-on-Write Overlay）**：優先讀取 `<runtime_dir>/config/<rel>`，不存在時自動 fallback 至唯讀的 `<pkg_share>/config/<rel>`；執行 `fw params commit` 寫回參數時，自動寫入 `<runtime_dir>/config/<rel>`，絕不嘗試寫入 `/opt/ros/<distro>`。
   - **`out://`（錄製與 run session）、`state://`、`data://`、`bags://`、`.fw/pending`**：一律指向 `<runtime_dir>/{out,state,data,bags,.fw}`（若套件提供唯讀預設 `data/`，同樣採 overlay 讀取＋copy-on-write 寫入）。

### 4.2 升級 `fw_add_blocks()`（`fw/cmake/FwBlocks.cmake`）

1. **分離可連結型別庫與外掛庫**：
   - `types/*.cpp`、`params/*.cpp` 編譯為 `SHARED` 庫 `lib<pkg>_fw_types.so`（若純標頭則為 `INTERFACE` target），透過 `ament_export_targets` 匯出 `<pkg>::types`；`lib<pkg>_fw_blocks.so` 連結之。
   - 建置期於 `${CMAKE_CURRENT_BINARY_DIR}/fw_include/<pkg>/{types,params}` 提供相容 include 路徑，同時支援本專案既有 `#include "types/..."` 與跨套件 `#include "<pkg>/types/..."`，安裝後統一位於 `include/<pkg>/{types,params}`。
2. **自動收集並安裝資產與 Launch 檔**：
   - 自動安裝 `types/*.h*`、`params/*.h*`、`graphs/**/*.subgraph.yaml`、`graphs/**/*.tree.yaml`、`config/**`（預設唯讀模板）。
   - 針對 `graphs/*.graph.yaml`（可透過選項開關，預設啟用）安裝至 `share/<pkg>/graphs/` 並於建置期產生對應的 `share/<pkg>/launch/<name>.launch.py`（支援 `runtime_dir` launch argument）。
3. **自動生成文件與 Manifest v2**：
   - `POST_BUILD` 執行 `fw docs generate` 並安裝至 `share/<pkg>/docs/`。
   - `fw_manifest.json` 升級為 `fw_manifest: 2`（向下相容 v1），新增 `version`、`cmake`（`package`, `types_target`）、完整 `types`（含未使用於 block 的型別與 `public_header`）、`subgraphs`、`trees`、`graphs`、`docs`。

### 4.3 新增 `fw pack` 指令（可重現 `.deb` 封裝與完整依賴映射）

```bash
fw pack [--root <project>] [-o <out-dir>] [--prefix /opt/ros/$ROS_DISTRO] [--version <ver>] [--no-build] [--allow-todo] [--verify]
```

**流程與品質把關**：
1. **Metadata 驗證**：讀取 `package.xml`（`name`、`version`、`description`、`maintainer`、`license`、`<depend>` / `<exec_depend>` / `<build_export_depend>`）；若 `maintainer` 或 `license` 仍為 `TODO` 預設值則報錯提醒填寫（本機測試可加 `--allow-todo`）。
2. **前置驗證**：檢查所有 `*.subgraph.yaml`、`*.tree.yaml`、`*.graph.yaml` 與 `fw manifest` 無誤。
3. **乾淨獨立建置與可重現封裝**：以 Release 模式建置並 `DESTDIR=<stage> cmake --install --prefix /opt/ros/<distro>`（不含 `.fw/`、暫存檔或開發機絕對路徑）；支援 `SOURCE_DATE_EPOCH` 與固定檔案權限／擁有者（`--root-owner-group`），確保相同原始碼與依賴產出可重現（reproducible）的 `.deb`；保留可選 GPG 簽章／APT repo 整合掛鉤。
4. **完整 Debian `Depends:` 推導（不只靠 `ldd`）**：
   - **框架 ABI 鎖定**：`fw-humble (= <FW_VERSION>)`（或對應相同 `kAbiTag` 範圍，明確避免 ABI 不合）。
   - **系統共享庫**：對所有 `.so` 執行 `dpkg-shlibdeps`。
   - **ROS 與其他 `fw` 套件依賴**：結合兩條路徑交叉驗證：
     1. `package.xml` 的 `<depend>` / `<exec_depend>` / `<build_export_depend>`，優先透過 `rosdep resolve` 映射到 Debian 套件名（例如 `sensor_msgs` → `ros-humble-sensor-msgs`，其他 `fw` 套件 → `ros-humble-<dep-kebab>`）。
     2. 對所有 `.so` 執行 `ldd` 檢查 `/opt/ros/<distro>` 與 `/opt/fw` 的實際連結檔，透過 `dpkg -S` 反查擁有套件補齊遺漏的執行期依賴；若發現未列於 `package.xml` 的隱性依賴則輸出警示。
   - **CPU 架構與生命週期腳本**：以 `dpkg --print-architecture` 標記 `Architecture:`（`amd64` / `arm64`），確保 `upgrade` / `downgrade` / `remove` 不殘留任何檔案於 `/opt/ros/<distro>`。
5. **產出與驗證**：建立 `<out-dir>/ros-<distro>-<pkg-kebab>_<version>_<arch>.deb`；`--verify` 檢查控制檔、依賴與 manifest 完整性。
6. **編輯器整合**：VS Code 指令面板與 `fw Library` 專案右鍵加入 **`fw: Export Package (.deb)`**。

### 4.4 Overlay 優先序可觀測性與編輯器全量探索

**明確的 `PackageIndex` Overlay 優先序（`AMENT_PREFIX_PATH` 由前至後，先找到者勝出）**：
- 一般順序：`workspace/install`（開發中專案，最高優先）→ `/opt/fw`（框架本體）→ `/opt/ros/<distro>`（已安裝套件）。
- **新增 `fw packages [--json]`**（及 `fw manifest --all --json`）：
  - 列出所有掃描過的 `AMENT_PREFIX_PATH` 順序與每個發現的 `fw` 套件：啟用來源 prefix、**被遮蔽（shadowed）的同套件路徑與版本**、套件版本、ABI 相容狀態（`ok` / `mismatch` / `v1-legacy`）、以及匯出的 blocks / subgraphs / trees / types / docs 數量。
  - 若發生同套件不同版本遮蔽或 ABI 不符，直接清楚指出哪個 prefix 生效、為何被略過，避免使用者或 AI 陷入「明明裝了卻載入舊版」的黑盒。

**編輯器與跨套件消費補強**：

| 模組 | 現況限制 | 改進方式 |
|---|---|---|
| `fw/src/package_index.cpp` | 只索引 `libraries`、`blocks`、`plugins`，不記錄被遮蔽套件 | 索引 `subgraphs`、`trees`、`docs`、`public_headers`、`cmake`、`version`、`abi`，並保留 shadowed 來源紀錄供 `fw packages` 顯示 |
| `fw/src/tree_file.cpp`、`fw/src/graph_file.cpp` | `tree:`、`SubTree` 只接受本專案 `graphs/` 相對路徑 | 支援 `pkg://<pkg>/<rel>.tree.yaml` 與 `pkg://<pkg>/<rel>.subgraph.yaml`，經 `PackageIndex` 解析 |
| `fw/tools/fw/types.cpp` | 僅對 `p.package == own` 填入 `header` | 對所有已安裝套件填入 `public_header`（如 `ekf_nav/types/motors.hpp`）與 `cmake_package` |
| `fw/tools/fw/scaffold.cpp`、`scaffold_build.cpp` | 僅會為 ROS 套件補上 `find_package` | 使用已安裝 `fw` 套件型別時，自動插入 `#include <pkg/types/...>`、`find_package(<pkg> REQUIRED)`、連結 `<pkg>::types`、並寫入 `<depend><pkg></depend>` |
| `fw/editor/src/manifest.ts` | `manifestStamp()` 只輪詢 `<workspace>/install/` | 監看整個 `AMENT_PREFIX_PATH`（包含 `/opt/ros/<distro>` 與 `/opt/fw`），`apt-get install` / `remove` 後自動刷新編輯器 |
| `fw/editor/src/graph_editor.ts`、`tree_files.ts`、`tree_editor.ts` | Palette 與 `SubTree` 選擇器只列出本專案檔案 | 合併「本專案」與「已安裝套件」的 Blocks、Sub-Graphs、Trees、BT 節點；拖入畫布自動寫入 `pkg://<pkg>/...` 並自動命名實例 |
| `fw/editor/src/library_model.ts`、`library_view.ts` | `fw Library` 側邊欄只顯示 `ownPackage` 的 4 群組 | 本專案新增 `Subgraphs` 與 `Trees` 群組；新增 **Installed Packages** 區段（附版本與來源 tooltip；點擊型別開 Wiki 文件、點擊子圖／樹開唯讀畫布預覽） |

---

## 5. 支柱四：CLI 可發現性、穩定診斷契約與任務導向入口（AI Agent 與新手 UX 補強）

本支柱直接回應「在容器內沒有框架源碼時，新手與 AI Agent 真正會卡住的摩擦點」：

### 5.1 標準化 CLI 介面、環境健檢（`fw doctor`）與 Shell Completion

- **標準 `--help` / `-h`**：修正 `fw/tools/fw/main.cpp`，讓 `fw --help`、`fw -h`、`fw help <cmd>` 與所有子命令（`fw docs --help`、`fw pack --help`、`fw packages --help`、`fw check --help`、`fw doctor --help` 等）皆輸出結構化說明並**正常回傳 exit code `0`**（不再回傳 unknown command 與 exit 2）。
- **一鍵環境健檢 `fw doctor [--json]`**：檢查 ROS 2 distro、`/opt/fw` 與 `AMENT_PREFIX_PATH` 順序、`fw` 版本與已安裝套件 ABI 一致性（是否出現遮蔽或 ABI mismatch）、`doxygen`／建置工具鏈、以及 `FW_RUNTIME_DIR` 寫入權限；讓陌生團隊與 AI Agent 在遇到問題前 1 秒確認環境無誤。
- **Shell Completion**：新增 `fw completion bash|zsh`，支援子命令、選項、已安裝套件名與型別 ID 補全，並於 `/opt/fw/setup.bash` 自動載入。

### 5.2 版本化機器可讀診斷契約（`fw check --json`）與 `fw explain`

- **穩定診斷 Schema（`fw_check` JSON 契約）**：
  - 明確版本化並在每個 diagnostic 中提供穩定欄位：
    - `code`（穩定錯誤碼，如 `E_TYPE_MISMATCH`、`E_SUBGRAPH_CYCLE`、`E_HW_UNIT_MISMATCH`、`E_ABI_MISMATCH`）
    - `severity`、`file`、`line`、`column`
    - `instance_path`（Sub-Graph 實例展開路徑，如 `["left_ctrl", "speed"]`）與 `subgraph_file`
    - `blocks` / `ports` / `edges` / `boxes` / `resources`
    - `cause`（結構化原因摘要）與 `suggestion`（可執行的修正範例，如建議加入 `hardware:` 映射或對應的 `fw scaffold` 指令）
  - 頂層明確回傳 `targets_checked`（例如 `["real"]` 或 `["real", "sim"]`）與 `packages_used`（含版本與 prefix），讓編輯器、CI 與 AI Agent 不必解析人類文字。
- **`fw explain` 診斷說明指令**：
  - `fw explain <error-code>`：輸出該錯誤碼的成因、常見情境與最小修正範例（支援 `--json`）。
  - `fw check --explain <graph>`：對檢查結果逐條補充「為何這條線型別不合」、「為何該 block 不會被觸發執行」、「本次檢查涵蓋 real 還是 sim」的具體推論，而非只給文件連結。

### 5.3 專案入口文件、版本相容策略與任務導向 Recipes

- **誠實的平台定位與 30 分鐘試點指南（`fw/docs/README.md` 與 `en/README.md`）**：
  - 明確標示 **適用範圍**（從零建置 C++17 / ROS 2 資料流導向機器人應用、重視模組重用、離線 replay、觀測與 graph 層級驗證）與 **不建議強行套用的場景**（未經獨立驗證的嚴格硬即時／功能安全認證系統、或已深度綁定既有 runtime 且重寫整合層收益不足的專案）。
  - 提供一頁式 **試點評估清單（Pilot Checklist）**：引導陌生團隊與 AI Agent 先用單一代表性子系統驗證四件事——功能邊界、最壞延遲／抖動（透過 `group` 統計與 `fw rec`）、錯誤診斷品質、以及乾淨環境的 `.deb` 安裝／升級／啟動，再決定是否擴大導入。
- **明確的版本與 ABI 升級策略（`fw/docs/concepts/versioning.md`）**：
  - 定義 `fw` SemVer 與 `kAbiTag` 相容規則（何種變更會升 ABI、何時僅需小版號更新、`.deb` 如何透過 `Depends: fw-humble (= ...)` 在 `apt` 層擋下混裝），以及升級後最小重建步驟，降低日常維護的不確定性。
- **`fw new` 產生專案級 `README.md`**：
  - 新增 `fw/tools/templates/new/README.md.in`，自動帶入專案名稱、相容 `fw` 版本與 `ROS_DISTRO`，說明：環境前置條件（`/opt/ros/<distro>/setup.bash` + `/opt/fw/setup.bash`）、`fw doctor` 檢查、乾淨建置指令、`fw check`、`fw packages`、模擬執行步驟、**實機執行的安全前置條件**（確認 `robot.yaml`、`estop`、watchdog 與馬達斷電檢查），以及 `fw` 升級後的安全重建流程。
  - 在 `package.xml.in` 以註解清楚標明 `fw` 來源與 `fw pack` 前需填寫 `maintainer` / `license`。
- **任務導向 Recipes（`fw/docs/recipes/` 與 `fw/docs/en/recipes/`）**：
  - 補足「概念頁分散、不知道如何組合」的落差，新增可一步步複製執行的任務範例頁，每篇皆包含「最小可執行 C++、YAML、指令、與預期 `fw check` 輸出」：
    1. 新增並接上一個 ROS topic / service
    2. 接上 `robot://<r>/hardware`（`FW_HARDWARE` 定義與欄位映射）
    3. 把 driver / device 綁進 `sim` target（實機與模擬雙跑）
    4. 跨 box 切分行程與選擇 `shm` / `ros` 連線
    5. 多 block 共享 `resource` 與 `config://` / `state://` URI
    6. **Sub-Graph 完整流程**：建立 `.subgraph.yaml` → 暴露接腳與硬體線 → 母圖放兩個實例 → `fw check` → `fw pack` 封裝與跨專案重用。

---

## 6. 分期實作路線圖（Phases 0–4）

| 期別 | 主題 | 核心交付項目 | 依賴 |
|---|---|---|---|
| **Phase 0** | **CLI 基礎整備、Doxygen Fixture 閘門與 SSOT 文件引擎** | 1. Doxygen XML 邊界能力 fixture 驗證（巨集、alias、巢狀型別、條件編譯、註解）。<br>2. 建置無循環依賴的 `fw_doc_engine` + `fw_docgen`（`tinyxml2`），CMake 自動產生 `builtin_types.inc`（移除 `scaffold.cpp` 硬編碼 `fw_messages()`）與官方型別 Wiki。<br>3. 實作 `fw docs generate / list / show`、`fw --help` / 子命令 help、`fw doctor [--json]`、`fw completion`；將 `doxygen` 加入 `Dockerfile.base` 與 `fw-humble` 依賴。<br>4. 更新 `claude_skill.md` 與官方型別完整性 Oracle 測試。 | 無 |
| **Phase 1** | **Manifest v2、RO/RW 分離、`fw packages` 與 `fw pack` (`.deb`)** | 1. 升級 `FwBlocks.cmake`（拆分 `<pkg>_fw_types`、安裝 headers / subgraphs / trees / graphs / launch / config defaults / docs、匯出 CMake package）。<br>2. 實作唯讀安裝目錄與可寫 `FW_RUNTIME_DIR` 分離（含 `config://` copy-on-write overlay、`out://`、`state://`、`data://`）。<br>3. 升級 `manifest.cpp` / `package_index.cpp` 至 v2，實作 `fw packages [--json]`（overlay 優先序、遮蔽與 ABI 狀態）；支援 `pkg://<pkg>/...` 樹解析與跨套件 `fw types` / `fw scaffold`。<br>4. 實作 `fw pack`（`rosdep`/`dpkg -S` + `dpkg-shlibdeps` + `fw-humble` ABI pin + `SOURCE_DATE_EPOCH` + `TODO` 檢查）與全生命週期 Docker 測試。 | Phase 0 |
| **Phase 2A** | **Sub-Graph 核心 MVP（展平、多實例、診斷契約）** | 1. 實作 `subgraph_file.hpp/cpp`（`*.subgraph.yaml` 單行程／無 robot 檢查、循環偵測、`inputs` / `outputs` / `config://` / `resources` / 內部 `groups`）。<br>2. 於 `graph_file.cpp` 實作展平、同圖多實例 `<inst>__` 隔離、`SubgraphOrigin` 溯源與 SHA-256 涵蓋。<br>3. 升級 `fw check --json` 版本化診斷契約（含 `instance_path`、`targets_checked`、`cause`、`suggestion`）與 `fw explain`。<br>4. Sub-Graph 展平等價與多實例 Oracle 測試。 | Phase 1 |
| **Phase 2B** | **Sub-Graph 進階邊界（Hardware、`sim:`、`calls/serves`、Taps）** | 1. 支援 `FW_HARDWARE` 邊界自動識別與實例級 `hardware:` 欄位重對應。<br>2. 支援 `ports.sim` 模擬資源轉發（`real`/`sim` 雙 target）、`ports.calls` / `ports.serves` 導出，以及母圖對子圖的 `taps:`。<br>3. 擴充 `fw manifest` 索引完整子圖介面與對應整合測試。 | Phase 2A |
| **Phase 3** | **VS Code 編輯器全面整合（UX 升級）** | 1. Sub-Graph 畫布折疊節點、多實例拖曳自動命名、雙擊開啟子圖編輯／唯讀分頁、邊界 Pin Expose、「Extract to Subgraph...」。<br>2. Palette 與 `SubTree` 選擇器整合已安裝套件的 Sub-Graphs、Trees、BT 節點。<br>3. `fw Library` 側邊欄新增 `Subgraphs`、`Trees` 與 **Installed Packages**（顯示來源與版本）；`manifestStamp()` 監看全 `AMENT_PREFIX_PATH`。<br>4. 編輯器內嵌型別 Wiki 預覽卡片與 `fw: Export Package (.deb)` 指令。 | Phase 0, 1, 2B |
| **Phase 4** | **端對端驗收、專案範本、試點指南與雙語文件** | 1. 更新 `fw new` 範本加入專案 `README.md` 與 `package.xml` 註解指引；撰寫 `versioning.md`（版本與 ABI 升級規則）。<br>2. 撰寫任務導向 `fw/docs/recipes/`（中英文雙版，含 Sub-Graph 完整流程）與 30 分鐘試點評估指南（明訂適用／不適用邊界）。<br>3. 將 `ekf_nav` 的 `drive_loop` 整理為可重用子圖並驗證「打包 → 安裝 → 獨立 `ros2 launch` → 跨專案重用」全流程。<br>4. 依 `docs/plans/README.md` 同步更新 `fw/docs/`、`fw/docs/en/` 與 `docs/plans/framework/`。 | Phase 3 |

---

## 7. 驗證與驗收條件

### 7.1 自動化測試（CI / CTest / Docker / Editor）
1. **Doxygen 能力與 SSOT 防漂移測試（Phase 0）**
   - `tests/check_fw_docs.py`：驗證 Doxygen XML fixture、官方 `include/fw/ros/msgs/*.hpp`、`bt_msgs.hpp`、`test_ros_types` 反射與 `fw docs list/show --json` 100% 一致；同時驗證所有生成文件連結有效（無斷鏈）且首次乾淨建置無循環依賴。
   - 測試 `fw --help`、各子命令 `--help`（exit 0）與 `fw completion`。
2. **`.deb` 全生命週期與 RO/RW 分離 E2E 測試（Phase 1）**
   - `tests/check_fw_pack.py`（於乾淨 Docker 容器以**非 root 一般使用者**執行，驗證唯讀 `/opt/ros/<distro>` 下不發生寫入錯誤）：
     1. 建置 `pkg_provider` v0.1.0（含 custom type + `.cpp`、param、hardware、algorithm、driver、device、BT leaf、`.tree.yaml`、`.subgraph.yaml`、`.graph.yaml`、預設 `config/`）並執行 `fw pack --verify`。
     2. 移除 `pkg_provider` 原始碼，執行 `sudo apt-get install -y ./ros-humble-pkg-provider_0.1.0_*.deb`。
     3. 僅 `source /opt/ros/humble/setup.bash`（加 `/opt/fw/setup.bash`）驗證可獨立執行 `ros2 launch pkg_provider ...`，且錄製／狀態／`fw params commit` 正確寫入 `FW_RUNTIME_DIR`，未修改 `/opt/ros/humble`。
     4. 建立新專案 `pkg_consumer`，驗證 `fw packages --json`（含 workspace overlay 遮蔽與 ABI 不符測試）、`fw manifest`、`fw types`、`fw docs show`、`fw scaffold`（自動補上 `#include`、`find_package`、`<depend>`）、`colcon build`、`fw check --json` 與 `fw launch`。
     5. 打包 `pkg_provider` v0.2.0 測試 **`apt-get install` 升級 → `apt-get remove` 移除（確認 `/opt/ros/humble` 無殘留）→ 重新安裝**全生命週期。
3. **Sub-Graph 核心與等價性測試（Phase 2A / 2B）**
   - `tests/test_subgraph.cpp`、`tests/check_fw_subgraph.py`：測試單行程約束、禁止 `robots:`、循環引用、同圖／同 box 多實例隔離、`FW_HARDWARE` 重對應、`sim:` 轉發、`calls/serves`、`taps`、版本化 `fw check --json` 診斷與 `fw explain`，並以等價性 Oracle 確認展平執行結果與手動撰寫一致。
4. **編輯器自動化測試（Phase 3）**
   - 擴充 `fw/docker/test_editor.sh`（`library_model.test.ts`、`manifest.test.ts`、`subgraph_view.test.ts`、`graph_edits.test.ts`）與 `fw/editor/test/manual/README.md`。

### 7.2 系統級驗收準則（人與 AI 雙重驗收）
- **新手可獨立上手**：只拿到 ROS 2 環境、`/opt/fw` 與一個由 `fw new` 建出的專案原始碼，即可單憑專案 `README.md` 與 `fw/docs/recipes/` 完成乾淨建置、`fw check` 與模擬啟動，且實機啟動有明確安全前置檢查。
- **AI Agent 無源碼可自給自足**：在看不到 `fw` 源碼的容器內，AI Agent 僅透過 `fw --help`、`fw packages --json`、`fw docs list/show --json`、`fw manifest` 與 `fw check --json`，即可完成新增 block、使用已安裝套件型別、組裝多實例 Sub-Graph、修正檢查錯誤並成功建置，無需臆測未文件化的埠、標頭或套件路徑。
- **永續驗證**：在 `fw/include/fw/ros/msgs/` 任意新增一個新訊息並重新建置 `fw`，不手動修改任何其他程式碼或文件檔案，CI 驗證 `fw types`、`fw scaffold`、`fw docs show`、官方 Wiki 與編輯器型別清單全部自動同步支援。

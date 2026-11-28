# Refactor 計畫：一致性、單一來源與可維護性

> 狀態：2026-11-28，branch `feat/sim`。來源是同日的全專案審查。使用者決定：「寫成計畫檔，先從第 0 和第 1 階段開始做」。**第 0、1 階段已完成、驗證並提交**：第 0 階段是 `c97f4e9`，第 1 階段和本計畫是 `85fe765`（第 1 階段含使用者對 Q1 的決定：移除舊寫法）。**第 3 階段已完成並提交**，是 `d589395`。**第 2 階段（含 Q4）已完成，還沒提交**（§5）。第 4、5 階段尚未開始；第 5 階段等 `feat/sim` 合併後再做。
>
> 審查當時的基準：ctest 175/175，editor unit 152，viewer unit 29，typecheck 無誤；Release 建置有 108 則警告，分布在 18 處。
>
> 更正審查報告的一處：完整測試**不是**只能靠 scratchpad 的腳本。repo 裡已經有 `fw/docker/test.sh`（附錄 D 的 Linux 驗證：每次從頭建置，再跑 ctest），只是它不含 TypeScript 的檢查，也不能增量建置。第 0 階段擴充這支腳本，不另寫一支平行的。

## 0. 結論

- 現在沒有功能壞掉。問題主要在兩類：
  - 同一件事寫在好幾處，各自慢慢走樣：機器人資料、名稱規則、協定常數、C++ 與 TS 兩邊的規則。
  - 單一檔案過大：`container.cpp` 7678 行、`fw.cpp` 3238 行、`main.tsx` 2263 行。
- 審查找到兩個 bug，都已經重現，第 1 階段已修（§5）：
  1. `robots:` 和 `sim: { robot }` 同時寫的時候，`robots:` 的 `instance` 與 `path` 會被丟掉，而且沒有任何提示。
  2. 機器人名稱有三套規則；robot.yaml 的 `name:` 則完全不檢查。
- 順序：0 → 1 → 3 → 2 → 4 → 5，合計約 10–14 天。第 5 階段（拆大檔）等 `feat/sim` 合併以後再做。

## 1. 審查結果（摘要）

### 1.1 已重現的 bug

| # | 現象 | 原因 |
|---|---|---|
| B1 | 圖裡寫 `robots: rover: { kind: rover, instance: r1 }` 和 `sim: { robot: rover }`。`fw check --json` 沒有錯誤，但 `sim.instance` 是 `""`。執行時讀 `spec.sim->instance`，所以世界裡有兩台 rover 時會報錯，或開到另一台 | `graph_file.cpp` 的 `reconcile_robots` 在 `sim:` 自己寫了 robot 時就提早 return，沒有把 `robots:` 的 `instance` 和 `path` 合併進來 |
| B2 | `sim: { robot: My-Rover }` 能通過，還會變成一個叫 `My-Rover` 的 robots 項目；同一個名字寫成 `robots: My-Rover` 卻被拒絕 | 三套規則：`sim.robot` 是 `[A-Za-z][A-Za-z0-9_-]*`，`robots:` 的鍵是 `[a-z0-9_]+`，robot.yaml 的 `name:` 沒有規則 |

### 1.2 自相矛盾（文件與程式）

- `reference/commands.md`（中英兩份都有）：
  - `fw sim world` 下面那行是「產生 launch 檔並執行」，那是 `fw launch` 的說明，放錯了行。
  - 少了 `fw robots root`、`fw scaffold --kind adapter`、`--kind type --to`、`fw check --tree` / `--stdin`。
- `fw.cpp` 的 `usage()`：`check` 和 `launch` 沒有列出 `--target` / `--instance`，但程式其實會解析這兩個參數。
- `reference/graph-file.md` 沒有寫 `robots:`、`robot://<name>/hardware`、`hardware:` 對應。
- `docs/sim-quickstart.md` 已經過時（易用性計畫 B2）。
- 機器人資料有兩份：`SimSpec` 與 `GraphSpec::Robot`。這就是 B1 的根源。
- 用詞不一致：robot.yaml 的 `name:` 在圖裡叫 `kind`；`robot_plugin.cpp` 寫 `/robots/<kind>`，其他地方都寫 `/robots/<name>`；`build_effector` 還留著舊名字。
- `/clock` 的 QoS：協定寫 reliable；`probe_world` 用 best_effort。兩者能互通，但不一致。

### 1.3 寫死的值與重複的常數

- `/robots` 這個路徑出現在 5 處，用了 3 種語言。devcontainer.json 的掛載行有兩個解析器：C++ 用 `find`，TS 用正規表達式。
- sim 協定的 topic 名稱與 QoS：`sim_world.cpp` 裡就寫了兩份（`SimWorld` 一份、`probe_world` 一份），`fw_sim_mock.py` 又一份。
- agent socket 的路徑寫在 3 處：C++、editor、viewer。
- 路徑字串 `"@world:<robot>"` 是寫死的編碼，分散在 `sources.cpp` 與 `robot_plugin.cpp` 兩處。
- `sim: { robot: X }` 到底是名字還是路徑，看的是圖檔旁邊有沒有一個叫 X 的檔案。
- lockstep 的等待用 1 ms 和 200 µs 輪詢，每 10 圈補呼叫一次 `clock_changed()`。註解自己寫了「a wake … may have missed」。
- scaffold 的範本全是 `fw.cpp` 裡的 C++ 字串常值。

### 1.4 同一套規則寫兩份（C++ 與 TS）

- `group_check.ts` 照抄 `validate.cpp` 的 `check_groups`；`sim_bind.ts` 照抄 sim target 的規則。
- 沒有共用的測試案例保證兩邊結論一致。

### 1.5 結構

- `Container::Core` 是一個 struct，約 5500 行、168 個方法。
- `fw.cpp` 把所有子命令和程式碼產生寫在一個檔裡。
- `GraphSession` 與 `TreeSession` 有 27 個同名方法，大多幾乎相同。
- `main.tsx` 一個檔裡有 62 個元件。
- `editor/src` 引用 `editor/webview`，webview 又引用 `src`，沒有 shared 資料夾。

### 1.6 工程衛生

- 沒有 CI。
- 108 則警告，`-Wall -Wextra` 但沒有 `-Werror`。其中 90 則來自 `GraphSpec::connect`：`Edge` 是用位置初始化的，中間插入 `queue` 欄位後，第 4 個值從原本的 `link` 變成給了 `queue`。
- 沒有 linter 或 formatter 設定。
- `.DS_Store` 被 git 追蹤，但 `.gitignore` 列了它。
- `feat/sim` 比 main 多 55 個 commit，沒有 upstream。

## 2. 規則（本計畫的每一階段都要符合）

- **R1 行為不變。** 只有各階段「行為變更」欄明列的項目例外。每一項行為變更都要同時改中英兩份 `fw/docs/`（`docs/plans/README.md` 的慣例）。
- **R2 輸出契約不變。** 編輯器與外部讀的格式不改：`fw check --json`（含 `sim`、`robots`）、`fw sim world --json`、launch 檔、`/fw_sim/*` 協定訊息。編輯器不需要跟著改。
- **R3 每一階段結束時全部測試通過。**
  - `fw/docker/test_all.sh` 全過：C++ 開 `FW_WARNINGS_AS_ERRORS`，ctest，editor 與 viewer 的 typecheck 和 unit。
  - 動到編輯器讀的 JSON 或編輯器本身時，再跑 editor e2e（`test_all.sh --e2e`）。
- **R4 規則只有一個出處。** 名稱規則、協定常數等，在程式裡各是一個函式或常數，其他地方都呼叫它。跨語言無法共用的，用測試比對兩邊。
- **R5 遵守 CLAUDE.md。** 動函式前跑 GitNexus impact；HIGH / CRITICAL 要先告知使用者。commit 前跑 detect-changes。改名一律用 GitNexus rename。
- **R6 不改設計規則。** 本計畫不改 isaac-sim D1–D10 與框架計畫的設計規則。需要改的列入 §4「待決」，由使用者決定。新定的規則（例如機器人名稱規則）寫回它所屬的設計計畫。

## 3. 分階段

### 第 0 階段：安全網（0.5–1 天）

| # | 內容 | 行為變更 |
|---|---|---|
| 0.1 | `fw/docker/test.sh`：<br>• 開 `-DFW_WARNINGS_AS_ERRORS=ON`<br>• 掛了 `/cache` 時在那裡增量建置（tar 保留檔案時間，所以只重建改過的部分）；沒掛時照舊從頭建<br>• 以建置的結束碼判斷成敗，不再看 `test_container` 存不存在<br>新增 `fw/docker/test_all.sh`，在主機上一次跑完：<br>• docker 裡的 C++ 與 ctest；volume 依 checkout 的路徑命名，兩個 checkout 不會共用同一個建置<br>• editor 與 viewer 的 typecheck 和 unit<br>• `--e2e` 再加 `test_editor.sh` | 無（開發工具） |
| 0.2 | CMake 新增 `option(FW_WARNINGS_AS_ERRORS … OFF)`。`-Werror` 放在 `$<BUILD_INTERFACE:…>` 裡：只作用在 fw 自己的建置（含 tests/sample_pkg），不經 `install(EXPORT)` 傳給使用者專案。原因是 `fw_core` 的警告旗標是 PUBLIC，使用者的 block 函式庫也會拿到 | 無；預設 OFF，.deb 與使用者專案不受影響 |
| 0.3 | 修掉 18 處警告：<br>• `GraphSpec::connect` 改用具名欄位<br>• `BoxNode` 成員初始化的順序<br>• `publish_clock` 檢查 `rcl_set_ros_time_override` 的回傳值<br>• `shm_ring` 的 `memcpy` 改寫到 payload 的 byte 指標<br>• `check_devices` 沒用到的參數<br>• `claim_locked` 的 maybe-uninitialized<br>• `fw_agent` 與測試裡缺的初始值<br>• 一處 range-for 的複製 | 無 |
| 0.4 | `git rm --cached .DS_Store` | 無 |

本階段不做的事：
- **CI**：等有 remote 再加。
- **linter / formatter**：一套用就會重排大量程式，讓 diff 失去意義；之後另議。

### 第 1 階段：機器人只有一份資料（1–1.5 天）

**1.1 資料模型**（`include/fw/container.hpp`）
- 新增 `RobotDescription`，代表 robot.yaml（或世界對某個實例）的描述：`name`（robot.yaml 的 `name:`，也就是 kind）、`resources`（`RobotDescription::Resource`，原本是 `SimSpec::Resource`）、`hardware`。
- `parse_robot_file` / `parse_robot_text` 改回傳它。
- `GraphSpec::Robot` 新增 `described`、`resources`、`hardware`。
  - 有 robot.yaml 時，這三項在讀圖時就填好。
  - 只寫名字的機器人，在框連上世界時由世界填入，`check_world` 寫在這裡。
- `SimSpec` 只留世界的設定：`mode`、`step_timeout`。
- `GraphSpec::sim_robot()` 回傳 sim target 開的那台機器人。第一期只有一台，就是 `robots[0]`。
- `--instance` 改寫 `sim_robot()->instance`：在 `fw_container` 與 `fw sim world`；`fw launch` 只是把它傳給 `fw_container`。

**1.2 解析：舊寫法移除**（使用者 2026-11-28 決定，Q1）
- 機器人只在 `robots:` 指名；`sim:` 只有世界的設定 `mode`、`step_timeout`。
- `sim:` 的 `robot` 與 `instance` 是錯誤，訊息寫出 `robots:` 裡該怎麼寫。
  - 例如 `sim: { robot: rover }` 會建議 `robots: rover: { kind: rover }`。
  - 寫的是路徑時，建議 `robots: <name>: { kind: <robot.yaml's name>, path: <路徑> }`。
  - 是不是路徑看值的樣子：含 `/` 或以 `.yaml` 結尾的是路徑，其他的是種類。種類不合名稱規則時，訊息一併說出規則。
  - 一個舊鍵只有一則錯誤：沒有 `robots:` 時，不再另外報「sim needs the robot it drives」，因為舊鍵的錯誤已經寫出該怎麼改。
- 因此 B1 這類「兩邊各寫一半」的情況不再存在。順帶消失的還有審查 1.3 的「看檔案系統決定意思」：`sim.robot` 是名字還是路徑，原本要看圖檔旁有沒有同名檔案。
- 編輯器：
  - world 節點不再讀 `sim:` 的舊鍵；這種圖顯示為還沒有機器人，並帶著 `fw check` 的錯誤。
  - **Add robot…** / **Change robot…**（`setRobot` / `replaceRobot`）寫入 `robots:` 時拿掉舊鍵；寫在 `sim:` 的 instance 沒有另給時，留給這台機器人。
  - `setInstance` 只寫 `robots:` 那一項。
  - `setWorldKey` / `setWorldRobot` 移除，改成 `dropOldSimKeys`。
- 跟著改的有：
  - 範例 `nav_live.graph.yaml`：`instance: r1` 移進 `robots:`。
  - `check_fw_sim.py`、`check_fw_sim_lockstep.py`、`check_fw_isaac.py` 改寫成 `robots:`。
  - editor 的 unit 與 e2e 測試。
  - 文件：`concepts/sim.md`、教學第 12 步（中英）、`docs/sim-quickstart.md`。
- fw_sim repo（另一個 repo，這裡不改）還在用舊寫法，要由 fw_sim 那邊跟著改。要改的四處列在 §6。

**1.3 名稱規則**
- 全部改用一個函式 `fw::is_robot_name`（`include/fw/robot_file.hpp`），規則是 `[a-z0-9_]+`，和協定裡 instance 與資源名稱的規則相同。
- 套用到：`robots:` 的鍵、`kind`、`instance`、robot.yaml 的 `name:`（以及 robot.yaml 裡感測器與致動器的名稱，協定本來就是這條規則）。
- 違反規則時的訊息用同一句「a robot's name uses only a-z, 0-9 and _」（`robots:` 的鍵、robot.yaml 的 `name:`）；`kind` 與 `instance` 的訊息另外說明那個欄位是什麼。
- 這條規則寫回 isaac-sim 計畫的 D10，以及 sim-protocol.md 的 robot.yaml 一節（中英）。

**1.4 `@world:` 編碼**
- 集中成 `robot_hardware.hpp` 的 `world_hardware_path(robot)` 與 `world_hardware_robot(path)`；`sources.cpp` 與 `robot_plugin.cpp` 都呼叫它們。
- 不改成型別化的 variant。原因：這個值走的是 plugin 介面的字串欄位 `ctx.path()`，改它就要改 plugin 介面與 ABI，為一個內建 plugin 不值得。

**1.5 測試**（`tests/test_sim.cpp`）
- B1、B2 的重現案例：舊鍵都是錯誤，名稱規則各處一致。
- 原本用 `sim: { robot }` 的案例改寫成 `robots:`。
- 用 `SimSpec` 組圖的測試改用新模型（`on_rover`）。

**1.6 文件**
- `concepts/sim.md`（中英）：機器人只在 `robots:`、`sim:` 的兩個鍵、名稱規則。
- `reference/sim-protocol.md`（中英）：robot.yaml 的 `name:` 規則。
- 教學第 12 步（中英）、`docs/sim-quickstart.md`。

**行為變更**
- `sim: { robot }` 與 `sim: { instance }` 改成錯誤，屬於**不相容的變更**：用舊寫法的圖要改寫。fw 這邊的範例與測試已改；使用者自己的 `~/Desktop/code/ekf_nav` 的圖沒有用 `sim:`，不受影響。
- 不符 `[a-z0-9_]+` 的機器人名稱改成錯誤，包括 robot.yaml 的 `name:`。

### 第 2 階段：協定與常數只有一份（1–1.5 天）

- `include/fw/sim_protocol.hpp` 集中 topic、QoS 與 proto 版本；`SimWorld` 與 `probe_world` 共用同一個建立訂閱的函式。
- 加一個測試，比對 `fw_sim_mock.py` 與這個 header。
- `/clock` 的 QoS 以協定為準。
- `/robots` 改成一個常數。
- 新增 `fw robots root --json`，讓編輯器不再用正規表達式讀 devcontainer.json。
- editor 與 viewer 共用 agent socket 路徑的 TS 模組。
- Q4（2026-11-28 併入）：block 的 `robot:` 必須是 `robots:` 裡的名字。行為變更：不是時報錯。

### 第 3 階段：文件一致（1–1.5 天）

- 修正 commands.md（中英）與 `usage()`。
- graph-file.md 補 `robots:`、`robot://`、`hardware:`。
- 處理 sim-quickstart（易用性計畫 B2）。
- 加一個測試：程式解析的每個子命令與旗標，在 `usage()` 和 commands.md 裡都要出現。

### 第 4 階段：編輯器（2–3 天）

- 規則的契約測試：`tests/fixtures/rules/*.yaml` 每個案例寫好預期結論，C++ 跑 `fw check`，TS 跑 `groupProblem` / `bindProblem`，兩邊結果要相同。
- 抽出 `CanvasSession` 基底類別。
- 新增 `editor/shared/`；`src` 不再引用 `webview`。
- 拆分 `main.tsx`。

### 第 5 階段：拆大檔（3–5 天，`feat/sim` 合併後）

- `container.cpp`：先機械式拆分，行為不變。新增內部標頭 `container_core.hpp`，方法本體依現有段落分到 `container_*.cpp`。
- lockstep 的輪詢改成由 Container 通知。
- `fw.cpp`：一個子命令一個檔；範本在建置時嵌入。
- `build_effector` 用 GitNexus rename 改成 `build_actuator`。

## 4. 待決（使用者決定）

已決定（2026-11-28）：
- **Q1** `sim: { robot, instance }`：**移除**，已併入第 1 階段（§3 1.2）。
- **Q2** 第 5 階段在 `feat/sim` 合併後再做：同意。
- **Q3** CI 在有 remote 之後再定：同意。
- **Q4** block 的 `robot:`（第 3 階段發現，§5）：**要檢查**，併入第 2 階段（使用者：「第2階段一起做」）。
  - 現況：這個鍵會被讀進來，但沒有任何地方用它或檢查它。
  - 做法：要求它是 `robots:` 裡的名字，不是就報錯。這是新的錯誤。
  - 範圍：約 0.25 天，含測試與中英文件。

## 5. 進度

- 2026-11-28：計畫寫成；第 0、1 階段開始。
- 2026-11-28 第 0 階段完成，提交為 `c97f4e9`：
  - `test.sh`：開 `-Werror`、`/cache` 增量建置、以結束碼判斷成敗。
  - 新增 `test_all.sh`：預設 volume 是 `fw-test-<路徑雜湊>`。
  - CMake 新增 `FW_WARNINGS_AS_ERRORS`。
  - 修掉 18 處警告。
  - `.DS_Store` 移出 git。
  - 驗證：`-Werror` 建置無警告，ctest 175/175，editor 152，viewer 29。
  - 過程中發現 GCC 11 在 `claim_locked` 對 `std::optional<size_t>` 報 maybe-uninitialized，`.value()` 也無效，改用哨兵值 `none_tick`。
- 2026-11-28 第 1 階段完成（含 Q1：舊寫法移除），和本計畫一起提交：
  - 實作與 §3 的差異：
    - `RobotDescription` 不帶 `instance` / `file`。這兩項屬於圖裡的那台機器人（`GraphSpec::Robot`），不屬於描述本身。
    - robot.yaml 讀不出時，`described` 為 false，`file` 為空，和原本「只有成功才寫 `file`」一致；綁定檢查因此照舊略過（錯誤已報）。
  - 輸出契約（R2）：`fw check --json` 的 `sim` 與 `robots` 欄位格式不變；`fw sim world --json`、launch 檔與 `/fw_sim/*` 訊息也不變。數值不同的只有現在是錯誤的圖，這些圖照有錯的圖的慣例，`sim` 是 `null`、`robots` 是 `[]`：
    - 用舊寫法 `sim: { robot, instance }` 的圖，包括 B1 那種。
    - 名稱不合規則的圖。
    - 本來就有錯的圖：沒有機器人的 `sim:`、robot.yaml 有錯。
  - R2 的「編輯器不需要跟著改」指的是輸出契約，這一點沒有變。編輯器這次會改，是因為圖檔格式（輸入）照 Q1 改了。
  - `robots_json` 改用讀圖時已解析的 hardware，不再讀第二次 robot.yaml。
  - 其他細小的行為差異（都只在出錯時才看得到）：
    - `publish_clock` 設定時間失敗時警告一次（原本完全不理會）。
    - `check_world` 遇到沒有 sim target 或沒有機器人的圖時，會給出原因（原本會讀到空指標）。
    - sim target 遇到在程式裡組出、卻沒有機器人的圖時，會報錯。
  - 文件：
    - `concepts/sim.md`、`reference/sim-protocol.md`、教學第 12 步（中英），以及 `docs/sim-quickstart.md`。
    - isaac-sim 計畫：名稱規則與舊寫法的移除寫在 D10，D3、D4、D9 的寫法跟著改。
    - 易用性計畫的 B1 標為已解決。
    - 框架計畫 0.4 加上 `test_all.sh`。
  - 驗證（R3）：
    - `test_all.sh --e2e` 全過：`-Werror` 建置無警告，ctest 175/175，editor unit 152、viewer unit 29，editor e2e 10、viewer e2e 1。
    - `check_fw_isaac.py` 對假世界（`isaac_smoke.sh <stage> --mock`，ROS_DOMAIN_ID 93）：s3（含 s1、s2）、s5、s6、s7 都通過。真的 Isaac 沒有跑。
    - B1、B2 的重現圖：舊寫法只得到一則錯誤，並寫出 `robots:` 裡該怎麼寫。
  - 規則檢查：
    - R1：行為變更都列在 §3 的「行為變更」，中英文件都已改。
    - R2：見上。
    - R3：見上。
    - R4：名稱規則只有 `fw::is_robot_name` 一處，違反時的訊息也是同一句。
    - R5：動到的函式，impact 都是 CRITICAL。GitNexus 列出的呼叫者大多是同名符號造成的雜訊，實際呼叫者以 grep 確認。commit 前的 detect-changes 見下一點。
    - R6：Q1 由使用者決定，已寫回 D10。
  - detect-changes（`--scope all`，先 `analyze --index-only`）：第 0、1 階段合計 43 個檔案、139 個符號（含文件的章節）、16 條執行流程，risk critical。流程都落在預期的地方：`claim_locked`、`connect`、`BoxNode`、robot.yaml 的讀取、`is_robot_name`。分開提交時（`--scope staged`）：
    - 第 0 階段：14 個檔案、18 個符號、10 條流程，risk high。流程都經過 `claim_locked`（只換成哨兵值）或 `BoxNode` 的建構式（只改成員順序）。
    - 第 1 階段：32 個檔案、144 個符號、5 條流程，risk medium。流程是 robot.yaml 的讀取（`is_robot_name`）和編輯器的 `dropOldSimKeys`。
  - 還沒驗證的：macOS 與 TSan 建置（框架計畫 0.4），以及真的 Isaac 的 smoke。
  - fw_sim repo 要跟著改的地方見 §6。
- 2026-11-28 第 3 階段完成並提交：
  - `usage()`：`fw check` 加上 `--target`；`fw launch` 加上 `--target` 與 `--instance`。
  - commands.md（中英）：
    - `fw sim world` 下面那行改成它自己的說明。原本放的是 `fw launch` 的「產生 launch 檔並執行」。
    - 補上 `fw robots root`、`fw scaffold --kind adapter --to`、`--kind type` 的 `--to`，以及 `fw check` 的 `--stdin`、`--stdin-files`、`--tree`。
    - 測試另外找到兩處，一併補上：`fw manifest --package`（建置時由 `fw_add_blocks()` 呼叫）與 `fw_container --graph-sha256`。新增「給工具用的選項」一段說明這幾個。
    - `--target` 一段改成「機器人在 `robots:`」，並寫出什麼時候有 sim target。`--root` 一段加上 `fw robots root`。
  - graph-file.md（中英）：
    - 最外層加上 `robots`；`sim` 改成 `{ mode, step_timeout }`。
    - block 加上 `hardware` 與 `robot`。
    - 連線加上 `robot://<名稱>/hardware`。
  - `docs/sim-quickstart.md`（易用性計畫 B2）：改成指令速查。編輯器的操作與規則，指向教學第 12 步、概念頁與參考頁。檔案留在原處，因為 fw_sim 的說明連到它。
  - 新測試 `commands_doc`（`tests/check_commands_doc.py`）：
    - 從原始碼找出每個子命令讀的選項與子命令字，拿來比對 usage 與中英 commands.md 的程式碼區塊。usage 是 `fw`、`fw rec`、`fw_container` 不帶參數時印出的內容。
    - 兩個方向都比：讀的選項都要寫出來，寫出來的選項都要真的讀。
    - `--root` 可以只寫在共用的說明裡：usage 的 `options: --root <project>`，以及 commands.md 列出指令的那一段。
    - main() 多了指令，或多了讀選項的函式，而測試的表沒有列出時，也會失敗。
    - 測試本身的驗證：
      - 拿改之前的檔案跑，得到 23 個失敗。審查列出的每一處都在裡面，另外還有上面那兩處。
      - 12 種故意弄壞的變體也都失敗。
      - 它看不出描述放錯行（`fw sim world` 那一處）。那一處是手動改的。
  - 順手改的：
    - 「沒有 sim target」的訊息有三處：`fw check` / `fw launch --target sim`、`fw_container`、sim target 的展開。原本叫人加 `robots:`，但只有 `robots:`、沒有 `sim:` 也沒有綁定的圖，一樣沒有 sim target。現在三處都寫出 sim target 的條件，和 `fw sim world` 的訊息一致。
    - `concepts/sim.md`（中英）：同一頁裡，robot 根目錄的資料夾一處寫 `/robots/<kind>`，一處寫 `/robots/<name>`。統一成 `/robots/<kind>`（審查 1.2 的用詞不一致）。協定文件從 robot.yaml 的角度寫 `/robots/<name>`，不用改，兩者是同一個值。
    - `isaac_smoke.sh` 開頭的用法補上 s6、s7。
  - 行為變更：只有上面三則訊息的文字。
  - 發現但沒有做：
    - block 的 `robot:` 是 D10 為多台機器人預留的鍵。它會被讀進來，但沒有任何地方用它或檢查它，所以寫錯名字也不會報錯。
    - 建議：檢查它是不是 `robots:` 裡的名字。這是新的錯誤，屬於行為變更，列為 §4 的 Q4。使用者決定併入第 2 階段。
    - graph-file.md 照 D10 寫了它，並說明目前不必寫。
  - 驗證（R3）：
    - `test_all.sh` 全過：`-Werror` 建置無警告，ctest 176/176（多了 `commands_doc`），editor unit 152，viewer unit 29。
    - 這個階段沒有動到編輯器讀的 JSON，也沒有動編輯器本身，所以沒有跑 e2e。
    - `commands_doc` 在 docker 裡是用真的 `fw` 與 `fw_container` 執行檔跑的。
  - 規則檢查：
    - R1：行為變更只有三則訊息的文字，列在上面。中英文件都已改。
    - R2：`fw check --json`、`fw sim world --json`、launch 檔與 `/fw_sim/*` 都沒有動。
    - R3：見上。
    - R4：選項只有程式一個出處；usage 與 commands.md 都由 `commands_doc` 和程式比對。
    - R5：動到的函式有 `usage`、`checked_graph`、`fw_container` 的 `main`、`Expander::run`。
      - impact 的結果：前三個是同名符號造成的 CRITICAL，`Expander::run` 是 UNKNOWN。
      - 以 grep 確認實際的呼叫者：`usage()` 只在 fw.cpp 內、出錯時印出，沒有測試或編輯器讀它；`checked_graph` 只有 `check` 與 `launch` 呼叫；`Expander::run` 只有 `expand_target` 呼叫。改的都只是字串。
    - R6：沒有改設計規則。block 的 `robot:` 要不要檢查是新規則，列為 Q4。
  - detect-changes（`--scope all`，先 `analyze --index-only`）：
    - 結果：15 個檔案、24 個符號（大多是文件的章節）、553 條流程，risk critical。
    - 每條流程都標成 `run` 變了。這是因為 `Expander::run` 和專案裡其他同名的 `run` 混在一起；它實際上只改了一句訊息。
  - 提交為 `d589395`。
- 2026-11-28 第 2 階段完成（含 Q4），還沒提交：
  - 協定常數：新增 `include/fw/sim_protocol.hpp`，內容是 `proto`、`fw_robot`、七個 topic 與它們的 QoS，以及 robots root（`/robots`）。topic 全部是 reliable；latched 的是 transient_local，其他是 volatile；各自有深度。
    - `sim_world.cpp`：框與 `fw sim world` 用同一個函式（`subscribe_world`）訂閱世界的訊息和 `/clock`。其他 topic 的 QoS 也都從表產生（`qos(Topic)`）。
    - `/clock` 的 QoS 以協定為準：`fw sim world` 原本用 best_effort、深度 10，現在和框一樣是 reliable、深度 1。框收不到時鐘的世界（例如以 best_effort 發布 `/clock`），`fw sim world` 現在也看不到它的時鐘；原本會說沒問題，框卻起不來。
    - `fw_robot: 1` 有兩處：robot.yaml 的讀取，以及世界描述的檢查。兩處都改用常數。
  - `/robots` 改成一個常數：
    - C++：`graph_file.cpp`、`robot_file.cpp`、`robot_plugin.cpp` 的訊息、`fw robots root`、`fw new` 的 devcontainer 範本（`@ROBOTS@`）、`usage()`，都用 `sim_protocol::robots_root`。
    - 假世界用 `ROBOTS_ROOT`。編輯器用 `ROBOTS_ROOT`（`editor/src/robots_root.ts`）。
  - 新測試 `sim_protocol`（`tests/check_sim_protocol.py`）：
    - 比對 header 與假世界：版本、topic 與 QoS、robots root。
    - 比對 header 與 sim-protocol.md 中英兩份的控制訊息表。
    - 檢查 fw 自己的 C++ 不再寫出 `"/fw_sim/…"` 或 `"/robots"`。
    - 8 種故意弄壞的變體都會失敗。
    - 編輯器的 `ROBOTS_ROOT` 由編輯器的 unit 測試和 header 比對，因為 ctest 用的原始碼副本不含 editor。
    - 假世界的 topic 改由最上層的 `TOPICS` 表建立，QoS 一律從表取。
  - `fw robots root --json`：
    - 輸出 `{"fw_robots_root": 1, "host": <主機資料夾或 null>, "target": "/robots", "file": <devcontainer.json>}`。
    - 讀掛載時改成依欄位名稱讀，不管順序。原本遇到 `target=/robots,source=…` 這種順序，會印出錯的值。
    - 編輯器不再自己用正規表達式讀 devcontainer.json。原本兩邊的規則不同：C++ 取最後一行，TS 取第一行沒被註解的。現在編輯器在三個時候呼叫 `fw robots root --json`：開圖時、devcontainer.json 改變時、Set robots root… 之後。結果暫存起來給 robot 節點用。
    - commands.md（中英）與 usage 都加上了 `--json`，`commands_doc` 會檢查。
  - agent socket 的路徑：新增 `fw/shared/agent_socket.ts`，editor 與 viewer 都用它，各自打包進去。原本兩份的寫法相同，只是 uid 的取法不同。C++ 與 TS 之間仍是兩份，和原本一樣，靠註解互相指向。
  - Q4：block 的 `robot:` 必須是 `robots:` 裡的名字，否則報錯，例如「the graph has no robot of that name (robots: rover)」。
    - test_sim 加了三個案例。
    - graph-file.md（中英）與 isaac-sim 計畫的 D10 都寫上了這條規則。
  - 行為變更：
    - Q4 的新錯誤。
    - `fw sim world` 訂閱 `/clock` 的 QoS（見上）。
    - `fw robots root` 讀非標準順序的掛載時，結果改為正確的值。
    - 編輯器的 robot 根目錄改由 fw 讀。沒有 fw 可用時（例如環境還沒設定好），robot 節點顯示 not set。原本即使沒有 fw，也能直接讀檔。
  - 驗證（R3）：
    - `test_all.sh --e2e` 全過：`-Werror` 建置無警告，ctest 177/177（多了 `sim_protocol`），editor unit 153（多了 robots root 一項），viewer unit 29，editor e2e 10，viewer e2e 1。
    - ctest 的 `fw_sim`、`fw_sim_lockstep` 用假世界跑框與 `fw sim world`，所以從表產生的 QoS，以及 `/clock` 的新 QoS，都在裡面。
    - `isaac_smoke.sh <stage> --mock`（測試用的 volume，ROS_DOMAIN_ID 93）：s3、s5、s6、s7 都通過。
    - 還沒驗證的：真的 Isaac、macOS 與 TSan 建置。
  - 規則檢查：
    - R1：行為變更列在上面。中英文件都已改：graph-file.md 的 `robot`、commands.md 的 `--json`。
    - R2：`fw check --json`、`fw sim world --json`、launch 檔與 `/fw_sim/*` 的格式都沒有變。框那一端的 QoS 值也和原本相同，只是改從表產生。`fw robots root --json` 是新加的輸出，原本的文字輸出不變。
    - R3：見上。
    - R4：
      - 協定常數只在 header 一處，假世界與文件由 `sim_protocol` 比對。
      - robots root 每種語言各一個常數：C++、Python 與文件由 `sim_protocol` 比對，TS 由編輯器的 unit 測試比對。
      - devcontainer.json 的掛載只剩 fw 一個解析器。
      - agent socket 的路徑在 TS 只剩一份。
    - R5：
      - impact：`SimWorld`、`probe_world`、`check_world`、robot.yaml 的解析、`blocks`、`reconcile_robots`、`hardware_of`、`new_project`、`askRobotsRoot`、`loadProject`、`agentSocket`、`agentSocketPath`、`reparse` 都是同名符號造成的 CRITICAL；兩個 `robots` 與 `robotsRootHost` 是 UNKNOWN。
      - 以 grep 確認實際的呼叫者：`SimWorld` 只在 `fw_container`；`probe_world` 只在 `fw sim world`；`check_world` 只在 sim_world.cpp 內；robot.yaml 的解析有三處加上測試；`robotsRootHost` 只在 `reparse`；`agentSocket` 只在 `AgentClient.connect` 與測試；viewer 的 `agentSocketPath` 只在 `AgentStream` 與測試。
    - R6：Q4 由使用者決定，已寫回 D10。
  - detect-changes（`--scope all`，先 `analyze --index-only`）：
    - 結果：19 個檔案、43 個符號、277 條流程，risk critical。四個新檔案還沒進 git，不在 diff 裡。
    - 流程大多標成 `Commands` 變了，那是 commands.md 英文版的章節，和程式裡同名的東西混在一起。
    - 真正的程式流程是編輯器的 `GraphSession`（建構式、`reparse`、`askRobotsRoot`）與 `AgentClient.connect`。

## 6. 其他 repo 要跟著改

### fw_sim（舊寫法 `sim: { robot, instance }` 移除，Q1）

這個 repo 不改 fw_sim，由 fw_sim 那邊改。改之前，照著 fw_sim 文件寫的圖，在 `fw check` 會直接報錯（訊息會寫出 `robots:` 該怎麼寫）；不只是過時。

以下是 2026-11-28 在 fw_sim `d17b3a3` 上找到的位置：

- [ ] `docs/quickstart.md:93`「在 fw 那邊連進來」：
  - `sim: { robot: rover }` 改成 `robots:` 加上 `rover: { kind: rover }`（`kind` 是 robot.yaml 的 `name`）。
  - 下一段的「有好幾台時，要再加上 `instance: r1`」，改成寫在同一項裡：`rover: { kind: rover, instance: r1 }`。
- [ ] `docs/quickstart.md:109`「lockstep」：`sim: { robot: rover, mode: lockstep }` 改成上面的 `robots:` 加上 `sim: { mode: lockstep }`。
- [ ] `extension/src/extension.ts:137`（匯入第二台同種機器人時的確認訊息）：`with sim: { instance: ${ns} }` 改成 `with robots: <name>: { kind: ${robot.name}, instance: ${ns} }`。後半的 `or fw launch --instance ${ns}` 不變。
- [ ] `docs/plans/2026-11-26-plan-fw-sim.md:194`「重新連線要靠的名字」：比對的方式不變，只是寫法換了：
  - `robots:` 那一項的 `kind` 比對 `/fw_sim/world` 的 `instances[].robot`，也就是 robot.yaml 的 `name`。
  - `instance` 比對 ns。
  - 這裡要註明 fw 那邊的寫法已經改了。

協定（`/fw_sim/*`）與 robot.yaml 的格式都沒有變，fw_sim 的程式不用改，只有上面的文字要改。

2026-11-28 照使用者的要求，在 fw_sim repo 放了一份給 fw_sim 那邊看的同一份清單：`docs/plans/2026-11-28-plan-fw-robots.md`。內容有 fw 改了什麼、要改的四處各要改成什麼、不用改的部分，以及改完怎麼確認。只加了這個檔案，沒有提交，也沒有改 fw_sim 的其他檔案。fw_sim 改完後，在上面的清單打勾。

# Refactor 計畫：一致性、單一來源與可維護性

> 狀態：2026-11-28，branch `feat/sim`。來源是同日的全專案審查。使用者決定：「寫成計畫檔，先從第 0 和第 1 階段開始做」。**第 0、1 階段已完成、驗證並提交**：第 0 階段是 `c97f4e9`，第 1 階段和本計畫是 `85fe765`（第 1 階段含使用者對 Q1 的決定：移除舊寫法）。**第 3 階段已完成並提交**，是 `d589395`。**第 2 階段（含 Q4）已完成並提交**，是 `9b39255`。**第 4 階段已完成並提交**，是緊接在 `9b39255` 之後的 commit（§5）。**第 5 階段已完成並提交**：2026-11-30 在分支 `refactor/split-big-files` 做，這個分支從 main 開出（`feat/sim` 已合併為 `0724785`）。它分成四個 commit：5.1 `b077af5`、5.4 `816f57a`、5.2 `e8f81cb`，以及緊接在後、含本紀錄的 5.3（§5）。還沒 push。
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
- 新增 `editor/shared/`；`src` 不再引用 `webview`。（2026-11-28 改：兩個方向都不引用，`webview` 也不引用 `src`；見 §5。）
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
  - 提交為 `9b39255`，和第 4 階段分開提交（使用者：「commit 2 4 seperately」）。
    - 第 4 階段開始時，先把第 2 階段的內容存成快照。提交時，index 就設成那份快照。
    - 提交前，在只有第 2 階段的那份程式上重跑了 `test_all.sh`。它用自己的建置 volume，從頭建置：`-Werror` 無警告，ctest 177/177，editor unit 153，viewer unit 29。
    - detect-changes（`--scope staged`）：23 個檔案、41 個符號、168 條流程，risk critical。GitNexus 的索引建自工作目錄，裡面也有第 4 階段的改動，所以 `graph_editor.ts` 的 hunk 會對到別的方法的行數。
- 2026-11-28 第 4 階段完成並提交（緊接在第 2 階段的 `9b39255` 之後）：
  - 做的順序：先分資料夾，再做契約測試，再拆 `main.tsx`，最後抽出 `CanvasSession`。契約測試要引用的檔案會跟著搬，所以資料夾先分。
  - **4.1 `editor/shared/`**
    - 規則：`src/` 在 extension host 裡跑，`webview/` 在頁面裡跑，`shared/` 兩邊都跑。`src` 和 `webview` 互不引用；`shared` 只引用自己和 `yaml`，不引用 `vscode` 或 `node:` 模組。
    - 計畫原本只寫「`src` 不再引用 `webview`」。這裡做的是兩個方向都不引用：如果 `webview` 還能引用 `src`，`shared/` 就沒有存在的理由。
    - 每個模組放在用到它的那一邊：
      - 移到 `shared/`（兩邊都用）：`protocol`、`tree_protocol`、`live_stats`、`tree_live`、`tree_data`、`pending_view`。
      - 移到 `webview/`（只有頁面用）：`sim_bind`、`edge_focus`、`tree_layout`。`sim_bind` 原本就是 `src` 唯一引用 `webview` 的地方（`LOOP_ID`）。
      - 新增 `shared/tree_info.ts`：`fw check --json` 的 `trees`（`TreeInfo` 等，原在 `check.ts`）。
      - 新增 `shared/tree_inputs.ts`：樹輸入的模式與佇列的策略（原在 `tree_header.ts`；頁面列出它們，`tree_header.ts` 的提問也用它們）。
      - 移進 `shared/protocol.ts` 的型別：`Positions`（原在 `layout.ts`）、`CrashRecord`（原在 `agent_client.ts`）、`FileTap` 與 `FileTapKind`（原在 `graph_edits.ts`）。
    - 新增 `CanvasToPage`：兩種頁面都會收到的三種訊息（`status`、`editResult`、`probe`），在 `shared/protocol.ts` 只定義一次，`ToWebview` 與 `ToTreeWebview` 都由它組成。
    - 新的 unit 測試會檢查引用方向，也掃描子資料夾。5 種故意寫錯的引用都會讓它失敗。
    - 執行的程式沒有改。型別的寫法改了兩處：
      - `tree_inputs.ts` 的選項不再引用 `new_block.ts` 的 `Choice`，直接寫出 `{ value, label, description }`；
      - `ToWebview` 與 `ToTreeWebview` 改由 `CanvasToPage` 組成。
  - **4.2 規則的契約測試**
    - `tests/fixtures/rules/`：
      - `groups.yaml` 13 個案例、`regroup.yaml` 3 個（已有群組時，新群組與改成員）、`bindings.yaml` 9 個，共 25 個。
      - `README.md` 說明案例的寫法和兩邊怎麼跑。
      - `rover/robot.yaml` 是綁定案例用的機器人。
      - `fw.json` 由 fw 產生：測試套件的 manifest，以及每張圖的 `fw check --json` 的 `sim` 與 `robots`。
    - 一個案例是對圖的一個改動：
      - 新群組（`group`，可加 `name`）；
      - 改某個群組的成員（`own`）；
      - 或設定一個 block 的整份 `sim:`（`bind`）。
      - 再加上預期結論 `ok` 或 `refused`。`refused` 的案例另外寫出兩邊訊息各自的一段（`fw:`、`editor:`），確認兩邊拒絕的是同一個原因，不只是剛好都拒絕。
    - `tests/rules_pkg/`：15 個 block，每個規則都有對應的 block。用 `fw_add_blocks()` 建置，帶 ROS（綁定需要 `.msg` 形式）。
    - C++ 這邊是新 ctest `rules`（`tests/check_rules.py`）：
      - 安裝套件後，照編輯器的方式跑 `fw check --json`（兩個 target）。
      - 比較改動前後：多出錯誤就是 `refused`，而且新錯誤裡要有 `fw:` 那一段。
      - 也檢查 `fw.json` 還是 fw 現在會產生的內容。`--write` 會重新產生它。
    - TS 這邊是 `editor/test/unit_rules.ts`：用 `fw.json` 與 `parseGraph` 建出畫布上的圖，再跑 `groupProblem` / `groupNameProblem` / `bindProblem`。
    - 結果：25 個案例兩邊一致，沒有找到 C++ 與 TS 不一致的地方。
    - 測試本身的驗證：
      - TS 這邊 7 種故意弄壞的版本都失敗：改預期、改訊息片段、拿掉緊急輸入的例外、拿掉 CALLS 規則、拿掉方向規則、拿掉型別規則、`fw.json` 少一張圖。
      - C++ 這邊 5 種都失敗：在 fixture 的副本上改預期與訊息片段，以及 `fw.json` 的 manifest 與 fw 不同。
  - **4.3 拆分 `main.tsx`**
    - `main.tsx` 從 2263 行減為 144 行，只剩頁面本身（`App` 與啟動）。其餘拆成 `webview/graph/` 底下 10 個檔：
      - `host.ts`：頁面對 extension 的唯一連線。
      - `model.ts`：節點與框的型別、id、尺寸。
      - `contexts.ts`：fw check 的標記與 React context。
      - `layout.ts`：從圖到節點、框、線。
      - `nodes.tsx`：block、群組、資源、URI、box 與群組的框。
      - `world.tsx`：robot 節點。
      - `details.tsx`：細節面板。
      - `panels.tsx`：問題、crash、參數、Run 與 target 等面板。
      - `canvas.tsx`：畫布。
      - `palette.tsx`：palette。
    - 用腳本拆：
      - 每個頂層敘述照它所在的行數範圍分到一個檔，保持原本的順序，連同上方與行尾的註解一起搬。
      - 每個檔需要的 import 和 export 由 TypeScript 的 type checker 算出來。
      - 模組之間沒有循環引用。`canvasMiddle` 只有 Canvas 指定它、palette 只讀它，所以它和 Canvas 放在一起，不需要另寫 setter。
    - 驗證拆分：
      - 新舊兩邊各自解析出頂層敘述，拿掉 `export` 後比對：148 條全部到位，沒有多也沒有少，每個檔裡的順序與原本相同。
      - bundle 從 2030133 bytes 變成 2030319 bytes，差別來自模組的順序與縮短後的名稱；CSS 完全相同。
      - 模組的求值順序變了：各模組的頂層程式碼先跑，`main.tsx` 本身最後跑。這看不出差別，因為頂層只有常數、context、`acquireVsCodeApi()` 與 CSP 的監聽，頁面在最後才 render。
  - **4.4 `CanvasSession`**（`src/canvas_session.ts`）
    - `GraphSession` 與 `TreeSession` 共有的部分搬進這個基底類別：
      - 欄位：`cspViolations`、`panels`、`status`、`debounce`、`running`、`loading`、`manifestTimer`、`manifest`、`manifestFailure`、`probes`。
      - 測試代為回答的提問：`tell`、`pick`、`pickType`、`confirmBuild`、`build`。
      - `besideOf` / `besideColumn`、`post`、`setStatus`、`probePage` / `answered`、`edit`、`dispose` 共同的部分。
      - layout 檔：讀取、外部修改的監看、存檔時清掉多餘的項目、`fixPositions`、`placeNew`、`moved`、`autoLayout`、`keepLayout`。
    - 子類別補上自己的部分：
      - `reparse`、`positionsNow`、`edgesNow`。
      - 樹改寫 `layoutId`（畫布上的 id 對到 layout 檔的 id）。
      - 圖改寫 `pruneExposed`（群組收合節點上顯示的埠）。
    - 建構式參數 `exposedPorts`：圖的 layout 檔記錄收合節點顯示的埠，樹的不記錄，和原本一樣。
    - 兩邊不同的部分留在子類別：建構式的其他內容、`attach` 的訊息分派、`documentChanged`、`setupChanged`、`check`、`loadProject`、`probe` 要選哪個分頁、`openFile`、`ask`。
    - 設計上要注意的一點：tsconfig 的 target 是 ES2022，class field 用 define 語意，子類別的欄位在基底的建構式跑完之後才設定。所以基底的建構式不呼叫任何子類別會覆寫的方法；子類別的建構式在最後才 `reparse` 並開始載入，和原本相同。
    - `graph_editor.ts` 從 2172 行減為 2016 行，`tree_editor.ts` 從 1398 行減為 1245 行，`canvas_session.ts` 是 236 行。
    - 唯一的差別：`dispose` 裡各項清理的先後順序。每一步都是同步的，彼此互不相關。
  - 行為變更：`bindProblem` 對 algorithm 的訊息原本寫成「gain is a algorithm」，改成「an」。這是契約測試時發現的，使用者決定要改（「correct "gain is a algorithm"」）。`bindings.yaml` 的案例現在連這段文字一起比對。
  - 空的群組：
    - 一開始回報成「`groupProblem` 拒絕空群組，fw check 卻接受 `blocks: []`」。這是錯的：當時只看了 `check_groups`，沒看 graph file 的解析器。
    - 使用者要 fw check 也拒絕時再查，發現 graph file 的解析器本來就會報「group '…' needs blocks: the devices and blocks it runs」，所以 fw check 不用改。
    - `check_groups` 裡的 `!gr.blocks.empty()` 是給另一種情況用的：sim target 把群組的 block 都拿掉了（block 有 `targets: [real]`），這時群組沒有東西要跑，不是錯誤。
    - `groups.yaml` 加了空群組的案例，兩邊都拒絕，並比對兩邊的訊息。
  - 其他跟著改的：框架計畫 README 的目錄表與 04-13 的檔案清單，註記了新的路徑。
  - 驗證（R3）：
    - `test_all.sh` 全過：`-Werror` 建置無警告，ctest 178/178（多了 `rules`），editor unit 158（多了資料夾的檢查與契約測試 4 項），viewer unit 29。
    - 提交前，「an algorithm」與空群組的案例改完之後，在這份程式上重跑了 `test_all.sh --e2e`。全過：ctest 178/178，editor unit 158，viewer unit 29，editor e2e 10，viewer e2e 1。
    - VS Code 裡（`test_editor.sh`）跑了兩次，editor e2e 10、viewer e2e 1 都通過：
      - 分資料夾、契約測試與拆分 `main.tsx` 之後；
      - 抽出 `CanvasSession` 之後。
    - `test_editor.sh --all` 另外跑了 VS Code 裡的 suite（`test_all.sh --e2e` 不跑它們）：editor suite 92、viewer suite 8 都通過。`GraphSession` 與 `TreeSession` 的大部分行為在這些 suite 裡。
    - 截圖腳本（`docs/tours/canvas.mjs`、`trees.mjs`）建置的兩個 bundle 照樣建得起來；它們用的頁面入口沒有變。
    - `check_rules.py --write` 在容器裡以 root 寫出的 `fw.json`，擁有者是原始碼的擁有者，內容和提交的一樣。
    - 沒有驗證的：macOS、TSan、真的 Isaac。這個階段沒有動到它們用的程式。
  - 規則檢查：
    - R1：沒有行為變更。差別只有 `dispose` 的清理順序和頁面模組的求值順序，兩者都看不出來。
    - R2：`fw check --json`、`fw sim world --json`、launch 檔與 `/fw_sim/*` 都沒有動。編輯器傳給頁面的訊息也沒有變，只是型別的寫法改了。
    - R3：見上。
    - R4：
      - 群組與綁定的規則：C++ 與 TS 由 `rules` 和 `unit_rules.ts` 用同一組案例比對。
      - 兩種頁面共有的訊息只在 `CanvasToPage` 定義一次。
      - 資料夾的引用方向由 unit 測試檢查。
    - R5：
      - impact：
        - 搬移的型別與函式：`CrashRecord` HIGH、`Positions` CRITICAL、`TreeInfo` MEDIUM；`FileTap`、`FileTapKind`、`bindProblem`、`groupProblem` LOW；`LOOP_ID` UNKNOWN（grep：`sim_bind`、`group_view`、`main.tsx`）。
        - 兩個 session 與 `besideOf`：`GraphSession` HIGH、`TreeSession` LOW、`besideOf` CRITICAL。
        - `main.tsx` 的元件：`Canvas`、`App`、`Details` LOW，`Block` HIGH（`Block` 是常見的名字）。
      - 這些都只換了位置，函式本體沒有改；漏改的引用由 typecheck 抓到。`besideOf` 實際的呼叫者只有兩個 `besideColumn`（grep）。
    - R6：沒有改設計規則。
  - detect-changes（先 `analyze --index-only`）：
    - 相對 HEAD（`--scope all`，第 2、4 階段合計）：56 個檔案、49 個符號、182 條流程，risk critical。
    - 只看第 4 階段（`--scope compare`，基準是第 2 階段的快照）：46 個檔案、43 個符號、168 條流程，risk critical。
    - 新檔案還沒進 git，不在 diff 裡。文字輸出只列出前 15 個符號與前 10 條流程。
    - 流程大多標成 refactor 計畫或 isaac-sim 計畫的章節名稱變了，那是文件的章節和程式裡同名的東西混在一起。真正的程式流程是 `GraphSession` 的建構式與 `reparse`。
- 2026-11-30 第 5 階段完成並提交。`feat/sim` 已經合併進 main（`0724785`），所以在 main 上開分支 `refactor/split-big-files` 做。
  - **5.1 `container.cpp`**（7680 行）：
    - `container_core.hpp`（1484 行）：執行期的型別、`PendingCall`、`DeferredReply`、`detail::FileAccess`，以及 `Container::Core` 的宣告。欄位與巢狀型別照原樣留著；方法只留宣告，順序和原本相同。
      - 原本的匿名 namespace 改成 `fw::internal::rt`，再加一行 using-directive，查名的結果和匿名 namespace 時相同。改成具名的，是因為 Core 有外部連結，多個檔共用時，它的成員不能是匿名 namespace 的型別（ODR）。
      - `ns`、`ms_text` 與 `in_parallel` 加上 `inline`，所有檔共用同一份。`in_parallel` 是 thread_local，必須只有一個。
    - 方法本體連同上方緊貼的註解，依 Core 原有的段落分到 11 個檔：
      - `container_schedule.cpp`：scheduling、shared resources
      - `container_trees.cpp`：behavior blocks
      - `container_calls.cpp`：call connections
      - `container_eos.cpp`：EOS
      - `container_errors.cpp`：on_error、automatic health
      - `container_sync.cpp`：sync groups
      - `container_taps.cpp`：tap 的 run information、taps、resource taps
      - `container_threads.cpp`：threads、timers and blocking detection
      - `container_lifecycle.cpp`：lifecycle callbacks、drivers
      - `container_groups.cpp`：control-loop groups
      - `container_build.cpp`：building the runtime
    - 標頭裡每個段落的標題行寫出它的檔名。
    - `container.cpp`（1550 行）只留 `Container` 本身，加上 Core 第一個段落之前的 4 個輔助函式。
    - 巢狀類別（`InvCtx`、`TreeHostImpl`、`DriverCtx`、`PluginCtx` 等）連同本體留在標頭：只搬方法本體，型別一個都沒動。
    - 用腳本拆：以 libclang 讀 AST，取得每個方法的確切範圍，只做必要的改寫：
      - 名稱前加上 `Container::Core::`；
      - 回傳型別若是巢狀型別，也加上 `Container::Core::`；
      - 定義上拿掉 `static`、`override` 與預設參數。
    - 驗證拆分：另一支腳本只看兩邊的解析結果，不用拆分腳本的資料。它檢查：
      - 178 個方法各有一個定義，本體的 token 與型別都相同；
      - Core 的 303 個成員順序相同，欄位與型別的 token 也相同；
      - 原本匿名 namespace 的內容只多了那 3 個 `inline`；
      - `Container` 那部分逐字相同；
      - 每一行註解都還在。
      - 9 種故意弄壞的版本都被它抓到。
    - `libfw_core.so` 的 text 從 2.17 MB 變成 2.38 MB（+10%）：原本在同一檔、可以 inline 的方法，現在跨檔呼叫，各有一份。
  - **5.2 lockstep 的等待改由 Container 通知**（`sim_world.cpp` 原本是 1 ms 的 cv 逾時、200 µs 的 sleep，以及每 10 圈的 `clock_changed()`）：
    - 新增 `Container::wait_for_change(ready, until)` 與 `wake_waiter()`。等待的一方只有一個（stepping 執行緒）。它用 `internal::Wake`（`wake.hpp`，tap 執行緒原本就用它）：送出的一方不拿鎖也不等，所以任何優先權的 worker 都能呼叫（§5）。
    - `ready()` 讀的東西一改變，就呼叫 `Core::changed()`：
      - `flow_counts()` 的每個計數：`push_ros`、`push_remote`、`note_ros_in`、`note_ros_out`、`note_remote`（在 return 時，用一個 guard）、`send_ros`、`send_remote`；
      - `settled()` 讀的：outstanding 歸零（`finished_one`）、tap 佇列清空、timer 看過 PERIOD（`ticks_seen_ns`）、群組跑完到現在為止的週期（`seen_ns`）、群組結束；
      - `activate`、`deactivate` 的每個 return（狀態設好之後）。
    - SimWorld 的三段等待都改用它：
      - 下一步，或已經 done、而跨邊界的計數變了、框又 settled 時：`on_step` 與 `stop_lockstep` 會叫醒它；另有 100 ms 的後備，只為了萬一有沒通知到的改變，不會讓世界一直等。
      - 這一步的資料到齊：只有 step_timeout 一個期限。
      - 框 settled：每 2 ms 沒有結果就 `clock_changed()` 一次，和原本 10 圈 × 200 µs 相同。這一處讀程式時找不到會漏掉的喚醒（timer 靠 `timer_kick`，群組靠 `wakes`，都在鎖內），但保留它，行為才相同（R1）。
    - 外層等待的條件多了一項：那一步的 epoch 要是目前的。原本遇到舊 epoch 的 step 時，1 ms 的 cv 會立刻回傳而空轉；現在不會。這一點只少了空轉，判斷結果相同。
    - 剩下的 `sleep_for` 只有一處：第一步之前等世界的 publisher 出現（`count_publishers`）。那是 ROS graph，不是 Container 的狀態，而且一次執行只做一次。
    - 新的 unit 測試 `wait_for_change_wakes`（`test_container.cpp`）：框做完工作時、`wake_waiter()` 時都會叫醒它，條件不成立時在期限回傳 false。
  - **5.3 `fw.cpp`**（3370 行）：一個指令一個檔，`fw/tools/fw/` 底下 17 個 .cpp 和 `cli.hpp`。
    - 指令各一檔：`check`、`launch`、`manifest`、`new`（含 `skill`）、`types`、`bt`、`data`、`params`、`docs`、`robots`、`sim_world`；`main.cpp` 是 `main` 與 `usage`。
    - `scaffold` 分成四個檔：
      - `scaffold.cpp`：block；
      - `scaffold_struct.cpp`：params、type；
      - `scaffold_adapter.cpp`：adapter；
      - `scaffold_build.cpp`：改 CMakeLists.txt 與 package.xml。
    - `cli.cpp` 放幾個指令共用的輔助函式：`print_all`、`project_root_from`、`agent_request`、`where_of`。
    - `cli.hpp`：別的檔用到的宣告（41 項），照 `fw.cpp` 原本的順序排，每組標明定義在哪個檔；共用的 struct 定義在這裡。哪些算共用，由 AST 的引用分析算出；共用的函式用到的型別，也算共用。
    - 原本的匿名 namespace 改成全域的 `namespace fw_cli`，各檔自己用的放在 `fw_cli` 裡的匿名 namespace。查名經過的外層 scope 和原本相同（只有全域）；改成 `fw::cli` 的話，未限定的名稱可能先找到 `fw::` 裡同名的東西。
    - `fw.cpp` 開頭依指令寫的說明，搬到各指令檔的開頭。
    - ROS 的 include 只放在 `main.cpp` 與 `sim_world.cpp`。
    - 驗證拆分（同樣是只看兩邊解析結果的腳本）：
      - 79 個函式的本體 token 與型別相同；
      - 本體裡 20812 個名稱，每個解析到的東西都和原本相同（搬動過的宣告比對時不看 namespace）；
      - struct、別名與 using 宣告的 token 相同，每行註解都在。
      - 5 種故意弄壞的版本都被它抓到，包括一個沒有編譯錯誤、卻讓 `kill` 改指到別處的遮蔽。
    - **範本在建置時嵌入**：
      - `fw new` 的 10 個範本改成 `fw/tools/templates/new/<檔名>.in`，內容和原本的字串逐 byte 相同。
      - CMake 的 `fw_embed()` 把每個檔寫成 `fw_generated/<名稱>.inc`，和 `claude_skill.md` 原本的做法相同（skill 也改用它）。
      - 加上 `.in`，是為了不讓 colcon 把 `package.xml` 當成一個套件，也不讓 IDE 去編譯範本裡的 `.cpp`。
      - `fw scaffold` 產生的程式碼由程式依選項組出來，不是固定的範本，留在程式裡。
    - `check_commands_doc.py` 改讀 `tools/fw/*.cpp`；`check_fw_scaffold.py` 只改了註解。
    - 新舊兩個 `fw` 執行檔在同一個資料夾跑同一串指令（`compare_fw.sh`，36 個指令），輸出、結束碼與寫出的 30 個檔都相同：
      - usage、`fw new`；
      - 17 種 `fw scaffold`：block 的各種 kind、params、type、type --to、adapter，以及錯誤的用法；
      - `fw types`、`fw check`、`fw launch --no-run`、`fw docs`、`fw robots root --json`、`fw skill --update`；
      - 各指令錯誤的用法。
  - **5.4 `build_effector` 改名為 `build_actuator`**：
    - GitNexus 的 rename（以 MCP 的 stdio 呼叫，先 dry run）用不了：兩個候選的 uid、種類與路徑都是空的，指定檔案後又回「找不到」。
    - 所以照 grep 找到的 3 處（宣告、定義、唯一的呼叫）手改，編譯器確認沒有遺漏。
  - 行為變更：沒有。
    - lockstep 只有等待的方式變了，判斷相同：通知一到就看，不再每 200 µs 看一次；外層不再空轉。
    - `fw` 的輸出與寫出的檔，用上面的比對確認相同。
  - 跟著改的：框架計畫 README 的檔案表、§0.6 與 06-reviews 的 M1（原本因為 `.inl` 不在 GitNexus 的索引裡而不拆；這次拆成 `.cpp`，都在索引內）。
  - 驗證（R3）：
    - 只拆 container 時（還沒改 lockstep 與 `fw.cpp`），`test_all.sh` 全過：`-Werror` 建置無警告，ctest 178/178，editor unit 163，viewer unit 29。
    - 全部改完，`test_all.sh` 全過：`-Werror` 無警告，ctest 178/178（`container` 多了 `wait_for_change_wakes`），editor unit 163，viewer unit 29。
      - `fw_sim_lockstep`（兩個框、跨框指令、device bridge、兩次結果相同、reset、遺失的訊息）通過，耗時 40.0 s，原本 39.7 s。
      - 這個測試在正常執行時不容許出現 "did not arrive"，所以若有通知沒送到，資料那一段會等滿 step_timeout 而失敗。
    - `isaac_smoke.sh <stage> --mock`（測試的 volume，ROS_DOMAIN_ID 93）：
      - s3、s5、s6、s7 都通過；
      - s7 是 lockstep 6001 步，兩個 epoch 的指令一步一步相同。
    - editor e2e（`test_editor.sh`，因為產生 `fw check --json` 等輸出的程式搬了位置）：editor 14、viewer 1 都通過。
    - bench（`bench_hot`、`bench_fusion`，Release；main 的建置與最終的建置在同一台機器上交替跑：allocs 與 fusion 各 3 次，eos 與 idle 各 2 次）：
      - 每次呼叫的配置次數相同：6.25 / 6.25 / 13.25。
      - eos 的吞吐量（5 次中最好的）多在 ±7% 以內，快慢都有。
      - idle 一樣每秒喚醒 1 次。
      - 延遲的 p50 雜訊很大：同一份建置連跑，可以差到一倍。只有 `chain/16` 三次都比 main 慢（+9% 到 +30%），但 `chain/32` 沒有變慢。
      - 結論：看不出一致的變慢，但幾個百分點的差異排除不了。若要再確認，可以試 LTO，或把熱路徑放回同一檔。
    - 沒有驗證的：真的 Isaac、macOS、TSan。
  - 規則檢查：
    - R1：沒有行為變更，見上。
    - R2：`fw check --json`、`fw sim world --json`、launch 檔與 `/fw_sim/*` 都沒有改。`fw` 的輸出由比對確認，lockstep 送給世界的訊息也沒有改。
    - R3：見上。
    - R4：範本只有一份，就是 `tools/templates/new` 的檔案；變化的通知只有 `Core::changed()` 一處。
    - R5：
      - impact：`Core` 是 UNKNOWN；`IngressLane` 有 6 個同名的候選，其中一個 CRITICAL；`build_effector` 的路徑被標成 `host.ts`（索引的錯）。
      - 以 grep 確認：`Container::Core` 只在 `container.hpp` 有前置宣告，定義與使用都在 container 的檔裡；`IngressLane` 的公開介面沒有變（`box_node.hpp` 只持有 `shared_ptr`）；`build_effector` 只有一個呼叫者。
      - `wait_for_change` 與 `wake_waiter` 是新加的，呼叫者只有 `sim_world.cpp`。
      - detect-changes 的結果在下一點。
    - R6：沒有改設計規則。
  - 提交（使用者回「Ok」，同意照四項分開提交）：
    - 四個 commit，每個的程式在提交前各自測過。
      - 5.1 `b077af5`：就是只拆 container 時跑過 `test_all.sh` 的那份程式。
      - 5.4 `816f57a` 與 5.2 `e8f81cb`：在另一個 worktree、另一個 volume 各跑一次 `test_all.sh`，都全過（ctest 178/178，editor unit 163，viewer unit 29）。
      - 5.3：最後的那份程式，即上面的驗證。
    - commit 物件先用另一個 index 檔建出，測過才移動分支，所以測的與提交的是同一份程式。
    - 使用者工作目錄裡 `fw/examples/ekf_nav` 的兩個檔（devcontainer.json 的掛載、`nav_live.graph.layout.json`）不在任何 commit 裡。
  - detect-changes（先 `analyze --index-only`）：
    - 全部改動放進 index 之後，以 `--scope staged` 跑：51 個檔、1257 個符號、22 條流程，risk critical。
    - 只有符號的列表被截斷（listing capped），數目與 risk 涵蓋全部。
    - 在這之前，新檔還沒進 git，`--scope all` 看不到它們，只報 12 個檔、risk low；那個數字不能當成沒有影響。
    - critical 是因為 `Container::Core` 與 `fw.cpp` 的程式全部換了位置。22 條流程都落在搬過的程式上：
      - 18 條在 `fw` 的 scaffold、check、manifest、adapter、types；
      - 4 條是 `sync_match.hpp` 的 `exact_complete` 呼叫 `Core::sync_match` 的 `count` / `stamp` lambda。
    - 這兩部分都由上面的拆分檢查（本體 token 相同、名稱解析相同）、新舊 `fw` 的比對與測試確認。

## 6. 其他 repo 要跟著改

### fw_sim（舊寫法 `sim: { robot, instance }` 移除，Q1）

這個 repo 不改 fw_sim，由 fw_sim 那邊改。改之前，照著 fw_sim 文件寫的圖，在 `fw check` 會直接報錯（訊息會寫出 `robots:` 該怎麼寫）；不只是過時。

以下是 2026-11-28 在 fw_sim `d17b3a3` 上找到的位置：

- [x] `docs/quickstart.md:93`「在 fw 那邊連進來」：
  - `sim: { robot: rover }` 改成 `robots:` 加上 `rover: { kind: rover }`（`kind` 是 robot.yaml 的 `name`）。
  - 下一段的「有好幾台時，要再加上 `instance: r1`」，改成寫在同一項裡：`rover: { kind: rover, instance: r1 }`。
- [x] `docs/quickstart.md:109`「lockstep」：`sim: { robot: rover, mode: lockstep }` 改成上面的 `robots:` 加上 `sim: { mode: lockstep }`。
- [x] `extension/src/extension.ts:137`（匯入第二台同種機器人時的確認訊息）：`with sim: { instance: ${ns} }` 改成 `with robots: <name>: { kind: ${robot.name}, instance: ${ns} }`。後半的 `or fw launch --instance ${ns}` 不變。
- [x] `docs/plans/2026-11-26-plan-fw-sim.md:194`「重新連線要靠的名字」：比對的方式不變，只是寫法換了：
  - `robots:` 那一項的 `kind` 比對 `/fw_sim/world` 的 `instances[].robot`，也就是 robot.yaml 的 `name`。
  - `instance` 比對 ns。
  - 這裡要註明 fw 那邊的寫法已經改了。

協定（`/fw_sim/*`）與 robot.yaml 的格式都沒有變，fw_sim 的程式不用改，只有上面的文字要改。

2026-11-28 照使用者的要求，在 fw_sim repo 放了一份給 fw_sim 那邊看的同一份清單：`docs/plans/2026-11-28-plan-fw-robots.md`。內容有 fw 改了什麼、要改的四處各要改成什麼、不用改的部分，以及改完怎麼確認。只加了這個檔案，沒有提交，也沒有改 fw_sim 的其他檔案。fw_sim 改完後，在上面的清單打勾。

2026-11-28 fw_sim（fw-sim-30）回報四處都改好了（在 fw_sim 那邊，還沒提交），已打勾。它也在 fw `6ee1de9` 上用真的 Isaac 6.1 跑了 isaac_smoke，s5 與 s7 都通過：s5 走到 0.981 m；s7 是 lockstep、兩個 epoch，結果相同。這是 85fe765 之後第一次用真的 Isaac 驗證。fw_sim 也依 `21ff02e` 拿掉了 `fwSim.sensorQos`，所有資料 topic 一律 reliable。

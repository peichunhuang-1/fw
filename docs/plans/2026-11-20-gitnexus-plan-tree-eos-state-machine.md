# GitNexus Engineering Plan — 樹的 EOS 狀態機

> Task: 行為樹 block 讀資源 R、經 trigger 餵給寫 R 的 block，job 模式永不 EOS（issue_report.md，2026-11-20 移到 `docs/plans/issues/2026-11-20-tree-eos-reader-hang.md`）。以樹自己的 EOS 狀態機與一份 validate / container 共用的輸出摘要根治，不在舊框架上打補丁。
> Evidence verified at commit 0d2e6e647e97c6b539d60868282007d3d07ae077（branch `fix/tree-eos-rule`）；GitNexus index refreshed this session（--index-only，15,940 nodes），PDG layer 未建。
> Evidence provenance schema 2; global dirty digest 4116e0f6b86662d70421795ddb56bf22826f8a81dafde1a94f24902a00f5c91d; cited-path manifest 12 sorted entries; exact generated plan path excluded.

## 1. Objective

- 報告裡的三張圖（hang / control_write / control_algorithm）在 job 模式都能結束，讀取葉節點維持 `read`，`policy: versioned` 不受影響。
- 從外部看，樹是一個 block，它的結束只取決於兩件事：外部能結束，樹本身能結束。樹本身的結束由樹自己的狀態機決定。
- validate（`fw check`）與 container（執行期）都讀同一份「哪些輸出可能在 halt 時送出」的摘要，兩邊的模型一致。
- 已定的決策：
  - (1) Halting 不等資源：`halted` 可能看到舊值，只有樹的結束等它讀的資源。
  - (2) Draining 照舊直接 halt，不改成 tick 到完成。

## 2. Current Behaviour

執行期 `eval_block` 對樹的處理順序如下 [verified]（`fw/src/container.cpp:2473-2649`）：

1. 所有 unit（desc 的 `tick(<input>)` data handler）都已 done，把 `bt->ending` 設為 true（2604-2607）。
2. 依序套用 sources rule、`running > 0` 和 `restart` 這三道關卡（2608-2612）。
3. 取消 framework tick、計時器和 wake 輸入（2613-2623）。
4. **reader rule：等它讀的 R 結束**（2625-2626）。
5. 處理 blocked items，然後呼叫 `begin_finish`。對樹來說，這一步會送出一個 `eos_finish` 的 halt Work（2419-2426）。
6. halt 回來後走 `eos_block_done` → `end_block` → 結束**所有**輸出（2275-2284、2462-2469）。

輸出必須等「所有 emitter 都是 unit 而且已 done」才會結束（2589-2600）。`build_tree` 讓非 unit 的 `tick(framework)` emit 全部輸出（5089-5091），所以樹的輸出只會在 block 結束時才結束，也就是排在第 4 步的 reader 等待之後。於是形成循環：

> a.m 等 a 結束 → a 結束等 R → R 結束等 b（寫入者，2477）→ b 結束等它的 trigger 輸入 a.m

靜態模型 `build_wait_graph`（`fw/src/validate.cpp:328-472`）用的是 tree_check 產生的 descriptor：data-kind 的 `tick(x)` 都 emit 全部輸出（`fw/src/tree_check.cpp:797-813`），所以「輸出等 tick handler」，沒有循環，`fw check` 回報 ok [verified]。**兩個模型不一致，這就是 bug 本身。**

## 3. Relevant Architecture

- **EOS 等待圖**（§4.3 R6）：節點是 handler、call、output 和 block end。resource 隨最後一個寫入者結束（§4.4）。reader 的 end 等 resource 的 end（validate 451-453，container 2625）。
- **樹的執行期**（§4.13）：`BehaviorRt` 持有 `fw_h`、`ending`、`period`、`extra`（wake/framework 的 `bt_tick` handler，不是 unit）和 `exec`。`tree_run`（1667）在 `w.eos_finish || w.halt_tree` 時呼叫 `exec->halt`，其他情況呼叫 `exec->tick`。
- **halt 會送出的輸出**：`halt_child` 只對 RUNNING 的節點呼叫 `halt_node`（`fw/src/bt_exec.cpp:239-242`）。leaf 是 stateful、狀態為 RUNNING、而且有 halted handler 時，才會呼叫 `call(halted)` 再 `store`（291-299）。`store` 寫入 `out_slots[o]`，以及 inout 對應的 `in_slots[input]`（832-842）。`write` 遇到 `slots[slot].output != kNoSlot` 時才 emit（141-146）。`halt` 不會送出 `status`，`status` 只在 tick 完成時送出（172）。
- **TreePlan** 在兩邊都拿得到：validate 從 `g.blocks[b].plan` 取得（1575 已在用），container 從 `build_tree` 的 `spec.plan` 取得 [verified]。

## 4. GitNexus Findings

| impact（upstream） | d=1 | risk | 備註 |
| --- | --- | --- | --- |
| `eval_block` | `eval_all` | LOW | 0 processes |
| `begin_finish` | `eval_block` | LOW | 屬於 process「Eval_block → Push」 |
| `build_tree` | `build`（Core） | LOW | 屬於 process「Build → Emit」 |
| `tree_run` | 1 個（run/execute 路徑） | LOW | 屬於 2 個 process |
| `build_wait_graph` | ambiguous：validate.cpp 定義 LOW（d=1 為 `validate` 1513 的呼叫點），model.hpp 宣告 UNKNOWN | — | 宣告本身沒有 caller；用 grep 確認唯一的呼叫點是 `fw/src/validate.cpp:1513` [verified] |

- 相關的 symbol：`find_wait_cycle`（499）、`find_wait_never`（475），以及 validate 1551、1570 的使用點。另外有 `end_output`（2253）、`end_block`（2275）、`eos_block_done`（2462）、`TreeHostImpl::emit`（1558）。
- 相關的測試：
  - `fw/tests/test_behavior.cpp:465` `eos_runs_queued_ticks_then_halts`：halted 的輸出必須在結束前送到 sink。
  - `fw/tests/test_eos.cpp` 的 R6 案例。
  - `fw/tests/test_resources.cpp`：R6 與資源相關的案例。
  - `fw/tests/test_eos_fuzz.cpp`：會生成樹（第 6 行註解）。

## 5. Statement-Level PDG Findings

PDG layer 未建（index 沒有 `--pdg`）。這次是架構變更，關鍵的分支都已經人工讀過原始碼（§2）。以下是由原始碼推導出的順序約束，不是 PDG 的邊：

- C1：樹的 Draining 完成 ⇔ `all_units && running == 0 && restart == none`，而且 tick、計時器和 wake 都已取消（2604-2623）。這之後不會再有 tick 被 claim：`claim_inner` 在 `ending` 時拒絕（1007），tree_run 在 `ending` 時不再 request（1727）。
- C2：Draining 完成後，`exec` 不會再被其他 worker 觸碰（`running == 0`，而且 ask_tree 要在 b.mu 下取得 running），所以可以在 b.mu 下讀 `exec->root_running_since_tick()` [inferred]。
- C3：halt 只可能送出 H 中的輸出（見 §6 S1），不會送出 `status`。

## 6. Proposed Changes

### S1 — 共用摘要（新檔 `fw/src/tree_eos.hpp`）

```cpp
// Per output of a behavior block: whether a halt can send it (ON_HALTED's EMITS and InOut ports, through
// their keys). Both validate (R6) and the container read it, so `fw check` and the runtime agree (§4.13).
std::vector<char> tree_halt_outputs(const TreePlan& plan, std::size_t n_outputs);
```

規則：
- 掃過 `plan.nodes` 中 `kind == leaf`、`desc->bt_kind == stateful`、而且 handler 裡有 `kind == HandlerKind::bt_halted` 的節點。
  - 對 `hd.emits` 中的每個 o：取 `slot = out_slots[o]`，若 `slot != kNoSlot` 且 `slots[slot].output != kNoSlot`，把那個 output 標進 H。
  - 對 `hd.uses` 中 `desc->inputs[u.input].inout` 為 true 的每個 u：取 `in_slots[u.input]`，用同樣的方式標記。
- `status`（最後一個 output）永遠不在 H 裡。
- 實作成 header-only inline，避免動到 link 依賴。

### S2 — validate：`build_wait_graph`（`fw/src/validate.cpp:328`）

只在 `d.kind == behavior && g.blocks[b].plan && !tick_period` 時生效：

- 新增節點 `"<b> (halts)"`，它等待該 block 所有 data handler 節點（也就是 Draining）。**不等資源**，對應決策 1。
- H 中的每個 output，除了原本等 tick handler，再加上等 `(halts)`。
- `end[b]` 加上等 `(halts)`。reader rule 保留原樣（451-453）。
- **不加條件邊和 warning 層級。** 理由 [inferred]：
  - `(halts)` 只等 tick handler，而 H 中的 output 本來就直接等同一批 tick handler。
  - 所以任何經過 `(halts)` 的循環，都有一個不經過它的無條件版本，而那個版本已經被 R6 判成錯誤。
  - 加了條件邊，warning 也永遠不會觸發，只是死碼。見 §12 Q1。
- `(halts)` 節點的用途是讓 R6 和「ON_EOS is never called」的訊息能把路徑寫清楚。

### S3 — container：樹的 EOS 狀態機

**資料：** `BehaviorRt` 新增兩個欄位。
- `std::vector<char> halt_out`：在 `build_tree` 中用 `tree_halt_outputs` 填入。
- `enum class Eos : uint8_t { active, draining, halting, closed } eos = active`。Ended 就是 `b.ended`。

**`build_tree`（5073）：** `fw.emits` 只放 `halt_out` 為 true 的輸出，取代原本的全部輸出（5089-5091），註解一併更新。

**`eval_block`（2473）：** 對 `b.bt` 改為：

1. **跳過**通用的輸出結束迴圈（2589-2600）。原因是樹的 `tick(x)` 雖然是 unit，但 wake tick 或 framework tick 可能還在跑，不能只因為 units 都 done 就結束輸出。這是之前討論過的偽陰性。
2. 進入 `all_units` 後，`eos = draining; ending = true`（取代 2604-2607，period 照舊直接 return）。
3. 原本的 sources rule、running 和 restart 關卡，以及取消 tick、計時器和 wake 的處理照舊。
4. **Draining 完成**時（`eos == draining`）：
   - 讀 `root_running = exec && exec->root_running_since_tick() != 0`（C2）。
   - 結束 `!(root_running && halt_out[j])` 的每個輸出，`status` 也在其中（`end_output`）。
   - 若 `root_running`：`eos = halting`，post halt Work（新函式 `begin_tree_halt`，內容沿用 2419-2426 的 Work 組法，但改用新的旗標 `w.tree_eos_halt`，不再用 `eos_finish`），然後 return。
   - 否則直接把狀態設為 `eos = closed`。
   - **這一步排在 reader rule 之前**，也就是說 Halting 不等資源（決策 1）。
5. `eos == halting`：return，由 `running > 0` 的關卡擋住。
6. `eos == closed`：照舊走 reader rule、blocked items，再呼叫 `begin_finish`。
7. **`begin_finish`（2409）：** 刪掉樹的分支（2419-2426）。樹沒有 ON_EOS handler，所以 `w` 為空，會直接走到 2458 的 `end_block(b, n)` [verified]。

**halt 完成的路徑**（3576-3616 一帶，`tree_run` 之後的 finish 程式碼）：
- 對 `w.tree_eos_halt`：在 eos_mu 下設定 `eos = closed`，結束 H 中尚未結束的輸出，然後 `eos_dispatch` 並 `eos_eval()`。
- `w.ok == false` 時照舊 `note_failure`，仍然進入 closed，不能卡住。
- 原本 `eos_finish` 在 3576、3596、3614、3616 的分支 [verified]，對 `tree_eos_halt` 要逐一比照處理：
  - 3576：要加入 `take_resources_waiting`。halt 照樣要拿資源鎖，這是鎖等待，不是 EOS 等待。
  - 3596：不扣 `h_running`。
  - 3614：改成 `else if (w.tree_eos_halt) tree_halt_done(b, w.ok, w.error);`，取代 `eos_eval_at`。
  - 3616：可以照常做 eos_check。
- `tree_run` 1682 的判斷改為 `const bool halt = w.eos_finish || w.halt_tree || w.tree_eos_halt;`。

**activate/reset（2773、2851 一帶）：** 第二輪 activate 時把 `eos` 重設為 `active`，比照 `out_ended` 的 fill。

### S4 — FW_EOS_CHECK：輸出結束後不得再送出

在 `TreeHostImpl::emit`（1558）以及一般 handler 的 emit 路徑上：`eos_check` 開啟時，若 `b.out_ended[j]` 已經是 1 就 abort，訊息為「block 'X' sent 'o' after its end」。
- 一般路徑的檢查放在 3578 的 outs 迴圈，樹的檢查放在 `TreeHostImpl::emit`。這兩處都不持有 b.mu [verified 3578-3588；樹那一處 inferred，見 §12 A2]。
- `out_ended` 由 eos_mu 保護，所以只在 eos_check 開啟時短暫取得 eos_mu 來讀。
- 輸出只在「沒有任何 emitter 還能執行」時才會結束，所以檢查和送出之間不存在合法的競態：只要看到 `out_ended`，就是真的違規。

### S5 — 文件

- `fw/docs/concepts/behavior-tree.md`：新增「EOS 之後」一節，說明四個狀態、哪些輸出何時結束，以及 halted 可能看到舊的資源值（決策 1）。
- `fw/docs/concepts/recording.md`：job 模式一節加入「讀資源的樹接寫入者可以結束」，並刪掉報告裡提到的那種繞過方式。
- `fw/docs/reference/errors.md`：只在 R6 的訊息格式變了（出現 `(halts)` 節點）時更新。

## 7. Implementation Sequence

每一步做完後，tree 都應該仍能 build、測試全過。commit 前要跑 `detect-changes --scope all`，結果不能是 partial。

1. **先寫重現測試（預期失敗）**：在 `fw/tests/test_behavior.cpp` 新增 `eos_tree_reads_writer_downstream`（見 §8 T1）。確認它在目前的程式碼上 timeout，這一步不改任何程式碼。
2. **S1 摘要**：新增 `fw/src/tree_eos.hpp`，加上單元測試（§8 T5）。這一步沒有行為變化。
3. **S3 執行期狀態機**：在 `BehaviorRt` 加欄位，修改 `build_tree` 的 emits、`eval_block` 的樹分支、`begin_finish`、`tree_run` 1682 和 finish 路徑，加上 `tree_halt_done`，以及 activate 時的重設。改完後 T1 到 T4 必須通過，`eos_runs_queued_ticks_then_halts` 也不能退步。
   - 風險提示：最容易出錯的是 halt Work 的 `running` 計數，以及 `finishing` 旗標。`ask_tree`（1748）在 `finishing && !ended` 時不會 post 快照。樹處於 Halting 時還沒有 finishing，所以 ask_tree 可能在 halt 之後 post 一個 snapshot Work。這是允許的，因為它不改變狀態，但仍要用 T4 確認 EOS 不會因此卡住。
4. **S2 靜態模型**：修改 `build_wait_graph`，加入 `(halts)` 節點。跑 `test_eos`、`test_resources` 和 `check_fw_check_json.py`。如果現有的 R6 訊息字串改變，要更新對應的測試期望。
5. **S4 檢查**：加上 FW_EOS_CHECK 的「輸出結束後不得再送出」斷言。在 `FW_EOS_CHECK=1` 下跑完整的 `test_behavior`、`test_eos` 和 `test_eos_fuzz`。
6. **大量驗證**：跑 §8 的 V1 到 V4，包括 fuzz 加大迭代、Linux docker 和 TSan。
7. **S5 文件**，最後 merge 回 main（使用者確認後才 merge）。

## 8. Test Strategy

**新增**（`fw/tests/test_behavior.cpp`，沿用 `tree()`、`graph()`、`Box` 和 `wait_until` 等既有 helper）：

- **T1 issue hang**
  - 圖：driver `three` → 樹 a（trigger 輸入，葉節點讀 R，送出 m）→ algorithm b（trigger m，寫 R）。
  - 預期：`eos_done` 在 2 秒內觸發；b 收到 3 筆；a 的葉節點宣告的仍是 `read`。
  - 變化：R 設成 `policy: versioned`，結果相同。
- **T2 issue controls**
  - control_write：葉節點宣告 write，原本就能結束，不能退步。
  - control_algorithm：a 換成 algorithm，原本就能結束，不能退步。
- **T3 wake tick 在 EOS 時還在跑**
  - 圖：wake 輸入由一個很慢的上游送入；trigger 輸入結束時，wake tick 正在執行。
  - 預期：輸出要等那一個 tick 結束後才結束；下游收到那一 tick 送出的值，而且是在輸出結束之前收到。也就是說，FW_EOS_CHECK 下不會觸發 S4 的斷言。
- **T4 EOS 時樹處於 RUNNING**
  - (a) 葉節點的 ON_HALTED EMITS cmd，cmd 沒有接到寫入者。預期：能結束；sink 收到 halted 的值；`status` 和其他輸出在 halt 之前就已結束。
  - (b) cmd 接到 R 的寫入者 w，樹本身也讀 R。預期：能結束。halt 不等 R，所以 cmd 先結束，接著 w 結束、R 結束，最後樹結束。這一案正是決策 1 的證明。
  - (c) 樹在 EOS 時不是 RUNNING（已經 SUCCESS）。預期：所有輸出都在 Draining 時就結束，H 中的輸出也一樣。
- **T5 `tree_halt_outputs`**：stateful 葉節點的 halted EMITS → 經 key 對到 output；inout port 的情況；沒接 key（kNoSlot）的情況；SubTree 的 alias；`status` 永遠不在 H 裡。
- **T6 R6 靜態**：放在 `fw/tests/test_eos.cpp` 或 test_resources 中有 R6 案例的那一個。
  - 樹的 H 輸出經 trigger 回到樹自己的 trigger 輸入，仍判為 R6 錯誤，訊息裡含 `(halts)` 或 tick 節點。
  - T1 那張圖在 `fw check` 下沒有錯誤也沒有 warning。

**既有測試必須維持通過：** `fw/tests/test_behavior.cpp:465` 的四個子案例（halted 的輸出在結束前送達、Delay 被截斷、Repeat(-1) 能結束、period 不結束），以及 test_behavior 第 955 行一帶「EOS 後統計保留最後一輪」。

**驗證：**

- V1：`cmake -S fw -B fw/build -G Ninja && cmake --build fw/build && (cd fw/build && ctest --output-on-failure -R "behavior|eos|resources|bt_")`
- V2：`cd fw/build && FW_EOS_CHECK=1 ctest --output-on-failure -R "behavior|eos"`。另外手動重複跑 `test_eos_fuzz` 至少 50 次，或把迭代數調大，確認不會 flaky。
- V3：Linux 全套：`docker run --rm --cap-add SYS_NICE --ulimit rtprio=99 -v $PWD/fw:/src:ro fw-dev:humble bash /src/docker/test.sh`（`fw/docker/test.sh` 已存在）。
- V4：把 issue_report 的最小重現（三張圖）放進一個 sample workspace，用 `fw run --mode job` 實際跑：hang 要結束，兩個 control 不能退步。
- V5（建議做）：用 TSan build（`.gitignore` 暗示有 `build-tsan`）跑 `test_behavior` 和 `test_eos`。

## 9. Risk and Impact Analysis

- **所有 d=1 dependent 都已納入：**
  - `eval_all` → `eval_block`：語意只在 `b.bt` 分支改變。
  - `eval_block` → `begin_finish`：非樹的路徑不變。
  - `build` → `build_tree`：只改 `fw.emits`。
  - `tree_run` 的唯一 caller（execute 路徑）：只多一個旗標。
  - `validate` → `build_wait_graph`：只對 behavior block 加節點。
  - 全部是 LOW [graph]。
- **最高風險在 eval_block 的樹分支。** 從原本「全部結束」改成兩段結束，可能出現兩種錯誤：
  - 偽陰性：某個輸出提早結束，之後又被送出。S4 的斷言和 T3 用來抓這種情況。
  - 卡死：狀態沒有前進。T4 和 FW_EOS_CHECK 的 idle 稽核（1380）用來抓這種情況。
- **鎖與並行：** halt Work 必須照舊 `++running`，才能讓 claim、ask_tree 和 restart 看到樹正在忙。eval_block 在 b.mu 下讀 `exec` 的狀態，這要依賴 C2 [inferred]，§12 A1 會再確認。
- **相容性：**
  - halted 的輸出現在可能比樹的 end 早結束。對下游而言，這只會讓 EOS 更早到，順序仍然保證「halted 的值在該輸出結束之前送達」。
  - halted 看到的資源可能是舊值（決策 1），要寫進文件。
- **觀測：** BtTrace 和統計不受影響。R6 訊息可能多出 `(halts)`，會影響 JSON 輸出的測試（check_fw_check_json.py）。
- **效能：** 每個樹 block 只在 EOS 時多一次 O(outputs) 的掃描，可以忽略。

## 10. Files Expected to Change

| File | Symbols | Reason |
| ---- | ------- | ------ |
| fw/src/tree_eos.hpp（新） | `tree_halt_outputs` | S1 共用摘要 |
| fw/src/container.cpp | `BehaviorRt`, `Work`, `build_tree`, `eval_block`, `begin_finish`, `tree_run`, finish 迴圈（3570-3618）, 新增 `tree_halt_done`/`begin_tree_halt`, `TreeHostImpl::emit` | S3、S4 |
| fw/src/validate.cpp | `build_wait_graph` | S2 |
| fw/tests/test_behavior.cpp | 新增 T1–T5 | 回歸 |
| fw/tests/test_eos.cpp（或 test_resources.cpp） | T6 | R6 |
| fw/docs/concepts/behavior-tree.md, recording.md, reference/errors.md | — | S5 |

## 11. Reusable Implementation Context

```yaml
implementation_context:
  task_summary: >
    Tree EOS state machine (active→draining→halting→closed→ended) plus a shared per-output
    halt summary H (tree_halt_outputs). Non-H outputs (and status) end once draining is done.
    H outputs end after the halt. The halt does not wait for resources; the tree's end does.
    This fixes the issue_report hang (tree reads R → trigger → writer of R never reaches EOS).
  acceptance_criteria:
    - issue hang graph ends in job mode with the leaf still declaring read (versioned too)
    - control graphs unchanged
    - fw check: no new errors/warnings on the issue graph; R6 still catches real cycles
    - FW_EOS_CHECK: no emit after out_ended; test_eos_fuzz stable
  evidence_provenance: <見下方 JSON，逐字複製自 helper>
  primary_symbols:
    - {symbol: Core::eval_block, file: fw/src/container.cpp, lines: "2473-2649", role: EOS evaluation per block; tree branch rewritten}
    - {symbol: Core::build_tree, file: fw/src/container.cpp, lines: "5073-5101", role: fw tick emits → H only}
    - {symbol: Core::begin_finish, file: fw/src/container.cpp, lines: "2409-2459", role: drop tree halt branch}
    - {symbol: build_wait_graph, file: fw/src/validate.cpp, lines: "328-472", role: add (halts) node}
    - {symbol: Core::tree_run, file: fw/src/container.cpp, lines: "1667-1729", role: halt on new flag}
  related_symbols:
    - {symbol: end_output, relationship: CALLS from eval_block, relevance: ends ports}
    - {symbol: eos_block_done, relationship: model for tree_halt_done, relevance: high}
    - {symbol: TreeExec::halt/halt_child/halt_node/store/write, relationship: defines H, relevance: high}
    - {symbol: TreeHostImpl::emit, relationship: S4 assert site, relevance: medium}
    - {symbol: find_wait_cycle/find_wait_never, relationship: consumers of WaitGraph, relevance: medium}
  execution_path:
    - eval_block: units done → draining (ending) → running==0 → cancel ticks
    - draining done: end non-H outputs (H_dyn = ∅ if root not RUNNING); RUNNING → post halt (no resource wait)
    - halt finishes → tree_halt_done: closed, end H outputs, eos_eval
    - closed → reader rule (resources read ended) → blocked items → begin_finish → end_block
  pdg_constraints: []  # no PDG layer; source-derived constraints C1–C3 are in §5
  architectural_patterns:
    - {pattern: EOS work items, example_location: "fw/src/container.cpp begin_finish 2419-2426", usage_guidance: "++running, running_h=-1, run_start; outstanding.fetch_add; n.posts"}
    - {pattern: post-execution EOS hook, example_location: "fw/src/container.cpp 3614 eos_block_done", usage_guidance: "eos_mu scope, EosNotes, eos_dispatch, eos_eval"}
  files_to_modify: 見 §10
  tests: 見 §8 T1–T6
  verification_commands: 見 §8 V1–V5
  risks:
    - early output end then emit (caught by S4 + T3)
    - stuck in halting (T4, FW_EOS_CHECK idle audit)
    - R6 message text changes break JSON tests
  assumptions: 見 §12 A1–A3
  open_questions: 見 §12 Q1–Q2
  avoid:
    - Do not repeat full repository discovery
    - Do not make the halt wait for resources (decision 1)
    - Do not tick to completion in draining (decision 2)
    - Do not add a reader-upstream-of-writer exception to §4.4
    - Do not end tree outputs from the generic emitter loop (wake/framework ticks may still run)
    - Do not rename symbols with find-and-replace; run impact before each edit
```

evidence_provenance（helper 輸出，逐字）：

```json
{
  "schema_version": 2,
  "head_commit": "0d2e6e647e97c6b539d60868282007d3d07ae077",
  "generated_plan_path": "docs/plans/2026-11-20-gitnexus-plan-tree-eos-state-machine.md",
  "global_dirty_digest": {
    "algorithm": "sha256",
    "canonicalization": "gitnexus-evidence-provenance-v2 NUL-framed UTF-8 records",
    "value": "4116e0f6b86662d70421795ddb56bf22826f8a81dafde1a94f24902a00f5c91d"
  },
  "cited_path_manifest": [
    {
      "path": "fw/docker/test.sh",
      "object_kind": {
        "head": "regular",
        "index": "regular",
        "worktree": "regular",
        "untracked": "absent"
      },
      "state": "clean",
      "rename_from": null,
      "rename_to": null,
      "head_digest": "sha256:d02c87948206c7142a2818fb4a2455c1e8d1229ce7e0c08fc622281131aacd22",
      "index_digest": "sha256:d02c87948206c7142a2818fb4a2455c1e8d1229ce7e0c08fc622281131aacd22",
      "worktree_digest": "sha256:d02c87948206c7142a2818fb4a2455c1e8d1229ce7e0c08fc622281131aacd22",
      "untracked_digest": "absent"
    },
    {
      "path": "fw/src/bt_exec.cpp",
      "object_kind": {
        "head": "regular",
        "index": "regular",
        "worktree": "regular",
        "untracked": "absent"
      },
      "state": "clean",
      "rename_from": null,
      "rename_to": null,
      "head_digest": "sha256:0c2b6c82526aeb2290aea9e96547b02d0332ff8cf0277d1f06ed29fc44b2cb50",
      "index_digest": "sha256:0c2b6c82526aeb2290aea9e96547b02d0332ff8cf0277d1f06ed29fc44b2cb50",
      "worktree_digest": "sha256:0c2b6c82526aeb2290aea9e96547b02d0332ff8cf0277d1f06ed29fc44b2cb50",
      "untracked_digest": "absent"
    },
    {
      "path": "fw/src/bt_exec.hpp",
      "object_kind": {
        "head": "regular",
        "index": "regular",
        "worktree": "regular",
        "untracked": "absent"
      },
      "state": "clean",
      "rename_from": null,
      "rename_to": null,
      "head_digest": "sha256:59aa5cae2a50103ddb94fc25e3f6299905fd9f4bab48f816764f2f176f16db73",
      "index_digest": "sha256:59aa5cae2a50103ddb94fc25e3f6299905fd9f4bab48f816764f2f176f16db73",
      "worktree_digest": "sha256:59aa5cae2a50103ddb94fc25e3f6299905fd9f4bab48f816764f2f176f16db73",
      "untracked_digest": "absent"
    },
    {
      "path": "fw/src/bt_plan.hpp",
      "object_kind": {
        "head": "regular",
        "index": "regular",
        "worktree": "regular",
        "untracked": "absent"
      },
      "state": "clean",
      "rename_from": null,
      "rename_to": null,
      "head_digest": "sha256:f986d4a5109f5f32d775a0cb13a4cfc6473189c263d2d999a4b3c150281f8248",
      "index_digest": "sha256:f986d4a5109f5f32d775a0cb13a4cfc6473189c263d2d999a4b3c150281f8248",
      "worktree_digest": "sha256:f986d4a5109f5f32d775a0cb13a4cfc6473189c263d2d999a4b3c150281f8248",
      "untracked_digest": "absent"
    },
    {
      "path": "fw/src/container.cpp",
      "object_kind": {
        "head": "regular",
        "index": "regular",
        "worktree": "regular",
        "untracked": "absent"
      },
      "state": "clean",
      "rename_from": null,
      "rename_to": null,
      "head_digest": "sha256:d8268d41ab998090416e704332951927ff9687bc7561e2bdb2018aca40278dfc",
      "index_digest": "sha256:d8268d41ab998090416e704332951927ff9687bc7561e2bdb2018aca40278dfc",
      "worktree_digest": "sha256:d8268d41ab998090416e704332951927ff9687bc7561e2bdb2018aca40278dfc",
      "untracked_digest": "absent"
    },
    {
      "path": "fw/src/model.hpp",
      "object_kind": {
        "head": "regular",
        "index": "regular",
        "worktree": "regular",
        "untracked": "absent"
      },
      "state": "clean",
      "rename_from": null,
      "rename_to": null,
      "head_digest": "sha256:1cf0a7f6b188ec0467986915df9dc712e7451edb6a63dee3c85919705cfe7191",
      "index_digest": "sha256:1cf0a7f6b188ec0467986915df9dc712e7451edb6a63dee3c85919705cfe7191",
      "worktree_digest": "sha256:1cf0a7f6b188ec0467986915df9dc712e7451edb6a63dee3c85919705cfe7191",
      "untracked_digest": "absent"
    },
    {
      "path": "fw/src/tree_check.cpp",
      "object_kind": {
        "head": "regular",
        "index": "regular",
        "worktree": "regular",
        "untracked": "absent"
      },
      "state": "clean",
      "rename_from": null,
      "rename_to": null,
      "head_digest": "sha256:9dc4d61f6df9fe067284a7f4a394ee110e32a352a1fa1bfc5be233e1557e4e89",
      "index_digest": "sha256:9dc4d61f6df9fe067284a7f4a394ee110e32a352a1fa1bfc5be233e1557e4e89",
      "worktree_digest": "sha256:9dc4d61f6df9fe067284a7f4a394ee110e32a352a1fa1bfc5be233e1557e4e89",
      "untracked_digest": "absent"
    },
    {
      "path": "fw/src/validate.cpp",
      "object_kind": {
        "head": "regular",
        "index": "regular",
        "worktree": "regular",
        "untracked": "absent"
      },
      "state": "clean",
      "rename_from": null,
      "rename_to": null,
      "head_digest": "sha256:a1a35cdafbfda101856145f34c26bdfa19b506cbd0b33a4e6ca1aed1b7c6776c",
      "index_digest": "sha256:a1a35cdafbfda101856145f34c26bdfa19b506cbd0b33a4e6ca1aed1b7c6776c",
      "worktree_digest": "sha256:a1a35cdafbfda101856145f34c26bdfa19b506cbd0b33a4e6ca1aed1b7c6776c",
      "untracked_digest": "absent"
    },
    {
      "path": "fw/tests/test_behavior.cpp",
      "object_kind": {
        "head": "regular",
        "index": "regular",
        "worktree": "regular",
        "untracked": "absent"
      },
      "state": "clean",
      "rename_from": null,
      "rename_to": null,
      "head_digest": "sha256:7d94b96aea77a64a8aca44ad24e2199383fd53cc94ccbdad17423852bf5c94ad",
      "index_digest": "sha256:7d94b96aea77a64a8aca44ad24e2199383fd53cc94ccbdad17423852bf5c94ad",
      "worktree_digest": "sha256:7d94b96aea77a64a8aca44ad24e2199383fd53cc94ccbdad17423852bf5c94ad",
      "untracked_digest": "absent"
    },
    {
      "path": "fw/tests/test_eos.cpp",
      "object_kind": {
        "head": "regular",
        "index": "regular",
        "worktree": "regular",
        "untracked": "absent"
      },
      "state": "clean",
      "rename_from": null,
      "rename_to": null,
      "head_digest": "sha256:a0c8b48c71a1b968790d951488b0f024b8028195e781ab6c026a5880a0972aea",
      "index_digest": "sha256:a0c8b48c71a1b968790d951488b0f024b8028195e781ab6c026a5880a0972aea",
      "worktree_digest": "sha256:a0c8b48c71a1b968790d951488b0f024b8028195e781ab6c026a5880a0972aea",
      "untracked_digest": "absent"
    },
    {
      "path": "fw/tests/test_eos_fuzz.cpp",
      "object_kind": {
        "head": "regular",
        "index": "regular",
        "worktree": "regular",
        "untracked": "absent"
      },
      "state": "clean",
      "rename_from": null,
      "rename_to": null,
      "head_digest": "sha256:750941d67d14494b7932673196cea99d70b185b68d611f7c30e5aa4c4a83857c",
      "index_digest": "sha256:750941d67d14494b7932673196cea99d70b185b68d611f7c30e5aa4c4a83857c",
      "worktree_digest": "sha256:750941d67d14494b7932673196cea99d70b185b68d611f7c30e5aa4c4a83857c",
      "untracked_digest": "absent"
    },
    {
      "path": "issue_report.md",
      "object_kind": {
        "head": "regular",
        "index": "regular",
        "worktree": "regular",
        "untracked": "absent"
      },
      "state": "clean",
      "rename_from": null,
      "rename_to": null,
      "head_digest": "sha256:03ff5d03785bd1e7df7153fe5b3f277438ee201b163f05bd5fee76ca057c2581",
      "index_digest": "sha256:03ff5d03785bd1e7df7153fe5b3f277438ee201b163f05bd5fee76ca057c2581",
      "worktree_digest": "sha256:03ff5d03785bd1e7df7153fe5b3f277438ee201b163f05bd5fee76ca057c2581",
      "untracked_digest": "absent"
    }
  ]
}
```

## 12. Assumptions and Open Questions

**Assumptions：**
- A1 [inferred] Draining 完成時（running == 0，而且持有 b.mu）讀 `exec->root_running_since_tick()` 是安全的。確認方式：搜尋所有 `bt.exec->` 的使用點，確定都是在 running > 0 的 Work 裡，或是在 b.mu 下。
- A2 [inferred] `TreeHostImpl::emit` 被呼叫時沒有持有 b.mu。確認方式：看 tree_run 1673-1700，鎖只在讀 arrived 時持有，tick/halt 期間沒有持有。
- A3 [inferred] `root_running_since_tick() != 0` 等於根節點目前是 RUNNING（bt_exec.hpp:96 的註解）。確認方式：讀 bt_exec.cpp 中設定 `root_since_tick_` 的地方；不放心可以改用 `node_status(0) == RUNNING`。

**Open questions：**
- Q1 原本討論過「經過條件邊的循環報 warning，執行期卡住報錯並列出鏈」。§6 S2 推論這類循環一定有一個無條件版本，所以 warning 永遠不會觸發，計畫因此**不實作**條件邊和執行期 stall 報告，改由 S4 和 FW_EOS_CHECK 作為防線。如果你仍然想要執行期的 stall 診斷作為保險，可以加一步：在 eos_quiescence 時，若有樹停在 halting 就報錯。
- Q2 `fw/tests/test_eos_fuzz.cpp` 生成的樹目前是否包含「stateful 葉節點加 halted EMITS」以及「讀資源的樹接寫入者」？如果沒有，建議擴充 fuzz 的生成器（可以留作後續）。

**延後（不在本次範圍）：** 把非樹 block 的 EOS 也改成同一種「block 狀態機加摘要」的介面。這次只做樹。

## 13. Definition of Done

- [ ] T1–T6 通過；`eos_runs_queued_ticks_then_halts` 與其他既有測試無退步。
- [ ] `FW_EOS_CHECK=1` 下 behavior、eos 和 fuzz 都通過，fuzz 重複 50 次以上沒有 flaky。
- [ ] Linux docker 全套 `ctest` 通過；TSan 沒有新的報告（如果有做 V5）。
- [ ] issue_report 的三張圖用 `fw run --mode job` 實測：hang 能結束，兩個 control 沒有退步，`fw check` 沒有新的 warning。
- [ ] 文件已更新：behavior-tree.md 的 EOS 狀態與決策 1、recording.md 的 job 模式。
- [ ] 每次 commit 前都跑過 `detect-changes --scope all`，結果非 partial；merge 前跑 `detect-changes --scope compare --base-ref main`；merge 要經使用者確認。

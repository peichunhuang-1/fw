# 手動確認用的圖

檢查 S3、S4 的編輯器（畫布、Problems 面板，以及後面各節的改圖、樹分頁、只用 UI 定介面）。block 來自 `tests/sample_pkg`（`ticker`、`scale`）與內建的 `fw/*`。
`install/setup.bash` 代替 colcon 的腳本，讓 `fw` 指向 `fw/build`。

## 啟動

範例 block 只要裝一次（`build/` 重建後要再裝）。在 `fw/` 執行：

```bash
cmake --install build --component fw_sample --prefix build/manual_sample
```

在 `fw/editor` 裡的任何位置都可以開視窗，它會先重新 build：

```bash
npm run manual
```

路徑寫錯時 VS Code 仍會開出 `[Extension Development Host]` 視窗，只是沒有擴充功能；確認方式是分頁右鍵 →「Reopen Editor With...」裡有 `fw graph`。

開 `graphs/` 裡的檔案，預設就是畫布；畫布右上角的按鈕可切換成文字。

## 每張圖應該看到什麼

節點數含 URI。診斷的「行」是點開文字後的行號。

| 檔案 | 節點 / 連線 | 錯誤 / 警告 | 看什麼 |
|---|---|---|---|
| `22_tangled` | 7 / 9 | 0 / 0 | 照檔案順序線會交叉，自動排版會排開 |
| `01_ok_pipeline` | 6 / 7 | 0 / 0 | 一般的圖，左側有一個 `config://` 節點 |
| `02_edge_syntax` | 6 / 7 | 0 / 0 | 箭頭、多目標、map 三種寫法都畫出來 |
| `03_two_boxes` | 6 / 6 | 0 / 0 | 兩個框的 block 畫在同一張畫布，各有框 |
| `04_feedback_ok` | 4 / 5 | 0 / 0 | 有迴圈但合法，有一條線往回走 |
| `05_large` | 41 / 72 | 0 / 1 | 縮放與平移；警告是 `thread_budget`，核心夠多就不會出現 |
| `10_cycle` | 3 / 2 | 1 / 3 | R1 在第 8 行，加上 R5 與未連接的警告 |
| `11_bad_port` | 2 / 1 | 1 / 0 | 第 10 行，沒有 `nope` 這個 port；畫布仍畫出連線 |
| `12_missing_type` | 2 / 1 | 1 / 0 | 第 8 行，型別不存在；只報這一個 |
| `13_edge_to_nothing` | 2 / 1 | 1 / 0 | 第 11 行，`ghost` 不存在；這條線不畫 |
| `14_unknown_key` | 2 / 1 | 1 / 0 | 第 4 行，未知的 key；圖照畫 |
| `15_broken_yaml` | 0 / 0 | 1 / 0 | 空畫布加解析錯誤橫幅；補上最後一行的 `]` 後出現圖 |
| `16_warning_only` | 2 / 1 | 0 / 1 | 只有警告 |
| `17_empty` | 0 / 0 | 0 / 0 | 空畫布，沒有崩潰 |
| `18_cross_box_type` | 3 / 3 | 2 / 0 | 第 14 行，`fw/float64` 不能跨框 |
| `19_uri_no_plugin` | 3 / 2 | 1 / 0 | 第 11 行，沒有 `out://` plugin；URI 節點畫在右側 |
| `23_tree` | 2 / 1 | 0 / 0 | tree block `nav` 有輸入 `x`、輸出 `status`；雙擊開 `trees/23_nav.tree.yaml`（M8 S6） |
| `24_control_loop` | 4 / 3 | 0 / 0 | group `loop` 的洋紅色虛線外框圍住 `enc`、`arm`，在 `main` 框內，`ticker`、`sc` 在外框外；`enc`（device）是青色條、`arm`（致動者）是亮青色條 |

## 自動測試碰不到的，請手動試

0. **block 的右鍵選單**（S6e）：在 block 空白處按右鍵應有「Replace block...」，只有標著 `not in manifest` 的 block 才多一項「Create this block's source file」，只有 mcap driver 才有「Recording and topics...」；在埠上按右鍵只有「Connect a URI...」。
   tree block 上的右鍵選單同樣有「Replace block...」，清單裡樹檔也是候選（M8 S6e）。
   樹分頁標題列的「…」選單應有「Export as BehaviorTree.CPP XML」，大圖分頁沒有（M8 S6e）。
1. **點 Problems 的項目**：預期會回到畫布、跳不到該行，用右上角按鈕開文字再看。
2. **真實主題**：切換淺色與深色主題，看節點、連線、橫幅是否清楚。
3. **切走再切回**：把視窗放到背景再切回，連線應該還在。
4. **邊改邊看**：把圖開成文字放在旁邊，改 `10_cycle` 的最後一條線，畫布和 Problems 應在約半秒內更新；復原（Cmd+Z）會變回去。
5. **未存檔不寫檔**：改完不存，磁碟上的檔案不變，分頁顯示未存檔。

## 兩種「檢查沒跑成」

在這個視窗的設定把 `fw.setupScript` 改成：

- `install/nope.bash`：橫幅提示腳本不存在，舊診斷清掉；改回後恢復。
- 內容是 `exit 1` 的腳本：橫幅提示 source 失敗。

## S4：在畫布上改圖

改完可用 `git checkout test/manual/graphs` 還原；版面檔（`*.layout.json`）已被 git 忽略，刪掉就回到自動排版。

開 `01_ok_pipeline` 或 `17_empty`，逐項確認：

1. **面板**：左側依 package 分組；拖一個到畫布，文字模式裡只多一行，名稱是 `not_1` 這種。
2. **埠**：block 顯示全部的埠，游標停在埠上看型別。
3. **拉線**：拉 `ticker.tick` 到 `scale.x`，`edges` 尾端多一行。拉 `scale.y` 到 `fw/Not` 的 `a`，埠變紅、下方顯示兩邊的型別，放開後文字不變。
4. **刪除**：點連線或 block 按 Delete；Cmd+Z 復原，block 回到原位。
5. **改名**：雙擊 block 名稱，Enter 確認，Esc 取消；`edges`、`taps` 跟著改。用已存在的名稱會出現紅色橫幅。
6. **URI**：在輸入或輸出埠上按右鍵「Connect a URI...」，輸入 `config://above.yaml`。
7. **資源**：開 `20_resources`，從面板拖 `sample/Counts` 再連到 `tally.counts`。
8. **版面**：拖動節點後旁邊出現 `*.graph.layout.json`，圖檔沒有變成未存；重開位置不變；「Auto layout」重新排。
9. **框**：見下一節 S5。

## S5：行程框與規則標示

開 `03_two_boxes`（兩個框）和 `21_rule_marks`（各種標示）：

1. **框**：block 被框住，標題有名稱和執行緒數；工具列顯示 `總數 / cores`。
2. **拖框**：拖標題列，框內的 block 一起移，另一個框不動；文字不變。
3. **穿透平移**：在框內空白處按住拖，整張畫布平移，框不會動。
4. **移框**：把 block 拖進另一個框，途中目標框亮起，放開後文字裡它移到那個框。按 Cmd+Z，它回到原來的框、位置不變（框會撐大）。自動測試的視窗常沒有焦點，這步請一定手動試。
5. **拖到空白**：只移動位置，文字不變，框變大。
6. **面板**：拖到框內進那個框；拖到框外會問新框名稱，取消就不新增。
7. **框的增刪改名**：「New box」新增佔位框；雙擊框名改名；點標題列按 Delete 刪框連同裡面的 block，Cmd+Z 復原。
8. **跨框連線**：虛線，游標移上去上方顯示 `Crosses boxes: serialized`。
9. **規則標示**（`21_rule_marks`、`10_cycle`）：出問題的 block、連線、埠變紅或變黃，徽章數字移上去看訊息；右上角按鈕列出全部，點一項會移到該位置並選取。
10. **詳情**：點一個 block，右上角的 Details 列顯示它的名稱；點開後列出處理函式的 triggers、USES、EMITS。ROS 邊界 block 則是每個 topic 的名稱與 `stamp`、`reliability`、`depth`、`durability`，一項一列、名稱對齊，欄位不和它的名稱分開。
11. **自動排版**：「Auto layout」後每個框一條橫帶，不重疊。
12. **框的詳情**：點框的外框，詳情面板有 `workers`、各個時間、`on_crash` 與 Priority。改 `workers` 後文字跟著改，`Default` 把它拿掉，註解與對齊不變；Cmd+Z 復原。
13. **block 的設定**：點一個 algorithm，改 `threads`；在 **Inputs** 展開 `input_timeout, max_wait`，填 `abc` 會被擋，填 `20ms` 寫進文字。group 裡的 block，`threads` 變灰並寫出原因。
14. **參數表單**：點 `config://` 節點，面板列出檔案的欄位。改一個值，打開檔案看它已寫入、註解還在；超出範圍的值在輸入時就被擋。

## 連線高亮與欄內順序

開 `22_tangled`：

1. **高亮節點**：游標移到 block 上，它進出的線變粗、浮到節點之上，其他線變淡；移開恢復。
2. **高亮埠**：游標移到一個埠上，只有那個埠的線變粗。
3. **高亮連線**：游標移到一條線上，只有它變粗。幾條線很靠近時，變粗的是離游標最近的那條，點下去選取的也是它；線疊在一起時（同一個輸出的幾條線剛出埠處），提示寫 `1 of n lines here`，在原處再點換下一條。
4. **選取**：點一個 block 或一條線，游標移開後高亮還在；點空白處恢復。
5. **不擋操作**：高亮時仍能從被線壓住的埠拉新連線，拉線途中其他線不變淡。
6. **欄內順序**：開檔或按「Auto layout」後，`add_N` 排在 `scale_N` 的正右方，後段的線不交叉（`add` 在檔案裡的順序和 `scale` 相反）。

## S6a：Run 與 Stop

這台若沒有 ROS，真的 `fw launch` 會在終端說找不到 `ros2`；要在有 ROS 的機器或容器上試。開一張沒有錯誤的圖：

1. **Run**：按工具列 Run，下方終端出現 `fw: <檔名>` 並顯示輸出，狀態變成 `Running`，按鈕變成 Stop。
2. **Stop**：按 Stop，狀態 `Stopping…`，排空後回到 Run；不會出現錯誤橫幅。
3. **Ctrl-C**：再 Run 一次，在該終端按 Ctrl-C，效果同 Stop。
4. **未存**：改一下文字再按 Run，會問「Save and run」；取消就不啟動，也不存檔。
5. **不一致**：執行中改文字，出現黃色提示「What is running is not this text」；改回去提示消失。
6. **重載**：執行中執行 `Developer: Reload Window`，圖沒有停，重開後仍是 `Running`，終端接回輸出，Stop 能停。
7. **關終端**：執行中關掉該終端，圖繼續跑，Stop 仍能停。
8. **啟動失敗**：開 `10_cycle` 按 Run，終端有錯誤訊息，橫幅寫 `fw launch ended with exit code 1`，回到 Run。
9. **外部啟動**：在一般終端用 `ros2 launch` 跑產生的 launch 檔，畫布顯示 `Running` 和 `not started here`，沒有 Stop。

## M8 S6：樹分頁

用 `23_tree`。`graphs/trees/` 下的檔案預設開成樹分頁，工具列切換 `Control`（控制視圖）與 `Data`（資料視圖）。自動測試以合成事件拖動、拉線，以下要用真的滑鼠：

1. **從面板插入**（S6b）：把面板的 `positive` 拖到 `Sequence` 的兩個子節點之間，出現插入位置的提示，放開後插在那裡；leaf 卡片底下不是放置位置（leaf 沒有子節點）。
2. **拖動調換**（S6b）：在 `Sequence` 底下把 `SubTree` 拖到 `Fallback` 前面，順序對調、文字跟著改；Cmd+Z 一次回到原樣，兩個視圖的選取一起跟著動。
3. **資料視圖拉線**（S6c）：切到 `Data`，從鍵 `x` 拉線到第 1 步新插入的 `positive` 的 `x` 埠，文字寫成 `x: "{x}"`；點開右上角的 Details 列，在面板 `x` 的選單選 `new key…`，名稱填 `y`，種類選 `a key of this tree`，出現隱含的鍵 `y`，選取後在面板的角色選單選 `blackboard`，`y` 寫進 `blackboard:`。選單裡型別不合的鍵是灰的，滑鼠移上去看得到原因。
4. **主題**（S6b–S6d）：切換淺色與深色主題，卡片、狀態色、淡色、選取框、連線都要看得清楚。
5. **真實執行時兩個分頁的顏色**（S6d、S6e）：在有 ROS 的機器上開 `23_tree` 按 Run，雙擊 `nav` 開樹分頁（分頁標題 `23_nav.tree.yaml — nav`，工具列的實例選單選中它）。節點依狀態上色；`positive` 成功後 `Fallback` 底下的 `AlwaysSuccess` 沒被 tick 到，顯示淡色；大圖上 `nav` 的外框是根的狀態，名稱右邊的小點是根的上一個結果。資料視圖選鍵 `x` 時面板有值、寫入次數與框時鐘的秒數。
6. **雙擊 SubTree 綁定子實例**（S6d）：在上一步的樹分頁雙擊 `SubTree`，開 `23_check.tree.yaml`，標題是 `— nav/check`，顏色是子樹那一份；從檔案總管直接開同一檔則不綁定（實例選單顯示 `Not bound to an instance`）。
7. **停止**（S6d）：按 Stop，兩個樹分頁的顏色與數字收掉，不留舊值。

## M6 / M8 補充：只用 UI 定介面

自動測試以假的回答代替 QuickPick 與輸入框，也沒有真的 `colcon build`；以下要手動看。

**大圖的 `New block…`**（用 `17_empty`；建置那幾步要在有 ROS 的機器或容器裡，見 S7）：

1. **種類清單**：分成 Core、Behavior Tree、ROS Boundary、Types、Simulation，每一種附一句說明；打 `record`、`parameters` 這種說明裡的字也找得到。按 Esc 什麼都不開。
2. **選單**：頁面上每個選單都以鍵盤可用（上下鍵、Enter、Esc），長的有搜尋列；靠近視窗下緣時往上開，不被切掉。型別選單依來源分組，專案自己的排最前面。
3. **版面**：把側邊欄、終端與視窗縮放到很窄或很矮，左右兩側各自捲動，Handlers 表在自己的框裡左右捲動，名稱與簽名不被切掉。
4. **建置**：按 `Create`，檔案沒有 `TODO_` 時跳出「Build now」；按下後 Output 的「fw build」有 colcon 的輸出，可取消。成功後面板出現新 block，並放在按 `New block…` 時畫布可見範圍的中心（中心不在框內時問框名）。`Create & Build` 不再問。
5. **有 `TODO_` 時**：以「C++ type…」寫一個不存在的型別，產生的檔案開在旁邊，不問建置。

**樹分頁的 `New block…`**（用 `23_tree`）：

6. 選 condition，頁面沒有輸出、資源固定是 read；選 stateful，Handlers 固定是 start、running、halted。建置後提示從面板拖進樹，樹不會自己多出節點。

**樹的介面**（用 `23_tree` 開 `trees/23_nav.tree.yaml`）：

7. **+ input / + output**：工具列在兩個視圖都有。有節點用到而沒有宣告的鍵時先列出它們，選了不問型別。加一個 `trigger` 輸入，問 depth 與 policy；文字裡多一行 `{ type: ..., mode: trigger, queue: { depth: ..., policy: ... } }`，資料視圖出現 ▶ 鍵卡片，可直接拉線到 leaf 的埠。
8. **sync**：加第一個 `sync` 輸入時接著問 slop 或 exact，加第二個不再問（只有一個 sync 輸入時 `fw check` 會報錯，屬正常）；把兩個的 mode 都改成 `latest` 後，文字裡的 `sync:` 消失。
9. **詳情面板**：點 ▶ 鍵，點開右上角的 Details 列（之後選別的也開著，直到收起）。按 type 打開型別清單，停在現在的型別，改了會先確認；改 mode、depth、policy、init 不確認，文字只動那一行。角色選單改成 `blackboard`、再改回 `tree input` 時會確認並重問 mode。
10. **沒有選取時**：點畫布空白處，Details 列寫 `tick and sync`，點開是 tick 與 sync 面板。tick 打 `abc` 被擋；打 `100ms` 寫進 `tick: { period: 100ms }`，清空後拿掉。
11. **Problems 跳轉**：再加兩個 sync 輸入，然後在文字裡刪掉 `sync:` 那一行，點 Problems 裡關於 sync 的那一項：回到畫布、取消選取、收合的面板自己打開，sync 欄位標亮並取得焦點。
12. **拉到空白處**：從 leaf 的輸入埠拉到資料視圖的空白處放開，選單沒有「a tree output」；選「a tree input」後照第 7 步的問答，鍵直接接上。
13. **大圖跟著變**：同時開 `23_tree` 的大圖，在樹分頁加一個輸出（不存檔），大圖上 `nav` 多一個埠。
14. **主題**：淺色與深色主題下，「+ input」「+ output」按鈕、tick / sync 面板、標亮的欄位都要看得清楚。

## S7：基底映像與 Dev Containers

先在 `fw/` 執行 `docker/build_base.sh`，再用裝了 Dev Containers 的 VS Code：

1. **新專案**：安裝 `editor/dist/fw-editor.vsix`，執行 `fw: New project`，選資料夾、輸入名稱；新視窗開啟該專案，右下角提示 Reopen in Container。
2. **進容器**：按 Reopen，建置完成後左下角顯示 Dev Container，extension 已在容器內（Extensions 面板的 Dev Container 區）。
3. **建置與畫布**：在 VS Code 的終端執行 `colcon build`，開 `graphs/example.graph.yaml`：畫布有 block，面板有 `example_*`。
4. **Run 與 Stop**：按 Run，狀態變成 `Running`、數字在跳；按 Stop 回到 Run。這是容器內真的 `fw launch`。
5. **檔案擁有者**：在主機上看專案與 `install/`，應屬於自己，不是 root。

## device、致動者與 group

開 `24_control_loop`。

1. **外框**：拖動 `enc` 或 `arm` 時外框跟著變大變小；外框的標題可點、內部可平移畫布（不擋滑鼠）。淺色與深色主題下虛線都看得清楚。
2. **拖出、拖入**：把 `arm` 拖到外框外放開，文字的 `blocks:` 只剩 `[enc]`；再拖回外框標題上，回到 `[enc, arm]`。拖動時，滑鼠下的外框加粗。整組（`enc`、`arm` 一起選取）拖動時只是移動，文字不變。
3. **拒絕**：把 `ticker` 拖進外框，畫布上方說明 driver 不能進 group，文字不變。
4. **New group**：選取 `sc`（框選或 Shift 點選）後按工具列 `New group`：說明沒有每個週期都會執行的成員（沒有會讀的 device 或 PERIOD）；選 `enc` 時右鍵 `New group…` 說明它已在 `loop`。
5. **詳情面板**：點外框標題，右側列出 period、jitter_warn、rt_priority、cpu 與 Change…；改 period 只動那一行；`Remove group` 後外框消失，block 保留。
6. **執行中**：Run 之後外框標題出現 `late … · n over`；在 `scale` 裡人為加長時間不會影響 group（它在外面）。外框在有新的遲到或超時時變成實線的警告色。
7. **New block**：選 algorithm，把一個輸出的 `device` 勾起來：標題旁出現 actuator，Handlers 多一列 `safe_stop`，`+ Handler` 裡才有 `emergency`，命令埠才有 watchdog，form 固定為 class 並說明原因。在畫布上對一個接到 device 的未建置 algorithm 產生檔案，這些已經填好。選 device，沒有資源、呼叫與服務；輸出是它讀的、輸入是它寫的，每個寫入的輸入各有一列 `write_<埠>`，`open` 與 `close` 可以移除。
8. **詳情面板**：點 `arm`，列出 actuator、watchdog `joint 500ms`；點 `enc`，執行中顯示 `opened` 與寫入、讀取的次數。

## 子圖、已安裝套件與型別卡

開 `25_subgraph`。

1. **折疊節點**：`left`、`right` 是綠色的折疊節點，各有 `x`、`when` 輸入與 `y` 輸出，埠上顯示型別；滑鼠停在節點上，提示列出檔案與內部 block 數。
2. **多實例命名**：從 Palette 的 `sub-graphs` 拖 `subgraphs/25_filter.subgraph.yaml` 進 `main`，新節點叫 `25_filter` 不合法時改為 `sub_25_filter`，再拖一次得到 `_2` 結尾。
3. **開啟子圖**：雙擊 `left`，旁邊開出 `25_filter.subgraph.yaml` 的畫布：一個叫 `subgraph` 的框，內有 `scale`、`gate`；框外有 `port://x`、`port://when`、`port://y` 三個節點連到內部埠。沒有機器人節點，標題列與畫布都沒有 Real | Sim 切換，`fw: Add robot…` 不在命令選單中；Palette 沒有 ROS 邊界 block；按 Run 時說明子圖要在放置它的圖裡執行；Problems 不列出這個檔案。
4. **在子圖裡改**：拖一個 `fw/Not` 進框，文字在最上層的 `blocks:` 多一行（不是 `boxes:` 底下），其他行（含註解）不動。右鍵 `fw/Not` 的輸出埠 → `Expose as Sub-graph Port…`，輸入 `inv`，文字多出 `ports: outputs: inv: { from: ….out }`，框外多一個 `port://inv`。從 `port://x` 拉線到 `fw/Not` 的輸入，`x` 的 `to:` 變成清單。刪掉 `port://inv` 節點，`inv` 從 `ports:` 消失；把 `fw/Not` 改名，`ports:` 裡的引用跟著改。回到 `25_subgraph`，兩個折疊節點的埠跟著更新。
5. **Extract to Subgraph…**：在 `01_ok_pipeline` 選取 `above`、`gate`，右鍵 `Extract to Subgraph…`，命名後原圖改成一個實例，跨越邊界的連線都經過埠；新檔案在 `graphs/subgraphs/`。
6. **fw Library**：側欄有 `Sub-graphs`、`Trees` 與 `Installed Packages`；點子圖在畫布開啟、點樹在樹編輯器開啟。已安裝套件的節點列出版本、ABI 狀態與遮蔽的同名套件；展開後有 `Types`（點一個型別開出 Wiki 卡片）、子圖與樹（唯讀開啟，右鍵 `Copy to Project` 複製到 `graphs/subgraphs/` 或 `graphs/trees/` 並開啟）。`apt-get install` / `remove` 一個 fw 套件後幾秒內清單更新。
7. **型別卡**：右鍵畫布上一個非泛型的埠 → `Show Type Doc…`，旁邊開出 Markdown 預覽：說明、Header、CMake、ROS wire、欄位表、定義；`fw: Show Type Doc…`（命令面板或 Library 標題列）可從所有型別挑一個。
8. **已安裝的樹**：Palette 在套件名稱下列出它的樹（`pkg://<pkg>/…`），拖進圖寫成 `tree: pkg://…`；雙擊唯讀開啟。樹編輯器加 `SubTree` 時，選單在專案的樹之後列出已安裝的樹。
9. **Export Package**：Library 標題列 `…` → `Export Package (.deb)`，開出終端機執行 `fw pack --root <專案> -o <專案>/dist --verify`。

# 模擬（第 11、12 步）的易用性改進計畫

狀態：草稿，待使用者決定要做哪些。2026-11-29：教學對調為第 11 步「在模擬裡跑」、第 12 步「控制迴圈」；A2、A5 已做，另加 A9、A10、A11（已做），見各列。2026-11-30：對照程式查核各列，A4 大部分已有、A7 部分已有（見各列）；其他沒標已做的，都還沒做。來源：重寫範例教學第 12 步（`fw/docs/example/12-sim.md`）時，每個「要手寫」「要切到文字」「兩邊要手動對齊」的地方。定案的項目依慣例寫回框架計畫附錄 F 與 isaac-sim 計畫。

依「讀者在哪一步卡住」排序，每項附建議做法與粗估。

## A. 教學一走就會碰到的

| # | 問題 | 建議 | 估計 |
|---|---|---|---|
| A1 | **已做（2026-11-30，使用者：先「先加入 fw scaffold 的 hardware 支援」，再做編輯器）**：`FW_HARDWARE` 結構只能手寫：`New block…` 沒有這個種類，`fw scaffold` 也沒有 `--kind hardware`。違反「新功能要有編輯器的建立方式」 | 已做：`fw scaffold <Name> --kind hardware [--field <name>:int|double:<unit> | --field <name>:bool|string]...` 寫出 `params/<name>.hpp` 與它的 `FW_HARDWARE`，規則與巨集的 static_assert 相同：<br>• 沒有預設值；<br>• 數字一定要有單位，單位以 `fw/units.hpp` 的同一張表檢查；<br>• bool 與 string 沒有單位；<br>• 不接受 `--to`。<br>`fw types` 在建置前就列得到它，用它的 block 照常 scaffold。<br>編輯器：New block 的種類 `hardware`，與 robot 節點的 **New struct…**：機器人的項目逐一點選，欄位用它的名字與單位（值是 list 的項目不列，要在檔案裡寫），也能自己加欄位（數字選單位；單位表由 unit 測試對照 `src/units.cpp`）。e2e 測過。 | |
| A2 | **已做（2026-11-29，使用者照教學走完後要求）**：欄位與機器人項目的對應（`hardware: { max_speed: max_wheel }`）只能切到文字編輯器寫 | `fw check --json` 多了 `hardware`：每個 block 的每個 FW_HARDWARE 輸入逐欄給出讀到的項目、換算到欄位單位的值或為什麼沒有、會填得進去的項目（各附它給的值），以及名字最接近、而且填得進去的項目（`fw::hardware_fields`，與 `hardware_value` 共用逐欄的換算，錯誤訊息不變）。robot:// 的錯誤改放在它填的 port 上（`speed.hw`，有了行號，點問題會選到 block）。編輯器：選取 block 時詳情面板的 **Hardware from <robot>** 每欄一個選單，只列填得進去的項目與它們的值，選回同名的項目就從 `hardware:` 拿掉；問題列表裡「機器人沒有這個名字」的那一則有 **Map <欄位> to <項目>**，一鍵寫入。規則都在 fw，編輯器只顯示 fw check 算好的。測試：`test_sim`（hardware_fields）、`check_fw_sim.py`（JSON 與錯誤的位置）、editor unit、e2e（問題的按鈕、詳情的選項與值、選回同名） | 已做 |
| A3 | 給既有 block 加一個輸入（`SpeedPid.hw`）、把 `params` 換成 `hw`（`WheelMotors`）都要手改 C++ 的函式簽名與 `INPUTS` | 長期：block 的「Add input…」改寫註冊巨集與函式簽名。短期：教學寫清楚即可（已寫） | 2 天以上，先不做 |
| A4 | **大部分已有（2026-11-30 查核）**：建置後 `config://drive.yaml -> motors.params` 指向不存在的埠，要自己找出來刪 | 已有：<br>• 畫布把線用到、manifest 卻沒有的埠標成不存在（提示是「an edge uses this port, and the manifest says this block has none」）。<br>• `fw check` 的錯誤（「edge '…': block '…' has no input '…'」）標在那條線上；`--json` 附上圖檔的行與欄，編輯器把它放進 Problems 的那一行。<br>• 選取那條線，按 Delete 或 Backspace 就刪掉。<br>還沒有：<br>• 右鍵的「刪除這條線」。<br>• 文字模式的 `fw check` 不印行號。 | 右鍵選單約 0.25 天 |
| A5 | **已做（2026-11-29）**：**Write a TypeAdapter…** 之後，型別標頭的 `#include` 與 `FW_REGISTER_TYPE` 第三個引數仍要手改；使用者照教學做時把範例專案最後的 `motors.hpp` 抄進第 12 步一開始，建置失敗 | 標頭是專案自己的、格式由 `fw scaffold --kind type` 產生時，直接改寫；否則維持現在的提示。實作：`FW_REGISTER_TYPE(<型別>, "<ID>")` 從行首開始、一行寫完、只有一個時改寫（`tools/fw.cpp` 的 `register_adapter`；教學的手寫格式也符合），其他寫法照舊提示並說明要放在 namespace 之外；編輯器只開 adapter 檔。測試：`check_fw_scaffold.py` | 0.5 天 |
| A6 | adapter 裡的關節名稱（`fl, fr, rl, rr`）是手寫常數，必須等於 `robot.yaml` 的 `joints:`，fw 不檢查；錯了只在執行時計為 `malformed` | 從拒絕的綁定按 **Write a TypeAdapter…** 時，資源的 `joints:` 已知：產生的 adapter 預填這組常數並註明出處。`fw check`（有 `path` 時）比對不到也無法靜態檢查，至少在執行時第一次 `malformed` 給一則說明關節名稱的警告 | 0.5 天 |
| A7 | **部分已有（2026-11-30 查核）**：`ROS_DOMAIN_ID` 兩邊要手動一致；專案的 devcontainer 範本沒有 `containerEnv`，fw_sim 的設定在另一個視窗 | 已有：找不到世界時，`fw sim world` 寫出這邊的 `ROS_DOMAIN_ID` 與 RMW，並說世界可能沒開，或用了另一個 domain 或 RMW；框的訊息說兩邊的 domain 或 RMW 可能不同，但不寫出值。<br>還沒有：<br>• 在其他常用 domain 上試聽 `/fw_sim/world`，並說「世界在 domain 77」。<br>• devcontainer 範本（`fw/tools/templates/new/devcontainer.json.in`）加上註解掉的 `containerEnv`。 | 0.5 天 |
| A8 | robot 根目錄要在 fw_sim 與 fw 兩邊各設一次，必須是同一個主機資料夾，沒有任何地方比對 | 框啟動時已比對硬體參數；`fw sim world` 再加一行「世界的 `/robots/rover` 與這邊的是否相同」（比對 robot.yaml 內容），robot 節點也顯示 | 0.5 天 |
| A9 | **已做（2026-11-29）**：`FW_HARDWARE` 的結構在建置前不在 `fw types` 裡，`New block…` 的型別清單沒有它，`fw scaffold --input hw=ekf_nav::DriveGeometry:latest` 寫出 `TODO_ekf_nav__DriveGeometry`，建置失敗（第 12 步的順序就是先寫結構、再建 block） | `declared_types` 也讀從行首開始的 `FW_HARDWARE(`，ID 是 C++ 名稱（同 `FW_PARAMS`）。測試：`check_fw_scaffold.py` | 已做 |
| A10 | **已做（2026-11-29）**：group 裡的 device 沒辦法綁定：group 的分頁沒有 robot 節點，圖的分頁上收合的節點只露出連到 group 外的埠，`wheels.speeds` 不在上面，綁好的線也畫不出來 | sim 下，收合節點把成員 device 的 `simPorts` 一律列為鎖定的 pin（`group_view.ts` 的 `groupPins` / `foldGroups` 收 target；pin 的提示寫明它因世界而鎖定）。測試：editor `test/unit.ts`，以及 `test/e2e` 在真的 VS Code 裡：real 下沒有、sim 下有這兩個 pin，從 pin 拖到資源即寫入綁定並畫線。補正（同日，使用者照第 12 步回報）：從 pin 拉的線不論型別都放得下，`fw check` 事後才報 no .msg form。畫布的拖線檢查讀的是收合後的圖，成員 block 不在其中，`bindProblem` 找不到就放行；改為 `wireProblem` / `heldOf` / `WireHint` 另收完整的圖，綁定規則讀它（`layout.ts`、`canvas.tsx`、`panels.tsx`）。測試補上拒絕的路徑：unit 以畫布給的收合圖呼叫 `wireProblem` / `heldOf`（拒絕並提供 TypeAdapter），e2e 從 pin 拖到型別不合的 `imu` 被拒絕並說明原因；兩者在未修正的程式上都會失敗。再補（同日）：拒絕的說明一長（提供 TypeAdapter 的那則約 200 字）就超出畫布左右：`.wire-hint` 原本 `nowrap`，改為放在橫跨畫布的 panel 中間、超過約 100 字元就換行（`style.css`，graph 與 tree 的提示共用）。e2e 在說明顯示時把畫布擠窄，量它仍在畫布內；舊的 CSS 下，609 px 寬的說明在 113 px 寬的畫布上兩側都超出 | 已做 |
| A11 | **已做（2026-11-29，使用者回報）**：block 已經在 group 裡，它的 `FW_HARDWARE` 輸入接不到機器人的硬體：主畫布的收合節點只露出接到外面的 port，group 的分頁沒有 robot 節點，而在分頁把 `hw` 拉到外框的 `+`，又被當成一條線、以「只能從 robot 的 hardware 埠拉」拒絕 | `FW_HARDWARE` 輸入只有機器人的硬體能接、機器人一定在 group 外，所以兩個 target 下都一律是收合節點上鎖定的 pin（`groupPins`，與 A10 同理）；從 robot 節點拉到它即寫入 `robot://<robot>/hardware -> block.port`，從別處拉則以成員的名字說明拒絕（`hardwareProblem` 讀完整的圖）；拉到 group 分頁的外框只是露出 port，不套用連線的規則。測試：editor unit、e2e（pin 在 Real 下就有，從 block 拉被拒絕，從硬體拉寫入），e2e 在未修正的程式上失敗 | 已做 |

## B. 文件與範例的不一致

| # | 問題 | 建議 | 估計 |
|---|---|---|---|
| B1 | **已解決（2026-11-28）**：舊寫法 `sim: { robot, instance }` 已移除，instance 只在 `robots:`，範例也已改（[refactor 計畫](2026-11-28-plan-refactor.md) 1.2）。原本的問題：`instance` 有兩個位置：`sim: { instance }` 與 `robots: <name>: { instance }`。編輯器的 instance 選單寫後者，範例 `nav_live.graph.yaml` 用前者。教學只能說「意思相同」 | 範例改用 `robots.rover.instance`（並確認 `fw sim world` 在沒有 `sim:` 時仍可用）；`sim:` 的 `instance` 標為舊寫法，`fw check` 給 note | 0.5 天 |
| B2 | **fw 這邊已解決（2026-11-28）**：`docs/sim-quickstart.md` 改成指令速查，編輯器的操作與規則都指向教學第 12 步、概念頁與參考頁（[refactor 計畫](2026-11-28-plan-refactor.md) 第 3 階段）。fw_sim 那份還沒改：要改的四處見 refactor 計畫 §6，fw_sim repo 裡也放了一份 `docs/plans/2026-11-28-plan-fw-robots.md`。原本的問題：`docs/sim-quickstart.md` 過時，還寫 **Sim…** 按鈕、`sim: { robot: rover }`、標題列切換。fw_sim 的 `docs/quickstart.md`「在 fw 那邊連進來」也還是 `sim: { robot: rover }`，舊寫法移除後，照它寫的圖會報錯 | quickstart 改成指向教學第 12 步與概念頁，只留指令速查；fw_sim 那份請 fw_sim 端改 | 0.5 天 |
| B3 | 第 11 步（模擬）與第 12 步的 sim 部分沒有 tours 腳本、沒有截圖（第 12 步 real 的部分是原本第 11 步的 `s11a`、`s11b`）。範例教學首頁說每一步都在 VS Code 裡實際操作過，這兩處不是。2026-11-29：第 12 步改寫後，從使用者第 11 步結束時的專案照文字做過一遍（scaffold、建置、`fw check` 兩個 target、Run · real 與 `/nav/estop`），但沒有經過 VS Code，也沒有連世界 | 用 `tools/fw_sim_mock.py` 當世界寫 `s12a`（robot 根目錄、Add robot、hardware、綁定、Write a TypeAdapter）與 `s12b`（Run · sim、estop、reset），不需要 GPU；截圖補進教學 | 1.5 天 |

## C. 跑起來之後看不出成果

| # | 問題 | 建議 | 估計 |
|---|---|---|---|
| C1 | fw_sim 的預設場景是空的：光達沒有東西可看，地圖幾乎是空的；放障礙物只能經控制通道送 `add_box` | 範例附一個場景檔（幾個箱子），fw_sim 的 Robots / World 能載入；或 rover 的 repo 帶一個 `scene.yaml` | fw_sim 端 1 天 |
| C2 | EKF 與真值無法直接比較：EKF 的原點是 rover 最初幾筆 GPS fix，和世界座標差一個起始位置；教學只能建議「錄下 truth 再在 viewer 疊圖」，但疊起來會有偏移 | fw viewer 的軌跡疊圖支援「以第一個點對齊」；或範例加一個 sim-only 的評估 block，把 truth 換到 EKF 的座標後算誤差並發布 | 1 天 |
| C3 | 看 rover 有沒有在動只能 `ros2 topic echo /r1/truth/base_link`（Isaac 是 headless） | robot 節點在 Sim 下顯示 truth 的位置與速度（世界有 truth 時），或 fw_sim 提供一個俯視圖 | 0.5–1 天 |

## 建議的順序

1. B3（tours 與截圖）：先讓第 12 步和其他步一樣可以重跑驗證，後面每項改動才有回歸測試。
2. A2、A4、A1：教學裡最突兀的三處（切文字、找壞線、手寫結構）。
3. B1、B2：文件一致。
4. A5–A8、C 類：依使用者回饋再排。

---

附註：重寫第 12 步時沒有實際開世界重跑；文中的指令、訊息與行為取自程式碼（`tools/fw.cpp`、`src/robot_plugin.cpp`、`fw/editor/`）、概念頁，以及 isaac-sim 計畫各 gate 在真實世界上通過的紀錄。`fw sim world` 的輸出樣例省略了時鐘速率的數字。

# 模擬（第 12 步）的易用性改進計畫

狀態：草稿，待使用者決定要做哪些。來源：重寫範例教學第 12 步（`fw/docs/example/12-sim.md`）時，每個「要手寫」「要切到文字」「兩邊要手動對齊」的地方。定案的項目依慣例寫回框架計畫附錄 F 與 isaac-sim 計畫。

依「讀者在哪一步卡住」排序，每項附建議做法與粗估。

## A. 教學一走就會碰到的

| # | 問題 | 建議 | 估計 |
|---|---|---|---|
| A1 | `FW_HARDWARE` 結構只能手寫：`New block…` 沒有這個種類，`fw scaffold` 也沒有 `--kind hardware`。違反「新功能要有編輯器的建立方式」 | `fw scaffold <Name> --kind hardware --field <name>:double:<unit>`，New block 加種類 `hardware`；從 robot 節點的 hardware 埠還可以「以這台機器人的項目建立」，預填名字與單位 | 1 天 |
| A2 | 欄位與機器人項目的對應（`hardware: { max_speed: max_wheel }`）只能切到文字編輯器寫 | 選取 block 時詳情面板列出每個 `FW_HARDWARE` 欄位與一個下拉選單（機器人的項目，同名的預選）；`fw check` 的 `closest:` 提示在畫布上給一鍵套用 | 0.5–1 天 |
| A3 | 給既有 block 加一個輸入（`SpeedPid.hw`）、把 `params` 換成 `hw`（`WheelMotors`）都要手改 C++ 的函式簽名與 `INPUTS` | 長期：block 的「Add input…」改寫註冊巨集與函式簽名。短期：教學寫清楚即可（已寫） | 2 天以上，先不做 |
| A4 | 建置後 `config://drive.yaml -> motors.params` 指向不存在的埠，要自己找出來刪 | 畫布把指向不存在埠的線畫成錯誤，右鍵提供「刪除這條線」；`fw check` 的訊息附上該行 | 0.5 天 |
| A5 | **Write a TypeAdapter…** 之後，型別標頭的 `#include` 與 `FW_REGISTER_TYPE` 第三個引數仍要手改 | 標頭是專案自己的、格式由 `fw scaffold --kind type` 產生時，直接改寫；否則維持現在的提示 | 0.5 天 |
| A6 | adapter 裡的關節名稱（`fl, fr, rl, rr`）是手寫常數，必須等於 `robot.yaml` 的 `joints:`，fw 不檢查；錯了只在執行時計為 `malformed` | 從拒絕的綁定按 **Write a TypeAdapter…** 時，資源的 `joints:` 已知：產生的 adapter 預填這組常數並註明出處。`fw check`（有 `path` 時）比對不到也無法靜態檢查，至少在執行時第一次 `malformed` 給一則說明關節名稱的警告 | 0.5 天 |
| A7 | `ROS_DOMAIN_ID` 兩邊要手動一致；專案的 devcontainer 範本沒有 `containerEnv`，fw_sim 的設定在另一個視窗 | `fw sim world` 找不到世界時，順便在其他常用 domain 上試聽 `/fw_sim/world` 並說「世界在 domain 77」；devcontainer 範本加上註解掉的 `containerEnv` | 0.5 天 |
| A8 | robot 根目錄要在 fw_sim 與 fw 兩邊各設一次，必須是同一個主機資料夾，沒有任何地方比對 | 框啟動時已比對硬體參數；`fw sim world` 再加一行「世界的 `/robots/rover` 與這邊的是否相同」（比對 robot.yaml 內容），robot 節點也顯示 | 0.5 天 |

## B. 文件與範例的不一致

| # | 問題 | 建議 | 估計 |
|---|---|---|---|
| B1 | **已解決（2026-11-28）**：舊寫法 `sim: { robot, instance }` 已移除，instance 只在 `robots:`，範例也已改（[refactor 計畫](2026-11-28-plan-refactor.md) 1.2）。原本的問題：`instance` 有兩個位置：`sim: { instance }` 與 `robots: <name>: { instance }`。編輯器的 instance 選單寫後者，範例 `nav_live.graph.yaml` 用前者。教學只能說「意思相同」 | 範例改用 `robots.rover.instance`（並確認 `fw sim world` 在沒有 `sim:` 時仍可用）；`sim:` 的 `instance` 標為舊寫法，`fw check` 給 note | 0.5 天 |
| B2 | **fw 這邊已解決（2026-11-28）**：`docs/sim-quickstart.md` 改成指令速查，編輯器的操作與規則都指向教學第 12 步、概念頁與參考頁（[refactor 計畫](2026-11-28-plan-refactor.md) 第 3 階段）。fw_sim 那份還沒改：要改的四處見 refactor 計畫 §6，fw_sim repo 裡也放了一份 `docs/plans/2026-11-28-plan-fw-robots.md`。原本的問題：`docs/sim-quickstart.md` 過時，還寫 **Sim…** 按鈕、`sim: { robot: rover }`、標題列切換。fw_sim 的 `docs/quickstart.md`「在 fw 那邊連進來」也還是 `sim: { robot: rover }`，舊寫法移除後，照它寫的圖會報錯 | quickstart 改成指向教學第 12 步與概念頁，只留指令速查；fw_sim 那份請 fw_sim 端改 | 0.5 天 |
| B3 | 第 12 步沒有 tours 腳本、沒有截圖。範例教學首頁說每一步都在 VS Code 裡實際操作過，第 12 步不是 | 用 `tools/fw_sim_mock.py` 當世界寫 `s12a`（robot 根目錄、Add robot、hardware、綁定、Write a TypeAdapter）與 `s12b`（Run · sim、estop、reset），不需要 GPU；截圖補進教學 | 1.5 天 |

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

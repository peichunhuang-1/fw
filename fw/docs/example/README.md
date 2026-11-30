[fw 教學](../README.md) › 範例教學

# 範例教學：從空資料夾做出 ekf_nav

這份教學從一個空的資料夾開始，逐步完成專案 `ekf_nav`。每一步只使用前面已完成的部分；每一步結束時專案都能建置與執行，並說明如何確認結果。請依序閱讀（第 0 章只有說明，可以現在讀，也可以之後回頭查）；需要了解某個機制的完整說明時，再循文中的連結參閱[概念說明](../README.md#概念)。

`ekf_nav` 是一台在半徑 10 公尺的圓上等速行駛的模擬機器人：以 EKF 融合 IMU、輪速與 GPS 定位，用光達建立佔據格地圖，維護一張位姿圖，並以行為樹執行巡邏與充電的任務。完成後的專案在 [`fw/examples/ekf_nav/`](../../examples/ekf_nav/)，與依本教學完成的內容相同，可以隨時對照。

## 步驟

| 步驟 | 完成的內容 | 首次使用的機制 |
|---|---|---|
| [0. 設計與數學](00-math-and-architecture.md) | 只有說明：資料流與資料結構的設計理由，範例演算法的數學 | |
| [1. 準備環境](01-setup.md) | 映像與兩個 VS Code 擴充功能 | |
| [2. 建立專案](02-project.md) | 空的專案，執行內附的範例圖 | 專案結構、建置、畫布 |
| [3. 第一個 driver](03-first-driver.md) | 假 IMU，放上自己的圖 | 參數結構、driver、`New block…`、`config://` |
| [4. 定位](04-ekf.md) | 輪速、GPS 與 EKF | 自訂型別、自訂訊息、class 形式的 algorithm、tap |
| [5. 接上 ROS](05-ros.md) | `/nav/pose`、`/nav/status`、`/nav/reset` | ROS 邊界、分框、service |
| [6. 光達與地圖](06-mapping.md) | 掃描校正、匹配、佔據格地圖 | 共享資源、`VIEW`、回饋 |
| [7. 位姿圖](07-pose-graph.md) | 關鍵幀、位姿圖、最佳化、TF | 鎖外計算、資源存檔、`state://`、`out://` |
| [8. 任務](08-mission.md) | 電池與巡邏、充電的行為樹 | 行為樹、BT algorithm、子樹 |
| [9. 選項與觀察](09-options.md) | 框的選項、錄製設定、執行時的面板 | `workers`、`on_crash`、`taps:`、參數面板 |
| [10. 錄製與重播](10-replay.md) | 回放錄製檔，以錄製檔重播與離線評估 | fw viewer、mcap driver、job 模式 |
| [11. 在模擬裡跑](11-sim.md) | 同一張圖接到 Isaac Sim 的 rover：感測器改由世界送來 | robot 根目錄、`robots:`、sim target、綁定、reset、lockstep |
| [12. 控制迴圈](12-control-loop.md) | 任務的速度命令轉成輪速，固定頻率地讀回、計算、送出，並能緊急停止；real 下推動假的馬達，sim 下推動 rover 的輪子；輪半徑等數值由機器人提供 | device、致動者、group、`FW_HARDWARE` 與 `robot://`、TypeAdapter |

## 完成後的資料流

![完成後的 ekf_nav：5 個行程框 sense、est、mission、io、drive，以及它們之間的資料流](../img/ui-canvas-flow.png)

圖是編輯器的畫布（可開啟圖檔放大）。實線是同一個框內的連線，虛線跨框。`ros` 發布 `/nav/pose`、`/nav/status`、`/nav/map` 與 `/nav/cmd_vel`，`tf` 發布 `/tf`，`reset` 把 `/nav/reset` 服務接到 `ekf`。`drive` 框裡洋紅色虛線的節點是控制迴圈 `drive_loop`（第 11 步），畫布把它的三個 block 收合在裡面，`estop` 收 `/nav/estop`。為求清晰，圖中省略各 block 的 `params` 所接的參數檔、`ekf.last` 的 `state://` 與 `out://` 連線，以及只用來示範崩潰的 `chaos`。

## 介面與程式碼的分工

fw 的開發分成兩種工作。**架構與資料流**（有哪些 block、各有哪些埠、分成幾個行程、資料如何流動）在 VS Code 的畫布上決定；**函式的細節**（一個處理函式收到資料後做什麼）才寫成 C++。

| 要決定的事 | 在哪裡做 | 產生或修改的檔案 |
|---|---|---|
| 建立專案 | 命令面板 `fw: New project` | 整個專案資料夾 |
| 參數結構、簡單的資料型別 | 畫布的 `New block…`，種類選 `parameters` 或 `type` | `params/`、`types/` 下的標頭 |
| 新 block 的種類、名稱、埠、型別、觸發方式 | 畫布的 `New block…` 問答 | `drivers/`、`algorithms/` 下的 `.cpp` 骨架 |
| 處理函式的本體；含陣列或容器的型別；自訂訊息；ROS 邊界的 block | C++ 編輯器 | `.cpp`、`.hpp`、`msg/`、`CMakeLists.txt` |
| 行程框、block 實例、連線、URI、共享資源 | 畫布 | `graphs/*.graph.yaml` |
| 行為樹的結構與介面 | 樹分頁 | `graphs/trees/*.tree.yaml` |
| 框與資源的選項、要錄製的 tap | 圖檔的文字模式 | `graphs/*.graph.yaml` |
| 參數值 | YAML 編輯器，或執行中以 `fw params` 調整 | `config/*.yaml` |
| 執行、停止、觀察 | 畫布與 fw viewer | `out/runs/` 下的錄製檔 |

介面的問答最終執行的是 `fw scaffold`。各步驟在問答的表格之後都附上等效的指令，不使用介面時可以直接在終端機執行，產生的檔案相同。

## 關於本教學的驗證

每一步都在 `fw-humble:0.1.0` 的容器中，從 `fw: New project` 開始依序在 VS Code 裡實際操作過：問答、畫布上的拖放與拉線、Build、Run 與各個面板。文中的截圖取自這次操作。手寫的程式碼取自本教學的文字本身，所以每一步結束時的專案都建置並執行過。操作用的腳本在 [`fw/docs/tours/`](../tours/README.md)，介面改動後可以重跑。

第 12 步（控制迴圈）的 real 部分同樣以 tours 的腳本操作過（`s11a`、`s11b`，當時它是第 11 步，而且硬體參數還在 `DriveParams` 裡），包括 group 的建立、Run 與 `/nav/estop` 的緊急停止；開頭的畫布圖則由 `canvas.sh` 產生。這一步需要比 `fw-humble:0.1.0` 映像內更新的 fw 與編輯器，操作時是在容器內另外安裝的（見 [tours 的說明](../tours/README.md)）。第 11 步（模擬）與 2026-11-29 改寫後的第 12 步還沒有 tours 的腳本：第 12 步改寫後，是從第 11 步結束時的專案照文字做過一遍（每個指令、建置、兩個 target 的 `fw check`、Run · real 與 `/nav/estop`），沒有經過 VS Code，也沒有連上世界。

---

下一步：[1. 準備環境](01-setup.md)

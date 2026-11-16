[fw 教學](../README.md) › 範例教學

# 範例教學：從空資料夾做出 ekf_nav

這份教學從一個空的資料夾開始，一步一步做出完整的專案 `ekf_nav`。每一步都只用到前面已經做好的東西，結束時專案都能建置、能執行，並說明怎麼確認結果。請依序閱讀；需要了解某個機制的來龍去脈時，再循文中的連結到[概念說明](../README.md#概念)。

`ekf_nav` 是一台在半徑 10 公尺的圓上等速行駛的模擬機器人：以 EKF 融合 IMU、輪速與 GPS 定位，用光達建立佔據格地圖，維護一張位姿圖，並以行為樹執行巡邏與充電的任務。完成後的專案在 [`fw/examples/ekf_nav/`](../../examples/ekf_nav/)，與照著本教學做出來的內容相同，可以隨時對照。

## 步驟

| 步驟 | 做出什麼 | 第一次用到的機制 |
|---|---|---|
| [1. 準備環境](01-setup.md) | 映像與兩個 VS Code 擴充功能 | |
| [2. 建立專案](02-project.md) | 空的專案，執行內附的範例圖 | 專案結構、建置、畫布 |
| [3. 第一個 driver](03-first-driver.md) | 模擬 IMU，放上自己的圖 | 參數結構、driver、`New block…`、`config://` |
| [4. 定位](04-ekf.md) | 輪速、GPS 與 EKF | 自訂型別、自訂訊息、class 形式的 algorithm、tap |
| [5. 接上 ROS](05-ros.md) | `/nav/pose`、`/nav/status`、`/nav/reset` | ROS 邊界、分框、service |
| [6. 光達與地圖](06-mapping.md) | 掃描校正、匹配、佔據格地圖 | 共享資源、`VIEW`、回饋 |
| [7. 位姿圖](07-pose-graph.md) | 關鍵幀、位姿圖、最佳化、TF | 鎖外計算、資源存檔、`state://`、`out://` |
| [8. 任務](08-mission.md) | 電池與巡邏、充電的行為樹 | 行為樹、BT algorithm、子樹 |
| [9. 選項與觀察](09-options.md) | 框的選項、錄製設定、執行時的面板 | `workers`、`on_crash`、`taps:`、參數面板 |
| [10. 錄製與重播](10-replay.md) | 回放錄製檔，以錄製檔重播與離線評估 | fw viewer、mcap driver、job 模式 |

## 完成後的資料流

```text
框 sense                 框 est                                                  框 io
 imu ───────────────────► ekf ─ pose ──────────────────────────────────────────► ros ─► /nav/pose
 wheel ─────────────────►  │  ─ status ────────────────────────────────────────►     ─► /nav/status
 gps ───────────────────►  │  ─ state ─┬► tfm ─ tf ────────────────────────────► tf  ─► /tf
                           ▲           ├► kfr ─ kf ─► pg ─ problem ─► opt
                      corr │           │              ▲ └──── result ◄─┘
 lidar ─ cloud ─► deskew ──┴► match    │           資源 graph
                    └─ scan ─► paint   │
                         資源 grid ────┴► export ─ map ────────────────────────►     ─► /nav/map
 /nav/reset ─► reset ─► ekf
                                         框 mission
 ekf.pose ─────────────────────────────► mission（行為樹）─ cmd ───────────────►     ─► /nav/cmd_vel
                                           ▲ battery   │ charging
                                          bat ◄────────┘
```

## 介面與程式碼的分工

fw 的開發分成兩種工作。**架構與資料流**（有哪些 block、各有哪些埠、分成幾個行程、資料怎麼流）在 VS Code 的畫布上決定；**函式的細節**（一個處理函式收到資料後做什麼）才寫成 C++。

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

介面的問答最後執行的是 `fw scaffold`。各步驟在問答的表格之後都附上等效的指令，不使用介面時可以直接在終端機執行，產生的檔案相同。

## 關於本教學的驗證

每一步都在 `fw-humble:0.1.0` 的容器中，從 `fw: New project` 開始依序在 VS Code 裡實際操作過：問答、畫布上的拖放與拉線、Build、Run 與各個面板。文中的截圖取自這次操作。手寫的程式碼取自本教學的文字本身，所以每一步結束時的專案都建置並執行過。操作用的腳本在 [`fw/docs/tours/`](../tours/README.md)，介面改動後可以重跑。

---

下一步：[1. 準備環境](01-setup.md)

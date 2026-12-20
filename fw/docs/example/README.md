[fw 教學](../README.md) › 範例教學

# 範例教學：ORB-SLAM3 與雙輪機器人

這份教學以兩個專案說明 fw，兩者是 fw repo 的 git submodule：

| 專案 | 位置 | 內容 | 本教學的做法 |
|---|---|---|---|
| `orb_slam3_fw` | [`fw/examples/orb_slam3_fw/`](../../examples/orb_slam3_fw/) | ORB-SLAM3 的雙目＋IMU 版本，以 fw 的 block、行為樹與共享資源重寫：讀 EuRoC 的 `.mcap`，輸出機體的位姿；整個 SLAM 匯出成一個子圖 | **A 章**：專案已經完成（約兩萬行 C++），讀者在其中逐章組一張自己的圖，每章加入一段、執行並觀察；演算法的程式只導讀與 fw 有關的部分 |
| `diffbot_fw` | [`fw/examples/diffbot_fw/`](../../examples/diffbot_fw/) | 雙輪差速機器人的控制，從馬達的力矩到走到目標：輪速 PID、運動學、里程計、ROS 邊界，以及一個可替換的控制器子圖 | **B 章**：從空資料夾做出整個專案，在不需要模擬器的測試世界（`fw_sim_mock`）上執行 |

兩條線最後在 B6 會合：雙輪機器人的控制器改以 ORB-SLAM3 的位姿為回饋，ORB-SLAM3 以已安裝套件的子圖放進機器人的圖裡。

## 怎麼讀

先讀 A0（環境與資料）。之後 A 章與 B 章互不相依，可以先做任一條，但兩條都做完才讀 B6。初次接觸 fw 的讀者建議先做 B 章：專案小、每一行程式都由自己寫出，能較快看到 block、圖與執行的全貌；A 章則示範大型演算法如何拆成 block、行為樹與共享資源。

各章只說明用到的部分；需要某個機制的完整規則時，循文中的連結參閱[概念說明](../README.md#概念)。

B 章每一章結束時專案應有的樣子，是 `diffbot_fw` 的 `tutorial` 分支上的一個 commit，記在 [`examples/tutorial.yaml`](../../examples/tutorial.yaml)（`b1` … `b6`；`start` 是 `fw new` 做出的樣子）。要拿自己的專案和某章結束時比對，或不做前面幾章直接從某章開始，就取出那個 commit：先 `git -C <fw>/examples/diffbot_fw fetch origin tutorial`，再 `git -C <fw>/examples/diffbot_fw diff <commit>` 或 `git archive <commit>`。

| 章 | 專案 | 完成的內容 | 首次使用的機制 |
|---|---|---|---|
| [A0. 環境與資料](a0-start.md) | — | 映像、擴充功能、兩個子專案、EuRoC 資料 | dev container、submodule |
| [A1. 讀取錄製檔](a1-bag-driver.md) | orb | 建置專案；自己的第一張圖：mcap driver 與 tap | 專案結構、driver、參數、`config://`、`bags://`、tap |
| [A2. 特徵擷取與匹配](a2-features.md) | orb | ORB 特徵與雙目匹配接到 driver 之後 | 自訂型別、class 形式的 algorithm、`sync`、佇列、GPU 資源 |
| [A3. Tracking 與 local mapping](a3-tracking-mapping.md) | orb | IMU 預積分、tracking 與 local mapping 的行為樹，第一條軌跡 | 行為樹、BT algorithm、子樹、`versioned` 資源、鎖外計算、`wake`、fs plugin、`on_error` |
| [A4. Loop closing](a4-loop-closing.md) | orb | 迴圈偵測、修正與全域 BA | 單一寫入者、環的規則、分段迭代 |
| [A5. Job 模式與評估](a5-job-evaluation.md) | orb | 跑完整段資料、與真值比較（ATE）、在 viewer 中回放 | lossless、job 模式、錄製、`fw rec`、`fw bt trace`、fw viewer 的回放 |
| [A6. 子圖與打包](a6-subgraph-package.md) | orb | 整個 SLAM 抽成子圖、打包成 `.deb`、安裝 | 子圖的介面與私有資源、Extract to Subgraph、`fw pack`、`fw packages` |
| [B1. 機器人與測試世界](b1-robot-sim.md) | diffbot | 新專案、機器人描述、在測試世界裡啟動 | `fw new`、`robot.yaml`、`robots:`、sim target、`fw_sim_mock` |
| [B2. 馬達與編碼器](b2-motors.md) | diffbot | 兩輪的型別、馬達的 device、在測試世界裡的綁定 | 自訂型別與 TypeAdapter、device、`FW_HARDWARE` 與 `robot://`、`sim:` 綁定 |
| [B3. 輪速控制迴圈與緊急停止](b3-wheel-loop.md) | diffbot | 2 ms 的讀取、估測、PID、寫入；運動學；`/cmd_vel` 與 `/estop` | 致動者與 `SAFE_STOP`、watchdog、group、ROS 輸入、lockstep、執行中調整參數 |
| [B4. 里程計與 ROS](b4-odom-ros.md) | diffbot | `/odom`、`/tf`；重設里程計的服務 | 多個處理函式、`SERVES`、ROS 輸出、TF、service、分框 |
| [B5. 控制器的插槽](b5-controller-slot.md) | diffbot | 走到 `/goal_pose` 的控制器，以子圖放入 | 子圖介面、Extract to Subgraph、替換實作、`ctx.report` |
| [B6. 系統組合](b6-system.md) | 兩者 | 控制器改以 ORB-SLAM3 的位姿為回饋 | `pkg://` 子圖、已安裝的套件、`systems/`、只存在於世界的 block |

## 介面與程式碼的分工

fw 的開發分成兩種工作。**架構與資料流**（有哪些 block、各有哪些埠、分成幾個行程、資料如何流動）在 VS Code 的畫布上決定；**函式的細節**（一個處理函式收到資料後做什麼）才寫成 C++。

| 要決定的事 | 在哪裡做 | 產生或修改的檔案 |
|---|---|---|
| 建立專案 | 命令面板 `fw: New project` | 整個專案資料夾 |
| 參數結構、簡單的資料型別 | 畫布的 `New block…`，種類選 `parameters` 或 `type` | `params/`、`types/` 下的標頭 |
| 新 block 的種類、名稱、埠、型別、觸發方式 | 畫布的 `New block…` 問答 | `drivers/`、`algorithms/`、`devices/` 下的 `.cpp` 骨架 |
| 處理函式的本體；含陣列或容器的型別；ROS 邊界的 block | C++ 編輯器 | `.cpp`、`.hpp`、`CMakeLists.txt` |
| 行程框、block 實例、連線、URI、共享資源、子圖 | 畫布 | `graphs/*.graph.yaml`、`graphs/subgraphs/*.subgraph.yaml` |
| 行為樹的結構與介面 | 樹分頁 | `graphs/trees/*.tree.yaml` |
| 參數值 | YAML 編輯器，或執行中以參數面板、`fw params` 調整 | `config/*.yaml` |
| 執行、停止、觀察 | 畫布與 fw viewer | `out/runs/` 下的錄製檔 |

介面的問答最終執行的是 `fw scaffold`。各章在問答之後都附上等效的指令，不使用介面時可以直接在終端機執行，產生的檔案相同。

## 關於本教學的驗證

B 章的每個指令、建置、`fw check` 與在測試世界中的執行，都從空資料夾依本文的文字在 fw 的開發容器中做過一遍；完成後的專案與 [`fw/examples/diffbot_fw/`](../../examples/diffbot_fw/) 相同（除了 `robots/diffbot/robot.yaml` 的一個 lidar，以及 `io` 中它的世界端 block `lidar`：留給之後的工作，本教學不使用），可以隨時對照。A 章的圖都在 `orb_slam3_fw` 上建置並執行過，A5 的 ATE 是實際的結果。B1–B6 畫布上的操作，另外由 ui-lab（[`ui-lab/`](../../../ui-lab/README.md)：一個只看得到畫面與文件的 agent 操作真正的 VS Code）依本文從頭走過一遍（fw v0.2.1-rc.2），卡住或誤導的地方已修正，B3–B6 附上當時的截圖。A 線的畫布操作依[編輯器的操作對照表](../reference/tools.md#fw-editor)寫成，沒有經過 ui-lab。B6 只做到 `fw check`：在 Isaac Sim 中以 ORB-SLAM3 的回饋走到目標，需要能執行 Isaac Sim 的機器，尚未驗證。

---

下一步：[A0. 環境與資料](a0-start.md)

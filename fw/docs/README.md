# fw 教學

[English](en/README.md)

fw 是建立在 ROS 2 Humble 之上的 C++17 機器人開發框架。開發者把演算法寫成一個個 **block**，再以一份**圖檔**描述 block 之間如何連接；框架負責排程、資料傳遞、參數、錄製與行程管理。同一個行程內的 block 以指標傳遞資料，不複製也不序列化；只有跨行程時才經由 ROS 2。

框架由下列幾個部分組成：

- **註冊 API**（`fw/fw.hpp`）：一組巨集，把函式或 class 宣告成 block，並宣告它的埠、參數與資源。
- **圖檔**（`graphs/*.graph.yaml`）：列出行程框、block 實例與連線。
- **`fw` 命令列工具**：建立專案、產生骨架、檢查與執行圖、調整參數、管理錄製檔。
- **`fw_container`**：執行一個行程框的程式，由 `fw launch` 啟動，一般不需直接使用。
- **`fw_agent`**：執行中的圖與工具之間的控制通道，需要時自動啟動。
- **ROS 邊界**（`fw/ros/*.hpp`）：與既有 topic、service、TF 及 mcap 檔相接的 block。
- **行為樹**：以樹檔描述任務流程，語意比照 BehaviorTree.CPP 4。
- **VS Code 擴充功能**：圖形編輯器 fw editor，以及回放與即時檢視用的 fw viewer。

閱讀本教學需要熟悉 C++，並對 ROS 2 的 topic、service 與 `colcon` 有基本認識；不需要事先了解 fw 的設計。框架內部的設計規則與開發紀錄不在本教學的範圍內，請參閱專案根目錄的 `docs/plans/framework/`（入口 `docs/plans/framework/README.md`）。

本文件隨框架安裝於 `share/fw/docs`（`fw docs --path` 印出其位置），英文版在 `en/`。`fw new` 建立的專案附有 Claude Code 的 skill（`.claude/skills/fw/SKILL.md`），讓 Claude Code 依需要讀取與框架同版本的英文文件。

## 怎麼讀

教學分為四個部分，各自獨立成檔，以連結相互參照：

| 部分 | 讀法 | 內容 |
|---|---|---|
| [範例教學](example/README.md) | **依序**閱讀 | 兩個專案：在完成的 ORB-SLAM3 中逐章組圖，從空資料夾做出雙輪機器人；每一章都能建置、執行並確認結果 |
| [操作指南](#操作指南) | 要做一件事時 | 一件事的步驟：在測試世界裡執行、升級 fw、除錯 |
| [概念](#概念) | 依需要查閱 | 每個機制的完整規則與理由；可以先讀[基本概念](concepts/basics.md)取得全貌 |
| [參考](#參考) | 查表 | 圖檔的鍵、註冊巨集、指令、錯誤訊息 |

第一次接觸 fw 時，建議先讀[基本概念](concepts/basics.md)（約十分鐘），再從[範例教學](example/README.md)的 A0 做起。範例教學的每一章都會連到它用到的概念。

## 範例教學

A 線（ORB-SLAM3，在完成的專案中逐章組一張圖）與 B 線（雙輪機器人，從空資料夾做起）互不相依，兩條都做完再讀 B6。說明與閱讀順序見[範例教學](example/README.md)。

- [A0. 環境與資料](example/a0-start.md)
- [A1. 讀取錄製檔](example/a1-bag-driver.md)
- [A2. 特徵擷取與匹配](example/a2-features.md)
- [A3. Tracking 與 local mapping](example/a3-tracking-mapping.md)
- [A4. Loop closing](example/a4-loop-closing.md)
- [A5. Job 模式與評估](example/a5-job-evaluation.md)
- [A6. 子圖與打包](example/a6-subgraph-package.md)
- [B1. 機器人與測試世界](example/b1-robot-sim.md)
- [B2. 馬達與編碼器](example/b2-motors.md)
- [B3. 輪速控制迴圈與緊急停止](example/b3-wheel-loop.md)
- [B4. 里程計與 ROS](example/b4-odom-ros.md)
- [B5. 控制器的插槽](example/b5-controller-slot.md)
- [B6. 系統組合](example/b6-system.md)

兩個專案在 [`fw/examples/orb_slam3_fw/`](../examples/orb_slam3_fw/) 與 [`fw/examples/diffbot_fw/`](../examples/diffbot_fw/)。

## 操作指南

| 指南 | 內容 |
|---|---|
| [在測試世界裡執行圖](guides/sim-world.md) | 開世界、在圖裡綁定、檢查與執行 |
| [升級 fw](guides/upgrade-fw.md) | 重建專案、確認套件與圖、更新開發容器 |
| [測試 block](guides/testing.md) | `fw_add_test()`、context 的替身、測試 device、一起測試幾個 block |
| [除錯](guides/debugging.md) | 從哪裡著手、紀錄檔、gdb、回報問題 |

## 概念

概念篇的程式片段大多取自 [`fw/tests/fixtures/ekf_nav/`](../tests/fixtures/ekf_nav/)：一個以假感測器做 EKF 定位、建圖、位姿圖與任務樹的測試專案。它是框架測試用的，不是教學；照著做請看上面的範例教學。

| 主題 | 內容 | 小節 |
|---|---|---|
| [基本概念](concepts/basics.md) | block、埠、圖、行程框、觸發、時間戳記、執行緒、錯誤、生命週期。其他各篇都以它為基礎 | [block、埠與圖](concepts/basics.md#block埠與圖)、[行程框](concepts/basics.md#行程框)、[資料的所有權與零複製](concepts/basics.md#資料的所有權與零複製)、[觸發](concepts/basics.md#觸發)、[時間戳記](concepts/basics.md#時間戳記)、[執行緒與重入](concepts/basics.md#執行緒與重入)、[錯誤處理](concepts/basics.md#錯誤處理)、[生命週期](concepts/basics.md#生命週期) |
| [專案的結構與建置](concepts/project.md) | 資料夾的用途、`fw_add_blocks()`、建置與執行的循環 | [專案的結構](concepts/project.md#專案的結構)、[建置與執行](concepts/project.md#建置與執行) |
| [Driver](concepts/driver.md) | 主動讀取感測器的 block | [第一個 driver](concepts/driver.md#第一個-driver)、[DriverContext](concepts/driver.md#drivercontext)、[每筆都不能遺失的資料](concepts/driver.md#每筆都不能遺失的資料)、[資料的結束](concepts/driver.md#資料的結束) |
| [Device 與致動者](concepts/device.md) | 實體連線的 block 與寫它的 block：安全停止、watchdog、緊急停止、重播時不開啟 | [Device](concepts/device.md#device)、[致動者](concepts/device.md#致動者)、[SAFE_STOP](concepts/device.md#safe_stop)、[Watchdog](concepts/device.md#watchdog)、[寫入與讀取](concepts/device.md#寫入與讀取)、[重播與 job](concepts/device.md#重播與-job) |
| [控制迴圈：group](concepts/control-loop.md) | 每週期依序、固定頻率地讀回授、計算、致動，並量測抖動 | [Group](concepts/control-loop.md#group)、[抖動與超時](concepts/control-loop.md#抖動與超時)、[在編輯器裡建立](concepts/control-loop.md#在編輯器裡建立) |
| [模擬](concepts/sim.md) | 同一張圖在機器人上與模擬的世界裡執行：sim target、把 device 與 driver 綁到世界、bridge、時間 | [機器人與世界](concepts/sim.md#機器人與世界)、[把 block 綁到世界](concepts/sim.md#把-block-綁到世界)、[bridge 做什麼](concepts/sim.md#bridge-做什麼)、[執行](concepts/sim.md#執行)、[世界重新開始時](concepts/sim.md#世界重新開始時)、[lockstep](concepts/sim.md#lockstep)、[時間](concepts/sim.md#時間) |
| [參數](concepts/params.md) | 參數結構、參數檔、熱更新、執行中調整 | [宣告參數結構](concepts/params.md#宣告參數結構)、[把參數接到 block](concepts/params.md#把參數接到-block)、[熱更新](concepts/params.md#熱更新)、[執行中調整參數](concepts/params.md#執行中調整參數)、[分組與持久化](concepts/params.md#分組與持久化)、[由演算法提出參數](concepts/params.md#由演算法提出參數) |
| [Algorithm：函式形式](concepts/algorithm-function.md) | 一個觸發來源的 block：註冊、參數形式、`latest`、佇列、定時、`sync`、平行運算 | [註冊](concepts/algorithm-function.md#註冊)、[參數的順序與形式](concepts/algorithm-function.md#參數的順序與形式)、[latest 埠](concepts/algorithm-function.md#latest-埠)、[佇列](concepts/algorithm-function.md#佇列)、[定時執行](concepts/algorithm-function.md#定時執行)、[sync](concepts/algorithm-function.md#sync)、[Context 與平行運算](concepts/algorithm-function.md#context-與平行運算)、[其他選項](concepts/algorithm-function.md#其他選項) |
| [Algorithm：class 形式](concepts/algorithm-class.md) | 多個觸發來源或需要狀態的 block：`ON`、`ON_PERIOD`、生命週期回呼 | [單一處理函式](concepts/algorithm-class.md#單一處理函式)、[多個處理函式](concepts/algorithm-class.md#多個處理函式)、[處理函式的參數順序](concepts/algorithm-class.md#處理函式的參數順序)、[ON_PERIOD](concepts/algorithm-class.md#on_period)、[等待時間的偵測](concepts/algorithm-class.md#等待時間的偵測)、[生命週期回呼與資料結束](concepts/algorithm-class.md#生命週期回呼與資料結束)、[ON_SYNC 與 SYNC_TIMEOUT](concepts/algorithm-class.md#on_sync-與-sync_timeout) |
| [資料型別](concepts/types.md) | 行程內型別、ROS 訊息、自訂訊息、`VIEW`、`TypeAdapter` | [行程內型別](concepts/types.md#行程內型別)、[ROS 訊息](concepts/types.md#ros-訊息)、[自訂訊息](concepts/types.md#自訂訊息)、[VIEW](concepts/types.md#view)、[TypeAdapter](concepts/types.md#typeadapter) |
| [共享資源](concepts/resources.md) | 多個 block 讀寫的狀態：鎖、鎖外計算、copy-on-write、存檔 | [宣告與使用](concepts/resources.md#宣告與使用)、[鎖](concepts/resources.md#鎖)、[長時間運算：鎖外計算](concepts/resources.md#長時間運算鎖外計算)、[版本事件](concepts/resources.md#版本事件)、[versioned 與 copy-on-write 型別](concepts/resources.md#versioned-與-copy-on-write-型別)、[存檔與載入](concepts/resources.md#存檔與載入)、[快照](concepts/resources.md#快照)、[fw::File](concepts/resources.md#fwfile) |
| [分塊地圖：fw::TiledMap](concepts/tiled-map.md) | 地圖這類大而局部更新的資料：tile 與鍵的設計、COW 型別、快照與 versioned 資源、差異、大於記憶體的工作集 | [設計 tile 與鍵](concepts/tiled-map.md#設計-tile-與鍵)、[基本操作](concepts/tiled-map.md#基本操作)、[COW 型別](concepts/tiled-map.md#cow-型別)、[以快照送出](concepts/tiled-map.md#以快照送出)、[作為 versioned 資源](concepts/tiled-map.md#作為-versioned-資源)、[只處理變動的部分](concepts/tiled-map.md#只處理變動的部分)、[記憶體](concepts/tiled-map.md#記憶體)、[大於記憶體：fw::WorkingSet](concepts/tiled-map.md#大於記憶體fwworkingset) |
| [環與回饋](concepts/feedback.md) | 圖上的環要符合的規則 |  |
| [呼叫連線](concepts/calls.md) | block 之間的請求與回應：`SERVES` 與 `CALLS` |  |
| [檔案與 URI](concepts/files.md) | `config://`、`out://`、`state://`、`data://`、`bags://` 與檔案 plugin | [內建的前綴](concepts/files.md#內建的前綴)、[out://](concepts/files.md#out)、[state://](concepts/files.md#state)、[讀取檔案的 plugin](concepts/files.md#讀取檔案的-plugin)、[寫入檔案的 plugin](concepts/files.md#寫入檔案的-plugin) |
| [行程框與 ROS 邊界](concepts/boxes-ros.md) | 分框的規則與代價、跨框連線、ROS topic、service、TF、優先權與崩潰 | [分框](concepts/boxes-ros.md#分框)、[跨框連線](concepts/boxes-ros.md#跨框連線)、[ROS topic](concepts/boxes-ros.md#ros-topic)、[ROS service 與 TF](concepts/boxes-ros.md#ros-service-與-tf)、[優先權與崩潰處理](concepts/boxes-ros.md#優先權與崩潰處理) |
| [行為樹](concepts/behavior-tree.md) | 樹檔、BT algorithm、鍵與埠、與 BehaviorTree.CPP 互通 | [任務的樹](concepts/behavior-tree.md#任務的樹)、[BT algorithm](concepts/behavior-tree.md#bt-algorithm)、[鍵與埠](concepts/behavior-tree.md#鍵與埠)、[樹檔](concepts/behavior-tree.md#樹檔)、[behavior block 的行為](concepts/behavior-tree.md#behavior-block-的行為)、[與 BehaviorTree.CPP、Groot 互通](concepts/behavior-tree.md#與-behaviortreecppgroot-互通) |
| [錄製、回放與重播](concepts/recording.md) | tap、錄製檔、fw viewer、重播、離線評估 | [tap](concepts/recording.md#tap)、[錄製檔](concepts/recording.md#錄製檔)、[fw viewer](concepts/recording.md#fw-viewer)、[重播](concepts/recording.md#重播)、[離線評估與 job 模式](concepts/recording.md#離線評估與-job-模式) |
| [內建 block](concepts/builtin-blocks.md) | `fw/Merge` 等內建的 block |  |
| [健康狀態與錯誤處置](concepts/health.md) | ok / degraded / error 的來源、`input_timeout`、`/diagnostics`、`on_error`、停止的順序 | [狀態的來源](concepts/health.md#狀態的來源)、[input_timeout](concepts/health.md#input_timeout)、[對外發布：/diagnostics](concepts/health.md#對外發布diagnostics)、[on_error](concepts/health.md#on_error進入-error-之後)、[停止](concepts/health.md#停止) |
| [編輯器、統計與 fw_agent](concepts/tools-agent.md) | 工具依據的 manifest、畫布與執行中的圖、統計的內容、`fw_agent` 的角色、擴充功能的設定 | [manifest](concepts/tools-agent.md#manifest工具看到的-block)、[圖檔與畫布](concepts/tools-agent.md#圖檔與畫布)、[執行時的統計](concepts/tools-agent.md#執行時的統計)、[fw_agent](concepts/tools-agent.md#fw_agent)、[擴充功能的設定](concepts/tools-agent.md#擴充功能的設定) |
| [版本與 ABI](concepts/versioning.md) | fw 版本與 ABI 標記、載入時的檢查、`fw packages` 的狀態、`.deb` 的版本綁定、升級的步驟另見[升級 fw](guides/upgrade-fw.md) | [載入時的檢查](concepts/versioning.md#載入時的檢查)、[什麼變更會提升 ABI](concepts/versioning.md#什麼變更會提升-abi)、[.deb 套件的相依](concepts/versioning.md#deb-套件的相依) |

## 參考

| 主題 | 內容 |
|---|---|
| [圖檔](reference/graph-file.md) | 圖檔的所有鍵 |
| [註冊巨集](reference/macros.md) | 註冊巨集一覽 |
| [埠的宣告與參數形式](reference/ports.md) | 埠的宣告與處理函式的參數形式 |
| [指令](reference/commands.md) | `fw` 的所有指令 |
| [錯誤訊息](reference/errors.md) | 常見的錯誤訊息與處理方式 |
| [開發工具](reference/tools.md) | `fw scaffold` 與 fw editor 的操作對照表 |
| [spec](reference/spec.md) | 以 JSON 描述 block 與型別：`fw spec`、`fw scaffold --spec` |
| [基準測試](reference/benchmarks.md) | 執行基準測試、比較兩次結果、判讀即時性／記憶體／CPU 與 Burst 報告 |
| [已知限制](reference/limits.md) | 目前做不到的事 |
| [模擬器協定](reference/sim-protocol.md) | 與模擬器之間的機器人描述、控制訊息與時間 |

## 我想要……

| 目的 | 看這裡 |
|---|---|
| 建立一個新的 block | [A1](example/a1-bag-driver.md)（driver）、[A2](example/a2-features.md)（algorithm）、[B2](example/b2-motors.md)（device）；編輯器見[區塊編輯器](reference/tools.md#區塊編輯器)，指令見 [fw scaffold](reference/tools.md#fw-scaffold)，以 JSON 描述見 [spec](reference/spec.md) |
| 為既有的 block 加一個埠 | [修改既有的 block](reference/tools.md#修改既有的-block)；指令見 [fw spec apply](reference/spec.md#fw-spec-apply) |
| 定義參數並在執行中調整 | [參數](concepts/params.md)、[B3 的執行](example/b3-wheel-loop.md#b35-執行) |
| 定義自己的資料型別或訊息 | [資料型別](concepts/types.md)、[A2.1](example/a2-features.md#a21-型別)、[B2.1](example/b2-motors.md#b21-兩輪的型別) |
| 讓多個 block 共用一份狀態 | [共享資源](concepts/resources.md)、[A3.4](example/a3-tracking-mapping.md#a34-兩棵樹共用地圖versioned) |
| 存放地圖或其他分塊的大型資料 | [分塊地圖：fw::TiledMap](concepts/tiled-map.md)、[A3.4](example/a3-tracking-mapping.md#a34-兩棵樹共用地圖versioned) |
| 驅動馬達、手臂等實體 | [B2](example/b2-motors.md)、[B3](example/b3-wheel-loop.md)、[Device 與致動者](concepts/device.md) |
| 在模擬器裡跑同一張圖 | [在測試世界裡執行圖](guides/sim-world.md)、[B1](example/b1-robot-sim.md)、[模擬](concepts/sim.md)、[模擬器協定](reference/sim-protocol.md) |
| 固定頻率、依序執行的控制迴圈 | [B3](example/b3-wheel-loop.md#b34-group-與圖)、[控制迴圈：group](concepts/control-loop.md) |
| 升級 fw 之後重新建置專案 | [升級 fw](guides/upgrade-fw.md) |
| 執行耗時的運算而不阻塞其他 block | [長時間運算：鎖外計算](concepts/resources.md#長時間運算鎖外計算)、[Context 與平行運算](concepts/algorithm-function.md#context-與平行運算) |
| 與既有的 ROS 節點通訊 | [B4](example/b4-odom-ros.md)、[行程框與 ROS 邊界](concepts/boxes-ros.md) |
| 把 block 分到不同的行程 | [分框](concepts/boxes-ros.md#分框) |
| 撰寫任務流程 | [A3.2](example/a3-tracking-mapping.md#a32-tracking-的行為樹)、[行為樹](concepts/behavior-tree.md) |
| 讀寫檔案、跨執行保留資料 | [檔案與 URI](concepts/files.md)、[A3.6](example/a3-tracking-mapping.md#a36-詞彙檔fs-plugin) |
| 觀察圖內的資料 | [tap](concepts/recording.md#tap)、[B1.5](example/b1-robot-sim.md#b15-在世界裡執行) |
| 錄製、回放、以錄製檔重播 | [A5](example/a5-job-evaluation.md)、[錄製、回放與重播](concepts/recording.md) |
| block 出錯時自動重啟或停止 | [on_error](concepts/health.md#on_error進入-error-之後)、[優先權與崩潰處理](concepts/boxes-ros.md#優先權與崩潰處理) |
| 解讀詳情面板的統計 | [執行時的統計](concepts/tools-agent.md#執行時的統計) |
| 量測框架的延遲、記憶體與 CPU 成本 | [基準測試](reference/benchmarks.md) |
| 不執行圖就測試一個 block | [測試 block](guides/testing.md) |
| 處理函式未執行、建置或檢查失敗 | [除錯](guides/debugging.md)、[錯誤訊息](reference/errors.md) |
| 讓 Claude Code 讀取本文件 | `fw docs --path`、[指令](reference/commands.md) |
| 查圖檔某個鍵的意思 | [圖檔](reference/graph-file.md) |

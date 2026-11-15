# fw 教學

## 簡介

fw 是建立在 ROS 2 Humble 之上的 C++17 機器人開發框架。開發者把演算法寫成一個個 **block**，再以一份**圖檔**描述 block 之間如何連接；框架負責排程、資料傳遞、參數、錄製與行程管理。同一個行程內的 block 以指標傳遞資料，不複製也不序列化；只有跨行程時才經由 ROS 2。

框架由下列幾個部分組成，本教學依序介紹：

- **註冊 API**（`fw/fw.hpp`）：一組巨集，把函式或 class 宣告成 block，並宣告它的埠、參數與資源。
- **圖檔**（`graphs/*.graph.yaml`）：列出行程框、block 實例與連線。
- **`fw` 命令列工具**：建立專案、產生骨架、檢查與執行圖、調整參數、管理錄製檔。
- **`fw_container`**：執行一個行程框的程式，由 `fw launch` 啟動，一般不需直接使用。
- **`fw_agent`**：執行中的圖與工具之間的控制通道，需要時自動啟動。
- **ROS 邊界**（`fw/ros/*.hpp`）：與既有 topic、service、TF 及 mcap 檔相接的 block。
- **行為樹**：以樹檔描述任務流程，語意比照 BehaviorTree.CPP 4。
- **VS Code 擴充功能**：圖形編輯器 fw editor，以及回放與即時檢視用的 fw viewer。

本教學依循一個原則：**架構與資料流在介面上決定，函式的細節才寫成程式碼。**第 3 章以 VS Code 的畫布把一個專案從空的資料夾做到可以執行，是整份教學的主線；第 4 章起逐一說明畫布背後的程式碼與圖檔，可以依需要查閱。

本教學以一個完整的專案 `ekf_nav` 貫穿各章。它是一台在平面上繞圈的模擬機器人：以 EKF 融合 IMU、輪速與 GPS 定位，用光達建立佔據格地圖，並以行為樹執行巡邏與充電的任務。專案的原始碼在 [`fw/examples/ekf_nav/`](../examples/ekf_nav/)，文中引用的程式都取自該處，可以照著建置與執行。少數 `ekf_nav` 沒有用到的功能，另以獨立的小範例說明。

閱讀本教學需要熟悉 C++，並對 ROS 2 的 topic、service 與 `colcon` 有基本認識；不需要事先了解 fw 的設計。框架內部的設計規則與開發紀錄不在本教學的範圍內，請參閱專案根目錄的 `robot-framework-plan.md`。

---

## 1. 基本概念

### 1.1 block、埠與圖

block 是 fw 的基本單位。一個 block 通常就是一個 C++ 函式或一個 class，它有若干具名、具型別的**輸入埠**與**輸出埠**。block 依來源分為三種：

- **algorithm**：被動執行。資料到達或計時器到期時，由框架呼叫它的處理函式。
- **driver**：主動執行。框架給它一條專屬的執行緒，由它自己的迴圈讀取感測器並送出資料。
- **ROS 邊界**：把圖內的埠接到圖外的 ROS topic、service 或 TF。

開發者不直接呼叫處理函式，只以註冊巨集把它登記給框架：

```cpp
void tf_maker(const nav::EkfState& s, geometry_msgs::msg::TransformStamped& tf) { /* ... */ }

FW_REGISTER_ALGORITHM(tf_maker,
    INPUTS(("state", nav::EkfState, trigger, QUEUE(2, drop_oldest))),
    OUTPUTS(("tf", geometry_msgs::msg::TransformStamped)));
```

程式碼只宣告 block「有哪些埠」，不決定埠「接到誰」。接線寫在圖檔裡：

```yaml
boxes:
  est:
    blocks:
      ekf: { algorithm: Ekf }
      tfm: { algorithm: tf_maker }
edges:
  - ekf.state -> tfm.state
```

`tfm` 是這個**實例**的名稱，`tf_maker` 是註冊時的**型別**名稱。同一個型別可以在圖上出現多次，各實例互相獨立；連線一律使用實例名稱，寫成 `實例.埠`。因為接線與程式分離，同一個 block 不需修改就能用在不同的圖上，例如現場執行的圖與離線重播的圖（第 15 章）。

一個輸出埠可以接到多個輸入埠；反過來，**一個輸入埠只能有一條上游連線**。需要匯集多個來源時，為每個來源各開一個埠，或使用內建的 `fw/Merge`（第 16 章）。

### 1.2 行程框

圖上的 block 分屬若干個**行程框**（box，以下簡稱框）。一個框就是一個作業系統行程，擁有自己的 worker 執行緒池。框內的連線由框架直接傳遞指標；跨框的連線則自動轉為 ROS 2 的 topic，資料在邊界序列化。

如何分框由圖檔決定，與程式碼無關。把所有 block 放在同一個框效能最好；需要崩潰隔離、不同的排程優先權，或要把對外通訊與核心運算分開時才分框。第 13 章說明分框的規則與代價。

### 1.3 資料的所有權與零複製

框架在框內以 `shared_ptr<const T>` 傳遞每一筆資料。處理函式如何取得資料，由參數的型別決定：

| 參數型別 | 行為 |
|---|---|
| `const T&` | 借用。不複製，函式返回後不得再使用 |
| `Msg<T>` | 持有。不複製，只增加參考計數，可存入成員供之後使用，並可讀取時間戳記 |
| `T` | 取得一份可修改的複本，由框架負責複製 |

經由埠流動的資料一律是唯讀的：同一筆資料可能同時被多個下游使用，型別系統因此禁止修改。幾百 MB 的影像或點雲在框內傳遞沒有額外成本，原因就在這裡。需要多方修改的狀態不經由埠，而是宣告為共享資源（第 9 章）。

### 1.4 觸發

每個輸入埠都宣告一種觸發策略，決定資料到達時是否執行處理函式：

| 策略 | 資料到達時 |
|---|---|
| `trigger` | 排入佇列，執行處理函式 |
| `latest` | 不執行；只保留最新一筆，供處理函式執行時讀取 |
| `sync` | 與其他 `sync` 埠依時間戳記配對，湊齊一組才執行 |

除了資料之外，block 也可以由計時器觸發（`PERIOD`）。一個 block 可以有多個觸發來源，此時每個來源各有自己的處理函式（第 7 章）。

`latest` 埠在尚未收到任何資料時，用到它的處理函式不會執行，觸發它的資料會留在佇列中等待。這是初學時最常見的「程式沒有反應」的原因；第 6.3 節說明兩種處理方式。

### 1.5 時間戳記

每一筆資料都帶有一個時間戳記（`fw::Time`，單位為奈秒），存放在資料的信封上，而不在資料內容裡。driver 送出資料時設定它，通常是感測器的取樣時間。處理函式的輸出預設繼承觸發它的那筆輸入的時間戳記，因此一筆感測器資料經過多個 block 之後，最終結果仍帶著原始的取樣時間。由計時器觸發的輸出則取當下的時鐘。

框架以信封上的時間戳記進行 `sync` 配對與延遲統計。ROS 訊息內的 `header.stamp` 屬於訊息內容，框架在圖內不會讀取或修改它；只有在 ROS 邊界上才依設定互相轉換（第 13.3 節）。

時鐘一律使用 ROS 2 的時鐘。重播 mcap 檔時設定 `use_sim_time: true`，計時器與時間戳記就會跟著錄製時的時間前進。

### 1.6 執行緒與重入

每個框有一組 worker 執行緒（數量由圖檔的 `workers` 設定，預設為 2），處理函式在其中執行。每個 driver 另有一條自己的執行緒，只負責讀取裝置與送出資料。

同一個 block 實例的所有處理函式與生命週期回呼彼此互斥，絕不會同時執行。class 的成員變數因此不需要加鎖。這項保證的代價是：某個處理函式執行很久時，同一個 block 其他埠的資料只能等待。框架會偵測這種情形並提出警告（第 7.5 節）。

block 需要在內部平行運算時，以 `OPTIONS(THREADS(n))` 宣告所需的執行緒數，並使用 `fw::parallel_for`；不建議自行建立執行緒（第 6.7 節）。

### 1.7 錯誤處理

處理函式拋出的例外由框架捕捉。該次執行被略過，block 的健康狀態轉為 degraded，之後照常處理下一筆資料；行程不會因此結束。一個統計視窗內沒有再發生例外時，狀態自動恢復。

框架不會因為例外的次數多寡而判定 block 已經損壞，這個判斷屬於開發者：處理函式可以呼叫 `ctx.report(fw::Health::error, "原因")` 明確回報，圖檔再以 `on_error` 指定此時要回報、重啟該 block 還是停止整個框（第 19.1 節）。

段錯誤之類的崩潰無法在行程內處理，只能靠分框隔離。框崩潰後是否重啟，由圖檔的 `on_crash` 設定（第 13.5 節）。

### 1.8 生命週期

每個框依序經歷 configure、activate、deactivate、cleanup 四個階段，對應 ROS 2 的 Lifecycle Node。資料只在 activate 與 deactivate 之間流動。block 可以為各階段註冊回呼，用來載入模型、開啟裝置或釋放資源；另有 `ON_EOS`，在上游的資料全部結束之後呼叫，用於離線處理時輸出最終結果（第 7.6 節）。

---

## 2. 開始使用

### 2.1 準備環境

需要 Docker、Node.js、VS Code 與 Dev Containers 擴充功能。fw 在容器內建置與執行；macOS 上沒有 ROS，因此 `fw launch` 一律在容器裡進行。

在 fw 原始碼的上一層資料夾執行下列指令，只需做一次：

```bash
docker build -t fw-dev:humble fw/docker
(cd fw/editor && npm ci) && (cd fw/viewer && npm ci)
fw/docker/build_base.sh
```

最後一行建出基底映像 `fw-humble:0.1.0`，其中包含 ROS 2 Humble、安裝在 `/opt/fw` 的框架，以及兩個 VS Code 擴充功能的安裝檔（`fw/editor/dist/fw-editor.vsix`、`fw/viewer/dist/fw-viewer.vsix`）。要確認環境正常，可以再執行 `fw/docker/accept_base.sh`，最後印出 `ACCEPTED` 即通過。

#### 安裝擴充功能

fw 有兩個 VS Code 擴充功能：

| 擴充功能 | ID | 用途 | 需要的環境 |
|---|---|---|---|
| fw graph editor | `fw.fw-editor` | 在畫布上編輯圖與行為樹、執行與停止、修改參數（17.2 節） | 專案與 `fw`；要執行圖必須在容器內 |
| fw recording viewer | `fw.fw-viewer` | 回放 `.mcap`、即時檢視（第 15 章） | 只回放時不需要 Docker、ROS 或 editor；即時檢視要在執行圖的容器內 |

在 `fw new` 建立的專案中不需要安裝：映像的 `/usr/local/share/fw/` 帶有兩個 `.vsix`，專案的 `devcontainer.json` 會在容器建立時把它們裝上。在容器之外使用時（在本機執行 `fw: New project`，或只回放錄製檔），以 `code` 指令安裝；只看錄製檔的話裝 viewer 即可：

```bash
code --install-extension fw/editor/dist/fw-editor.vsix
code --install-extension fw/viewer/dist/fw-viewer.vsix
```

其餘的操作如下：

```bash
# 只重新打包、不重建映像；產出同樣在 dist/
(cd fw/editor && npm run package) && (cd fw/viewer && npm run package)

# 更新到新建置的版本；版本號未變時必須加 --force，之後執行 Developer: Reload Window
code --install-extension fw/editor/dist/fw-editor.vsix --force
code --install-extension fw/viewer/dist/fw-viewer.vsix --force

# 確認已安裝，應列出 fw.fw-editor@0.1.0 與 fw.fw-viewer@0.1.0
code --list-extensions --show-versions | grep '^fw\.'

# 移除
code --uninstall-extension fw.fw-editor
code --uninstall-extension fw.fw-viewer
```

容器內的擴充功能不以 `code` 指令更新，而是重建映像後執行 `Dev Containers: Rebuild Container`；只想換掉擴充功能時，也可以在容器視窗執行 `Extensions: Install from VSIX...`。安裝 viewer 之後，在檔案總管點選 `.mcap` 就會以它開啟；兩個都安裝時，樹分頁會跟著回放的游標顯示節點狀態。

> **注意** 以 `--force` 覆蓋相同版本後重新載入視窗即生效，這一點未經實測；自動測試是從原始碼或解開的 `.vsix` 載入擴充功能，沒有經過 `code --install-extension`。

### 2.2 建立專案

以 `fw new` 建立專案，再用 VS Code 開啟並選擇 **Reopen in Container**：

```bash
docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/work" -w /work fw-humble:0.1.0 fw new demo
code demo
```

專案的 Dev Container 已經裝好兩個擴充功能。若在本機裝了 fw editor（`code --install-extension fw/editor/dist/fw-editor.vsix`，見 2.1 節「安裝擴充功能」），也可以從命令面板執行 `fw: New project`，輸入資料夾與名稱後在新視窗選擇 **Reopen in Container**，效果相同。

只想使用終端機時，以下列指令進入容器，參數與專案的 `devcontainer.json` 一致：

```bash
docker run --rm -it --network=host --ipc=host --cap-add=SYS_NICE --cap-add=SYS_PTRACE --ulimit rtprio=99 \
  -u fw -v "$PWD/demo:/workspaces/demo" -w /workspaces/demo fw-humble:0.1.0 bash
```

### 2.3 專案的結構

一個 fw 專案就是一個 `ament_cmake` package，專案資料夾本身即 colcon 工作區。各資料夾的用途是固定的，不需要另外的設定檔：

```text
demo/
├── package.xml, CMakeLists.txt
├── .devcontainer/                 開發容器的設定；硬體裝置加在 runArgs
├── drivers/<name>/                driver
├── algorithms/                    algorithm，子資料夾可自由安排
├── types/, params/                自訂型別、參數結構
├── filesystem/plugins/            自訂的檔案 plugin
├── config/  bags/  data/          config://、bags://、data:// 對應的資料夾
├── graphs/*.graph.yaml            圖檔
├── graphs/trees/*.tree.yaml       行為樹的樹檔
└── .fw/                           待確認的參數、歷史紀錄與執行輸出（不進版本控制）
```

`CMakeLists.txt` 裡的 `fw_add_blocks()` 會自動收集 `drivers/`、`algorithms/`、`types/`、`params/`、`filesystem/plugins/` 之下所有的 `.cpp`，編成一個動態函式庫。因此：

- 新增 `.cpp` 不需要修改 CMake。
- 所有檔案編進同一個函式庫，處理函式應放在匿名 `namespace` 內，以免不同檔案的同名函式互相衝突。
- block 的註冊名稱在整個專案內必須唯一。重複時建置的最後一步會失敗，訊息為 `duplicate block name`。
- `#include` 的路徑從專案根目錄起算，例如 `#include "types/nav_types.hpp"`。
- 放在其他資料夾（慣例為 `libs/`）的程式碼不會被收集，需要自行撰寫 CMake，再以 `fw_add_blocks(LIBRARIES ...)` 連結。建議把與 fw 無關的演算法核心放在這裡，block 只作為薄薄的一層轉接；這樣核心可以單獨測試，也容易跟隨上游更新。靜態函式庫要設定 `POSITION_INDEPENDENT_CODE ON`，否則連結時會出現 `recompile with -fPIC`。

### 2.4 建置與執行

`fw new` 產生的專案附有一張可以執行的範例圖。在容器內的專案資料夾執行：

```bash
colcon build
source install/setup.bash
fw check graphs/example.graph.yaml
fw launch graphs/example.graph.yaml      # Ctrl-C 停止
```

畫面上每 500 ms 出現一行 `example_print: 1 -> 2`。另一張圖 `example_job.graph.yaml` 會自行結束：數到 20 之後印出 `done after 20 value(s)`，結束碼為 0。

開發時反覆進行的就是這四個步驟。三種檔案各自對應不同的動作：

| 修改的內容 | 所在位置 | 修改後 |
|---|---|---|
| block 的埠與計算 | `.cpp` | 重新 `colcon build` |
| 連線、分框、執行緒數 | `graphs/*.graph.yaml` | 重新 `fw launch` |
| 參數的值 | `config/*.yaml` | 存檔即生效，不需重啟 |

`fw check` 只檢查不執行，會指出圖檔中的錯誤與可疑之處；`fw launch` 啟動前也會做同一套檢查。圖檔與參數檔中不認得的鍵一律視為錯誤，並附上行列號與相近的名稱，不會被默默忽略。

`colcon build` 偶爾顯示 `1 package had stderr output`，內容若只有 `GLOB mismatch!`，表示偵測到新增的檔案，可以忽略。

### 2.5 範例專案 ekf_nav

以下各章使用的 `ekf_nav` 是一台在半徑 10 公尺的圓上等速行駛的模擬機器人。它的完整資料流如下：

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

四個框的分工如下：

| 框 | 內容 | 相關章節 |
|---|---|---|
| `sense` | 四個模擬感測器 driver | 第 4 章 |
| `est` | EKF、光達處理、佔據格地圖、位姿圖。兩個共享資源 `grid` 與 `graph` 都在這個框內 | 第 6–11 章 |
| `mission` | 模擬電池與任務行為樹；設定為崩潰後自動重啟 | 第 14 章 |
| `io` | 對外的 ROS topic 與 TF，優先權調低 | 第 13 章 |

專案提供四張圖。`step1.graph.yaml` 只有 IMU、輪速、GPS 與 EKF，是最小可執行的版本；`nav_live.graph.yaml` 是完整的現場圖；`nav_replay.graph.yaml` 與 `nav_eval.graph.yaml` 以錄製檔取代感測器，分別用於一般重播與離線評估（第 15 章）。

要執行這個專案，把 `fw/examples/ekf_nav` 複製到工作目錄，以前一節的方式進入容器並建置：

```bash
cp -r fw/examples/ekf_nav . && cd ekf_nav      # 之後在容器內
colcon build && source install/setup.bash
fw check graphs/nav_live.graph.yaml
```

---

## 3. 以介面建立專案

fw 的開發分成兩種工作。**架構與資料流**——有哪些 block、各有哪些埠、分成幾個行程、資料怎麼流——在 VS Code 的畫布上決定；**函式的細節**——一個處理函式收到資料後做什麼——才寫成 C++。本章以介面把 `ekf_nav` 從空的資料夾做到可以執行，過程中只有填寫函式本體與定義資料結構時才離開介面。後續各章再逐一說明這些程式碼的寫法。

本章的每個步驟都在 `fw-humble:0.1.0` 的 Dev Container 中實際操作過，圖片取自該次操作。介面目前做不到、必須改用文字或終端機的地方，文中以「**限制**」標出。

### 3.1 介面與程式碼的分工

| 要決定的事 | 在哪裡做 | 產生或修改的檔案 |
|---|---|---|
| 建立專案 | 命令面板 `fw: New project` | 整個專案資料夾 |
| 新 block 的種類、名稱、埠、型別、觸發方式 | 畫布的 `New block…` 問答 | `drivers/`、`algorithms/` 下的 `.cpp` 骨架 |
| 處理函式的本體 | C++ 編輯器 | 同一個 `.cpp` |
| 資料型別、參數結構 | C++ 編輯器 | `types/`、`params/` 下的標頭 |
| 行程框、block 實例、連線、URI、共享資源 | 畫布 | `graphs/*.graph.yaml` |
| 行為樹的結構與介面 | 樹分頁 | `graphs/trees/*.tree.yaml` |
| topic 與 service 的名稱、框與資源的選項、要錄製的 tap | 圖檔的文字模式 | `graphs/*.graph.yaml` |
| 參數值 | YAML 編輯器，或執行中以 `fw params` 調整 | `config/*.yaml` |
| 執行、停止、觀察 | 畫布與 fw viewer | `out/runs/` 下的錄製檔 |

### 3.2 建立專案與第一次執行

在本機的 VS Code 開啟命令面板（`Cmd+Shift+P`），執行 `fw: New project`。指令先詢問專案要建立在哪個資料夾，再詢問專案名稱（小寫字母、數字與底線）；此處輸入 `ekf_nav`。建立完成後視窗切換到新專案，右下角出現 Dev Containers 的提示：

![建立專案後，右下角提示 Reopen in Container](img/ui-new-project.png)

按 **Reopen in Container**。第一次會依 `.devcontainer/Dockerfile` 建立容器，完成後左下角顯示 `Dev Container: ekf_nav`，兩個擴充功能已經安裝在容器內。

新專案附有一張範例圖 `graphs/example.graph.yaml`。此時開啟它，畫布上方會顯示：

```text
fw check did not run: /workspaces/ekf_nav/install/setup.bash does not exist: build the project first (colcon build), or set fw.setupScript
```

畫布需要建置後的 manifest 才知道專案裡有哪些 block。按畫布工具列的 **Build** 建置一次。專案還沒有 `install/setup.bash` 時，它以 `/opt/ros/$ROS_DISTRO/setup.bash` 的環境建置第一次；輸出在 Output 面板的「fw build」頻道。VS Code 的環境裡沒有 `ROS_DISTRO` 時會顯示原因，這時改在終端機（`` Ctrl+Shift+` ``）建置：

```bash
colcon build && source install/setup.bash
```

> **注意** **Build** 只建置這個專案的 package，而且只在圖的畫布上；樹分頁沒有這個按鈕。要在終端機執行 `fw` 或 `ros2` 的命令時，仍須先 `source install/setup.bash`。

建置完成後橫幅消失，左側的面板列出專案、`fw` 與內建的 block。按工具列的 **Run**：下方開出名為 `fw: example.graph.yaml` 的終端機顯示輸出，工具列顯示 `Running`，框的標題顯示 `active`，每個 block 右上角的圓點表示它的健康狀態。點選一個 block，右側的詳情面板列出每個埠與每個處理函式的頻率、累計次數與執行時間：

![範例圖執行中；點選 print 後的詳情面板](img/ui-first-run.png)

按 **Stop**，框依序停用後工具列回到 `Run`。

### 3.3 先定義資料型別與參數結構

埠的型別與參數的欄位屬於資料的定義，以 C++ 撰寫。`New block…` 的型別清單來自已經建置的內容，以及 `params/`、`types/` 下標頭檔的宣告，因此在建立 block 之前先準備好這兩類標頭，可以省去事後補填的工夫。簡單的結構也可以用 `New block…` 的 `parameters` 與 `type` 兩個種類產生（3.4 節）。

`ekf_nav` 的型別在 `types/nav_types.hpp`（`nav::EkfState`、`nav::Scan`、`nav::Grid` 等，寫法見第 8 章），參數結構在 `params/nav_params.hpp`（`nav::SimParams`、`nav::EkfParams` 等，寫法見第 5 章），另有兩個自訂的 ROS 訊息在 `msg/`。請由 [`fw/examples/ekf_nav/`](../examples/ekf_nav/) 複製 `types/`、`params/`、`msg/`、`CMakeLists.txt` 與 `package.xml` 到專案，再建置一次。

> **限制** 介面產生的型別與參數結構只有簡單欄位（`double`、`int`、`bool`、`string`）；陣列、巢狀結構、`RANGE`、分組要在檔案裡補。型別清單會列出 `params/` 與 `types/` 下標頭檔宣告的型別，即使還沒有 block 使用它；寫在其他資料夾的型別則要等到有已建置的 block 使用，在那之前以「Other…」手動輸入型別 ID（3.4 節）。

### 3.4 以問答建立 block

開啟任何一張圖，按左側面板上方的 **New block…**。問答依序詢問種類（`algorithm`、`driver`、`tree`、`parameters` 或 `type`）與名稱，接著反覆詢問要加入的埠，直到選擇 `Done`。下面的動畫是建立 `Ekf` 的完整過程（4 倍速）：

![以問答建立 Ekf：加入四個輸入與兩個輸出，再選每個輸入的角色](img/ui-wizard.gif)

加埠的選單如下：

![New block… 的加埠選單；Done 的右側列出目前已加入的埠](img/ui-wizard-ports.png)

每個埠詢問名稱與型別。型別清單依來源分組（fw 原生型別、fw 訊息、已建置的 package、ROS 訊息），可以用型別 ID 或 C++ 名稱過濾；標示 `in this box only` 的型別不能跨行程框：

![型別清單，以 sensor_msgs/msg/Imu 過濾](img/ui-wizard-type.png)

以模擬 IMU 的 driver `imu_sim` 為例，回答如下：

| 問題 | 回答 |
|---|---|
| What kind of block | `driver` |
| The new driver's name | `imu_sim` |
| imu_sim: its ports | `Add parameters` |
| The parameters' type (FW_PARAMS) | `nav::SimParams`（清單的「ekf_nav (not built)」一組） |
| imu_sim: its ports | `Add an output` |
| The output's name | `imu` |
| The type of imu | `sensor_msgs/msg/Imu` |
| imu_sim: its ports | `Done` |
| How often its loop runs (empty: 100ms) | `10ms` |

`nav::SimParams` 宣告在 `params/nav_params.hpp`。`params/` 與 `types/` 下的標頭檔宣告的型別，即使還沒有 block 使用，也會列在「`<package>` (not built)」一組。

問答結束後，介面執行 `fw scaffold` 並在旁邊開啟產生的檔案 `drivers/imu_sim/imu_sim.cpp`：

```cpp
// imu_sim: written by fw scaffold.
#include <chrono>

#include "fw/fw.hpp"
#include "params/nav_params.hpp"
#include <sensor_msgs/msg/imu.hpp>

namespace {
void imu_sim(fw::DriverContext& ctx) {
    // Its parameters: ctx.params<nav::SimParams>()
    // ctx.emit("imu", value, stamp);
    while (ctx.sleep_for(std::chrono::milliseconds(10))) {
        // TODO: read the source and send what it gives
    }
}
}  // namespace

FW_REGISTER_DRIVER(imu_sim,
    PARAMS(nav::SimParams),
    OUTPUTS(("imu", sensor_msgs::msg::Imu)));
```

埠、型別、標頭與迴圈的週期已經依回答寫好。這個檔案用到 `sensor_msgs` 的訊息型別；`CMakeLists.txt` 與 `package.xml` 還沒有它時（3.3 節複製來的檔案已經有），`fw scaffold` 會同時在 `CMakeLists.txt` 補上 `find_package(sensor_msgs REQUIRED)`，在 `fw_add_blocks(LIBRARIES ...)` 補上 `fw::ros` 與 `${sensor_msgs_TARGETS}`，並在 `package.xml` 補上 `<depend>sensor_msgs</depend>`。它只加缺少的項目，已經有的不動。

> **注意** `CMakeLists.txt` 裡找不到單一的 `fw_add_blocks(...)`（例如被包進自己的巨集），或型別是專案自己的 `.msg` 而尚未設定 `rosidl_generate_interfaces` 時，`fw scaffold` 不會修改它，而是在產生的檔案開頭以註解寫出要補的內容（`// CMakeLists.txt needs find_package() of ...`），通知上也多一個 **Open CMakeLists.txt**。

檔案中沒有 `TODO_` 開頭的名稱時，問答結束後右下角的通知會提供 **Build now**。例如在剛建立、尚未加入任何 ROS 套件的專案裡，建立一個輸入與輸出都是 `geometry_msgs/msg/Twist` 的 algorithm `cmd_limit`，通知的內容是：

```text
cmd_limit is written (CMakeLists.txt: added find_package(geometry_msgs REQUIRED); CMakeLists.txt: added ${geometry_msgs_TARGETS} to fw_add_blocks(LIBRARIES); package.xml: added <depend>geometry_msgs</depend>). Build ekf_nav now?
[Build now]
```

按下 **Build now**，介面在背景執行 `colcon build --packages-select <package>`，輸出在 Output 面板的「fw build」頻道，可以取消。建置成功後新的 block 出現在面板，並放到按下 `New block…` 時畫布可見範圍的中心。

畫布的中心不在任何框內時，建置完成後會列出既有的框與「New box…」讓你選擇 block 要放進哪一個。之後修改了 C++，按畫布工具列的 **Build** 即可重新建置這個專案的 package，不必回到終端機；輸出同樣在「fw build」頻道。

型別不在清單裡時（例如宣告在 `params/`、`types/` 以外的資料夾，而且還沒有已建置的 block 使用它），選清單最後一列的「Other…」並輸入型別 ID（不能有空白；`:` 只能是 C++ 名稱裡的 `::`，例如參數結構的 `nav::SimParams`）。這一列不受過濾欄位影響、永遠顯示；已經輸入的過濾文字會帶進輸入框。介面不知道這種型別的 C++ 名稱與標頭，骨架因此留下以 `TODO_` 開頭的名稱（例如輸入 `nav/Thing` 得到 `TODO_nav_Thing`），檔案開頭的註解也會註明。它讓建置停在該處：把它改成實際的 C++ 型別並加上 `#include` 之後才能建置，這時通知不提供 **Build now**。

種類選 `parameters` 或 `type` 時，產生的不是 block，而是 block 會用到的結構：

| 種類 | 產生的檔案 | 內容 |
|---|---|---|
| `parameters` | `params/<名稱>.hpp` | 參數結構與它的 `FW_PARAMS` |
| `type` | `types/<名稱>.hpp` | 資料結構與它的 `FW_REGISTER_TYPE`，型別 ID 是 `<package>/<名稱>` |

問答反覆詢問欄位的名稱、型別（`double`、`int`、`bool`、`string`）與預設值，直到選擇 `Done`。參數的欄位不給預設值時，設定檔就必須提供它。結構放在以 package 為名的命名空間，產生後不需修改即可編譯。`RANGE`、`DESC`、分組，以及其他型別的欄位（陣列、巢狀結構）請直接在檔案裡補上。對應的命令是 `fw scaffold <名稱> --kind params|type --field <欄位>:<型別>[=<預設值>]`。

這兩種檔案是標頭檔，不需要建置。寫完後，型別清單的「`<package>` (not built)」一組就會列出它，下一個 block 的埠或參數可以直接選用。這一組是從 `params/` 與 `types/` 下的標頭檔讀出來的：只認得寫在行首的 `FW_PARAMS(` 與 `FW_REGISTER_TYPE(`，寫在其他資料夾的型別仍要用 `Other…` 輸入。`FW_REGISTER_TYPE` 的第三個引數是 `.msg` 型別時，清單會顯示它（可以跨框）；沒有第三個引數或是 `VIEW(...)` 時標示 `in this box only`。

algorithm 的問答多兩個步驟。有兩個以上的輸入時，逐一詢問每個輸入的角色：`trigger`（資料到達時執行處理函式）、`latest`（其他輸入觸發時讀取最新值）或 `sync`（與其他 sync 輸入依時間戳記配對）。只有一個觸發來源時，再詢問要寫成函式或 class；有多個觸發來源時一律是 class，每個來源各有一個處理函式。參數以「Add parameters」加入，它固定是名為 `params` 的 `latest` 輸入，不會再問角色。以 `Ekf` 為例，加入參數（`nav::EkfParams`）、輸入 `imu`、`odom`、`gps` 與輸出 `pose`、`status`，三個輸入的角色都選 `trigger`，得到：

```cpp
namespace {
class Ekf {
  public:
    // One handler of a block runs at a time, so members need no lock. Parameters: its trigger, then USES, then EMITS.
    // An Optional output sends nothing while it stays empty; a handler that never sends one drops it here and from EMITS.
    void on_imu(const sensor_msgs::msg::Imu& imu, const nav::EkfParams& params, fw::Optional<geometry_msgs::msg::PoseWithCovarianceStamped>& pose, fw::Optional<ekf_nav::msg::EkfStatus>& status) {
        // TODO: the handler's work
    }
    void on_odom(const nav_msgs::msg::Odometry& odom, const nav::EkfParams& params, fw::Optional<geometry_msgs::msg::PoseWithCovarianceStamped>& pose, fw::Optional<ekf_nav::msg::EkfStatus>& status) {
        // TODO: the handler's work
    }
    void on_gps(const sensor_msgs::msg::NavSatFix& gps, const nav::EkfParams& params, fw::Optional<geometry_msgs::msg::PoseWithCovarianceStamped>& pose, fw::Optional<ekf_nav::msg::EkfStatus>& status) {
        // TODO: the handler's work
    }
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Ekf,
    INPUTS(("params", nav::EkfParams, latest)),
    OUTPUTS(("pose", geometry_msgs::msg::PoseWithCovarianceStamped), ("status", ekf_nav::msg::EkfStatus)),
    ON(("imu", sensor_msgs::msg::Imu, trigger), &Ekf::on_imu, USES("params"), EMITS("pose", "status")),
    ON(("odom", nav_msgs::msg::Odometry, trigger), &Ekf::on_odom, USES("params"), EMITS("pose", "status")),
    ON(("gps", sensor_msgs::msg::NavSatFix, trigger), &Ekf::on_gps, USES("params"), EMITS("pose", "status")));
```

到這裡，介面的工作結束，接下來是程式碼的工作：在每個 `// TODO` 處寫入處理函式的本體。`ekf_nav` 完整的 `Ekf`（[`algorithms/ekf/ekf.cpp`](../examples/ekf_nav/algorithms/ekf/ekf.cpp)）在骨架之上還加了定時輸出的 `ON_PERIOD`、資料結束時的 `ON_EOS`、提供重設服務的 `SERVES`，以及個別輸入的 `QUEUE` 與 `MAX_WAIT`；這些都直接修改註冊巨集，寫法見第 6、7、11 章。

> **限制** 問答目前不能表達下列項目，需要在產生的檔案中自行加入：已有 trigger 輸入的 block 再加定時處理函式（`ON_PERIOD`）、`SERVES` 與 `CALLS`、`ON_CONFIGURE` 與 `ON_EOS`、輸入的 `QUEUE` 與 `MAX_WAIT`、輸出的 `STREAM`。block 建立之後，介面也不能再為它加埠；修改埠就是修改註冊巨集，改完重新建置，畫布會跟著更新。

其餘的 block 以同樣的方式建立。為了節省篇幅，本章接下來直接使用範例專案的原始碼：把 [`fw/examples/ekf_nav/`](../examples/ekf_nav/) 的 `drivers/`、`algorithms/`、`config/` 與 `graphs/trees/` 複製到專案後，按 **Build** 重新建置。

### 3.5 在畫布上組出圖

**建立圖檔。** 執行命令面板的 `fw: New empty graph`，輸入名稱 `nav`。檔案固定建立在專案的 `graphs/nav.graph.yaml`，副檔名不必輸入。

新的圖有一個名為 `main` 的空框。以下的操作都直接寫入圖檔，隨時可以用畫布右上角的按鈕切換到文字模式查看。

**框與 block。** 雙擊框的名稱，把 `main` 改成 `sense`。從左側面板把 `imu_sim` 拖進框內，畫布上出現名為 `imu_sim_1` 的 block，名稱已經在編輯狀態：直接輸入 `imu` 後按 Enter（按 Enter 或 Esc 而不輸入則保留預設的名稱；之後要改名，雙擊名稱）。同樣加入 `wheel_sim`（改名 `wheel`）與 `gps_sim`（`gps`）。把 `Ekf` 拖到框外的空白處，介面列出既有的框與「New box…」；選「New box…」並輸入 `est`；ROS 邊界的 block `nav_reset_in` 與 `nav_ros_out` 也在面板的 `ros` 一組，分別拖進 `est` 與新的框 `io`。block 放錯框時，把它拖進另一個框即可。下面的動畫是第一階段的操作（4 倍速）：

![在畫布上加入 block、接上參數檔並拉線](img/ui-canvas.gif)

**ROS 邊界的名稱。** 放下 ROS 邊界的 block（面板的 `ros` 一組）時，介面會先詢問它對外的名稱，再把答案寫進同一行。topic 類的 block 逐一詢問每個埠的 topic，輸入框預先填入 `/<埠名>`，按 Enter 即接受；型別本身已有預設 topic 的埠與 TF 輸出不問。service 類的 block 詢問 service 名稱（預先填入 `/<block 名>`），接收外部請求的一方還會詢問 `timeout`，這一題沒有預設值。任何一題按 Esc，block 就不會加入。此處 `nav_reset_in` 回答 `/nav/reset` 與 `2s`；`nav_ros_out` 的四個埠依序回答 `/nav/pose`、`/nav/status`、`/nav/map`、`/nav/cmd_vel`。之後要修改這些名稱，在文字模式進行（3.6 節）。

**參數檔。** `imu` 的 `params` 埠此時標成紅色，游標停在上面顯示原因：

```text
parameter port 'imu.params' is not connected, and nav::SimParams has fields without DEFAULT (rate); connect a source (config://...)
```

在埠上按右鍵，選 **Connect a URI...**，輸入 `config://sensors/imu.yaml`。畫布左側出現一個 URI 節點並連到這個埠。其餘的參數埠與 `state://`、`out://` 的檔案（第 12 章）以相同方式連接。圖上已經有同方向的 URI 時，**Connect a URI...** 會先列出它們與「New URI…」：同一個 URI 要接到第二個埠（例如 `config://keyframe.yaml` 同時給 `kfr` 與 `pg`）時，在第二個埠上選清單裡的那一個，連線會接到畫布上既有的節點。URI 節點上的端點只用來顯示連線，不能從它拉線。

參數檔還不存在時，雙擊 `config://` 的 URI 節點，介面會詢問是否以參數結構的預設值建立它（`config/sensors/imu.yaml is not there yet. Write it with the defaults of nav::SimParams?`）。按 **Create** 後得到的檔案每個欄位一行，型別、範圍與說明寫在行尾的註解；沒有 `DEFAULT` 的欄位留空並標 `required`，填上值之後圖才能通過檢查。

**連線。** 從輸出埠拉到輸入埠。兩端的型別不同時，埠變成紅色並顯示兩邊的型別，放開後不會建立連線。跨越行程框的連線以虛線表示，資料在此處序列化後經由 ROS 2 傳遞（第 13 章）。完成第一階段後按 **Auto layout**：

![第一階段的圖：三個框、六個 block；工具列顯示錯誤與警告的數量](img/ui-canvas-stage1.png)

**共享資源與行為樹。** 面板的 `resource` 一組列出可以作為共享資源的型別。把 `nav/Grid` 拖進 `est`，改名為 `grid`，再從它標題列右側的端點拉到 `match.grid`、`paint.grid` 與 `export.grid`（共享資源見第 9 章）。面板最下方的 `tree` 一組列出 `graphs/trees/` 下的樹檔；把 `trees/mission.tree.yaml` 拖進新的框 `mission`，它就成為一個 behavior block，樹檔宣告的輸入與輸出是它的埠。

**替換 block。** 在 block 的空白處按右鍵，選 **Replace block...**，可以把它換成另一個 block 而保留名稱與連線。清單列出專案中所有的 block 與樹檔；埠對不上的項目標示為不可選，並寫出原因：

![Replace block... 的清單：每個不能替換的候選都寫出對不上的埠](img/ui-replace-block.png)

依照簡介中的資料流圖加入其餘的 block 與連線，得到完整的圖：

![完整的 nav 圖：4 個框、19 個 block、2 個共享資源](img/ui-canvas-full.png)

到此為止沒有手寫任何一行 YAML。畫布寫出的圖檔如下（節錄）：

```yaml
version: 1
ros_distro: "humble"
boxes:
  sense:
    blocks:
      imu: { driver: imu_sim }
      wheel: { driver: wheel_sim }
      gps: { driver: gps_sim }
      lidar: { driver: lidar_sim }
  est:
    blocks:
      ekf: { algorithm: Ekf }
      reset: { ros: nav_reset_in, service: { name: /nav/reset, timeout: 2s } }
      # ...
    resources:
      grid: { type: nav/Grid }
      graph: { type: nav/PoseGraph }
  # ...
edges:
  - config://sensors/imu.yaml -> imu.params
  - imu.imu -> ekf.imu
  - ekf.pose -> ros.pose
  - grid -> match.grid
  - reset.call -> ekf.reset
  # ...
```

節點的位置另存在 `nav.graph.layout.json`，不影響圖的內容；建議與圖檔一起納入版本控制。

### 3.6 在文字模式補上選項

畫布決定圖的結構；每個 block、框與資源的**選項**目前要在文字模式填寫。ROS 邊界的 topic 與 service 名稱是例外：它們在放下 block 時已經問過並寫入（3.5 節），所以此時圖沒有錯誤。少了這些名稱時，`fw check` 會回報，例如：

```text
ROS output port 'ros.pose' is not bound to a topic (ros["pose"].topic)
ros_service_in 'reset' is not bound to a valid service name (service.name)
ros_service_in 'reset' needs a timeout (service.timeout): external ROS clients have no default to follow, so the framework does not choose one (§4.7)
```

按畫布右上角的按鈕切換到文字，補上下列內容（各鍵的意義見括號中的章節；`reset` 與 `ros` 兩行的名稱是畫布已經寫好的）：

```yaml
cores: 8                                   # 第 19 章
boxes:
  sense:
    workers: 1                             # 第 13 章
    tap_record: true                       # 第 15 章
  est:
    workers: 3
    stop_timeout: 20s
    tap_record: true
    blocks:
      ekf:   { algorithm: Ekf, input_timeout: { gps: 2s } }
      reset: { ros: nav_reset_in, service: { name: /nav/reset, timeout: 2s } }
    resources:
      grid:  { type: nav/Grid, policy: versioned, max_retained_tiles: 100000 }           # 第 9 章
      graph: { type: nav/PoseGraph, store: "data://graph/graph.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
  mission:
    workers: 2
    on_crash: restart
    restart_backoff: 2s
    tap_record: true
  io:
    workers: 1
    priority: { nice: 10 }
    blocks:
      ros: { ros: nav_ros_out, topics: { pose: /nav/pose, status: /nav/status, map: /nav/map, cmd: /nav/cmd_vel } }
taps:                                      # 第 15 章
  - { output: imu.imu, record: true }
  - { output: ekf.status, record: true, publish: true }
  - { resource: grid, period: 5s, record: true }
  - { trace: mission, record: true, checkpoint: 2s }
  - { key: mission/cmd, record: true }
```

存檔後畫布與 Problems 面板在半秒內更新。完成的圖與範例專案的 `graphs/nav_live.graph.yaml` 等價，只有鍵的順序不同。

> **限制** topic 與 service 的名稱、`input_timeout`、框的 `workers`、`tap_record`、`on_crash`、資源的 `policy` 與 `store`、`cores` 以及 `taps:` 都沒有對應的介面。ROS 邊界的 block 放上畫布時會詢問它的 topic 或 service（3.5 節），之後要修改這些名稱仍須切到文字模式。

### 3.7 執行與觀察

回到畫布按 **Run**。四個框的標題依序顯示 `active`，工具列以 `8 / 8 cores` 顯示執行緒的預算。點選 `ekf`，詳情面板列出每個輸入與輸出的頻率、每個處理函式的平均與最長執行時間，面板下半部列出各處理函式的觸發來源、`USES` 與 `EMITS`：

![nav 圖執行中，ekf 的詳情面板；每個輸出有 record 與 publish 兩個開關](img/ui-run-details.png)

每個輸出下方的 `record` 與 `publish` 是 tap 的開關：圖檔的 `taps:` 已經列出的項目預設勾選，其餘的可以在執行中臨時打開，不需要修改圖檔，也不需要重新啟動。終端機同時顯示各框的紀錄，例如 `input_timeout` 設定的 GPS 逾時：

```text
[fw_container_est-1] [WARN] [est]: block 'ekf' reports degraded (input): no data on 'gps' for more than 2000.0 ms
[fw_container_est-1] [INFO] [est]: block 'ekf' reports ok (input)
```

執行中修改圖檔不會影響正在執行的圖；畫布會提示「What is running is not this text」，重新 Run 才會套用。

從按下 Run 到開啟 fw recordings 的過程如下（2 倍速）：

![執行 nav 圖、查看 ekf 的詳情，再從 fw recordings 開啟即時面板](img/ui-run.gif)

**參數面板。** 執行中以 `fw params set` 試用的新值（第 5.4 節）尚未寫回檔案時，工具列出現 `N unsaved params`。按下後列出每個檔案、每個群組的舊值與新值：

![參數面板：兩個檔案各有一筆尚未寫回的修改](img/ui-params-panel.png)

勾選檔案或群組後，**Commit** 把新值寫回 YAML 檔，**Discard** 放棄並讓執行中的值回到檔案的內容。兩個按鈕在勾選之前是停用的。

> **限制** 面板只處理已經提出的修改；提出新值要在終端機執行 `fw params set`，或直接編輯 YAML 檔。

**崩潰清單。** 有框崩潰時，工具列出現 `N crashes`，列出每次崩潰的框、pid 與時間；原因要看終端機的輸出。下圖是把 `config/chaos.yaml` 的 `crash_after_s` 設為 12 之後，`mission` 框依 `on_crash: restart` 反覆重啟的結果，其餘三個框持續 `active`（第 13.5 節）：

![崩潰清單：mission 框的四次崩潰](img/ui-crash-list.png)

### 3.8 行為樹分頁

`graphs/trees/` 下的檔案以樹分頁開啟。工具列切換兩個視圖：**Control** 顯示控制流程，由上而下是父節點與子節點；**Data** 顯示資料流，左側是樹的輸入，右側是樹的輸出，中間是讀寫這些鍵的 leaf。

![樹分頁的 Control 視圖](img/ui-tree-control.png)

![樹分頁的 Data 視圖：左側的 pose、battery 是樹的輸入，右側的 cmd、charging 是輸出](img/ui-tree-data.png)

樹的編輯都在這兩個視圖上進行，每一步直接寫入樹檔：

| 操作 | 做法 | 寫入樹檔的內容（以 `patrol.tree.yaml` 的複本為例） |
|---|---|---|
| 加入節點 | 在 Control 視圖，從面板把控制節點、decorator 或 leaf 拖到兩個子節點之間；拖動途中會標出插入的位置 | `- battery_ok: { name: battery_ok }` |
| 調換順序 | 拖動既有的節點到另一個位置；`Cmd+Z` 復原 | 子節點的順序 |
| 增加樹的輸入 | 工具列的 **+ input**，依序詢問名稱、型別、`mode`（`trigger`、`latest`、`sync`、`wake`）；`trigger` 再問佇列深度，`latest` 再問初始值 | `battery: { type: fw/float64, mode: latest }` |
| 增加樹的輸出 | 工具列的 **+ output**，詢問名稱與型別 | `done: { type: fw/bool }` |
| 把鍵接到 leaf 的埠 | 在 Data 視圖，從鍵的端點拉線到 leaf 的埠 | `level: "{battery}"` |
| 修改鍵 | 在 Data 視圖點選一個鍵，在右上的面板修改名稱、角色、型別、`mode` 與初始值 | `inputs:`、`outputs:` 或 `blackboard:` 中對應的項目 |

樹的輸入與輸出立即成為大圖上 behavior block 的埠。樹分頁也有自己的 `New block…`，用來建立行為樹的 leaf（action、stateful action 或 condition），問答的形式與 3.4 節相同。行為樹的語意與 leaf 的寫法見第 14 章。

> **注意** 拖動節點到畫布邊緣時畫面會自動平移，樹可能整個移出視野；按左下角的 Fit view 回到全圖。

圖在執行時，於大圖上雙擊 behavior block `mission`，開啟的樹分頁會綁定到這個執行中的實例（分頁標題 `mission.tree.yaml — mission`）。節點依狀態著色，右側的 **Keys** 列出每個鍵目前的值與寫入次數：

![綁定到執行中實例的樹分頁；右側是各個鍵的即時內容](img/ui-tree-live.png)

### 3.9 錄製檔與即時檢視

檔案總管下方的 **fw recordings** 是 fw viewer 的入口。它列出 `out/runs/` 下的每個 session（一次 `fw launch` 或一次 Run），以及 **Live** 底下目前執行中的圖。

點選一個 session，viewer 把它所有的錄製檔放進同一條時間軸：每個錄下的 tap 一條軌道，上方的按鈕以 tick 或 root 為單位步進，下半部是行為樹在游標所在時刻的狀態：

![以 viewer 開啟一個 session；各軌道是錄下的 tap](img/ui-viewer-replay.png)

**Panels** 列用來查看資料的內容。在下拉選單選一個 topic，按 `message` 加入訊息面板，它顯示游標所在時刻的那一筆訊息；`PointCloud2` 的 topic 另有 `3D`，影像的 topic 另有影像面板。訊息面板中每個數值欄位旁有 `plot`，按下後把該欄位在整段錄製中的值畫成曲線；已經有曲線面板時，可以選擇 `new plot` 或加入既有的面板：

![訊息面板與曲線面板：ekf 狀態的 x 與 y，紅線是游標的位置。這個 session 是上一節讓 mission 框反覆崩潰的那次執行，所以 mission 有五條軌道](img/ui-viewer-plot.png)

游標在錄製的起點時，這個 topic 可能還沒有任何訊息，面板顯示 `nothing recorded by the cursor` 與一個 **go to its first message** 按鈕，按下後游標移到它的第一筆。時間軸左側每條 channel 軌道的名稱也可以點，點了就開啟該 topic 的面板。**Save layout** 把面板的配置存進專案。

行為樹狀態列上的 **Open tree** 以 fw editor 的樹分頁開啟同一棵樹，並綁定到這次回放（分頁標題 `mission.tree.yaml — replay mission`）。樹分頁上方多一列回放的控制，與 viewer 的游標同步；此時分頁是唯讀的，面板與 `+ input` / `+ output` 不顯示：

![綁定到回放的樹分頁：節點的顏色是該時刻的狀態](img/ui-tree-replay.png)

展開 **Live** 並點選執行中的圖，開啟即時面板。它的操作與回放相同，資料直接來自執行中的框；預設串流所有行為樹的 trace，其餘的項目在「N of M streamed」展開後勾選，不需要事先寫進 `taps:`：

![即時面板：mission 樹每個節點的狀態](img/ui-viewer-live.png)

錄製、回放與重播的完整說明見第 15 章。

### 3.10 接下來

專案的架構已經在介面上完成。其餘各章說明程式碼的部分，可以依需要查閱：

- 第 4–7 章：driver、參數與 algorithm 的處理函式。
- 第 8–12 章：資料型別、共享資源、回饋、呼叫連線與檔案。
- 第 13–15 章：行程框與 ROS 邊界、行為樹、錄製與重播。
- 第 16–19 章：內建 block、命令列工具、除錯與參考。

---

## 4. Driver

driver 是主動產生資料的 block，感測器都寫成 driver。框架為每個 driver 建立一條執行緒並呼叫它的函式；函式的簽名只有一種：

```cpp
void name(fw::DriverContext& ctx);
```

### 4.1 第一個 driver

`ekf_nav` 的輪速計每秒送出 50 筆里程計訊息：

**`drivers/wheel_sim/wheel_sim.cpp`**

```cpp
#include <chrono>

#include <nav_msgs/msg/odometry.hpp>

#include "fw/fw.hpp"
#include "params/nav_params.hpp"
#include "params/truth.hpp"

namespace {
void wheel_sim(fw::DriverContext& ctx) {
    const auto p = ctx.params<nav::SimParams>();
    fw::SystemClock clock;
    std::mt19937 rng(2);
    std::normal_distribution<double> n(0, p->noise);
    const auto period = std::chrono::duration_cast<fw::Duration>(std::chrono::duration<double>(1.0 / p->rate));
    const std::int64_t t0 = clock.now().ns;
    while (ctx.sleep_for(period)) {
        const fw::Time stamp = clock.now();
        const auto tr = nav::truth_at(nav::now_s(stamp.ns - t0), p->radius, p->speed);
        nav_msgs::msg::Odometry o;
        o.header.frame_id = "odom";
        o.child_frame_id = "base_link";
        o.twist.twist.linear.x = tr.v * (1 + n(rng));
        o.twist.twist.angular.z = tr.w + n(rng);
        ctx.emit("odom", std::move(o), stamp);
    }
}
}  // namespace

FW_REGISTER_DRIVER(wheel_sim, PARAMS(nav::SimParams), OUTPUTS(("odom", nav_msgs::msg::Odometry, STREAM(200))));
```

`FW_REGISTER_DRIVER` 的第一個參數是函式名稱，同時也是 block 的註冊名稱。driver 只有輸出埠；`PARAMS(T)` 另外為它加上一個名為 `params` 的參數埠（第 5 章）。每個埠以一組括號描述，外層再包一層 `OUTPUTS(...)`，兩層括號缺一不可。

圖上以 `driver:` 鍵引用它，並把參數檔接到 `params` 埠：

```yaml
boxes:
  sense:
    blocks:
      wheel: { driver: wheel_sim }
edges:
  - config://sensors/wheel.yaml -> wheel.params
```

### 4.2 DriverContext

driver 透過 `fw::DriverContext` 與框架互動：

| 成員 | 用途 |
|---|---|
| `ctx.ok()` | 是否應繼續執行。回傳 `false` 表示框正在停止，迴圈必須結束 |
| `ctx.sleep_for(d)` | 等待一段時間，被要求停止時提早返回；回傳值同 `ok()` |
| `ctx.emit("埠", 值, 時間戳記)` | 送出一筆資料。時間戳記為必填 |
| `ctx.emit("埠", Msg<T>)` | 送出一筆現成的訊息 |
| `ctx.eos()` | 宣告資料已全部送完，之後不得再 `emit` |
| `ctx.params<T>()` | 取得目前的參數，回傳 `Msg<T>` |

等待必須使用 `ctx.sleep_for`，不可使用 `std::this_thread::sleep_for`，否則框停止時要等這段睡眠結束。同樣地，呼叫廠商 SDK 的讀取函式時應設定逾時（約 100 ms）；若 driver 無限期卡在讀取上，它看不到 `ctx.ok()` 的變化，整個框就停不下來。

時間戳記應盡量使用感測器的硬體時間。沒有硬體時間時，以 `fw::SystemClock` 取得系統時間，如上例所示。

### 4.3 每筆都不能遺失的資料

輸入埠的佇列預設深度為 1，處理不及時只保留最新的一筆（第 6.4 節）。這適合影像、點雲之類只需要最新值的資料，卻不適合 IMU、輪速這類需要逐筆積分的資料。後者在輸出埠宣告 `STREAM(n)`：

```cpp
OUTPUTS(("odom", nav_msgs::msg::Odometry, STREAM(200)))
```

接到這個輸出的輸入埠若沒有另外指定佇列深度，就自動採用深度 `n`。若下游明確指定了較小的深度，`fw check` 會提出警告。跨框時，`STREAM` 的連線使用 reliable 的 QoS。

### 4.4 資料的結束

即時的感測器不會結束，它的迴圈一直執行到 `ctx.sleep_for` 或 `ctx.ok()` 回傳 `false` 為止，然後返回。

讀取檔案或資料集的 driver 則有結束的時候。此時必須呼叫 `ctx.eos()` 再返回，下游才會得知資料已經結束，並依序呼叫各自的 `ON_EOS`：

```cpp
void counter(fw::DriverContext& ctx) {
    for (int k = 1; k <= 5; ++k) {
        if (!ctx.sleep_for(std::chrono::milliseconds(50))) return;  // asked to stop
        ctx.emit("n", k, fw::Time{k * 1000000000LL});
    }
    ctx.eos();  // no more data
}
FW_REGISTER_DRIVER(counter, OUTPUTS(("n", int)));
```

driver 結束的方式與結果如下：

| 結束方式 | 結果 |
|---|---|
| 呼叫 `ctx.eos()` 後返回 | 正常結束，下游收到結束訊號 |
| `ctx.sleep_for` 或 `ctx.ok()` 為 `false` 後返回 | 正常（被要求停止） |
| 框仍在執行，卻未呼叫 `ctx.eos()` 就返回 | 錯誤；job 模式下結束碼為 4 |
| 拋出例外 | 錯誤，依 `on_error` 處理 |

圖檔設定 `mode: job` 時，所有 block 的資料都結束後行程自動結束（第 15.5 節）；預設的 `mode: service` 則常駐到被停止為止。

---

## 5. 參數

fw 不使用 ROS 的參數機制。參數是 `config/` 之下的 YAML 檔，經由一條普通的連線送到 block 的埠上。這樣做的結果是參數與其他資料走同一套機制：圖上看得到來源，型別在載入時檢查，檔案修改後自動重新載入。

### 5.1 宣告參數結構

參數是一個以 `FW_PARAMS` 描述的 struct。`ekf_nav` 的參數結構集中在一個標頭檔：

**`params/nav_params.hpp`**（節錄）

```cpp
namespace nav {
struct SimParams {
    double rate = 100;         // samples per second
    double radius = 10;        // the robot drives a circle of this radius
    double speed = 1;          // m/s
    double noise = 0.01;
    int points = 0;            // lidar only
    double dropout_every = 0;  // gps only: seconds between 3 s outages (0: never)
};

struct EkfParams {
    double q_pos = 0.01;
    double q_yaw = 0.001;
    double r_odom = 0.05;
    double r_gps = 1.0;
    double corr_gain = 0.2;
};
}  // namespace nav

FW_PARAMS(nav::SimParams,
          FIELD(rate, RANGE(0.1, 2000), DESC("samples per second")),
          FIELD(radius, DEFAULT(10.0), RANGE(1, 1000)),
          FIELD(speed, DEFAULT(1.0), RANGE(0, 10)),
          FIELD(noise, DEFAULT(0.01), RANGE(0, 1)),
          FIELD(points, DEFAULT(0), RANGE(0, 200000)),
          FIELD(dropout_every, DEFAULT(0.0), RANGE(0, 100000)))
FW_PARAMS(nav::EkfParams,
          FIELD(q_pos, RANGE(0, 10)), FIELD(q_yaw, RANGE(0, 10)),
          FIELD(r_odom, RANGE(0.0001, 100)), FIELD(r_gps, RANGE(0.0001, 1000)),
          FIELD(corr_gain, DEFAULT(0.2), RANGE(0, 1)))
```

每個 `FIELD` 可以附帶下列選項：

| 選項 | 意義 |
|---|---|
| `DEFAULT(v)` | YAML 中可以省略此欄位，省略時取 `v` |
| `RANGE(a, b)` | 數值必須落在範圍內；用於陣列時逐一檢查每個元素 |
| `DESC("...")` | 說明文字，顯示於編輯器 |
| `KEY("name")` | YAML 中的鍵名與成員名稱不同時使用 |

有兩點需要留意。第一，struct 成員的初始值（如 `rate = 100`）**不算預設值**；沒有 `DEFAULT` 的欄位在 YAML 中必須提供，否則載入失敗。上例的 `rate` 即是如此，所以每個感測器的參數檔都要寫出取樣率。第二，`FW_PARAMS` 必須寫在全域範圍，struct 本身則可以位於 namespace 之內，此時以完整名稱引用。若把 `FW_PARAMS` 寫進 namespace，編譯器會報出 `explicit specialization of non-template '...::fw::TypeName'`。

欄位可以是數值、`bool`、`std::string`、`std::array<T, N>`、`std::vector<T>`，或另一個 `FW_PARAMS` 結構（在 YAML 中寫成巢狀的 map）。

對應的參數檔如下：

**`config/sensors/wheel.yaml`**

```yaml
rate: 50
```

**`config/ekf.yaml`**

```yaml
# EKF noise
q_pos: 0.01
q_yaw: 0.001
r_odom: 0.05
r_gps: 1.0
corr_gain: 0.2
```

### 5.2 把參數接到 block

driver 以 `PARAMS(T)` 宣告參數，埠名固定為 `params`，在函式內以 `ctx.params<T>()` 取值。

algorithm 的參數埠就是一個型別為參數結構的 `latest` 輸入埠，名稱自訂。下面是 EKF 處理輪速的函式，參數以一般的輸入參數傳入：

```cpp
void on_odom(const nav_msgs::msg::Odometry& o, const nav::EkfParams& p) {
    const double k = s_.cov[0] / (s_.cov[0] + p.r_odom);
    s_.v += k * (o.twist.twist.linear.x - s_.v);
    ++s_.updates;
}
```

圖上以 `config://` 開頭的 URI 作為連線的來源，路徑相對於專案的 `config/` 資料夾：

```yaml
edges:
  - config://sensors/wheel.yaml -> wheel.params
  - config://ekf.yaml           -> ekf.params
  - config://keyframe.yaml      -> [kfr.params, pg.params]    # 一個檔案給多個 block
```

URI 後面可以加上 `#/路徑` 只取檔案的一部分，例如 `config://robot.yaml#/ekf -> ekf.params`；此時埠的型別對應該片段的結構。同一個 URI（含片段）只能對應一種型別。

參數結構的所有欄位都有 `DEFAULT` 時，參數埠可以不接線，全部取預設值；只要有一個欄位沒有 `DEFAULT`，未接線就是載入錯誤。

### 5.3 熱更新

參數檔存檔後立即重新載入，新的值從處理函式的**下一次**呼叫開始生效；一次呼叫的過程中參數不會改變。檔案內容有誤時保留原值，並把該來源標為 degraded，修正後自動恢復。

driver 則在下一次呼叫 `ctx.params<T>()` 時取得新值。`ekf_nav` 的 GPS 在迴圈內每次重新讀取參數，因此取樣率可以在執行中調整；輪速計只在開頭讀一次，修改它的參數檔要到下次啟動才有作用：

```cpp
for (;;) {
    const auto p = ctx.params<nav::SimParams>();  // re-read every sample: hot reload
    // ...
}
```

同樣的道理也適用於 algorithm：只在 `ON_CONFIGURE` 使用的參數（模型路徑、裝置名稱之類）要重新啟動才會生效，因為 `ON_CONFIGURE` 不會重新執行。

### 5.4 執行中調整參數

除了直接編輯檔案，也可以用 `fw params` 先試用新值，滿意後才寫回檔案。在圖執行時另開一個終端（同樣先 `source install/setup.bash`）：

```bash
fw params set 'config://ekf.yaml#/r_gps' 2.5    # 立即生效，檔案尚未變動
fw params diff                                  # 列出與檔案的差異
fw params commit                                # 寫回檔案；或 fw params discard 放棄
```

各指令的輸出如下。超出 `RANGE` 的值會被拒絕，不會生效：

```text
$ fw params set 'config://ekf.yaml#/r_gps' 2.5
config://ekf.yaml#/r_gps = 2.5: applied, pending (group '(default)'); fw params commit writes it to the file
$ fw params set 'config://ekf.yaml#/r_gps' 5000
fw params set: box 'est': /workspaces/ekf_nav/config/ekf.yaml:1:1: /r_gps: 5000 is outside RANGE(0.0001, 1000)
$ fw params diff
config/ekf.yaml group '(default)'
  /r_gps: 1.0 -> 2.5
$ fw params discard
discarded: config/ekf.yaml /r_gps (2.5)
```

URI 要以單引號包住，因為 `#` 在 shell 中有特殊意義。寫回檔案時保留原有的註解；寫回前的舊檔存於 `.fw/history/`，尚未確認的修改存於 `.fw/pending/`。重新啟動時只讀取 YAML 檔，暫存的修改不會自動套用。

### 5.5 分組與持久化

`GROUP` 把欄位分組，一組是寫回檔案的最小單位，必須一起寫回或一起放棄。例如外參的旋轉與平移應放在同一組，以免只存了一半：

```cpp
FW_PARAMS(ControllerParams,
    GROUP("motion", PERSIST(ask),
          FIELD(mode, DESC("slow or fast")),
          FIELD(max_speed, RANGE(0, 500))),
    GROUP("debug", PERSIST(never),
          FIELD(verbose, DEFAULT(false))),
    FIELD(scale, DEFAULT(1.0)))
```

| 設定 | 意義 |
|---|---|
| `PERSIST(ask)` | 執行中的修改經確認後才寫回檔案。未分組的欄位屬於預設群組，行為相同 |
| `PERSIST(never)` | 只在本次執行有效，永不寫回，適合除錯開關 |
| `APPLY(immediate)` | 演算法提出的新值不經確認即生效（見下） |

`fw params commit --group motion` 只寫回指定的群組。

### 5.6 由演算法提出參數

線上標定之類的演算法會算出新的參數值。把它的輸出接到 `config://`，就成為一項**提案**：

```yaml
edges:
  - config://gain.yaml -> tune.gain
  - tune.proposal -> config://gain.yaml
```

提案不會立即生效，而是和 `fw params set` 的修改一樣列在 `fw params diff` 中，標示為 `proposed by an algorithm`，經 `fw params commit` 確認後才寫入檔案並生效。只有所屬群組宣告了 `APPLY(immediate)` 時才略過確認。

---

## 6. Algorithm：函式形式

algorithm 是被資料或計時器觸發的 block。沒有內部狀態、且只有一個觸發來源的 algorithm 可以直接寫成一個函式，這是最簡單的形式，應優先採用。

### 6.1 註冊

```cpp
FW_REGISTER_ALGORITHM(function,
    INPUTS(("port", Type, trigger|latest|sync [, options...]), ...),
    RESOURCES(("port", Type, read|write [, NONBLOCKING]), ...),
    OUTPUTS(("port", Type [, STREAM(n)]), ...),
    PERIOD(duration [, catchup]),
    OPTIONS(...));
```

各子句都是選用的，但 block 至少要有一個觸發來源：一個 `trigger` 埠、一組 `sync` 埠，或 `PERIOD`。函式形式只能有**一個**觸發來源；有兩個以上時必須改用 class 形式（第 7 章），否則編譯時即報錯。

`ekf_nav` 中把光達點雲轉到地圖座標系的 block 是一個典型的例子：點雲到達時執行，並讀取當下最新的位姿。

**`algorithms/scan/scan.cpp`**（節錄）

```cpp
void scan_deskew(const sensor_msgs::msg::PointCloud2& c, const nav::EkfState& pose, nav::Scan& out) {
    out.at = pose;
    out.xy.reserve(c.width * 2);
    const double cs = std::cos(pose.yaw), sn = std::sin(pose.yaw);
    for (std::uint32_t i = 0; i < c.width; ++i) {
        float p[3];
        std::memcpy(p, &c.data[static_cast<std::size_t>(i) * c.point_step], 12);
        out.xy.push_back(static_cast<float>(pose.x + cs * p[0] - sn * p[1]));
        out.xy.push_back(static_cast<float>(pose.y + sn * p[0] + cs * p[1]));
    }
}

FW_REGISTER_ALGORITHM(scan_deskew,
    INPUTS(("cloud", sensor_msgs::msg::PointCloud2, trigger, QUEUE(4, drop_oldest)),
           ("pose", nav::EkfState, latest, INIT(nav::EkfState{}))),
    OUTPUTS(("scan", nav::Scan)));
```

### 6.2 參數的順序與形式

框架**依位置**把埠對應到函式的參數，與參數的名稱無關。順序固定為：

```text
[fw::Context&]  →  INPUTS 依宣告順序  →  RESOURCES 依宣告順序  →  OUTPUTS 依宣告順序
```

順序、個數或型別不符都在編譯時報錯。編譯器的訊息很長，真正的原因在以 `fw:` 開頭的那一行，例如：

```text
fw: this parameter is bound to an input port but is an output form (non-const reference); check the parameter order (§4.1)
fw: parameter type differs from the type of the input port it is bound to
fw: the handler's parameter count does not match its ports (§4.1 parameter order)
```

輸入參數可以寫成下列形式，埠的型別同樣是 `T`：

| 形式 | 用途 |
|---|---|
| `const T&` | 一般情況。借用資料，不複製 |
| `Msg<T>` | 需要讀取時間戳記（`x.stamp()`），或要把資料存入成員稍後使用。以 `*x`、`x->` 取值 |
| `T` | 需要修改收到的內容；框架先複製一份 |
| `fw::Optional<const T&>`、`fw::Optional<Msg<T>>` | 僅限 `latest` 埠：尚無資料時為空，由函式自行判斷 |

輸出參數的形式決定這次執行是否送出資料：

| 形式 | 行為 |
|---|---|
| `T& out` | 每次必定送出；函式返回時 `out` 的內容即輸出 |
| `fw::Optional<T>& out` | 可不送出。未賦值時不產生訊息，下游也不會被觸發 |
| `Msg<T>& out` | 自行決定時間戳記，或原樣轉送收到的訊息；未賦值時拋出例外 |
| `fw::Optional<Msg<T>>& out` | 同上，但可不送出 |

`scan_match` 在地圖還是空的時候不送出修正量，使用的就是可選輸出：

```cpp
void scan_match(const nav::Scan& s, fw::Read<nav::Grid> grid, fw::Optional<nav::Correction>& corr) {
    if (grid->tiles.size() == 0) return;   // nothing is sent, nothing downstream runs
    nav::Correction c;
    // ...
    corr = c;
}
```

輸出在函式返回之後才送出，不會在呼叫的過程中遞迴觸發下游。輸出的時間戳記預設繼承觸發輸入；要自行指定時使用 `Msg<T>&` 搭配 `fw::make_msg(value, stamp)`，要原樣轉送一筆輸入（保留其時間戳記，不複製）時把收到的 `Msg<T>` 直接賦給輸出。

### 6.3 latest 埠

`latest` 埠保留最新的一筆資料，每次執行都能讀到，但它本身不觸發執行。參數、地圖、回饋量通常以 `latest` 接收。

`latest` 埠尚未收到資料時，用到它的處理函式不會執行，觸發它的資料留在佇列中。有兩種方式可以避免等待：

- 以 `INIT(value)` 給埠一個初始值，如前述 `scan_deskew` 的 `pose` 埠。`INIT` 只能用於 `latest` 埠。
- 把參數宣告為 `fw::Optional<const T&>`，沒有值時照常執行，由函式自行處理。

來自 `config://` 的參數在啟動時必定先送達，因此參數埠不需要 `INIT`。

`latest` 上的值每次執行都會被讀到，不論它是否更新過。事件性質的回饋（例如一次重定位的結果）若只應處理一次，要以時間戳記分辨新舊：

```cpp
struct NewValueOnly {
    fw::Time seen{};
    void on_n(const int& n, fw::Optional<Msg<int>> fix) {
        if (fix && fix->stamp() != seen) {
            seen = fix->stamp();
            // a new value
        }
    }
};
```

### 6.4 佇列

一個 block 同一時間只執行一次。執行期間到達的資料在輸入埠的佇列中等待，佇列的深度與滿載時的策略以 `QUEUE` 宣告：

| 宣告 | 行為 |
|---|---|
| 未宣告 | 深度 1，只保留最新一筆（`sync` 埠預設為 10；上游宣告 `STREAM(n)` 時為 `n`） |
| `QUEUE(16, drop_oldest)` | 最多 16 筆，滿載時丟棄最舊的 |
| `QUEUE(16, drop_newest)` | 最多 16 筆，滿載時丟棄新到的 |

預設深度只有 1，表示處理不及時資料會被取代。這對感測器資料通常是合適的行為，但第一次遇到時容易誤以為是錯誤：一個瞬間送出五筆資料的 driver，接到預設佇列的 block 往往只處理到第一筆與最後一筆。

框架不提供「佇列滿時阻塞上游」的策略，因為它在有回饋的圖上會造成死結。不能遺失的資料以 `STREAM` 宣告（第 4.3 節），或給予足夠的佇列深度。

佇列深度可以在圖上針對個別實例覆寫，不需修改程式：

```yaml
match: { algorithm: scan_match, queue: { scan: 8 } }
match: { algorithm: scan_match, queue: { scan: { depth: 8, policy: drop_newest } } }
```

被丟棄的筆數計入該埠的統計，可在編輯器的詳情面板查看。

### 6.5 定時執行

`PERIOD` 讓 block 依固定週期執行，不需要觸發輸入。`ekf_nav` 每兩秒把地圖輸出為 `OccupancyGrid`：

**`algorithms/mapping/map_export.cpp`**（節錄）

```cpp
void map_export(fw::Read<nav::Grid> grid, nav_msgs::msg::OccupancyGrid& out) { /* ... */ }

FW_REGISTER_ALGORITHM(map_export,
    RESOURCES(("grid", nav::Grid, read)),
    OUTPUTS(("map", nav_msgs::msg::OccupancyGrid)),
    PERIOD(2s));
```

週期依 ROS 時鐘計算，重播時跟隨模擬時間。來不及執行而錯過的週期會合併為一次；宣告 `PERIOD(2s, catchup)` 則逐一補上。時間的字面值（`2s`、`500ms`）可以直接寫在巨集內。定時 block 的輸入埠通常都是 `latest`。

### 6.6 sync

`sync` 用於必須成對處理的資料，例如雙目相機的左右影像。宣告為 `sync` 的各埠依時間戳記配對，湊齊一組才執行：

```cpp
void pair_up(Msg<Reading> a, Msg<Reading> b, double& diff) { diff = a->celsius - b->celsius; }

FW_REGISTER_ALGORITHM(pair_up,
    INPUTS(("a", Reading, sync), ("b", Reading, sync)),
    OUTPUTS(("diff", double)),
    OPTIONS(SYNC_SLOP(50ms)));
```

配對方式以 `OPTIONS` 指定：

| 選項 | 行為 |
|---|---|
| 未指定 | 近似配對，取時間最接近的一組，沒有時間差的上限 |
| `SYNC_SLOP(t)` | 近似配對，時間差超過 `t` 的不配對 |
| `SYNC_EXACT` | 時間戳記完全相同才配對；與 `SYNC_SLOP` 互斥 |

輸出的時間戳記取第一個 `sync` 埠的時間。一個 block 至多有一組 `sync` 埠。

`sync` 的各埠缺一不可：少了一路，整個 block 就不再執行。少一路時仍應運作的融合，不應使用 `sync`，而應改用 class 形式，以 `ON` 處理主要資料、以 `latest` 讀取其他資料。若缺一路時需要特別處理，使用 `SYNC_TIMEOUT`（第 7.7 節）。block 從未被呼叫、而紀錄中出現「尚未配對成功就丟棄資料」的警告時，應先檢查兩路資料的時間戳記是否出自同一個時鐘。

### 6.7 Context 與平行運算

處理函式需要與框架互動時，在**第一個參數**加上 `fw::Context&`。它不對應任何埠：

| 成員 | 用途 |
|---|---|
| `ctx.report(fw::Health::ok / degraded / error, "訊息")` | 回報健康狀態，顯示於 `/diagnostics` 與編輯器 |
| `ctx.threads()` | 此 block 的執行緒預算 |
| `ctx.call("埠", 請求)` | 呼叫另一個 block（第 11 章） |

位姿圖的最佳化是 `ekf_nav` 中唯一的長時間運算，它宣告使用兩條執行緒，並以 `fw::parallel_for` 平行處理：

**`algorithms/graph/pose_graph.cpp`**（節錄）

```cpp
void optimize(fw::Context& ctx, const nav::LoopProblem& lp, nav::LoopResult& out) {
    out.query = lp.query;
    out.poses = lp.poses;
    fw::parallel_for(ctx, 0, out.poses.size(), [&](std::size_t i) {
        // ... the work on pose i
    });
}

FW_REGISTER_ALGORITHM(optimize,
    INPUTS(("problem", nav::LoopProblem, trigger, QUEUE(1, drop_oldest))),
    OUTPUTS(("result", nav::LoopResult)),
    OPTIONS(THREADS(2)));
```

`THREADS(n)` 是 block 執行時可用的執行緒**總數**，包含執行它的那條 worker。`fw::parallel_for` 在這個預算內平行執行，呼叫端也參與運算；迴圈本體內不可使用 `ctx.report` 與 `ctx.call`。圖上可用 `threads:` 針對實例覆寫預算。

框架會把各框的 worker 數與所有 block 的額外執行緒加總，超過機器的核心數（圖檔的 `cores`，未設定時取本機）時於載入時警告；執行中也會監看行程實際的執行緒數，超出宣告時提出警告。因此建議一律使用 `fw::parallel_for`，而不自行建立執行緒或依賴 OpenMP：後者為每條呼叫它的執行緒各保留一組執行緒，數量無法由 block 控制。

### 6.8 其他選項

| `OPTIONS` 內的選項 | 意義 |
|---|---|
| `SYNC_EXACT`、`SYNC_SLOP(t)` | `sync` 的配對方式（第 6.6 節） |
| `MAX_WAIT(t)` | 等待時間的警告門檻（第 7.5 節） |
| `THREADS(n)` | 執行緒預算（第 6.7 節） |
| `FW_REENTRANT` | 允許同一個 block 同時執行多次。只有確定函式可以並行時才使用，且只適用於單一處理函式的 block |
| `RESTART_PROCESS` | 宣告此 block 無法在行程內乾淨地重啟（例如使用了帶有全域狀態的第三方函式庫），需要重啟時應重啟整個行程 |

---

## 7. Algorithm：class 形式

block 需要保存狀態，或有兩個以上的觸發來源時，以 class 註冊。class 的成員是該 block 實例私有的；如第 1.6 節所述，同一個實例的處理函式不會同時執行，成員不需要加鎖。

### 7.1 單一處理函式

只有一個觸發來源時，寫法與函式形式相同，處理函式是 `operator()`。`Keyframer` 記住上一個關鍵幀的位置，移動超過一定距離才送出新的關鍵幀：

```cpp
class Keyframer {
public:
    void operator()(const nav::EkfState& s, const nav::KeyframeParams& p, fw::Optional<nav::KeyPose>& kf) {
        if (have_ && std::hypot(s.x - lx_, s.y - ly_) < p.min_dist) return;
        have_ = true;
        lx_ = s.x;
        ly_ = s.y;
        kf = nav::KeyPose{++id_, s.x, s.y, s.yaw};
    }

private:
    bool have_ = false;
    double lx_ = 0, ly_ = 0;
    std::uint64_t id_ = 0;
};

FW_REGISTER_ALGORITHM_CLASS(Keyframer,
    INPUTS(("state", nav::EkfState, trigger, QUEUE(4, drop_oldest)), ("params", nav::KeyframeParams, latest)),
    OUTPUTS(("kf", nav::KeyPose, STREAM(64))));
```

block 的註冊名稱就是 class 的名稱，圖上寫 `kfr: { algorithm: Keyframer }`。

### 7.2 多個處理函式

EKF 有四路觸發輸入與一個計時器，各自要做不同的事：IMU 用來預測，輪速、GPS 與掃描匹配的修正量用來更新，計時器每 20 ms 輸出一次狀態。這時每個觸發來源以一個 `ON` 子句宣告自己的處理函式：

**`algorithms/ekf/ekf.cpp`**（節錄）

```cpp
class Ekf {
public:
    void on_configure(fw::Optional<const PoseWithCovarianceStamped&> last);
    void on_imu(fw::Msg<sensor_msgs::msg::Imu> m, const nav::EkfParams& p);
    void on_odom(const nav_msgs::msg::Odometry& o, const nav::EkfParams& p);
    void on_gps(const sensor_msgs::msg::NavSatFix& f, const nav::EkfParams& p);
    void on_corr(const nav::Correction& c, const nav::EkfParams& p);
    void on_period(nav::EkfState& state, PoseWithCovarianceStamped& pose, EkfStatus& status);
    void on_eos(EkfStatus& status);
    void on_reset(const std_srvs::srv::Trigger::Request&, fw::Responder<std_srvs::srv::Trigger> r);

private:
    nav::EkfState s_;
    double last_t_ = 0;
    std::uint64_t gps_ = 0, corr_ = 0;
};

FW_REGISTER_ALGORITHM_CLASS(Ekf,
    INPUTS(("params", nav::EkfParams, latest), ("last", PoseWithCovarianceStamped, latest)),
    OUTPUTS(("state", nav::EkfState), ("pose", PoseWithCovarianceStamped), ("status", EkfStatus)),
    ON_CONFIGURE(&Ekf::on_configure, USES("last")),
    ON(("imu", sensor_msgs::msg::Imu, trigger), &Ekf::on_imu, USES("params"), MAX_WAIT(fw::unbounded)),
    ON(("odom", nav_msgs::msg::Odometry, trigger), &Ekf::on_odom, USES("params")),
    ON(("gps", sensor_msgs::msg::NavSatFix, trigger, QUEUE(16, drop_oldest)), &Ekf::on_gps, USES("params")),
    ON(("corr", nav::Correction, trigger, QUEUE(8, drop_oldest)), &Ekf::on_corr, USES("params")),
    ON_PERIOD(20ms, &Ekf::on_period, EMITS("state", "pose", "status")),
    ON_EOS(&Ekf::on_eos, EMITS("status")),
    SERVES(("reset", std_srvs::srv::Trigger), &Ekf::on_reset));
```

有多個處理函式時，每個處理函式必須明確宣告它使用的東西：

| 子句 | 意義 |
|---|---|
| `ON((埠), &Cls::fn, ...)` | 此 `trigger` 埠的資料交給 `fn` 處理 |
| `USES("a", "b")` | `fn` 讀取的 `latest` 埠、存取的資源、可呼叫的呼叫埠 |
| `EMITS("x", "y")` | `fn` 可能送出的輸出 |

沒有列出的一律不可使用。框架藉此得知每個處理函式的依賴，載入時的各項檢查（環、資料結束的順序、資源的取用）才能以處理函式為單位進行，而不必把整個 block 視為一體。

這種寫法有幾項與單一處理函式不同的規定：

- `INPUTS` 只能放 `latest` 埠。`trigger` 埠寫在 `ON(...)` 內，`sync` 埠寫在 `ON_SYNC(...)` 內。
- 宣告了卻沒有任何處理函式 `USES` 的 `latest` 埠，以及沒有任何處理函式 `EMITS` 的輸出，都是編譯錯誤。
- 同一個 `latest` 埠可以被多個處理函式 `USES`，同一個輸出也可以被多個處理函式 `EMITS`。

同一個 block 的資料依**到達順序**處理，不分埠。EKF 因此會依 IMU、輪速、GPS 實際到達的先後更新狀態。框架只保證到達順序；需要依時間戳記重新排序的融合（處理延遲到達的量測），要由演算法自行緩衝與排序。

### 7.3 處理函式的參數順序

各種處理函式的參數都依位置對應，順序如下。任何一種的最前面都可以再加上 `fw::Context&`。

| 處理函式 | 參數順序 |
|---|---|
| `ON` | 觸發輸入 → `USES` 依序 → `EMITS` 依序 |
| `ON_SYNC` | 各 `sync` 輸入依序 → `USES` → `EMITS` |
| `SYNC_TIMEOUT` | 各 `sync` 埠的 `fw::Optional<const T&>` → `USES` → `EMITS` |
| `ON_PERIOD`、`ON_EOS` | `USES` → `EMITS` |
| `CALLS` 的回應處理函式 | `const fw::Reply<Srv>&` → `USES` → `EMITS` |
| `SERVES` | `const Srv::Request&` → `fw::Responder<Srv>` → `USES` → `EMITS` |
| `ON_CONFIGURE` 等生命週期回呼 | `USES` |

`USES` 中列出的呼叫埠只是授權，不產生參數。以 `Ekf::on_period` 為例，它沒有 `USES`，`EMITS` 三個輸出，所以參數依序是三個輸出：

```cpp
ON_PERIOD(20ms, &Ekf::on_period, EMITS("state", "pose", "status"))
void on_period(nav::EkfState& state, PoseWithCovarianceStamped& pose, EkfStatus& status);
```

### 7.4 ON_PERIOD

`ON_PERIOD` 是與資料處理並存的計時器，語意與 `PERIOD` 相同，也接受 `catchup`。EKF 採用的是一種常見的安排：各個 `ON` 只更新內部狀態，由 `ON_PERIOD` 以固定頻率輸出。輸出的頻率因此與感測器的頻率無關。

### 7.5 等待時間的偵測

block 不可重入，所以一個處理函式執行得久，同一個 block 其他埠的資料就得等待。框架在每個統計視窗檢查各 `trigger` 埠的等待時間；若第 95 百分位超過容許值，且主要是被同一個 block 的其他處理函式占用，就提出警告，例如：

```text
[warn] estimator: on_imu(imu) allowed wait 5.0 ms, p95 wait 38.0 ms over 200 samples / 1.0 s, occupied by on_features (mean 40.0 ms); consider splitting the high-rate work into its own block (§5)
```

容許值預設為該埠資料的平均到達間隔，也就是假設每筆資料應在下一筆到達之前處理完。這個門檻可以由開發者指定：

```cpp
ON(("imu", Imu, trigger), &F::on_imu, MAX_WAIT(20ms))            // warn beyond 20 ms
ON(("log", Log, trigger), &F::on_log, MAX_WAIT(fw::unbounded))   // never warn on this port
OPTIONS(MAX_WAIT(fw::unbounded))                                 // never warn on this block
```

圖上也可以覆寫：`max_wait: { imu: 50ms }`。這項警告只供診斷，不改變 block 的健康狀態。看到它時，通常表示應把高頻的工作拆到另一個 block。

### 7.6 生命週期回呼與資料結束

生命週期回呼必須以巨集宣告，框架不依成員函式的名稱偵測：

| 回呼 | 呼叫時機 | 常見用途 |
|---|---|---|
| `ON_CONFIGURE` | 啟動時一次，資料開始流動之前 | 載入模型、開啟裝置、配置記憶體 |
| `ON_ACTIVATE` | 每次開始執行之前 | 重設狀態 |
| `ON_EOS` | 上游的資料全部結束之後 | 輸出最終結果 |
| `ON_DEACTIVATE` | 停止時 | 暫停裝置 |
| `ON_CLEANUP` | 最後 | 釋放資源 |

生命週期回呼可以 `USES` 資源與 `latest` 埠，但此時資料尚未流動，所以它用到的 `latest` 埠必須接到保證有初值的來源（`config://`，或宣告為 `GUARANTEED` 的 plugin 輸出），否則要宣告為 `fw::Optional`。EKF 在 `ON_CONFIGURE` 讀取上一次執行留下的位姿（來自 `state://`，第 12.3 節），第一次執行時沒有這個值，所以參數是 `fw::Optional`：

```cpp
void on_configure(fw::Optional<const PoseWithCovarianceStamped&> last) {
    if (last) {  // state:// from the previous run
        s_.x = last->pose.pose.position.x;
        s_.y = last->pose.pose.position.y;
    } else {
        s_.x = 10;  // where the simulated robot starts
    }
    s_.yaw = M_PI / 2;
}
```

`ON_EOS` 只在資料**真正結束**時呼叫，也就是所有 `trigger` 與 `sync` 上游都送出結束訊號之後。它可以 `USES` 與 `EMITS`。EKF 在重播結束時印出最終的統計並送出最後一筆狀態，供離線評估比對（第 15.5 節）。

接到即時感測器或 ROS topic 的 block，其 `ON_EOS` 永遠不會被呼叫，因為這些來源不會結束；按下 Ctrl-C 是停止，不是資料結束，只會觸發 `ON_DEACTIVATE` 與 `ON_CLEANUP`。`fw check` 會在載入時指出這類永遠不會執行的 `ON_EOS`。必須在停止時完成的收尾工作應放在 `ON_DEACTIVATE`。

只在 `ON` 中緩衝資料、到 `ON_PERIOD` 才處理的 block 另有一點要注意：block 結束時計時器先停止，然後才呼叫 `ON_EOS`，所以最後一段尚未處理的資料要在 `ON_EOS` 中處理完。

### 7.7 ON_SYNC 與 SYNC_TIMEOUT

class 形式以 `ON_SYNC` 宣告一組 `sync` 埠，並可另以 `SYNC_TIMEOUT` 宣告配對逾時的處理函式：某一埠已有資料，超過時限仍等不到可配對的資料時呼叫，已到的埠有值，未到的為空。

```cpp
struct PairBlock {
    void on_pair(const Reading& a, const Reading& b, double& out) { out = a.celsius + b.celsius; }
    void on_lonely(fw::Optional<const Reading&> a, fw::Optional<const Reading&> b, fw::Optional<double>& out) {
        if (a) out = a->celsius;   // degrade, report, or drop
    }
};

FW_REGISTER_ALGORITHM_CLASS(PairBlock,
    OUTPUTS(("out", double)),
    ON_SYNC((("a", Reading), ("b", Reading)), &PairBlock::on_pair, EMITS("out")),
    SYNC_TIMEOUT(200ms, &PairBlock::on_lonely, EMITS("out")),
    OPTIONS(SYNC_EXACT));
```

`ON_SYNC` 內的埠不必寫 `sync`，但整組埠外面多一層括號。未宣告 `SYNC_TIMEOUT` 時沒有逾時，配不上的資料依佇列策略淘汰並計入統計。

### 7.8 執行第一張圖

至此已經介紹了 `step1.graph.yaml` 用到的所有 block：

**`graphs/step1.graph.yaml`**

```yaml
version: 1
ros_distro: humble
boxes:
  sense:
    blocks:
      imu:   { driver: imu_sim }
      wheel: { driver: wheel_sim }
      gps:   { driver: gps_sim }
  est:
    blocks:
      ekf:   { algorithm: Ekf }
      reset: { ros: nav_reset_in, service: { name: /nav/reset, timeout: 2s } }
  io:
    blocks:
      ros: { ros: nav_ros_out, topics: { pose: /nav/pose, status: /nav/status, map: /nav/map, cmd: /nav/cmd_vel } }
edges:
  - config://sensors/imu.yaml   -> imu.params
  - config://sensors/wheel.yaml -> wheel.params
  - config://sensors/gps.yaml   -> gps.params
  - config://ekf.yaml           -> ekf.params
  - imu.imu    -> ekf.imu
  - wheel.odom -> ekf.odom
  - gps.fix    -> ekf.gps
  - ekf.pose   -> ros.pose
  - ekf.status -> ros.status
  - reset.call -> ekf.reset
```

`version` 與 `ros_distro` 是必填的。每個 block 以種類鍵（`driver`、`algorithm`、`ros`、`tree`）指明註冊名稱，種類必須與註冊的方式相符。`reset` 與 `ros` 兩個 ROS 邊界 block 留待第 13 章說明。

```bash
fw check graphs/step1.graph.yaml
fw launch graphs/step1.graph.yaml
```

`fw check` 對這張圖提出幾項警告，然後回報通過：

```text
warning: input 'ekf.corr' is not connected; its handler is never triggered by it
warning: ROS output 'ros.map' is not connected; nothing is published
warning: ROS output 'ros.cmd' is not connected; nothing is published
warning: 'ekf' (Ekf): ON_EOS is never called: ekf (ends) waits for ekf.on_reset waits for reset.call (calls), which never ends. To finish at the end of the data, run a graph without it (mode: job), or do the work in ON_DEACTIVATE
graphs/step1.graph.yaml: ok (3 box(es), 6 block(s))
```

這些警告在此都是預期的：這張最小的圖還沒有掃描匹配、地圖與任務，對應的埠自然沒有接線；最後一項則說明 EKF 的 `ON_EOS` 在這張圖上不會執行，因為它提供的服務接到一個永不結束的 ROS service 入口（第 7.6 節）。

圖啟動後，在另一個終端觀察輸出並呼叫重設服務：

```text
$ ros2 topic hz /nav/pose
average rate: 49.972
$ ros2 topic echo --once /nav/status
x: 3.0042123860397156
y: 9.489202982497014
yaw: 2.8170988282520337
cov_trace: 1.1034361007829685
updates: 633
gps_updates: 48
corrections: 0
---
$ ros2 service call /nav/reset std_srvs/srv/Trigger
response:
std_srvs.srv.Trigger_Response(success=True, message='ekf reset')
```

框內的連線不是 ROS topic，`ros2 topic list` 中看不到它們。圖內的資料要以 tap 觀察（第 15.1 節）。

---

## 8. 資料型別

在埠上流動的每一種型別都需要一個穩定的名稱，稱為**型別 ID**。圖檔、錄製檔與編輯器都以它識別型別。選擇型別時依序考慮：

1. ROS 已有合適的訊息時直接使用，不需註冊，可以跨框、可以錄製。
2. 資料只在一個框內流動時，寫成一般的 struct 並以 `FW_REGISTER_TYPE` 註冊。大部分的內部型別屬於這一類。
3. 資料要離開框，而沒有現成的訊息時，自行定義 `.msg`。
4. 無法序列化、但希望在 ROS 上觀察其摘要時，為型別加上 `VIEW`。
5. 框內想使用原生型別，跨框時才轉換為訊息時，使用 `TypeAdapter`。

### 8.1 行程內型別

**`types/nav_types.hpp`**（節錄）

```cpp
namespace nav {
struct EkfState {
    double x = 0, y = 0, yaw = 0, v = 0;
    double cov[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::uint64_t updates = 0;
};

struct Scan {  // a deskewed cloud in the map frame
    std::vector<float> xy;  // x0 y0 x1 y1 ...
    EkfState at;
};
}  // namespace nav

FW_REGISTER_TYPE(nav::EkfState, "nav/EkfState")
FW_REGISTER_TYPE(nav::Scan, "nav/Scan")
```

`FW_REGISTER_TYPE` 與 `FW_PARAMS` 一樣必須寫在全域範圍。型別 ID 建議採用 `專案/名稱` 的形式，不可包含 `/msg/` 或 `/srv/`。供多個檔案使用的型別放在 `types/` 下的標頭檔。

行程內型別沒有序列化的形式，因此不能跨框，也不能直接 tap。`ekf_nav` 的 `EkfState`、`Scan`、`Correction` 等都只在 `est` 框內流動；要送到其他框的位姿另以 ROS 訊息輸出。

型別名稱中含有逗號時（如 `std::map<std::string, int>`），巨集會在逗號處切開，必須先以 `using` 取別名。

基本型別已由框架註冊，同樣是行程內型別：

| C++ | 型別 ID |
|---|---|
| `bool` | `fw/bool` |
| `int`、`std::int32_t` | `fw/int32` |
| `std::int64_t` | `fw/int64` |
| `float` | `fw/float32` |
| `double` | `fw/float64` |
| `std::string` | `fw/string` |

### 8.2 ROS 訊息

ROS 的訊息型別可以直接作為埠的型別，不需註冊，型別 ID 即 `sensor_msgs/msg/Imu` 的形式。專案要在 `package.xml` 加上相依，並在 `CMakeLists.txt` 中找到套件、連結其 target：

```xml
<depend>sensor_msgs</depend>
```

```cmake
find_package(sensor_msgs REQUIRED)
fw_add_blocks(LIBRARIES fw::ros ${sensor_msgs_TARGETS})
```

要使用 `_TARGETS` 而非 `_LIBRARIES`，前者才帶有標頭檔的路徑。

框架另外提供一組與常用訊息對應的型別（`fw::Imu`、`fw::Pose`、`fw::Image` 等，標頭檔在 `fw/ros/msgs/`），在框內使用較方便，跨框時仍是官方的訊息。`fw::Image` 內含 `cv::Mat`。這些型別的時間戳記存於信封，以 `Msg<T>::stamp()` 讀取。型別 ID 的大小寫有別：`fw/int32` 是 `std::int32_t`，`fw/Int32` 是對應 `std_msgs/msg/Int32` 的 `fw::Int32`，兩者不能互接。

### 8.3 自訂訊息

`ekf_nav` 要對外發布 EKF 的狀態摘要，沒有現成的訊息可用，於是自行定義：

**`msg/EkfStatus.msg`**

```text
float64 x
float64 y
float64 yaw
float64 cov_trace
uint64 updates
uint64 gps_updates
uint64 corrections
```

專案本身即是 ROS package，訊息就在同一個 package 內產生：

**`CMakeLists.txt`**

```cmake
find_package(rosidl_default_generators REQUIRED)

rosidl_generate_interfaces(${PROJECT_NAME}
  msg/GridSummary.msg
  msg/EkfStatus.msg
  DEPENDENCIES std_msgs)
rosidl_get_typesupport_target(own_msgs_target ${PROJECT_NAME} rosidl_typesupport_cpp)

fw_add_blocks(LIBRARIES
  fw::ros
  ${own_msgs_target}
  ${std_msgs_TARGETS}
  ${sensor_msgs_TARGETS}
  ${geometry_msgs_TARGETS}
  ${nav_msgs_TARGETS}
  ${std_srvs_TARGETS})
```

`package.xml` 需加入 `rosidl_default_generators`、`rosidl_default_runtime` 與 `rosidl_interface_packages` 群組，完整內容見範例專案。之後以 `#include <ekf_nav/msg/ekf_status.hpp>` 引用，型別 ID 為 `ekf_nav/msg/EkfStatus`。

### 8.4 VIEW

佔據格地圖 `nav::Grid` 無法也不值得整份序列化，但希望在錄製檔中看到它的概況。`VIEW` 為行程內型別指定一個單向的轉換函式，把它轉成一個訊息：

```cpp
void grid_summary(const Grid& g, ekf_nav::msg::GridSummary& out);   // tiles, cells_hit, version

FW_REGISTER_TYPE(nav::Grid, "nav/Grid", VIEW(ekf_nav::msg::GridSummary, &nav::grid_summary))
```

有 `VIEW` 的型別可以 tap（發布或錄製的是轉換後的訊息），但仍然不能跨框。轉換只在 tap 開啟時進行。

### 8.5 TypeAdapter

`TypeAdapter` 讓一個原生型別在框內直接傳遞、跨框時自動轉換為訊息，做法是特化 `rclcpp::TypeAdapter`，再於註冊時指明對應的訊息：

```cpp
struct Celsius { double v = 0; };

template <>
struct rclcpp::TypeAdapter<Celsius, std_msgs::msg::Float64> {
    using is_specialized = std::true_type;
    using custom_type = Celsius;
    using ros_message_type = std_msgs::msg::Float64;
    static void convert_to_ros_message(const custom_type& s, ros_message_type& d) { d.data = s.v; }
    static void convert_to_custom(const ros_message_type& s, custom_type& d) { d.v = s.data; }
};
FW_REGISTER_TYPE(Celsius, "learn/Celsius", std_msgs::msg::Float64)
```

只有當型別確實是該訊息的另一種表示法時才適合這樣做，`fw::Image` 之於 `sensor_msgs/msg/Image` 即是一例。不應把不相干的資料硬套到某個現成的訊息上，否則 `ros2 topic echo` 與 RViz 會把它解讀成別的東西。

---

## 9. 共享資源

經由埠流動的資料是唯讀的。需要由多個 block 修改的大型狀態，例如記憶體中的地圖，則宣告為**共享資源**。在決定使用資源之前，應先確認較簡單的做法是否足夠：

| 情況 | 做法 |
|---|---|
| 一個 block 產生，其他 block 讀取 | 一般的輸出埠；資料不可變，多個下游共用同一個指標 |
| 只有一個 block 修改，資料大且每次只更新局部 | 快照：以輸出埠送出 copy-on-write 型別（第 9.7 節） |
| 多個 block 都要修改同一份資料 | 共享資源 |
| 讀取者不能等待，且資料可以分塊 | 共享資源，並設定 `policy: versioned` |
| 第三方函式庫要自行讀寫一個檔案 | `fw::File`（第 9.8 節） |

資源只能在它所屬的框內使用。其他框需要其中的資料時，由框內的一個 block 讀取資源並輸出訊息，`ekf_nav` 的 `map_export` 即扮演這個角色。

### 9.1 宣告與使用

資源的型別是一般的 struct：不需要繼承任何類別，裡面也不應放置 mutex。它必須可以預設建構，因為資源由框架建立。

block 在 `RESOURCES` 子句中宣告它要存取的資源與存取方式，處理函式以 `fw::Read<T>` 或 `fw::Write<T>` 取得，用法如同指標：

```cpp
void grid_update(const nav::Scan& s, fw::Write<nav::Grid> grid) {
    for (std::size_t i = 0; i + 1 < s.xy.size(); i += 2) {
        std::int32_t tx, ty;
        int idx;
        cell_of(*grid, s.xy[i], s.xy[i + 1], tx, ty, idx);
        auto t = grid->tiles.edit(nav::tile_key(tx, ty));
        if (t[idx] < 65535) ++t[idx];
    }
    ++grid->version;
}

FW_REGISTER_ALGORITHM(grid_update,
    INPUTS(("scan", nav::Scan, trigger, QUEUE(4, drop_oldest))),
    RESOURCES(("grid", nav::Grid, write)));
```

| `RESOURCES` 的宣告 | 函式參數 | 行為 |
|---|---|---|
| `("m", T, write)` | `fw::Write<T> m` | 獨占，可讀可寫 |
| `("m", T, read)` | `fw::Read<T> m` | 與其他讀取者共用，唯讀 |
| `("m", T, read, NONBLOCKING)` | `fw::Optional<fw::Read<T>> m` | 不等待；資源正被寫入時為空 |

資源參數以傳值的方式宣告，位置在輸入之後、輸出之前。`"grid"` 是這個 block 的資源埠名稱，與圖上資源的名稱無關。class 形式有多個處理函式時，用到資源的處理函式要在 `USES` 中列出它。

資源本身在圖上的框內建立，再以連線接到各 block 的資源埠：

```yaml
boxes:
  est:
    resources:
      grid:  { type: nav/Grid, policy: versioned, max_retained_tiles: 100000 }
      graph: { type: nav/PoseGraph, store: "data://graph/graph.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
    blocks:
      match:  { algorithm: scan_match }
      paint:  { algorithm: grid_update }
      export: { algorithm: map_export }
      pg:     { algorithm: PoseGraphBlock }
edges:
  - grid  -> [match.grid, paint.grid, export.grid]
  - graph -> pg.graph
```

`resources:` 位於框之下，與 `blocks:` 同層；`type:` 填型別 ID，不是 C++ 的名稱。讀或寫不寫在圖上，由 block 的宣告決定。一個 block 對同一個資源只能有一個埠；既要讀又要寫時宣告為 `write` 即可。

### 9.2 鎖

鎖完全由框架管理，處理函式中不會出現任何加鎖的程式碼：

- 處理函式執行前取得它宣告的所有資源，返回後釋放。拋出例外時同樣釋放。
- `write` 為獨占，`read` 可以多個同時進行。
- 一個處理函式使用多個資源時，一次全部取得，否則一個也不取。因此不會發生死結，也不需要考慮取鎖的順序。
- 等待資源的 block 不占用 worker；worker 會轉去執行其他工作。
- 依到達順序排隊：後到的讀取者不會插到等待中的寫入者之前，雙方都不會餓死。
- 輸出在釋放資源之後才送出，下游被觸發時資源已經可用。

開發者的責任只有兩項。第一，持有資源的處理函式要短，因為鎖在整次呼叫期間都被持有。第二，不可把資源內部的指標或參考保留到處理函式返回之後，也不可把 `fw::Read` / `fw::Write` 交給另一條執行緒；需要的資料應在處理函式內複製出來。

### 9.3 長時間運算：鎖外計算

第一項責任引出一個重要的寫法。位姿圖的最佳化需要讀取整張圖、計算數十毫秒以上、再把結果寫回；若在持有資源的處理函式內完成，計算期間其他使用者全部被擋住。正確的做法是拆成三段：

1. 短暫持有資源，把問題所需的資料**複製**出來，以輸出埠送出。
2. 由另一個不接觸資源的 block 進行計算。
3. 短暫持有資源，把結果**寫回**。

`ekf_nav` 的 `PoseGraphBlock` 負責第一段與第三段，`optimize` 負責第二段：

```cpp
class PoseGraphBlock {
public:
    void on_kf(const nav::KeyPose& kf, const nav::KeyframeParams& p, fw::Write<nav::PoseGraph> g,
               fw::Optional<nav::LoopProblem>& problem) {
        g->poses.push_back(kf);
        if (g->poses.size() % static_cast<std::size_t>(p.loop_every) != 0) return;
        nav::LoopProblem lp;
        lp.query = kf.id;
        const std::size_t from = g->poses.size() > 400 ? g->poses.size() - 400 : 0;
        lp.poses.assign(g->poses.begin() + static_cast<std::ptrdiff_t>(from), g->poses.end());
        problem = std::move(lp);     // a copy of the data, taken under the lock
    }
    void on_result(const nav::LoopResult& r, fw::Write<nav::PoseGraph> g) {
        // The graph grew meanwhile: match by id, skip what is gone
        std::size_t j = 0;
        for (auto& p : g->poses) {
            while (j < r.poses.size() && r.poses[j].id < p.id) ++j;
            if (j < r.poses.size() && r.poses[j].id == p.id) p = r.poses[j];
        }
        ++g->optimizations;
    }
};

FW_REGISTER_ALGORITHM_CLASS(PoseGraphBlock,
    INPUTS(("params", nav::KeyframeParams, latest)),
    RESOURCES(("graph", nav::PoseGraph, write)),
    OUTPUTS(("problem", nav::LoopProblem)),
    ON(("kf", nav::KeyPose, trigger), &PoseGraphBlock::on_kf, USES("params", "graph"), EMITS("problem")),
    ON(("result", nav::LoopResult, trigger, QUEUE(4, drop_oldest)), &PoseGraphBlock::on_result, USES("graph")));
```

```yaml
edges:
  - kfr.kf     -> pg.kf
  - pg.problem -> opt.problem
  - opt.result -> pg.result
```

計算期間資源沒有被持有，所以寫回時狀態可能已經改變。寫回的處理函式必須考慮這一點：上例以 id 對應，圖中新增的位姿保持不動，已不存在的略過。`optimize` 的輸入佇列深度為 1，計算期間到達的新問題只保留最後一個，不會堆積。

### 9.4 版本事件

每個資源自動帶有一個輸出埠 `<資源名>.version`，型別為 `fw::ResourceVersion`，每次寫入後送出遞增的版本號。把它接到 `trigger` 埠，就能在資源更新時執行某個 block：

```yaml
edges:
  - temps.version -> report.v
```

版本事件只表示「有更新」。處理函式讀到的永遠是資源當下的內容，未必是該版本的內容；需要每個版本完整內容的場合應使用快照。寫入者不可被自己寫入的資源的版本事件觸發，那會形成環，載入時報錯。

### 9.5 versioned 與 copy-on-write 型別

預設的鎖策略稱為 `writer_pref`：寫入期間讀取者等待。若讀取者不能等待（例如控制迴圈要查詢地圖），而資料可以切分成塊，則改用 `versioned`：

| | `writer_pref`（預設） | `versioned` |
|---|---|---|
| 讀取者 | 可能要等待寫入者 | 從不等待，取得最近一個完整的版本 |
| 寫入者 | 就地修改 | 修改副本，只複製被改到的區塊，完成後才發布 |
| 寫入途中拋出例外 | 已修改的部分保留 | 整次寫入作廢 |
| 型別的要求 | 任意 | 必須是 copy-on-write（COW）型別 |
| 適用 | 寫入很短，或每次修改的範圍很大 | 每次只修改一小部分 |

COW 型別以 `fw::TiledMap` 存放資料，並用 `FW_COW_TYPE` 依宣告順序列出**全部**成員：

```cpp
namespace nav {
using Tile = std::array<std::uint16_t, 64>;  // 8x8 cells of hit counts
struct Grid {
    double resolution = 0.2;
    std::uint64_t version = 0;
    fw::TiledMap<std::int64_t, Tile> tiles;
};
}  // namespace nav

FW_COW_TYPE(nav::Grid, resolution, version, tiles);
```

COW 型別的成員只能是 `fw::TiledMap`、另一個 COW 型別，或可以逐位元複製的型別（數值、`std::array`）。`std::vector` 之類的成員每次寫入都得整份複製，因此編譯時即被拒絕。

`fw::TiledMap<Key, Tile>` 的介面如下：

| 成員 | 用途 |
|---|---|
| `find(key)` | 唯讀；回傳 `const Tile*`，不存在時為 `nullptr` |
| `edit(key)` | 寫入用；回傳 `fw::TileRef<Tile>`，可用 `->`、`[]`、`.set(value)`，不存在時建立。必要時先複製該區塊 |
| `erase(key)` | 刪除，回傳 `bool` |
| `size()`、`empty()` | 區塊數 |
| `for_each(fn(key, const Tile&))` | 走訪所有區塊 |
| `for_each_changed(old, fn(key, const Tile* now))` | 只走訪與舊版本不同的區塊 |

處理函式的寫法在兩種策略下完全相同，差別只在圖上的 `policy:`。`fw::TileRef` 只在該次呼叫內有效，不可保留。一次修改整張地圖時 `versioned` 並不划算，應使用 `writer_pref`。

`max_retained_tiles: N` 用於監控：被舊版本留住的區塊數超過 `N` 時提出警告，通常表示有讀取者把舊版本保留得太久。它沒有預設值，不設定就不檢查。

在 `ekf_nav` 中，`paint` 每次掃描只改動地圖的少數區塊，`match` 以 10 Hz 讀取地圖且不應被寫入擋住，`export` 則每兩秒讀取一大片。這正是 `versioned` 適用的情形。

### 9.6 存檔與載入

資源設定 `store:` 之後，啟動時從檔案載入、正常結束時存回檔案。型別要在自己的 namespace 內提供兩個函式，框架以 ADL 尋找它們：

```cpp
namespace nav {
void fw_save(const PoseGraph& g, const std::filesystem::path& file);
void fw_load(PoseGraph& g, const std::filesystem::path& file);
}
```

```yaml
graph: { type: nav/PoseGraph, store: "data://graph/graph.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
```

| 鍵 | 意義 |
|---|---|
| `store: "data://x"` | 存檔的位置，對應專案的 `data/x` |
| `create_if_missing: true` | 檔案不存在時以預設建構的值開始。未設定而檔案不存在時啟動失敗 |
| `backup_on_open: true` | 啟動時先備份既有的檔案，備份存於 `<檔案>.backups/` |
| `keep: N` | 保留的備份份數。設定 `backup_on_open` 時必填 |

存檔只在正常結束（cleanup）時進行，執行中不會自動存檔。寫入是原子的；行程崩潰時保留的是上一次存下的檔案。備份可以用 `fw data backups data://graph/graph.txt` 列出，並在框停止後以 `fw data restore data://graph/graph.txt --backup 0` 還原。

### 9.7 快照

只有一個 block 修改資料時不需要資源。該 block 把 COW 型別放在自己的成員中，每次修改後以輸出埠送出；讀取者以 `latest` 埠接收。送出時只複製索引，未改動的區塊由各版本共用，讀取者拿到的則是一個不會再變的版本：

```cpp
struct Mapper {
    GridMap map;  // this block's own: no resource, no lock
    void operator()(const Reading& in, GridMap& out) {
        map.tiles.edit(static_cast<int>(in.celsius))[0] = in.celsius;
        out = map;  // cheap: shares every tile that did not change
    }
};
FW_REGISTER_ALGORITHM_CLASS(Mapper, INPUTS(("in", Reading, trigger, QUEUE(32, drop_oldest))), OUTPUTS(("map", GridMap)));
```

快照的版本由誰產生、何時發布都很明確。能用快照解決時，不必使用資源。

### 9.8 fw::File

有些函式庫（例如使用 sqlite 資料庫的 RTAB-Map）在運算中自行開啟並讀寫檔案，資料無法經由埠寫出。此時由框架管理這個檔案的位置、備份與崩潰後的處置，block 只取得路徑：

```cpp
struct FileUser {
    void on_configure(fw::File& db) { /* hand db.path() to the library */ }
    void on_x(const Reading& in);
};

FW_REGISTER_ALGORITHM_CLASS(FileUser,
    RESOURCES(("db", fw::File, read_write)),
    ON(("x", Reading, trigger, QUEUE(32, drop_oldest)), &FileUser::on_x),
    ON_CONFIGURE(&FileUser::on_configure, USES("db")));
```

```yaml
resources:
  db: { plugin: "data://db/run.txt", create_if_missing: true, backup_on_open: true, keep: 2 }
```

`fw::File` 在圖上以 `plugin:` 而非 `type:` 宣告，存取方式為 `read` 或 `read_write`，參數為 `const fw::File&` 或 `fw::File&`，提供 `path()` 與 `uri()`。框架不為它加鎖，而是在載入時確保一個檔案只有一個 `read_write` 的使用者。除了與 `store:` 相同的 `create_if_missing`、`backup_on_open`、`keep` 之外，另有下列選項：

| 鍵 | 意義 |
|---|---|
| `after_crash: use_as_is` | 預設。上次未正常關閉時照常使用該檔案，並回報 degraded |
| `after_crash: restore_last_clean` | 上次未正常關閉時，改用最近一份正常關閉時的備份 |
| `validate: 名稱` | 挑選備份時以此函式檢查內容；函式以 `FW_REGISTER_FILE_VALIDATOR("名稱", &fn)` 註冊 |
| `copy_on_open: true` | 交給 block 一份複本，結束時刪除，原檔不變。適合重播；不可與寫入相關的選項並用 |

崩潰後留下的檔案一律先備份，不會被直接覆蓋。能以埠解決的需求不應使用 `fw::File`：只是要在結束時存檔，`store:` 或 `out://`（第 12.2 節）更為簡單。

---

## 10. 環與回饋

機器人系統中回饋無所不在：掃描匹配依賴目前的位姿，算出的修正量又回頭修正位姿。fw 允許圖上有環，但要求環符合幾條規則，以保證它不會無限觸發，也不會在啟動時互相等待。

`ekf_nav` 的 `est` 框中有這樣一個環：

```text
ekf ─ state ─► deskew.pose (latest)        deskew ─ scan ─► match ─ corr ─► ekf.corr (trigger)
```

```yaml
edges:
  - ekf.state   -> [deskew.pose, kfr.state, tfm.state]
  - lidar.cloud -> deskew.cloud
  - deskew.scan -> [match.scan, paint.scan]
  - match.corr  -> ekf.corr
```

這個環之所以成立，是因為 `deskew.pose` 是 `latest` 埠：位姿更新時不會觸發 `deskew`，環在這裡被切開。又因為它宣告了 `INIT(nav::EkfState{})`，第一筆點雲到達時即使 EKF 還沒有輸出也能執行，不會形成「`deskew` 等位姿、位姿的修正等 `deskew`」的局面。

載入時檢查的規則如下，違反時 `fw check` 與 `fw launch` 都會報錯並指出環上的連線：

| 規則 | 目的 |
|---|---|
| R1 環上至少要有一條接到 `latest` 埠的連線 | 防止無限觸發 |
| R2 環上的 `latest` 埠必須有 `INIT`，或讀取它的處理函式把它宣告為 `fw::Optional` | 防止啟動時互相等待 |
| R3 `sync` 埠不可位於環上 | 環上的資料永遠對不齊 |
| R5 環上的 `trigger` 連線佇列深度為 1 時提出警告 | 回饋事件可能被新的事件取代 |

這些檢查以處理函式為單位。EKF 的 `on_corr` 只更新狀態、不送出任何輸出（它沒有 `EMITS`），所以 `match.corr -> ekf.corr` 這條連線到 `on_corr` 就結束了，不會經由 EKF 延續成另一個環。這也是多個處理函式的 block 必須宣告 `USES` 與 `EMITS` 的原因之一。

回饋的資料必然是過時的：修正量是依據稍早的位姿算出的。輸出繼承觸發輸入的時間戳記，接收端可以據此判斷修正量對應的時刻，如何處理則由演算法決定。

---

## 11. 呼叫連線

一個 block 需要向另一個 block 提出請求、得到回應後再繼續時，使用呼叫連線。它的形式與 ROS service 相同，服務型別是任何帶有巢狀 `Request` 與 `Response` 的型別，ROS 的 `.srv` 可以直接使用。

呼叫是非阻塞的：`ctx.call()` 立刻返回，回應到達時觸發另一個處理函式。

```cpp
struct AddSrv {
    struct Request  { int a = 0; int b = 0; };
    struct Response { int sum = 0; };
};
FW_REGISTER_TYPE(AddSrv::Request, "learn/AddRequest")
FW_REGISTER_TYPE(AddSrv::Response, "learn/AddResponse")

struct Adder {      // the provider
    void serve(const AddSrv::Request& req, fw::Responder<AddSrv> res) {
        AddSrv::Response r;
        r.sum = req.a + req.b;
        res.reply(r);        // or move res into a member and reply later
    }
};

struct Asker {      // the caller
    int n = 0;
    void on_x(fw::Context& ctx, const Reading&) { ctx.call("add", AddSrv::Request{++n, 100}); }
    void on_reply(const fw::Reply<AddSrv>& r, fw::Optional<int>& out) {
        if (r.ok()) out = r.response().sum;
    }
};

FW_REGISTER_ALGORITHM_CLASS(Adder, SERVES(("add", AddSrv), &Adder::serve));
FW_REGISTER_ALGORITHM_CLASS(Asker,
    OUTPUTS(("sum", int)),
    ON(("x", Reading, trigger, QUEUE(16, drop_oldest)), &Asker::on_x, USES("add")),
    CALLS(("add", AddSrv, MAX_INFLIGHT(4), TIMEOUT(1s)), &Asker::on_reply, EMITS("sum")));
```

圖上是一條由呼叫者指向提供者的連線，回應不另外畫出：

```yaml
edges:
  - ask.add -> add.add
```

| 語法 | 意義 |
|---|---|
| `CALLS((埠, Srv, 選項...), &C::on_reply, EMITS(...))` | 宣告呼叫埠與回應的處理函式 |
| `MAX_INFLIGHT(n)` | 同時進行中的呼叫數上限（預設 1），超過時立即回應 `busy` |
| `TIMEOUT(t)` | 回應的時限（預設 1 s），以實際時間計算 |
| `USES("埠")` | 要在其中呼叫 `ctx.call()` 的處理函式必須列出該呼叫埠 |
| `SERVES((埠, Srv), &C::serve)` | 宣告提供的服務 |

框架保證每次呼叫恰好收到一個回應，呼叫者不會無限期等待。`r.status()` 為下列之一：

| 狀態 | 意義 |
|---|---|
| `ok` | 成功；只有此時可以讀取 `r.response()` |
| `failed` | 提供者以 `res.fail("原因")` 回報失敗，原因由 `r.error()` 取得 |
| `timeout` | 超過 `TIMEOUT`。遲到的回應會被丟棄 |
| `busy` | 超過 `MAX_INFLIGHT` |
| `unavailable` | 沒有可以回應的提供者 |
| `abandoned` | 提供者沒有回應就丟棄了 `Responder`，或框正在停止 |

`timeout` 與 `busy` 適合重試，但應有次數上限；`abandoned` 表示提供者已放棄該請求，不應重試。回應中的 `r.request()` 是原本的請求，呼叫者可以用它對應自己的狀態。`fw::Responder` 可以移動、不可複製，存入成員即可稍後回應。

呼叫連線限於同一個框內，一個呼叫埠只能接一個提供者，一個提供者可以服務多個呼叫者。呼叫連線在環的檢查中視為一條 `trigger` 連線，因此互相呼叫的兩個 block 在載入時就會被擋下。框架不提供同步的呼叫，因為等待回應時占住 worker，互相呼叫就會死結。

呼叫連線適用於粗粒度的請求，例如對齊、存檔、重定位，每秒數次以內。一次運算中要進行上千次的細粒度查詢（碰撞檢查、距離查詢）不適合，每次都要經過排程器往返；這類需求應以讀取共享資源的方式實作。

`ekf_nav` 的 EKF 以 `SERVES` 提供重設服務，呼叫者則是 ROS 邊界上的 `nav_reset_in`，它把外部的 ROS service 請求轉成圖內的呼叫（第 13.4 節）：

```cpp
SERVES(("reset", std_srvs::srv::Trigger), &Ekf::on_reset)
```

```yaml
edges:
  - reset.call -> ekf.reset
```

---

## 12. 檔案與 URI

圖上的檔案一律以 URI 表示。URI 的前綴就是專案內的資料夾名稱，同時決定由哪個 plugin 處理：

```text
config://sensors/lidar.yaml#/extrinsic
  │        │                   └─ 片段：YAML 內的路徑
  │        └─ 檔案：<專案>/config/sensors/lidar.yaml
  └─ 前綴：資料夾，也是處理它的 plugin
```

路徑不可以 `/` 開頭，也不可包含 `..` 或 `:`。寫在連線中的 URI 不要加引號。

### 12.1 內建的前綴

| 前綴 | 方向 | 用途 |
|---|---|---|
| `config://` | 讀取；寫入為提案 | 參數（第 5 章） |
| `data://` | 供資源使用 | `store:` 與 `fw::File`（第 9 章） |
| `bags://` | 供 mcap driver 的 `file:` 使用 | 重播用的錄製檔（第 15.4 節） |
| `out://` | 寫入 | 輸出結果 |
| `state://` | 讀取與寫入 | 下次啟動時要接續的狀態 |

### 12.2 out://

把輸出接到 `out://` 的 URI，資料就寫入檔案，block 本身不需要開檔。`ekf_nav` 把位姿錄成軌跡檔：

```yaml
edges:
  - ekf.pose -> [ros.pose, mission.pose, state://last_pose, out://traj/live-{start}.mcap]
```

行為依副檔名而定：`.yaml` 每筆都以最新的值取代整個檔案；`.mcap` 逐筆附加，之後可以重播。路徑中可以使用 `{start}`（啟動時間，格式 `YYYYmmdd-HHMMSS`）與 `{box}`。寫入的型別必須有 `.msg` 形式。檔案先以 `.partial` 為名寫入，正常結束時才改名；行程崩潰時留下的是 `.partial` 檔。

寫入在專屬的執行緒上進行，不占用 worker。預設的佇列為 1024 筆、滿載時丟棄新到的，可以在連線上調整：`{ from: ekf.pose, to: out://traj/x.mcap, queue: 4096 }`。

### 12.3 state://

`state://` 的 URI 既可寫入也可讀取。讀到的是**上一次執行**留下的值；本次執行中寫入的值不會從讀取端送出，所以不會自己餵給自己。

EKF 以它在重新啟動後從上次的位置繼續：

```yaml
edges:
  - state://last_pose -> ekf.last
  - ekf.pose -> [..., state://last_pose]
```

第一次執行時沒有狀態檔，`ekf.last` 沒有值，所以 EKF 以 `fw::Optional` 接收它（第 7.6 節）。狀態檔存於專案的 `state/` 資料夾。

狀態與參數的差別在於：`state://` 的寫入直接生效，不需確認；寫入 `config://` 則是需要審核的提案（第 5.6 節）。

### 12.4 讀取檔案的 plugin

格式自訂、由多個 block 共用的唯讀檔案（詞袋、標定檔、離線地圖）適合寫成 filesystem plugin。plugin 定義一個新的 URI 前綴，在圖上表現為一個資料來源：

**`filesystem/plugins/words.cpp`**

```cpp
using WordList = std::vector<std::string>;
FW_REGISTER_TYPE(WordList, "learn/WordList")

namespace {
struct WordsPlugin {
    void on_configure(fw::PluginContext& ctx) { load(ctx); }
    void on_changed(fw::PluginContext& ctx) { load(ctx); }
    void load(fw::PluginContext& ctx) {
        std::ifstream f(ctx.path());
        if (!f) throw std::runtime_error("cannot read " + ctx.path());
        WordList words;
        for (std::string w; f >> w;) words.push_back(w);
        ctx.emit("words", std::move(words));
    }
};
}  // namespace

FW_REGISTER_FS_PLUGIN(WordsPlugin, PREFIX("vocab"),
    OUTPUTS(("words", WordList, GUARANTEED)),
    ON_CONFIGURE(&WordsPlugin::on_configure),
    ON_FILE_CHANGED(&WordsPlugin::on_changed));
```

```yaml
edges:
  - vocab://words.txt -> cnt.words      # <專案>/vocab/words.txt
```

| 子句 | 意義 |
|---|---|
| `PREFIX("x")` | URI 的前綴，也是資料夾名稱；限小寫字母、數字與底線 |
| `OUTPUTS((埠, T, GUARANTEED))` | `GUARANTEED` 表示 `ON_CONFIGURE` 之後必定有值。接到它的 `latest` 埠不需要 `INIT`，也可以用於生命週期回呼 |
| `ON_FILE_CHANGED(&C::fn)` | 檔案變動時呼叫；未宣告時不監看檔案 |
| `PARAMS(T)` | plugin 自己的參數；圖上寫作 `config://ws.yaml -> maps://site/:params` |
| `ONE_INSTANCE` | 同一個檔案在整張圖上只載入一份 |

plugin 的回呼都以 `fw::PluginContext&` 為參數，它提供 `path()`（實際的檔案路徑）、`uri()`、`fragment()`、`root()`、`emit()`、`report()`、`warn()` 與 `params<T>()`。plugin 有多個輸出時，連線要指明埠：`map://site.bin:snapshot -> loc.map`。

資料量大於記憶體、需要依位置載入局部的情況，框架另有 `fw::WorkingSet`，用法見 `fw/include/fw/working_set.hpp` 開頭的說明。

### 12.5 寫入檔案的 plugin

要把行程內型別存成自訂的格式時，為 plugin 宣告寫入埠。寫入的處理函式在 plugin 專屬的執行緒上執行：

```cpp
struct TrajWriter {
    std::ofstream f;
    void on_configure(fw::PluginContext& ctx) { f.open(ctx.path()); }
    void on_n(fw::PluginContext& ctx, const int& n) {
        f << n << "\n";
        ctx.wrote(sizeof(n));  // write statistics
    }
    void on_eos(fw::PluginContext&) { f.close(); }
};

FW_REGISTER_FS_PLUGIN(TrajWriter, PREFIX("traj"),
    ON(("n", int, trigger, QUEUE(256, drop_newest)), &TrajWriter::on_n),
    ON_CONFIGURE(&TrajWriter::on_configure),
    ON_EOS(&TrajWriter::on_eos));
```

```yaml
edges:
  - src.n -> traj://run.txt
```

寫入埠必須宣告 `QUEUE`，因為丟棄資料意味著檔案內容不完整；有任何資料被丟棄時 plugin 轉為 degraded。目標資料夾（此例為 `traj/`）要事先建立。

呼叫者需要確認資料已經寫入磁碟時，以呼叫連線搭配 `fw::WriteFile<T>` 取代單純的輸出，用法見 `fw/include/fw/write_file.hpp`。

---

## 13. 行程框與 ROS 邊界

### 13.1 分框

`ekf_nav` 的現場圖把 19 個 block 分在四個框中：

```yaml
boxes:
  sense:
    workers: 1
    tap_record: true
    blocks: { ... }            # the four sensor drivers
  est:
    workers: 3
    stop_timeout: 20s
    tap_record: true
    blocks: { ... }            # ekf, scan, map, pose graph
    resources: { ... }
  mission:
    workers: 2
    on_crash: restart
    restart_backoff: 2s
    tap_record: true
    blocks: { ... }            # battery, the mission tree
  io:
    workers: 1
    priority: { nice: 10 }
    blocks: { ... }            # the ROS topics and TF
```

分框時受兩條規則約束，都由載入檢查把關：

- 使用同一個資源的 block 必須位於同一個框。`grid` 與 `graph` 的使用者因此都在 `est`。
- 跨框連線的型別必須有 `.msg` 形式。`nav::Scan`、`nav::KeyPose` 之類的行程內型別所連接的 block 也就必須留在同一個框。

除此之外，如何分框是設計上的選擇。分框換來崩潰隔離與獨立的優先權，代價是邊界上的序列化。`ekf_nav` 的考量是：感測器與估測分開，之後才能以錄製檔取代整個 `sense` 框；任務邏輯獨立一框並設定自動重啟，它出錯時不影響定位；對外的 ROS 通訊放在低優先權的 `io` 框，外部節點的狀況不會拖累核心運算。

需要注意的是，高頻且每筆都不能遺失的資料跨框時，仍要承擔序列化的成本，接收框處理不及也可能遺失資料。離線評估時應把資料來源與處理它的 block 放在同一個框（第 15.5 節）。

### 13.2 跨框連線

跨框的連線在圖上與框內的連線寫法相同，不需要任何程式。框架為每個跨框的輸出建立一個 topic，名稱為 `/fw/<框>/<block>/<埠>`，內容是框架的信封型別，其中保有原訊息與信封上的時間戳記。這些 topic 屬於框架內部；要以原本的型別觀察資料，應使用 tap，或接到 ROS 輸出。

QoS 由連線兩端的宣告推導：

| 連線 | QoS |
|---|---|
| 接到 `latest` 埠 | reliable、transient_local、深度 1。較晚啟動或重啟的框仍能取得上游的最後一筆 |
| 上游宣告 `STREAM(n)` | reliable、深度 `n` |
| 其他 | best_effort，深度同接收端的佇列 |
| `mode: job` 的圖 | 一律 reliable |

需要時可以逐條連線覆寫。加強（改為 reliable、加大深度）一律允許；削弱 `STREAM(n)` 的保證則是載入錯誤，要削弱必須修改程式中的宣告：

```yaml
edges:
  - { from: ekf.pose, to: ros.pose, qos: { reliability: reliable, depth: 10 } }
```

把行程內型別接到另一個框是載入錯誤，訊息會建議把兩個 block 放進同一個框，或讓上游輸出一個 `.msg` 版本。

### 13.3 ROS topic

與圖外的 ROS 節點交換資料要經過 ROS 邊界 block。邊界 block 只宣告埠與型別，不需要處理函式；topic 的名稱寫在圖上：

**`algorithms/io/nav_ros.cpp`**（節錄）

```cpp
FW_REGISTER_ROS_OUTPUT(nav_ros_out,
    INPUTS(("pose", geometry_msgs::msg::PoseWithCovarianceStamped, trigger),
           ("status", ekf_nav::msg::EkfStatus, trigger),
           ("map", nav_msgs::msg::OccupancyGrid, trigger),
           ("cmd", geometry_msgs::msg::Twist, trigger)));
```

```yaml
ros: { ros: nav_ros_out, topics: { pose: /nav/pose, status: /nav/status, map: /nav/map, cmd: /nav/cmd_vel } }
```

訂閱外部 topic 則使用 `FW_REGISTER_ROS_INPUT(name, OUTPUTS((埠, 型別)))`。圖上的種類鍵是 `ros:`。`topics:` 中每個埠可以只寫 topic 名稱，或寫成帶有選項的 map：

```yaml
sub: { ros: scan_in, topics: { scan: { topic: /scan, qos: { reliability: best_effort, depth: 5 }, stamp: header_or_receive } } }
```

`stamp` 決定信封上的時間戳記與 `header.stamp` 之間如何轉換：

| 方向 | 值 | 行為 |
|---|---|---|
| 輸入 | `header` | 取 `header.stamp`；為 0 時丟棄該筆並回報 degraded。含 header 的型別的預設值 |
| 輸入 | `header_or_receive` | 取 `header.stamp`；為 0 時改用接收時間 |
| 輸入 | `receive` | 取接收時間。不含 header 的型別只能使用它 |
| 輸出 | `envelope` | 把信封的時間戳記寫入 `header.stamp`。含 header 的型別的預設值 |
| 輸出 | `message` | 保留處理函式寫入的 `header.stamp` |

輸入的 `header.stamp` 為 0 時，框架不會自行改用接收時間，因為那等於替使用者決定混用兩種時鐘。遇到這種來源時，明確設定 `stamp: header_or_receive`。

### 13.4 ROS service 與 TF

| 巨集 | 方向 | 圖上的連線 |
|---|---|---|
| `FW_REGISTER_ROS_SERVICE_IN(name, Srv [, &on_error])` | 外部的請求進入圖內，交給某個 `SERVES` | `reset.call -> ekf.reset` |
| `FW_REGISTER_ROS_SERVICE_OUT(name, Srv)` | 圖內的 `CALLS` 轉給外部的 service | `caller.x -> out.serve` |

```cpp
#include "fw/ros/service.hpp"

void reset_failed(fw::CallStatus, const std::string& error, std_srvs::srv::Trigger::Response& r) {
    r.success = false;
    r.message = error;
}
FW_REGISTER_ROS_SERVICE_IN(nav_reset_in, std_srvs::srv::Trigger, &reset_failed);
```

```yaml
reset: { ros: nav_reset_in, service: { name: /nav/reset, timeout: 2s } }
```

ROS service 沒有錯誤的通道，所以 `ROS_SERVICE_IN` 可以附帶一個函式，在圖內的呼叫未以 `ok` 結束時填寫回應；沒有這個函式時外部的呼叫者收不到回應，`fw check` 會警告。`service:` 的 `timeout` 對 `ROS_SERVICE_IN` 是必填的；`ROS_SERVICE_OUT` 的逾時與並行數屬於呼叫者的 `CALLS`，不寫在這裡。

TF 的發布使用 `FW_REGISTER_TF_OUTPUT`，輸入為 `geometry_msgs::msg::TransformStamped`；圖上寫 `topics: { 埠: { static: true } }` 時發布到 `/tf_static`。

```cpp
#include "fw/ros/tf.hpp"
FW_REGISTER_TF_OUTPUT(nav_tf, INPUTS(("base", geometry_msgs::msg::TransformStamped, trigger)));
```

讀取 TF 則使用內建的 `tf_in`（ROS 邊界，輸出 `tf` 與 `tf_static`）與 `tf_buffer`（algorithm，輸出型別為 `fw::TfBuffer` 的 `buffer`）。需要查詢座標轉換的 block 以 `latest` 埠接收 buffer，再呼叫 `tf.lookup("map", "base_link", time)`；回傳值在失敗時帶有 `error`。

### 13.5 優先權與崩潰處理

框的 `priority` 設定其行程的排程優先權，`nice`（-20 至 19）與 `realtime`（1 至 99）擇一：

```yaml
priority: { nice: 10 }
priority: { realtime: 50, cpus: [2, 3], lock_memory: true }
```

`realtime` 是軟即時，不提供硬即時的保證。權限不足時為載入錯誤；容器需要 `--cap-add=SYS_NICE --ulimit rtprio=99`，`fw new` 產生的開發容器已經包含。

`on_crash` 決定框崩潰之後的處置：

| 鍵 | 意義 |
|---|---|
| `on_crash: report` | 預設。只回報，不重啟 |
| `on_crash: restart` | 重啟該框，其他框不受影響 |
| `restart_backoff` | 重啟前等待的時間；`restart` 時必填 |
| `max_restarts`、`restart_window` | 時間視窗內重啟次數的上限，超過即放棄。預設不設上限 |

`ekf_nav` 的 `mission` 框設定為自動重啟。專案附有一個故障注入用的 block `Chaos`，把 `config/chaos.yaml` 的 `crash_after_s` 設為正值（例如 20），`mission` 框就會在啟動若干秒後呼叫 `abort()`。此時 `fw launch` 印出框崩潰與重啟的訊息，兩秒後 `mission` 回到執行狀態，其他三個框持續運作。有框崩潰過的那次執行，`fw launch` 最後的結束碼為 5。

崩潰的紀錄（最近 50 筆）存於 `/tmp/fw-$(id -u)/crashes.jsonl`；設有 `XDG_RUNTIME_DIR` 時在 `$XDG_RUNTIME_DIR/fw/`。

---

## 14. 行為樹

任務層級的流程，例如先檢查條件、失敗時改做另一件事、執行到一半可以中止、逾時與重試，若以一般的 block 與連線表達，很快就會難以維護。fw 以**行為樹**處理這類流程：流程寫在一個樹檔中，樹的葉節點是一小段 C++，整棵樹在圖上是一個 block，稱為 behavior block。節點的語意比照 BehaviorTree.CPP 4.11（以下稱 BT.CPP），熟悉它的讀者可以直接沿用既有的知識。

### 14.1 任務的樹

`ekf_nav` 的任務是：電量足夠時沿四個路徑點巡邏，電量不足時回去充電。樹分成三個檔案，根樹引用另外兩棵子樹：

**`graphs/trees/mission.tree.yaml`**

```yaml
version: 1
inputs:
  pose: { type: geometry_msgs/msg/PoseWithCovarianceStamped, mode: trigger, queue: { depth: 4, policy: drop_oldest } }
  battery: { type: fw/float64, mode: latest, init: 100 }
outputs:
  cmd: { type: geometry_msgs/msg/Twist }
  charging: { type: fw/bool }
root:
  Fallback:
    children:
      - ReactiveSequence:
          children:
            - battery_ok: { level: "{battery}", min: 20 }
            - SubTree: { tree: trees/patrol.tree.yaml, name: patrol, pose: "{pose}", cmd: "{cmd}" }
      - SubTree: { tree: trees/dock.tree.yaml, name: dock, level: "{battery}", charging: "{charging}" }
```

**`graphs/trees/patrol.tree.yaml`**

```yaml
version: 1
inputs:
  pose: { type: geometry_msgs/msg/PoseWithCovarianceStamped }
outputs:
  cmd: { type: geometry_msgs/msg/Twist }
blackboard:
  wp: { type: fw/int32, init: 0 }
root:
  Sequence:
    children:
      - next_goal: { index: "{wp}", goal: "{goal}" }
      - RetryUntilSuccessful:
          num_attempts: 3
          child:
            Timeout:
              duration: 40s
              child: { GoTo: { pose: "{pose}", goal: "{goal}", cmd: "{cmd}" } }
```

**`graphs/trees/dock.tree.yaml`**

```yaml
version: 1
inputs:
  level: { type: fw/float64 }
outputs:
  charging: { type: fw/bool }
root:
  Sequence:
    children:
      - Sleep: { duration: 1s }
      - Charge: { level: "{level}", charging: "{charging}" }
```

樹檔的 `inputs` 與 `outputs` 是這棵樹的對外介面，在圖上成為 behavior block 的埠：

```yaml
boxes:
  mission:
    blocks:
      bat:     { algorithm: Battery }
      mission: { tree: trees/mission.tree.yaml }     # relative to graphs/
edges:
  - ekf.pose         -> mission.pose
  - bat.level        -> mission.battery
  - mission.charging -> bat.charging
  - mission.cmd      -> ros.cmd
```

樹的執行以 **tick** 為單位。`pose` 是 `trigger` 輸入，每收到一筆位姿就從根節點 tick 一次；`battery` 是 `latest`，只更新數值而不引發 tick。根節點的 `Fallback` 先嘗試巡邏：`ReactiveSequence` 在每個 tick 重新檢查 `battery_ok`，電量低於 20 時它失敗，進行中的巡邏被中止（`GoTo` 收到 halted，送出零速度），`Fallback` 轉而執行充電的子樹，直到電量回到 95 以上。

### 14.2 BT algorithm

樹的葉節點稱為 BT algorithm。它與一般的 algorithm 是兩種不同的東西：以另一組巨集註冊，只能放在樹檔中，由樹的 tick 而非資料觸發，並回傳 `fw::bt::Status`。把其中一種放到另一種的位置是載入錯誤。

BT algorithm 有三種，對應 BT.CPP 的三種節點：

| BT.CPP | 註冊巨集 | 呼叫時機 | 可回傳 |
|---|---|---|---|
| `ConditionNode` | `FW_REGISTER_BT_CONDITION(fn, ...)` | 每次被 tick | SUCCESS、FAILURE |
| `SyncActionNode` | `FW_REGISTER_BT_ACTION(fn, ...)` | 每次被 tick | SUCCESS、FAILURE |
| `StatefulActionNode` | `FW_REGISTER_BT_ACTION_CLASS(Cls, ..., ON_START, ON_RUNNING, ON_HALTED)` | 見下 | SUCCESS、FAILURE、RUNNING |

前兩種另有 `_CLASS` 的版本，以 `ON_TICK(&Cls::fn)` 指定處理函式。`ekf_nav` 的葉節點涵蓋了這三種：

**`algorithms/mission/leaves.cpp`**（節錄）

```cpp
fw::bt::Status battery_ok(const double& level, const double& min) {
    return level >= min ? fw::bt::Status::SUCCESS : fw::bt::Status::FAILURE;
}

// The next waypoint of a square patrol
fw::bt::Status next_goal(fw::InOut<int>& index, nav::Goal& goal) {
    if (!index.has_value()) index.emplace(0);
    static const double wp[4][2] = {{10, 0}, {0, 10}, {-10, 0}, {0, -10}};
    *index = (*index + 1) % 4;
    goal = nav::Goal{wp[*index][0], wp[*index][1]};
    return fw::bt::Status::SUCCESS;
}

struct GoTo {
    fw::bt::Status start(const PoseWithCovarianceStamped& pose, const nav::Goal& goal, Twist& cmd);
    fw::bt::Status running(const PoseWithCovarianceStamped& pose, const nav::Goal& goal, fw::Optional<Twist>& cmd);
    void halted(fw::Optional<Twist>& cmd) { cmd = Twist{}; }
};

FW_REGISTER_BT_CONDITION(battery_ok, INPUTS(("level", double, latest), ("min", double, latest)));
FW_REGISTER_BT_ACTION(next_goal, INPUTS(("index", int, inout)), OUTPUTS(("goal", nav::Goal)));
FW_REGISTER_BT_ACTION_CLASS(GoTo,
    INPUTS(("pose", PoseWithCovarianceStamped, latest), ("goal", nav::Goal, latest)),
    OUTPUTS(("cmd", Twist)),
    ON_START(&GoTo::start, USES("pose", "goal"), EMITS("cmd")),
    ON_RUNNING(&GoTo::running, USES("pose", "goal"), EMITS("cmd")),
    ON_HALTED(&GoTo::halted, EMITS("cmd")));
```

`StatefulAction` 的三個處理函式分別在不同的時機呼叫：節點由 IDLE 被 tick 時呼叫 `ON_START`；處於 RUNNING 而再次被 tick 時呼叫 `ON_RUNNING`；處於 RUNNING 而被中止時呼叫 `ON_HALTED`。三者都必須宣告。

BT algorithm 的規定如下：

- 輸入一律為 `latest` 或 `inout`。它不由資料觸發，所以不能宣告 `trigger` 或 `sync`，也不能使用 `ON`、`ON_SYNC`、`PERIOD`、`ON_EOS`、`CALLS`、`SERVES` 等子句。可以使用 `RESOURCES`、`OPTIONS(THREADS(n))` 與四個生命週期回呼。
- Condition 沒有輸出，不能寫入資源，也不能有 `inout` 埠；需要寫入時註冊為 Action。
- `ON_HALTED` 回傳 `void`。不論輸入有沒有值它都會被呼叫，所以它 `USES` 的輸入要宣告為 `fw::Optional`。
- 埠的名稱不可為 `name`、`child`、`children`，這是樹檔的保留字。
- 回傳不被允許的狀態（例如 Condition 回傳 RUNNING）視為 FAILURE，並計入 `bad_status`。
- 樹中每個葉節點是一個獨立的物件；同一個 class 出現兩次就是兩個物件。

### 14.3 鍵與埠

樹內的資料存放在**鍵**上，鍵相當於 BT.CPP 的 blackboard 項目，只保存最新的值。樹檔中葉節點的每個埠接到一個鍵，或填入一個常值：字串恰為 `"{名稱}"` 時表示接到鍵，其餘都是常值，載入時依埠的型別轉換。上例的 `min: 20` 是常值，`level: "{battery}"` 接到鍵 `battery`。

鍵的來源有三種：樹的 `inputs` 與 `outputs`（名稱即鍵名）、`blackboard:` 中宣告的內部鍵，以及第一個寫入它的埠隱含建立的鍵（如 `patrol` 中的 `goal`）。使用同一個鍵的埠必須是同一個型別。樹的 `inputs` 在樹內是唯讀的。

葉節點的參數形式決定鍵沒有值時的行為：

| 參數 | 鍵沒有值時 |
|---|---|
| `const T&`、`Msg<T>` | 不呼叫該節點，直接判定 FAILURE，計入 `missing_input` |
| `fw::Optional<const T&>`、`fw::Optional<Msg<T>>` | 照常呼叫，由節點判斷 |
| `T&`（輸出） | 返回時必定寫入鍵，不論回傳的狀態 |
| `fw::Optional<T>&`（輸出） | 未賦值時不寫入，也不送出 |
| `fw::InOut<T>&` | 照常呼叫，`has_value()` 為 `false` |

`fw::InOut<T>` 對應 BT.CPP 的雙向埠，讀取並改寫同一個鍵。在 `INPUTS` 中以 `inout` 宣告，提供 `has_value()`、`*`、`->`、`emplace()` 與 `reset()`；返回時有值就寫回鍵，被 `reset()` 過則清除鍵。只有 BT algorithm 可以使用它。

葉節點拋出例外時判定為 FAILURE，不寫入任何鍵，block 轉為 degraded。

能直接寫成常值的型別有 `fw/bool`、整數與浮點數、`fw/string`、`FW_PARAMS` 結構（寫成 YAML 的 map），以及以 `FW_ENUM` 宣告的列舉（寫名稱）：

```cpp
namespace learn { enum class Mode { AUTO, MANUAL }; }
FW_ENUM(learn::Mode, "learn/Mode", AUTO, MANUAL)
```

`FW_ENUM` 同時註冊型別 ID，必須寫在全域範圍，只接受 `enum class`。列舉常與 `Switch2`–`Switch6` 搭配，依鍵的值選擇分支。

### 14.4 樹檔

樹檔放在 `graphs/` 之下，檔名以 `.tree.yaml` 結尾，慣例放在 `graphs/trees/`。

| 鍵 | 意義 |
|---|---|
| `version` | 固定為 `1` |
| `inputs.<名稱>` | 對外的輸入。`type`、`mode`（預設 `latest`）、`queue`（`trigger` 與 `wake` 必填）、`init`（限 `latest`） |
| `outputs.<名稱>` | 對外的輸出。`type`。節點寫入這個鍵時送出 |
| `resources.<名稱>` | 資源埠。`type`。圖上依第 9 章的方式接線 |
| `blackboard.<名稱>` | 內部鍵。`type`、`init` |
| `tick` | `{ period: 100ms }`，定時 tick |
| `sync` | 有 `sync` 輸入時必填：`{ slop: 20ms }` 或 `{ exact: true }` |
| `root` | 根節點 |

輸入的 `mode` 決定資料到達時是否 tick：

| mode | 資料到達時 |
|---|---|
| `latest` | 只更新鍵 |
| `trigger` | 更新鍵並 tick 一次；每筆一次，不合併 |
| `sync` | 配對成功時更新整組的鍵並 tick 一次 |
| `wake` | 同 `trigger`，但不計入環的規則與資料結束的判定。用於接收回饋，例如動作的結果 |

根樹至少要有一個 tick 的來源：`trigger`、`sync` 或 `wake` 輸入，或 `tick: period`。高頻的 `trigger` 會使樹以同樣的頻率 tick；`ekf_nav` 的樹每秒 tick 50 次，葉節點都很輕，這沒有問題。fw 沒有 BT.CPP 的 `tickWhileRunning` 輪詢：根節點停在 RUNNING 而沒有新的資料進來時，樹不會前進。判斷動作是否完成所需的資料應接成 `trigger` 或 `wake`；需要逾時則包上 `Timeout`。

節點寫成 `{ 種類: { ... } }`。Control 節點的子節點放在 `children:`，Decorator 的子節點放在 `child:`，葉節點的埠與內建節點的參數直接寫在同一層。每個節點可以用 `name:` 指定樹內唯一的名稱；未指定時依前序自動命名（`GoTo`、`GoTo_2`），統計與 tap 都使用這個名稱。

內建的節點如下，語意與 BT.CPP 4.11 相同：

| 類別 | 節點 |
|---|---|
| Control | `Sequence`、`SequenceWithMemory`、`ReactiveSequence`、`AsyncSequence`、`Fallback`、`ReactiveFallback`、`AsyncFallback`、`Parallel`（`success_count`、`failure_count`）、`ParallelAll`（`max_failures`）、`IfThenElse`、`WhileDoElse`、`Switch2`–`Switch6`（`variable`、`case_1`…） |
| Decorator | `Inverter`、`ForceSuccess`、`ForceFailure`、`Repeat`（`num_cycles`）、`RetryUntilSuccessful`（`num_attempts`）、`KeepRunningUntilFailure`、`Timeout`（`duration`）、`Delay`（`delay`）、`RunOnce`（`then_skip`）、`SkipUnlessUpdated`、`WaitValueUpdate`（`entry`）、`SubTree` |
| 葉節點 | `AlwaysSuccess`、`AlwaysFailure`、`Sleep`（`duration`）、`SetBlackboard`（`value`、`output_key`） |

內建節點的參數只接受常值。時間類的節點使用 ROS 時鐘，到期時框架自行補上一次 tick，所以 `Delay` 之後的節點不必等到下一筆資料。`Script`、`Precondition` 等腳本類節點，以及節點上的前置與後置條件（`_skipIf` 等）不受支援；條件應以 Condition 搭配 `IfThenElse` 或 `Sequence` 表達。

`SubTree` 引用另一個樹檔，該樹檔的 `inputs` 與 `outputs` 即子樹的介面。`tree` 與 `name` 以外的鍵是子樹的埠：`"{key}"` 表示與父樹的鍵共用同一格，輸入也可以填常值。子樹的內部鍵每個實例各有一份。作為子樹使用時，樹檔中的 `mode`、`queue`、`tick`、`sync` 不起作用，tick 來自父樹。

### 14.5 behavior block 的行為

- **埠**：來自樹檔的 `inputs`、`outputs` 與 `resources`。另有一個內建的輸出 `status`（型別 `fw/BtStatus`，含 `result`、`tick_seq`、`root_ticks`），根節點每完成一輪（SUCCESS 或 FAILURE）送出一筆，RUNNING 時不送。
- **輸出的時機**：葉節點返回時立即送出它寫入的輸出，不等整個 tick 結束。時間戳記是觸發該次 tick 的資料的時間；由計時器引發的 tick 取當下的時鐘。
- **佇列**：寫在樹檔中。圖上的 behavior block 不可再寫 `queue:`。
- **一次一個 tick**：所有來源的 tick 排入同一個佇列依序執行。
- **啟動與停止**：activate 時整棵樹回到 IDLE，blackboard 清空後套用 `init`。deactivate 時先中止整棵樹（RUNNING 的節點收到 `ON_HALTED`，其輸出照常送出），再清空 blackboard。
- **資料結束**：所有 `trigger` 與 `sync` 輸入都結束、且沒有 `tick: period` 時，樹先執行完佇列中的 tick，取消尚未到期的計時器，中止整棵樹，然後結束。
- **資源**：每個 tick 取一次鎖。`writer_pref` 的資源會在整個 tick 期間擋住其他寫入者，建議搭配 `versioned`。

新的葉節點可以用 `fw scaffold <名稱> --kind bt_action|bt_stateful|bt_condition` 產生骨架。

### 14.6 與 BehaviorTree.CPP、Groot 互通

```bash
fw bt export graphs/trees/mission.tree.yaml -o mission.xml    # 樹檔與其子樹 → 一份 XML
fw bt import nav.xml graphs/trees                             # 每個 <BehaviorTree> → 一個樹檔
```

匯出的是 `BTCPP_format="4"` 的 XML，並附上 `TreeNodesModel`，Groot 依此顯示各節點的埠。樹的 ID 是樹檔在 `graphs/trees/` 之下的路徑，其中的 `/` 寫成 `__`。fw 特有的段落（`inputs`、`outputs`、`resources`、`blackboard`、`tick`、`sync`）以 `<!-- fw: ... -->` 註解的形式放在各個 `<BehaviorTree>` 中，重新匯入時原樣還原。

匯入時有幾點需要留意：

- BT.CPP 的樹沒有對外介面，匯入的根樹沒有 `inputs:`，`fw check` 會回報「沒有 tick 的來源」。匯入的報告列出有節點讀取而沒有節點寫入的鍵，可作為補上 `inputs:` 的依據。
- 專案中找不到的葉節點照原樣寫入樹檔，報告中附有產生其骨架的 `fw scaffold` 指令。
- 目標檔案已存在時一個都不寫入，加上 `--force` 才覆寫。
- `Script` 留為佔位節點。遇到其他不支援的內容（腳本類節點、前置與後置條件、`@key`、內建節點的參數接到鍵、`BTCPP_format="3"`）時整份都不寫入，並一次列出所有問題與行號。第 3 版的 XML 請先以 Groot2 轉為第 4 版。

Groot2 存檔時是否保留 `<!-- fw: ... -->` 註解尚未驗證。若未保留，經 Groot2 編輯後再匯入的樹檔需要重新補上那些段落。

---

## 15. 錄製、回放與重播

### 15.1 tap

框內的連線不是 ROS topic，外部工具看不到其中的資料。**tap** 把圖內的資料引出來：發布成 ROS topic、錄進 mcap 檔，或串流到 fw viewer。tap 只在開啟時才進行序列化，平時沒有成本。

tap 寫在圖檔最外層的 `taps:`。以下是 `nav_live.graph.yaml` 的設定：

```yaml
taps:
  - { output: imu.imu, record: true }
  - { output: wheel.odom, record: true }
  - { output: gps.fix, record: true }
  - { output: lidar.cloud, record: true }
  - { output: ekf.status, record: true, publish: true }
  - { resource: grid, period: 5s, record: true }
  - { trace: mission, record: true, checkpoint: 2s }
  - { key: mission/cmd, record: true }
```

| 鍵 | 意義 |
|---|---|
| `output: 實例.埠` | 觀察一個輸出 |
| `resource: 名稱`、`period: 5s` | 定期觀察一個資源；`period` 必填 |
| `trace: <behavior block>` | 行為樹每個 tick 的狀態變化。`checkpoint` 是完整狀態的間隔（預設 3 s），間隔越短回放時跳轉越快，檔案也越大 |
| `key: <block>/<鍵>` | 行為樹的一個鍵，每次寫入一筆。子樹內的鍵寫作 `mission/patrol/goal` |
| `publish: true` | 發布到 `/fw/tap/<框>/<block>/<埠>` |
| `record: true` | 錄進所屬框的錄製檔；該框需設定 `tap_record: true` |

能夠 tap 的型別必須有 `.msg` 形式，或宣告了 `VIEW`（第 8.4 節）。`fw/int32`、`fw/float64` 之類的基本型別與一般的行程內型別不能 tap；要觀察這樣的值，可以在編輯器中查看統計，或讓 block 另外輸出一個訊息型別。上例的 `grid` 是行程內型別，錄下的是 `VIEW` 轉換出的 `GridSummary`。

發布的 tap 可以直接用 ROS 工具觀察：

```bash
ros2 topic echo --once /fw/tap/est/ekf/status
```

`/fw/tap/<框>/...` 是 tap，內容為原本的型別；`/fw/<框>/...` 是跨框連線本身，內容為框架的信封。兩者不可混淆。

### 15.2 錄製檔

每一次 `fw launch` 是一個 **session**。設定了 `tap_record: true` 的框各寫一個檔案：

```text
out/runs/<時間>_<圖名>/<框>-<run>.mcap
```

錄製檔是自我描述的：每個檔案都附帶錄製當時的圖檔、樹檔、相關的 manifest 與執行資訊（git commit 等），只憑 mcap 檔就能在另一台電腦上完整解讀與回放。內容是標準的 mcap（`ros2msg` schema、CDR 編碼）。

檔案在錄製期間名為 `.mcap.partial`，正常結束時才改名為 `.mcap`。錄製器至少每秒把資料寫入磁碟一次，所以行程即使被強制終止，損失的也只是最後一秒左右；留下的 `.partial` 檔以 `fw rec recover` 修復。

session 以 `fw rec` 管理，可用完整名稱或唯一的前綴指定：

```bash
fw rec list                               # 所有 session：時間、圖、框、長度、大小、狀態
fw rec list --since 2d --graph nav_live
fw rec show 20261114-0843                 # 其中的檔案與 channel；圖檔、樹檔是否與現在的專案不同
fw rec note 20261114-0843 "tuned r_gps"   # 附加到該 session 的 notes.md
fw rec recover 20261114-0843              # 把中斷的 .mcap.partial 修復為 .mcap
fw rec rm 20261114-0843 --yes             # 不加 --yes 時只列出將刪除的內容
fw rec prune --keep 20 --yes              # 或 --older-than 7d
```

session 的狀態為 `done`、`recording`（仍在寫入）或 `interrupted`（行程未正常結束）。執行 `nav_live.graph.yaml` 約 50 秒之後，`fw rec show` 的輸出如下（節錄）：

```text
session  20261114-005113_nav_live
graph    nav_live
state    done
size     11.4 MB

recordings:
  est-675c571a.mcap  box est  run 675c571a1be6967d  174.6 KB  49.8s  done
      /fw/tap/est/ekf/status                           2489
      /fw/tap/est/grid                                 9
  mission-2e7d909a.mcap  box mission  run 2e7d909a55f30898  179.3 KB  49.8s  done
      /fw/tap/mission/mission/_checkpoint              25
      /fw/tap/mission/mission/_key/cmd                 2490
      /fw/tap/mission/mission/_trace                   2490
      /fw/tap/mission/mission/_tree_info               1
  sense-ae97286b.mcap  box sense  run ae97286bd7d0efd4  11.1 MB  49.8s  done
      /fw/tap/sense/gps/fix                            233
      /fw/tap/sense/imu/imu                            8200
      /fw/tap/sense/lidar/cloud                        487
      /fw/tap/sense/wheel/odom                         2364
```

沒有圖形介面時，`fw bt trace` 可以從錄製檔重建行為樹在某一時刻的狀態。下面是啟動 10 秒後的任務樹：機器人正在前往第一個路徑點，充電的子樹尚未執行過。

```text
$ fw bt trace out/runs/<session>/mission-*.mcap --block mission --at 10
mission/mission  tick 501  stamp 1794617483.798280840 (+9.998812713 s)  activate 1 of 1  root RUNNING since tick 1
tree trees/mission.tree.yaml
NODE                          KIND                  STATUS   RESULT   LAST TICK
Fallback                      Fallback              RUNNING  RUNNING  501        *
  ReactiveSequence            ReactiveSequence      RUNNING  RUNNING  501        *
    battery_ok                battery_ok            IDLE     SUCCESS  501        *
    patrol                    SubTree               RUNNING  RUNNING  501        *
      Sequence                Sequence              RUNNING  RUNNING  501        *
        next_goal             next_goal             SUCCESS  SUCCESS  1
        RetryUntilSuccessful  RetryUntilSuccessful  RUNNING  RUNNING  501        *
          Timeout             Timeout               RUNNING  RUNNING  501        *
            GoTo              GoTo                  RUNNING  RUNNING  501        *
  dock                        SubTree               IDLE     -        -
    Sequence                  Sequence              IDLE     -        -
      Sleep                   Sleep                 IDLE     -        -
      Charge                  Charge                IDLE     -        -
```

### 15.3 fw viewer

fw viewer 是另一個 VS Code 擴充功能，用於回放錄製檔與檢視執行中的圖。它只讀取資料，不會修改圖檔；只回放時不需要 Docker、ROS 或 fw editor。

**回放。** 在檔案總管點選 `.mcap` 即以 viewer 開啟。檔案總管下方的「fw recordings」列出 `out/runs/` 中的 session，點選 session 會把它的所有檔案放進同一個回放。

| 操作 | 方式 |
|---|---|
| 移動時間 | 拖動時間軸；`◀ tick` / `tick ▶` 前後一個 tick；`⇤ root` / `root ⇥` 跳到上一次或下一次根節點完成；播放速度 0.25×–8×。鍵盤的 ←、→ 步進，空白鍵播放 |
| 行為樹 | 每個 behavior block 一條時間軸。標題列的 `Open tree` 在編輯器中開啟樹檔並綁定到這個回放（需要 fw editor） |
| 資料 | 在「Panels」列選擇 topic 加入面板：訊息樹、影像（`Image`、`CompressedImage`）、3D（`PointCloud2`）。在訊息樹的數值欄位按 `plot` 繪製曲線 |
| 版面 | 平時記在本機；按「Save layout」寫入 `graphs/<圖名>.viewer.json`，可以納入版本控制 |

時間軸上標示的缺資料區段表示 trace 曾經中斷（tap 在執行中才開啟，或佇列丟過資料），到下一個 checkpoint 接續。

裝有 fw editor 時，樹分頁的實例下拉選單會多出「replay \<session\> · mission/mission」。選取後樹分頁變為唯讀，依游標所在的時刻為節點著色；資料視圖顯示各個鍵當時的值（需要錄製該鍵的 key tap）。錄製時的樹檔與專案現有的不同時，分頁會提示，並可開啟錄製檔內的版本。

**即時檢視。** 圖執行時，展開「fw recordings」的 **Live** 會列出執行中的圖，點選即開啟即時面板。它的操作與回放相同，資料則由各框經 `fw_agent` 串流而來：

- 開啟時即串流所有行為樹的 trace。其他項目在上方的清單中勾選，或在開啟某個 topic 的面板時自動開啟；不必事先寫進 `taps:`，也不會修改圖檔。資源則需要已經有帶 `period` 的 tap。
- 游標預設跟隨最新的資料。拖動、步進或播放後停止跟隨，按 `back to live` 返回。
- 面板只保留最近的一段資料（每個 channel 16 MB，合計 256 MB，可在設定中調整）。要長期保存請使用 `tap_record`。
- 沒有人觀看的串流會自動關閉。

**Foxglove 與 Lichtblick。** 錄製檔是標準的 mcap，[Foxglove](https://foxglove.dev) 與 [Lichtblick](https://github.com/lichtblick-suite/lichtblick) 都能直接開啟，適合使用 viewer 沒有的面板（地圖、TF）。它們沒有行為樹的面板。fw 不開啟任何網路埠；要以這些工具即時觀察，需自行在容器內執行 `foxglove_bridge`，並把要看的 tap 設為 `publish: true`。

### 15.4 重播

以錄製檔取代感測器，就能在沒有硬體的情況下反覆執行同一段資料。mcap 檔由一種特別的 driver 讀取，只需宣告埠與型別：

**`drivers/sense_bag/sense_bag.cpp`**

```cpp
#include "fw/ros/mcap_driver.hpp"

// The same ports, types and STREAM as the four simulated sensors
FW_REGISTER_MCAP_DRIVER(sense_bag,
    OUTPUTS(("imu", sensor_msgs::msg::Imu, STREAM(800)),
            ("odom", nav_msgs::msg::Odometry, STREAM(200)),
            ("fix", sensor_msgs::msg::NavSatFix, STREAM(16)),
            ("cloud", sensor_msgs::msg::PointCloud2)));
```

圖上指定檔案，以及每個埠對應檔案中的哪個 channel：

```yaml
use_sim_time: true
boxes:
  est:
    blocks:
      bag: { driver: sense_bag, file: bags://drive.mcap,
             topics: { imu: /fw/tap/sense/imu/imu, odom: /fw/tap/sense/wheel/odom,
                       fix: /fw/tap/sense/gps/fix, cloud: /fw/tap/sense/lidar/cloud } }
edges:
  - config://play.yaml -> bag.params
  - bag.imu   -> ekf.imu
  - bag.odom  -> ekf.odom
  - bag.fix   -> ekf.gps
  - bag.cloud -> deskew.cloud
```

`nav_replay.graph.yaml` 與現場的圖相比，只是把 `sense` 框換成了這個 driver，其餘的 block 與連線都相同。這是接線與程式分離帶來的直接好處。

- tap 錄製檔中的 channel 名稱就是 tap 的 topic 名稱；`out://` 寫出的 mcap 以來源埠（如 `ekf.pose`）為 channel 名稱；一般的 ROS bag 則是 topic 名稱。
- 使用 mcap driver 的圖必須設定 `use_sim_time: true`，且一張圖只能有一個 mcap driver。時鐘跟隨檔案中的時間前進，重播出的資料保有原本的時間戳記。
- `file:` 可以是清單，多個檔案依時間合併播放。
- 播放的行為由 driver 的參數控制：`rate`（播放速度，預設 1.0）與 `lossless`（預設 `false`）。

要重播 `ekf_nav`，先執行現場的圖錄下一段感測器資料，再把 `sense` 框的錄製檔複製到 `bags/`：

```bash
fw launch graphs/nav_live.graph.yaml          # 執行一段時間後 Ctrl-C
cp out/runs/<session>/sense-*.mcap bags/drive.mcap
fw launch graphs/nav_replay.graph.yaml
```

### 15.5 離線評估與 job 模式

一般的重播依錄製時的速度（乘上 `rate`）送出資料，處理不及時資料照常被佇列策略丟棄，和現場的行為一致。評估演算法時則希望每一筆資料都被處理，且結果不受機器快慢的影響。這時把 `lossless` 設為 `true`：

**`config/play_eval.yaml`**

```yaml
rate: 1.0
lossless: true
```

`lossless` 模式下，driver 每送出一筆就等到框內把它處理完才送下一筆，不會遺失資料。這項保證只及於 driver 所在的框：跨框的連線經由 ROS topic，沒有背壓。因此評估用的圖應把 mcap driver 與處理資料的 block 放在同一個框，`nav_eval.graph.yaml` 即把 `bag` 放在 `est` 框內。`lossless` 的 driver 若有輸出接到其他框，啟動時會提出警告；接收框在該輸入結束時回報遺失的筆數。

評估通常希望程式在資料播完後自行結束，這由圖檔的 `mode: job` 達成：

```yaml
version: 1
mode: job
ros_distro: humble
use_sim_time: true
```

資料的結束是逐步傳遞的。mcap driver 讀完檔案後呼叫 `eos()`；每個 block 在它所有的 `trigger` 與 `sync` 上游都結束、並處理完佇列中剩餘的資料之後，呼叫自己的 `ON_EOS`，再把結束訊號傳給下游。`latest` 連線不參與這項判定。使用資源時，寫入者的 `ON_EOS` 先於讀取者，所以讀取者在 `ON_EOS` 中看到的是最終的內容。所有 block 都結束後，`job` 模式的框依序 deactivate、cleanup 並結束行程。

`nav_eval.graph.yaml` 中沒有 `reset` 這個 ROS service 的入口。這是刻意的：ROS 輸入與 service 入口永遠不會結束，接到它們的 block 也就等不到結束。`mode: job` 的圖含有永不結束的觸發來源時，`fw check` 會提出警告。

```bash
fw launch graphs/nav_eval.graph.yaml
```

`lossless` 的播放不等待時鐘，框處理得多快就播得多快；上一節錄下的 50 秒資料約 2 秒即處理完畢。EKF 的 `ON_EOS` 在結束時印出一行統計，各框隨後回報結束，`fw launch` 以結束碼 0 返回：

```text
[fw_container_est-1] ekf: end of data, 2597 update(s), 233 gps, 486 correction(s), at 2.577889782 -9.511066259 6.557989892
[fw_container_mission-3] [INFO] [mission]: box 'mission': every block has ended (EOS)
[fw_container_est-1] [INFO] [est]: box 'est': every block has ended (EOS)
[fw_container_io-2] [INFO] [io]: box 'io': every block has ended (EOS)
```

對照前面 `fw rec show` 的筆數：2364 筆輪速加 233 筆 GPS 正好是 2597 次更新，一筆都沒有遺失。同一份錄製檔連續評估兩次，這一行完全相同，連位置的小數第九位都一樣；因此可以用它確認修改演算法前後的差異確實來自演算法本身。

同一次執行中，其他框則可能印出這樣的警告：

```text
[fw_container_mission-3] [WARN] [mission]: input /fw/est/ekf/pose ended; box 'mission' lost 258 of its message(s) (received 2231): 258 lost on the way (sequence gaps, or not arrived within eos_timeout)
```

這正是前述限制的實例：`est` 框以遠高於即時的速度送出位姿，跨框的連線沒有背壓，`mission` 框來不及接收的部分就遺失了。評估的對象在 `est` 框內，所以結果不受影響；若任務邏輯也是評估的對象，就應把它放進同一個框。

`fw launch` 回傳所有框之中最嚴重的結束碼，可以直接用於自動化的流程：

| 結束碼 | 意義 |
|---|---|
| 0 | 正常結束 |
| 1 | 載入或啟動錯誤 |
| 2 | 命令列參數錯誤 |
| 3 | `stop_timeout` 之內無法停止 |
| 4 | job 模式下有 block 進入 error |
| 5 | 框崩潰且不再重啟 |

---

## 16. 內建 block

框架提供一組不需撰寫程式的 block。它們的埠是泛型的，型別由接線決定；資料不被複製，時間戳記原樣保留。

| 名稱 | 輸入 | 輸出 | 行為 |
|---|---|---|---|
| `fw/Gate` | `in`（trigger）、`when`（bool，latest） | `out` | `when` 為真時轉送 |
| `fw/Switch` | `in`（trigger）、`when`（bool，latest） | `on_true`、`on_false` | 依 `when` 擇一送出 |
| `fw/Select` | `when`（bool，trigger）、`a`、`b`（latest） | `out` | `when` 到達時送出被選中的值 |
| `fw/Merge` | `a`、`b`（trigger） | `out` | 依到達順序合併兩路；更多路時串接 |
| `fw/Add`、`Sub`、`Mul`、`Div` | `a`（trigger）、`b`（latest） | `out` | 四則運算 |
| `fw/Eq`、`Ne`、`Lt`、`Le`、`Gt`、`Ge` | `a`（trigger）、`b`（latest） | `out`（bool） | 比較 |
| `fw/And`、`Or` | `a`（trigger）、`b`（latest） | `out`（bool） | 邏輯運算 |
| `fw/Not` | `a`（trigger） | `out`（bool） | 邏輯反相 |
| `fw/Compare` | `a`（trigger）、`k`（參數埠，欄位 `value`） | `out`（bool） | 與參數比較；圖上以 `op` 指定 `lt`、`le`、`gt`、`ge`、`eq`、`ne` |

```yaml
blocks:
  gate: { algorithm: fw/Gate, init: { when: false } }
  over: { algorithm: fw/Compare, op: gt }
edges:
  - src.n -> gate.in
  - even.b -> gate.when
  - num.d -> over.a
  - config://threshold.yaml -> over.k
```

數值運算只接受 `fw/int32`、`fw/int64`、`fw/float32`、`fw/float64`，兩個輸入的型別必須相同，不做隱含的轉換。整數除以零時不輸出，並回報 degraded。`init:` 為內建 block 的 `when` 埠提供初值。

`when` 是 `latest` 埠，讀到的是當下最新的值。若 `in` 與 `when` 源自同一筆資料，而 `when` 多經過了一個 block，`in` 被處理時讀到的通常是上一筆的結果。需要嚴格對齊時應使用 `sync`。

---

## 17. 開發工具

### 17.1 fw scaffold

`fw scaffold` 依指定的埠產生 block 的骨架：

```bash
fw scaffold scale --kind algorithm --input x=fw/int32 --output y=fw/int32
fw scaffold smooth --kind algorithm --input pose=fw/Pose:trigger --input gain=fw/float64:latest \
    --resource map=nav/Grid:read --output out=fw/Pose
fw scaffold beat --kind algorithm --period 100ms --output n=fw/int32
fw scaffold fusion --kind algorithm --class --input a=fw/int32 --input b=fw/float64 --output y=fw/float64
fw scaffold dock_free --kind bt_condition --input level=fw/float64
```

埠寫作 `<埠>=<型別 ID>[:<角色>]`。`--input` 的角色是 `trigger`、`latest` 或 `sync`，`--resource` 的角色是 `read` 或 `write`。`--kind` 可以是 `algorithm`、`driver`、`bt_action`、`bt_stateful` 或 `bt_condition`。有多個觸發來源時必須加上 `--class`，每個來源各得到一個處理函式。

骨架中無法判定之處會寫成以 `TODO_` 開頭的名稱，不修改就無法編譯；這是刻意的設計。型別與角色都交代清楚時，產生的檔案可以直接建置，只剩下處理函式內的 `// TODO:` 註解。檔案開頭的註解列出 `CMakeLists.txt` 與 `package.xml` 需要補上的相依套件。

可用的型別以 `fw types` 列出。它只包含已經建置、且至少被一個 block 的埠或資源用到的自訂型別；剛寫好而尚未被使用的型別，第一次使用時直接寫出型別 ID 即可。

### 17.2 fw editor

本節是編輯器操作的對照表；完整的操作流程與畫面見第 3 章。

在容器內開啟 `*.graph.yaml` 時，預設以畫布顯示，右上角的按鈕可切換回文字。專案尚未建置時，畫布會提示先執行 `colcon build`。

| 目的 | 操作 |
|---|---|
| 加入 block | 從左側面板拖到畫布上。拖進框內即屬於該框；拖到框外時詢問新框的名稱 |
| 連線 | 從埠拖到埠。型別不符時當場拒絕 |
| 刪除、改名 | 選取後按 Delete；雙擊名稱改名，相關的連線一併更新 |
| 接上 URI | 在埠上按右鍵，選 `Connect a URI...` |
| 替換 block | 在 block 上按右鍵，選 `Replace block...` |
| 建立新 block | 面板的 `New block…`，依序回答種類、名稱、各埠的名稱與型別；完成後執行 `fw scaffold` 並開啟產生的檔案，可選擇立即建置 |
| 加入行為樹 | 面板的「tree」一組列出 `graphs/` 下的樹檔，拖入框內。雙擊 tree block 開啟樹分頁 |
| 檢視問題 | Problems 面板，或畫布右上角的問題清單 |
| 啟動與停止 | 工具列的 Run 與 Stop，輸出顯示於下方的終端 |
| 統計與 tap | 點選 block，在右下的詳情面板查看各埠的統計並開關 tap。連線變色表示丟過資料 |
| 參數與崩潰紀錄 | 工具列的參數面板與崩潰清單 |
| 匯出 launch 檔 | 命令面板的 `fw: Export the launch file` |

畫布與文字是同一份檔案的兩種檢視，版面另存於 `<圖>.layout.json`，建議納入版本控制。執行中修改圖不會生效，畫布會提示目前執行的不是這份內容，需要重新 Run。已存在的 block 不能在畫布上增減埠，因為那是修改 C++ 原始碼。

`*.tree.yaml` 以樹分頁開啟，有兩種視圖並共用選取與復原：**控制視圖**顯示節點的階層，可從面板拖入節點、拖動以調整順序；**資料視圖**顯示鍵與埠之間的接線。樹的介面可以完全在此編輯：

- 工具列的「+ input」「+ output」新增對外的輸入與輸出，依序詢問名稱、型別與 `mode`。
- 在資料視圖選取一個鍵，於詳情面板修改它的型別、`mode`、佇列、初值，或變更它的角色（樹內的鍵、blackboard、輸入、輸出）。
- 未選取任何東西時，詳情面板顯示 `tick` 與 `sync` 的設定。
- 樹分頁面板的 `New block…` 建立新的 BT algorithm。
- XML 的匯入與匯出分別在命令面板的 `fw: Import BehaviorTree.CPP XML...` 與樹分頁「…」選單的 `fw: Export as BehaviorTree.CPP XML`。

圖執行時，畫布與樹分頁都依狀態著色，tree block 的標題顯示根節點已經 RUNNING 的時間。

兩個擴充功能在新專案的 Dev Container 中已經安裝。在容器之外使用時（例如只在本機回放錄製檔），以 `code --install-extension` 安裝；安裝、更新、確認與移除的指令見 2.1 節「安裝擴充功能」。

---

## 18. 除錯

### 18.1 從哪裡著手

| 現象 | 先檢查 |
|---|---|
| 圖無法啟動 | `fw check <圖>` 的輸出，或 `fw launch` 開頭的錯誤 |
| 找不到 block | 是否已重新建置並 `source install/setup.bash`；以 `fw manifest` 列出所有已知的 block |
| block 沒有被呼叫 | 它用到的 `latest` 埠是否從未收到資料（第 6.3 節）；`sync` 的各路時間戳記是否對得上 |
| 資料變少 | 佇列深度，預設只有 1（第 6.4 節）；詳情面板中的丟棄筆數 |
| 內部的值不正確 | 開啟 tap 後以 `ros2 topic echo /fw/tap/...` 觀察；或在 block 中 `printf`，記得 `fflush(stdout)` |
| 健康狀態異常 | `ros2 topic echo /diagnostics` |
| 修改參數沒有效果 | 該參數是否只在 `ON_CONFIGURE` 使用；`fw params diff` 是否有暫存的修改 |
| `ON_EOS` 沒有被呼叫 | 上游是否真的會結束。Ctrl-C 不是資料結束 |
| job 不結束 | 是否有 driver 未呼叫 `ctx.eos()`，或圖上接有 ROS 輸入 |
| Ctrl-C 後很久才停止 | driver 是否卡在沒有逾時的讀取上 |
| 行程消失 | 結束碼、崩潰紀錄、gdb（見下） |
| 樹沒有輸出 | 葉節點必要的輸入是否一直沒有值；統計中的 `missing_input` |
| 樹的根節點停在 RUNNING | 是否有新的資料引發 tick（第 14.4 節） |
| 編輯器本身異常 | Output 面板的 `fw` 頻道；`Developer: Toggle Developer Tools` 的 Console |

### 18.2 紀錄檔

| 內容 | 位置 |
|---|---|
| 從畫布 Run 的輸出 | `<專案>/.fw/launch/<圖>-<hash>.log` |
| 執行時產生的 launch 檔 | `<專案>/.fw/launch/<圖在專案內的資料夾>/<圖>.launch.py`，例如 `.fw/launch/graphs/nav_live.launch.py`（`fw launch --no-run` 與「Export the launch file」產生的則在圖檔旁） |
| ROS launch 的紀錄 | `~/.ros/log/` |
| `fw_agent` 的紀錄 | `/tmp/fw-$(id -u)/agent.log`（設有 `XDG_RUNTIME_DIR` 時在 `$XDG_RUNTIME_DIR/fw/`） |
| 崩潰紀錄（最近 50 筆） | 同一資料夾的 `crashes.jsonl` |
| colcon 的建置紀錄 | `<專案>/log/latest_build/<專案>/stdout_stderr.log` |

容器重建後 `/tmp` 與 `~/.ros` 都會清空，專案內的 `.fw/` 則保留。

### 18.3 使用 gdb

1. 確認開發容器有 ptrace 的權限：`.devcontainer/devcontainer.json` 的 `runArgs` 中要有 `"--cap-add=SYS_PTRACE"`，修改後執行 `Dev Containers: Rebuild Container`。缺少時 gdb 回報 `ptrace: Inappropriate ioctl for device`。
2. 以帶有除錯符號的方式建置，並安裝 gdb：

   ```bash
   sudo apt-get update && sudo apt-get install -y gdb
   colcon build --cmake-args -DCMAKE_BUILD_TYPE=RelWithDebInfo && source install/setup.bash
   ```

3. 每個框有兩個行程：外層負責監督與重啟，實際執行 block 的內層帶有 `--child` 參數。要附加的是內層：

   ```bash
   sudo gdb -q -p "$(pgrep -f -- '--child.*--box est' | head -1)" -ex 'handle SIGPIPE nostop' -ex continue
   ```

不要以 gdb 直接啟動 `fw_container`：外層會 fork 出內層，gdb 結束後內層仍留在背景。基底映像中的框架是 Release 建置，框架內部只看得到函式名稱，沒有行號。

### 18.4 回報問題

回報框架的問題時，請附上：重現的步驟與圖檔；`fw check <圖>` 的輸出；`fw launch` 的輸出（或 `.fw/launch/*.log`）與結束碼；發生崩潰時的 `crashes.jsonl` 與 gdb 的 `bt`；以及環境資訊（`docker image inspect fw-humble:0.1.0 --format '{{.Architecture}} {{.Created}}'`，主機為 macOS 或 Linux）。編輯器的問題另附 Output 面板 `fw` 頻道與 Developer Tools Console 的內容。

---

## 19. 參考

### 19.1 圖檔

不認得的鍵一律是錯誤。時間必須帶有單位（`ns`、`us`、`ms`、`s`、`m`、`h`），只寫數字是錯誤。

**最外層**

| 鍵 | 必填 | 意義 |
|---|---|---|
| `version` | 是 | 固定為 `1` |
| `ros_distro` | 是 | `humble` |
| `boxes` | 是 | 至少一個框 |
| `edges` | | 連線 |
| `taps` | | 第 15.1 節 |
| `mode` | | `service`（預設，常駐）或 `job`（資料結束即結束） |
| `use_sim_time` | | 使用模擬時間；使用 mcap driver 時必須開啟 |
| `cores` | | 目標機器的核心數，用於執行緒預算的檢查；未設定時取本機 |

**框（`boxes.<名稱>`）**。名稱限英數字與底線、以字母開頭，不可為 `tap`。

| 鍵 | 預設 | 意義 |
|---|---|---|
| `blocks` | | block 實例；名稱在整張圖中唯一 |
| `resources` | | 共享資源 |
| `workers` | 2 | 執行處理函式的執行緒數 |
| `stop_timeout` | 5s | 停止時等待的上限，超過時結束碼為 3 |
| `eos_timeout` | 5s | 跨框的資料結束後，等待最後一筆的上限 |
| `connect_timeout` | 30s | job 模式下等待其他框連上的上限 |
| `stats_window` | 1s | 統計視窗 |
| `detection_min_samples` | 20 | 等待時間偵測所需的最少樣本數 |
| `tap_record` | `false` | 是否寫錄製檔 |
| `tap_queue` | 256 | tap 佇列的深度 |
| `on_crash`、`restart_backoff`、`max_restarts`、`restart_window` | `report` | 第 13.5 節 |
| `priority` | | 第 13.5 節 |

**block 實例（`blocks.<名稱>`）**。種類鍵 `algorithm`、`driver`、`ros`、`tree` 四者擇一，須與註冊的方式相符。

| 鍵 | 適用 | 意義 |
|---|---|---|
| `threads` | algorithm | 覆寫 `THREADS` |
| `queue` | 輸入埠 | `{ 埠: 深度 }` 或 `{ 埠: { depth: n, policy: drop_oldest } }` |
| `max_wait` | 輸入埠 | `{ 埠: 50ms }` 或 `{ 埠: unbounded }` |
| `input_timeout` | `trigger`、`sync` 埠 | `{ 埠: 2s }`；超過此時間沒有資料時轉為 degraded，資料恢復後回到 ok |
| `on_error` | | 見下 |
| `restart_backoff`、`max_restarts`、`restart_window` | `on_error: restart` | 意義同框的設定；`restart_backoff` 必填 |
| `topics` | ROS 邊界、mcap driver | 第 12.3、15.4 節 |
| `service` | ROS service | 第 13.4 節 |
| `file` | mcap driver | `bags://x.mcap` 或清單 |
| `init`、`op` | 內建 block | 第 16 章 |

behavior block（`tree:`）不可寫 `queue` 與 `max_wait`，佇列寫在樹檔中。

`on_error` 指定 block 進入 **error** 狀態時的處置。處理函式拋出例外只算 degraded；下列情況才是 error：呼叫 `ctx.report(fw::Health::error, ...)`、driver 未呼叫 `ctx.eos()` 即返回或拋出例外、`ON_DEACTIVATE` 或 `ON_CLEANUP` 拋出例外。

| 值 | 行為 |
|---|---|
| `report` | 預設。只回報 |
| `stop_box` | 停止整個框；job 模式下以非零的結束碼結束 |
| `restart` | 重建該 block（driver 重新執行其函式）。佇列與 `latest` 的值保留，成員變數重新開始 |

ROS 邊界 block 與宣告了 `RESTART_PROCESS` 的 block 不可設定 `restart`。

`input_timeout` 用於監看應該持續到達的輸入。`ekf_nav` 的現場圖為 EKF 的 GPS 輸入設定了 2 秒；模擬的 GPS 每兩分鐘中斷 3 秒，中斷時與恢復後分別記錄：

```text
[WARN] [est]: block 'ekf' reports degraded (input): no data on 'gps' for more than 2000.0 ms
[INFO] [est]: block 'ekf' reports ok (input)
```

**資源（`boxes.<名稱>.resources.<名稱>`）**

| 鍵 | 意義 |
|---|---|
| `type` | 型別 ID；一般資源必填 |
| `policy` | `writer_pref`（預設）或 `versioned` |
| `max_retained_tiles` | 限 `versioned`（第 9.5 節） |
| `store` | `data://` 路徑（第 9.6 節） |
| `plugin` | `data://` 路徑；有此鍵即為 `fw::File`（第 9.8 節） |
| `create_if_missing`、`backup_on_open`、`keep` | 第 8.6、9.8 節 |
| `after_crash`、`copy_on_open`、`validate` | 限 `fw::File` |

**連線（`edges`）**

```yaml
edges:
  - a.out -> b.in                       # 一般連線
  - a.out -> [b.in, c.in]               # 一個輸出接多個輸入
  - config://x.yaml -> b.params         # 參數
  - config://x.yaml#/part -> b.params   # 檔案的一部分
  - vocab://w.txt -> b.words            # plugin 的輸出
  - map://s.bin:snapshot -> b.map       # 多輸出的 plugin
  - a.out -> out://x.mcap               # 寫入檔案
  - a.proposal -> config://x.yaml       # 參數提案
  - grid -> [a.grid, b.grid]            # 資源
  - grid.version -> c.v                 # 資源的版本事件
  - ask.add -> add.add                  # 呼叫：呼叫者 -> 提供者
  - config://w.yaml -> maps://s/:params # plugin 的參數
  - { from: a.out, to: b.in, qos: { reliability: reliable, depth: 10 } }   # 跨框的 QoS
  - { from: a.out, to: out://x.mcap, queue: 4096 }                         # 寫入的佇列
```

### 19.2 註冊巨集

```cpp
FW_REGISTER_ALGORITHM(fn, INPUTS(...), RESOURCES(...), OUTPUTS(...), PERIOD(t), OPTIONS(...));
FW_REGISTER_ALGORITHM_CLASS(Cls, INPUTS(...), RESOURCES(...), OUTPUTS(...), ON(...), ...);
FW_REGISTER_DRIVER(fn, PARAMS(T), OUTPUTS(...));
FW_REGISTER_MCAP_DRIVER(name, OUTPUTS(...));
FW_REGISTER_FS_PLUGIN(Cls, PREFIX("x"), OUTPUTS(...), ON_CONFIGURE(&Cls::fn), ...);
FW_REGISTER_ROS_INPUT(name, OUTPUTS(...));
FW_REGISTER_ROS_OUTPUT(name, INPUTS((..., trigger)));
FW_REGISTER_TF_OUTPUT(name, INPUTS((..., trigger)));
FW_REGISTER_ROS_SERVICE_IN(name, Srv, &on_error);
FW_REGISTER_ROS_SERVICE_OUT(name, Srv);
FW_REGISTER_BT_ACTION(fn, INPUTS(...), RESOURCES(...), OUTPUTS(...), OPTIONS(THREADS(n)));
FW_REGISTER_BT_ACTION_CLASS(Cls, ..., ON_TICK(&Cls::fn, USES(...), EMITS(...)));
FW_REGISTER_BT_ACTION_CLASS(Cls, ..., ON_START(...), ON_RUNNING(...), ON_HALTED(...));
FW_REGISTER_BT_CONDITION(fn, INPUTS(...), RESOURCES((..., read)));
FW_REGISTER_BT_CONDITION_CLASS(Cls, ..., ON_TICK(...));
FW_REGISTER_TYPE(T, "pkg/Name" [, RosMsg | VIEW(RosMsg, &fn)])
FW_REGISTER_FILE_VALIDATOR("name", &fn)
FW_PARAMS(T, GROUP("g", PERSIST(ask|never) [, APPLY(immediate)], FIELD(...)), FIELD(m, DEFAULT(v), RANGE(a, b), DESC("..."), KEY("k")))
FW_COW_TYPE(T, member, member, ...);
FW_ENUM(T, "pkg/Name", NAME, NAME, ...)
```

各巨集接受的子句：

| 子句 | `ALGORITHM` | `ALGORITHM_CLASS` | `DRIVER` | `FS_PLUGIN` |
|---|---|---|---|---|
| `INPUTS` | 所有策略 | 單一處理函式：所有策略；多個：僅 `latest` | | |
| `OUTPUTS` | ✓ | ✓ | 必填 | ✓ |
| `RESOURCES` | ✓ | ✓ | | |
| `OPTIONS` | ✓ | ✓ | | |
| `PERIOD` | ✓ | ✓（單一處理函式） | | |
| `PARAMS` | | | ✓ | ✓ |
| `ON`、`ON_EOS`、生命週期回呼 | | ✓ | | ✓（不接受 `USES`、`EMITS`） |
| `ON_SYNC`、`SYNC_TIMEOUT`、`ON_PERIOD` | | ✓ | | |
| `CALLS` | | ✓ | | |
| `SERVES` | | ✓ | | ✓ |
| `PREFIX`、`ONE_INSTANCE`、`ON_FILE_CHANGED` | | | | ✓ |

### 19.3 埠的宣告與參數形式

```cpp
("name", T, trigger [, QUEUE(n, drop_oldest|drop_newest)] [, MAX_WAIT(t|fw::unbounded)])
("name", T, latest  [, INIT(value)])
("name", T, sync    [, QUEUE(...)])
("name", T, inout)                               // BT algorithms
("name", T [, STREAM(n)])                        // output
("name", T [, GUARANTEED])                       // a plugin's output
("name", T, read [, NONBLOCKING])                // resource
("name", T, write)
("name", fw::File, read | read_write)
("name", Srv [, MAX_INFLIGHT(n)] [, TIMEOUT(t)]) // CALLS
("name", Srv)                                    // SERVES
```

| 埠 | 處理函式的參數 |
|---|---|
| `trigger`、`sync` | `const T&`、`Msg<T>`、`T` |
| `latest` | `const T&`、`Msg<T>`、`fw::Optional<const T&>`、`fw::Optional<Msg<T>>` |
| 輸出 | `T&`、`fw::Optional<T>&`、`Msg<T>&`、`fw::Optional<Msg<T>>&` |
| 資源，`read` | `fw::Read<T>` |
| 資源，`write` | `fw::Write<T>` |
| 資源，`read, NONBLOCKING` | `fw::Optional<fw::Read<T>>` |
| `fw::File` | `const fw::File&`（`read`）、`fw::File&`（`read_write`） |
| `inout` | `fw::InOut<T>&` |

### 19.4 指令

```text
fw new <name> [--path <dir>]                    建立專案
fw scaffold <name> --kind algorithm|driver|bt_action|bt_stateful|bt_condition
            [--input p=T[:trigger|latest|sync]] [--output p=T] [--inout p=T]
            [--resource p=T[:read|write]] [--period <n>ns|us|ms|s] [--class]
fw types [--json]                               埠可用的型別
fw manifest                                     列出所有 block（JSON）
fw check <graph>                                只檢查，不執行
fw launch <graph> [-o <file>] [--no-run]        產生 launch 檔並執行
fw params set 'config://<file>#/<key>' <value>
fw params diff | commit | discard [--group <g>] [config://<file>]
fw data backups data://<file>
fw data restore data://<file> --backup <n>
fw rec list [--graph <g>] [--since <t>] [--json]
fw rec show | note | recover | rm <session> ...
fw rec prune --keep <n> | --older-than <t>
fw bt import <file.xml> <dir under graphs/> [--force] [--json]
fw bt export <tree.yaml> [-o <file.xml>] [--json]
fw bt trace <file.mcap> [--block <b>] [--at <seconds>] [--json]
fw_container --graph <file> --box <name> [--autostart]      單獨執行一個框
```

### 19.5 錯誤訊息

**編譯時。** 編譯器的輸出很長，原因在以 `fw:` 開頭的那一行。

| 訊息（`fw:` 之後） | 原因與處置 |
|---|---|
| `this parameter is bound to an input port but is an output form` | 參數順序錯誤。順序為輸入、資源、輸出 |
| `parameter type differs from the type of the input port` | 參數的型別與埠不同 |
| `the handler's parameter count does not match its ports` | 參數個數不符；多個處理函式時檢查 `USES`、`EMITS` 是否漏列 |
| `this parameter is bound to an output port; it must be T&, ...` | 輸出參數缺少 `&` |
| `a block with two or more independent trigger sources ...` | 函式形式有兩個觸發來源；改用 class |
| `block has no trigger source ...` | 沒有 `trigger`、`sync` 或 `PERIOD` |
| `invalid trigger policy; ...` | 策略拼錯，或型別名稱中有逗號（先以 `using` 取別名） |
| `unknown clause` / `unknown port option` / `unknown handler option` / `unknown block option` | 名稱拼錯 |
| `a latest port in INPUTS is not used by any handler` | 加上 `USES`，或移除該埠 |
| `an output is not emitted by any handler` | 加上 `EMITS`，或移除該輸出 |
| `USES names a port that does not exist in this block` | `USES` 中的名稱拼錯 |
| `with two or more data handlers, INPUTS holds only latest ports` | 把 `trigger` 埠移到 `ON` |
| `INIT applies to latest ports` | `INIT` 用在非 `latest` 的埠上 |
| `FW_REENTRANT is only allowed on blocks with a single data handler` | 多個處理函式的 block 不可重入 |
| `type has no stable type ID` | 缺少 `FW_REGISTER_TYPE` |
| `a resource parameter is fw::Read<T> (read), fw::Write<T> (write) ...` | 資源參數的形式與宣告不符，或寫成了參考 |
| `NONBLOCKING applies to read resources` | 寫入者不可使用 `NONBLOCKING` |
| `a fw::File resource is read or read_write` / `read_write is for fw::File` | 存取方式與資源的種類不符 |
| `a resource type is default constructible` | 資源型別缺少預設建構子 |
| `a FW_PARAMS field is a number, bool, std::string, ...` | 參數欄位的型別不受支援 |
| `a driver is a function void run(fw::DriverContext& ctx)` | driver 的簽名錯誤 |
| `PARAMS is the drivers' parameter port; ...` | algorithm 的參數應為 `latest` 輸入埠 |
| `FW_COW_TYPE members may only be ...` / `must list every member ...` | COW 型別的成員不合規定，或漏列、順序錯誤 |
| `a plugin's write port declares its QUEUE` | plugin 的寫入埠缺少 `QUEUE` |
| `the inputs of a BT algorithm are latest or inout` | BT algorithm 的輸入宣告了 `trigger` 或 `sync` |
| `ON, ON_SYNC, ... are not for tree leaves` | BT algorithm 使用了一般 block 的子句 |
| `a BT algorithm's function returns fw::bt::Status` | 回傳型別錯誤 |
| `ON_HALTED returns void` / `ON_HALTED is called whether its inputs have values or not` | `ON_HALTED` 的回傳型別或輸入形式錯誤 |
| `declares ON_START, ON_RUNNING and ON_HALTED, all three` | 三者缺一，或同時宣告了 `ON_TICK` |
| `a BT condition has no outputs` | 需要輸出時改註冊為 Action |
| `FW_ENUM takes an enum class` | 不接受一般的 `enum` |

沒有 `fw:` 字樣的幾種：

| 訊息 | 原因 |
|---|---|
| `explicit specialization of non-template '...::fw::TypeName'` | `FW_PARAMS` 或 `FW_REGISTER_TYPE` 寫在 namespace 之內 |
| `no match for 'operator='`，內容提到 `std::function` 與 `add_field` | `FIELD(x)` 的 `x` 不是該 struct 的成員 |
| `fw manifest: cannot load ...: undefined symbol: ...` | 有宣告而無定義，或 `fw_add_blocks(LIBRARIES ...)` 漏列函式庫 |
| `fw manifest: ...: duplicate block name: 'x'` | 兩個 block 使用了相同的註冊名稱 |

**`fw check` 與啟動時**

| 訊息 | 原因 |
|---|---|
| `block type 'x' is in no package's manifest (searched: ...)` | 名稱錯誤、尚未建置，或沒有 `source install/setup.bash` |
| `block 'a': 'x' is a driver; write 'driver: x'` | 種類鍵與註冊方式不符 |
| `block 'a' has no output 'm'` | 埠名錯誤 |
| `type fw/int32 does not match input type ...` | 連線兩端的型別不同 |
| `input 'c.in' has more than one upstream connection` | 一個輸入埠接了兩條連線 |
| `unknown key 'x' in block 'y' (did you mean 'z'?)` | 鍵名拼錯 |
| `no filesystem plugin for x://` | 前綴錯誤、plugin 未編入，或 URI 被加了引號 |
| `carries the in-process type ... which cannot cross boxes` | 行程內型別跨框 |
| `R1: cycle without a latest connection` | 環上全是 `trigger` 連線 |
| `R2: latest input ... is on a cycle` | 環上的 `latest` 埠沒有初值 |
| `parameter port 'x.params' is not connected, and T has fields without DEFAULT` | 接上 `config://`，或為欄位加上 `DEFAULT` |
| `config/x.yaml:2:1: unknown key ...` / `missing 'k'` / `is outside RANGE(a, b)` / `expected int32, got the string ...` | 參數檔與結構不符 |
| `resource port 'w.log' (...) is not connected to a resource of box '...'` | 資源埠沒有接線，或資源宣告在別的框 |
| `resource 'x' is policy: versioned, but its type ... is not a COW type` | 型別缺少 `FW_COW_TYPE` |
| `'a' and 'b' both use resource 'db' read_write; a file has one writer` | 一個檔案只能有一個寫入者 |
| `'x' is a BT algorithm; it goes in a tree file ...` | BT algorithm 被放在圖上 |
| `input 'p' is trigger, so it needs a queue` | 樹檔的 `trigger`、`wake` 輸入沒有寫 `queue` |
| `the tree has no tick source` | 樹的輸入都是 `latest` |
| `... is a const T& input with no INIT, and the tree neither connects it nor gives a value` | 葉節點必要的輸入沒有接線，也沒有常值 |
| `key 'k' is A (...), but ... is B; a key has one type` | 同一個鍵接了不同型別的埠 |
| `tap: ... carries the in-process type ... (no .msg form)` | 該型別不能 tap；宣告 `VIEW`，或改為輸出訊息型別 |

不妨礙啟動、但通常表示有誤的警告：

| 訊息 | 意義 |
|---|---|
| `input 'a.in' is not connected; its handler is never triggered by it` | 輸入埠沒有接線 |
| `ROS output 'r.x' is not connected; nothing is published` | ROS 輸出的埠沒有接線 |
| `resource 'x' (box 'y') is used by no block` | 資源沒有使用者 |
| `R5: trigger input 'b.a' is on a cycle with queue depth 1; feedback events may be dropped` | 環上的佇列太淺 |
| `input 'o.n' has queue depth 1 but its upstream declares STREAM(100)` | 下游佇列小於上游宣告的深度 |
| `'x' (...): ON_EOS is never called: ...` | 訊息列出的等待鏈接到永不結束的來源（第 7.6 節） |

---

## 20. 已知限制

- macOS 上的 Docker 在虛擬機內執行，host network 接觸不到實體的感測器，只適合開發與重播。連接硬體時請以 Remote-SSH 在機器人上開發。
- `fw new` 產生的 `.devcontainer` 寫明了建立當時的映像版本；框架升級後，既有專案要自行修改 `FROM`。
- 基底映像只存在於建置它的機器上，目前沒有 registry，換機器需要重建。
- `realtime` 優先權為軟即時，不保證硬即時。
- 對外的通訊目前只有 ROS 2；跨框的每筆資料都經過序列化，框架不提供跨框的背壓。
- 回放的內容限於行為樹與 tap 錄下的資料。圖層級的統計（丟棄筆數、延遲、健康狀態）與生命週期事件沒有錄進錄製檔。
- 即時串流在框端每個 channel 使用固定 16 MB 的佇列。viewer 跟不上時，一般的 channel 丟棄最舊的資料，行為樹則補送 checkpoint 並標示缺資料。
- 編輯器中沒有參數的表單；參數以 `fw params` 或直接編輯 YAML 的方式修改。
- 編輯器只編輯圖的結構；block、框與資源的選項以及 `taps:` 要在文字模式填寫（3.6 節）。建置的按鈕只在圖的畫布上，樹分頁沒有（3.2 節）。
- 行為樹經「匯出、以 Groot2 編輯、再匯入」的流程時，Groot2 是否保留 fw 的註解尚未驗證（第 14.6 節）。

下列功能有自動測試涵蓋，但本教學的範例沒有實際執行過，使用時請對照所列的標頭檔或測試：

| 項目 | 參考 |
|---|---|
| `FW_REGISTER_ROS_SERVICE_OUT` | `fw/tests/test_ros_services.cpp` |
| `tf_in`、`tf_buffer` | `fw/include/fw/ros/tf.hpp`、`fw/tests/test_ros_tf.cpp` |
| `fw::WriteFile<T>` | `fw/include/fw/write_file.hpp`、`fw/tests/test_plugin_writes.cpp` |
| `fw::WorkingSet` | `fw/include/fw/working_set.hpp` |
| plugin 的 `PARAMS`、`ONE_INSTANCE`；`PERIOD` 的 `catchup` | 對應的 `fw/tests/test_*.cpp` |
| 樹檔的 `resources:`、`sync:`、`tick: period`、`wake` 輸入 | `fw/tests/test_behavior.cpp` |
| fw editor 與 fw viewer 中第 3 章沒有操作到的部分：viewer 的影像面板、面板的拖動排序與 **Restore project layout**、樹分頁的 `New block…`（BT leaf）、`Create this block's source file`、`Export as BehaviorTree.CPP XML` | `fw/editor/test/manual/README.md` 的手動確認清單 |
| 以 `foxglove_bridge` 即時觀察 tap | 未在 fw 的容器內實際執行 |

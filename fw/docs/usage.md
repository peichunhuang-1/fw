# fw 使用手冊

fw 是建在 ROS 2 Humble 上的 C++17 機器人框架：把演算法寫成 block，用一張圖描述它們怎麼連，同一行程內零複製，跨行程才走 ROS。這份手冊帶你從零跑起來，並說明出問題時去哪裡查。

規則的完整定義在 [`robot-framework-plan.md`](../../robot-framework-plan.md)，其中附錄 A 是註冊 API，附錄 B 是圖的鍵，附錄 C 是全部載入檢查。兩邊不一致時以 plan 為準，也請回報。

標示 **未實測** 的步驟，是目前沒有人完整走過的部分，最可能出問題。

這份手冊講工具怎麼用。要學怎麼把一個真實系統拆成 block，並看完整的型別、參數、資源、跨框與重播寫法，請讀 [`orbslam3_tutorial.md`](orbslam3_tutorial.md)，裡面也有錯誤訊息對照表。

## 1. 名詞

| 名詞 | 意思 |
|---|---|
| block | 一個處理單元：`algorithm`（被資料或定時觸發）、`driver`（主動產生資料）、`ros`（ROS 邊界） |
| 埠 | block 的輸入與輸出，寫成 `block.port` |
| 框（box） | 一個行程。同框內傳指標；跨框走 ROS，型別必須有 `.msg` 形式 |
| 圖 | `graphs/*.graph.yaml`，列出框、block、連線 |
| URI | 檔案來源或終點，如 `config://gain.yaml` 對應專案的 `config/gain.yaml` |
| tap | 把內部輸出同步發佈成 ROS topic 或錄成 mcap，只在開啟時才序列化 |

## 2. 準備環境

需要 Docker、Node.js、VS Code 與 Dev Containers 擴充功能。macOS 沒有 ROS，所以 `fw launch` 一律在容器裡跑。

只需做一次（`fw-dev` 已存在就跳過第一行）：

```bash
docker build -t fw-dev:humble fw/docker
(cd fw/editor && npm ci) && (cd fw/viewer && npm ci)
fw/docker/build_base.sh
```

最後一行會建出映像 `fw-humble:0.1.0` 和兩個擴充功能：編輯器 `fw/editor/dist/fw-editor.vsix`、回放與即時檢視的 viewer `fw/viewer/dist/fw-viewer.vsix`（第 10 章）。新專案的 Dev Container 兩個都會裝。想確認環境正常，可再跑 `fw/docker/accept_base.sh`，最後印出 `ACCEPTED` 即通過。

### 安裝擴充功能

| 擴充功能 | ID | 用途 | 需要 |
|---|---|---|---|
| fw graph editor | `fw.fw-editor` | 畫布編輯圖與行為樹、Run / Stop、改參數（第 9 章） | 專案、`fw`；要 Run 得在容器裡 |
| fw recording viewer | `fw.fw-viewer` | 回放 `.mcap`、即時檢視（第 10 章） | 只回放時什麼都不用（不需 Docker、ROS 或 editor）；即時檢視要在跑圖的容器裡 |

| 情況 | 做法 |
|---|---|
| 新專案的 Dev Container | 不用做事：映像的 `/usr/local/share/fw/` 有兩個 `.vsix`，`fw new` 產生的 `devcontainer.json` 會把兩個都裝上 |
| 容器外（本機開專案、看錄製檔） | `code --install-extension fw/editor/dist/fw-editor.vsix`、`code --install-extension fw/viewer/dist/fw-viewer.vsix`；只看錄製檔就只裝後者 |
| 只重新打包、不重建映像 | `cd fw/editor && npm run package`、`cd fw/viewer && npm run package`，產出同樣在 `dist/` |
| 更新到新建的版本 | 版本號沒變時要加 `--force`：`code --install-extension <檔> --force`，再執行 `Developer: Reload Window`；容器內改走 `Dev Containers: Rebuild Container`（第 12 章） |
| 確認裝上了 | `code --list-extensions --show-versions \| grep '^fw\.'`，應有 `fw.fw-editor@0.1.0`、`fw.fw-viewer@0.1.0` |
| 移除 | `code --uninstall-extension fw.fw-editor`、`code --uninstall-extension fw.fw-viewer` |

裝了 viewer 之後，檔案總管點 `.mcap` 就以它開啟；兩個都裝時，樹分頁可以跟著回放的游標顯示節點狀態（第 10 章）。

**未實測：** `--force` 覆蓋同版本後 Reload 即生效（自動測試都從原始碼或解開的 `.vsix` 載入，沒有走 `code --install-extension`）。

## 3. 建立專案

**方法 A：VS Code（未實測對話框與 docker 分支）**

1. 在本機裝編輯器：`code --install-extension fw/editor/dist/fw-editor.vsix`（要在容器外看錄製檔，再裝 viewer；見第 2 章「安裝擴充功能」）
2. 命令面板執行 `fw: New project`，選資料夾、輸入名稱（小寫字母、數字、底線）。
3. 在新視窗按 **Reopen in Container**。

**方法 B：指令**

```bash
docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/work" -w /work fw-humble:0.1.0 fw new demo
code demo     # 然後 Reopen in Container
```

只想用終端機時，改用這行進容器（參數與 `devcontainer.json` 相同）：

```bash
docker run --rm -it --network=host --ipc=host --cap-add=SYS_NICE --cap-add=SYS_PTRACE --ulimit rtprio=99 \
  -u fw -v "$PWD/demo:/workspaces/demo" -w /workspaces/demo fw-humble:0.1.0 bash
```

專案長這樣，路徑都是固定的，不需要設定檔：

```text
demo/
├── package.xml, CMakeLists.txt    專案是一個 ament_cmake package
├── .devcontainer/                 開發容器；硬體裝置加在 runArgs
├── drivers/<name>/                資料夾名稱就是 driver 名稱
├── algorithms/                    子資料夾自由，名稱來自註冊巨集
├── types/, params/                自訂型別、參數結構
├── filesystem/plugins/            自訂 URI plugin（資料夾要自己建）
├── config/  bags/  data/          config://、bags://、data:// 對應的資料夾
├── graphs/*.graph.yaml            圖
├── graphs/trees/*.tree.yaml       行為樹的樹檔
└── .fw/                           待確認的參數、歷史、執行輸出（不進 git）
```

## 4. 跑第一張圖

以下都在容器的專案資料夾內執行。專案資料夾本身就是 colcon 工作區。

```bash
colcon build
source install/setup.bash
fw check graphs/example.graph.yaml
fw launch graphs/example.graph.yaml      # Ctrl-C 停止
```

會看到每 500 ms 一行 `example_print: 1 -> 2`。另一張 `example_job.graph.yaml` 是會自己結束的 job：數到 20 後印出 `done after 20 value(s)`，結束碼 0。

`colcon build` 偶爾說 `1 package had stderr output`，內容若只有 `GLOB mismatch!` 就不用管，那只是偵測到新增了檔案。

## 5. 寫自己的 block，加上參數

先產生骨架。骨架裡無法判斷的地方會寫成 `TODO_` 名稱，不改就編不過，這是故意的；把型別與角色都寫清楚時，產生的檔案可以直接建置，只剩 `// TODO:` 註解（處理函式的內容）。在編輯器裡用 `New block…` 回答問題，產生的就是同一個命令（第 9 節）。

```bash
fw scaffold scale --kind algorithm --input x=fw/int32 --output y=fw/int32
```

埠的寫法是 `<埠>=<型別>[:<角色>]`：`--input` 的角色是 `trigger`、`latest` 或 `sync`，`--resource` 是 `read` 或 `write`。沒寫角色時，唯一的輸入（或 `--class` 的輸入）是 trigger；函式形式有多個沒寫角色的輸入、或 resource 沒寫讀寫時，照樣寫成 `TODO_`。`--period 100ms`（整數加 `ns`、`us`、`ms`、`s`）是沒有輸入觸發的 algorithm 的 `PERIOD`、class 的 `ON_PERIOD`，或 driver 的迴圈週期：

```bash
fw scaffold smooth --kind algorithm --input pose=fw/Pose:trigger --input gain=fw/float64:latest \
    --resource map=fw/int32:read --output out=fw/Pose
fw scaffold beat --kind algorithm --period 100ms --output n=fw/int32
```

函式形式只能有一個觸發來源（一個 trigger、一組 sync，或 `--period`），不合時 scaffold 不寫檔並提示改用 `--class`。多個觸發來源要用 class，每個來源有自己的處理函式：每個 trigger 輸入一個 `on_<埠名>`，sync 一組 `on_synced`，`--period` 一個 `on_period`：

```bash
fw scaffold fusion --kind algorithm --class --input a=fw/int32 --input b=fw/float64 --output y=fw/float64
```

骨架裡每個處理函式都 `USES` 所有 latest 輸入與 resource，也都能送出所有輸出，型別是 `fw::Optional<T>&`，留空就不送。不送的輸出要同時從參數和 `EMITS` 拿掉。

型別直接寫型別 ID，可用的型別列在 `fw types`（`--json` 給編輯器用）。本專案註冊在標頭檔的自訂型別（`FW_REGISTER_TYPE`），scaffold 會寫上 `#include` 與 C++ 名稱；註冊在 `.cpp`、或屬於其他 package 的，仍寫 `TODO_`。**`fw types` 只列已建置、且有 block 的埠或 resource 用到的自訂型別**：剛寫好、還沒有任何 block 用到的型別不在清單內，第一次用時直接寫型別 ID（編輯器的型別選擇器選「Other…」手打），由 `fw check` 驗證。`fw/Imu` 會寫成 `fw::Imu` 並加上對應的 `fw/ros/msgs/*.hpp`，`sensor_msgs/msg/Imu` 則是 ROS 訊息本身，兩者是不同的埠型別。大小寫有差：`fw/int32` 是 `std::int32_t`，`fw/Int32` 是 `fw::Int32`。檔頭註解會列出 `CMakeLists.txt` 和 `package.xml` 要補的相依套件。

把檔案改成下面這樣，多一個 latest 輸入接參數：

**`algorithms/scale/scale.cpp`**

```cpp
#include <cstdint>

#include "fw/fw.hpp"

struct Gain {
    double k = 1;
};
FW_PARAMS(Gain, FIELD(k, RANGE(0, 100), DESC("multiplier")))

namespace {
void scale(const std::int32_t& x, const Gain& gain, std::int32_t& y) { y = static_cast<std::int32_t>(x * gain.k); }
}  // namespace

FW_REGISTER_ALGORITHM(scale,
    INPUTS(("x", std::int32_t, trigger, QUEUE(16, drop_oldest)), ("gain", Gain, latest)),
    OUTPUTS(("y", std::int32_t)));
```

- `trigger`：資料一到就呼叫處理函式。
- `latest`：不觸發，呼叫時取目前最新值。
- `sync`：多埠依時間戳記配對後才觸發（`ON_SYNC`）。

**`config/gain.yaml`**

```yaml
k: 3
```

**`graphs/my.graph.yaml`**

```yaml
version: 1
ros_distro: humble
boxes:
  main:
    blocks:
      pulse: { driver: example_pulse }
      scale: { algorithm: scale }
      print: { algorithm: ExamplePrint }
edges:
  - pulse.n -> scale.x
  - config://gain.yaml -> scale.gain
  - scale.y -> print.n
```

新增檔案不用改 CMake：

```bash
colcon build && source install/setup.bash
fw check graphs/my.graph.yaml
fw launch graphs/my.graph.yaml
```

輸出會變成 `example_print: 3 -> 6`（已乘過 3，再被 `ExamplePrint` 乘 2）。

## 6. 執行中改參數

圖在跑時開另一個終端（同樣先 `source install/setup.bash`）：

```bash
fw params set 'config://gain.yaml#/k' 5     # 立刻生效，檔案還沒變
fw params diff                              # /k: 3 -> 5
fw params commit                            # 寫回 config/gain.yaml，保留註解；不想要就改用 fw params discard
```

超出 `RANGE` 的值會被拒絕，例如 `/k: 500 is outside RANGE(0, 100)`。寫回前的舊檔在 `.fw/history/`，還沒確認的變更在 `.fw/pending/`，重開機也還在。

直接編輯並存檔 `config/gain.yaml` 也會熱重載。

## 7. 跨行程、ROS 型別、tap

框內連線不是 topic，`ros2 topic echo` 看不到。要看內部資料就開 tap，而 tap 和跨框都需要有 `.msg` 形式的型別。

`CMakeLists.txt` 要連 ROS，`package.xml` 的 `<buildtool_depend>` 下面加一行 `<depend>std_msgs</depend>`：

**`CMakeLists.txt`**

```cmake
cmake_minimum_required(VERSION 3.16)
project(demo LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(ament_cmake REQUIRED)
find_package(fw REQUIRED)
find_package(std_msgs REQUIRED)

fw_add_blocks(LIBRARIES fw::ros ${std_msgs_TARGETS})

ament_package()
```

**`algorithms/to_msg/to_msg.cpp`**

```cpp
#include <std_msgs/msg/int32.hpp>

#include "fw/fw.hpp"

namespace {
void to_msg(const std::int32_t& x, std_msgs::msg::Int32& out) { out.data = x; }
}  // namespace

FW_REGISTER_ALGORITHM(to_msg, INPUTS(("x", std::int32_t, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("out", std_msgs::msg::Int32)));
```

下面這個 block 收到 15 以上就故意崩潰，第 10 節會用到：

**`algorithms/crash_at/crash_at.cpp`**

```cpp
#include <std_msgs/msg/int32.hpp>

#include <cstdio>
#include <cstdlib>

#include "fw/fw.hpp"

namespace {
void crash_at(const std_msgs::msg::Int32& x) {
    std::printf("crash_at: %d\n", x.data);
    std::fflush(stdout);
    if (x.data >= 15) std::abort();
}
}  // namespace

FW_REGISTER_ALGORITHM(crash_at, INPUTS(("x", std_msgs::msg::Int32, trigger, QUEUE(16, drop_oldest))));
```

**`graphs/two.graph.yaml`**

```yaml
version: 1
ros_distro: humble
boxes:
  front:
    blocks:
      pulse: { driver: example_pulse }
      scale: { algorithm: scale }
      conv:  { algorithm: to_msg }
  back:
    workers: 1
    on_crash: restart
    restart_backoff: 1s
    max_restarts: 2
    restart_window: 60s
    blocks:
      crash: { algorithm: crash_at }
edges:
  - pulse.n -> scale.x
  - config://gain.yaml -> scale.gain
  - scale.y -> conv.x
  - conv.out -> crash.x
taps:
  - { output: conv.out, publish: true }
```

```bash
colcon build --cmake-args -DCMAKE_BUILD_TYPE=RelWithDebInfo && source install/setup.bash
fw launch graphs/two.graph.yaml
```

另一個終端：

```bash
ros2 topic echo --once /fw/tap/front/conv/out
ros2 topic echo --once /diagnostics            # 每個框與 block 的健康狀態
```

`/fw/<框>/<block>/<埠>` 是跨框連線本身，`/fw/tap/<框>/<block>/<埠>` 才是 tap。

要接現有的 ROS topic，用 `FW_REGISTER_ROS_INPUT` / `FW_REGISTER_ROS_OUTPUT`，圖上寫 `{ ros: scan_in, topics: { scan: /scan } }`，見 plan §4.7。

## 8. 行為樹（behavior block）

狀態機類的流程（任務、重試、逾時、模式切換）用行為樹寫成一個 behavior block。它在大圖上和一般 block 一樣有輸入輸出；裡面是專為行為樹註冊的 BT algorithm，依 BehaviorTree.CPP 4.11 的語意執行。完整規則見 plan §4.13。

**BT algorithm**：處理函式回傳 `fw::bt::Status`，輸入一律 `latest`。

```cpp
#include "fw/fw.hpp"

namespace {
fw::bt::Status near(const double& dist) { return dist < 0.5 ? fw::bt::Status::SUCCESS : fw::bt::Status::FAILURE; }

struct Move {  // StatefulAction: start / running / halted
    fw::bt::Status start(const double& dist, double& cmd) { cmd = dist; return fw::bt::Status::RUNNING; }
    fw::bt::Status running(fw::Optional<const bool&> done) {
        return done && *done ? fw::bt::Status::SUCCESS : fw::bt::Status::RUNNING;
    }
    void halted(fw::Optional<double>& cmd) { cmd = 0.0; }  // stop
};
}  // namespace

FW_REGISTER_BT_CONDITION(near, INPUTS(("dist", double, latest)));
FW_REGISTER_BT_ACTION_CLASS(Move, INPUTS(("dist", double, latest), ("done", bool, latest)), OUTPUTS(("cmd", double)),
                            ON_START(&Move::start, USES("dist"), EMITS("cmd")), ON_RUNNING(&Move::running, USES("done")),
                            ON_HALTED(&Move::halted, EMITS("cmd")));
```

**樹檔** `graphs/trees/go.tree.yaml`：

```yaml
version: 1
inputs:
  dist: { type: fw/float64, mode: trigger, queue: { depth: 4, policy: drop_oldest } }
  done: { type: fw/bool, mode: wake, queue: { depth: 4, policy: drop_oldest } }
outputs:
  cmd: { type: fw/float64 }
root:
  Fallback:
    children:
      - near: { dist: "{dist}" }
      - Timeout: { duration: 10s, child: { Move: { dist: "{dist}", done: "{done}", cmd: "{cmd}" } } }
```

大圖上寫 `go: { tree: trees/go.tree.yaml }`，照一般 block 接線；另有內建輸出 `go.status`（`fw::BtStatus`，root 每完成一輪送一筆）。

- **什麼時候 tick**：`trigger` 每筆一次、`sync` 每組一次、`wake` 每筆一次（用來收回饋，EOS 不等它）、`tick: { period: 100ms }`，以及 `Delay` / `Sleep` / `Timeout` 到期與 `AsyncSequence`、`Repeat` 等節點要求的框架 tick。`latest` 只更新鍵、不 tick。trigger / wake 一定要寫 `queue:`；處理不及而丟資料時 block 轉 degraded
- **輸出**：leaf 返回後立刻送出，時間戳記是觸發這次 tick 的資料的時間（計時器與 period 的 tick 用當下的 ROS 時鐘）
- **資源**：樹檔的 `resources:` 宣告，大圖照一般資源接線。每個 tick 一次取鎖：`writer_pref` 整個 tick 都擋住其他寫入者，建議用 `versioned`（每個寫入的 leaf 返回時發布，同一 tick 後面的 leaf 看得到）
- **停止**：deactivate 時 RUNNING 中的節點收到 `ON_HALTED`（它的輸出照送），然後清空 blackboard；EOS 時先跑完佇列中的 tick，再 halt 整棵樹。未到期的 `Delay` / `Timeout` 直接取消。有 `tick: period` 的樹不會因 EOS 結束
- **看執行狀況**：統計（`fw_agent` 推給編輯器）有每個節點的狀態與次數、每個鍵的值與寫入次數。tap 寫在大圖：

```yaml
taps:
  - { trace: go, publish: true }        # 每個 tick 的狀態變化：/fw/tap/<框>/go/_trace（BtTrace），另有 _tree_info
  - { key: go/cmd, publish: true }      # 一個鍵的每次寫入：/fw/tap/<框>/go/_key/cmd
```

**leaf 骨架**：`fw scaffold <名稱> --kind bt_action|bt_stateful|bt_condition`，埠用 `--input`（latest）、`--inout`（`fw::InOut`）、`--output`，寫出 `algorithms/<名稱>/<名稱>.cpp`；`bt_stateful` 一定是 class（start / running / halted），condition 不能有輸出。

### 與 BT.CPP / Groot 互通

```bash
fw bt import nav.xml graphs/trees          # BTCPP_format 4 的 XML → 每個 <BehaviorTree> 一個樹檔
fw bt export graphs/trees/nav.tree.yaml -o nav.xml   # 樹檔與它的 SubTree → 一份 XML（沒給 -o 時印到 stdout）
```

- **對應**：樹的 ID 是樹檔在 `graphs/trees/` 底下的路徑，`/` 寫成 `__`（BehaviorTree.CPP 不接受 ID 含 `/`）：`graphs/trees/common/park.tree.yaml` 匯出成 `ID="common__park"`，匯入 `ID="common__park"` 存成 `<資料夾>/common/park.tree.yaml`。所以要匯出的樹檔路徑不能含 `__`，`/` 旁邊也不能是 `_`；檔名含 BT.CPP 不接受的字元（`.`、`:`、空白等）也不能匯出。只有一棵樹、沒寫 `ID` 的 `<BehaviorTree>` 用 XML 的檔名當 ID。`msec` / `delay_msec` 換成 `duration` / `delay`。目標檔已存在時一個都不寫，加 `--force` 才覆寫；`--json` 輸出結構化報告（`exist` 列出擋住的檔）
- **要自己補的**：BT.CPP 的樹沒有對外介面，匯入的根樹沒有 `inputs:`，`fw check` 會報「沒有 tick 來源」。報告會列出「有節點讀、但沒有節點寫」的鍵，作為補 `inputs:`（含 `mode`、`queue`）的參考。子樹的介面依 `<SubTree>` 的 remap 與 TreeNodesModel 推出，推不出型別的寫成 `TODO_type`
- **找不到的 leaf**：manifest 裡沒有同名 BT algorithm 的 leaf 照原樣寫入，`fw check` 會報錯；報告附上 `fw scaffold` 命令（XML 有 TreeNodesModel 時連埠的方向與型別都填好）
- **不支援**：`Script`（留成佔位 leaf）、`Precondition` 等 script 類節點、pre / post condition（`_skipIf` 等）、`@key`、內建參數接到鍵（`num_cycles="{n}"`）、BTCPP_format 3（用 Groot2 轉成 4 版）。除了 `Script`，遇到這些就整份不寫，所有問題一次列出，各附行號
- **來回**：匯出時 fw 才有的段落（`inputs`、`outputs`、`resources`、`blackboard`、`tick`、`sync`）以 `<!-- fw: ... -->` 註解放在每個 `<BehaviorTree>` 裡，再匯入時原樣還原，所以「匯出 → Groot 改結構 → `fw bt import --force`」不會丟掉 fw 的設定。**未實測**：Groot2 存檔是否保留這段註解沒有驗證過；不保留時這些段落要重補
- 匯出另附 TreeNodesModel（BT algorithm 的埠，`type` 寫 fw 的型別 ID），Groot 靠它顯示埠

**在編輯器裡**：`*.tree.yaml` 開成樹分頁，有控制視圖（節點由上往下排、從面板拖入、拖動調換）與資料視圖（鍵與埠的接線），兩者共用選取與 undo。大圖的面板有「tree」一組，列出 `graphs/` 下所有樹檔，拖入即寫 `{ tree: ... }`；tree block 的埠取自樹檔的介面加上 `status`，雙擊開樹分頁。執行中兩邊都依狀態上色，tree block 標題顯示 `RUNNING 3.2 s`。XML 用命令面板的 `fw: Import BehaviorTree.CPP XML...` 與樹分頁「…」選單的 `fw: Export as BehaviorTree.CPP XML`，細節寫在 Output 的「fw」頻道。**未實測**：上面的完整範例沒有人照著走過，框架的自動測試涵蓋了同樣的機制；實際建置、執行過的完整例子見 [`api_guide.md` 第 13 節](api_guide.md#13-行為樹behavior-block)。

## 9. 用 VS Code 編輯器

在容器內開 `*.graph.yaml` 預設就是畫布，右上角按鈕切換文字。還沒 `colcon build` 時畫布會提示先建置。

| 想做的事 | 操作 |
|---|---|
| 加 block | 從左側面板拖到畫布；拖進框內就屬於那個框，拖到框外會問新框名稱 |
| 連線 | 從埠拉到埠；具體型別不同會當場拒絕 |
| 刪除、改名 | 選取後按 Delete；雙擊名稱改名，連線跟著改 |
| 接 URI | 埠上按右鍵 → `Connect a URI...` |
| 替換 block | block 上按右鍵 → `Replace block...`；樹檔也是候選，tree block 也能換 |
| 加行為樹 | 面板的「tree」一組拖到框內；雙擊 tree block 開樹分頁 |
| 產生骨架 | 面板的 `New block…`：algorithm、driver，或 tree（在 `graphs/trees/` 建空樹檔並開樹分頁）；或在標著 `not in manifest` 的 block 上按右鍵 → `Create this block's source file` |
| 新 BT algorithm | 樹分頁面板的 `New block…`：選 action、stateful action 或 condition，同樣一問一答加埠，build 後出現在面板，再拖進樹 |
| 樹的輸入輸出 | 樹分頁工具列的「+ input」「+ output」；點鍵在詳情面板改型別、mode、queue、init、角色；不選任何東西時面板是 `tick` 與 `sync` |
| 看問題 | Problems 面板，或畫布右上角的問題清單 |
| 啟停 | 工具列 Run / Stop，輸出在下方終端 |
| 看數字、開 tap | 點 block，看右下詳情面板 |
| 改參數、看崩潰 | 工具列的參數面板、崩潰清單 |
| 匯出 | 命令面板 `fw: Export the launch file` |
| BT.CPP XML | 命令面板 `fw: Import BehaviorTree.CPP XML...`；樹分頁「…」→ `fw: Export as BehaviorTree.CPP XML` |

執行中改圖不會生效，畫布會提示「What is running is not this text」，要重新 Run。版面存在 `<圖>.layout.json`，建議進 git。

### 只用 UI 定介面

block 的輸入輸出、樹的介面都能只靠問答產生，不用開文字模式；block 裡面怎麼做才到程式碼去寫。同樣的回答得到同樣的檔案。任何一題按 Esc 都是取消，什麼都不寫。

**`New block…`（大圖）**：kind → 名字 → 重複「加輸入 / 加輸出 / 加 resource / 完成」，每個埠問名字與型別。型別選擇器依來源分組（fw 原生、fw messages、已建置的 package、ROS `.msg`），可用 C++ 名稱搜尋，標著「in this box only」的不能跨框；清單裡沒有的選最後一項「Other…」手打型別 ID（見第 5 節：還沒被任何 block 用到的自訂型別不在清單裡）。兩個以上輸入時逐一選 trigger / latest / sync（sync 至少兩個），resource 選讀或寫，driver 或沒有輸入的 algorithm 填 period（driver 留空為 100ms），只有一個觸發來源時再選函式或 class。最後執行 `fw scaffold`，打開產生的檔案。

- **建置**：檔案裡沒有 `TODO_` 時問「Build now」，在 setup script 的上一層跑 `colcon build --packages-select <package>`（輸出在 Output 的「fw build」，可取消）。成功後 block 出現在面板，並自動放在按 `New block…` 時畫布可見範圍的中心。用到 ROS 訊息時，提示 `CMakeLists.txt` 要補的那一行（不自動改 `CMakeLists.txt`、`package.xml`）
- **已存在的 block 不能在 UI 加埠**：改埠就是改 C++ 原始碼，直接編輯 `.cpp` 後重新建置

**`New block…`（樹分頁）**：action、stateful action 或 condition，同樣加 input / output / inout / resource 與型別。input 一律 latest，不問角色與 period；condition 沒有 output，resource 一律唯讀；stateful 一定是 class。建置後不自動放進樹，從面板拖到想要的父節點底下。

**樹的介面**（樹分頁，控制與資料視圖都有）：

- **加輸入輸出**：「+ input」「+ output」問名字、型別；input 再選 `mode`：`trigger` / `wake` 接著問 queue 的 depth 與 policy，`latest` 問 init（可空），`sync` 不問。檔案裡的 `mode` 一律寫出。第一個 sync 輸入出現而還沒有 `sync:` 時，接著問 slop 或 exact；最後一個 sync 輸入沒了（改 mode、改角色、刪除），`sync:` 跟著拿掉
- **改鍵**：資料視圖選鍵，詳情面板改 `type`、`mode`、queue、`init`。mode 改成 trigger / wake 時補問 queue，改成其他時拿掉不再適用的 queue 或 init
- **角色**：同一個面板的角色選單：implicit（樹內的區域鍵，不宣告）/ blackboard / tree input / tree output。沒有任何連線的鍵不能變 implicit（會直接消失），要刪就按 Delete
- **確認**：改型別、轉入或轉出 input / output、刪除 input / output 會先確認，因為上層的樹與大圖不會跟著改，改完由 `fw check` 標出不合的接線；mode、queue、init 只影響樹內，不確認
- **tick 與 sync**：不選任何東西時詳情面板顯示 `tick.period`（選填）與 `sync`（有 sync 輸入時必填，slop 與 exact 二選一）。Problems 裡關於 sync / tick 的錯誤點下去，會跳到這裡並標亮該欄位
- **拉到空白處**：從 leaf 的埠拉到空白處要建新鍵時，先選種類：樹內的鍵、blackboard、樹輸入（input 埠才有）、樹輸出（output 埠才有）
- 開著用到這棵樹的大圖時，tree block 的埠隨樹檔的介面更新，不必先存檔

**未實測：** 在 Dev Container 裡實際看畫布與按 Run（只確認過擴充功能啟動與 `fw_agent` 在跑）；右鍵選單（`fw/editor/test/manual/README.md` 第 0 項）；`New block…` 的「Build now」在容器內真的建置並放上畫布（自動測試以假的建置代替；問答產生的每種參數組合在 Linux 上實際編譯過）。逐項確認清單就在那份 README。

## 10. 回放與即時檢視（fw viewer）

fw viewer 是另一個擴充功能，用來看錄下的 `.mcap` 和執行中的圖：行為樹每個 tick 的狀態，以及任何 tap 的內容（曲線、訊息樹、影像、點雲）。它只讀、不改圖，沒裝它時編輯器照常。新專案的 Dev Container 已經裝好；容器外要自己裝 `fw/viewer/dist/fw-viewer.vsix`（第 2 章「安裝擴充功能」）。

### 先錄下來

圖上的框加 `tap_record: true`，要看的東西寫在 `taps:`，`record: true`：

```yaml
boxes:
  front:
    tap_record: true
    blocks:
      drip: { driver: pose_drip }
      nav:  { tree: trees/nav.tree.yaml }
edges:
  - drip.pose -> nav.pose
taps:
  - { trace: nav, record: true, checkpoint: 1s }   # the tree, tick by tick
  - { output: drip.pose, record: true }
```

每次 `fw launch` 是一個 session，錄製檔在 `out/runs/<時間>_<圖名>/<框>-<run>.mcap`。檔案自己帶著圖檔、樹檔與 manifest 片段，拿到別台電腦也能完整回放。`checkpoint` 是行為樹的跳轉點間隔（預設 3s），越短跳轉越快、檔案越大。管理 session 用 `fw rec`（第 14 章速查）。

### 開錄製檔

| 想做的事 | 操作 |
|---|---|
| 開一個檔 | 在檔案總管點 `.mcap` 或 `.mcap.partial`，就以 viewer 開啟（唯讀） |
| 開整個 session | 檔案總管下方的「fw recordings」列出 `out/runs/` 的 session，點 session 會把它的所有檔放進同一個回放 |
| 換時間 | 拖時間軸；`◀ tick` / `tick ▶` 前後一個 tick，`⇤ root` / `root ⇥` 上 / 下一次 root 完成，播放速度 0.25×–8×；鍵盤 ← / → 步進、空白鍵播放 |
| 看樹 | 每個 behavior block 一條 lane；標題列的 `Open tree` 在編輯器開該樹檔並綁到這個回放（要裝 fw editor） |
| 看資料 | 「Panels」列選 topic 加面板：訊息樹、影像（`Image`、`CompressedImage`）、3D（`PointCloud2`）；在訊息樹的數值欄位按 `plot` 畫曲線，可加到已開的圖 |
| 留版面 | 版面平常記在這台電腦；按「Save layout」寫進 `graphs/<圖名>.viewer.json`，可進 git，別人開同一張圖的錄製檔就用它 |

時間軸上的段落是一次 activate；標出的缺資料區表示 trace 斷了（tap 執行中才打開、佇列丟過資料），等到下一個 checkpoint 接上。`.mcap.partial` 是還在錄、或行程沒收尾的檔，用 `fw rec show` 確認，沒收尾的用 `fw rec recover` 修好。

**在樹分頁回放**：開著回放時，編輯器樹分頁的實例下拉選單會多一項「replay <session> · front/nav」。選了之後分頁變唯讀，依游標著色，上方有自己的時間列；資料分頁的鍵顯示當時的值（要錄 key tap，否則顯示「not recorded」）。錄製時的樹檔和專案現在的不同時，分頁會提示，按 `Open the recorded version` 開錄製檔裡的那一版。

### 即時檢視

圖執行中（`fw launch` 或編輯器的 Run），展開「fw recordings」的 **Live**，會列出執行中的圖，點一張圖開它的即時面板。即時面板和回放一樣，資料來自框經 `fw_agent` 傳來的 stream：

- 一開就 stream 這張圖所有行為樹的 trace；其他項目在上方列的「N of M streamed」清單勾選，或開某個 topic 的面板時自動開。不必先寫進 `taps:`，也不改圖檔。
- 游標預設跟著最新的資料。拖動、步進或播放就停止跟隨，按 `back to live` 回去。
- 面板只保留最近一段：每個 channel 16 MB、合計 256 MB，超過丟最舊（設定 `fw.viewer.live.channelBudgetMB`、`fw.viewer.live.totalBudgetMB`）。要留下來請用 `tap_record`，即時面板不能存檔。
- 資源要已經有帶 `period` 的 tap（圖檔 `taps:` 或編輯器開過）才能 stream，否則勾選框停用並說明原因。
- 關掉面板、也收合 Live 之後，viewer 就和 `fw_agent` 斷線，沒有人看的 stream 會關掉。
- 編輯器樹分頁的下拉選單也會出現「live history <圖> · front/nav」，可以往回拖看最近的歷史。

### 用 Foxglove 或 Lichtblick

錄製檔是標準的 mcap（`ros2msg` schema、CDR），[Foxglove](https://foxglove.dev) 和它的開源延續 [Lichtblick](https://github.com/lichtblick-suite/lichtblick)（MPL-2.0）都能直接開，適合 viewer 沒有的面板（地圖、TF、自訂版面）。它們沒有行為樹面板，樹的回放請用 fw viewer。

即時資料：fw 不開網路埠，要看就自己在容器裡跑 [foxglove_bridge](https://github.com/foxglove/ros-foxglove-bridge)，tap 要 `publish: true`（topic 為 `/fw/tap/<框>/<block>/<埠>`）：

```bash
sudo apt-get install ros-humble-foxglove-bridge
ros2 launch foxglove_bridge foxglove_bridge_launch.xml port:=8765
```

再從 Foxglove / Lichtblick 連 `ws://<機器>:8765`。埠是 bridge 開的，不是 fw；放在機器人上時要自己決定誰連得到。**未實測**：本節的 bridge 用法沒有在 fw 的容器裡走過。

**未實測：** 在 Dev Container 裡實際操作 viewer（自動測試在 VS Code 中驅動它，Linux 上也以真的 `fw launch` 跑過即時面板與回放）。

## 11. 除錯

### 先看哪裡

| 現象 | 先查 |
|---|---|
| 圖跑不起來 | `fw check <圖>`，或 `fw launch` 開頭的錯誤 |
| 找不到 block | 沒重建或沒 source：`colcon build && source install/setup.bash`，再看 `fw manifest` |
| 畫布橫幅說檢查沒跑成 | 訊息裡的原因；`fw.setupScript` 預設是 `install/setup.bash`，要先建置 |
| block 沒被呼叫、資料變少 | 詳情面板的數字；線變色表示丟過資料，游標移上去看 |
| 內部的值不對 | 開 tap 後 `ros2 topic echo /fw/tap/...`，或在 block 裡 `printf`（記得 `fflush`，範例都有） |
| 健康狀態異常 | `ros2 topic echo /diagnostics` |
| 行程消失 | 結束碼、崩潰紀錄、gdb（見下） |
| 參數改了沒生效 | `fw params diff`；`.fw/pending/` |
| 編輯器本身怪怪的 | Output 面板選 `fw`；命令 `Developer: Toggle Developer Tools` 看 Console |

### 紀錄檔

| 內容 | 位置 |
|---|---|
| 從畫布 Run 的輸出 | `<專案>/.fw/launch/<圖>-<hash>.log` |
| ROS launch 紀錄 | `~/.ros/log/` |
| `fw_agent` 紀錄 | `/tmp/fw-$(id -u)/agent.log`（有 `XDG_RUNTIME_DIR` 時在 `$XDG_RUNTIME_DIR/fw/`） |
| 崩潰紀錄（最近 50 筆） | 同上資料夾的 `crashes.jsonl` |
| `build_base.sh` 的建置紀錄 | `fw/build-base/<arch>/*.log` |
| colcon 建置 | `<專案>/log/latest_build/demo/stdout_stderr.log` |

容器重建後 `/tmp` 與 `~/.ros` 都會清空，留在專案裡的 `.fw/` 不會。

### 結束碼

| 碼 | 意思 |
|---|---|
| 0 | 正常結束 |
| 1 | 載入或啟動錯誤（不會自動重啟，重啟也會再錯） |
| 2 | 命令列參數錯誤 |
| 3 | `stop_timeout` 內停不下來 |
| 4 | job 模式有 block 進入 error |
| 5 | 崩潰且不再重啟（`on_crash: report`，或已達 `max_restarts`） |

`fw launch` 回傳所有框裡最差的碼。

### 常見錯誤訊息

都是實際跑出來的訊息：

| 訊息 | 原因 |
|---|---|
| `unknown key 'algorthm' in block 'scale' (did you mean 'algorithm'?)` | 打錯字；不認得的鍵一律是錯誤 |
| `block 'pulse' has no output 'm'` | 埠名錯了 |
| `block type 'Nope' is in no package's manifest (searched: demo, fw)` | 名稱錯或沒重建 |
| `parameter port 'scale.gain' is not connected, and Gain has fields without DEFAULT (k)` | 接上 `config://`，或給欄位 `DEFAULT` |
| `.../badgain.yaml:1:1: unknown key 'kk' in Gain (did you mean 'k'?)` | 參數檔與結構不符 |

規則本身常見的幾條：一個輸入埠只能有一條上游（要多個來源就開多個埠）；環上至少要有一條 `latest` 且有初值；`fw/bool`、`fw/float64` 等行程內型別不能跨框（框內先轉成 `.msg`）；`mode: job` 接永不結束的來源會警告。

### 崩潰

跑第 7 節的圖，`back` 收到 15 以上時會崩潰，重啟兩次後放棄：

```text
error: box 'back' crashed (killed by signal 6 (Aborted)); restarting it in 1s, back to active
error: box 'back' crashed (killed by signal 6 (Aborted)) after 2 restart(s) within 60s; max_restarts reached, it is not restarted again
fw launch: box 'back' exited with 5
```

其他框繼續跑，所以 `fw launch` 不會自己結束，要按 Ctrl-C，結束碼是 5。崩潰紀錄：

```bash
cat /tmp/fw-$(id -u)/crashes.jsonl
```

### 用 gdb

1. 開發容器預設沒有 ptrace 權限。在 `.devcontainer/devcontainer.json` 的 `runArgs` 加上 `"--cap-add=SYS_PTRACE"`，再執行 `Dev Containers: Rebuild Container`。少了它會得到 `ptrace: Inappropriate ioctl for device`。
2. 用帶符號的方式建置並裝上 gdb：

   ```bash
   sudo apt-get update && sudo apt-get install -y gdb
   colcon build --cmake-args -DCMAKE_BUILD_TYPE=RelWithDebInfo && source install/setup.bash
   ```

3. 每個框有兩個行程：外層負責監督，真正跑 block 的內層帶 `--child`，要附加的是內層。把 `crash_at` 的門檻調高到來得及附加，啟動圖，然後：

   ```bash
   sudo gdb -q -p "$(pgrep -f -- '--child.*--box back' | head -1)" -ex 'handle SIGPIPE nostop' -ex continue
   ```

   崩潰時輸入 `bt`，會看到 `crash_at (x=...) at .../crash_at.cpp:12`。

不要用 gdb 直接啟動 `fw_container`：外層會 fork 內層，gdb 結束後內層還留著。基底映像裡的 fw 本身是 Release 建置，框架內部只看得到函式名，沒有行號。

## 12. 修改框架後怎麼驗證

| 改了什麼 | 要做什麼 |
|---|---|
| fw 的 C++ | `fw/docker/build_base.sh`，然後在專案視窗 `Dev Containers: Rebuild Container`，並 `rm -rf build install log && colcon build` |
| 只想快速跑框架測試 | Linux：`docker run --rm --cap-add SYS_NICE --ulimit rtprio=99 -v "$PWD/fw:/src:ro" fw-dev:humble bash /src/docker/test.sh [ctest 參數，如 -R fw_launch]` |
| macOS 上的快速測試（不含 ROS） | `cd fw/build && PATH=/opt/homebrew/bin:$PATH cmake --build . && PATH=/opt/homebrew/bin:$PATH ctest` |
| 擴充功能，試畫面 | 先照 `fw/editor/test/manual/README.md` 開頭裝範例 block，再 `cd fw/editor && npm run manual`；要真的 Run 還是得在有 ROS 的環境 |
| 兩個擴充功能一起試（含回放） | 兩邊各 `npm run build`，再 `code --extensionDevelopmentPath="$PWD/fw/editor" --extensionDevelopmentPath="$PWD/fw/viewer" <專案資料夾>`；錄製檔可拿 `fw/viewer/test/fixtures/` 的 `front.mcap`、`replay.mcap`、`sensors.mcap`，放成 `out/runs/<session>/<box>-<8 位 hex>.mcap` 就會列在側欄的「fw recordings」；`replay.mcap` 配 `replay_root.tree.yaml`、`replay_sub.tree.yaml`（放 `graphs/trees/`）可試樹分頁回放。改了程式碼重 build 後在視窗按 Cmd+R |
| 擴充功能，測試 | `cd fw/editor && npm test`、`cd fw/viewer && npm test`；Linux 真實端對端用 `docker/test_editor.sh`（用法在檔案開頭，兩個擴充功能都跑） |
| 擴充功能，放進容器 | `npm run package`，在容器視窗用 `Extensions: Install from VSIX...`；或走第一列重建映像 |

版本號固定在 `fw/CMakeLists.txt`、`fw/editor/package.json` 與 `fw/viewer/package.json`，三者必須相同，`build_base.sh` 會檢查。同一個標籤只放一種架構，重建會覆蓋舊映像。

**未實測：** Rebuild Container 之後確實換上新建的擴充功能（版本號相同）。若行為看起來沒變，先看 `/usr/local/share/fw/fw-editor.vsix` 的時間，再用上表最後一列手動裝。

### 程式碼在哪

| 問題所在 | 看這裡 |
|---|---|
| 排程、佇列、EOS、資源、tap | `fw/src/container.cpp` |
| 載入檢查（R1–R6 等） | `fw/src/validate.cpp` |
| URI 與 plugin 展開 | `fw/src/sources.cpp` |
| 圖的解析 | `fw/src/graph_file.cpp` |
| 跨框、ROS 邊界、Lifecycle | `fw/src/ros/box_node.cpp` |
| 重啟與監督 | `fw/tools/fw_container.cpp` |
| 參數暫存、崩潰紀錄、控制通道 | `fw/tools/fw_agent.cpp`、`fw/src/pending.cpp` |
| CLI、`fw new`、`fw scaffold` | `fw/tools/fw.cpp` |
| 註冊巨集 | `fw/include/fw/` |
| 建置（`fw_add_blocks`） | `fw/cmake/FwBlocks.cmake` |
| 打包與映像 | `fw/docker/` |
| 畫布 | `fw/editor/webview/main.tsx` |
| 擴充功能主體、Run | `fw/editor/src/graph_editor.ts`、`graph_run.ts` |

### 回報問題時附上

- 重現步驟、圖檔、`fw check <圖>` 的輸出
- `fw launch` 的輸出（或 `.fw/launch/*.log`）與結束碼
- 有崩潰時的 `crashes.jsonl` 與 `bt`
- 編輯器問題：Output 面板 `fw` 與 Developer Tools Console 的內容、截圖
- 環境：`docker image inspect fw-humble:0.1.0 --format '{{.Architecture}} {{.Created}}'`、macOS 或 Linux

## 13. 已知限制

- macOS 的 Docker 在 VM 內，host network 碰不到實體感測器，只適合開發與重播；接硬體請 Remote-SSH 到機器人。
- `fw new` 產生的 `.devcontainer` 寫死該版本的映像；fw 升版後舊專案要改 `FROM`。
- 基底映像只在本機，還沒有 registry（plan §8），換機器要重建。
- 尚未實作：transport 與編譯期融合（M7）、畫布上的參數表單、effector、多機。
- 行為樹的「匯出 → Groot2 編輯 → 再匯入」：Groot2 存檔時是否保留每個 `<BehaviorTree>` 裡的 `<!-- fw: ... -->` 註解沒有驗證過（§8）；不保留時樹檔的 `inputs`、`outputs`、`resources`、`blackboard`、`tick`、`sync` 要重補。
- 硬即時沒有保證：`realtime` 是軟即時。
- 回放只有行為樹與 tap 的內容：大圖的統計（丟資料、延遲、健康狀態）與生命週期事件沒有錄進錄製檔（plan §8「錄製檔自足」）。
- 加入 `ticked` 之前錄的檔，viewer 以「這個 tick 有變化」代替「這個 tick 有被 tick」，並在畫面上註明。
- 即時 stream 在框端每個 channel 固定 16 MB 的佇列，不能調；viewer 跟不上時一般 channel 丟最舊，行為樹改補 checkpoint 並標出缺資料。
- Linux 主機上 Dev Containers 調整 uid 讓檔案屬於本機使用者的行為只在規則上成立，實測只在 macOS 做過。

## 14. 指令速查

```text
fw new <name> [--path <dir>]               建專案
fw scaffold <name> --kind algorithm|driver|bt_action|bt_stateful|bt_condition
            [--input p=T[:trigger|latest|sync]] [--output p=T] [--inout p=T]
            [--resource p=T[:read|write]] [--period <n>ns|us|ms|s] [--class]
fw types [--json]                          埠可用的型別（編輯器的型別選擇器用）
fw bt import <file.xml> <dir under graphs/> [--force] [--json]   BT.CPP XML → 樹檔
fw bt export <tree.yaml> [-o <file.xml>] [--json]               樹檔 → BT.CPP XML
fw bt trace <file.mcap> [--block <b>] [--at <秒>] [--json]     錄製檔裡某一時刻的樹
fw rec list [--graph <g>] [--since <時間>] [--json]            列出錄製的 session
fw rec show|note|recover|rm <session> ...   fw rec prune --keep <n> | --older-than <時間>
fw check [--json [--stdin | --stdin-files]] <graph>   只檢查，不啟動（--json 等為編輯器用）
fw check --json [--stdin-files] --tree <tree.yaml>     只解析一個樹檔
fw launch <graph> [-o <file>] [--no-run]   產生 launch 檔並執行
fw manifest                                列出所有 block（JSON）
fw params set config://<file>#/<key> <value>
fw params diff|commit|discard [--group <g>] [config://<file>]
fw data backups data://<file>
fw data restore data://<file> --backup <n>
fw_container --graph <file> --box <name> [--autostart]    單獨跑一個框
```

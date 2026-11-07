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
(cd fw/editor && npm ci)
fw/docker/build_base.sh
```

最後一行會建出映像 `fw-humble:0.1.0` 和擴充功能 `fw/editor/dist/fw-editor.vsix`。想確認環境正常，可再跑 `fw/docker/accept_base.sh`，最後印出 `ACCEPTED` 即通過。

## 3. 建立專案

**方法 A：VS Code（未實測對話框與 docker 分支）**

1. 安裝擴充功能：`code --install-extension fw/editor/dist/fw-editor.vsix`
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

先產生骨架。骨架裡無法判斷的地方會寫成 `TODO_` 名稱，不改就編不過，這是故意的。

```bash
fw scaffold scale --kind algorithm --input x=fw/int32 --output y=fw/int32
```

多個觸發來源要用 class，每個來源有自己的處理函式。加上 `--class`，每個 `--input` 都會產生一個 `ON` 和一個 `on_<埠名>`：

```bash
fw scaffold fusion --kind algorithm --class --input a=fw/int32 --input b=fw/float64 --output y=fw/float64
```

骨架裡每個處理函式都能送出所有輸出，型別是 `fw::Optional<T>&`，留空就不送。不送的輸出要同時從參數和 `EMITS` 拿掉。要改成 latest 的埠，手動移到 `INPUTS`，並列進用到它的處理函式的 `USES`。

型別直接寫型別 ID。`fw/Imu` 會寫成 `fw::Imu` 並加上對應的 `fw/ros/msgs/*.hpp`，`sensor_msgs/msg/Imu` 則是 ROS 訊息本身，兩者是不同的埠型別。大小寫有差：`fw/int32` 是 `std::int32_t`，`fw/Int32` 是 `fw::Int32`。檔頭註解會列出 `CMakeLists.txt` 和 `package.xml` 要補的相依套件。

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

下面這個 block 收到 15 以上就故意崩潰，第 9 節會用到：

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

## 8. 用 VS Code 編輯器

在容器內開 `*.graph.yaml` 預設就是畫布，右上角按鈕切換文字。還沒 `colcon build` 時畫布會提示先建置。

| 想做的事 | 操作 |
|---|---|
| 加 block | 從左側面板拖到畫布；拖進框內就屬於那個框，拖到框外會問新框名稱 |
| 連線 | 從埠拉到埠；具體型別不同會當場拒絕 |
| 刪除、改名 | 選取後按 Delete；雙擊名稱改名，連線跟著改 |
| 接 URI | 埠上按右鍵 → `Connect a URI...` |
| 替換 block | block 上按右鍵 → `Replace block...` |
| 產生骨架 | 面板的 `New block…`，或在標著 `not in manifest` 的 block 上按右鍵 → `Create this block's source file` |
| 看問題 | Problems 面板，或畫布右上角的問題清單 |
| 啟停 | 工具列 Run / Stop，輸出在下方終端 |
| 看數字、開 tap | 點 block，看右下詳情面板 |
| 改參數、看崩潰 | 工具列的參數面板、崩潰清單 |
| 匯出 | 命令面板 `fw: Export the launch file` |

執行中改圖不會生效，畫布會提示「What is running is not this text」，要重新 Run。版面存在 `<圖>.layout.json`，建議進 git。

**未實測：** 在 Dev Container 裡實際看畫布與按 Run（只確認過擴充功能啟動與 `fw_agent` 在跑）；右鍵選單（`fw/editor/test/manual/README.md` 第 0 項）。逐項確認清單就在那份 README。

## 9. 除錯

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

## 10. 修改框架後怎麼驗證

| 改了什麼 | 要做什麼 |
|---|---|
| fw 的 C++ | `fw/docker/build_base.sh`，然後在專案視窗 `Dev Containers: Rebuild Container`，並 `rm -rf build install log && colcon build` |
| 只想快速跑框架測試 | Linux：`docker run --rm --cap-add SYS_NICE --ulimit rtprio=99 -v "$PWD/fw:/src:ro" fw-dev:humble bash /src/docker/test.sh [ctest 參數，如 -R fw_launch]` |
| macOS 上的快速測試（不含 ROS） | `cd fw/build && PATH=/opt/homebrew/bin:$PATH cmake --build . && PATH=/opt/homebrew/bin:$PATH ctest` |
| 擴充功能，試畫面 | 先照 `fw/editor/test/manual/README.md` 開頭裝範例 block，再 `cd fw/editor && npm run manual`；要真的 Run 還是得在有 ROS 的環境 |
| 擴充功能，測試 | `cd fw/editor && npm test`；Linux 真實端對端用 `docker/test_editor.sh`（用法在檔案開頭） |
| 擴充功能，放進容器 | `npm run package`，在容器視窗用 `Extensions: Install from VSIX...`；或走第一列重建映像 |

版本號固定在 `fw/CMakeLists.txt` 與 `fw/editor/package.json`，兩邊必須相同，`build_base.sh` 會檢查。同一個標籤只放一種架構，重建會覆蓋舊映像。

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

## 11. 已知限制

- macOS 的 Docker 在 VM 內，host network 碰不到實體感測器，只適合開發與重播；接硬體請 Remote-SSH 到機器人。
- `fw new` 產生的 `.devcontainer` 寫死該版本的映像；fw 升版後舊專案要改 `FROM`。
- 基底映像只在本機，還沒有 registry（plan §8），換機器要重建。
- 尚未實作：transport 與編譯期融合（M7）、畫布上的參數表單、effector、多機。
- 硬即時沒有保證：`realtime` 是軟即時。
- Linux 主機上 Dev Containers 調整 uid 讓檔案屬於本機使用者的行為只在規則上成立，實測只在 macOS 做過。

## 12. 指令速查

```text
fw new <name> [--path <dir>]               建專案
fw scaffold <name> --kind algorithm|driver [--input p=T] [--output p=T] [--resource p=T] [--class]
fw check [--json [--stdin]] <graph>        只檢查，不啟動
fw launch <graph> [-o <file>] [--no-run]   產生 launch 檔並執行
fw manifest                                列出所有 block（JSON）
fw params set config://<file>#/<key> <value>
fw params diff|commit|discard [--group <g>] [config://<file>]
fw data backups data://<file>
fw data restore data://<file> --backup <n>
fw_container --graph <file> --box <name> [--autostart]    單獨跑一個框
```

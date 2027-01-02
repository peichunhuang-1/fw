[fw 教學](../README.md) › 概念

# 專案的結構與建置

## 專案的結構

一個 fw 專案是一個 `ament_cmake` package，專案資料夾本身即 colcon 工作區。各資料夾的用途是固定的，不需要另外的設定檔：

```text
demo/
├── package.xml, CMakeLists.txt
├── .devcontainer/                 開發容器的設定；硬體裝置加在 runArgs
├── .claude/skills/fw/SKILL.md     Claude Code 的 skill（指向 fw docs --path）
├── drivers/<name>/                driver
├── algorithms/                    algorithm，子資料夾可自由安排
├── devices/                       device（serial bus、馬達驅動器等實體連線），子資料夾可自由安排
├── types/, params/                自訂型別、參數結構
├── filesystem/plugins/            自訂的檔案 plugin
├── tests/                         block 的測試（見「測試 block」）
├── config/  bags/  data/          config://、bags://、data:// 對應的資料夾
├── graphs/*.graph.yaml            圖檔
├── graphs/*.graph.layout.json     畫布上各節點的位置，Real 與 Sim 各一份（圖編輯器寫出；不影響執行）
├── graphs/trees/*.tree.yaml       行為樹的樹檔
├── systems/*.graph.yaml           組合其他 package 子圖的系統圖（不安裝，見下）
├── out/runs/                      執行的錄製檔，每個 session 一個資料夾（Run 與 fw launch 寫出；見錄製）
└── .fw/                           待確認的參數、歷史紀錄與執行輸出（不進版本控制）
```

`CMakeLists.txt` 裡的 `fw_add_blocks()` 會自動收集 `drivers/`、`algorithms/`、`devices/`、`types/`、`params/`、`filesystem/plugins/` 之下所有的 `.cpp`，編成一個動態函式庫。因此：

- 新增 `.cpp` 不需要修改 CMake。
- 所有檔案編進同一個函式庫，處理函式應放在匿名 `namespace` 內，以免不同檔案的同名函式互相衝突。
- block 的註冊名稱在整個專案內必須唯一。重複時建置的最後一步會失敗，訊息為 `duplicate block name`。
- `#include` 的路徑從專案根目錄起算，例如 `#include "types/ekf_state.hpp"`。
- 放在其他資料夾（慣例為 `libs/`）的程式碼不會被收集，需要自行撰寫 CMake，再以 `fw_add_blocks(LIBRARIES ...)` 連結。建議將與 fw 無關的演算法核心置於此處，block 僅作為一層轉接；核心因而可以單獨測試，也易於跟隨上游更新。靜態函式庫要設定 `POSITION_INDEPENDENT_CODE ON`，否則連結時會出現 `recompile with -fPIC`。

`graphs/` 與 `systems/` 的差別在安裝：建置時 `graphs/` 的根圖會安裝並產生啟動檔，因此其中以 `pkg://` 引用的其他 package 必須在建置時已經存在。把其他 package（例如 SLAM、導航）的子圖組合成一整台機器人的圖，放在 `systems/`：這裡的圖不安裝、建置時不產生啟動檔，只從原始碼以 `fw launch systems/<name>.graph.yaml` 或編輯器的 Run 執行。`systems/` 裡的圖引用本專案的子圖時，路徑同樣從 `graphs/` 起算。

## 建置與執行

`fw new` 產生的專案附有一張可以執行的範例圖。在容器內的專案資料夾執行：

```bash
colcon build
source install/setup.bash
fw check graphs/example.graph.yaml
fw launch graphs/example.graph.yaml      # Ctrl-C 停止
```

畫面上每 500 ms 出現一行 `example_print: 1 -> 2`。另一張圖 `example_job.graph.yaml` 會自行結束：數到 20 之後印出 `done after 20 value(s)`，結束碼為 0。

在 VS Code 裡，同樣的步驟是按鈕：開啟 `graphs/example.graph.yaml`（以圖編輯器開啟），按畫布工具列的 **Build**（建置期間有一則通知；結束後輸出在 Output 面板的 **fw build**），再按 **Run · real**。輸出出現在名為 `fw: example.graph.yaml` 的終端機，按 **Stop** 結束。**Real** 是預設的目標：沒有機器人的圖就在本機執行；**Sim** 需要機器人（[模擬](sim.md)）。

每一行都是 block 自己印的：`example_print:` 是 `algorithms/example/example_print.cpp` 寫的字，前面的 `[fw_container_main-1]` 是框 `main` 的行程，框內所有 block 共用。所以同一個 algorithm 的兩個 block 印出同樣的行，彼此交錯。要看某個 block 收到什麼，在執行中於畫布上點選它：詳情面板列出每個輸入的速率與筆數（`in n` `2.0 /s · 14`）；滑鼠停在連線上則顯示它的速率。`int` 的值無法在 fw viewer 顯示，那裡因此不列任何 stream（[tap](recording.md#tap)）。

在開發容器裡，VS Code 以 clangd 自動完成 C++：打出 `ctx.` 後會列出這個 context 的每個函式與參數，滑鼠停在函式上則顯示它的作用。clangd 從 `build/compile_commands.json` 得知每個檔案怎麼編譯，這個檔案由 `colcon build` 產生：第一次建置之前它找不到 `fw/fw.hpp`，會畫上底線。新建的檔案馬上就能自動完成；剛開啟檔案時，清單可能要幾秒才會完整。不想產生這個檔案，在 `fw_add_blocks()` 之前加 `set(CMAKE_EXPORT_COMPILE_COMMANDS OFF)`。

開發即反覆進行這四個步驟。三種檔案的修改各自對應不同的動作：

| 修改的內容 | 所在位置 | 修改後 |
|---|---|---|
| block 的埠與計算 | `.cpp` | 重新 `colcon build` |
| 連線、分框、執行緒數 | `graphs/*.graph.yaml` | 重新 `fw launch` |
| 參數的值 | `config/*.yaml` | 存檔即生效，不需重啟 |

`fw check` 只檢查不執行，會指出圖檔中的錯誤與可疑之處；`fw launch` 啟動前也會做同一套檢查。圖檔與參數檔中不認得的鍵一律視為錯誤，並附上行列號與相近的名稱，不會被忽略。

框架升級之後（換了新的基底映像），專案要以新版本重新建置：先刪除 `build install log`，再 `colcon build`。以舊版標頭建置的函式庫會在載入時被拒絕，不會在執行中出錯：

```text
cannot load '.../libekf_nav_blocks.so': built against fw ABI 9, the framework is ABI 10; rebuild it with this framework version (...)
```

框架以固定的工具鏈發布（Humble、Ubuntu 22.04、GCC 11，arm64 與 amd64 各自建置），block 與框架必須以同一版本、同一架構建置。

`colcon build` 偶爾顯示 `1 package had stderr output`，內容若只有 `GLOB mismatch!`，表示偵測到新增的檔案，可以忽略。

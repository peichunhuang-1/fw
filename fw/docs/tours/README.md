# 教學的操作腳本

[範例教學](../example/README.md)的每一步，都由這裡的腳本在 VS Code 裡實際操作一遍：問答、畫布上的拖放與拉線、Build、Run 與各個面板。教學的截圖是操作途中截下的。介面或教學改動後，用它們重做一次，就知道教學是否還走得通。

這些腳本依賴等待時間與畫面上的位置，偶爾會因為時序失敗（例如輸入框還沒出現就開始打字）；失敗時在 `work/ui/shots/` 留下 `<腳本>-FAIL.png`，通常重跑一次即可。自動測試在 `fw/editor/test/` 與 `fw/viewer/test/`，不在這裡。

## 需要的東西

- macOS 與 VS Code（`code` 在 PATH 上）、Docker、基底映像 `fw-humble:0.1.0`（`fw/docker/build_base.sh`）。
- 兩個擴充功能的安裝檔：`build_base.sh` 會一併產生；只改了擴充功能時，在 `fw/editor` 或 `fw/viewer` 執行 `npm run package`。
- Node.js 18 以上、Python 3。

## 準備

```bash
./setup.sh
```

它安裝 Playwright 與 DevMotion，建立一個獨立的 VS Code profile（預設 `/tmp/fw-tour-vsc`，不影響平常使用的 VS Code），並裝上 Dev Containers 與兩個 fw 擴充功能。

| 環境變數 | 預設 | 用途 |
|---|---|---|
| `FW_TOUR_WORK` | `./work` | 工作目錄：`ui/ws/ekf_nav` 是腳本建立的專案，`ui/shots/` 是截圖。要在任何 git 儲存庫之外（例如 `~/fw-tour-work`）：專案在儲存庫內時，Dev Containers 把整個儲存庫掛進容器，專案就不在 `/workspaces/ekf_nav` |
| `FW_TOUR_PROFILE` | `/tmp/fw-tour-vsc` | VS Code 的 profile。路徑要短，否則遠端擴充功能的 socket 路徑會過長 |
| `FW_TOUR_CODE` | `/Applications/Visual Studio Code.app/Contents/MacOS/Code` | VS Code 的執行檔 |

## 執行

```bash
./runpw.sh s03a-params.tour.mjs    # 經 Playwright 操作並截圖；螢幕鎖定時也能執行
./run.sh s03a-params.tour.mjs      # 同一份腳本，另以 DevMotion 錄影（影片在 recordings/）；螢幕不能鎖定
```

腳本要依檔名的順序執行，從空的 `work/` 開始；每一個都假設前面的已經完成。`s02b` 之後的腳本直接開啟容器內的專案。

| 腳本 | 教學的章節 | 內容 | 截圖 |
|---|---|---|---|
| `s02a`–`s02c` | 2 | `fw: New project`、Reopen in Container、**Build**、Run 範例圖 | `ui-new-project`、`ui-first-run` |
| `s03a`–`s03c` | 3 | `FakeParams` 與 `imu_fake` 的問答、新的圖、框、參數檔的 **Create**、Run | `ui-wizard-ports`、`ui-wizard-type` |
| `s04a`–`s04c` | 4 | 兩個 driver、型別、參數與 `Ekf` 的問答；畫布上的新框、URI、拉線；tap | `s04b-b-ports`、`s04b-c-role`、`s04c-b-wired`（裁切後是 `ui-wizard-ekf-ports`、`ui-wizard-role`、`ui-canvas-stage4`） |
| `s05` | 5 | ROS 邊界的 block 與它們詢問的名稱 | — |
| `s06a`–`s06b` | 6 | 帶資源的問答、共享資源拖入與接線 | — |
| `s07a`–`s07b` | 7 | 四個 algorithm、同一個 URI 接第二個埠、`state://` 與 `out://` | — |
| `s08a`–`s08d` | 8 | 樹檔、葉節點的問答、在樹分頁畫出 `dock`、behavior block、`Chaos`、綁定執行中的樹 | `ui-tree-control`、`ui-tree-data`、`ui-tree-live` |
| `s09` | 9 | 選項、詳情面板、參數面板、崩潰清單 | `ui-canvas-full`、`ui-run-details`、`ui-params-panel`、`ui-crash-list` |
| `s10a` | 10 | viewer 的回放、曲線、**Open tree**、即時面板 | `ui-viewer-replay`、`ui-viewer-plot`、`ui-tree-replay`、`ui-viewer-live` |
| `s11a` | 12（舊 11，未更新） | `DriveParams`、device `WheelBus`、`SpeedPid` 與致動者 `WheelMotors` 的問答（緊急輸入、watchdog） | `s11a-c-watchdog`（即 `ui-wizard-watchdog`） |
| `s11b` | 12（舊 11，未更新） | 框 `drive`、ROS 輸入、拉線、**New group**（先示範沒有會讀的 device 時的說明）、Run、group、致動者與 device 的詳情、`/nav/estop` | `ui-run-group`、`ui-run-estop` |

截圖在 `work/ui/shots/`；`ui-` 開頭的直接複製到 `fw/docs/img/`。

## 畫布的圖

第 6、7、8、12 步開頭與[範例教學的 README](../example/README.md)的資料流圖不是經過 VS Code 截的，由 `canvas.sh` 產生，直接寫到 `fw/docs/img/`（`ui-canvas-stage6`、`ui-canvas-stage7`、`ui-canvas-stage8`、`ui-canvas-stage11`、`ui-canvas-stage11-group`、`ui-canvas-flow`）：

```bash
./canvas.sh              # 六張全部；也可以只做一張：./canvas.sh 07-pose-graph
```

第 12 步（控制迴圈；腳本與圖檔名仍沿用舊的編號 11）用到 device 與致動者。`s11a`、`s11b` 與 `code.py` 的 `s11a`–`s11c` 是舊第 11 步的操作（硬體參數還在 `DriveParams`、圖還沒有 sim target），2026-11-29 第 11、12 步對調並改寫之後還沒跟著更新，現在不能照原樣重跑：`code.py` 以編號找教學，第 11 步已是模擬；`s11a` 從範例專案複製的 `types/motors.hpp` 是加上 TypeAdapter 之後的版本（[sim-usability 計畫](../../../docs/plans/2026-11-27-plan-sim-usability.md) B3）。另外：基底映像裡的 fw 要是有它們的版本（`build_base.sh` 重建）。也可以不經 `canvas.sh`，以自己建置的 fw 建置範例專案，取得 `fw manifest` 與 `fw check --json graphs/nav_live.graph.yaml` 的輸出後直接執行 `node canvas.mjs <manifest.json> <check.json> 11-control-loop`（需先 `npm install --no-save playwright` 並 `npx playwright install chromium`）。

它在一次性的容器裡建置 `fw/examples/ekf_nav` 的副本，取得 `fw manifest` 與 `fw check`（畫布顯示埠與樹的介面所需），再由 `canvas.mjs` 把 `fw/editor/webview` 的真正頁面載入無介面的 Chromium，以擴充功能傳給它的同樣訊息餵入圖，截下畫布。字型與顏色是 VS Code 預設的 Light Modern；沒有 VS Code，也不需要先跑完前面的腳本。

每一張只畫該步新增的 block 與它們連到的 `ekf`、`ros`（`flow` 是完成後的整張圖，不含 `chaos`），並省略參數檔的連線；各 block 的位置寫在 `canvas.mjs` 的 `STAGES`，就是畫布存在 `<圖>.layout.json` 的那種座標。編輯器的畫布或範例專案改動後重跑一次；各步結束時 `Ekf`、`nav_ros_out` 已有的埠也在 `STAGES` 的 `hide` 裡，教學改變埠時要一起改。

## 樹的圖

第 8 步的三棵樹（`ui-tree-<樹>-control.png`、`ui-tree-<樹>-data.png`）由 `trees.mjs` 產生：同樣不經過 VS Code，把 `fw/editor/webview/tree.tsx` 的頁面載入無介面的 Chromium，餵入範例專案的樹檔，各截 Control 與 Data 兩個視圖。需要建置後的 `fw manifest`，以及一張用到這些樹的圖的 `fw check --json`（樹的埠與鍵的型別）：

```bash
node trees.mjs ../../editor manifest.json check.json ../../examples/ekf_nav/graphs/trees ../img ui-tree
```

## 腳本之間手寫的部分

教學裡「介面做不到、要自己寫」的部分由 `code.py` 代勞，腳本在對應的位置呼叫它（`code('s4a')`）：

- 教學印出完整程式碼的檔案，直接從教學的 Markdown 取出；所以教學裡的程式碼建置不過，腳本就會失敗。
- 教學只給連結的檔案，從 `fw/examples/ekf_nav` 複製。
- 教學以片段說明的修改（`Ekf.cpp`、`nav_ros.cpp`、`CMakeLists.txt`、圖檔的文字選項），依說明套用；最後比對結果與範例專案內容相同。

`s11a` 之前，第 9、10 步的文字修改要已經套用：`s09` 會呼叫 `code('s9')`；第 10 步的 `s10a`–`s10c` 要手動執行（見下）。

第 10 步的重播與離線評估不經過介面：

```bash
python3 code.py s10a && python3 code.py s10b && python3 code.py s10c
./runpw.sh s02c-first-run.tour.mjs      # 或任何一個會按 Build 的腳本；也可以在容器內 colcon build
./cx.sh 'cp out/runs/<session>/sense-*.mcap bags/drive.mcap'
./cx.sh 'timeout -s INT 25 fw launch graphs/nav_replay.graph.yaml; fw launch graphs/nav_eval.graph.yaml'
```

## 其他工具

| 檔案 | 用途 |
|---|---|
| `lib.mjs` | 腳本共用的動作：問答的回答、拖入 block、拉線、**Connect a URI...**、Build、截圖 |
| `pw.mjs` | `runpw.sh` 用的執行器：以 Playwright 提供與 DevMotion 同名的動作 |
| `cx.sh '<指令>'` | 在專案的容器內執行一行指令，環境與專案的終端機相同 |
| `put-ext.sh [editor] [viewer]` | 把剛 `npm run package` 的擴充功能放進專案的容器，不必重建映像。`fw` 本身的修改仍要重建映像，或以 [`fw/docker/package.sh`](../../docker/package.sh) 建出 `.deb`，`docker cp` 進容器後以 `dpkg -i` 安裝 |

## 已知的陷阱

- 從 VS Code 的終端機（或其中的工具）啟動時，要先清掉 `ELECTRON_RUN_AS_NODE` 與 `VSCODE_*`，否則出現「Process failed to launch」。`run.sh` 已經處理；`runpw.sh` 由 `pw.mjs` 處理。
- 設定 `window.menuStyle: custom`（在 `settings.json`）讓右鍵選單成為 DOM，腳本才點得到。
- 每次執行前會刪除 profile 的 `workspaceStorage` 與 `Backups`，否則上次留下的分割視窗會把畫布擠窄。問答會把新檔案開在旁邊一欄；之後要操作畫布時先用 `only()` 收回單欄。
- 拖到畫布邊緣會觸發自動平移；要放在框外時用 `emptySpot()` 找一個空位。
- 容器在視窗關閉後不久停止，正在執行的 `cx.sh` 會被中斷（結束碼 137）；隔幾秒再執行。
- 專案的資料夾由主機掛進容器。從主機端寫入的檔案，容器內的檔案監看不一定收得到通知；要觸發參數的熱更新時，用 `cx.sh` 在容器內寫。
- 畫布的修改先存在編輯器的文件裡，存檔前不在磁碟上。之後要從主機端（`code()`）修改同一個圖檔時，先 `save(D)`；否則編輯器保留自己未存的版本，圖檔與畫布不一致。
- 主機端剛修改圖檔後立刻按 Run，`fw launch` 偶爾以結束碼 1 結束（`s06b`、`s07b` 遇過），再按一次 Run 即可；原因尚未查明。
- 為了不干擾同一台機器上其他的 ROS 2 程式，可以在專案的 `.devcontainer/devcontainer.json` 加上 `"containerEnv": { "ROS_DOMAIN_ID": "43" }`（在 `s02a` 之後、`s02b` 之前）。

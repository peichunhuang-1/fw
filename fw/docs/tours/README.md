# 教學截圖的操作腳本

`fw/docs/tutorial.md` 第 3 章的截圖與動畫，是這裡的腳本操作 VS Code 時截下、錄下的。介面改動後用它們重做一次。

這些是撰寫教學時實際使用的腳本，保留了當時用來觀察介面的輸出（`console.log`），不是整理過的測試。它們依賴畫布上的座標與等待時間，介面改動後多半要跟著調整。自動測試在 `fw/editor/test/` 與 `fw/viewer/test/`，不在這裡。

## 需要的東西

- macOS 與 VS Code（`code` 在 PATH 上）、Docker、基底映像 `fw-humble:0.1.0`（教學 2.1 節）。
- 兩個擴充功能的安裝檔：在 `fw/editor` 與 `fw/viewer` 各執行 `npm run package`。
- Node.js 18 以上。
- 要錄影時：螢幕錄製與輔助使用的權限（`npx devmotion record --check` 會檢查），而且螢幕不能鎖定。

## 準備

```bash
./setup.sh
```

它安裝 DevMotion，建立一個獨立的 VS Code profile（預設 `/tmp/fw-tour-vsc`，不影響平常使用的 VS Code），並裝上 Dev Containers 與兩個 fw 擴充功能。

| 環境變數 | 預設 | 用途 |
|---|---|---|
| `FW_TOUR_WORK` | `./work` | 工作目錄：`ui/ws/` 是腳本建立的專案，`ui/shots/` 是截圖 |
| `FW_TOUR_PROFILE` | `/tmp/fw-tour-vsc` | VS Code 的 profile。路徑要短，否則遠端擴充功能的 socket 路徑會過長 |
| `FW_TOUR_CODE` | `/Applications/Visual Studio Code.app/Contents/MacOS/Code` | VS Code 的執行檔 |

## 執行

```bash
./run.sh t07.tour.mjs      # 以 DevMotion 錄影並截圖；影片在 recordings/
./runpw.sh t14.tour.mjs    # 只截圖，不錄影；螢幕鎖定時也能執行
```

兩種方式執行的是同一份腳本。`runpw.sh` 以 `pw.mjs` 提供同名的動作（`D.click`、`D.drag`、`D.type`……），直接經 Playwright 驅動。

腳本要依編號執行，後面的假設前面的已經完成。`t03` 之後的腳本直接開啟容器內的專案；容器在視窗關閉時停止，下一個腳本開啟時會再啟動。

| 腳本 | 內容 | 教學用到的圖 |
|---|---|---|
| `t01`–`t02` | `fw: New project` | `ui-new-project.png` |
| `t03`–`t05` | Reopen in Container、終端機建置、執行範例圖 | `ui-first-run.png` |
| `t06` | `fw: New empty graph`；以問答建立 driver `imu_sim` | `ui-wizard-ports.png`、`ui-wizard-type.png` |
| `t07` | 以問答建立 algorithm `Ekf` | `ui-wizard.gif` |
| `t08`–`t09` | 第一階段的圖：框、block、URI、連線 | `ui-canvas-stage1.png`、`ui-canvas.gif` |
| `t10`–`t11` | 其餘的 block、共享資源、behavior block | `ui-canvas-full.png` |
| `t12` | Run、詳情面板、fw recordings | `ui-run-details.png`、`ui-viewer-replay.png`、`ui-run.gif` |
| `t13` | 樹分頁的兩個視圖、綁定執行中的實例、Live | `ui-tree-control.png`、`ui-tree-data.png`、`ui-tree-live.png`、`ui-viewer-live.png` |
| `t14` | 既有的 URI 接第二個埠、`Replace block...`、`Build now` | `ui-replace-block.png` |
| `t15`–`t16` | 參數面板、崩潰清單 | `ui-params-panel.png`、`ui-crash-list.png` |
| `t17`–`t19` | 樹分頁的編輯：面板插入、調換順序、`+ input` / `+ output`、Data 視圖拉線 | — |
| `t20`–`t21` | viewer 的 Panels、曲線、`Open tree` | `ui-viewer-plot.png`、`ui-tree-replay.png` |

腳本之間有幾步是在腳本之外做的，重做時要自己補上：

- `t05` 之後、`t06` 之前：把範例專案（`fw/examples/ekf_nav`）的 `types/`、`params/`、`msg/`、`config/`、`graphs/trees/` 與各 block 的函式本體複製進 `work/ui/ws/ekf_nav`，並在容器內 `colcon build`。教學 3.3 節與 3.4 節說明這些是手寫的部分。
- `t11` 之後、`t12` 之前：依教學 3.6 節在文字模式補上選項。
- `t14` 之前：從圖檔刪去 `config://keyframe.yaml -> pg.params` 那一條連線，讓腳本在畫布上接回去。
- `t15` 之前：把 `config/chaos.yaml` 的 `crash_after_s` 設為 12；之後改回 0。
- `t17` 之前：把 `graphs/trees/patrol.tree.yaml` 複製成 `lab.tree.yaml`。

## 產生教學的圖

截圖在 `work/ui/shots/`。靜態圖直接複製或裁切後放進 `fw/docs/img/`。動畫由影片轉出，例如：

```bash
ffmpeg -i recordings/t07.mp4 -vf "setpts=PTS/4,fps=5,scale=960:-1:flags=lanczos,split[a][b];[a]palettegen=max_colors=64:stats_mode=diff[p];[b][p]paletteuse=dither=none:diff_mode=rectangle" ../img/ui-wizard.gif
```

## 已知的陷阱

- 從 VS Code 的終端機（或其中的工具）啟動時，要先清掉 `ELECTRON_RUN_AS_NODE` 與 `VSCODE_*`，否則出現「Process failed to launch」。`run.sh` 已經處理。
- 設定 `window.menuStyle: custom`（在 `settings.json`）讓右鍵選單成為 DOM，腳本才點得到。
- 每次執行前刪除 profile 的 `workspaceStorage` 與 `Backups`，否則上次留下的分割視窗會把畫布擠窄，拖放的落點跟著跑掉。
- 滑鼠是腳本送出的事件。拖到畫布邊緣會觸發自動平移；落點要選在畫布內。

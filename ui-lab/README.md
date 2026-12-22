# UI lab：讓 agent 像人一樣操作 fw 的介面

`fw/editor/test` 的測試從頁面內部送出事件（`webview/test_probe.ts`），測得到功能，卻測不到「人點下去會發生什麼」：元素被蓋住、焦點不對、找不到按鈕、看不懂訊息。這裡讓 agent 用真的滑鼠和鍵盤操作真的 VS Code，並由兩個 agent 分工：

- **fw-tester**：第一次用 fw 的使用者。只看得到畫面、自己的專案和隨 fw 安裝的文件，看不到 fw 的原始碼。朝任務前進，卡住就提問。
- **fw-mentor**：看得到原始碼。回答 tester 的問題、從原始碼找出卡住的原因，把 bug 與 UX 問題記進 findings，文件與 skill 的缺漏直接補進 `fw/docs` 與 `fw/tools/templates/claude_skill.md`。

主 session 以 `/ui-explore <任務>` 協調兩者（兩個 agent 不直接對話）。

## 組成

| 部分 | 檔案 | 做什麼 |
|---|---|---|
| 實驗室 | `lab.sh`、`inside/` | 在 `fw-dev-editor:humble` 容器裡：以發行版的方式裝 fw（`/opt/fw`，不含測試）、打包並安裝兩個擴充功能（`.vsix`）、`fw new demo`，在 Xvfb 上啟動 VS Code，開 CDP 於 `127.0.0.1:9222` |
| 操作介面 | `mcp/server.mjs`（MCP server `fw-ui-lab`，登記在根目錄的 `.mcp.json`） | 經 CDP 以真實輸入操作 VS Code，見下 |
| agent 與 skill | `claude/agents/fw-tester.md`、`fw-mentor.md`、`claude/skills/ui-explore/` | `lab.sh link` 連到 `.claude/`（`.claude/` 不進版控） |
| 任務 | `missions/*.md` | 目標、起點、完成條件、上限；只寫使用者的目標，不寫怎麼操作。`**Lab.**` 行是啟動實驗室的指令、`**Answer.**` 行是教學的答案（兩行只給主 session，不給 tester） |
| 教學的答案 | `answer.py`、`fw/examples/tutorial.yaml` | 範例專案 `tutorial` 分支上每章結束時的 commit：`lab.sh up --start` 的起點，`lab.sh compare` 比對的對象 |
| 結果 | `findings/<任務>.md` 與同名資料夾；`~/fw-ui-lab/out/trace-*.jsonl`、`shots-*/` | mentor 寫的發現與它引用的截圖（每個任務一份，重跑時覆寫，舊的留在 git 歷史）；每個動作的紀錄與截圖（只留最近幾趟） |

## MCP 工具

每個動作都是畫面上某一點的真實滑鼠或鍵盤輸入（CDP `Input` 事件，由瀏覽器自己判斷點到什麼），不對元素直接送事件：那一點最上層是什麼，點擊就給誰。

| 工具 | 回傳 |
|---|---|
| `look { area?, boxes? }` | 畫面的文字版：VS Code 與其中 webview 的無障礙樹，每個元素有 `[ref=…]`（webview 內是 `f2e12` 這種）。`area`：editor（含 webview）、webview、sidebar、panel、statusbar、quickinput、notifications、menu、dialog，或 `ref:<ref>`。`boxes` 附上螢幕坐標，給沒有 ref 的東西（例如連線）用 |
| `screenshot { area? }` | 截圖（JPEG）。只在要求時給 |
| `click`、`hover`、`drag`、`type`、`press`、`scroll`、`wait` | 文字：做了什麼、**實際點到的不是目標時點到了什麼**（包括 VS Code 的選單或清單蓋在 webview 上）、畫面上出現與消失的東西、動作期間的錯誤。加 `shot: true` 順便截圖 |
| `errors` | VS Code 與 webview 的主控台錯誤、extension host 日誌的 `[error]` 行 |
| `mark { note }` | 在紀錄裡寫一句：打算做什麼、預期什麼、看到什麼 |
| `list_files`、`read_file` | 只限 `project/…`（實驗室的專案）與 `docs/…`（`fw docs --path` 的文件） |

每次 `look` 之後 ref 仍有效，直到畫面把它換掉；動作回報裡的「changes」比對時忽略 ref 編號。

## 給人審查的截圖

agent 只在要求時才看圖，但審查報告的人需要圖。所以每個動作、每個 `mark`、每次 `screenshot` 之後，server 都另存一張小圖到 `~/fw-ui-lab/out/shots-<時間>/`（與 `trace-<時間>.jsonl` 同一個時間），檔名是它在 trace 的行號（`0053-drag.jpg`），滑鼠位置畫紅圈；trace 那一行的 `shot` 指向它。這些圖不送給 agent，不花它的 token。預設縮成 0.75 倍、JPEG 品質 45，一張約 45 KB，VS Code 的字仍可讀。

- **findings 裡的圖**：mentor 在每個 finding 的 `Screens:` 行連結一到三張（`![53: 拖放後的 block](2026-12-14-03-tutorial-b1/0053-drag.jpg)`），再執行 `node ui-lab/mcp/shots.mjs pick <findings 檔>`，把連結到的圖複製進 findings 旁的同名資料夾。這個資料夾進版控，只放被引用的圖。
- **重跑同一個任務**：覆寫同一份 `findings/<任務>.md` 與它的資料夾，不另開新檔；檔頭的 `Previous run: <commit>:<路徑>` 指向上一趟（`git show` 看得到），檔尾的 `## Previous findings` 逐條比較上一趟的發現。要保留上一趟，就在重跑前 commit。
- **整趟 run**：`node ui-lab/mcp/shots.mjs sheet [trace]`（預設最新的 trace）在 shots 資料夾寫出 `index.html`：trace 的每一行、它的圖、mark 標黃、錯誤標紅。用瀏覽器開，可以從 findings 的行號跳過去（`#L53`）。不進版控。

| 環境變數 | 預設 | 用途 |
|---|---|---|
| `LAB_SHOTS` | `1` | `0`：不存圖 |
| `LAB_SHOT_SCALE` | `0.75` | 存圖的縮放 |
| `LAB_SHOT_QUALITY` | `45` | 存圖的 JPEG 品質 |
| `LAB_KEEP_RUNS` | `5` | `out/` 保留最近幾趟的 trace 與 shots 資料夾（含這一趟）；server 啟動時刪掉更舊的 |

## 使用

準備一次（需要 `fw-dev-editor:humble` 映像，見 `fw/docker/Dockerfile.editor`；Node 18 以上）：

```bash
cd ui-lab/mcp && npm install && cd ..
./lab.sh link      # agent 與 skill 連到 .claude/；之後重新啟動 Claude Code，讓它載入 .mcp.json 的 fw-ui-lab
```

每次：

```bash
./lab.sh up              # 全新的 profile 與專案；第一次要 build fw 與擴充功能（數分鐘），之後只重 build 改過的部分
./lab.sh up --no-build   # fw 與擴充功能沒改時：跳過 build，約 15 秒
./lab.sh up --keep       # 保留上次的專案與 VS Code 狀態
./lab.sh up --start diffbot_fw@b1   # 專案是教學 B1 結束時的樣子（已 build），不是 fw new 的；B2 的任務從這裡開始
./lab.sh up --start diffbot_fw@b5 --deb orb_slam3_fw   # 專案需要的套件：依賴由 apt 安裝，fw-humble 用實驗室自己的 /opt/fw
./lab.sh up --start diffbot_fw@b5 --deb orb_slam3_fw@0.1.0-rc.2   # 指定版本；--deb 也可以是本機的 .deb 檔
./lab.sh up --host 0.3.0-rc.1       # 使用者自己的電腦，不是開發容器：只裝那一版 Release 的 fw-host；專案在 $LAB_DIR/host/projects
./lab.sh compare diffbot_fw@b2      # 實驗室的專案與 B2 的答案差在哪些檔案（不算 build 產物；YAML 比內容，不比註解與順序）
./lab.sh status | logs | down
```

`--host <版本>` 把這台機器的 Docker（`/var/run/docker.sock`）交給實驗室：fw-host 的 pull、`docker run`、刪除映像都是真的，
而能用 Docker 的程式等於能動這台機器。這個模式只裝自己的 fw-host 與 Dev Containers。也可以給本機打包的檔：
`--host fw/host/dist/fw-host.vsix`。起始時沒有 Dev Containers；**Open in Container** 裝了它之後會真的建出容器，留在這台機器上：
用完刪掉那個專案的 `vsc-<專案>-…` 容器、映像與 `vscode-state-<專案>-…` volume。第一次之前要先跑過一次一般的 `lab.sh up`（VS Code 在它的快取裡）。

`--deb <專案>[@<版本>]` 從範例專案的 GitHub Release 下載與實驗室映像同架構的 `.deb`（`release_deb.py`），以 Release 的
`SHA256SUMS` 驗證，留在 `$LAB_DIR/deb-cache/`，下次不再下載。沒寫版本時，用 fw 的 submodule 記錄的那一版（一起發布的那組）。
專案是公開的，下載不需要 token；shell 有 `GH_TOKEN`（或 `gh auth login` 過）時會帶上，只為了 GitHub 較高的
請求上限。token 不要寫進任何檔案。

然後在 Claude Code 裡：`/ui-explore 01`（或 `missions/` 裡的任一個，或直接寫一個目標）。

也可以不經 agent，直接在 Claude Code 裡呼叫 `mcp__fw-ui-lab__*` 工具自己操作。

| 環境變數 | 預設 | 用途 |
|---|---|---|
| `LAB_DIR` | `~/fw-ui-lab` | 主機上的實驗室資料夾：`work/<專案>`、`docs/`、`state/`（profile、日誌）、`out/`（動作紀錄）。要在任何 git 儲存庫之外 |
| `LAB_PROJECT` | `demo` | `fw new` 的專案名稱 |
| `LAB_CDP_PORT` | `9222` | VS Code 的 CDP 埠（容器用 host 網路） |
| `LAB_IMAGE` | `fw-dev-editor:humble` | 容器映像 |
| `LAB_CPUS` | 第 3 顆起的所有核心（`2-<n-1>`） | 容器可用的 CPU（`docker run --cpuset-cpus`）。容器有即時排程的權限（`--cap-add=SYS_NICE --ulimit rtprio=99`，與專案的開發容器相同），留下前兩顆給主機的 VS Code 與 agent |
| `LAB_PASSWD` | `1` | `0`：使用者的 uid 不加進容器的 `/etc/passwd`，如同 `docker run -u <uid>`；測查詢使用者名稱會失敗的環境 |

## 已知的限制

- 只有截圖（事後看 shots 資料夾），沒有遠端桌面可以即時看。
- 容器用 host 網路（CDP 只聽 127.0.0.1）；ROS 限在本機（`ROS_LOCALHOST_ONLY=1`）、domain 77。
- 原生對話框不在 DOM 裡，看不到也點不到；`settings.json` 已把選單、對話框、檔案對話框都設成 VS Code 自繪的版本。
- 無障礙樹裡沒有名稱的東西（例如畫布上的連線只有 `group "Edge from …"`、沒有 ref）要用 `boxes` 坐標或截圖去點。這本身也是 tester 可以回報的 ux 問題。
- 動作紀錄還不能自動轉成回歸測試；目前由 mentor 在 findings 寫出重現步驟。

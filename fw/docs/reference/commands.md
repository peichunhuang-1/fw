[fw 教學](../README.md) › 參考

# 指令

```text
fw new <name> [--path <dir>]                    建立專案
fw docs [--path]                                這個 fw 版本的文件資料夾
fw docs generate [--root <project>] [--out <dir>] [--format md|html|json|all] [--manifest <file>]
                                                以 Doxygen 產生專案型別／參數的 ROS Message Wiki（Markdown / HTML / JSON）
fw docs list [--types] [--blocks] [--subgraphs] [--trees] [--package <pkg>] [--root <project>] [--json]
                                                列出本專案、已安裝套件與官方內建型別文件索引
fw docs show <id-or-name> [--expand] [--root <project>] [--json]
                                                查看型別 Wiki 卡片（--expand 遞迴展開巢狀型別）
fw doctor [--root <project>] [--json]           檢查 ROS 2、AMENT_PREFIX_PATH、doxygen 與已發現的 fw 套件
fw completion bash|zsh                          輸出 shell 自動補全腳本
fw help [<command>]                             顯示指令說明（任何指令支援 --help / -h；版本用 --version）
fw skill [--update]                             這個 fw 版本的 Claude Code skill；--update 寫入專案
fw robots root|list|migrate [--json] [--root <project>]
                                                查看固定 robot 根目錄（~/.local/share/fw/assets/robots → /robots）、列出可用機器人或升級舊 devcontainer.json
fw robots diff [<robot>] [--json] [--root <project>]
                                                專案自己的機器人和共用的那一台是否相同，不同在哪
fw robots sync <robot> --to-shared|--from-shared [--dry-run] [--force] [--json] [--root <project>]
                                                把機器人的資料夾從專案複製到共用資料夾，或反過來
fw scaffold <name> --kind algorithm|driver|device|bt_action|bt_stateful|bt_condition
            [--input p=T[:trigger|latest|sync]] [--output p=T[:device]] [--inout p=T]
            [--resource p=T[:read|write]] [--period <n>ns|us|ms|s] [--class]
            [--emergency p=T] [--watchdog p=<n>ns|us|ms|s]
fw scaffold <Name> --kind params|type [--field <name>:bool|int|double|string[=<default>]] [--to <msg>]
fw scaffold <Name> --kind hardware [--field <name>:int|double:<unit>] [--field <name>:bool|string]
                                                演算法要的機器人硬體（FW_HARDWARE），值來自 robot://
fw scaffold <Type> --kind adapter --to <msg>    專案已有的型別的 TypeAdapter：以 <msg> 傳送
fw scaffold --spec <file | -> [--json] [--edits] [--stdin-files] [--root <project>]
                                                依 spec 產生（fw_spec 1.3）；--edits 回傳修改組而不寫磁碟
fw spec schema [--json]                         spec 能寫什麼：每種 kind 的鍵；--json 是 JSON Schema
fw spec check [--json] [--stdin-files] [--edit <file>[#<name>]] [--rename <old>=<new>]... [--root <project>]
                                                stdin 的 spec：fw scaffold 寫不寫得出來，或 --edit 檢查既有修改；不寫檔
fw spec show <file>[#<name>] [--json] [--stdin-files] [--root <project>]
                                                檔案裡的註冊讀成 spec；唯讀
fw spec list [--json] [--stdin-files] [--root <project>]
                                                專案的註冊與 struct
fw spec apply <file>[#<name>] [--json] [--stdin-files] [--edits] [--rename <old>=<new>]... [--root <project>]
                                                依 stdin 的 spec 局部改寫既有註冊或 struct，含跨檔改名
fw types [--json] [--stdin-files]               埠可用的型別與服務
fw manifest [--all] [--json]                    列出所有 block（JSON）
fw manifest --package <pkg> [--source-dir <dir>] [--install-dir <dir>] [--version <ver>]
            [--types-target <target>] [--docs-index <path>] -o <file> <lib.so>...
                                                寫出一個套件的 manifest v2（建置時由 fw_add_blocks() 呼叫）
fw packages [--json]                            列出 AMENT_PREFIX_PATH 搜尋順序、已發現的 fw 套件、被遮蔽前綴與 ABI 狀態
fw pack [--root <project>] [-o <out-dir>] [--prefix <dir>] [--version <ver>] [--no-build] [--allow-todo] [--verify]
                                                將專案匯出成可 apt-get install 的 .deb（預設安裝於 /opt/ros/$ROS_DISTRO）
fw build [--root <project>] [--workspace <dir>]  建置專案的套件（以 colcon build）
fw graph new <graph> [--ros-distro <distro>]    寫出一張空的圖
fw graph edit <graph> <operation> [<name>=<value>]...
                                                修改圖檔，和編輯器的畫布做的一樣
fw graph edit <graph> --ops <file | ->          一次做好幾個操作（JSON 陣列）：全部成功才寫檔
fw graph edit <graph> --json                    給編輯器用：內容與操作從 stdin 讀，新的內容寫到 stdout
fw graph extract <graph> --blocks <a,b,...> --name <name> [--description <text>] [--json]
                                                把幾個 block 移進子圖檔，原位放上這個子圖
fw graph operations [--json]                    列出所有操作與各自的參數
fw tree new <tree>                              寫出一個空的樹檔
fw tree edit <tree> <operation> [<name>=<value>]...
                                                修改樹檔，和樹分頁做的一樣
fw tree edit <tree> --ops <file | ->            一次做好幾個操作（JSON 陣列）：全部成功才寫檔
fw tree edit <tree> --json                      給編輯器用：內容與操作從 stdin 讀，新的內容寫到 stdout
fw tree operations [--json]                     列出所有操作與各自的參數
fw check [--json [--stdin | --stdin-files] | --explain] [--profile dev|prod] [--target real|sim] <graph>
                                                只檢查，不執行
fw check --json [--stdin-files] --tree <tree.yaml>
                                                只檢查一個樹檔
fw explain <code> [--json] | fw explain --list [--json]
                                                fw check 診斷碼（code）的成因、常見情境與最小修正範例
fw launch <graph> [-o <file>] [--no-run] [--for-install] [--profile dev|prod] [--target real|sim] [--instance <name>] [--runtime-dir <dir>]
                                                產生 launch 檔並執行
fw ps [--json]                                  列出這台機器上執行中的圖與它們的框
fw stop [<graph>] [--timeout <s>] [--no-wait]   停止執行中的圖，等同於在它的 fw launch 按 Ctrl-C
fw stats [<graph>] [--box <box>] [--json]       執行中的圖每個埠與 topic 的頻率、筆數與遺失
fw tap [<graph>]                                列出可以開 tap 的對象與目前的開關
fw tap [<graph>] --output <block.port> | --trace <tree> | --key <tree>/<key> | --resource <name>
       [--record on|off] [--publish on|off] [--period <n>ms|s]
                                                開關執行中的 tap；不修改圖檔
fw crashes [<graph>] [--json]                   框最近的崩潰
fw crashes <graph> --clear                      清除這張圖的崩潰紀錄
fw sim world [<graph>] [--instance <name>] [--timeout <s>] [--json]
                                                看執行中的模擬世界，不啟動任何東西
fw params set [--runtime-dir <dir>] [<instance>:]'config://<file>#/<key>' <value>
fw params diff | commit | discard [--runtime-dir <dir>] [--group <g>] [config://<file>]
fw params edit [--runtime-dir <dir>] config://<file>[#/<path>] <key>=<value>...
                                                把值寫進檔案，不需要有圖在執行
fw params edit --json                           給編輯器用：從 stdin 讀文字與修改
fw data backups data://<file> [--json]
fw data restore data://<file> --backup <n>
fw rec list [--graph <g>] [--since <t>] [--all] [--runtime-dir <dir>] [--json]
fw rec show <session> [--json]
fw rec topics <file.mcap>... [--json]           任何 mcap 檔裡的 topic：型別、筆數、能不能重播
fw rec mv <session> <new name>
fw rec note <session> <text>
fw rec recover <session>
fw rec rm <session> [--yes]
fw rec prune --keep <n> | --older-than <t> [--graph <g>] [--yes | --json]
fw bt import <file.xml> <dir under graphs/> [--force] [--json]
fw bt export <tree.yaml> [-o <file.xml>] [--json]
fw bt trace <file.mcap> [--block <b>] [--at <seconds>] [--json]
fw_container --graph <file> --box <name> [--autostart] [--graph-sha256 <hex>] [--profile dev|prod]
             [--target real|sim] [--instance <name>] [--runtime-dir <dir>]
             [--exit-with-parent]
                                                單獨執行一個框
```

`--profile` 決定沒有寫 `link` 的跨框連線怎麼傳：`dev`（預設）經 DDS，`prod` 經共享記憶體（[同機快速連線](../concepts/boxes-ros.md#同機快速連線)）。`fw launch` 把它寫成 launch 檔的參數 `profile` 的預設值，以 `ros2 launch <file> profile:=dev` 可以改；`fw check --profile` 另外列出每條跨框連線在該 profile 下的傳輸方式。

`--target` 決定圖在哪裡執行（[模擬](../concepts/sim.md#執行)）：`real`（預設）在實體硬體上，`sim` 在模擬世界裡，驅動圖的 `robots:` 指名的機器人。世界裡有好幾台同種機器人時，用 `--instance` 指名其中一台，它覆寫 `robots:` 那一項的 `instance`。圖有 `sim:`，或有 block 綁定到世界時，才有 sim target。不寫 `--target` 時，`fw check` 檢查 real target，圖有 sim target 時也檢查 sim target，只有其中一個 target 才有的訊息前面標 `real target:` 或 `sim target:`，兩者都有的不標。對這種圖，`fw launch` 把兩者寫成 launch 檔參數 `target` 與 `instance` 的預設值。

`fw sim world [<graph>] [--instance <name>] [--timeout <s>] [--json]` 不啟動任何東西，看看執行中的模擬世界：它的名字、模式、機器人與 `/clock`（每秒幾次、與實際時間的比值）。給了圖時，還會跑框啟動前的同一套檢查，說明圖能不能在這個世界裡執行、會驅動哪一台機器人，以及圖綁定的每個 topic 世界有沒有在發布（感測器）或訂閱（致動器）。找不到世界時，會說明它是用哪個 `ROS_DOMAIN_ID` 與 RMW 找的。都沒問題時結束碼為 0。`--json` 給編輯器的 world 節點用。

`fw ps`、`fw stop`、`fw stats`、`fw tap`、`fw crashes` 看與操作執行中的圖，和編輯器做的是同一件事。它們向 [`fw_agent`](../concepts/tools-agent.md#fw_agent) 詢問；除了讀取崩潰紀錄的 `fw crashes`，都不會為此啟動它。省略 `<graph>` 時指唯一在執行的那張圖；同時有好幾張在執行時，會列出它們並要求指名。

- `fw stop` 對啟動這張圖的 `fw launch` 送 SIGINT，等所有框停下才返回；超過 `--timeout`（預設 60 秒）還沒停，結束碼為 1，但停止仍在進行。`--no-wait` 送出後就返回。由 `ros2 launch` 或 `fw_container` 直接啟動的框，`fw stop` 不會碰，會說明它們是哪些行程。
- `fw stats` 取相隔一秒的兩次統計來算頻率；`--json` 輸出這兩次的原始內容。欄位的意義見[執行時的統計](../concepts/tools-agent.md#執行時的統計)。
- `fw tap` 只影響這一次執行：沒有寫出的開關保持原狀，圖檔不變。要每次執行都有，寫在圖檔的 `taps:`（[tap](../concepts/recording.md#tap)）。`--record on` 需要框有 `tap_record: true`；資源要用 `--period` 說明多久取樣一次。

`fw build` 在工作區執行 `colcon build --packages-select <套件>`，結束碼就是 colcon 的。工作區是專案往上最近一個有 `install/setup.bash` 的資料夾，都沒有時就是專案本身；`--workspace` 可以另外指定。建置之後仍要自己 `source install/setup.bash`，指令改不了呼叫它的 shell。

`fw graph edit` 修改圖檔，和編輯器畫布做的是同一件事：畫布的每個修改都是呼叫它。它只改操作所指的那幾行，註解和其他內容的寫法不變。

```bash
fw graph edit graphs/nav.graph.yaml add_block name=plan kind=algorithm type=planner box=main
fw graph edit graphs/nav.graph.yaml connect from=slam.pose to=plan.pose
fw graph edit graphs/nav.graph.yaml set_queue block=plan port=pose depth=4 policy=drop_oldest
fw graph edit graphs/nav.graph.yaml remove nodes=plan        # 連它的連線與 tap 一起
```

- `fw graph operations` 列出所有操作與各自的參數。清單寫成 `a,b`，對應寫成 `a=x,b=y`，連線寫成 `a.out->b.in`（在 shell 裡要加引號）。空的值（`policy=`）表示把這個設定從檔案拿掉。清單或對應裡的值本身有逗號時，要用 `--ops`。
- `--ops <檔案>`（`-` 為 stdin）讀一個 JSON 陣列：`[{"op": "connect", "from": "slam.pose", "to": "plan.pose"}, ...]`。每個操作接著前一個的結果做；有一個被拒絕，檔案就維持原樣。
- 它懂圖檔的寫法，不判斷圖合不合理：改完要執行 `fw check`。`*.subgraph.yaml` 也可以改；子圖檔沒有框，`port://<名稱>` 是它的埠。
- `fw graph extract` 寫出 `graphs/subgraphs/<name>.subgraph.yaml`，跨越邊界的每條連線都經過一個埠；哪些埠是資源或服務，從已建置的套件得知。子圖自己的埠或 probe 所指的 block 不能再往下移。
- 不會動到圖的 `.layout.json`：在畫布上，新的 block 自動排位置，改名的 block 會失去原本的位置。

`fw tree edit` 以同樣的方式修改樹檔（`*.tree.yaml`），樹分頁的每個修改都是呼叫它：

```bash
fw tree new graphs/trees/patrol.tree.yaml
fw tree edit graphs/trees/patrol.tree.yaml add_node kind=Sequence name=main          # 沒有 parent：它是根節點
fw tree edit graphs/trees/patrol.tree.yaml add_node kind=GoTo parent=main
fw tree edit graphs/trees/patrol.tree.yaml add_key section=inputs name=goal type=fw/bool mode=trigger depth=1
fw tree edit graphs/trees/patrol.tree.yaml connect node=GoTo port=goal key=goal
fw tree edit graphs/trees/patrol.tree.yaml move_node node=GoTo parent=main index=0
```

- 節點以名稱指定；沒有寫 `name:` 的節點，名稱和 `fw check` 給的相同（種類，重複時加上 `_2`、`_3`）。也可以用位置指定：`.` 是根節點，`0.2` 是它第一個子節點的第三個子節點。
- 節點和鍵擁有自己行上的註解，以及緊接在上方的註解行：移動時跟著走，刪除時一起刪除。寫成 `{ }` 的節點要加入或拿掉子節點時，先展開成多行，子節點的寫法不變。
- 改鍵的名稱時，宣告它的地方和每個用到它的節點一起改。內建節點必須有的鍵（例如 `SkipUnlessUpdated` 的 `entry`）不能拿掉，要先接到別的鍵。

`fw robots root [--json]` 顯示固定 robot 根目錄的路徑與掛載狀態（主機 `~/.local/share/fw/assets/robots`，在 dev container 裡掛載於 `/robots`，由 `fw_sim` 管理）。`fw robots list [--json]` 列出目前 `/robots` 下可用的機器人與其驗證／git 狀態，以及因為種類不認得而略過的感測器與致動器；最後是專案自己的機器人（`robots/<name>/`）和共用的是否相同。`fw robots migrate` 將舊專案的 `.devcontainer/devcontainer.json` 更新為固定根目錄掛載，Rebuild Container 後生效；fw 0.3 寫的唯讀掛載也改成可寫，`fw robots sync` 才寫得進去（[模擬](../concepts/sim.md#機器人與世界)）。

`fw robots diff` 與 `fw robots sync` 的 `<robot>` 是機器人的名字，或它在專案裡的資料夾（`robots/rover`）；不寫就是專案的每一台。怎樣算同一台見[模擬](../concepts/sim.md#兩邊是同一台機器人)。

- `fw robots diff` 列出每一處不同的路徑，和專案、共用各自的值，再列出不完全相同的檔案（mesh、註解）。全部相同時結束碼是 0；有一台不同、還沒共用或比不了時是 1。
- `fw robots sync` 複製整個資料夾，不碰 `.git`、`.gitattributes` 與 `.gitignore`，也不刪檔案；目標多出來的檔案只列出來。`--dry-run` 只列出會寫哪些檔案。
- 會蓋掉的內容沒有 commit、也不是之前同步寫的，就不做，並列出是哪些檔案；`--force` 照樣蓋過去。
- `--to-shared` 時共用資料夾還沒有這台，就建立它，並成為一個 git repository；已經有時，改動留在那裡，由你在 fw sim 裡 commit。已經開著的世界要在 fw sim 裡 Reload 這台機器人。大型的 mesh 要放 Git LFS 時，第一次改用 fw sim 的 Import。

`fw spec` 與 `fw scaffold --spec` 讀寫 spec：以 JSON 描述 `fw scaffold` 要產生的東西（fw_spec 1.3）。旗標能說的它都能說，旗標說不了的 handler 與選項它也能說；編輯器與 Claude Code 都用它，完整的寫法見 [spec](spec.md)。讀的時候很嚴格：不認得的鍵、用在別的 kind 的鍵都是錯誤，不會默默略過。`fw spec schema` 列出每種 kind 的鍵；`--json` 輸出 JSON Schema。`fw spec check` 從 stdin 讀一份 spec（加 `--stdin-files` 時讀 `{"spec": {...}, "files": {<路徑>: <內容>}}`），說明 `fw scaffold --spec` 會不會寫它：會的話列出 fw 讀到的 spec 與它推導出的東西（形式、是不是致動者、要寫的檔與其完整預覽 `files`、需要的 ROS 套件、每個函式的簽名、class 每個 handler 對每個埠可以勾的格，以及 block 建置後在 manifest 裡的那一筆）；不會的話指出第一個問題在 spec 的哪裡（JSON pointer）與原因。會寫出 `TODO_` 的地方（沒給的角色、存取方式或型別、沒有東西啟動的 function、fw 叫不出名字的型別），以及找不到標頭的型別寫法、`fw types` 沒列出的 `.msg`，只給 warning，`fw scaffold --spec` 仍會寫檔。它不寫任何檔，有錯誤時結束碼為 1。`fw scaffold --spec` 加 `--json` 時改輸出 `{"wrote": [...], "added": [...], "left": [...]}`。

`fw spec show` 把檔案裡的每個註冊讀成 spec，並附上每個部分在檔案中的行與欄。讀不懂的會說明原因：專案自己的巨集、被 `#if` 包住，或是 spec 沒有地方放的寫法。`fw spec list` 列出專案的每個註冊與 struct：種類、名稱、檔案與行，block 是否已建置，以及 show 讀不讀得懂。兩者都只讀不寫；`--stdin-files` 從 stdin 讀 `{"files": {<路徑>: <內容>}}`，也就是編輯器還沒存檔的內容。`fw spec apply` 從 stdin 讀修改後的 spec，只改寫註冊中不同的部分，處理函式的本體不動（[fw spec apply](spec.md#fw-spec-apply)）。

`fw docs`（或 `fw docs --path`）印出隨這個 fw 版本安裝的文件資料夾（`share/fw/docs`；英文版在 `en/`），環境變數 `FW_DOCS_DIR` 可以覆寫。`fw new` 產生的 Claude Code skill（`.claude/skills/fw/SKILL.md`）從這裡讀取文件，因此內容永遠與專案建置所用的框架版本一致。`fw docs generate` 以 Doxygen XML 融合 `FW_REGISTER_TYPE`、`FW_PARAMS`、`FW_HARDWARE`、`FW_ENUM` 與已建置的 manifest，將專案 `types/` 與 `params/` 產生為 ROS Message Wiki 風格的 Markdown、離線可搜尋 HTML 與 `docs_index.json`（預設輸出於 `.fw/docs`）；文件裡的 block、子圖與樹來自套件的 manifest（預設是安裝後的那一份，可用 `--manifest` 指定；`fw_add_blocks()` 用的是這次建置的）。`fw docs list` 與 `fw docs show <id-or-name> [--expand]` 依序搜尋本專案、`AMENT_PREFIX_PATH` 下各套件的 `share/<pkg>/docs/docs_index.json` 與官方內建型別文件（`share/fw/docs/api/`），並支援 `--json` 供 AI Agent 與工具查詢。

`fw doctor [--json]` 一鍵檢查 `ROS_DISTRO`、RMW 與 `ROS_DOMAIN_ID`（[RMW](../concepts/boxes-ros.md#rmw)）、`AMENT_PREFIX_PATH` 順序、`doxygen` 是否可用、文件路徑與 `fw` 套件索引。`fw packages [--json]` 列出 `AMENT_PREFIX_PATH` 的 overlay 優先序、每個已發現的 `fw` 套件版本、ABI 相容狀態與被遮蔽（shadowed）的較低優先序套件。`fw pack` 以 Release 模式乾淨建置（同時編譯的工作數為 CPU 核心數，可用環境變數 `CMAKE_BUILD_PARALLEL_LEVEL` 覆寫，記憶體不足時調低）並封裝專案為可重現的 `.deb`（`ros-<distro>-<pkg-kebab>_<ver>_<arch>.deb`，預設安裝至 `/opt/ros/<distro>`），自動包含標頭、`<pkg>::types` 函式庫、外掛庫、子圖、行為樹、根圖與 launch 檔、唯讀預設 `config/` 及 Doxygen 文件；`graphs/` 下的檔案用到的其他已安裝 fw 套件（`pkg://`、block 型別、URI 前綴）不在 `package.xml` 的相依中時，於建置前停下並列出（[.deb 套件的相依](../concepts/versioning.md#deb-套件的相依)）；獨立執行已安裝套件時可透過 `FW_RUNTIME_DIR`、`--runtime-dir` 或 launch 參數 `runtime_dir:=` 指定可寫執行期目錄（預設 `${XDG_DATA_HOME:-$HOME/.local/share}/fw/<pkg>`），避免寫入唯讀安裝目錄。`fw completion bash|zsh` 輸出自動補全腳本（`/opt/fw/setup.bash` 於互動式 bash 會自動載入）。它補全指令、子指令與選項，其餘的位置補全檔名。所有指令皆支援 `--help` / `-h` 與 `fw help <command>`（結束碼 0）；參數寫錯時，第一行說明錯在哪裡，接著是該指令的用法（結束碼 2）。

`fw params edit config://<file> <key>=<value>...` 把值寫進 `config/` 的檔案，不需要有圖在執行；圖正在執行時用 `fw params set`。鍵可以是路徑（`left/kp`），值是 YAML（`limits=[1, 2]`），`<key>=` 後面留空就把這個鍵從檔案拿掉。註解會保留，沒有的檔案或鍵會建立。它不知道讀這個檔案的結構，所以寫錯的名稱或超出 `RANGE` 的值由 `fw check` 找出。

`fw data backups` 加 `--json`，以程式可讀的形式列出每份備份；`fw rec prune` 加 `--json`，列出會刪除的 session，不會真的刪除，所以不能和 `--yes` 一起用。

`fw skill` 印出這個 fw 版本的 skill；`fw skill --update` 將它寫入專案的 `.claude/skills/fw/SKILL.md`，取代較舊的 fw 所寫入的版本，內容相同時不作變更。升級 fw 後執行一次即可。這個檔案由 fw 管理，`--update` 會覆寫手動的修改；專案自己要給 Claude Code 的說明請寫在 `CLAUDE.md`。

給工具用的選項：
- `fw check --json` 是編輯器讀的格式。`--stdin` 從 stdin 讀圖檔未存檔的內容；`--stdin-files` 讀 `{"graph": <內容>, "files": {"trees/nav.tree.yaml": <內容>}}`，連同未存檔的樹檔；`--tree` 只檢查一個樹檔與它的 SubTree。這時仍要給檔案的路徑，fw 用它找專案的根目錄。
- 每筆診斷的 `targets` 是檢查出它的 target（`["real"]`、`["sim"]` 或兩者；兩個 target 都檢查時，只有一個才有的訊息不再加 `real target:`／`sim target:` 前綴），最外層的 `targets_checked` 是檢查了的 target。每筆診斷的 `code` 是穩定的診斷碼；有說明的碼另附 `cause`（成因）與 `suggestion`（最小修正範例），`fw explain <code>` 另列常見情境（`fw explain --list` 列出全部）。不加 `--json` 時，`fw check --explain` 在訊息之後逐條附上成因與修正方式，並註明子圖實例與本次檢查的 target。圖放了子圖（`*.subgraph.yaml`）時，結果的 `subgraphs` 列出每個實例的名稱、所在 box、檔案與展平後的接腳，以及 `config`：最外層的實例為 `{overrides, files}`，`overrides` 是 config 接腳連接的覆寫檔 URI（未連接為 `null`），`files` 的每一項是實例讀取的一個 config 檔：`key`（覆寫檔中的鍵）、`uri`、`default_path`（預設檔的路徑）、`read_only`（預設來自已安裝的 package）與 `overridden_keys`（覆寫檔設定了的鍵，JSON Pointer）；巢狀實例為 `null`（[圖檔](graph-file.md)）；關於子圖內部 block 的診斷另有 `instance_path`（如 `["left_ctrl"]`）、`subgraph`、`subgraph_file` 與 `inner_name`，行號指向母圖中該實例那一行；子圖檔本身的錯誤以 `file` 標出該檔（相對 `graphs/`）。最外層的 `sub_files` 依圖的 `sha256` 採用的順序列出讀到的每個子圖檔（`file`、其文字的 `sha256`）：圖的 `sha256` 是圖檔文字後接每一項的 `\n<file>\n<sha256>` 的 SHA-256，編輯器以自己的文字算出同一個值，判斷正在跑的是不是這份文字。最外層的 `connections` 列出解析後的每條跨框連線：`from` 與 `to`（展平後的名稱，`block.port`）、`from_box`、`to_box`、`link`（連線上寫的，否則為 `null`）、`reliability`、`depth`、`latest`（接到 `latest` 輸入）、`override`（圖中的 `qos:`，為 `{reliability, depth}`，沒寫的欄位為 `null`；沒寫則為 `null`）、`stream`（輸出的 `STREAM(n)`，否則為 `null`）與 `job`（`mode: job` 的圖，每條連線都是 reliable）（[跨框連線](../concepts/boxes-ros.md#跨框連線)）。
- `fw manifest --package` 由 CMake 的 `fw_add_blocks()` 在建置時呼叫，寫出套件的 manifest。`subgraphs` 列出套件安裝的子圖檔（`pkg://<pkg>/<路徑>`）；`subgraph_interfaces` 依檔案寫法列出每個子圖的介面：`description`、內部 block（名稱 → `<種類>: <型別>`）與 `ports`（種類 → 埠 → 它所指的內部 `block.port`）。無法以子圖讀取的檔案只列在 `subgraphs`。`libraries` 的每一項列出它註冊的 `blocks` 與檔案檢查函式 `validators`；執行時，圖用到的每個 block 與每個 `validate:` 所在的函式庫都會載入。
- `fw_container --graph-sha256` 由 `fw launch` 寫進 launch 檔：圖檔和產生 launch 檔時不同時，框不啟動，以免之後才加進圖的框默默沒有執行。
- `fw_container --exit-with-parent` 也由 `fw launch` 寫進 launch 檔：啟動框的行程沒有停下框就結束時（`ros2 launch` 被強制結束，或 SIGTERM 直接送給它而不是 `fw launch`），框會像收到 SIGTERM 一樣依序停下，不會自己繼續執行。手動啟動而沒有這個選項時，框會比啟動它的行程活得久。
- `fw_container` 讓記憶體配置器在每個 heap 保留最多 24 MB 已釋放的記憶體，經 DDS 送出的大訊息才不必每次都向系統重新要記憶體。要自己決定時，設定環境變數 `MALLOC_TRIM_THRESHOLD_`、`MALLOC_MMAP_THRESHOLD_`、`MALLOC_TOP_PAD_`、`MALLOC_MMAP_MAX_` 之一，或在 `GLIBC_TUNABLES` 裡設定 `glibc.malloc.*`，`fw_container` 就不改任何一項。

`fw scaffold`、`fw types`、`fw skill --update`、`fw robots`、`fw params`、`fw data` 與 `fw rec`（`topics` 除外，它只讀指定的檔案）都接受 `--root <project>`，指定專案的根目錄；未指定時取目前資料夾往上第一個含有 `package.xml` 的資料夾。`fw params diff | commit | discard` 的 URI 可以加上 `#/<路徑>` 只處理檔案的一部分。不帶參數執行 `fw` 會列出所有指令，`fw rec` 會列出它的子指令。

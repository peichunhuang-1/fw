[fw 教學](../README.md) › 參考

# 指令

```text
fw new <name> [--path <dir>]                    建立專案
fw docs [--path]                                這個 fw 版本的文件資料夾
fw skill [--update]                             這個 fw 版本的 Claude Code skill；--update 寫入專案
fw scaffold <name> --kind algorithm|driver|device|bt_action|bt_stateful|bt_condition
            [--input p=T[:trigger|latest|sync]] [--output p=T[:device]] [--inout p=T]
            [--resource p=T[:read|write]] [--period <n>ns|us|ms|s] [--class]
            [--emergency p=T] [--watchdog p=<n>ns|us|ms|s]
fw scaffold <Name> --kind params|type [--field <name>:bool|int|double|string[=<default>]]
fw types [--json]                               埠可用的型別
fw manifest                                     列出所有 block（JSON）
fw check [--json] [--profile dev|prod] <graph>  只檢查，不執行
fw launch <graph> [-o <file>] [--no-run] [--profile dev|prod]   產生 launch 檔並執行
fw params set 'config://<file>#/<key>' <value>
fw params diff | commit | discard [--group <g>] [config://<file>]
fw data backups data://<file>
fw data restore data://<file> --backup <n>
fw rec list [--graph <g>] [--since <t>] [--json]
fw rec show <session> [--json]
fw rec note <session> <text>
fw rec recover <session>
fw rec rm <session> [--yes]
fw rec prune --keep <n> | --older-than <t> [--graph <g>] [--yes]
fw bt import <file.xml> <dir under graphs/> [--force] [--json]
fw bt export <tree.yaml> [-o <file.xml>] [--json]
fw bt trace <file.mcap> [--block <b>] [--at <seconds>] [--json]
fw_container --graph <file> --box <name> [--autostart] [--profile dev|prod]   單獨執行一個框
```

`--profile` 決定沒有寫 `link` 的跨框連線怎麼傳：`dev`（預設）經 DDS，`prod` 經共享記憶體（[同機快速連線](../concepts/boxes-ros.md#同機快速連線)）。`fw launch` 把它寫成 launch 檔的參數 `profile` 的預設值，以 `ros2 launch <file> profile:=dev` 可以改；`fw check --profile` 另外列出每條跨框連線在該 profile 下的傳輸方式。

`fw docs` 印出隨這個 fw 版本安裝的文件資料夾（`share/fw/docs`；英文版在 `en/`），環境變數 `FW_DOCS_DIR` 可以覆寫。`fw new` 產生的 Claude Code skill（`.claude/skills/fw/SKILL.md`）從這裡讀取文件，因此內容永遠與專案建置所用的框架版本一致。

`fw skill` 印出這個 fw 版本的 skill；`fw skill --update` 將它寫入專案的 `.claude/skills/fw/SKILL.md`，取代較舊的 fw 所寫入的版本，內容相同時不作變更。升級 fw 後執行一次即可。這個檔案由 fw 管理，`--update` 會覆寫手動的修改；專案自己要給 Claude Code 的說明請寫在 `CLAUDE.md`。

`fw scaffold`、`fw types`、`fw skill --update`、`fw params`、`fw data` 與 `fw rec` 都接受 `--root <project>`，指定專案的根目錄；未指定時取目前資料夾往上第一個含有 `package.xml` 的資料夾。`fw params diff | commit | discard` 的 URI 可以加上 `#/<路徑>` 只處理檔案的一部分。不帶參數執行 `fw` 或 `fw rec` 會列出完整的用法。

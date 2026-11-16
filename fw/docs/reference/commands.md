[fw 教學](../README.md) › 參考

# 指令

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

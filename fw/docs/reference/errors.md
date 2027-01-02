[fw 教學](../README.md) › 參考

# 錯誤訊息

**編譯時。** 編譯器的輸出通常很長，原因位於以 `fw:` 開頭的那一行。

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
| `with two or more ON_SYNC, a SYNC_TIMEOUT comes right after the ON_SYNC whose ports it is for` | 有[幾組 sync](../concepts/algorithm-class.md#幾組-sync) 時，把 `SYNC_TIMEOUT` 移到它所等的 `ON_SYNC` 後面 |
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
| `a tile must have value semantics` / ``FW_TILE_TYPE: member `x` is not a tile type`` / `FW_TILE_TYPE must list every member ...` | tile 型別含有指向可變資料的指標、沒有宣告，或漏列成員（[tile 型別](../concepts/tiled-map.md#tile-型別)） |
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
| `link applies to connections between boxes` | `link` 寫在框內的連線、呼叫連線或 URI 上 |
| `... through one subscription, so they travel alike; write the same link on both` | 同一個輸出接到同一個框的幾個輸入時共用一個訂閱，`link` 要寫成一樣（或都不寫） |
| `the boxes run with different profiles (fw_container --profile)` | 同一次執行的框用了不同的 profile；接收的 block 為 error |
| `no room for ... bytes of shared memory` | `/dev/shm` 不夠。configure 時框不會啟動；執行中則是該筆訊息遺失，或落後的接收端失去最舊的幾筆。容器加上 `--ipc=host`（`fw new` 的開發容器已有）或 `--shm-size`，或把該連線寫成 `link: ros` |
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
| `'x' (...): ON_EOS is never called: ...` | 訊息列出的等待鏈接到永不結束的來源（[生命週期回呼與資料結束](../concepts/algorithm-class.md#生命週期回呼與資料結束)） |

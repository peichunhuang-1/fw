# 附錄 A–D：API、圖描述檔的鍵、載入時檢查、實作約定

> fw 框架計畫 · [目錄](README.md)

## 附錄 A：註冊 API 速查

**註冊巨集**

| 巨集 | 用途 | 章節 |
|---|---|---|
| `FW_REGISTER_ALGORITHM(fn, ...)` | 純函式 block | §4.1 |
| `FW_REGISTER_ALGORITHM_CLASS(Cls, ...)` | 有狀態 block（`operator()` 或 `ON` 指定的成員函式） | §4.1 |
| `FW_REGISTER_DRIVER(run, PARAMS(T), OUTPUTS(...))` | 主動式 driver | §4.7 |
| `FW_REGISTER_MCAP_DRIVER(name, OUTPUTS(...))` | mcap 重播固定埠模板 | §4.7 |
| `FW_REGISTER_ROS_INPUT(name, OUTPUTS(...))` / `FW_REGISTER_ROS_OUTPUT(name, INPUTS(...))` | 既有 ROS topic 固定埠模板（接收 / 送出） | §4.7 §4.12 |
| `FW_REGISTER_TF_OUTPUT(name, INPUTS(...))` | TF 輸出固定埠模板 | §4.12 |
| `FW_REGISTER_ROS_SERVICE_IN(name, SrvType [, &on_error])` / `FW_REGISTER_ROS_SERVICE_OUT(name, SrvType)` | ROS service 接入呼叫連線 | §4.7 |
| `FW_COW_TYPE(T, 成員...)` | 宣告 COW 型別：依宣告順序列出全部成員，成員只能是 `fw::TiledMap`、COW 型別或 trivially copyable（編譯期檢查） | §4.4 |
| `FW_REGISTER_TYPE(T, "pkg/Name" [, RosMsg \| VIEW(RosMsg, &fn)])` | 非 `.msg` 型別的穩定型別 ID；第三個參數宣告其 `.msg` 形式（需 `rclcpp::TypeAdapter<T, RosMsg>` 特化），或供 tap 使用的單向檢視 | §4.5 §4.10 |
| `FW_PARAMS(T, GROUP(...), FIELD(...), ...)` | 參數結構（同時給型別 ID；用於全域命名空間） | §4.8 |
| `FW_REGISTER_FS_PLUGIN(Cls, PREFIX("x"), OUTPUTS(...), ON_CONFIGURE(&Cls::fn), ...)` | filesystem plugin（`x://` → `<專案根目錄>/x/`）；回呼為 `void fn(fw::PluginContext&)` | §4.8 |
| `FW_REGISTER_BT_ACTION(fn, ...)` / `FW_REGISTER_BT_ACTION_CLASS(Cls, ...)` | 行為樹的 action（SyncAction 用 `ON_TICK`；StatefulAction 用 `ON_START` / `ON_RUNNING` / `ON_HALTED`），只能放進樹（M8 S1） | §4.13 |
| `FW_REGISTER_BT_CONDITION(fn, ...)` / `FW_REGISTER_BT_CONDITION_CLASS(Cls, ...)` | 行為樹的 condition，只能回傳 SUCCESS / FAILURE（M8 S1） | §4.13 |
| `FW_ENUM(T, "pkg/Name", 名稱...)` | enum class 的型別 ID 與名稱對照表（最多 24 個名稱，名稱與值皆不可重複），供樹檔的 `Switch` case、`SetBlackboard` 與 `init` 以名稱寫常值（M8 S1） | §4.13 |

**註冊巨集內的子句**

| 子句 | 意義 | 章節 |
|---|---|---|
| `INPUTS((name, T, trigger / latest / sync, ...))` | 輸入埠 | §4.3 |
| `OUTPUTS((name, T [, STREAM(n)] [, GUARANTEED]))` | 輸出埠；`STREAM(n)` 逐筆資料流；`GUARANTEED`（只限 plugin）configure 完成時必定有值 | §4.3 §4.8 |
| `PARAMS(T)` | driver 的參數埠 `params`（latest，`T` 為 `FW_PARAMS` 結構）；algorithm 以型別為 `FW_PARAMS` 結構的 latest 輸入接收參數 | §4.7 §4.8 |
| `PREFIX("x")` | plugin 的 URI 前綴（即資料夾名稱；小寫字母、數字、`_`，`bags` 為內建） | §4.8 |
| `ONE_INSTANCE` / plugin 的 `PARAMS(T)` | plugin 全系統一份（依實際路徑）/ plugin 的參數埠 `params` | §4.8 |
| `ON((name, T, trigger), &Cls::fn [, MAX_WAIT(t)] [, USES(...)] [, EMITS(...)])` | trigger 埠的處理函式 | §4.1 |
| `ON_SYNC(((name, T), ...), &Cls::fn [, MAX_WAIT(t)] [, USES(...)] [, EMITS(...)])` | 一組 sync 埠的處理函式 | §4.1 §4.3 |
| `USES(name, ...)` / `EMITS(name, ...)` | 處理函式用到的 latest 埠、資源、呼叫埠 / 可能送出的輸出 | §4.1 |
| `ON_EOS(&Cls::fn [, USES] [, EMITS])`、`ON_CONFIGURE` / `ON_ACTIVATE` / `ON_DEACTIVATE` / `ON_CLEANUP(&Cls::fn [, USES(資源)])` | 生命週期回呼 | §4.1 §5 |
| `ON_PERIOD(t, &Cls::fn [, catchup] [, USES] [, EMITS])` / `PERIOD(t [, catchup])` | 定時處理函式 / 只有定時觸發的 block | §4.1 §4.3 |
| `SYNC_TIMEOUT(t, &Cls::fn [, USES] [, EMITS])` | `sync` 逾時處理函式 | §4.3 |
| `ON_TICK(&Cls::fn [, USES] [, EMITS])`、`ON_START` / `ON_RUNNING(&Cls::fn [, USES] [, EMITS])`、`ON_HALTED(&Cls::fn [, USES（輸入須為 fw::Optional）] [, EMITS])` | BT algorithm 的處理函式；輸入只能是 `latest` 或 `inout`（M8 S1） | §4.13 |
| `CALLS((name, Srv [, MAX_INFLIGHT(n)] [, TIMEOUT(t)]), &Cls::on_reply [, USES] [, EMITS])` | 呼叫者 | §4.3 |
| `SERVES((name, Srv), &Cls::serve [, USES] [, EMITS])` | 提供者 | §4.3 |
| `RESOURCES((name, T, read / write [, NONBLOCKING]))` | 共享資源；`fw::File` 用 `read` / `read_write` | §4.4 |
| 埠選項 `INIT(v)`、`QUEUE(n, drop_oldest / drop_newest)`、`MAX_WAIT(t / fw::unbounded)` | 初值、佇列、容許等待時間 | §4.3 |
| `OPTIONS(FW_REENTRANT, THREADS(n), RESTART_PROCESS, SYNC_EXACT, SYNC_SLOP(t), MAX_WAIT(t))` | block 層級選項 | §4.1 §4.3 |
| `GROUP(name, PERSIST(ask / never) [, APPLY(immediate)], FIELD(...))`、`FIELD(x [, DEFAULT(v)] [, RANGE(lo, hi)] [, DESC("...")] [, KEY("yaml_key")])` | 參數群組與欄位（`RANGE` 對清單逐元素檢查；不在 `GROUP` 內的欄位屬預設群組） | §4.8 |

**執行期型別與介面**

| 名稱 | 用途 | 章節 |
|---|---|---|
| `Msg<T>` | 信封（時間戳記 `stamp()`），持有 / 轉送零複製 | §4.2 §4.3 |
| `fw::Optional<T>&`（輸出）、`fw::Optional<const T&>` / `fw::Optional<Msg<T>>`（latest 輸入） | 可選輸出、無值輸入 | §4.1 §4.3 |
| `fw::Read<T>`、`fw::Write<T>`、`fw::Optional<fw::Read<T>>` | `fw::Shared<T>` 存取 | §4.4 |
| `fw::TiledMap<Key, Tile, Hash>`（`find`、`edit` → `fw::TileRef<Tile>`、`erase`、`size`、`for_each`、`for_each_changed`） | copy-on-write 切塊容器，快照與 `versioned` 資源共用 | §4.4 |
| `fw::File`（`path()`、`uri()`；`fw::Mmap<T>` 延後）、`FW_REGISTER_FILE_VALIDATOR(name, fn)`、`fw_save` / `fw_load`（`store:`） | 檔案資源 | §4.4 |
| `fw::Reply<Srv>`（`ok()`、`status()`、`request()`、`response()`、`error()`）、`fw::Responder<Srv>`（`reply()`、`fail()`，可移動、不可複製）、`fw::WriteFile<T>` | 呼叫連線、寫入確認 | §4.3 §4.8 |
| `fw::TfBuffer`（`lookup(target, source, time)`） | `tf_buffer` 的輸出 | §4.7 |
| `fw::DriverContext`：`ok()`、`sleep_for(d)`、`sleep_period(period)`（固定頻率的迴圈）、`emit()`、`eos()`、`params<T>()`（回傳 `Msg<T>` 快照） | driver | §4.7 §4.8 |
| `fw::PluginContext`：`uri()`、`path()`、`fragment()`、`root()`、`target()`、`emit()`、`report()`、`warn()`、`wrote()`、`now()`、`params<T>()`、`keep()` | filesystem plugin 的回呼 | §4.8 |
| `fw::WorkingSet<Key, Tile, Hash>`（`find`、`state`、`size`、`for_each`、`for_each_changed`）、`fw::WorkingSetLoader<Key, Tile, Hash>`（`start`、`want`、`apply`、`erase`、`flush`、`stop`、`stats`） | disk–RAM 工作集 | §4.8 |
| `fw::Context& ctx`（處理函式的第一個參數，選用）：`call()`、`report()`、`threads()`；`fw::parallel_for` | block 執行期 | §4.1 §4.3 §5 |
| `fw::bt::Status`（`SUCCESS`、`FAILURE`、`RUNNING`）、`fw::InOut<T>`（只限 BT algorithm 的讀改寫埠） | 行為樹（M8 S1） | §4.13 |
| `fw::BtStatus`（behavior block 的 `status` 輸出）、`fw::BtTrace`、`fw::BtTreeInfo`（`fw/bt_msgs.hpp`，.msg 形式在 `fw_msgs`）；`Container::set_trace_tap(block, record, publish)`、`set_key_tap("block/key", record, publish)`；`BoxStats::trees` | 行為樹（M8 S4） | §4.13 |
| 生命週期回呼（以 `ON_CONFIGURE` 等宣告，不依名稱偵測） | 可 `USES` 資源與 latest 埠（非保證初值來源須為 `fw::Optional`）；`ON_EOS` 另可 `EMITS` | §4.1 §4.8 §5 |

## 附錄 B：圖描述檔中已出現的鍵

格式為 YAML（M3 定案）：頂層必填 `version`，版本不認得即載入錯誤；**不認得的鍵一律為載入錯誤**並標出行列號（打錯字的鍵不會被悄悄忽略）；尚無執行者的鍵（M4 的資源）寫了即報錯並註明支援的里程碑；`on_crash: restart` 由 `fw_container` 外層執行（M4 S8）。以下為設計中已用到的內容：

寫法（M3 定案）：

```yaml
version: 1                 # 必填
ros_distro: humble         # 必填；與 fw_container 建置時的發行版不同即錯誤
boxes:                     # 必填，至少一個框
  slam:
    workers: 6
    stop_timeout: 60s
    blocks:                # block 實例名稱整張圖唯一
      cam:   { driver: stereo_camera }
      gate:  { algorithm: fw/Gate, init: { when: true } }   # init: 只限內建 block 的 latest `when` 埠（§4.6）
      near:  { algorithm: fw/Compare, op: lt }              # op: 只限 fw/Compare，lt / le / gt / ge / eq / ne（§4.6）
      orb_l: { algorithm: orb_extract, threads: 2,
               queue: { image: 1 },                      # 只改深度，策略沿用程式碼宣告（未宣告為 drop_oldest）
               max_wait: { image: 50ms } }
      lba:   { algorithm: local_ba, queue: { window: { depth: 1, policy: drop_newest } } }
      scan:  { ros: scan_in, topics: { scan: /scan } }   # 字串為簡寫，只綁定 topic
      odom:  { ros: odom_out, topics: { odom: { topic: /odom, stamp: message,
                                               qos: { reliability: best_effort, depth: 5 } } } }
      init:  { ros: initialize_in, service: { name: /localization/initialize, timeout: 2s } }
edges:
  - cam.left -> orb_l.image
  - match.frame -> [tracking.frame, preint.frame]
  - { from: tracking.pose, to: ros.pose, qos: { reliability: reliable, depth: 10 } }   # 跨框 QoS 覆寫
taps:
  - { output: orb_l.features, record: true, publish: false }
```

- 時間一律帶單位（`ns`、`us`、`ms`、`s`、`m`、`h`），只寫數字為錯誤
- 錯誤一次全部列出，每則附檔名與行列號（拼錯的鍵附「did you mean」提示，不自動更正）；解析無誤後才做附錄 C 的載入時檢查
- 來源為 URI 的連線（`config://...`）、`resources` 隨 M4，`file` 隨 M3 的 mcap driver；在此之前寫了即報錯並註明。參數一律以連線接到參數埠（§4.8），block 實例沒有 `params` 鍵

| 層級 | 鍵 | 章節 |
|---|---|---|
| 圖 | `version`、`ros_distro`、`use_sim_time`、`mode: service / job`、`cores`（目標機器核心數） | §4.3 §4.7 |
| 行程框 | `blocks`、`workers`、`priority`（`nice` 或 `realtime` / `cpus` / `lock_memory`，§5）、`stop_timeout`、`eos_timeout`、`connect_timeout`、`tap_record`（`true` / `false`，§6 M9 R2）、`tap_queue`、`stats_window`、`detection_min_samples`、`on_crash: report / restart`、`restart_backoff`、`max_restarts`、`restart_window` | §4.3 §5 |
| block 實例 | 種類鍵 `algorithm` / `driver` / `tree`（behavior block 的樹檔路徑，相對於 `graphs/`，§4.13）/ `ros`（ROS 邊界 block：ROS 輸入 / 輸出、`tf_in` / `tf_out`、`ros_service_in` / `out`）/ `transport`，須與註冊的種類一致、`topics` / `service`（外部名稱；ROS 邊界埠另有 `stamp`、`qos`、`static`（`tf_out`）；`ros_service_in` 的 `service` 另有 `timeout`（必填）、`max_inflight`）、`file`（mcap driver 的資料 URI）、`threads`、佇列深度、`MAX_WAIT`、`on_error: report / restart / stop_box`、`restart_backoff`、`max_restarts`、`restart_window`、`input_timeout`（逐埠）、`init`（內建 block 的 `when` 埠）、`op`（`fw/Compare`）| §4.3 §5 §4.6 |
| 資源 | `type`、`policy: writer_pref / versioned`、`max_retained_tiles`（只限 `versioned`）、`store`；`fw::File`：`plugin`（`data://` URI，`/` 結尾為資料夾）、`create_if_missing`、`backup_on_open`、`keep`（`backup_on_open` 時必填）、`after_crash: use_as_is / restore_last_clean`、`copy_on_open`、`validate` | §4.4 |
| 連線 | 端點、URI 來源與終點（URI 接 URI 只限參數來源接 plugin 的 `params`）、跨框 QoS 覆寫、`link: shm / ros`（只限跨框連線）、`queue`（只限終點為 URI 寫入埠） | §4.3 §4.8 |
| 其他 | `taps`（`output`、`resource`（須設 `period`）、`trace`（behavior block，可設 `checkpoint`，預設 3 s）或 `key`（`block/鍵`）擇一，`record`、`publish`）；`expose`（transport 對外名稱）屬於未實作的 transport（§8），解析器不認得它，block 的 `transport` 鍵則回報 `not implemented yet`；最上層寫 `resources` 是錯誤，訊息指出資源宣告在框內 | §4.10 §4.12 §4.13 |
| 樹檔（`graphs/trees/*.tree.yaml`，鍵名 M8 定案，M8 S2 解析） | `version`、`inputs`（`type`、`mode: trigger / latest / sync / wake`、trigger / wake 必填 `queue`、`init`）、`outputs`、`resources`、`blackboard`（`type`、`init`）、`tick`（`period`）、`sync`（`slop` 或 `exact`，有 sync 埠時必填）、`root`；`SubTree` 節點另有 `tree`（相對於 `graphs/`）；節點寫成 `{ 種類: { ... } }`，保留字 `name`（實例名稱）、`children`（Control）、`child`（Decorator），其餘為埠的 remap（`"{key}"`）、常值與節點參數；當 SubTree 時 `mode` / `queue` / `tick` 不起作用 | §4.13 |

## 附錄 C：載入時檢查（編輯器與 `fw_container` 共用同一套）

| 檢查 | 結果 | 章節 |
|---|---|---|
| 埠型別一致、泛型埠型別變數一致 | 錯誤 | §4.5 §4.6 |
| 跨框連線的型別須有 `.msg` 形式（行程內型別不可跨框）；呼叫連線不可跨框 | 錯誤 | §4.3 §4.4 §4.5 |
| block 指定的行程框不存在；行程框、block、埠名稱不能作為 ROS 名稱的一段（限英數字與底線、字母開頭） | 錯誤 | §4.3 |
| 圖上的跨框 QoS 覆寫削弱 `STREAM(n)`（best_effort 或 depth 小於 n）；接 latest 埠的連線不檢查（latest 只保留最後一筆，沒有佇列，同框內的規則） | 錯誤 | §4.3 |
| 圖上把接 latest 埠的跨框連線覆寫為 best_effort（後啟動的框可能拿不到值） | 警示 | §4.3 |
| `link` 寫在不是跨框的連線上（框內、URI、ROS 邊界） | 錯誤 | §4.3 |
| `taps` 指定的輸出不可 tap（行程內型別且未宣告檢視、不含 ROS 編譯、輸出不存在、`record` 但行程框無 `tap_record`） | 錯誤，訊息附宣告 `VIEW` 的寫法 | §4.10 |
| 行程框命名為 `tap`（與 `/fw/tap/...` 混淆） | 錯誤 | §4.3 §4.10 |
| R1 環上至少一條 `latest`；R2 環上 `latest` 有初值；R3 `sync` 不在環上（含 latest 連線；呼叫連線視為 trigger；`SYNC_TIMEOUT` 的 `EMITS` 也算邊；以處理函式為單位分析） | 錯誤（R2 附修改提示） | §4.3 |
| 多個 `trigger` 埠未以 `ON` 指定處理函式；一般函式形式同時有 `PERIOD` 與 trigger / sync 埠 | 編譯期 `static_assert` | §4.1 附錄 D |
| 一般函式形式的 block 沒有任何觸發來源（trigger / sync 埠或 `PERIOD`） | 編譯期 `static_assert` | 附錄 D |
| 多個資料處理函式時 `INPUTS` 含 trigger / sync 埠；`USES` / `EMITS` 引用不存在或不允許的名稱；latest 埠無人 `USES`、輸出無人 `EMITS`；兩組以上 sync | 編譯期錯誤 | §4.1 |
| 處理函式呼叫未 `USES` 的呼叫埠 | 執行期錯誤（依 block 例外處理） | §4.1 |
| 輸入埠接兩條以上上游（fan-in） | 錯誤 | §4.3 |
| 生命週期回呼 `USES` 的 latest 埠未接到「保證初值」來源，且不是 `fw::Optional`（四個回呼皆同） | 錯誤 | §4.1 §4.8 |
| URI 連線：前綴沒有對應的 plugin（列出已知前綴）；路徑為空、以 `/` 開頭、含 `..` 或 `:`；多輸出的 plugin 沒寫 `:port` 或埠名不存在；URI 是連線的終點；`bags://` 當成來源；圖沒有專案根目錄 | 錯誤 | §4.8 |
| `config://` 接到非參數埠；同一 URI 接到不同 `FW_PARAMS` 結構的埠 | 錯誤 | §4.8 |
| 參數檔：讀不到、片段不存在、YAML 語法錯誤、不認得的鍵（附 did you mean）、重複的鍵、缺少沒有 `DEFAULT` 的欄位、型別不符（加引號的數值也算）、超出 `RANGE`（全部列出，附檔名與行列號） | 錯誤 | §4.8 |
| 參數埠沒接連線且有欄位沒有 `DEFAULT` | 錯誤 | §4.8 |
| plugin 的 `GUARANTEED` 輸出在 `ON_CONFIGURE` 後沒有值 | configure 錯誤 | §4.8 |
| 兩個 plugin 宣告同一前綴；前綴不是合法資料夾名稱或為內建前綴；`GUARANTEED` 用在 plugin 以外；`FW_PARAMS` 有重複的鍵或群組 | 拒絕載入（registry 錯誤） | §4.8 |
| 多個資料處理函式的 block 宣告 `FW_REENTRANT` | 編譯期錯誤 | §4.1 |
| `INIT` 寫在 trigger / sync 埠上 | 編譯期錯誤 | §4.3 |
| 註冊巨集的子句、觸發策略、選項不是已知關鍵字（含埠型別有頂層逗號造成的錯位） | 編譯期錯誤，提示以 `using` 取別名 | 附錄 D |
| 資料檔單一寫入者（依實際路徑；同一寫入 URI 在兩個框）；`fw::File` 單一 `read_write` | 錯誤 | §4.4 §4.8 |
| plugin 寫入埠沒寫 `QUEUE` | 編譯期錯誤 | §4.8 |
| `ONE_INSTANCE` 的 plugin 同一實際路徑有兩個實例（兩個框、兩種 URI 寫法）；URI 接 URI 的終點不是 plugin 的參數埠 | 錯誤 | §4.8 |
| 資源 tap：資源不存在或不在本框、型別無 `.msg` 形式且未宣告檢視、`fw::File`、沒設 `period`、`period` 不大於 0、`output` 與 `resource` 同寫、`period` 用在輸出 tap、`record` 但行程框無 `tap_record` | 錯誤 | §4.10 |
| trace / 鍵的 tap（M8 S4）：block 不存在或不是 behavior block、鍵不存在（附 did you mean）、鍵的型別無 `.msg` 形式且未宣告檢視、寫了 `period`、一個 tap 寫了兩種對象、`record` 但行程框沒有 `tap_record: true` | 錯誤 | §4.13 |
| `checkpoint` 寫在 trace 以外的 tap、`checkpoint` 不大於 0（M9 S1）；`tap_record` 寫成 `out://` URI（M4 寫法） | 錯誤 | §6 M9 C4、R2 |
| 連線的 `queue` 用在終點不是 URI 寫入埠；`out://` 的副檔名不支援或型別不是 `.msg`；`state://` 型別不是 `.msg`；提案埠型別與同 URI 讀取端不同 | 錯誤 | §4.8 |
| 資源同寫 `type` 與 `plugin`；`plugin` 不是 `data://`；`data://` 接到一般埠；`restore_last_clean` 沒有 `backup_on_open`；`copy_on_open` 與 `backup_on_open` / `after_crash` / `create_if_missing` 同用；只有 `read` 使用者卻寫寫入選項；`backup_on_open` 沒寫 `keep`；`validate` 未註冊；跨框 `read` 綁定寫了 `plugin` 以外的鍵；`store:` 用在沒有 `fw_save` / `fw_load` 的型別或寫了 `after_crash` | 錯誤 | §4.4 |
| `policy: versioned` 用在非 COW 型別；`policy` 值不合法；`max_retained_tiles` 用在 `writer_pref` | 錯誤 | §4.4 |
| `FW_COW_TYPE` 漏列成員、順序不符、成員型別不是 `fw::TiledMap` / COW 型別 / trivially copyable | 編譯期錯誤 | §4.4 |
| 呼叫連線：單一提供者、同框、不可呼叫自己 | 錯誤 | §4.3 |
| 呼叫鏈逾時外層不大於內層 | 警示 | §4.3 |
| ROS 邊界 block：埠未綁定 topic、綁定不存在的埠、非邊界 block 寫了綁定；埠型別無 `.msg` 形式或不含 ROS 編譯；`stamp` 與方向或型別不符（無 header 卻設 `header` / `envelope`）；QoS depth 為 0；ROS 輸出埠上的佇列或 `MAX_WAIT` | 錯誤（型別無 `.msg` 形式、ROS 輸出埠設 latest / sync 為編譯期錯誤） | §4.3 §4.7 §4.12 |
| ROS 輸出埠未連線 | 警示 | §4.12 |
| `ros_service_in` 未設 `timeout`；service 名稱未設；非 service block 寫了 service 綁定；`ros_service_out` 設了 `timeout` / `max_inflight`（屬呼叫者）；service block 不含 ROS 編譯 | 錯誤 | §4.7 |
| `ros_service_in` 未提供 `on_error`（失敗時外部呼叫者收不到回應） | 警示 | §4.7 |
| `on_error: restart` 或 `on_crash: restart` 未設 `restart_backoff`；設在宣告 `RESTART_PROCESS` 的 block 或 ROS 邊界 block；`input_timeout` 設在 trigger / sync 以外的埠 | 錯誤 | §5 |
| `ON_SYNC` 少於 2 個埠；`SYNC_TIMEOUT` 搭配簡寫形式或沒有 `ON_SYNC`；`SYNC_SLOP` 與 `SYNC_EXACT` 並用 | 編譯期錯誤 | §4.3 |
| sync 埠沒有接上游 | 錯誤 | §4.3 |
| 內建 block 的型別變數衝突或解析不出來；數值運算接到非數值型別；`init:` 用在內建 block 的 `when` 埠以外；`fw/Compare` 的 `op:` 缺少或不合法、用在其他 block | 錯誤 | §4.6 |
| R6：EOS 等待圖有環（`ON_EOS` / `PERIOD` 送出的輸出經 trigger / sync 連線回到同一 block 等） | 錯誤 | §4.3 |
| `mode: job` 接有永不結束的觸發源頭（ROS 輸入、`tf_in`、`ros_service_in`） | 警示 | §4.3 |
| mcap driver：未設 `use_sim_time: true`；一張圖兩個以上；埠未綁定 topic；`file` 為空或非 `bags://`；非 mcap driver 寫了 `file` / `topics`；播放參數照一般參數檢查 | 錯誤 | §4.7 |
| `STREAM(n)` 接到明確設得更小的佇列；環上連線可能丟資料 | 警示 | §4.3 |
| `mode: job` 接有永不結束的資料源頭 | 警示 | §4.3 |
| 行為樹裡沒有次數上限、也不等待的迴圈（`Repeat` / `RetryUntilSuccessful` 的 -1、`KeepRunningUntilFailure`），而樹的結束要等一個依來源規則結束的 block（code `endless_loop`） | 警示 | §4.3 |
| worker 數 + Σ(`THREADS` − 1) 超過核心數（逐框與全部框合計）；圖上 `threads` 小於 1 為錯誤 | 警示 | §4.3 |
| 描述子 ABI 版本不符 | 拒絕載入 | §5 |
| BT algorithm 的輸入不是 `latest`；Condition 宣告 `ON_START` 等 stateful 子句；`fw::InOut` 用在 BT algorithm 以外 | 編譯期錯誤 | §4.13 |
| 行為樹（M8 S2 實作）：BT algorithm 放在大圖或一般 algorithm 放進樹；沒有任何 tick 來源；trigger 埠沒寫 `queue`；共用一個鍵的埠型別不一致；常值轉不成埠的型別；`Switch` case 不是 `FW_ENUM` 的名稱；`const T&` 輸入沒接鍵、沒填常值也沒有 `INIT`；節點實例名稱重複；`SubTree` 循環引用；leaf 的資源埠沒有對應的樹檔資源；wake 埠沒寫 `queue`；子樹的 `inputs` 被子樹內的 leaf 寫入（含 `InOut`）；BT algorithm 的埠名為 `name` / `child` / `children`（編譯期） | 錯誤 | §4.13 |
| 當 SubTree 使用的樹檔寫了 `mode` / `queue` / `tick`（不起作用） | 提示（`fw check`） | §4.13 |
| behavior block 的 trigger / wake 埠溢出（每次 activate 一次，轉 degraded） | 執行期警示 | §4.13 |

## 附錄 D：實作約定（M1 起）

| 項目 | 約定 |
|---|---|
| 程式碼語言 | 原始碼註解、編譯期與執行期錯誤訊息、警示一律使用英文；設計文件維持中文 |
| ROS 依賴範圍 | 核心（描述子、registry、排程器）不依賴 ROS 2，可在任何平台建置與測試；LifecycleNode、ROS 時鐘、pub/sub 為獨立目標，於 Humble 環境建置 |
| 時間戳記 | `fw::Time` 為 ROS 時鐘的 int64 奈秒，可與 `builtin_interfaces/Time` 無損互轉 |
| 函式參數順序 | 依位置對應，型別與宣告不符時編譯期報錯。第一個參數可選擇宣告 `fw::Context& ctx`（依型別辨識、不對應任何埠，§4.1），其餘順序接在它之後。單一處理函式：`INPUTS` 依序 → `RESOURCES` 依序 → `OUTPUTS` 依序；多個處理函式：見 §4.1 參數順序表 |
| 內建數值型別 ID | `fw/bool`、`fw/int32`、`fw/int64`、`fw/float32`、`fw/float64`、`fw/string`（皆為行程內型別） |
| `.msg` 型別的偵測 | 標頭以 `__has_include` 偵測 rosidl：有 ROS 的編譯單元才啟用 `.msg` 型別 ID，核心不依賴 ROS。rosidl 的型別名稱不是 `constexpr`，`fw::type_id<T>()` 為一般函式 |
| 埠的型別資訊 | 描述子中每個埠帶 `{ id, wire（.msg 形式的 ID，行程內型別為空）, stamped（.msg 形式最上層含 Header，供 ROS 邊界使用） }`；M2 起描述子 ABI 版本加一 |
| 多框圖 | `GraphSpec` 是整張圖的內部結構（M3 起由圖描述檔解析產出）：宣告行程框與各框設定（`workers`、`stop_timeout`、`stats_window`、`detection_min_samples`），每個 block 屬於一個框；`Container(graph, box)` 只執行該框，載入檢查作用於整張圖。未宣告任何框時全部 block 屬於同一個隱含的框（只限程式碼建圖的測試與範例；圖描述檔必須宣告 `boxes`） |
| 跨框收發 | 核心不依賴 ROS：跨框輸出於處理函式返回後交給送出介面，接收經 `push_any`；ROS 層（`BoxNode`）於 configure 建立 `rclcpp::GenericPublisher` / `GenericSubscription`、cleanup 時釋放。序列化函式在 block 的 `.so` 中產生（需知道實際型別，含 TypeAdapter 轉換），經描述子提供；不含 ROS 編譯的 block 其埠不能跨框（載入時說明） |
| `fw_msgs` | 信封等框架訊息型別為獨立的 ament 套件 `fw_msgs`（rosidl 產生），隨 installed package 發布；只供測試的訊息（如 header 位置不同的型別）放在 `fw/tests/fw_test_msgs`，不發布 |
| ROS 邊界的序列化 | `WireCodec` 的 `to_cdr` 可帶要寫入的 `header.stamp`、`from_cdr` 可取出 `header.stamp`（§4.12）。2026-12-23 起 CDR 由 fw 自己讀寫（`fw/detail/cdr.hpp` 的 `CdrFormat`，依 introspection 型別支援，每個型別只分析一次）：`rmw_serialize` 每則訊息都重新走訪型別，Cyclone DDS 寫一則 Imu 要 11 µs、268 次配置，fw 是 14 ns、不配置；讀回 398 ns 與 21 ns。`to_cdr` 先算出大小、向呼叫端要位置再寫（`Place`，描述子 ABI 版本 14）：共享記憶體的環、要發布的訊息、tap 的緩衝，都不經中間的副本。交給 RMW 的：有 `wstring` 或 `long double` 的型別、大端序的位元組、fw 讀不通的位元組（由 RMW 說明錯在哪裡，或照它的規則收下）。`test_ros_cdr` 以 RMW 為對照：每個已安裝的訊息型別與每一種欄位，內容隨機，也讀截短與改動過的位元組。數百 KB 以上的資料每 8 KB 複製一次：Ubuntu 22.04 的 glibc（2.40 以前）在 AMD Zen 3 以後的 CPU 上用 `rep movsb` 複製大區塊，6 MB 要 199 µs，分段是 76 µs。經 DDS 送出的大訊息同時占三塊記憶體（輸出的值、寫好的 CDR、DDS 自己的一份），一起釋放時 glibc 會還給系統，下一則每 4 KB 就是一次分頁錯誤，6 MB 要多花 2.4 ms，比其餘的工作都久；`fw_container` 因此讓每個 heap 保留最多 24 MB（`src/memory.hpp`，使用者設過 malloc 參數時不改） |
| ROS 邊界的執行緒 | 2026-11-17 起（與不用框架的對照實作比較 CPU 時改）：每個框兩條 executor 執行緒，各是一個 SingleThreadedExecutor。**控制執行緒**跑節點的預設 callback group（生命週期與參數服務）；`on_deactivate` 在這裡等排空最久到 `stop_timeout`，資料執行緒照常收訊息、回應 service，所以等待中的 block 拿得到它要的回應。**資料執行緒**跑其餘的 group：跨框輸入、ROS 輸入、service、flow、診斷與 EOS 計時器。跨框與 ROS 輸入的 callback 只解開信封的標頭（時間戳記、序號、run、型別名稱）、做序號與遺失的統計，然後把序列化的位元組（不複製）交給框；**反序列化在框的 worker 上**：每個輸入一條依序佇列，佇列有東西而沒有任務在處理時才送一個任務到 worker pool，任務依序取出、反序列化、投遞，一次最多 16 筆後重新排到 pool 尾端。同一輸入同時只有一個任務，順序不變；不同輸入在不同 worker 上並行，一張大影像不會卡住其他 topic。佇列中的每一筆從放入到投遞完都算未完成的工作（靜止判定、`lossless`、job、EOS）；「已看到」的序號在投遞之後才記，EOS 不會越過還在佇列裡的訊息，格式錯誤或型別不符的訊息也經同一條佇列依序記錄。佇列上限是該 subscription 的 QoS 深度，滿了丟最舊的，計入該輸入的 `dropped`（統計與輸入結束時的遺失警示）。`stamp: receive` 的接收時間在 callback 上取。反序列化因此占用框的 worker：大型輸入多的框要給夠 `workers`。2026-12-23 起，16 KB 以下、codec 不跑使用者程式（沒有 TypeAdapter）的訊息由收件的執行緒自己投遞：反序列化一般不到 0.3 µs，最壞（16 KB 全是短字串）12 µs，比叫醒 worker（5～50 µs）便宜。它先占用該輸入的佇列（`enter_ingress`；有東西在處理或等待時占不到，照舊排隊），所以順序、未完成的計數與 EOS 都不變；投遞本身不跑使用者的程式：裝置只由同框的致動器寫入（載入時檢查），從外面來的訊息到不了那裡。原本（M3 起）是一個執行緒數為 `hardware_concurrency` 的 MultiThreadedExecutor，讓大訊息的反序列化彼此並行；但它每收到一筆訊息就在執行緒之間交接一次 wait set，`ekf_nav`（4 框，8 核）光這一項占約 2.8% 的單核（24.5% → 21.7%，縮成 2 或 4 條幾乎不變），而只縮成一條又會讓大訊息卡住其他 topic、讓 deactivate 與等待 service 回應的 block 互相卡住。資料執行緒的所有 entity（跨框與 ROS 輸入、service、client、flow、診斷與 EOS 計時器）共用一個 callback group：executor 只有一條執行緒，各自一個 group 不會並行，只會讓每次等待都要收集、掛上、拆下更多 guard condition（原本每個 subscription / service 各一個，依圖算上限預先建好；`ekf_nav` 約 0.9% 的單核）。這個 group 在 BoxNode 建構時（節點加入 executor 之前）建立、節點存在期間不銷毀：Humble 的 executor 不一定撿到 spin 中才建立的 group，且以原始指標持有其 guard condition，spin 中銷毀會存取已釋放的記憶體。資料 executor 以 `add_node` 加入節點，會跳過已綁到控制 executor 的預設 group。同一天再減的固定與每筆成本（`ekf_nav` 與對照實作的差距 6.1% → 4.1% 的單核）：序列化與反序列化用的型別支援每個型別只查一次（`rmw_serialize` / `rmw_deserialize` 收到 rosidl_typesupport_cpp 的 handle 時，每次都向它要 RMW 自己的型別支援，它每次都 `dlsym` 並格式化字串；改傳一個會記住答案的 handle，與 RMW 無關）；送出端的序列化緩衝每條執行緒重用，超過 64 KB 的用完即還；EOS 期限的計時器（50 ms）只在有輸入等待送出端的最後一筆時才開，原本一直跑；`fw_container` 主執行緒等停止的 pipe（訊號、外層行程消失立即喚醒），其餘的檢查（告訴外層的狀態、重啟）live 每 250 ms、job 每 50 ms，原本一律每 50 ms 醒來；AgentLink 對 agent 報告的檔案與可串流清單每秒比對一次，處理完 agent 的訊息後立即再比對，原本每 200 ms。大訊息（點雲 36 KB / 360 KB / 1.2 MB，10 Hz 跨框）不受影響，各省約 1～2%；差距隨訊息變大是 est 的 `TiledMap`（versioned 資源）讀寫比對照實作的 `unordered_map` 貴，與傳輸無關 |
| mcap 讀寫 | Humble 的 rosbag2 訊息結構只有一個時間（寫入時 `log_time` 與 `publish_time` 相同），tap 錄製與 mcap driver 因此直接使用 `mcap_vendor` 的 mcap 函式庫（寫檔的流程 2026-12-23 起是自己的 `McapFile`，§4.10），schema / 編碼沿用 ROS 2 慣例（`ros2msg` + `cdr`），`ros2 bag` 與 Foxglove 照常可讀 |
| Linux 驗證環境 | `fw/docker/Dockerfile`：以 `ros:humble-ros-base` 為底，加上 `cv_bridge`、OpenCV、`rosbag2_storage_mcap` 等開發依賴；`fw/docker/test.sh` 建置 `fw_msgs`、`fw_test_msgs` 與 fw 並執行全部測試 |
| 不可重入 block 的輸出順序 | block 從執行開始到輸出全部送出（含跨框序列化）都維持占用，下一次執行不會搶先送出，下游與跨框序號因此依執行順序；阻塞偵測的忙碌時間只計處理函式本身 |
| `INIT(v)` 時間戳記 | 0 |
| 一般函式形式的觸發來源 | 恰好一個（單一 trigger 埠、一組 sync 埠或 `PERIOD`）；零個或多個皆為編譯期錯誤，多個時改用 `FW_REGISTER_ALGORITHM_CLASS` 搭配 `ON` / `ON_PERIOD` |
| `Msg<T>&` 輸出 | 用於轉送收到的訊息，或以 `fw::make_msg(v, stamp)` 明確指定時間戳記；未設值時拋出例外（依一般 block 例外處理），可能不輸出時改用 `fw::Optional<Msg<T>>&` |
| ABI 標記 | 版本號 + 架構 + 編譯器主版本（如 `1/arm64/gcc11`），三者皆須相符 |
| 註冊巨集的關鍵字 | 子句、觸發策略、選項不是全域巨集（以 token 黏接轉為內部巨集，不汙染命名空間）；每個位置都檢查是否為已知關鍵字，拼錯即編譯期報錯 |
| 埠型別的逗號 | 埠型別不可含頂層逗號（如 `std::map<K, V>`），須先以 `using` 取別名；錯位會被關鍵字檢查抓到並提示改法。`INIT(...)` 的值可含逗號（由 `INIT` 的括號保護） |
| M1 的子圖描述 | 圖描述檔格式於 M3 定案為 YAML（附錄 B），M1 先以程式碼中的 `GraphSpec` 結構建圖（測試與範例使用）；R1–R6 等載入時檢查作用於 `GraphSpec`，M3 的檔案解析產出同一結構 |
| `ON_PERIOD` 的語法順序 | `ON_PERIOD(t, &Cls::fn [, catchup] [, USES] [, EMITS])`：處理函式固定在第二個位置，選項在後（與 `ON` 一致）。前處理器無法分辨第二個參數是 `catchup` 還是 `&Cls::fn`（對 `&` 做 token 黏接會編譯失敗），因此 `catchup` 放在選項位置 |
| activate 內的順序 | `ON_ACTIVATE` → filesystem 來源送出初值（M4）→ 啟動計時器與 driver；block 在第一筆資料前完成重置 |
| `PERIOD` 的時鐘（M3 定案） | 依 ROS 時鐘排程：實際時間時換算成實際時間的等待；模擬時間時由 BoxNode 訂閱 `/clock`，每則喚醒計時器（mcap driver 自行發布時在行程內直接喚醒）。前一次觸發尚未執行時，新的觸發合併並計入統計（`coalesced_ticks`）；向前跳躍或落後超過一個週期時只觸發一次並跳過錯過的週期；宣告 `catchup` 時逐一補發（前一次執行完才發下一次，時間戳記為原本排定的時間，不合併）。向後跳躍（bag 重播、循環、系統校時往回調）時從新的時間重新起算、不補發並記錄一次；模擬時間尚未收到 `/clock`（時間為 0）時不觸發；activate 後 5 s（實際時間）仍未收到 `/clock` 時警示一次。呼叫逾時、`stop_timeout`、統計視窗、重啟退避、`eos_timeout` 仍為實際時間 |
| 跨處理函式阻塞偵測的視窗 | 每個 `stats_window`（預設 1 s）結束時評估一次；判定所需的樣本數規則見 §4.3。到達間隔只記筆數與首末時間，不保留每筆時間，記憶體固定 |
| 未連線的輸入 | 載入時警示：trigger 埠未連線（永不觸發）、latest 埠未連線且無 `INIT` 又被非 Optional 參數使用（處理函式永不執行） |
| 需要重啟行程時的容器 | `stop_timeout` 內未停止的執行緒無法收回；容器保留其內部狀態直到行程結束（不釋放，避免執行緒存取已釋放的記憶體），由 `fw_container` 外層重啟（M4 S8，§5） |
| 外部送入資料 | `Container::push("block.input", Msg<T>)` 由行程框外送入資料，M2 的跨框接收端與測試使用。只收 `Msg<T>`（由 `fw::make_msg` 建立），確保資料本體不是 const 物件，取值參數移交所有權時才合法（§4.2）。與生命週期同步：只在 active 時接收，deactivate 一開始即停止接收，與 cleanup 互斥。停止接收以旗標實作，push 在取鎖前後各檢查一次，deactivate 只需等待已進行中的少數 push（不受讀寫鎖偏向讀取端影響），這段等待計入 `stop_timeout`。M2 起 push 回傳列舉（`accepted` / `not_active` / `no_such_port` / `type_mismatch`），跨框接收端在回傳 `not_active` 時以「deactivate 期間拒收」計入統計 |
| 生命週期回呼拋出例外 | 可回復的轉換（`ON_CONFIGURE`、`ON_ACTIVATE`）失敗即中止轉換；無法回復的轉換（`ON_DEACTIVATE`、`ON_CLEANUP`，資料已排空、源頭已停）照常完成，例外記入日誌與該回呼的統計，交由健康狀態處理（M3） |
| 阻塞偵測的紀錄範圍 | 只在偵測會生效的埠上記錄（不可重入、兩個以上資料處理函式的 block 的 trigger 埠，且非 `MAX_WAIT(fw::unbounded)`），紀錄量以一個統計視窗為上限 |

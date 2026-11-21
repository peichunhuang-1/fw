# §4.5–§4.6 型別系統與內建演算法

> fw 框架計畫 · [目錄](README.md)

## 4.5 型別系統與 IDL

ROS 2 topic 只能傳遞以 `.msg` 定義、有序列化程式碼的型別。以下情況需要序列化：

1. 連線跨行程框
2. 錄製為 mcap（§5 可觀測性）
3. 經 transport 對外

做法：

- **前期以 `.msg` 作為 IDL**：使用者直接使用 ROS 產生的 struct 作為內部型別，不需轉換
- 重型別由框架提供 **Type Adaptation（REP 2007）** 轉接，同行程內傳原生型別，序列化時才轉換：
  - 影像：`fw::Image { cv::Mat mat; std::string encoding; std::string frame_id; }` 轉接 `sensor_msgs/Image`（轉換以 `cv_bridge` 實作，獨立目標，找到 OpenCV 與 `cv_bridge` 時才建置）；`cv::Mat` 本身沒有 `encoding` 與 `frame_id`，跨框會遺失資訊，因此只能作為行程內型別
  - 點雲：以 `sensor_msgs/PointCloud2` 為主要型別，行程內同樣零複製；PCL（`pcl::PointCloud<T>`）轉接視需要再做
- **型別識別**：埠的型別檢查與型別擦除後的轉換以穩定的型別 ID 進行，不依賴 `typeid`（分別 `dlopen` 的 `.so` 之間不可靠）
  - `.msg` 型別（含 `.srv` 的 Request / Response）自動取得 ID，不需註冊，ID 為 ROS 完整名稱（`sensor_msgs/msg/Image`、`std_srvs/srv/SetBool_Request`），與 `ros2 topic info`、mcap 記錄的型別字串一致；對 `.msg` 型別使用 `FW_REGISTER_TYPE` 為編譯期錯誤
  - 其餘型別以 `FW_REGISTER_TYPE(Atlas, "slam/Atlas")` 註冊；名稱不可含 `/msg/`、`/srv/`（避免與 `.msg` 撞名，編譯期檢查）
  - 有 `.msg` 形式的自訂型別以第三個參數宣告：`FW_REGISTER_TYPE(fw::Image, "fw/Image", sensor_msgs::msg::Image)`；轉換沿用 ROS 標準的 `rclcpp::TypeAdapter` 特化（REP 2007），未提供時編譯期錯誤
  - 行程內型別可改以第三個參數宣告**檢視**，供 tap 使用：`FW_REGISTER_TYPE(slam::Atlas, "slam/Atlas", VIEW(slam_msgs::msg::AtlasSummary, &atlas_summary))`，轉換函式為 `void atlas_summary(const slam::Atlas&, slam_msgs::msg::AtlasSummary&)`（同 TypeAdapter 的方向與參數順序）。檢視是單向、可有損的（如只取關鍵幀位姿、轉成 `visualization_msgs/MarkerArray` 給 RViz），型別仍是行程內型別：不可跨框、tap 錄下的內容不能重播回原型別。`.msg` 形式與檢視擇一宣告
- **行程內型別**：沒有 `.msg` 形式（不是 `.msg` 型別、也未以 `FW_REGISTER_TYPE` 宣告 `.msg` 形式）的型別即為行程內型別，由框架自動判定，不需標記：`slam/Atlas`、`cv::Mat`、`fw::TiledMap` 與 COW 型別、內建數值型別（`fw/int32` 等）皆是。行程內型別不可跨行程框；宣告了檢視才可 tap（錄製 / 發佈檢視內容）。需重播或跨行程時，由 block 另行輸出可序列化版本
- **跨框型別**：須具 `.msg` 形式（行程內型別不可跨框，載入時檢查）；信封時間戳記由 fw 信封另外攜帶，不要求型別含 Header（§4.3）。描述子仍記錄 `.msg` 形式最上層是否含 `std_msgs/Header header`（巢狀欄位中的 Header 不算），供 ROS 邊界 `stamp: envelope` 使用
- 自訂 IDL 產生器（同時產生 C++ 結構、`.msg`、TypeAdapter、protobuf/JSON）延至 transport 階段，視需要再做

## 4.6 內建演算法

| 名稱 | 語意 |
|---|---|
| `fw/Gate` | 輸入 `in`（trigger）、`when`（bool，latest）；輸出 `out`。`when` 為 true 才轉送，否則**不產生訊息** |
| `fw/Switch` | 輸入同 `Gate`；輸出 `on_true`、`on_false`，依 `when` 擇一送出，未選中的路徑**不產生訊息** |
| `fw/Select` | 輸入 `when`（bool，trigger）、`a`、`b`（latest）；輸出 `out`。`when` 每到一筆就輸出選中的值，下游一定觸發 |
| `fw/Merge` | 輸入 `a`、`b`（trigger）；輸出 `out`。依到達順序轉送，用來合併多個上游（更多路時串接），全部 EOS 才結束 |
| 算術 | `fw/Add`、`Sub`、`Mul`、`Div` |
| 比較 | `fw/Eq`、`Ne`、`Lt`、`Le`、`Gt`、`Ge`，輸出 bool |
| 邏輯 | `fw/And`、`Or`、`Not`（bool） |
| `fw/Compare` | 與參數值比較：輸入 `a`（trigger）、`k`（參數埠，欄位 `value`，可熱更新）；輸出 `out`（bool）。比較方式由圖上的 `op: lt / le / gt / ge / eq / ne` 指定 |

- **泛型埠**：框架內建 `.so` 編譯時使用者型別尚不存在，無法事先實例化 `Gate<OrbFeatures>`。`Gate` / `Switch` / `Select` 不讀資料內容，以型別擦除實作，只轉送指標；描述子的埠型別可為型別變數 `T`，載入與接線時依連線決定並檢查一致。型別檢查在載入時完成，執行期成本僅為指標複製
- 基本運算需讀取數值，只支援框架內建的數值型別
- **實作規則**（M5 定案）：
  - 泛型埠只供框架內部使用（Z1），暫不開放使用者註冊泛型 block；內建 block 編入 `libfw_core`，不另做 `.so`，圖上寫 `algorithm: fw/Gate`
  - 轉送時保留原信封與時間戳記（同 `Msg<T>` 轉送）
  - `when` 沒有值時資料受阻（一般規則）。圖上可對實例宣告 `init: { when: true }`（Z3），效果同埠的 `INIT`，R2 視為已初始化；只能用於內建 block 的 `when` 埠
  - **型別變數的解析**（Z4）：載入時沿連線傳遞直到沒有變化（內建 block 可相接）；衝突或解析不出來都是載入錯誤。解析後，具體埠的 `type`、`wire`、`codec`、`view` 複製到該實例調整後的描述子，跨框與 tap 不需特別處理。`STREAM(n)` 同樣穿過泛型 block 傳遞，否則下游會變成深度 1 而悄悄丟資料。`fw manifest` 顯示型別變數 `T`
  - **實作**（M5 S3 定案）：每個實例一個型別變數；兩個泛型埠相連即併成一組（union-find），接到具體埠就決定該組的型別，近線性於 block 與連線數；解析出的型別連同 `init:` 寫入 `Model::owned` 中該實例自己的描述子，之後的檢查、跨框與 tap 看到的就是一般的埠。URI 連線（`gate.out -> out://x`、`state://x -> gate.in`）在建立 plugin 前用同一套解析，型別由該實例的其他連線決定，決定不了為載入錯誤
  - **`STREAM(n)` 的傳遞**：輸出的 `n` 為各 **trigger 輸入**上游之和（一筆觸發輸入最多產生一筆輸出）；沒宣告 `STREAM` 的 trigger 輸入以預設深度 1 計，全部都沒宣告則不傳遞；latest 輸入不計（`Select` 的 `a` / `b` 不影響，只看 `when`）。依上游到下游的順序計算一次，線性；環上的 block 算不到，但全 trigger 的環本來就被 R1 擋下
  - **`Select`**：`a`、`b` 都要有值才執行（一般規則），未選中的一路沒有值時同樣受阻；因此 `when` 一旦可執行就一定有輸出
  - **`fw manifest`**：不帶參數的合併文件多一個頂層 `builtin` 陣列列出內建 block，埠型別顯示 `T`；各套件自己的 manifest 不變
  - **基本運算**（Z5）：數值運算只接受 int32、int64、float32、float64；埠為 `a`（trigger）、`b`（latest），兩者型別相同，不做隱式轉換；`Not` 只有 `a`。型別集合封閉，載入時依解析出的型別選定函式
  - **邊界行為**（Z6）：整數除以零不輸出並回報 degraded；整數溢位定義為環繞；浮點數依 IEEE 754
  - **`fw/Compare`**（Z7）：`value` 為 float64，整數輸入與它的比較是精確的（不先轉成 float64）；`op` 在載入時檢查，不可熱更新
  - **實作**（M5 S4 定案）：T 解析後，內建 block 依型別選定函式（描述子的 `specialize`），執行期沒有型別分派。輸出沿用 `a` 的時間戳記；`b` 沒有值時 `a` 依一般規則等待。比較運算與 `fw/Compare` 的 `out` 是具體的 `fw/bool`，`And`、`Or`、`Not` 全部是 `fw/bool`；這些 block 同樣傳遞 `STREAM(n)`
  - **除以零**：degraded 維持到下一次除法成功，同一段連續的除以零只回報一次；最小值 / -1 環繞成最小值（硬體會當掉，不交給硬體）
  - **`fw/Compare` 的 `k`**：`value` 沒有 `DEFAULT`（門檻值由圖提供），`k` 未接為載入錯誤。float32 輸入無損轉成 float64 後比較，因此 `0.1f` 與 `0.1` 不相等；`value` 為 NaN 時只有 `ne` 成立

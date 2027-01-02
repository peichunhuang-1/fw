[fw 教學](../README.md) › 概念

# 錄製、回放與重播

## tap

框內的連線不是 ROS topic，外部工具無法觀察其中的資料。**tap** 將圖內的資料引出：發布成 ROS topic、錄進 mcap 檔，或串流到 fw viewer。tap 只在開啟時才進行序列化，平時沒有成本。

tap 寫在圖檔最外層的 `taps:`。以下是 `nav_live.graph.yaml` 的設定：

```yaml
taps:
  - { output: imu.imu, record: true }
  - { output: wheel.odom, record: true }
  - { output: gps.fix, record: true }
  - { output: lidar.cloud, record: true }
  - { output: ekf.status, record: true, publish: true }
  - { resource: grid, period: 5s, record: true }
  - { trace: mission, record: true, checkpoint: 2s }
  - { key: mission/cmd, record: true }
```

| 鍵 | 意義 |
|---|---|
| `output: 實例.埠` | 觀察一個輸出 |
| `resource: 名稱`、`period: 5s` | 定期觀察一個資源；`period` 必填 |
| `trace: <behavior block>` | 行為樹每個 tick 的狀態變化。`checkpoint` 是完整狀態的間隔（預設 3 s），間隔越短回放時跳轉越快，檔案也越大 |
| `key: <block>/<鍵>` | 行為樹的一個鍵，每次寫入一筆。子樹內的鍵寫作 `mission/patrol/goal` |
| `publish: true` | 發布到 `/fw/tap/<框>/<block>/<埠>`；行為樹的 trace 是 `.../bt/trace`、`.../bt/tree_info`、`.../bt/checkpoint`，鍵是 `.../key/<鍵>`（錄製檔裡仍是 `_trace` 等與 `_key/<鍵>`） |
| `record: true` | 錄進所屬框的錄製檔；該框需設定 `tap_record: true` |

能夠 tap 的型別必須有 `.msg` 形式，或宣告了 `VIEW`（[VIEW](types.md#view)）。`fw/int32`、`fw/float64` 之類的基本型別與一般的行程內型別不能 tap；觀察這類值時，可以在編輯器中查看統計，或讓 block 另外輸出一個訊息型別。上例的 `grid` 是行程內型別，錄下的是 `VIEW` 轉換出的 `GridSummary`。

已發布的 tap 可以直接以 ROS 工具觀察：

```bash
ros2 topic echo --once /fw/tap/est/ekf/status
```

`/fw/tap/<框>/...` 是 tap，內容為原本的型別；`/_fw/<框>/...` 是跨框連線本身，內容為框架的信封，`ros2 topic list` 預設不列出（[topic 與 service 的名稱](boxes-ros.md#topic-與-service-的名稱)）。兩者不可混淆。

tap 的序列化、錄製與發布在每個框自己的背景執行緒進行，處理函式送出輸出時只把訊息的參照放進框的 tap 佇列。佇列的深度是框的 `tap_queue`（預設 256 筆）；佇列存的是參照，但會讓影像這類大物件留在記憶體中。佇列滿時丟棄並計入 tap 統計的 `dropped`，紀錄中警示一次。佇列中的項目視為未完成的工作：`lossless` 的 driver 與 job 模式都會等它錄完。停止時，框在 `stop_timeout` 剩餘的時間內等待佇列清空，未及處理的項目丟棄並計數。

tap 開啟時，tap 佇列也持有訊息，下游以值接收的 block 不再是唯一的持有者，大型資料可能因此由移交改為複製（[資料的所有權與零複製](basics.md#資料的所有權與零複製)）。

## 錄製檔

每一次 `fw launch` 是一個 **session**。設定了 `tap_record: true` 的框各寫一個檔案：

```text
out/runs/<時間>_<圖名>/<框>-<run>.mcap
```

錄製檔是自我描述的：每個檔案都附帶錄製當時的圖檔、樹檔、相關的 manifest 與執行資訊（git commit 等），只憑 mcap 檔就能在另一台電腦上完整解讀與回放。內容是標準的 mcap（`ros2msg` schema、CDR 編碼）。

檔案在錄製期間名為 `.mcap.partial`，正常結束時才改名為 `.mcap`。錄製器至少每秒把資料寫入磁碟一次，因此即使行程被強制終止，損失也僅限於最後約一秒；留下的 `.partial` 檔以 `fw rec recover` 修復。

磁碟空間不足時，寫不下的訊息會遺失，但框照常運作：第一次失敗寫入日誌，之後計入該 tap 統計的失敗筆數。空間騰出後會接著錄製，檔案仍然完整。

資料以 zstd 壓縮。大型訊息（768 KB 以上，例如相機影像）若壓縮後縮小不到兩成，則保持原樣，以節省 CPU。

session 以 `fw rec` 管理，可用完整名稱或唯一的前綴指定：

```bash
fw rec list                               # 所有 session：時間、圖、框、長度、大小、狀態
fw rec list --since 2d --graph nav_live
fw rec show 20261114-0843                 # 其中的檔案與 channel；圖檔、樹檔是否與現在的專案不同
fw rec topics bags/drive.mcap             # 任何 mcap 檔（不必是 session）的 topic、型別與筆數
fw rec mv 20261114-0843 tuned_r_gps       # 改名（同一個位置）
fw rec note 20261114-0843 "tuned r_gps"   # 附加到該 session 的 notes.md
fw rec recover 20261114-0843              # 把中斷的 .mcap.partial 修復為 .mcap
fw rec rm 20261114-0843 --yes             # 不加 --yes 時只列出將刪除的內容
fw rec prune --keep 20 --yes              # 或 --older-than 7d
```

錄製寫在執行期資料夾的 `out/runs/`：`fw launch` 與編輯器的 Run 是專案本身；以 `ros2 launch` 執行已安裝的套件時是 `~/.local/share/fw/<套件>`；設定了 `FW_RUNTIME_DIR` 時是它（[檔案與 URI](files.md)）。`fw rec` 依序在專案、`FW_RUNTIME_DIR` 與 `~/.local/share/fw/<專案的套件名稱>` 中尋找，因此結束時提示的 `fw rec show <session>` 在專案資料夾中都找得到；不在專案中的 session 在 `fw rec list` 多一欄 `IN` 標示位置。`--all` 另外列出 `~/.local/share/fw/` 下所有套件的錄製（`assets/` 除外，那是共用的機器人與世界，所以套件不能取名 `assets`），`--runtime-dir <dir>` 只看指定的資料夾。`fw rec mv` 改名前，把原名稱所表示的圖與開始時間寫進 session 的 `session.yaml`，改名後 `--graph` 篩選與時間仍然正確。仍在錄製中的 session 不能改名或刪除。

session 的狀態為 `done`、`recording`（仍在寫入）或 `interrupted`（行程未正常結束）。執行 `nav_live.graph.yaml` 約 50 秒之後，`fw rec show` 的輸出如下（節錄）：

```text
session  20261114-005113_nav_live
in       /workspaces/ekf_nav/out/runs/20261114-005113_nav_live
graph    nav_live
state    done
size     11.4 MB

recordings:
  est-675c571a.mcap  box est  run 675c571a1be6967d  174.6 KB  49.8s  done
      /fw/tap/est/ekf/status                           2489
      /fw/tap/est/grid                                 9
  mission-2e7d909a.mcap  box mission  run 2e7d909a55f30898  179.3 KB  49.8s  done
      /fw/tap/mission/mission/_checkpoint              25
      /fw/tap/mission/mission/_key/cmd                 2490
      /fw/tap/mission/mission/_trace                   2490
      /fw/tap/mission/mission/_tree_info               1
  sense-ae97286b.mcap  box sense  run ae97286bd7d0efd4  11.1 MB  49.8s  done
      /fw/tap/sense/gps/fix                            233
      /fw/tap/sense/imu/imu                            8200
      /fw/tap/sense/lidar/cloud                        487
      /fw/tap/sense/wheel/odom                         2364
```

沒有圖形介面時，`fw bt trace` 可以從錄製檔重建行為樹在某一時刻的狀態。下面是啟動 10 秒後的任務樹：機器人正在前往第一個路徑點，充電的子樹尚未執行過。

```text
$ fw bt trace out/runs/<session>/mission-*.mcap --block mission --at 10
mission/mission  tick 501  stamp 1794617483.798280840 (+9.998812713 s)  activate 1 of 1  root RUNNING since tick 1
tree trees/mission.tree.yaml
NODE                          KIND                  STATUS   RESULT   LAST TICK
Fallback                      Fallback              RUNNING  RUNNING  501        *
  ReactiveSequence            ReactiveSequence      RUNNING  RUNNING  501        *
    battery_ok                battery_ok            IDLE     SUCCESS  501        *
    patrol                    SubTree               RUNNING  RUNNING  501        *
      Sequence                Sequence              RUNNING  RUNNING  501        *
        next_goal             next_goal             SUCCESS  SUCCESS  1
        RetryUntilSuccessful  RetryUntilSuccessful  RUNNING  RUNNING  501        *
          Timeout             Timeout               RUNNING  RUNNING  501        *
            GoTo              GoTo                  RUNNING  RUNNING  501        *
  dock                        SubTree               IDLE     -        -
    Sequence                  Sequence              IDLE     -        -
      Sleep                   Sleep                 IDLE     -        -
      Charge                  Charge                IDLE     -        -
```

## fw viewer

fw viewer 是另一個 VS Code 擴充功能，用於回放錄製檔與檢視執行中的圖。它只讀取資料，不會修改圖檔；僅回放時不需要 Docker、ROS 或 fw editor。

**回放。** 在檔案總管點選 `.mcap` 即以 viewer 開啟。檔案總管下方的「fw recordings」列出 `out/runs/` 中的 session，點選 session 會把它的所有檔案放進同一個回放。

找得到 `fw` 時（視窗的 `PATH`，或專案的 setup script，即 `fw.setupScript`），清單與 `fw rec list` 相同：除了專案，也列出 `FW_RUNTIME_DIR` 與 `~/.local/share/fw/<套件>` 中的錄製，依位置分組，組名旁顯示完整路徑；只有一個位置時不分組。每個 session 顯示圖、框、長度、大小、狀態與註記的第一行。右鍵選單：**Rename…**（`fw rec mv`）、**Add Note…**（`fw rec note`）、**Recover**（只在異常結束時出現，`fw rec recover`）、**Delete**（`fw rec rm`；可多選，確認後直接刪除，不經垃圾桶）、**Reveal in File Manager** 與 **Copy Path**；不在 session 中的錄製檔也可以改名與刪除。**Remove Old Recordings…**（清單標題的選單，以及各位置的右鍵選單）就是 `fw rec prune`：詢問保留幾個或保留多久，列出會刪除的，確認後才刪除。仍在錄製的 session 不能改名或刪除。找不到 `fw` 時只列出各工作區資料夾的 `out/`，可以開啟，但不能整理。

| 操作 | 方式 |
|---|---|
| 移動時間 | 拖動時間軸；`◀ tick` / `tick ▶` 前後一個 tick；`⇤ root` / `root ⇥` 跳到上一次或下一次根節點完成；播放速度 0.25×–8×。鍵盤的 ←、→ 步進，空白鍵播放 |
| 行為樹 | 每個 behavior block 一條時間軸。標題列的 `Open tree` 在編輯器中開啟樹檔並綁定到這個回放（需要 fw editor） |
| 資料 | 在「Panels」列選擇 topic 加入面板：訊息樹、影像（`Image`、`CompressedImage`）、3D（`PointCloud2`）。在訊息樹的數值欄位按 `plot` 繪製曲線。影像以滾輪放大、拖曳平移，雙擊回到全圖 |
| 版面 | 平時記在本機；按「Save layout」寫入 `graphs/<圖名>.viewer.json`，可以納入版本控制 |

時間軸上標示的缺資料區段表示 trace 曾經中斷（tap 在執行中才開啟，或佇列丟過資料），到下一個 checkpoint 接續。

裝有 fw editor 時，樹分頁的實例下拉選單會多出「replay \<session\> · mission/mission」。選取後樹分頁變為唯讀，依游標所在的時刻為節點著色；資料視圖顯示各個鍵當時的值（需要錄製該鍵的 key tap）。錄製時的樹檔與專案現有的不同時，分頁會提示，並可開啟錄製檔內的版本。

**即時檢視。** 圖執行時，展開「fw recordings」的 **Live** 會列出執行中的圖與它錄製到的 session 資料夾，點選即開啟即時面板；圖結束後，它的錄製自動出現在清單中。編輯器的工具列在執行時也顯示錄製的資料夾（`● <session>`），按下即在檔案管理員中開啟；有執行中的框錄製（`tap_record: true`）時圓點是紅色，沒有則是灰色：此時資料夾保持空的，執行結束即刪除。它的操作與回放相同，資料則由各框經 `fw_agent` 串流而來：

- 開啟時即串流所有行為樹的 trace。其他項目在上方的清單中勾選，或在開啟某個 topic 的面板時自動開啟；不必事先寫進 `taps:`，也不會修改圖檔。資源則需要已經有帶 `period` 的 tap。
- 游標預設跟隨最新的資料。拖動、步進或播放後停止跟隨，按 `back to live` 返回。
- 面板只保留最近的一段資料（每個 channel 16 MB，合計 256 MB，可在設定中調整）。要長期保存請使用 `tap_record`。
- 沒有人觀看的串流會自動關閉：為了某個面板而開啟的串流，在該 topic 的最後一個面板關閉時停止；在清單中勾選的保持串流，直到取消勾選；關閉即時面板時全部停止。
- 面板約每 500 ms 更新一次；分頁不在前景時不更新，資料照常保留，切回時立即更新。資料量大、一次更新耗時較久時，更新的間隔隨之拉長，使即時檢視佔用的 CPU 維持在一個核心的五分之一以內。

**遠端連線。** 以 Remote SSH 或 Dev Containers 使用時，viewer 在遠端執行：讀檔、解碼與串流都在遠端完成，經過連線傳到本機的只有面板要畫的內容。為了在慢的連線上也能流暢：

- 每個影像、3D 與訊息面板同時只有一幀在傳送。前一幀畫完之前游標的移動不排隊，畫完後直接送游標當下的那一幀，所以連線慢時更新率下降，延遲不會累積。
- 未壓縮的 `Image` 縮小到面板以 CSS 像素計的大小再傳送（每 k × k 個像素取平均；高密度螢幕上每邊約為裝置像素的一半），畫面標示原始尺寸與傳送的尺寸；放大時改送原尺寸。傳送的是影像本身的通道，每個通道 1 byte：`rgb8`、`bgr8` 每像素 3 bytes，`mono8`、`mono16`、`16UC1`、`32FC1` 換算成 8 位元灰階後 1 byte，在本機才轉成畫面用的 RGBA。`CompressedImage` 照原樣傳送。
- 3D 面板傳送的點數以面板的 CSS 像素數為準（至少 10 萬點，至多 200 萬點），超過時均勻取樣。座標以點雲範圍內的 16 位元刻度傳送，每點 8 bytes；範圍超過 655 m、刻度會大於 1 cm 時，改以原本的浮點數傳送。座標不是有限數值的點不傳送。
- 播放時游標由本機自己計時，遠端的位置只用來校正，所以連線短暫停頓時游標與時間照常前進，不會停住再跳；面板的內容在連線恢復後跟上。超過 2 秒沒有收到遠端的訊息時，游標停下等待。
- 即時檢視的曲線只傳送新增的點；離開視窗的點由本機自行刪除。

**Foxglove 與 Lichtblick。** 錄製檔是標準的 mcap，[Foxglove](https://foxglove.dev) 與 [Lichtblick](https://github.com/lichtblick-suite/lichtblick) 都能直接開啟，適合使用 viewer 沒有的面板（地圖、TF）。它們沒有行為樹的面板。fw 不開啟任何網路埠；要以這些工具即時觀察，需自行在容器內執行 `foxglove_bridge`，並把要看的 tap 設為 `publish: true`。

## 重播

以錄製檔取代感測器，即可在沒有硬體的情況下反覆執行同一段資料。mcap 檔由一種特別的 driver 讀取，只需宣告埠與型別：

**`drivers/sense_bag/sense_bag.cpp`**

```cpp
#include "fw/ros/mcap_driver.hpp"

// The same ports, types and STREAM as the four fake sensors
FW_REGISTER_MCAP_DRIVER(sense_bag,
    OUTPUTS(("imu", sensor_msgs::msg::Imu, STREAM(800)),
            ("odom", nav_msgs::msg::Odometry, STREAM(200)),
            ("fix", sensor_msgs::msg::NavSatFix, STREAM(16)),
            ("cloud", sensor_msgs::msg::PointCloud2)));
```

圖上指定檔案，以及每個埠對應檔案中的哪個 channel：

```yaml
use_sim_time: true
boxes:
  est:
    blocks:
      bag: { driver: sense_bag, file: bags://drive.mcap,
             topics: { imu: /fw/tap/sense/imu/imu, odom: /fw/tap/sense/wheel/odom,
                       fix: /fw/tap/sense/gps/fix, cloud: /fw/tap/sense/lidar/cloud } }
edges:
  - config://play.yaml -> bag.params
  - bag.imu   -> ekf.imu
  - bag.odom  -> ekf.odom
  - bag.fix   -> ekf.gps
  - bag.cloud -> deskew.cloud
```

在編輯器裡，`file:` 與 `topics:` 都用選的。把 driver 拖進框時依序詢問：

1. **播放哪個錄製檔**：`bags/` 裡的檔案，以及 `out/runs/` 的錄製（選了就複製一份到 `bags/`）；`Browse…` 從別處選檔，`Several files…` 選擇多個，`Not yet` 留待之後。
2. **每個輸出播放哪個 topic**：只列出檔案中型別相符、可以重播的 topic。只有一個時直接採用，一個都沒有時指出是哪個輸出。

圖還沒有 `use_sim_time: true` 時一併寫入。之後要更換，在 driver 的詳情面板按 `Change…`，或按右鍵選 `Recording and topics...`；換了檔案，仍然相符的 topic 保留不變。

`nav_replay.graph.yaml` 與現場的圖相比，只是把 `sense` 框換成了這個 driver，其餘的 block 與連線都相同。這是接線與程式分離的直接效益。

- tap 錄製檔中的 channel 名稱就是 tap 的 topic 名稱；`out://` 寫出的 mcap 以來源埠（如 `ekf.pose`）為 channel 名稱；一般的 ROS bag 則是 topic 名稱。`fw rec topics <檔案>` 列出檔案裡有哪些、各是什麼型別，以及哪些不能重播與原因。
- 使用 mcap driver 的圖必須設定 `use_sim_time: true`，且一張圖只能有一個 mcap driver。時鐘跟隨檔案中的時間前進，重播出的資料保有原本的時間戳記。
- `file:` 可以是清單，多個檔案依時間合併播放。
- 播放的行為由 driver 的參數控制：`rate`（播放速度，預設 1.0）與 `lossless`（預設 `false`）。

要重播 `ekf_nav`（[`fw/tests/fixtures/ekf_nav/`](../../tests/fixtures/ekf_nav/)），先執行現場的圖錄下一段感測器資料，再把 `sense` 框的錄製檔複製到 `bags/`：

```bash
fw launch graphs/nav_live.graph.yaml          # 執行一段時間後 Ctrl-C
cp out/runs/<session>/sense-*.mcap bags/drive.mcap
fw launch graphs/nav_replay.graph.yaml
```

## 離線評估與 job 模式

一般的重播依錄製時的速度（乘上 `rate`）送出資料，處理不及時資料照常被佇列策略丟棄，和現場的行為一致。評估演算法時則要求每一筆資料都被處理，且結果不受機器效能的影響。此時將 `lossless` 設為 `true`：

**`config/play_eval.yaml`**

```yaml
rate: 1.0
lossless: true
```

`lossless` 模式下，driver 每送出一筆就等到框內把它處理完才送下一筆，不會遺失資料。時鐘先走到下一筆的時間，到那時為止該執行的 `PERIOD` 與 group 週期先執行完，才送出那一筆；所以 `PERIOD` 取樣的狀態恰好包含時間早於它的資料，兩次重播的輸出逐筆相同。這項保證只及於 driver 所在的框：跨框的連線經由 ROS topic，沒有背壓。因此評估用的圖應把 mcap driver 與處理資料的 block 放在同一個框，`nav_eval.graph.yaml` 即把 `bag` 放在 `est` 框內。`lossless` 的 driver 若有輸出接到其他框，啟動時會提出警告；接收框在該輸入結束時回報遺失的筆數。

播放的時間經由 `/clock` 發布，同一個 ROS domain 中所有 `use_sim_time` 的節點都會收到。同時跑兩個重播（或重播時另有模擬器、`ros2 bag play --clock`）時，兩邊的框都會收到兩個時鐘，資料可能被丟掉，結果也不再與單獨執行相同。每個重播請用自己的 `ROS_DOMAIN_ID`。框發現同一個 domain 中另有節點發布 `/clock` 時，會警告一次並列出那些節點。

評估時通常要求程式在資料播放完畢後自行結束，這由圖檔的 `mode: job` 達成：

```yaml
version: 1
mode: job
ros_distro: humble
use_sim_time: true
```

在 fw editor 裡，不選取任何東西時的 **Details** 有這兩項。

資料的結束是逐步傳遞的。mcap driver 讀完檔案後呼叫 `eos()`；每個 block 在它所有的 `trigger` 與 `sync` 上游都結束、並處理完佇列中剩餘的資料之後，呼叫自己的 `ON_EOS`，再把結束訊號傳給下游。`latest` 連線不參與這項判定。使用資源時，寫入者的 `ON_EOS` 先於讀取者，所以讀取者在 `ON_EOS` 中看到的是最終的內容。behavior block 也是如此，但它的輸出在等待資源之前就已結束，所以讀取資源的樹經由 `trigger` 連線送資料給同一資源的寫入者時仍能結束，見[行為樹](behavior-tree.md#eos-之後)。所有 block 都結束後，`job` 模式的框依序 deactivate、cleanup 並結束行程。

`nav_eval.graph.yaml` 中沒有 `reset` 這個 ROS service 的入口。這是刻意的：ROS 輸入與 service 入口永遠不會結束，接到它們的 block 因而無法結束。`mode: job` 的圖含有永不結束的觸發來源時，`fw check` 會提出警告。

```bash
fw launch graphs/nav_eval.graph.yaml
```

`lossless` 的播放不等待時鐘，播放速度僅受框的處理速度限制；上一節錄下的 50 秒資料數秒即處理完畢。EKF 的 `ON_EOS` 在結束時印出一行統計，各框隨後回報結束，`fw launch` 以結束碼 0 返回：

```text
[fw_container_est-1] ekf: end of data, 2597 update(s), 233 gps, 486 correction(s), at 2.577889782 -9.511066259 6.557989892
[fw_container_mission-3] [INFO] [mission]: box 'mission': every block has ended (EOS)
[fw_container_est-1] [INFO] [est]: box 'est': every block has ended (EOS)
[fw_container_io-2] [INFO] [io]: box 'io': every block has ended (EOS)
```

對照前面 `fw rec show` 的筆數：2364 筆輪速加 233 筆 GPS 正好是 2597 次更新，沒有任何遺失。同一份錄製檔連續評估兩次，這一行完全相同，位置的小數第九位亦相同；因此可以據此確認修改演算法前後的差異確實來自演算法本身。

同一次執行中，其他框則可能印出這樣的警告：

```text
[fw_container_mission-3] [WARN] [mission]: input /_fw/est/ekf/pose ended; box 'mission' lost 258 of its message(s) (received 2231): 258 lost on the way (sequence gaps, or not arrived within eos_timeout)
```

這正是前述限制的實例：`est` 框以遠高於即時的速度送出位姿，跨框的連線沒有背壓，`mission` 框來不及接收的部分因而遺失。評估的對象在 `est` 框內，所以結果不受影響；若任務邏輯也是評估的對象，應將其置於同一個框。

job 模式的跨框連線另有兩個逾時，都是框的設定：

| 鍵 | 預設 | 意義 |
|---|---|---|
| `connect_timeout` | 30s | 開始送資料之前，等待接收端的框都連上的上限，避免開頭的資料送給還沒啟動的框。逾時即不啟動，並列出還沒連上的接收端 |
| `eos_timeout` | 5s | 上游結束時，送出端等待接收端確認收到、接收端等待最後一筆到達的上限。逾時只警示，並回報遺失的筆數。逾時之後才到達的資料不再觸發任何 handler：接收端拒收、警示一次，並計入該輸入統計的 `after_end`，直到下一次 activate |

`fw launch` 回傳所有框之中最嚴重的結束碼，可以直接用於自動化的流程：

| 結束碼 | 意義 |
|---|---|
| 0 | 正常結束 |
| 1 | 載入或啟動錯誤 |
| 2 | 命令列參數錯誤 |
| 3 | `stop_timeout` 之內無法停止 |
| 4 | job 模式下有 block 進入 error |
| 5 | 框崩潰且不再重啟 |

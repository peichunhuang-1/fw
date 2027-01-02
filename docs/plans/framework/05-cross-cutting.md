# 5. 橫切關注點

> fw 框架計畫 · [目錄](README.md)

- **生命週期**：每個行程框（`fw_container`）為 ROS 2 Lifecycle Node（configure → activate → deactivate → shutdown），統一處理參數載入失敗、感測器斷線；框內 block 經描述子收到對應回呼
- **生命週期語意**：
  - **deactivate 是正常停止，已進框的資料完整處理**：停止 driver、計時器與 `ros_service_in` 接收新請求 → 整個行程框排空（§4.3「資料的狀態」）→ 呼叫 `ON_DEACTIVATE`。停止源頭（含等待進行中的外部送入）、driver join 與排空合計受行程框 `stop_timeout` 限制（預設 5 s）；含長時間處理函式（全域 BA、最終優化）的行程框應自行調大
  - deactivate → activate：佇列已在排空時處理完；block 內部狀態與 `latest` 值保留，跨框的 latest 於 activate 時重新取得上游最後一筆（§4.3）；排空後仍被提供者持有的 `Responder` 失效（其呼叫者已收到逾時），activate 後不會收到舊呼叫的回應
    - 文件說明：保留的狀態可能已過時（如 ESKF 的上一筆時間、追蹤中的目標）；對時間敏感的演算法應宣告 `ON_ACTIVATE` 自行重置
  - **activate 順序**：filesystem 資料來源中已有初值者（「保證初值」的來源必定有，`state://` 有檔案時也有）先送出所有初值，再啟動 driver 執行緒與 `PERIOD` / `ON_PERIOD` 計時；block 第一次執行時這些值必定已到位
  - cleanup → configure（**乾淨重啟**）：框架銷毀所有 block 實例、共享資源、佇列與 `latest` 值，join 所有 driver 執行緒後重新建立，保證不殘留前一次的狀態
  - 同一行程內無法保證乾淨的情況，改為重啟整個行程（由 `fw_container` 外層重新啟動內層，見下方「行程框監看」）：停止源頭（含等待進行中的外部送入）、driver join 與排空未在 `stop_timeout` 內完成（執行緒無法強制終止；這是唯一會丟失已進框資料的停止方式，屬異常。tap 未錄完而丟棄的是觀測紀錄，不算已進框資料，也不會因此重啟，§4.10），或 block 宣告 `OPTIONS(RESTART_PROCESS)`（使用了無法由框架清除的全域 / static 狀態）
- **行程框崩潰**（段錯誤、被系統終止）：`fw_container` 外層監看內層，處理方式由圖描述檔逐框設定，預設只回報、不自動重啟；要自動重啟時，由使用者明確設計退避與上限：

  ```yaml
  boxes:
    vo:     { on_crash: report }                                         # 預設：回報 error，不重啟
    fusion: { on_crash: restart, restart_backoff: 2s, max_restarts: 3, restart_window: 10m }
  ```

  - 重啟走乾淨啟動流程（configure → activate），不保留崩潰前的狀態；需要接續的狀態由演算法寫入 `state://`（§4.8）
  - 超過上限即停止重啟並回報 error；其他行程框不受影響，收到它資料的 trigger 埠若設了 `input_timeout`，逾時即轉為 degraded
  - `mode: job` 下任一行程框崩潰且不再重啟時，整個 job 以失敗結束（非零結束碼），不會無限等待它的 EOS
  - **行程框監看**（M4 S8 定案，X1–X6）：
    - `fw_container` 分兩層：外層不初始化 ROS，以 fork + exec 執行同一支程式的內層（`--child`），轉送 SIGINT / SIGTERM，依 `on_crash` 重啟內層，並以內層的結束碼結束。外層被 SIGKILL 時內層一併結束：兩者以 socketpair 相連，內層讀到斷線即照 SIGTERM 正常停止（實作時決定：兩平台同一機制，不用 Linux 的 `PR_SET_PDEATHSIG`）
    - **崩潰**：內層被訊號終止，或以 0 / 1 / 3 / 4 以外的碼結束。結束碼 1（載入、啟動錯誤）不重啟（重啟也會再錯）
    - `on_crash: restart`：每次重啟前等固定的 `restart_backoff`（必填，不做指數退避）；`restart_window` 內超過 `max_restarts` 次即停止重啟，外層以結束碼 5 結束（寫入 `FW_LAUNCH_STATUS`，`fw launch` 與 job 模式因此看得出失敗）。實作時決定：`on_crash: report` 的崩潰同樣以結束碼 5 結束；退避中收到停止訊號即不再重啟，結束碼 5
    - 重啟後回到崩潰前最後一個穩定狀態（unconfigured / inactive / active，內層每次轉換後經 pipe 告知外層），由外層要求內層走到該狀態；`--autostart` 只影響第一次啟動
    - 結束碼 3（`stop_timeout` 內停不下來）：整體停止（收到 SIGINT / SIGTERM）時不重啟、照常結束；外部經 Lifecycle 要求的 deactivate 時一律重啟並回到 inactive，不受 `on_crash` 與上限影響（屬 §5 生命週期語意，不是崩潰處理）。文件說明：此時 deactivate 原本保留的 block 狀態不會保留
    - `RESTART_PROCESS`：含宣告它的 block 的框收到 cleanup 時內層以結束碼 3 結束，外層重啟後停在 unconfigured，外部再照常 configure。文件說明：重啟期間 Lifecycle service 短暫消失
- **block 健康狀態**：每個 block 有 `ok / degraded / error` 狀態，來源為框架自動偵測（各來源見下方「依來源記錄」與「自動偵測」）與 block 主動回報（`ctx.report(degraded, "imu timeout")`）。框架不猜測，出錯時的處理由圖描述檔逐 block 設定：

  ```yaml
  imu:      { driver: imu, on_error: restart, restart_backoff: 2s }  # 重新執行 run()
  tracking: { algorithm: tracking, on_error: stop_box }              # 整框轉入 error
  export:   { algorithm: map_export, on_error: report }              # 只回報（預設）
  fusion:   { algorithm: ekf, input_timeout: { imu: 50ms } }         # 50 ms 沒有 IMU 即 degraded
  ```

  - **依來源記錄**，block 的狀態為各來源中最差者，每個來源只清除自己：`report`（`ctx.report`）、`exceptions`、`driver`、`lifecycle`、`input`（`input_timeout`）、`ros`（QoS 不相容、`zero_stamp`、外部 service 未就緒）。統計列出狀態與每個非 ok 的來源及訊息；狀態改變時寫一次日誌
  - **自動偵測**：
    - 處理函式拋出例外 → degraded（「上個統計視窗內 N 次例外，最後一次：…」），一個完整統計視窗沒有例外即恢復。框架不設例外次數門檻（那是替使用者猜）：認為某種例外代表 block 已壞時，由使用者捕捉後 `ctx.report(error)`（文件說明）
    - driver 未呼叫 `ctx.eos()` 即返回 `run()` 或拋出例外 → error
    - `ON_DEACTIVATE` / `ON_CLEANUP` 拋出例外 → error（下次 `ON_CONFIGURE` 成功後恢復）
    - `input_timeout`（逐埠，只能設在 trigger / sync 埠）：activate 起、每筆資料到達時重新計時，超過即 degraded，資料到達即恢復；用 ROS 時鐘（重播暫停或放慢時不誤報）。該埠收到 EOS 或 block 已結束後停止計時，已逾時的 `input` 來源隨之清除（上游正常結束不是異常）
    - deadline 仍為後期項目（§8）
  - **對外**：行程框把健康狀態發布到 ROS 標準的 `/diagnostics`（`diagnostic_msgs/DiagnosticArray`，每個 block 一筆，ok / degraded / error 對應 OK / WARN / ERROR，附各非 ok 來源），狀態改變時立即發布、平時每秒一次；`rqt_robot_monitor` 等工具可直接顯示
  - **`on_error`** 在 block 進入 error 時觸發（degraded 不觸發）：
    - `report`（預設）：只回報
    - `stop_box`：整框自行 deactivate（正常停止、排空），停在 inactive、框的健康狀態為 error，`fw_container` 不結束（可由 Lifecycle 狀態與統計看出原因，外部可再啟用）；`mode: job` 以非零結束碼結束。stop 是處理已知問題的正常流程，與崩潰（`on_crash`）分開
    - `restart`：必須同時設 `restart_backoff`（載入錯誤，框架不替使用者決定等待時間）；選填 `max_restarts`、`restart_window`（同 `on_crash`；未設則不設上限，每次之間有退避），超過上限即停止重啟並維持 error。只在框 active 時進行
      - driver：退避後由新的 driver 執行緒重新執行 `run()`；deactivate 時取消（停止源頭）
      - algorithm：block 不再領取新工作（資料照常排隊）→ 退避 → 等目前的處理函式與其輸出結束（R4）→ 在 worker 上依序呼叫舊實例 `ON_DEACTIVATE`、`ON_CLEANUP`（例外只記錄）、解構，建構新實例、`ON_CONFIGURE`、`ON_ACTIVATE`（失敗算一次失敗的重啟，退避後再試）→ 清除舊實例的 `report` / `exceptions` / `lifecycle` 來源、恢復領取。重啟期間與處理函式互斥（佔住 block）。從決定重啟到完成計入「進行中的工作」，排空與 `lossless` 會等它
      - 保留：輸入佇列、latest 值、統計（另計 `restarts` 與 `restart_time`）、`fw::parallel_for` 的池；尚未被取走的請求留給新實例。舊實例持有的 `Responder` 解構時為 abandoned；舊實例發出的呼叫以實例世代辨識，其回應照常結算狀態與 `MAX_INFLIGHT`，但不交給新實例，計入 `orphaned`（回應佇列中舊世代的項目一併清除並計入）
      - deactivate 時尚在退避的重啟立即執行（跳過剩餘退避，排空由新實例處理；退避是為了避免執行中反覆空轉，停止時不需要）。重啟失敗而沒有實例時資料不被領取，依排空的「其餘受阻資料」丟棄並計數
      - 等目前的處理函式超過 `stop_timeout` 仍未結束即放棄這次重啟、之後不再嘗試、維持 error，提示只能重啟整個行程（`fw_container` 外層，§5）；卡住的處理函式若最後返回，block 以舊實例繼續
      - 恢復時佇列中項目的可執行起點重設為恢復當下，跨處理函式阻塞偵測不會把重啟時間算成被其他處理函式阻擋（等待時間統計因此不含重啟時間，文件說明）；重啟時不做 configure 時的執行緒偵測（其他 block 同時在執行，差值無法歸屬），由執行中的整體檢查涵蓋
      - 載入錯誤：宣告 `RESTART_PROCESS` 的 block（行程內重建不乾淨；cleanup 時整個行程重啟，見「行程框監看」）與 ROS 邊界 block（沒有實例）設 `restart`
- **可觀測性**：內部資料經輸出埠的 tap 可錄製為 mcap，形成「錄製 → 重播 → 除錯」閉環（重現輸入資料，不保證確定性）
- **執行統計**：計數器與直方圖以 atomic 更新（寫入在排程器既有的 block 鎖內，不另加鎖），讀取統計不取排程器的鎖，控制通道讀取不會延後排程；預設佇列會丟資料，統計讓丟棄不再無聲無息。內容：
  - 每個輸入埠：收到筆數、佇列溢出、排空丟棄；**等待時間**（可執行 → 開始執行，實際時間，即排程器造成的延遲）與**受阻時間**（到達 → 可執行，只計等過 latest 的資料），兩者分開
  - 每個輸出埠：送出筆數、**資料年齡**（送出時的 ROS 時鐘 − 信封時間戳記），包含框架之前的感測器與 driver 延遲；只在實際時間且時鐘與時間戳記同步時有意義，時間戳記被演算法覆寫、`Msg<T>` 轉送、`PERIOD` 輸出時意義不同（文件說明）；時間戳記晚於 ROS 時鐘時另計次數，不計入年齡；`lossless` 重播時不計（M3）
  - 每個處理函式：呼叫次數、例外次數、執行時間、合併與排空丟棄的 `PERIOD` 觸發
  - 每個 `CALLS` 埠：送出筆數、各種回應結果的次數、遲到的回應；每個 `SERVES` 埠：逾時後才輪到、未執行的請求
  - 跨框：每個跨框輸出的送出筆數、序列化失敗次數、序列化時間與序列化大小（總量、最大值）；每條跨框連線的收到筆數、傳輸遺失（序號缺口）、依原因的拒收（`not_active` 即 deactivate 期間拒收、`type_mismatch`）、反序列化失敗次數
  - 延遲以固定大小的對數直方圖統計平均、p95、最大值（解析度約 12%，記憶體固定）；樣本少於 20 筆時 p95 即最大值，顯示時附樣本數
  - **框架主動丟棄的資料一律依原因計入**：佇列溢出、sync 未配對、排空時的受阻資料、遲到的回應、逾時後才輪到的請求。編輯器將其標示於連線與 block 上
- **拆分粒度指引**（說明文件）：緊耦合的估測器（如 FAST-LIVO2 的 ESIKF，每幀共用完整狀態與地圖）做成單一 block，地圖為私有狀態；只在能帶來並行、重用、可觀測性或行程隔離時才拆分。**例外：高頻輸出與慢速計算不可放在同一 block**（如 IMU 傳播與 40 ms 的滑動視窗優化），否則高頻輸出被不重入擋住；拆成兩個 block，傳播端以 `latest` 讀取最新狀態。框架會以跨處理函式阻塞偵測（§4.3）提示。範例專案比文件更有說服力，以 ORB-SLAM3、LeGO-LOAM、FAST-LIVO2 範本示範
- **發布形式**：框架以 **installed package** 發布（例如 `.deb`，安裝至 `/opt/fw`，提供 arm64 與 amd64 兩種架構），使用者看不到也不需要框架原始碼。內容包含 header、函式庫、CMake config（`find_package(fw)`）、`fw` CLI（`new` / `manifest` / `editor` / `launch` / `params` / `data`）、`fw_container` 執行檔、內建 block 與 filesystem plugin。使用者專案以 `fw new <name>` 產生骨架，專案內不含任何框架檔案
  - **安裝內容**（M3）：套件 `fw-humble`（版本同 `project(fw VERSION)`，架構隨建置機器），全部裝在 `/opt/fw`：`bin/fw`、`bin/fw_container`、`lib/`（`libfw_core` 等，RPATH 指向 `/opt/fw/lib`）、`include/fw/`、`share/fw/cmake/`（`find_package(fw)` 匯入 `fw::core` / `fw::ros` / `fw::tf` / `fw::image` / `fw::fw`（CLI）與只給測試用的 `fw::testing`，並提供 `fw_add_blocks()` 與 `fw_add_test()`）、內建 block（以 ament index `fw_blocks` 登記，manifest 於打包時產生）、`fw_msgs`（跨框信封與 EOS 狀態，同一前綴）與 `setup.bash`。不寫入 `/opt/ros`，移除套件後 `/opt/fw` 不留檔案
  - **環境**：`source /opt/ros/humble/setup.bash && source /opt/fw/setup.bash`，再 source 專案的 `install/setup.bash`。`setup.bash` 只在前面加上 `PATH`、`LD_LIBRARY_PATH`、`AMENT_PREFIX_PATH`、`CMAKE_PREFIX_PATH`（與 `fw_msgs` 的 Python 路徑），重複 source 不重複加入；`ROS_DISTRO` 不是 `humble` 時報錯。同一內容另裝為 `local_setup.bash`（colcon 依 `AMENT_PREFIX_PATH` 找各前綴的 `local_setup.*`）
  - **相依**：`ros-humble-ros-base` 與 `dpkg-shlibdeps` 由 ELF 推出的系統函式庫套件。以 `cmake --install` 安裝至暫存目錄後由 `dpkg-deb` 打包（`docker/package.sh`）；arm64 / amd64 各在該架構的 `fw-dev:humble` 中建置
  - **發行與版本**（2026-12-18 起）：推上 tag `vX.Y.Z`（預發行 `vX.Y.Z-rc.N`，Debian 版本 `X.Y.Z~rc.N`）時由 GitHub Actions 發佈；`.deb`、`.vsix` 放在 GitHub Release，arm64／amd64 的基底映像放在 GHCR `ghcr.io/peichunhuang-1/fw-humble:<版本>`（另有 `X.Y`、`latest`）。0.x 期間修補版不改 ABI 與 block 用到的 API，不相容即進新的次版；專案 `.deb` 相依 `fw-humble (>= <建置時的 fw>), fw-humble (<< <下一個次版>~)`，專案以 `.devcontainer/Dockerfile` 的 `FROM` 釘住 fw 的確切版本。發行前的閘門（ABI、乾淨安裝、映像當開發容器、已發行的專案 `.deb` 裝在新 fw 上）與完整規則見 [2026-12-15-plan-release-ci.md](../2026-12-15-plan-release-ci.md) §3，步驟見 [RELEASING.md](../../../RELEASING.md)
  - **驗收**（`docker/accept.sh`）：乾淨的 `ros:humble-ros-base` 容器（無框架原始碼）→ `apt install` 套件 → `fw new demo` → colcon 建置 → `fw check` 兩張範例圖 → `fw launch` 服務範例（以背景工作啟動，SIGINT 被 shell 忽略的情況下送 SIGINT，30 秒內結束、結束碼 0）與 job 範例（自行結束，結束碼 0）→ `apt remove` 後 `/opt/fw` 不留執行檔
  - **連結**：ament 的 `<pkg>_LIBRARIES` 會重複列出同一批型別支援函式庫，GNU ld 因此連結數分鐘；框架與 `fw_add_blocks()` 連結前先去除重複（不影響執行效能）
- **`fw new <name> [--path <dir>]`**：在 `<dir>/<name>`（預設目前資料夾）產生 ament_cmake package：`package.xml`（相依 `fw`）、`CMakeLists.txt`（`find_package(fw)` + `fw_add_blocks()`）、`.gitignore`、範例 driver `drivers/example_count/`（數到 20 後 `eos()`）與 `drivers/example_pulse/`（每 500 ms 一筆直到停止）、範例 algorithm `algorithms/example/`（`ExamplePrint`，`ON_EOS` 印出筆數）、`graphs/example.graph.yaml`（service）與 `graphs/example_job.graph.yaml`（job），以及空的 `types/`、`params/`、`config/`、`bags/`；M6 起另有 `.devcontainer/`（§4.9）。名稱須為合法 ROS package 名稱；目標資料夾存在且不是空的時不寫入任何檔案（結束碼 1）
- **共用的機器人與世界**（2026-12-20 起，[2026-12-20-plan-assets-root.md](../2026-12-20-plan-assets-root.md)）：主機上固定一個資料夾 `~/.local/share/fw/assets/{robots,worlds}`，沒有設定可改（`FW_ASSETS_DIR` 覆寫，只給測試與 CI；空間不夠時使用者以 symlink 換位置）。每個機器人、每個世界是一個獨立 git repo（大檔用 Git LFS），資料夾名稱＝其 `robot.yaml`／`world.yaml` 的 `name`
  - **分工**：fw 只讀。開發容器把 `robots/` 唯讀掛到 `/robots`，圖裡的機器人寫 `/robots/<name>`；寫入、clone、匯入、版控全在 fw_sim（它也把同一個資料夾掛到世界的 `/robots`）。`fw robots root <path>` 拒絕，指向 `fw robots migrate`
  - **協定常數**：`include/fw/sim_protocol.hpp` 的 `robots_root`（`/robots`）與 `host_assets_rel`（`.local/share/fw/assets`）是唯一來源；`fw_sim_mock.py`、編輯器 `robots_root.ts`、中英 `sim-protocol.md` 由 `check_sim_protocol.py` 與編輯器單元測試比對；fw_sim 的 `shared/constants.ts` 抄同一組值（另一個 repo，沒有自動比對）
  - **開發容器**：`fw new` 的 `devcontainer.json` 掛載該資料夾，`initializeCommand` 在主機建立 `robots/`、`worlds/` 並 `chmod o+rx`（世界在容器裡以另一個使用者 UID 1234 讀）。舊專案以 `fw robots migrate` 就地修改：保留其他 mounts、註解、換行與既有的 `initializeCommand`（只提示），換掉的自訂資料夾會提示改用 fw_sim 的 Import；用 Docker Compose 的專案不修改，只印出要加的 volume 與指令
  - **不是 package 的執行資料夾**：已安裝 package 的 runs 在 `~/.local/share/fw/<package>`，所以 `fw new assets` 拒絕、`fw rec list --all` 略過 `assets/`
  - **主機的 fw-host**（`fw/host`，UI 擴充，不隨 fw 版本更新）：以 `docker run <映像> fw new` 建專案、管理本機的 fw 映像、改專案 `Dockerfile` 的 `FROM`（降版先確認；升到 0.3 起而 `devcontainer.json` 還沒掛固定資料夾時，提議以目標映像跑 `fw robots migrate`）。它在時，編輯器自己的 New project 不出現在命令面板（context `fwHost.active`）
- **專案結構**（使用者不指定任何路徑，只依下列規則放置；不另設專案設定檔）：
  - 專案是一個 ament_cmake package，由 `fw new <name>` 產生 `package.xml` 與 `CMakeLists.txt`（`find_package(fw)` + `fw_add_blocks()`）
  - 程式碼放在固定資料夾，`fw_add_blocks()` 不帶參數自動收集，新增檔案不需改 CMake；其他資料夾不收集：`drivers/<name>/`（資料夾名稱即 driver 名稱）、`algorithms/`（子資料夾自由，block 名稱來自註冊巨集）、`types/`、`params/`、`filesystem/plugins/`
  - 資料 URI 前綴對應固定資料夾（前綴即資料夾名稱，§4.8：`config://` → `config/`、`bags://` → `bags/`）；大型資料放在其他磁碟時以 symlink 放進對應資料夾，框架不提供路徑設定（M4 確認）
  - 圖描述檔放在 `graphs/`，副檔名 `*.graph.yaml`。**執行時的專案根目錄**＝從圖描述檔往上找到的第一個 `package.xml` 所在資料夾；資料 URI 相對它解析，參數存檔（§4.8）寫回的也是這裡的 YAML，不是 install 目錄的複本。`fw_container` 啟動時依圖的位置自行推出，launch 檔不另外記錄
  - 以 colcon 建置，執行前 source `install/setup.bash`（ROS 標準流程）
  - **block 函式庫的定位**：`fw_add_blocks()` 建出 `.so` 並安裝至 `lib/<pkg>/`、產生該 package 的 manifest（`share/<pkg>/fw_manifest.json`）、在 ament index 登記資源類型 `fw_blocks`。`fw_container` 從 ament index 找出所有登記的 package，依 manifest 只載入圖中用到的 block 所在的 `.so`（載入時檢查作用於整張圖）。找不到 block 時報錯並列出搜尋過的 package；同名 block 出現在兩個 package 時報錯；`dlopen` 後該 `.so` 未註冊 manifest 所列的 block（manifest 過期）時報錯並提示重新建置
  - block 可來自其他 fw package（同 workspace 或 underlay），block 名稱須全域唯一
  - 部署：把專案資料夾放到機器上（如 git clone）→ 建置 → source → `fw launch`，不需修改任何路徑
- **`fw` CLI**：單一 C++ 執行檔，功能為子命令（`manifest` 需 `dlopen` block，`launch` 與 `fw_container` 共用圖解析器與載入時檢查）。M3 實作 `manifest`、`check`、`launch`、`new`；`params`、`data` 隨 M4；`scaffold` 隨 M6（§4.9）；不提供 `fw editor`（編輯器是 VS Code extension，§4.9）
- **`fw_container`**：`fw_container --graph <file> --box <name> [--autostart] [--profile dev|prod]`（profile 見 §4.3「同機快速連線」，預設 dev）。讀圖並推出專案根目錄 → 依 ament index 與 manifest 載入全圖用到的 `.so` → 整張圖的載入時檢查（錯誤即以結束碼 1 離開）→ 建立 LifecycleNode（依 `use_sim_time`）→ 兩個 SingleThreadedExecutor，各一條執行緒（2026-11-17 起，見 §8「ROS 邊界的執行緒」）：控制執行緒跑節點的預設 callback group（生命週期與參數服務），資料執行緒跑其餘的 entity（共用一個 group）。兩條都由 `fw_container` 自己建立，全部建好才 configure，建好的時點是確定的、不靠逾時或計數；否則同時建立的執行緒會被 configure 時偵測算到 block 頭上。SIGINT / SIGTERM 時 deactivate → cleanup → shutdown，結束碼 0；deactivate 超過 `stop_timeout` 時結束碼 3（需重啟整個行程，§5 生命週期）。M4 S8 起分為外層（監看、重啟、轉送訊號）與內層（`--child`，實際的行程框），`on_crash` 停止重啟時結束碼 5（§5「行程框監看」）
- **`fw manifest`**（不帶參數）：依 `AMENT_PREFIX_PATH` 合併所有登記 `fw_blocks` 的 package，輸出 `{"fw_manifest": 1, "packages": [...]}`；同名 block 出現在兩個 package 時結束碼 1
- **`fw launch` 的停止**：`ros2 launch` 是 `fw launch` 的子行程（自己的行程群組），`fw launch` 收到 SIGINT / SIGTERM 時轉送給它；啟動它時把 SIGINT / SIGTERM 恢復為預設處理（shell 的背景工作、`nohup` 等繼承「忽略 SIGINT」，Python 的 `ros2 launch` 繼承後會忽略轉送的停止）
  - 2026-11-13 補定（長測發現）：`fw launch` 收到 SIGINT、SIGTERM、SIGHUP（終端機關閉、SSH 斷線）一律以 **SIGINT** 送給 `ros2 launch`：Humble 的 `ros2 launch` 只有 SIGINT 會依序停止子行程，收到 SIGTERM 會直接結束並留下所有框。啟動時 SIGHUP 已被忽略（`nohup`）則維持忽略。Linux 上以 fork + `prctl(PR_SET_PDEATHSIG, SIGINT)` + exec 啟動 `ros2 launch`，`fw launch` 被 SIGKILL 時圖也會停；macOS 無此機制，維持 `posix_spawn`。`fw_launch` 測試涵蓋 SIGTERM、SIGHUP、SIGKILL
- **`fw bt import <xml> <dir>` / `fw bt export <tree.yaml>`**（M8 S5）：BT.CPP XML 與樹檔互轉，規則見 §4.13「BT.CPP XML 互通」
- **`fw check <graph>`**：只做解析與整張圖的載入時檢查，不啟動；供 CI 與 `fw launch` 產生前使用。`fw check --json <graph>`（M6）輸出結構化診斷、可由 stdin 讀內容，供編輯器使用（§4.9）
- **行程框優先權**（`priority`）：
  - `nice: n`（-20–19，負值需權限）：一般排程中多分 CPU，仍會被其他程式中斷
  - `realtime: n`（SCHED_FIFO，1–99）：執行緒可執行時立即搶占所有一般程式，只有更高優先權的即時執行緒與硬體中斷能插隊（軟即時）；與 `nice` 擇一。選填 `cpus: [..]`（綁定核心，搭配開機參數 `isolcpus`，系統設定由文件說明）、`lock_memory: true`（`mlockall`，避免換頁）
  - 套用於 worker、driver、計時器與 executor 執行緒（executor 在已設定的執行緒上啟動，其執行緒繼承）；`fw::parallel_for` 池與 block 自開的執行緒自動繼承。tap、統計、控制通道與 DDS 內部執行緒維持一般排程
  - 沒有權限（無 `CAP_SYS_NICE` 或 rtprio 限額）時為載入錯誤，訊息說明開啟方式（`limits.conf` 的 `rtprio`、Docker 的 `--cap-add SYS_NICE --ulimit rtprio=99`）；不默默降級。macOS 不支援 `realtime`、`cpus`、`lock_memory`（載入錯誤），`nice` 可用
  - 框架不保證延遲上限（硬即時）：需 PREEMPT_RT 核心、處理路徑不配置記憶體，且 malloc 與 DDS 內部的鎖不在框架手上；文件說明
  - **準點開始**（2026-12-23）：group 的執行緒比排定時間早一點醒來，醒著等到時間再開始（`internal::WakeMargin`、`wait_awake`）；提早的量是最近幾次喚醒晚了多久再加四分之一，最多週期的 5%。框的執行緒把核心的計時誤差（timer slack，一般執行緒預設 50 µs）設為最小（`precise_timers`）。一般優先權的執行緒醒著等的時間也算它用掉的 CPU，機器滿載時排程器會因此在工作做到一半時把它換下；所以它在醒著等時一旦失去 CPU（兩次讀時鐘相隔超過 50 µs），接下來 1000 個週期就睡到排定時間。即時優先權的執行緒沒有這個代價，照常醒著等。隱含的 group（單獨的 device）不提早
  - **優先權繼承**（2026-12-23）：框有 `priority: { realtime }`，或框裡有設了 `rt_priority` 的 group 時，即時執行緒會取的框架鎖改用 `PTHREAD_PRIO_INHERIT`（Linux）。一般執行緒（driver、worker、接收執行緒）把資料交給 group 的成員時要取該成員的鎖，正好在這時被搶走 CPU 的話，group 要等它再輪到執行，滿載的機器上是數毫秒；繼承後它立刻以 group 的優先權跑完臨界區。`bench_group_rt` 的 G7（同一顆 CPU 上的 driver 不停送資料、滿載、1 kHz）：20 秒內錯過的週期由 27–63 個降為 0，最長的週期由 3.9 ms 降為 0.05 ms。代價是競爭時每次上鎖都進核心：worker pool 的鎖先醒著等不到一微秒（`internal::lock_soon`），滿載時的吞吐量因此與沒有 group 的框相同（不這樣做時只剩八分之一）。其他的框用一般的鎖
  - **框架內 worker 不等待一般執行緒**：tap 佇列無鎖（§4.10）；閒置計數（靜止判定、tap 佇列）以 atomic 計數，歸零的一方不取鎖即通知，等待端以 2 ms 短逾時重新檢查補償漏接的通知；健康狀態由框內執行緒寫入（彼此互斥），統計讀取不取鎖（不可變快照，無讀取者時才釋放舊快照）。其餘共用的鎖只在生命週期轉換時取用
  - **框架改不了的影響**（文件說明；都不影響結果正確性，只影響延遲，或在 CPU 被占滿時影響其他執行緒）：
    - DDS：即時 worker 送出（跨框、ROS 輸出）時與 DDS 內部執行緒（一般排程）共用 DDS 的鎖，送出可能延遲。即時執行緒占滿 CPU 時，同一行程的 DDS 接收、tap、控制通道執行緒拿不到 CPU：外部輸入晚到，best_effort 連線可能丟資料（計入傳輸遺失），tap 佇列滿而丟棄（計數），統計推送延遲。建議以 `cpus` 把框綁在部分核心、留核心給其他執行緒；即時處理函式不可忙等。Linux 預設保留 5% CPU 給一般執行緒（RT throttling），關閉它時忙等的即時執行緒可能卡住整台機器。DDS 執行緒的優先權依 RMW 設定（Cyclone DDS 可設定；Humble 的 Fast DDS 2.6 不支援）
    - 日誌：寫日誌取 rcutils 的鎖並寫到 stdout。框架的警示同一件事只寫一次、之後計數；使用者在即時處理函式中頻繁寫日誌會造成延遲
    - 記憶體配置：malloc 內部的鎖、大塊配置時的 mmap 會造成延遲抖動；`lock_memory` 只避免換頁，不避免配置本身（硬即時待辦，§8）
- **`fw launch <graph> [-o <file>] [--profile dev|prod]`**：profile 預設 dev，寫入產生的 launch 檔作為 launch 參數 `profile` 的預設值（§4.3「同機快速連線」）。先做與 `fw check` 相同的檢查（有錯誤即停，不產生檔案），在圖旁產生 `<name>.launch.py`（`-o` 可指定位置），再以 `ros2 launch` 執行：作為子行程（在自己的行程群組，終端機的 Ctrl-C 由 `fw launch` 轉送一次），每個框結束時把結束碼寫入 `fw launch` 指定的檔案（`FW_LAUNCH_STATUS`），`fw launch` 以其中最大的結束碼結束（全部為 0 時為 0；`ros2 launch` 本身恆為 0，job 失敗時外層因此看得出來）。產生的檔案也可直接 `ros2 launch`（§4.9 正式部署）：各框的結束碼只見於 log，部署時的狀態由 `fw_agent` 掌握（M4）
  - 每個行程框一個 `ExecuteProcess`：`fw_container --graph <圖> --box <框> --autostart --graph-sha256 <雜湊>`。`fw_container` 由 PATH 找、圖以相對 launch 檔的路徑表示，不含絕對路徑，隨專案搬移仍可用
  - 停止等待依各框 `stop_timeout` 加餘裕設定（`ros2 launch` 預設 5 s 後即送 SIGTERM，會打斷正常的排空）；不設 respawn（崩潰重啟由 `fw_container` 外層，§5）；一個框結束時其他框照常執行（job 模式的整體結束隨 EOS）
  - `fw_container` 比對 `--graph-sha256` 與目前的圖，不一致時結束碼 1 並提示重新執行 `fw launch`（避免改圖後沿用舊 launch 檔、新框沒有啟動卻無提示）；直接執行 `fw_container` 不帶此參數時不比對
  - 檔頭註明由哪個圖產生、不要手改、重新產生的指令
- **M4 之前的啟動**：`fw_container --autostart` 啟動後自行 configure → activate，產生的 launch 檔預設開啟；M4 S8 起 launch 檔仍沿用 `--autostart`（重啟後的狀態由外層恢復，§5「行程框監看」）；編輯器啟動整張圖見 §4.9。外部程式仍可經 Lifecycle 標準 service 啟用 / 停用（§4.11）
- **ABI**：採**固定工具鏈**，綁定 ROS 2 發行版的官方平台（目前為 Humble → Ubuntu 22.04 + GCC 11，arm64 與 amd64 各自建置；ABI 版本號含架構），不做 C ABI 邊界。描述子帶 ABI 版本號，`fw_container` 載入時版本不符即拒絕並明確報錯。**ABI 錨點**（2026-11-11）：`libfw_core` 只定義自身版本的 `extern "C"` 符號 `fw_abi_v<N>`（`FW_ABI_VERSION`，`kAbiVersion` 由它而來），`fw/descriptor.hpp` 讓每個 include 它的編譯單元以 `__attribute__((used))` 引用所屬版本的錨點；版本不同的庫在 dlopen（`RTLD_NOW`）時即因 undefined symbol 失敗，loader 把含 `fw_abi_v<N>` 的錯誤改報為「built against fw ABI N, the framework is ABI M; rebuild it with this framework version」。描述子內的 tag 檢查保留，負責架構與編譯器（版本相同時才走得到）；升 ABI 時改 `FW_ABI_VERSION`
- **第三方函式庫整合原則**：函式庫的行為違反框架設計（自帶參數儲存、自行決定檔案路徑、自開未宣告的執行緒、阻塞式等待外部資料等）且可以修改時（設定旗標、初始化參數、少量修改），**在 block 包裝層改掉**，不只靠文件提醒。例：RTAB-Map 以 `rtabmap_.init(params_, db.path(), /*loadDatabaseParameters=*/false)` 初始化。無法修改的才以文件說明，並在範本中示範
- **行程切分原則**：大資料、緊密串接、共用 `Shared` 資源的放同行程；控制與安全相關獨立行程並提高優先權；實驗性演算法隔離

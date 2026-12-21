# 測試 `fw_job` / `fw_job_shm` 偶發失敗：box `front` 在全部 block EOS 之後 segfault

> 狀態：**原因已找到；上游不修 2.6.x，fw 的預設 RMW 改為 Cyclone DDS（2026-12-21，分支 `feat/default-cyclonedds`，fw_sim 同名分支）**。這是 Fast DDS 2.6 的已知 bug（[eProsima/Fast-DDS#3303](https://github.com/eProsima/Fast-DDS/issues/3303)），2.14 與 3.x 已修，eProsima 拒絕 backport 到 Humble 用的 2.6.x（見「上游」一節）。box 正常結束時，`fw_container` 的 `node.reset()` 在刪除 DDS reader；同一時間另一個 box 也在結束，Fast DDS（2.6，Humble）的探索執行緒正在處理它的 writer 離開（`EDP::unpairWriterProxy`），存取到正在刪除的 reader 而 segfault。這是 DDS 拆除時的競態，與 assets-root 的改動無關：`tools/fw_container.cpp` 不在那次改動之內。本機全套 ctest 約 1/10；在 gdb 下、加 CPU 負載跑 `check_fw_job.py` 約 1/170。

## 現象

`check_fw_job.py` 的 `ok` job：兩個 box（`front` → `back`）跑完自己結束。`front` 先印 `every block has ended (EOS)`，接著被 SIGSEGV 殺掉，`fw launch` 以 4 或 5 結束，兩項檢查失敗（`the job ends by itself, exit 0`、`both boxes exit 0`）：

```text
[fw_container_front-2] [INFO] [...] [front]: box 'front': every block has ended (EOS)
[fw_container_back-1] [WARN] [...] [back]: input /fw/front/relay/out ended; box 'back' lost 7 of its message(s) (received 2): 3 lost on the way (...); 4 dropped at the ROS boundary (...)
[fw_container_front-2] error: box 'front' crashed (killed by signal 11 (Segmentation fault)); on_crash: report, it is not restarted
```

出現兩次：

| 時間 | 測試 | 樹 | 條件 |
|---|---|---|---|
| 2026-12-21 00:52 | `fw_job` | 工作樹（assets-root 未提交的改動） | `docker/test_all.sh`，全套平行；機器上同時有其他負載 |
| 2026-12-21 03:52 | `fw_job_shm` | 同上的快照 | `docker/test.sh` 全套，第 10 輪（前 9 輪全過） |

`back` 的「lost / dropped」警告在通過的執行中也有，不是原因。

## 已排除與未證實

- 單跑未重現：`docker/stress.sh 40 -R '^fw_job$'`（2 核）40/40；`FW_STRESS_JOBS=3 docker/stress.sh 150 -R '^fw_job$'` 150/150。看起來需要全套平行時的負載。
- 時間點在 EOS 之後，也就是 box 結束、拆掉 block 與 ROS 邊界的時候。拆除時的競態已由下方 backtrace 證實（主機的 core 交給 apport，容器內的 crash 沒有 core，所以改用 gdb）。

## Backtrace（2026-12-21，gdb）

以包裝程式代替 `fw_container`：監督程序照常執行，argv[0] 設為包裝程式，所以它 `execvp(argv[0], --child …)` 出的 box 回到包裝程式、在 gdb 下執行。用 4 個 busy loop 加負載，dev 與 prod 輪流跑 `check_fw_job.py`，第 167 次（`tree` job）撞到 SIGSEGV：

- **當掉的執行緒**（Fast DDS 的 UDP 接收執行緒）：`EDP::unpairWriterProxy` ← `PDP::removeWriterProxyData` ← `EDPSimplePUBListener::onNewCacheChangeAdded`（收到對方 writer 的 dispose）。
- **同時**，另一個接收執行緒在 `PDP::remove_remote_participant`（對方的 participant 離開，等 PDP 的 mutex）。
- **主執行緒**：`main()` → 釋放 node 的 `shared_ptr`（`fw_container.cpp` 的 `node.reset()`）→ `~LifecycleNode` → `~NodeTimeSource` → `~SubscriptionBase` → `rmw_destroy_subscription` → `DataReaderImpl::~DataReaderImpl` → `RTPSParticipantImpl::deleteUserEndpoint`（等待中）。

也就是 reader 正在刪除時，探索執行緒對同一個 reader 做 unpair。兩個 box 在同一時間 EOS、一起結束，最容易撞上。

## 不靠 fw 的重現與各種拆除順序（2026-12-21）

`fw_container` 每個 box 是一個行程（監督程序 `execvp` 出 `--child`），`node.reset()` 每個行程只跑一次，和 box 數無關。為了不必等 fw_job 的 1/167，寫了一個只用 rclcpp 的小程式：16 個行程各開一個 LifecycleNode、40 個 topic 各一對 pub/sub（同一組 topic），對齊到同一個時刻一起結束；4 個 busy loop 加負載，每種順序各在自己的 `ROS_DOMAIN_ID` 平行跑（程式在 session 的 scratchpad `race/`，未進 repo）。

| 結束的順序 | 結果 |
|---|---|
| 目前 `fw_container` 的：`node.reset()` 再 `rclcpp::shutdown()` | 61 輪 × 16 行程，SIGSEGV 3 次 |
| `rclcpp::shutdown()` 再 `node.reset()` | 75 輪 × 16 行程，SIGSEGV 5 次：**沒有幫助** |
| 不拆：`std::_Exit` | 沒有 SIGSEGV，但每個行程留下 Fast DDS 的共享記憶體區段，幾百個行程後 `/dev/shm` 滿了（`Failed to create Shared Memory Manager`），之後的 participant 建不起 SHM transport |

`rclcpp::shutdown()` 在 Humble 只把 context 標成已關閉，participant 要到最後一個 node 刪除時才拆，所以刪 reader 的那一段完全一樣。Fast DDS 已是 Humble 最新的 `ros-humble-fastrtps 2.6.12`，升級不會解決。

## 上游：已知、已在新版修正、不 backport 到 2.6.x（2026-12-21）

**不靠 ROS 的重現。** 只用 Fast DDS API 改寫重現程式：16 個行程，每個一個 participant，在同一組 40 個 topic 上各有 DataWriter 與帶 listener 的 DataReader；同一刻依 rmw_fastrtps 的順序刪 reader、writer、participant；4 個 busy loop 加負載，150 輪。

| Fast DDS | 死於 SIGSEGV 的行程 |
|---|---|
| 2.6.12（`ros-humble-fastrtps`） | 16–44（4 次） |
| 2.6.13（2.6.x 最新） | 12 |
| 2.6.13 加上手動 backport 的 #6371 | **0** |
| 2.14.8 | 0 |
| 3.6.3 | 0 |

2.6.12 與 2.6.13 的每一次崩潰都在 `EDP::unpairWriterProxy`、行程正在刪 reader 時，與 fw 的 backtrace 相同。

**原因。** 2.6.x 的 `EDP.cpp` 先檢查 `r.getListener() != nullptr`，再呼叫一次 `r.getListener()->onReaderMatched(...)`；正在刪除的 reader（`~DataReaderImpl` → `disable()`）在兩次之間把 listener 設成 null。上游的修正是 #6371「Make `on_xxx_matched` thread-safe」（2026-04）：listener 只讀一次，inner listener 的 matched callback 加鎖。它進了 2.14.7、3.2.5、3.4.3、3.6.2，沒有進 2.6.x。

**一般的 ROS 2 就會遇到。** Humble 的 `rclcpp::TimeSource` 無條件訂閱 `/parameter_events`，每個 node 預設也發布它，所以任兩個 rclcpp node 都互相 match，使用者不需要自己開任何 topic。以官方的 `demo_nodes_cpp`（8 個 talker、8 個 listener，各一個行程）`ros2 launch` 後 Ctrl-C，300 輪：不加負載 1 個 node 死於 SIGSEGV，加 4 個 busy loop 5 個（talker 與 listener 都有）。fw 的 backtrace 裡被刪的正是 `~NodeTimeSource` 的這個 subscription。

**上游的態度。** [#3303](https://github.com/eProsima/Fast-DDS/issues/3303)（2023-02 回報，仍開著）就是這個 bug。2026-10 有人開 [#6591](https://github.com/eProsima/Fast-DDS/pull/6591) 把 #2857、#2898、#6371 backport 到 2.6.x，並指出 Humble 的 talker／listener 關閉時就會崩；eProsima 回覆 2.6.x 自 2024-07 起只收安全修正，這是「穩定性 bug，不是安全或嚴重問題」，不 backport，建議改用 Vulcanexus Humble（帶 Fast DDS 2.14.7）。PR 已關閉。所以 Humble 的 apt 套件不會修好。

## 修正的方向

- ~~先 `rclcpp::shutdown()` 再 `node.reset()`~~：試過，沒用（上表）。
- ~~正常結束時 `_Exit`~~：漏 `/dev/shm`，也救不了非結束時的拆除。
- ~~監督程序容忍收尾時的崩潰~~：救不了 `deactivate()`、sim reset、沒有監督程序的情況，又會蓋掉真的解構 bug。
- ~~等上游修 2.6.x~~：已拒絕（上節）。
- Vulcanexus Humble（Fast DDS 2.14.7）：可行，但使用者與 fw_sim 的容器都要改用另一套 ROS 發行，暫不採用。
- **採用（2026-12-21）：fw 的預設 RMW 改為 Cyclone DDS**（`rmw_cyclonedds_cpp`）。同樣的重現在 Cyclone 下 150 輪 × 16 行程拆除時 0 次崩潰（[2026-12-21-other-rmw](2026-12-21-other-rmw.md)），全套 ctest 在 Cyclone 下通過（四個編譯檢查的 include 路徑已修）。使用者明確設定 `RMW_IMPLEMENTATION=rmw_fastrtps_cpp` 時照舊尊重。

## 改預設 RMW（2026-12-21，分支 `feat/default-cyclonedds`）

- `.deb` 的 Depends、`fw-dev:humble` 與基底映像加裝 `ros-humble-rmw-cyclonedds-cpp`；fw 的環境在使用者沒設定時預設 `RMW_IMPLEMENTATION=rmw_cyclonedds_cpp`。
- fw_sim：world 的容器與擴充功能的預設 RMW 一起改（Isaac Sim 6.1 已內建 Cyclone 0.10.5），以 Isaac、MuJoCo 的 e2e 確認互通。
- `fw doctor` 與文件：說明預設是 Cyclone、與其他 Humble 節點互通時兩邊要設相同的 RMW；使用者改回 Fast DDS 時說明這個已知崩潰。`ROS_DOMAIN_ID` 大於 101 時警告（port 落在暫用範圍，見 2026-12-21-other-rmw）。
- 不論 RMW，`BoxNode::close_remote()` 先關錄製檔再拆 DDS 的 subscription，收尾的問題不會波及 `.mcap`。
- 驗證：全套 ctest 與 `docker/stress.sh`（`fw_job`、`fw_job_shm`、`fw_sim_lockstep`）在 Cyclone 下；附一個 Fast DDS 下會失敗、Cyclone 下通過的測試，或說明為何無法確定性地做。
- 這是使用者看得到的改變，屬下一個 minor 版本，雙語文件一起改。

## 驗證（2026-12-21，Cyclone DDS）

| 檢查 | 結果 |
|---|---|
| 全套 ctest（`cc-fw-dev-cyclone`，即新的 `fw-dev` Dockerfile） | 193 項全部通過（`fw_docs` 新加的 RMW 測試修正後） |
| `docker/stress.sh 10`（2 核，所有 timing 測試） | 497 次通過；`fw_job`、`fw_job_shm` 全部通過。唯一的失敗是 `fw_sim`，原因是測試用世界的另一個 race（[2026-12-21-sim-mock-start-logged-late](2026-12-21-sim-mock-start-logged-late.md)），已修正 |
| `.deb` 的驗收（原版 ROS Humble 映像） | 通過：Cyclone 隨 `.deb` 一起安裝，`setup.bash` 預設它，使用者設定的 Fast DDS 被保留 |
| 基底映像的驗收 | 通過：容器內預設 Cyclone，`fw doctor` 沒有 RMW 的警告 |
| 編輯器 e2e | editor 19、viewer 2 項通過 |
| fw_sim：單元、VS Code、Isaac e2e、MuJoCo e2e | 101、18、35 項、1 項，全部通過 |
| fw_sim `check_fw_sim.sh`（fw 的 Isaac smoke 對 Isaac 世界） | 通過：`ROS_DOMAIN_ID 78, RMW rmw_cyclonedds_cpp`，rover 走到 0.979 m（目標 1.0 m） |

**為什麼沒有「Fast DDS 下必定失敗、Cyclone 下通過」的 ctest。** 這個崩潰是 Fast DDS 內部兩個執行緒的時序，fw 這邊無法確定性地觸發：本機全套 ctest 約 1/10，單跑 `fw_job` 的 stress 190 次都沒出現。能區分兩者的是上面兩個重現程式：只用 Fast DDS 的版本（150 輪 × 16 行程，2.6.x 崩 12–44 次，加上 #6371 後 0 次），以及只用 rclcpp 的版本（同樣條件，Fast DDS 7 次，Cyclone 0 次，見 [2026-12-21-other-rmw](2026-12-21-other-rmw.md)）。它們要幾分鐘、需要兩種 DDS 對照，結果也是機率，不適合放進 fw 的測試集。fw 這邊的保護是：`fw doctor` 在使用者選 Fast DDS 時警告，`.deb` 與映像的驗收確認預設是 Cyclone。

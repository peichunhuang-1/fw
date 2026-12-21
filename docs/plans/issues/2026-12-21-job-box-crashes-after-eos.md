# 測試 `fw_job` / `fw_job_shm` 偶發失敗：box `front` 在全部 block EOS 之後 segfault

> 狀態：**原因已找到，未修正（2026-12-21）**。box 正常結束時，`fw_container` 的 `node.reset()` 在刪除 DDS reader；同一時間另一個 box 也在結束，Fast DDS（2.6，Humble）的探索執行緒正在處理它的 writer 離開（`EDP::unpairWriterProxy`），存取到正在刪除的 reader 而 segfault。這是 DDS 拆除時的競態，與 assets-root 的改動無關：`tools/fw_container.cpp` 不在那次改動之內。本機全套 ctest 約 1/10；在 gdb 下、加 CPU 負載跑 `check_fw_job.py` 約 1/170。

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

## 修正的方向（待決定）

- ~~先 `rclcpp::shutdown()` 再 `node.reset()`~~：試過，沒用（上表）。
- 正常結束時 `_Exit`：會漏 `/dev/shm`（上表），dev container 裡反覆 launch 會累積；而且 `node.reset()` 之前要確定錄製等都已收尾。不建議。
- **監督程序容忍收尾時的崩潰**：box 在 `node->shutdown()`、agent 收尾、錄製關檔之後，先透過既有的 socket 告訴監督程序「已正常結束，結束碼 N」，再拆 DDS；之後若死於 signal，監督程序照 N 結束並在 log 記一行。要先確認那時 box 自己的資源（錄製檔、tap）都已經關好。測試可以確定性地做：環境變數讓 box 在送出「已結束」後自己 `raise(SIGSEGV)`，沒有修正時 job 失敗、有修正時通過。
- 不論哪一種，都要附一個沒有修正就會失敗的測試（CONTRIBUTING.md）。

## 下一步

- 決定是否採用「監督程序容忍收尾時的崩潰」，再實作與寫測試。

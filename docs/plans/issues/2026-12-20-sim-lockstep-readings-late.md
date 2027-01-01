# 測試 `fw_sim_lockstep` 偶發失敗：run `e` 收到的讀值晚了 1.38 s

> 狀態：**已修正（2027-01-01）**。測試的節點是旁聽者，lockstep 不等它，所以會漏收框開頭的讀值：第二次出現（2026-12-29，見文末）就是這個原因，第一次也說得通但沒有證據。原因與修正見 [2027-01-01-sim-observer-misses-first-messages](2027-01-01-sim-observer-misses-first-messages.md)。以下是當時的紀錄。
>
> CI 出現一次，本機 140 次未重現。測試的觀察端收到的第一筆讀值是 1392 ms（應為 12 ms）；世界與框都沒有回報遺失，其他檢查都通過。先加上診斷：讀值不同時印出兩次執行的整串時間戳記、是否倒退、世界與 `ctl` 的 log；CI 的 C++ 測試失敗時上傳各測試 scratch 目錄的 log（artifact `ctest-logs-<arch>`）。下次出現時由此判斷。

## 現象

**fw 的 CI**（2026-12-19，PR #22 合併後 `main` 的 push，`68ff210`；run 50510337466，`C++ build and tests (amd64)`）。193 項中只有 `fw_sim_lockstep` 失敗，arm64 通過：

```text
FAIL: the same readings when a subscription never matches:
[((12000000, (0.0, ...)), (1392000000, (-0.008, ...))), ((22000000, (0.0, ...)), (1402000000, (-0.006, ...))), ...]
```

run `e`（[2026-12-19-sim-first-data-before-match](2026-12-19-sim-first-data-before-match.md) 加的：一個 ROS graph 看得到、DDS 永遠配不上的 `/r1/joints` 訂閱）與 run `a` 比較。run `e` 的讀值從 1392 ms 開始、每 10 ms 一筆，與 run `a` 的時間整段錯開 1380 ms（138 筆）。「nothing lost」與「not matched: /r1/joints」的檢查都通過，也就是世界等了 `step_timeout`、照協定前進，沒有訊息被判為遺失。CI 只印了前五對讀值，沒有 log。

## 已排除與未證實

- 不是 DDS domain 衝突：CI 的 ctest 循序執行，前後是 `fw_sim`（domain 61）與 `fw_spec_show`。
- 本機未重現：`main`（`68ff210`），`docker/stress.sh`、2 核，40 次通過；同樣 2 核加上忽有忽無的 CPU 負載（3 個 busy loop，隨機 0–1 s，間隔隨機 0–2 s），100 次通過。
- 假設：讀值是測試自己的節點訂閱 `ctl` 的 `/fwsim/speeds` 收到的，lockstep 不等這個觀察者。
  - 觀察者配對晚了：說不通。run `e` 在第 1 步前多等 2 s，觀察者的時間比其他 run 更多。
  - 收到前一個 run（`d`）留在佇列中的讀值：每個 run 結束後確實還會收到約 100 筆（時間戳記到約 2.2 s，1392 ms 在其中），且只有 run `e` 在清空 `got` 後、框啟動前就 spin。但讓 run `d` 的框以 SIGKILL 結束（離開不通知），run `e` 收到的仍從 12 ms 開始，沒有舊讀值。未證實。

## 診斷（本次加上）

- `tests/check_fw_sim_lockstep.py`：run `b`、`d`、`e` 與 `a` 的讀值不同時，印出分歧點、兩串完整的時間戳記（ms）、時間戳記倒退的位置（倒退表示混入了前一個 run 的讀值），以及兩次執行的世界與 `ctl` 的 log 結尾。
- `docker/test.sh`：有 `/logs` 目錄且 ctest 失敗時，複製 `LastTest.log` 與各測試 `*_scratch/*.log`。
- `.github/workflows/ci.yml`：C++ 測試失敗時上傳上述 log（artifact `ctest-logs-<arch>`，保留 14 天）。
- 本機驗證：故意讓 run `e` 的比較失敗，輸出如上，`/logs` 中有 `fw_sim_lockstep_scratch/{a..e}.{world,plan,ctl}.log` 與 `LastTest.log`。

## 第二次出現（2026-12-29）

本機 `docker/stress.sh`（2 核、兩項並行、每項 10 次）跑 PR3（nlohmann/json，分支 `feat/nlohmann-json`）時，`fw_sim_lockstep` 第 5 次失敗，這次是 run `b`（抖動、世界以 realtime 開啟、由 hello 改為 lockstep）：

```text
FAIL: the same readings in both runs:
they part at reading 0 of 120/120: [((12000000, ...), (22000000, ...)), ((22000000, ...), (32000000, ...)), ...]
stamps going back: a [], b []
```

上次加的診斷派上用場：

- run `b` 的觀察者收到的第一筆是 22 ms（應為 12 ms），之後每 10 ms 一筆、與 run `a` 整段錯開一筆；時間戳記沒有倒退，不是前一個 run 留下的讀值。
- 世界與 `ctl` 的 log 沒有遺失回報；`b.world.log` 依序是 `mode: realtime -> lockstep`、`start`（epoch 1）、兩個 hello、reset（epoch 2）。
- 與 run `e` 那次同型：只有觀察者的讀值整段晚了，世界與框照協定前進。這次只晚一筆，較像觀察者（測試自己的節點）晚收到第一筆，而非框或世界少走一步。

與 PR3 的關係：PR3 把 `src/ros/sim_world.cpp` 讀世界訊息的程式從 yaml-cpp 改成 nlohmann，但對合法訊息走的判斷相同（`proto` 比的是 "1"、`epoch` 與 `sent` 是 mock 給的整數）。單獨壓測 `stress.sh 30 -R '^fw_sim_lockstep$'`：PR3 分支 30 次、`main`（`14b3f68`）30 次，皆通過。仍未查明；下一步可在觀察者訂閱配對後才讓框開始（或記下觀察者的配對時間），看第一筆是否還會晚。

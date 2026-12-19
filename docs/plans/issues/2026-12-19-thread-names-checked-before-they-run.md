# 測試 `bench_common` 偶發失敗：執行緒還沒開始跑，測試就檢查它的名稱

> 狀態：**已修正（2026-12-19）**。測試的 race，不是框架的。fw 的執行緒在自己開始執行時才命名（`set_thread_name` 在執行緒函式的開頭）。`fw_threads_carry_their_role_names` 在 `activate()` 和一則訊息處理完之後，立刻列出行程的執行緒；機器忙時，計時器（或沒接到那則訊息的 worker）還沒被排到 CPU 上，名稱還是行程名。改為等兩個名稱出現（最多 5 s）。

## 現象

**本機的壓測**（2026-12-19，`--cpuset-cpus` 兩顆，`ctest -j2 --repeat until-fail:10`，見 CONTRIBUTING.md「Before a pull request」）：`bench_common` 第 3 次執行失敗，其餘案例都通過：

```text
  no thread named fw:timer; have: [test_bench_comm] [fw:worker-0] [fw:worker-1] [test_bench_comm] [test_bench_comm]
  /cache/w/tests/test_bench_common.cpp:120: CHECK(has_thread(ts, "fw:timer")) failed
[FAIL] fw_threads_carry_their_role_names
```

CI 上還沒看過。CI 一次只跑一項測試，比較少遇到這種時序，但 2 核的 runner 一樣可能遇到。

## 原因

- `Container::Core::start_timer()`（`fw/src/container_threads.cpp`）建立計時器的執行緒，執行緒函式的第一行才 `set_thread_name("fw:timer")`。worker 也是自己開始執行時才命名。`activate()` 建好執行緒就返回，不等它們開始執行。
- 測試接著送一則訊息，`wait_quiescent` 等它處理完。處理它的 worker 已經命名；計時器和另一個 worker 可能還沒被排到 CPU 上，`/proc` 裡的名稱還是行程名（`test_bench_comm`，截到 15 個字元）。
- 框架不用改：還沒執行的執行緒不占 CPU，burst monitor 看不到它的名稱也不影響結果。而且 macOS 的 `pthread_setname_np` 只能命名呼叫它的執行緒，建立者無法先替新執行緒命名。

## 重現

- 環境：Linux amd64，替代 image（同 [2026-12-19-group-read-lost-to-a-write.md](2026-12-19-group-read-lost-to-a-write.md)），`--cpuset-cpus` 兩顆，同時這兩顆上還有另一個 `ctest -j2` 的壓測在跑。
- `FW_TEST_ONLY=fw_threads_carry_their_role_names` 單獨跑 300 次，失敗 84 次。大多是缺 `fw:timer`，也有 `fw:worker-0` 和 `fw:timer` 都缺的。

## 修正

- `fw/tests/test_bench_common.cpp`：檢查前先等 `fw:worker-0` 和 `fw:timer` 都出現（每 1 ms 看一次，最多 5 s）。

## 驗證

- 修正後，同樣的條件跑 300 次，全部通過（修正前 84 次失敗）。

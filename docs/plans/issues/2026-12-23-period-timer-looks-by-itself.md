# 測試 `period` 偶發失敗：`settled_after_a_reset_waits_for_the_new_time` 以為沒通知就不會看時鐘

> 狀態：**已修正（2026-12-23）**。是測試的假設錯，框架沒有錯。

## 現象

全專案健康檢查時跑整套 ctest（14 個並行），一項失敗：

```text
/cache/w/tests/test_period.cpp:210: CHECK(!b.c->settled(fw::Time{0})) failed
[FAIL] settled_after_a_reset_waits_for_the_new_time
```

這個案例把模擬時鐘撥回 0、但不通知 box，然後要求 `settled(0)` 為假：計時執行緒還沒看過新的時間。

## 原因

計時執行緒不是只有被通知才看時鐘。前一段的 `activate()` 與 `clock_changed()` 可能留下一次還沒處理的喚醒；它若剛好在「撥回 0」和「檢查」之間執行，就看到了新的時間，`settled(0)` 為真是對的。

## 重現與修正

- **重現：** 只跑這個案例，4 個 CPU、32 個並行，1920 次失敗 3 次。
- **修正：** 測試用的時鐘計算 box 自己的執行緒讀了幾次。`settled(0)` 為真而那之後沒有人讀過時鐘，才是錯的（這正是這個測試要防的舊問題：把舊時間的那一眼算成新的）。
- **驗證：** 同樣的負載，修正後 1920 次全部通過。

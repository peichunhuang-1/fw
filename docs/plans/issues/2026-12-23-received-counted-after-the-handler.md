# 測試 `ros_boxes` 偶發失敗：`large_messages_stream_without_loss` 在計數寫好之前就讀

> 狀態：**已修正（2026-12-23）**。是測試的假設錯，框架沒有錯：一筆訊息都沒有遺失。

## 現象

效能分支跑整套 ctest（16 個並行），215 項通過，一項失敗：

```text
/cache/w/tests/test_ros_boxes.cpp:708: CHECK(bs.remote_in.size() == 1 && bs.remote_in[0].lost == 0 && bs.remote_in[0].received == std::uint64_t(n)) failed
[FAIL] large_messages_stream_without_loss
```

這個案例送 20 張 6 MB 影像到另一個 box，等處理函式收到第 20 張，隨即讀統計，要求 `received == 20`。

## 原因

交付訊息的執行緒先把工作交出去，再把這筆算進 `received`（`Container::push_remote`；ROS 輸入的 `push_ros` 與送出端的 `sent` 也一樣）。這個順序是刻意的：lockstep 的 done 把「筆數到了、之後 box 閒置」當成那筆的工作已經做完。

所以處理函式可能已經跑完、測試也看到了，交付的執行緒卻還沒把最後一筆算進去。失敗時印出的數字是 `received 19, lost 0`，50 ms 後是 `received 20, lost 0`，證實是這個原因。

## 重現與修正

- **重現：** 只跑這個案例，4 個 CPU、12 個並行，300 次失敗 26 次；效能分支之前的版本 300 次失敗 17 次，所以不是效能修改造成的。
- **修正：** 測試等到計數到齊，再檢查總數與遺失。同一個檔案的另外四個案例與 `test_ros_boundary` 的 `external_topics_end_to_end` 有同樣的寫法（同樣的負載下沒有失敗過），一併改掉。
- **驗證：** 同樣的負載，修正後六個案例各 300 次全部通過。

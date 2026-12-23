# 測試 `ros_eos_fuzz` 偶發失敗：週期送出的訊息不等大家都接好

> 狀態：**已修正（2026-12-23）**。是測試的假設錯，框架沒有錯：被拒收的那則訊息有計數，也有寫進記錄。

## 現象

`random_graphs_over_several_boxes_end_and_lose_nothing` 在高負載下偶爾失敗，每次都是同一張圖：

```text
[WARN] [z1012a]: input /fw/z1012b/b1/t ended; box 'z1012a' lost 1 of its message(s) (received 8): 1 turned away (box not active, wrong type or malformed)
  seed 1012: 1 messages were lost between the boxes
  /cache/w/tests/test_ros_eos_fuzz.cpp:371: CHECK(failed == 0) failed
```

## 原因

服務模式的 box 在 activate 不互相等。測試因此讓所有 driver 等一個旗標（`go`），等每個 topic 都接好、每個 box 都啟用了才開始送資料，之後才能要求一則都不遺失。

`ZTick` 的 `ON_PERIOD` 沒有等這個旗標：它從自己的 box 啟用起每 1 ms 送一則。對面的 box 若晚幾毫秒啟用，這幾則就照設計拒收，算進 `not_active`。種子 1012 的圖剛好是服務模式，而且週期輸出接到另一個 box；機器越忙，兩個 box 啟用的時間差越大。

## 重現與修正

- **重現：** 只跑這張圖（`FW_FUZZ_SEED=1012`），12 個 CPU、48 個並行，6000 次失敗 58 到 90 次，DDS 與共享記憶體一樣；v0.3.0-rc.4 的組建 6000 次失敗 69 次，所以不是新的修改造成的。
- **修正：** `ZTick` 在旗標之前不送。
- **驗證：** 同樣的負載，這張圖 24,000 次全部通過（DDS 與共享記憶體各半）；整個案例（40 張圖）DDS 1,600 次、共享記憶體 3,200 次、ThreadSanitizer 下 768 次全部通過。

## 同時補上的排除項

這個失敗是在查 ThreadSanitizer 的報告時發現的。那幾種報告都不是競爭：rclcpp 與它的執行器不是用 ThreadSanitizer 編的，裡面用 atomic 或用它不認得的等待方式做的同步，工具看不到。逐一查證後寫進 `fw/tests/tsan.supp`（理由在各項上面），或寫在用到它的 `fw/tests/ros_test.hpp`：

| 報告 | 看不到的同步 |
|---|---|
| `BoxNode::receive`：同一個輸入的回呼在兩條執行緒上讀寫「上一則的序號」 | rclcpp 讓同一群的回呼一個接一個跑，靠 `CallbackGroup::can_be_taken_from` 這個 atomic |
| 服務呼叫的回覆、訂閱的內部物件被釋放 | `shared_ptr` 的計數：最後一次減一在 rclcpp 裡 |
| `NodeGraph` 的鎖「重複上鎖」與「順序相反」 | rclcpp 用 `pthread_cond_clockwait` 等 ROS 圖變化，等的時候鎖是放開的（與 `fw/tests/tsan_waits.hpp` 同一件事） |

# 測試 `ros_boxes_shm` 偶發失敗：`latest_skips_are_not_loss` 以為共享記憶體連線一定會跳過訊息

> 狀態：**已修正（2026-12-23）**。是測試的假設錯，框架沒有錯：一筆訊息都沒有遺失。

## 現象

全專案健康檢查時，以 `-O0 --coverage` 建置跑整套 ctest（16 個 CPU、14 個並行），199 項通過，一項失敗：

```text
/cache/w/tests/test_ros_boxes.cpp:825: CHECK(seen) failed
[FAIL] latest_skips_are_not_loss
```

這個案例停掉接收方的 executor，送 99 筆到一個 `latest` 輸入，再檢查接收方「收到的比送出的少，而且沒有算成遺失」（`received < 100 && lost == 0`）。

## 原因

- 走 DDS 時成立：讀取由 executor 做，executor 停著，深度 1 的 reader 只留最後一筆。
- 走共享記憶體（`FW_TEST_PROFILE=prod`）時不一定成立：讀取由 box 自己的 shm 執行緒做，和 executor 無關。送出比讀取慢的時候（未最佳化的建置、負載高），每一筆都讀得到，`received` 就是 100。

失敗時印出的數字是 `received 100, lost 0`，證實是這個原因。

## 重現與修正

- **重現：** 未最佳化的建置，4 個 CPU、16 個並行，320 次失敗 19 次。Release 建置在 2 個 CPU 上 320 次都沒有失敗。
- **修正：** 走 DDS 時照舊要求 `received < 100`；走共享記憶體時只要求 `lost == 0`。失敗時印出收到與遺失的筆數。
- **驗證：** 同樣的未最佳化建置與負載，修正後 320 次全部通過。

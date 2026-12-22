# 測試 `fw_job_shm` 偶發失敗：看到的是另一個測試的 box

> 狀態：**已修正（2026-12-23）**。是測試之間互相影響，框架沒有錯。

## 現象

全專案健康檢查時跑整套 ctest（14 個並行），一項失敗：

```text
FAIL: stream trace nav: {'ok': False, 'error': "box 'front' ended before it answered"}
FAIL: stream output drip.pose: {'ok': False, 'error': 'no running box has pid 6516'}
FAIL: the channels: []
```

`check_fw_job.py` 啟動一個 4 秒就結束的 `drip` 圖，透過 `fw_agent` 找到它的 box，再訂閱它的即時資料。

## 原因

`fw_job` 與 `fw_job_shm` 是同一支程式，各自啟動名稱相同的 `drip` 圖，而且兩者都沒有設定 `XDG_RUNTIME_DIR`，所以共用 `/tmp/fw-<uid>` 的同一個 `fw_agent`。第二個測試只用圖檔名稱挑 box；它自己的 box 還沒連上時，挑到的是第一個測試那個快要結束的 box。

## 重現與修正

- **重現：** 兩個測試共用一個 `fw_agent`，第二個晚 4.7 到 5.05 秒開始：8 對全部失敗；晚 4.6 秒以內的 9 對與 5.1 秒以上的 3 對全部通過。
- **修正：** ctest 給每個會啟動 box 的測試自己的 `XDG_RUNTIME_DIR`（建置資料夾下的 `run/<測試名稱>`），也就是自己的 `fw_agent`，做法和每個測試有自己的 DDS domain 一樣。

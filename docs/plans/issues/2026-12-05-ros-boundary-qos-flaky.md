# 測試 `ros_boundary` 的 `qos_mismatch_is_reported` 間歇失敗（健康狀態尚未轉為 degraded）

> 狀態：**已修正（2026-12-06）**：框架的一致性問題。`Container::note_ros_in`／`note_ros_out` 先把 `qos_incompatible` 加一、之後才 `set_health(degraded)`，讀統計的人可能落在兩者之間。改為先設健康狀態再計數：看到計數的人一定看到 degraded。

## 現象

`fw/tests/test_ros_boundary.cpp`（ctest `ros_boundary`）在 `fw-dev:humble` 容器內的完整 ctest（`-j6`）中失敗一次：

```text
/cache/w/tests/test_ros_boundary.cpp:379: CHECK(health_of(box->box().stats(), "in") == fw::Health::degraded) failed
[FAIL] qos_mismatch_is_reported
```

該案例以 `SensorDataQoS`（best_effort）的發布者對應預設 reliable 的訂閱，先以 `wait_until` 等待輸入的 `qos_incompatible >= 1`，隨即檢查 block `in` 的健康狀態為 `degraded`。失敗時前一項等待已成立，即 QoS 不相容已計入統計，但健康狀態尚未反映。

## 重現與縮小範圍

- 環境：macOS（Apple Silicon）主機上的 Docker Desktop，image `fw-dev:humble`，`docker run --cap-add SYS_NICE --ulimit rtprio=99`。
- 完整 ctest（`bash /src/docker/test.sh -j6 -E fw_sim_lockstep`）：1 次失敗（該測試為第 15 個完成，與其他測試並行）。
- 單獨執行 `bash /src/docker/test.sh -R '^ros_boundary$' --repeat until-fail:8`：8 次全部通過。
- 推測與機器負載下的時序有關：`qos_incompatible` 計數與健康狀態可能不在同一時點更新，檢查落在兩者之間。

## 待查

- `qos_incompatible` 計數與 `Health::degraded` 的判定分別在何處、何時更新；健康狀態若由週期性評估產生，測試應以 `wait_until` 等待健康狀態，而非在計數成立後立即檢查。
- 若兩者應同時成立，則屬框架的一致性問題：統計快照中計數已增加而健康狀態未變，應修正為同一次更新。

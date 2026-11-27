[fw 教學](../README.md) › [範例教學](README.md) › 6. 光達與地圖

# 6. 光達與地圖：共享資源

這一步完成後，圖上多了光達、掃描的校正與匹配，以及一張由多個 block 共同讀寫的佔據格地圖；地圖定期發布在 `/nav/map`，匹配的結果回饋給 EKF。

這一步首次使用**共享資源**。經由埠流動的資料是唯讀的；需要由多個 block 修改的狀態（這裡是地圖）宣告為資源，由框架管理其鎖。

![第 6 步新增的部分：lidar、deskew、match、paint、export 與共享資源 grid，以及它們連到的 ekf 與 ros](../img/ui-canvas-stage6.png)

圖是編輯器的畫布，只畫這一步新增的 block 與它們連到的 `ekf`、`ros`；各 block 的 `params` 所接的參數檔省略。實線是同一個框內的連線，虛線跨框。`paint` 寫入 `grid`，`match` 與 `export` 讀取它，畫布上都是從 `grid` 出發的線（讀或寫由 block 的宣告決定）。`match.corr` 回到 `ekf.corr` 的連線是向左繞回的斜線，經過 `ekf` 的後方。`export.map` 經 `ros` 發布為 `/nav/map`。

## 6.1 光達

**New block…**，種類 `driver`，名稱 `lidar_fake`，參數 `ekf_nav::FakeParams`，輸出 `cloud`：`sensor_msgs/msg/PointCloud2`，週期 `100ms`。

```bash
fw scaffold lidar_fake --kind driver --input params=ekf_nav::FakeParams --output cloud=sensor_msgs/msg/PointCloud2 --period 100ms
```

把內容換成 [`drivers/lidar_fake/lidar_fake.cpp`](../../examples/ekf_nav/drivers/lidar_fake/lidar_fake.cpp)，並建立參數檔：

**`config/sensors/lidar.yaml`**

```yaml
rate: 10
points: 3000
```

## 6.2 型別

這一步需要三個行程內型別與一個訊息。

**Correction**（匹配的結果）只有簡單欄位，以介面產生：**New block…**，種類 `type`，名稱 `Correction`，欄位 `dx`、`dy`、`dyaw`（`double`，`0`）與 `hits`（`int`，`0`）。

```bash
fw scaffold Correction --kind type --field dx:double=0 --field dy:double=0 --field dyaw:double=0 --field hits:int=0
```

**Scan**（校正後的掃描）含有 `std::vector` 與另一個型別，手寫：

**`types/scan.hpp`**

```cpp
#pragma once
// A lidar scan in the map frame, with the pose it was placed by

#include <vector>

#include "fw/fw.hpp"
#include "types/ekf_state.hpp"

namespace ekf_nav {

struct Scan {
    std::vector<float> xy;  // x0 y0 x1 y1 ...
    EkfState at;
};

}  // namespace ekf_nav

FW_REGISTER_TYPE(ekf_nav::Scan, "ekf_nav/Scan")
```

**Grid**（地圖）是這一步的重點。它以 8×8 格的 tile 儲存，放在 `fw::TiledMap` 裡，並以 `FW_COW_TYPE` 宣告為 copy-on-write 型別：寫入時只複製被修改的 tile，讀取者取得的是不會再變動的版本，因此不必等待寫入者。地圖本身無法序列化；需要在錄製檔中保留其摘要時，以 `VIEW` 指定一個 `.msg` 與轉換函式。

先加入摘要的訊息，並把它列進 `CMakeLists.txt` 的 `rosidl_generate_interfaces`（`msg/EkfStatus.msg` 的下一行加上 `msg/GridSummary.msg`）：

**`msg/GridSummary.msg`**

```text
uint64 tiles
uint64 cells_hit
uint64 version
```

再手寫型別的兩個檔案：[`types/grid.hpp`](../../examples/ekf_nav/types/grid.hpp) 與 [`types/grid.cpp`](../../examples/ekf_nav/types/grid.cpp)。標頭的核心是：

```cpp
using Tile = std::array<std::uint16_t, 64>;  // 8x8 cells of hit counts
struct Grid {
    double resolution = 0.2;
    std::uint64_t version = 0;
    fw::TiledMap<std::int64_t, Tile> tiles;
};
// ...
void grid_summary(const Grid& g, ekf_nav::msg::GridSummary& out);

FW_COW_TYPE(ekf_nav::Grid, resolution, version, tiles);
FW_REGISTER_TYPE(ekf_nav::Grid, "ekf_nav/Grid", VIEW(ekf_nav::msg::GridSummary, &ekf_nav::grid_summary))
```

`types/` 下的 `.cpp` 也會被 `fw_add_blocks()` 收集。相關說明：[versioned 與 copy-on-write 型別](../concepts/resources.md#versioned-與-copy-on-write-型別)、[VIEW](../concepts/types.md#view)。

完成後建置一次，以產生新訊息的標頭。

## 6.3 四個 algorithm

四者都只有一個觸發來源，寫成函式即可。**New block…** 的回答：

| | `scan_deskew` | `scan_match` | `grid_update` | `map_export` |
|---|---|---|---|---|
| Add an input | `cloud`：`sensor_msgs/msg/PointCloud2`；`pose`：`ekf_nav/EkfState` | `scan`：`ekf_nav/Scan` | `scan`：`ekf_nav/Scan` | （無） |
| Add a resource | | `grid`：`ekf_nav/Grid` | `grid`：`ekf_nav/Grid` | `grid`：`ekf_nav/Grid` |
| Add an output | `scan`：`ekf_nav/Scan` | `corr`：`ekf_nav/Correction` | | `map`：`nav_msgs/msg/OccupancyGrid` |
| 輸入的角色 | `cloud`：`trigger`；`pose`：`latest` | | | |
| 資源的用法 | | `read` | `write` | `read` |
| 週期 | | | | `2s` |

沒有輸入的 algorithm 由計時器觸發，問答會詢問週期。資源的用法是 `read`（與其他讀取者同時）或 `write`（獨占，就地修改）。

```bash
fw scaffold scan_deskew --kind algorithm --input cloud=sensor_msgs/msg/PointCloud2:trigger \
    --input pose=ekf_nav/EkfState:latest --output scan=ekf_nav/Scan
fw scaffold scan_match --kind algorithm --input scan=ekf_nav/Scan:trigger --resource grid=ekf_nav/Grid:read \
    --output corr=ekf_nav/Correction
fw scaffold grid_update --kind algorithm --input scan=ekf_nav/Scan:trigger --resource grid=ekf_nav/Grid:write
fw scaffold map_export --kind algorithm --resource grid=ekf_nav/Grid:read --output map=nav_msgs/msg/OccupancyGrid --period 2s
```

`scan_match` 的骨架如下。資源以 `fw::Read<T>` 或 `fw::Write<T>` 傳入，用法如同指標；持有它的期間即持有鎖的期間：

```cpp
void scan_match(const ekf_nav::Scan& scan, fw::Read<ekf_nav::Grid> grid, ekf_nav::Correction& corr) {
    // TODO: the block's work
}

FW_REGISTER_ALGORITHM(scan_match,
    INPUTS(("scan", ekf_nav::Scan, trigger)),
    RESOURCES(("grid", ekf_nav::Grid, read)),
    OUTPUTS(("corr", ekf_nav::Correction)));
```

將四個檔案的內容替換為範例專案的版本。與骨架的差異：

| 檔案 | 手寫加入的部分 |
|---|---|
| [`scan_deskew.cpp`](../../examples/ekf_nav/algorithms/scan_deskew/scan_deskew.cpp) | `cloud` 的 `QUEUE(4, drop_oldest)`；`pose` 的 `INIT(ekf_nav::EkfState{})`，使第一筆掃描不必等待 EKF 的第一筆狀態（[latest 埠](../concepts/algorithm-function.md#latest-埠)） |
| [`scan_match.cpp`](../../examples/ekf_nav/algorithms/scan_match/scan_match.cpp) | 輸出改為 `fw::Optional<Correction>&`：地圖仍為空時不送出 |
| [`grid_update.cpp`](../../examples/ekf_nav/algorithms/grid_update/grid_update.cpp) | `grid->tiles.edit(...)` 取得可修改的 tile |
| [`map_export.cpp`](../../examples/ekf_nav/algorithms/map_export/map_export.cpp) | 只有本體 |

## 6.4 讓 Ekf 接受修正

block 建立之後，介面不能再為它加埠；新增一個輸入即是在註冊巨集中加入一個 `ON`。在 `algorithms/Ekf/Ekf.cpp`：

```cpp
#include "types/correction.hpp"              // with the other includes
```

```cpp
    // in class Ekf
    void on_corr(const ekf_nav::Correction& c, const ekf_nav::EkfParams& p) {
        s_.x += p.corr_gain * c.dx;
        s_.y += p.corr_gain * c.dy;
        s_.yaw += p.corr_gain * c.dyaw;
        ++corr_;
    }
```

```cpp
    // in the registration, after the gps line
    ON(("corr", ekf_nav::Correction, trigger, QUEUE(8, drop_oldest)), &Ekf::on_corr, USES("params")),
```

另外將成員 `std::uint64_t gps_ = 0;` 改為 `std::uint64_t gps_ = 0, corr_ = 0;`，並在 `on_period` 的最後加上 `status.corrections = corr_;`。

## 6.5 對外發布地圖

在 `algorithms/io/nav_ros.cpp` 加上 `#include <nav_msgs/msg/occupancy_grid.hpp>`，並為 `nav_ros_out` 加一個輸入：

```cpp
FW_REGISTER_ROS_OUTPUT(nav_ros_out,
    INPUTS(("pose", geometry_msgs::msg::PoseWithCovarianceStamped, trigger),
           ("status", ekf_nav::msg::EkfStatus, trigger),
           ("map", nav_msgs::msg::OccupancyGrid, trigger)));
```

按 **Build**。

## 6.6 放上圖

1. 把 `lidar_fake` 拖進 `sense`，命名為 `lidar`，`params` 接上 `config://sensors/lidar.yaml`。
2. 把四個 algorithm 拖進 `est`，命名為 `deskew`、`match`、`paint`（`grid_update`）與 `export`（`map_export`）。
3. **加入資源。** 面板的 `resource` 一組列出可以作為共享資源的型別。把 `ekf_nav/Grid` 拖進 `est`，改名為 `grid`，再從它標題列右側的端點拉到 `match.grid`、`paint.grid` 與 `export.grid`。讀或寫不畫在圖上，由 block 的宣告決定。
4. 拉線：`lidar.cloud` → `deskew.cloud`、`ekf.state` → `deskew.pose`、`deskew.scan` → `match.scan` 與 `paint.scan`、`match.corr` → `ekf.corr`、`export.map` → `ros.map`。
5. `ros` 多了一個 `map` 埠，其 topic 尚未命名（`fw check` 回報 `ROS output port 'ros.map' is not bound to a topic`）。雙擊 `ros`，介面詢問 `map` 的 topic，輸入 `/nav/map`；也可以點選 `ros`，在詳情面板 `map` 旁按 **Set…**。
6. **資源的選項。** 點選 `grid`，詳情面板列出它的選項。按 `policy` 旁的 **Change…** 選 `versioned`；之後多出的 `max_retained_tiles` 按 **Change…** 輸入 `100000`。

圖檔新增的部分：

```yaml
boxes:
  sense:
    blocks:
      lidar: { driver: lidar_fake }
  est:
    blocks:
      deskew: { algorithm: scan_deskew }
      match: { algorithm: scan_match }
      paint: { algorithm: grid_update }
      export: { algorithm: map_export }
    resources:
      grid: { type: ekf_nav/Grid, policy: versioned, max_retained_tiles: 100000 }
  io:
    blocks:
      ros: { ros: nav_ros_out, topics: { pose: /nav/pose, status: /nav/status, map: /nav/map } }
edges:
  - config://sensors/lidar.yaml -> lidar.params
  - lidar.cloud -> deskew.cloud
  - ekf.state -> deskew.pose
  - deskew.scan -> [match.scan, paint.scan]
  - match.corr -> ekf.corr
  - grid -> [match.grid, paint.grid, export.grid]
  - export.map -> ros.map
```

畫布把每條連線各寫成一行（`- grid -> match.grid`）；此處將同一個來源的連線合寫為清單，兩種寫法等價。

`resources:` 那一行的 `policy: versioned` 與 `max_retained_tiles` 是第 6 點設定的資源選項：`versioned` 使讀取者取得當下的版本而不等待寫入者，這正是 `Grid` 宣告為 copy-on-write 型別的目的；`max_retained_tiles` 是為讀取者保留的舊 tile 數量上限。

這張圖有一個環：`ekf.state` → `deskew` → `match` → `ekf.corr`。此環成立的原因是 `deskew.pose` 是 `latest` 埠（位姿更新不會觸發 `deskew`），而且有 `INIT`（啟動時不會互相等待）；環的規則見[環與回饋](../concepts/feedback.md)。

## 確認

按 **Run**。`ros2 topic echo --once /nav/status` 的 `corrections` 會持續增加；`ros2 topic hz /nav/map` 約為 0.5 Hz。

## 延伸閱讀

- [共享資源](../concepts/resources.md)：何時該用資源、鎖、`policy`
- [分塊地圖：fw::TiledMap](../concepts/tiled-map.md)：tile 與鍵的設計、COW 型別、`for_each_changed`、大於記憶體的地圖
- [Algorithm：函式形式](../concepts/algorithm-function.md)
- [環與回饋](../concepts/feedback.md)

---

上一步：[5. 接上 ROS](05-ros.md)　下一步：[7. 位姿圖](07-pose-graph.md)

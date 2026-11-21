[fw 教學](../README.md) › [範例教學](README.md) › 7. 位姿圖

# 7. 位姿圖：鎖外計算、存檔與檔案

這一步完成後，圖上多了關鍵幀、位姿圖與它的最佳化，以及 TF 的發布；位姿圖在兩次執行之間存檔，EKF 的最後位置也會保留到下一次執行，軌跡另外寫成一個 mcap 檔。

![第 7 步新增的部分：kfr、pg、opt、tfm、tf 與共享資源 graph，以及它們連到的 ekf](../img/ui-canvas-stage7.png)

圖是編輯器的畫布，只畫這一步新增的 block 與它們連到的 `ekf`；`ekf.last` 與 `state://`、`out://` 的連線在 [7.5](#75-放上圖) 才加入，圖中省略。`ekf.state` 同時送給 `kfr` 與 `tfm`。`pg` 與 `opt` 之間有兩條方向相反的連線（`pg.problem` → `opt.problem`、`opt.result` → `pg.result`），即圖中交叉的兩條線，這構成一個環。`graph` 是共享資源，在 7.5 設定存到 `data://`；`tfm.tf` 經 `tf` 發布為 `/tf`。

## 7.1 型別與參數

**參數**用介面產生：**New block…**，種類 `parameters`，名稱 `KeyframeParams`，欄位 `min_dist`（`double`，`1.0`）與 `loop_every`（`int`，`40`）。

```bash
fw scaffold KeyframeParams --kind params --field min_dist:double=1.0 --field loop_every:int=40
```

在 `params/keyframe_params.hpp` 補上範圍，並建立參數檔：

```cpp
FW_PARAMS(ekf_nav::KeyframeParams,
          FIELD(min_dist, DEFAULT(1.0), RANGE(0.01, 100)),
          FIELD(loop_every, DEFAULT(40), RANGE(1, 100000)))
```

**`config/keyframe.yaml`**

```yaml
min_dist: 1.0
loop_every: 40
```

**型別**含有容器，手寫成 [`types/pose_graph.hpp`](../../examples/ekf_nav/types/pose_graph.hpp) 與 [`types/pose_graph.cpp`](../../examples/ekf_nav/types/pose_graph.cpp)。標頭宣告四個型別：關鍵幀 `KeyPose`、最佳化的輸入 `LoopProblem` 與輸出 `LoopResult`，以及資源 `PoseGraph`。`PoseGraph` 另外宣告兩個函式，使框架能將其存檔與載入：

```cpp
struct PoseGraph {
    std::vector<KeyPose> poses;
    std::uint64_t restored = 0;
    std::uint64_t optimizations = 0;
};
void fw_save(const PoseGraph& g, const std::filesystem::path& file);
void fw_load(PoseGraph& g, const std::filesystem::path& file);
```

存檔的規則見[存檔與載入](../concepts/resources.md#存檔與載入)。

## 7.2 四個 algorithm

| | `Keyframer` | `PoseGraphBlock` | `optimize` | `tf_maker` |
|---|---|---|---|---|
| Add parameters | `ekf_nav::KeyframeParams` | `ekf_nav::KeyframeParams` | | |
| Add an input | `state`：`ekf_nav/EkfState` | `kf`：`ekf_nav/KeyPose`；`result`：`ekf_nav/LoopResult` | `problem`：`ekf_nav/LoopProblem` | `state`：`ekf_nav/EkfState` |
| Add a resource | | `graph`：`ekf_nav/PoseGraph`，`write` | | |
| Add an output | `kf`：`ekf_nav/KeyPose` | `problem`：`ekf_nav/LoopProblem` | `result`：`ekf_nav/LoopResult` | `tf`：`geometry_msgs/msg/TransformStamped` |
| 輸入的角色 | `state`：`trigger` | `kf`、`result` 都是 `trigger` | | |
| 函式或 class | class（須保存上一個關鍵幀） | class（兩個觸發來源） | 函式 | 函式 |

參數也視為一個輸入，因此 `Keyframer` 雖然只有一個資料輸入，問答仍會詢問 `state` 的角色。只有一個觸發來源時，問答會詢問要寫成函式或 class：需要在兩次執行之間保留狀態時選 class。

```bash
fw scaffold Keyframer --kind algorithm --class --input state=ekf_nav/EkfState:trigger \
    --input params=ekf_nav::KeyframeParams:latest --output kf=ekf_nav/KeyPose
fw scaffold PoseGraphBlock --kind algorithm --class --input params=ekf_nav::KeyframeParams:latest \
    --input kf=ekf_nav/KeyPose:trigger --input result=ekf_nav/LoopResult:trigger \
    --resource graph=ekf_nav/PoseGraph:write --output problem=ekf_nav/LoopProblem
fw scaffold optimize --kind algorithm --input problem=ekf_nav/LoopProblem:trigger --output result=ekf_nav/LoopResult
fw scaffold tf_maker --kind algorithm --input state=ekf_nav/EkfState:trigger --output tf=geometry_msgs/msg/TransformStamped
```

將內容替換為範例專案的版本：

| 檔案 | 手寫加入的部分 |
|---|---|
| [`Keyframer.cpp`](../../examples/ekf_nav/algorithms/Keyframer/Keyframer.cpp) | 輸出改為 `fw::Optional`：移動不足 `min_dist` 時不送出；`state` 的 `QUEUE(4, drop_oldest)`、`kf` 的 `STREAM(64)` |
| [`PoseGraphBlock.cpp`](../../examples/ekf_nav/algorithms/PoseGraphBlock/PoseGraphBlock.cpp) | `on_kf` 才送出 `problem`，`on_result` 不送出任何輸出；`result` 的 `QUEUE(4, drop_oldest)` |
| [`optimize.cpp`](../../examples/ekf_nav/algorithms/optimize/optimize.cpp) | 多一個 `fw::Context&` 參數與 `OPTIONS(THREADS(2))`，以 `fw::parallel_for` 平行運算；`problem` 的 `QUEUE(1, drop_oldest)` |
| [`tf_maker.cpp`](../../examples/ekf_nav/algorithms/tf_maker/tf_maker.cpp) | `state` 的 `QUEUE(2, drop_oldest)` |

這三個 block 示範**鎖外計算**：最佳化耗時較長，不能在持有 `graph` 的鎖時進行。`PoseGraphBlock::on_kf` 在鎖內將需要的位姿複製為一份 `LoopProblem` 送出；`optimize` 不存取資源，在鎖外計算；結果回到 `PoseGraphBlock::on_result`，再取得鎖將其合併回去。這段期間位姿圖可能已經增長，因此合併時以 id 對應。完整的說明見[長時間運算：鎖外計算](../concepts/resources.md#長時間運算鎖外計算)，平行運算見 [Context 與平行運算](../concepts/algorithm-function.md#context-與平行運算)。

## 7.3 TF 的輸出

在 `algorithms/io/nav_ros.cpp` 加上兩個 `#include` 與一行註冊：

```cpp
#include <geometry_msgs/msg/transform_stamped.hpp>
#include "fw/ros/tf.hpp"
```

```cpp
FW_REGISTER_TF_OUTPUT(nav_tf, INPUTS(("base", geometry_msgs::msg::TransformStamped, trigger)));
```

## 7.4 讓 Ekf 記得上一次的位置

`state://` 是一種跨執行保留一筆資料的檔案：最後寫入的一筆可在下一次啟動時讀回。讓 EKF 在啟動時讀取它，並在資料結束時印出統計。在 `algorithms/Ekf/Ekf.cpp`：

```cpp
#include <cstdio>                            // with the other includes
```

```cpp
    // replaces on_configure
    void on_configure(fw::Optional<const PoseWithCovarianceStamped&> last) {
        if (last) {  // state:// from the previous run
            s_.x = last->pose.pose.position.x;
            s_.y = last->pose.pose.position.y;
        } else {
            s_.x = 10;  // where the simulated robot starts
        }
        s_.yaw = M_PI / 2;
    }
    // End of data (replay): the final counts, so an evaluation can compare them with the bag
    void on_eos(EkfStatus& status) {
        ekf_nav::EkfState st;
        PoseWithCovarianceStamped pose;
        on_period(st, pose, status);
        std::printf("ekf: end of data, %llu update(s), %llu gps, %llu correction(s), at %.9f %.9f %.9f\n",
                    static_cast<unsigned long long>(s_.updates), static_cast<unsigned long long>(gps_),
                    static_cast<unsigned long long>(corr_), s_.x, s_.y, s_.yaw);
        std::fflush(stdout);
    }
```

註冊改為（新增 `last` 輸入、`ON_CONFIGURE` 的 `USES`，以及 `ON_EOS`）：

```cpp
FW_REGISTER_ALGORITHM_CLASS(Ekf,
    INPUTS(("params", ekf_nav::EkfParams, latest), ("last", PoseWithCovarianceStamped, latest)),
    OUTPUTS(("state", ekf_nav::EkfState), ("pose", PoseWithCovarianceStamped), ("status", EkfStatus)),
    ON_CONFIGURE(&Ekf::on_configure, USES("last")),
    ON(("imu", sensor_msgs::msg::Imu, trigger), &Ekf::on_imu, USES("params"), MAX_WAIT(fw::unbounded)),
    ON(("odom", nav_msgs::msg::Odometry, trigger), &Ekf::on_odom, USES("params")),
    ON(("gps", sensor_msgs::msg::NavSatFix, trigger, QUEUE(16, drop_oldest)), &Ekf::on_gps, USES("params")),
    ON(("corr", ekf_nav::Correction, trigger, QUEUE(8, drop_oldest)), &Ekf::on_corr, USES("params")),
    ON_PERIOD(20ms, &Ekf::on_period, EMITS("state", "pose", "status")),
    ON_EOS(&Ekf::on_eos, EMITS("status")),
    SERVES(("reset", std_srvs::srv::Trigger), &Ekf::on_reset));
```

`Ekf.cpp` 到此與[範例專案的版本](../../examples/ekf_nav/algorithms/Ekf/Ekf.cpp)內容相同（成員函式的排列順序可能不同）。`ON_EOS` 在第 10 步的離線評估才會用到。

按 **Build**。

## 7.5 放上圖

1. 把四個 algorithm 拖進 `est`，命名為 `kfr`、`pg`、`opt`、`tfm`；把 `nav_tf` 拖進 `io`，命名為 `tf`（TF 輸出不問 topic）。
2. 把面板 `resource` 一組的 `ekf_nav/PoseGraph` 拖進 `est`，改名 `graph`，拉到 `pg.graph`。
3. `kfr.params` 接上 `config://keyframe.yaml`。`pg.params` 要接同一個檔案：在它上面選 **Connect a URI...**，清單會列出圖上已有的 URI，選 `config://keyframe.yaml`，連線即接到畫布上既有的節點。
4. 拉線：`ekf.state` → `kfr.state` 與 `tfm.state`、`kfr.kf` → `pg.kf`、`pg.problem` → `opt.problem`、`opt.result` → `pg.result`、`tfm.tf` → `tf.base`。
5. **檔案。** 在 `ekf.last` 上選 **Connect a URI...**，輸入 `state://last_pose`。在輸出 `ekf.pose` 上以同樣的方式接上 `state://last_pose`（寫入）與 `out://traj/live-{start}.mcap`。

`out://` 對應專案的 `out/` 資料夾，檔名中的 `{start}` 會換成啟動的時間；任何 `.msg` 型別的輸出接到 `.mcap` 檔即會被記錄。這些前綴見[檔案與 URI](../concepts/files.md)。

圖檔新增的部分：

```yaml
boxes:
  est:
    blocks:
      kfr: { algorithm: Keyframer }
      pg: { algorithm: PoseGraphBlock }
      opt: { algorithm: optimize }
      tfm: { algorithm: tf_maker }
    resources:
      graph: { type: ekf_nav/PoseGraph, store: "data://graph/graph.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
  io:
    blocks:
      tf: { ros: nav_tf }
edges:
  - config://keyframe.yaml -> [kfr.params, pg.params]
  - state://last_pose -> ekf.last
  - ekf.state -> [deskew.pose, kfr.state, tfm.state]
  - ekf.pose -> [ros.pose, state://last_pose, out://traj/live-{start}.mcap]
  - graph -> pg.graph
  - kfr.kf -> pg.kf
  - pg.problem -> opt.problem
  - opt.result -> pg.result
  - tfm.tf -> tf.base
```

`graph` 那一行的 `store:` 等選項在文字模式補上：資源在啟動時從 `data://graph/graph.txt` 載入、停止時存回，檔案不存在時建立，開啟前留備份並保留最近 3 份。

此處又有一個環（`pg.problem` → `opt` → `pg.result`）。它成立的理由與上一步不同：`on_result` 沒有 `EMITS`，因此環止於該處。

## 確認

工具列此時出現 `1 warning`：`'ekf' (Ekf): ON_EOS is never called ...`。這是預期的，原因在[第 9 步](09-options.md#92-執行與統計)說明，不影響執行。

按 **Run**，執行一分鐘左右再 **Stop**。

- `ros2 topic echo /tf` 有 `map` → `base_link` 的轉換。
- 停止後，專案下出現 `data/graph/graph.txt`、`state/last_pose` 與 `out/traj/live-<時間>.mcap`。
- 再執行一次：EKF 從上一次停止的位置開始，而不是 `(10, 0)`。

## 延伸閱讀

- [共享資源](../concepts/resources.md)：鎖、版本事件、快照、`fw::File`
- [檔案與 URI](../concepts/files.md)
- [生命週期回呼與資料結束](../concepts/algorithm-class.md#生命週期回呼與資料結束)

---

上一步：[6. 光達與地圖](06-mapping.md)　下一步：[8. 任務](08-mission.md)

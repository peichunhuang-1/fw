[fw 教學](../README.md) › 概念

# Algorithm：class 形式

block 需要保存狀態，或有兩個以上的觸發來源時，以 class 註冊。class 的成員是該 block 實例私有的；如[執行緒與重入](basics.md#執行緒與重入)所述，同一個實例的處理函式不會同時執行，成員不需要加鎖。

## 單一處理函式

只有一個觸發來源時，寫法與函式形式相同，處理函式是 `operator()`。`Keyframer` 記住上一個關鍵幀的位置，移動超過一定距離才送出新的關鍵幀：

```cpp
class Keyframer {
public:
    void operator()(const ekf_nav::EkfState& s, const ekf_nav::KeyframeParams& p, fw::Optional<ekf_nav::KeyPose>& kf) {
        if (have_ && std::hypot(s.x - lx_, s.y - ly_) < p.min_dist) return;
        have_ = true;
        lx_ = s.x;
        ly_ = s.y;
        kf = ekf_nav::KeyPose{++id_, s.x, s.y, s.yaw};
    }

private:
    bool have_ = false;
    double lx_ = 0, ly_ = 0;
    std::uint64_t id_ = 0;
};

FW_REGISTER_ALGORITHM_CLASS(Keyframer,
    INPUTS(("state", ekf_nav::EkfState, trigger, QUEUE(4, drop_oldest)), ("params", ekf_nav::KeyframeParams, latest)),
    OUTPUTS(("kf", ekf_nav::KeyPose, STREAM(64))));
```

block 的註冊名稱就是 class 的名稱，圖上寫 `kfr: { algorithm: Keyframer }`。

## 多個處理函式

EKF 有四路觸發輸入與一個計時器，各自執行不同的處理：IMU 用來預測，輪速、GPS 與掃描匹配的修正量用來更新，計時器每 20 ms 輸出一次狀態。這時每個觸發來源以一個 `ON` 子句宣告自己的處理函式：

**`algorithms/Ekf/Ekf.cpp`**（節錄）

```cpp
class Ekf {
public:
    void on_configure(fw::Optional<const PoseWithCovarianceStamped&> last);
    void on_imu(fw::Msg<sensor_msgs::msg::Imu> m, const ekf_nav::EkfParams& p);
    void on_odom(const nav_msgs::msg::Odometry& o, const ekf_nav::EkfParams& p);
    void on_gps(const sensor_msgs::msg::NavSatFix& f, const ekf_nav::EkfParams& p);
    void on_corr(const ekf_nav::Correction& c, const ekf_nav::EkfParams& p);
    void on_period(ekf_nav::EkfState& state, PoseWithCovarianceStamped& pose, EkfStatus& status);
    void on_eos(EkfStatus& status);
    void on_reset(const std_srvs::srv::Trigger::Request&, fw::Responder<std_srvs::srv::Trigger> r);

private:
    ekf_nav::EkfState s_;
    double last_t_ = 0;
    std::uint64_t gps_ = 0, corr_ = 0;
};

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

有多個處理函式時，每個處理函式必須明確宣告它使用的埠與資源：

| 子句 | 意義 |
|---|---|
| `ON((埠), &Cls::fn, ...)` | 此 `trigger` 埠的資料交給 `fn` 處理 |
| `USES("a", "b")` | `fn` 讀取的 `latest` 埠、存取的資源、可呼叫的呼叫埠 |
| `EMITS("x", "y")` | `fn` 可能送出的輸出 |

沒有列出的一律不可使用。框架藉此得知每個處理函式的依賴，載入時的各項檢查（環、資料結束的順序、資源的取用）才能以處理函式為單位進行，而不必把整個 block 視為一體。

這種寫法有幾項與單一處理函式不同的規定：

- `INPUTS` 只能放 `latest` 埠。`trigger` 埠寫在 `ON(...)` 內，`sync` 埠寫在 `ON_SYNC(...)` 內。
- 宣告了卻沒有任何處理函式 `USES` 的 `latest` 埠，以及沒有任何處理函式 `EMITS` 的輸出，都是編譯錯誤。
- 同一個 `latest` 埠可以被多個處理函式 `USES`，同一個輸出也可以被多個處理函式 `EMITS`。

同一個 block 的資料依**到達順序**處理，不分埠。EKF 因此會依 IMU、輪速、GPS 實際到達的先後更新狀態。框架只保證到達順序；需要依時間戳記重新排序的融合（處理延遲到達的量測），要由演算法自行緩衝與排序。

## 處理函式的參數順序

各種處理函式的參數都依位置對應，順序如下。任何一種的最前面都可以再加上 `fw::Context&`。

| 處理函式 | 參數順序 |
|---|---|
| `ON` | 觸發輸入 → `USES` 依序 → `EMITS` 依序 |
| `ON_SYNC` | 各 `sync` 輸入依序 → `USES` → `EMITS` |
| `SYNC_TIMEOUT` | 各 `sync` 埠的 `fw::Optional<const T&>` → `USES` → `EMITS` |
| `ON_PERIOD`、`ON_EOS` | `USES` → `EMITS` |
| `CALLS` 的回應處理函式 | `const fw::Reply<Srv>&` → `USES` → `EMITS` |
| `SERVES` | `const Srv::Request&` → `fw::Responder<Srv>` → `USES` → `EMITS` |
| `ON_CONFIGURE` 等生命週期回呼 | `USES` |

`USES` 中列出的呼叫埠只是授權，不產生參數。以 `Ekf::on_period` 為例，它沒有 `USES`，`EMITS` 三個輸出，所以參數依序是三個輸出：

```cpp
ON_PERIOD(20ms, &Ekf::on_period, EMITS("state", "pose", "status"))
void on_period(ekf_nav::EkfState& state, PoseWithCovarianceStamped& pose, EkfStatus& status);
```

## ON_PERIOD

`ON_PERIOD` 是與資料處理並存的計時器，語意與 `PERIOD` 相同，也接受 `catchup`。EKF 採用的是一種常見的安排：各個 `ON` 只更新內部狀態，由 `ON_PERIOD` 以固定頻率輸出。輸出的頻率因此與感測器的頻率無關。

## 等待時間的偵測

block 不可重入，因此一個處理函式執行時間較長時，同一個 block 其他埠的資料必須等待。框架在每個統計視窗檢查各 `trigger` 埠的等待時間；若第 95 百分位超過容許值，且主要是被同一個 block 的其他處理函式占用，就提出警告，例如：

```text
[warn] estimator: on_imu(imu) allowed wait 5.0 ms, p95 wait 38.0 ms over 200 samples / 1.0 s, occupied by on_features (mean 40.0 ms); consider splitting the high-rate work into its own block
```

容許值預設為該埠資料的平均到達間隔，即假設每筆資料應在下一筆到達之前處理完。這個門檻可以由開發者指定：

```cpp
ON(("imu", Imu, trigger), &F::on_imu, MAX_WAIT(20ms))            // warn beyond 20 ms
ON(("log", Log, trigger), &F::on_log, MAX_WAIT(fw::unbounded))   // never warn on this port
OPTIONS(MAX_WAIT(fw::unbounded))                                 // never warn on this block
```

圖上也可以覆寫：`max_wait: { imu: 50ms }`。這項警告只供診斷，不改變 block 的健康狀態。出現此警告時，通常應將高頻的工作拆分至另一個 block。

## 生命週期回呼與資料結束

生命週期回呼必須以巨集宣告，框架不依成員函式的名稱偵測：

| 回呼 | 呼叫時機 | 常見用途 |
|---|---|---|
| `ON_CONFIGURE` | 啟動時一次，資料開始流動之前 | 載入模型、開啟裝置、配置記憶體 |
| `ON_ACTIVATE` | 每次開始執行之前 | 重設狀態 |
| `ON_EOS` | 上游的資料全部結束之後 | 輸出最終結果 |
| `ON_DEACTIVATE` | 停止時 | 暫停裝置 |
| `ON_CLEANUP` | 最後 | 釋放資源 |

生命週期回呼可以 `USES` 資源與 `latest` 埠，但此時資料尚未流動，所以它用到的 `latest` 埠必須接到保證有初值的來源（`config://`，或宣告為 `GUARANTEED` 的 plugin 輸出），否則要宣告為 `fw::Optional`。EKF 在 `ON_CONFIGURE` 讀取上一次執行留下的位姿（來自 `state://`，[state://](files.md#state)），第一次執行時沒有這個值，所以參數是 `fw::Optional`：

```cpp
void on_configure(fw::Optional<const PoseWithCovarianceStamped&> last) {
    if (last) {  // state:// from the previous run
        s_.x = last->pose.pose.position.x;
        s_.y = last->pose.pose.position.y;
    } else {
        s_.x = 10;  // where the simulated robot starts
    }
    s_.yaw = M_PI / 2;
}
```

`ON_EOS` 只在資料**真正結束**時呼叫，也就是所有 `trigger` 與 `sync` 上游都送出結束訊號之後。它可以 `USES` 與 `EMITS`。EKF 在重播結束時印出最終的統計並送出最後一筆狀態，供離線評估比對（[離線評估與 job 模式](recording.md#離線評估與-job-模式)）。

接到即時感測器或 ROS topic 的 block，其 `ON_EOS` 永遠不會被呼叫，因為這些來源不會結束；按下 Ctrl-C 是停止，不是資料結束，只會觸發 `ON_DEACTIVATE` 與 `ON_CLEANUP`。`fw check` 會在載入時指出這類永遠不會執行的 `ON_EOS`。必須在停止時完成的收尾工作應放在 `ON_DEACTIVATE`。

對於只在 `ON` 中緩衝資料、於 `ON_PERIOD` 才處理的 block，另須注意：block 結束時計時器先停止，然後才呼叫 `ON_EOS`，所以最後一段尚未處理的資料要在 `ON_EOS` 中處理完。

## ON_SYNC 與 SYNC_TIMEOUT

class 形式以 `ON_SYNC` 宣告一組 `sync` 埠，並可另以 `SYNC_TIMEOUT` 宣告配對逾時的處理函式：某一埠已有資料，超過時限仍等不到可配對的資料時呼叫，已到的埠有值，未到的為空。

```cpp
struct PairBlock {
    void on_pair(const Reading& a, const Reading& b, double& out) { out = a.celsius + b.celsius; }
    void on_lonely(fw::Optional<const Reading&> a, fw::Optional<const Reading&> b, fw::Optional<double>& out) {
        if (a) out = a->celsius;   // degrade, report, or drop
    }
};

FW_REGISTER_ALGORITHM_CLASS(PairBlock,
    OUTPUTS(("out", double)),
    ON_SYNC((("a", Reading), ("b", Reading)), &PairBlock::on_pair, EMITS("out")),
    SYNC_TIMEOUT(200ms, &PairBlock::on_lonely, EMITS("out")),
    OPTIONS(SYNC_EXACT));
```

`ON_SYNC` 內的埠不必寫 `sync`，但整組埠須再以一層括號包住。未宣告 `SYNC_TIMEOUT` 時沒有逾時，配不上的資料依佇列策略淘汰並計入統計。

### 幾組 sync

一個 block 可以有幾個 `ON_SYNC`，每個是一組，各自配對、各有自己的佇列、逾時與統計：

```cpp
class StereoOdometry {
public:
    void on_images(const fw::Image& left, const fw::Image& right, fw::Optional<Pose>& pose);
    void on_wheels(const Wheel& wheel, const Gyro& gyro, fw::Optional<Pose>& pose);
    void on_still(fw::Optional<const Wheel&> wheel, fw::Optional<const Gyro&> gyro);

private:
    Filter filter_;   // one state, updated by both groups
};

FW_REGISTER_ALGORITHM_CLASS(StereoOdometry,
    OUTPUTS(("pose", Pose)),
    ON_SYNC((("left", fw::Image), ("right", fw::Image)), &StereoOdometry::on_images, EMITS("pose"), SYNC_EXACT),
    ON_SYNC((("wheel", Wheel), ("gyro", Gyro)), &StereoOdometry::on_wheels, EMITS("pose"), SYNC_SLOP(5ms)),
    SYNC_TIMEOUT(200ms, &StereoOdometry::on_still));
```

- 每組可以在 `ON_SYNC` 裡寫自己的 `SYNC_EXACT` 或 `SYNC_SLOP(t)`；沒寫的用 `OPTIONS` 的，`OPTIONS` 也沒寫就是沒有上限的近似配對。
- 有兩個以上的 `ON_SYNC` 時，`SYNC_TIMEOUT` 要緊接在它所等的那個 `ON_SYNC` 後面。沒有 `SYNC_TIMEOUT` 的組不會逾時。
- 一個埠只屬於一組：一筆資料只配對一次。
- 哪一組先湊齊就先處理哪一組，同一時間只有一個處理函式在執行，所以成員變數不需要鎖。

兩組資料要更新**同一份狀態**時才需要這樣寫：上例的濾波器依兩種配對湊齊的先後更新。拆成兩個 block，狀態就得放進共享資源，而且更新的先後由排程決定。兩組之間沒有共用的狀態時，拆成兩個 block 比較簡單，也能同時執行。

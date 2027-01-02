[fw 教學](../README.md) › 概念

# 參數

fw 不使用 ROS 的參數機制。參數是 `config/` 之下的 YAML 檔，經由一條普通的連線送到 block 的埠上。因此參數與其他資料使用同一套機制：圖上看得到來源，型別在載入時檢查，檔案修改後自動重新載入。

## 宣告參數結構

參數是一個以 `FW_PARAMS` 描述的 struct。`ekf_nav` 的每個參數結構各有一個標頭檔，例如假感測器共用的 `FakeParams`：

**`params/fake_params.hpp`、`params/ekf_params.hpp`**（節錄）

```cpp
namespace ekf_nav {
struct FakeParams {
    double rate = 0;           // no DEFAULT: the file must give it
    double radius = 10;        // the robot drives a circle of this radius
    double speed = 1;          // m/s
    double noise = 0.01;
    int points = 0;            // lidar only
    double dropout_every = 0;  // gps only: seconds between 3 s outages (0: never)
};

struct EkfParams {
    double q_pos = 0;  // no DEFAULT: the file must give it
    double q_yaw = 0;
    double r_odom = 0;
    double r_gps = 0;
    double corr_gain = 0.2;
};
}  // namespace ekf_nav

FW_PARAMS(ekf_nav::FakeParams,
          FIELD(rate, RANGE(0.1, 2000), DESC("samples per second")),
          FIELD(radius, DEFAULT(10.0), RANGE(1, 1000)),
          FIELD(speed, DEFAULT(1.0), RANGE(0, 10)),
          FIELD(noise, DEFAULT(0.01), RANGE(0, 1)),
          FIELD(points, DEFAULT(0), RANGE(0, 200000)),
          FIELD(dropout_every, DEFAULT(0.0), RANGE(0, 100000)))
FW_PARAMS(ekf_nav::EkfParams,
          FIELD(q_pos, RANGE(0, 10)), FIELD(q_yaw, RANGE(0, 10)),
          FIELD(r_odom, RANGE(0.0001, 100)), FIELD(r_gps, RANGE(0.0001, 1000)),
          FIELD(corr_gain, DEFAULT(0.2), RANGE(0, 1)))
```

每個 `FIELD` 可以附帶下列選項：

| 選項 | 意義 |
|---|---|
| `DEFAULT(v)` | YAML 中可以省略此欄位，省略時取 `v` |
| `RANGE(a, b)` | 數值必須落在範圍內；用於陣列時逐一檢查每個元素 |
| `DESC("...")` | 說明文字，顯示於編輯器 |
| `KEY("name")` | YAML 中的鍵名與成員名稱不同時使用 |

有兩點需要留意。第一，struct 成員的初始值（如 `rate = 0`）**不算預設值**；沒有 `DEFAULT` 的欄位在 YAML 中必須提供，否則載入失敗。上例的 `rate` 即屬此類，因此每個感測器的參數檔都必須指定取樣率。第二，`FW_PARAMS` 必須寫在全域範圍，struct 本身則可以位於 namespace 之內，此時以完整名稱引用。若將 `FW_PARAMS` 寫在 namespace 內，編譯器會報告 `explicit specialization of non-template '...::fw::TypeName'`。

欄位可以是數值、`bool`、`std::string`、`std::array<T, N>`、`std::vector<T>`，或另一個 `FW_PARAMS` 結構（在 YAML 中寫成巢狀的 map）。

對應的參數檔如下：

**`config/sensors/wheel.yaml`**

```yaml
rate: 50
```

**`config/ekf.yaml`**

```yaml
# EKF noise
q_pos: 0.01
q_yaw: 0.001
r_odom: 0.05
r_gps: 1.0
corr_gain: 0.2
```

## 把參數接到 block

driver 以 `PARAMS(T)` 宣告參數，埠名固定為 `params`，在函式內以 `ctx.params<T>()` 取值。

algorithm 的參數埠是一個型別為參數結構的 `latest` 輸入埠，名稱自訂。下面是 EKF 處理輪速的函式，參數以一般的輸入參數傳入：

```cpp
void on_odom(const nav_msgs::msg::Odometry& o, const ekf_nav::EkfParams& p) {
    const double k = s_.cov[0] / (s_.cov[0] + p.r_odom);
    s_.v += k * (o.twist.twist.linear.x - s_.v);
    ++s_.updates;
}
```

圖上以 `config://` 開頭的 URI 作為連線的來源，路徑相對於專案的 `config/` 資料夾：

```yaml
edges:
  - config://sensors/wheel.yaml -> wheel.params
  - config://ekf.yaml           -> ekf.params
  - config://keyframe.yaml      -> [kfr.params, pg.params]    # 一個檔案給多個 block
```

URI 後面可以加上 `#/路徑` 只取檔案的一部分，例如 `config://robot.yaml#/ekf -> ekf.params`；此時埠的型別對應該片段的結構。同一個 URI（含片段）只能對應一種型別。

參數結構的所有欄位都有 `DEFAULT` 時，參數埠可以不接線，全部取預設值；只要有一個欄位沒有 `DEFAULT`，未接線就是載入錯誤。

## 熱更新

參數檔存檔後立即重新載入，新的值從處理函式的**下一次**呼叫開始生效；一次呼叫的過程中參數不會改變。檔案內容有誤時保留原值，並把該來源標為 degraded，修正後自動恢復。

driver 則在下一次呼叫 `ctx.params<T>()` 時取得新值。`ekf_nav` 的 GPS 在迴圈內每次重新讀取參數，因此取樣率可以在執行中調整；輪速計只在開頭讀一次，其參數檔的修改要到下次啟動才生效：

```cpp
for (;;) {
    const auto p = ctx.params<ekf_nav::FakeParams>();  // re-read every sample: hot reload
    // ...
}
```

同理，algorithm 中只在 `ON_CONFIGURE` 使用的參數（模型路徑、裝置名稱等）須重新啟動才會生效，因為 `ON_CONFIGURE` 不會重新執行。

## 執行中調整參數

除了直接編輯檔案，也可以先以 `fw params` 試用新值，確認後再寫回檔案。在圖執行時另開一個終端（同樣先 `source install/setup.bash`）：

```bash
fw params set 'config://ekf.yaml#/r_gps' 2.5    # 立即生效，檔案尚未變動
fw params diff                                  # 列出與檔案的差異
fw params commit                                # 寫回檔案；或 fw params discard 放棄
```

各指令的輸出如下。超出 `RANGE` 的值會被拒絕，不會生效：

```text
$ fw params set 'config://ekf.yaml#/r_gps' 2.5
config://ekf.yaml#/r_gps = 2.5: applied, pending (group '(default)'); fw params commit writes it to the file
$ fw params set 'config://ekf.yaml#/r_gps' 5000
fw params set: box 'est': /workspaces/ekf_nav/config/ekf.yaml:1:1: /r_gps: 5000 is outside RANGE(0.0001, 1000)
$ fw params diff
config/ekf.yaml group '(default)'
  /r_gps: 1.0 -> 2.5
$ fw params discard
discarded: config/ekf.yaml /r_gps (2.5)
```

URI 要以單引號包住，因為 `#` 在 shell 中有特殊意義。寫回檔案時保留原有的註解；寫回前的舊檔存於 `.fw/history/`，尚未確認的修改存於 `.fw/pending/`。重新啟動時只讀取 YAML 檔，暫存的修改不會自動套用。

子圖實例讀取的 config 檔，若實例的 config 接腳連接了覆寫檔（[圖檔](../reference/graph-file.md)），以 `<實例>:` 加在 URI 前指定實例；修改暫存於該實例的覆寫檔，`fw params commit` 寫回覆寫檔，而不是子圖讀取的預設檔：

```text
$ fw params set slam:'config://orb_extractor.yaml#/nfeatures' 1000
slam:config://orb_extractor.yaml#/nfeatures = 1000: applied, pending (group '(default)'); fw params commit writes it to the instance's overrides file
$ fw params diff
config/slam.yaml group '(default)'
  /orb_extractor.yaml/nfeatures: (not in the file) -> 1000
```

`fw params diff`、`commit` 與 `discard` 以覆寫檔本身指定（`config://slam.yaml`），不接受 `<實例>:` 的寫法。實例未連接覆寫檔時，`fw params set` 會指出應先連接一個覆寫檔。

## 編輯器裡的表單

在 fw editor 中選取檔案的 `config://` 節點，它的詳情面板就是一份表單，由讀取這個檔案的結構產生：每個欄位附 `UNIT`、`RANGE` 與 `DESC`，依結構的順序排列，並以所屬的群組分開。

- **讀這個檔案的框都沒有在執行**：值立即寫進檔案，和 [`fw params edit`](../reference/commands.md) 相同。註解會保留。和 `DEFAULT` 相同的值不寫；**Default** 把已經寫在檔案裡的值拿掉。
- **讀它的框正在執行**：值送到執行中的框，和 `fw params set` 相同，欄位下方寫出檔案裡目前的值。在工具列的 **unsaved params** 清單 commit 或 discard。
- 超出 `RANGE` 或型別不對的值，在輸入時就拒絕。
- 檔案裡不屬於結構的鍵（例如拼錯的名稱）會列出來，附上 **Take it out**。
- 還沒有的檔案，設定第一個值時建立，或按 **Create with the defaults…** 寫出所有欄位。

有幾個結構讀同一個檔案時，每個結構各有一段。

## 分組與持久化

`GROUP` 把欄位分組，一組是寫回檔案的最小單位，必須一起寫回或一起放棄。例如外參的旋轉與平移應放在同一組，以免只存了一半：

```cpp
FW_PARAMS(ControllerParams,
    GROUP("motion", PERSIST(ask),
          FIELD(mode, DESC("slow or fast")),
          FIELD(max_speed, RANGE(0, 500))),
    GROUP("debug", PERSIST(never),
          FIELD(verbose, DEFAULT(false))),
    FIELD(scale, DEFAULT(1.0)))
```

| 設定 | 意義 |
|---|---|
| `PERSIST(ask)` | 執行中的修改經確認後才寫回檔案。未分組的欄位屬於預設群組，行為相同 |
| `PERSIST(never)` | 只在本次執行有效，永不寫回，適合除錯開關 |
| `APPLY(immediate)` | 演算法提出的新值不經確認即生效（見下） |

`fw params commit --group motion` 只寫回指定的群組。

## 由演算法提出參數

線上標定等演算法會計算出新的參數值。把它的輸出接到 `config://`，就成為一項**提案**：

```yaml
edges:
  - config://gain.yaml -> tune.gain
  - tune.proposal -> config://gain.yaml
```

提案不會立即生效，而是和 `fw params set` 的修改一樣列在 `fw params diff` 中，標示為 `proposed by an algorithm`，經 `fw params commit` 確認後才寫入檔案並生效。只有所屬群組宣告了 `APPLY(immediate)` 時才略過確認。

## 來自機器人的硬體參數

機器人的硬體（輪半徑、輪距、馬達的最高轉速）不是專案的參數，而是機器人的，寫在它的 `robot.yaml`（[模擬：機器人的硬體參數](sim.md#機器人的硬體參數)）。block 用 `FW_HARDWARE` 宣告它需要哪些，名字與單位用自己的：

```cpp
struct DriveGeometry { double wheel_radius = 0; double track = 0; double max_speed = 0; };
FW_HARDWARE(ekf_nav::DriveGeometry,
            FIELD(wheel_radius, UNIT("m"), DESC("wheel radius")),
            FIELD(track, UNIT("m")),
            FIELD(max_speed, UNIT("rad/s")))
```

- 它和參數一樣是 `latest` 輸入，只能從 `robot://<robot>/hardware` 接入；`config://` 檔案不能接它。
- 欄位不能有 `DEFAULT` 或 `RANGE`，也沒有 `GROUP`；數字欄位一定要寫 `UNIT`（`m cm mm rad deg s ms kg m/s rad/s rpm N N*m A V Hz 1`）。違反時編譯失敗。
- 欄位是數字、數字的 list、`bool` 或 `std::string`。fw 依欄位名稱（或 block 的 `hardware:` 指定的名稱）取機器人的項目，並換算成欄位的單位。
- 它是唯讀的：`fw params set` 與 proposal 都不會作用在它上面。
- `fw scaffold DriveGeometry --kind hardware --field wheel_radius:double:m ...` 寫出這樣的結構（[工具](../reference/tools.md#fw-scaffold)）。編輯器裡是 robot 節點的 **New struct…**，或 **New block…** 的種類 **hardware**，機器人的項目可以直接加為欄位（[模擬](sim.md)）。

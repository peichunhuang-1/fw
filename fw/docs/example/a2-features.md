[fw 教學](../README.md) › [範例教學](README.md) › A2. 特徵擷取與匹配

# A2. 特徵擷取與匹配

這一章完成後，`my_slam` 的每一對雙目影像都擷取出 ORB 特徵，並在左右兩眼之間匹配，算出每個特徵的深度。擷取在 GPU 上執行（沒有 GPU 時在 CPU 上），兩個 block 共用同一個 GPU。

這一章用到這些前面沒有用過的東西：

- **自訂型別**：只在框內傳遞的 C++ 型別，以指標傳遞，不複製
- **class 形式的 algorithm** 與 **`sync`**：兩個輸入依時間戳記配成一對才處理
- **佇列**：處理不及時丟棄哪一筆
- **共享資源**：GPU 是框的資源，多個 block 讀取同一個
- **平行運算**：`fw::parallel_for`

## A2.1 型別

特徵是 `orb::Features`（`types/orb/features.hpp`）：keypoint、描述子，以及擷取時建出的影像金字塔。

```cpp
struct Features {
  std::vector<cv::KeyPoint> keypoints;
  cv::Mat descriptors;               // N x 32 CV_8U, keypoint order (cv::ORB bit layout)
  int width = 0, height = 0;
  std::vector<float> scale_factors;
  std::vector<cv::Mat> pyramid;                     // CPU extraction
  std::shared_ptr<const gpu::Pyramid> gpu_pyramid;  // GPU extraction: a GPU buffer, no CPU copy
  std::int64_t extract_start_ns = 0;
};
FW_REGISTER_TYPE(orb::Features, "orb/Features")
```

`FW_REGISTER_TYPE` 給型別一個 ID（`orb/Features`），連線的型別檢查依它比對。沒有第三個引數（`.msg` 形式）：這是行程內型別，含有 OpenCV 矩陣與 GPU buffer 的指標，只在同一個框內傳遞。框內的連線傳遞的是指標：擷取器送出的 `Features`，匹配器收到的是同一個物件，沒有複製也沒有序列化（[資料的所有權與零複製](../concepts/basics.md#資料的所有權與零複製)）。所以 GPU 上的金字塔可以直接交給匹配器的 shader 使用。型別的規則見[資料型別](../concepts/types.md)。

## A2.2 擷取：OrbStereoExtractor

`algorithms/orb_extractor/orb_extractor.cpp` 註冊了兩個 block：單眼的 `OrbExtractor` 與雙目的 `OrbStereoExtractor`。這裡用雙目的：

```cpp
FW_REGISTER_ALGORITHM_CLASS(OrbStereoExtractor,
    INPUTS(("params", OrbExtractorParams, latest)),
    RESOURCES(("gpu", gpu::Device, read)),
    OUTPUTS(("left_features", orb::Features), ("right_features", orb::Features)),
    ON_SYNC((("left", fw::Image), ("right", fw::Image)), &OrbStereoExtractor::on_pair, USES("params", "gpu"),
            EMITS("left_features", "right_features")),
    OPTIONS(SYNC_SLOP(1ms), THREADS(2)));   // one thread per eye
```

- **`ON_SYNC`**：`left` 與 `right` 是一組 `sync` 輸入，時間戳記相差在 `SYNC_SLOP(1ms)` 之內的兩筆配成一對，才呼叫一次 `on_pair`。EuRoC 的兩部相機同步觸發，時間戳記相同。
- **`RESOURCES(("gpu", gpu::Device, read))`**：GPU 是框的共享資源，`read` 表示多個 block 可以同時使用。Vulkan 只要求 queue 一次一個執行緒使用，由 `gpu::Context::submit` 自己加鎖；若宣告為 `write`，整個處理函式（包括 CPU 的部分）都會鎖住裝置。
- **`THREADS(2)`**：這個 block 最多同時用兩個執行緒，給下面的 `parallel_for`。

處理函式：

```cpp
void on_pair(fw::Context& ctx, const fw::Image& left, const fw::Image& right, const OrbExtractorParams& params,
             fw::Read<::gpu::Device> device, orb::Features& left_features, orb::Features& right_features) {
    const ::gpu::Device& dev = *device;
    const fw::Image* images[2] = {&left, &right};
    orb::Features* out[2] = {&left_features, &right_features};
    fw::parallel_for(ctx, 0, 2, [&](std::size_t e) { eye[e].extract(ctx, *images[e], params, dev, *out[e]); }, 1);
    // ... the worse eye's health, reported when it changes
    ctx.report(h, msg);
}
```

- 參數的順序：`sync` 的兩個輸入、`USES` 依序（`params`、`gpu`）、`EMITS` 依序。最前面可以加 `fw::Context&`（[處理函式的參數順序](../concepts/algorithm-class.md#處理函式的參數順序)）。
- 資源以 `fw::Read<T>` 取得，持有期間其他 block 也可以讀，但不能寫。
- `fw::parallel_for` 把兩眼分給框的 worker 平行處理，用的執行緒數不超過 `THREADS`（[Context 與平行運算](../concepts/algorithm-function.md#context-與平行運算)）。
- GPU 不能用時（`backend: auto`），改在 CPU 上擷取，並以 `ctx.report(fw::Health::degraded, ...)` 說明原因：畫布上 block 的圓點變成警告色。

演算法本身（FAST、四分樹的均勻分佈、方向、BRIEF 描述子，以及它們在 Vulkan 上的寫法）見 `algorithms/orb_extractor/docs/ALGORITHM.md`。

## A2.3 匹配：OrbMatcher

```cpp
FW_REGISTER_ALGORITHM_CLASS(OrbMatcher,
    INPUTS(("calib", calib::StereoImuRig, latest), ("params", OrbMatcherParams, latest)),
    OUTPUTS(("match", orb::Match), ("stereo", orb::StereoFrame)),
    RESOURCES(("gpu", gpu::Device, read)),
    ON_SYNC((("left", orb::Features), ("right", orb::Features)), &OrbMatcher::on_pair, USES("calib", "params", "gpu"),
            EMITS("match", "stereo")),
    ON_EOS(&OrbMatcher::on_eos),
    OPTIONS(SYNC_SLOP(1ms)));
```

匹配器也以 `sync` 收兩眼的特徵。`calib` 是 driver 開始時送一次的雙目校正，`latest`：每次處理時讀最新的一筆。輸出 `stereo`（`orb::StereoFrame`）是兩眼的特徵與匹配結果，不含金字塔，給 A3 的 tracking 使用。`ON_EOS` 在資料結束時呼叫一次，這裡用來印出整段的統計。

## A2.4 放上圖

開啟 `graphs/my_slam.graph.yaml`：

1. **資源。** 左側面板的 `resource` 一組列出可以作為共享資源的型別。把 `gpu/Device` 拖進 `main`，改名為 `gpu`。
2. 把 `OrbStereoExtractor` 與 `OrbMatcher` 拖進 `main`，命名為 `orb_extractor`、`orb_matcher`。
3. 拉線：`euroc_mcap_driver.left` → `orb_extractor.left`、`euroc_mcap_driver.right` → `orb_extractor.right`、`orb_extractor.left_features` → `orb_matcher.left`、`orb_extractor.right_features` → `orb_matcher.right`、`euroc_mcap_driver.calib` → `orb_matcher.calib`；再從資源 `gpu` 標題列右側的端點拉到 `orb_extractor.gpu` 與 `orb_matcher.gpu`。讀或寫不畫在圖上，由 block 的宣告決定。
4. 參數：`orb_extractor.params` 接 `config://orb_extractor.yaml`，`orb_matcher.params` 接 `config://orb_matcher.yaml`。
5. 取消 A1 的 `left` 與 `imu` 的 tap。

**佇列。** 擷取一對影像需要一段時間；即時播放時，影像來得比處理得快，`orb_extractor` 的輸入就會排隊。每個 `trigger` 與 `sync` 輸入都有一個佇列，預設深度 1、滿了丟最舊的一筆：永遠處理最新的影像。這裡給兩眼各 3 筆，讓短暫的延遲不致丟影格；`sync` 的兩個輸入要一起丟，否則兩眼留下的影格不同，配不成對。在圖檔把 `orb_extractor` 改成：

```yaml
      orb_extractor: { algorithm: OrbStereoExtractor, queue: { left: 3, right: 3 } }
```

圖檔的內容：

**`graphs/my_slam.graph.yaml`**

```yaml
version: 1
ros_distro: humble
use_sim_time: true
boxes:
  main:
    resources:
      gpu: { type: gpu/Device }
    blocks:
      euroc_mcap_driver: { driver: euroc_mcap_driver }
      # both eyes in one block, the images as a sync pair: a frame is dropped for both eyes or for none
      orb_extractor:     { algorithm: OrbStereoExtractor, queue: { left: 3, right: 3 } }
      orb_matcher:       { algorithm: OrbMatcher }
edges:
  - config://euroc_mcap_driver.yaml -> euroc_mcap_driver.params
  - config://orb_extractor.yaml -> orb_extractor.params
  - config://orb_matcher.yaml -> orb_matcher.params
  - euroc_mcap_driver.left -> orb_extractor.left
  - euroc_mcap_driver.right -> orb_extractor.right
  - euroc_mcap_driver.calib -> orb_matcher.calib
  - orb_extractor.left_features -> orb_matcher.left
  - orb_extractor.right_features -> orb_matcher.right
  - gpu -> [orb_extractor.gpu, orb_matcher.gpu]
taps:
  - { output: euroc_mcap_driver.groundtruth, publish: true }
```

佇列、`sync` 與資源的規則見 [Algorithm：函式形式](../concepts/algorithm-function.md#佇列)與[共享資源](../concepts/resources.md)。

## A2.5 執行

按 **Run**。點選 `orb_extractor`，詳情面板列出：

- `on_pair` 的頻率（約 20 Hz）與執行時間的分佈。
- 每個輸入的佇列：累計收到、處理與丟棄的筆數。執行時間超過 50 ms 時，丟棄的筆數開始增加。
- 健康狀態：有 Vulkan 的 GPU 時是 `ok`。沒有時（例如 macOS 上的 Docker）改用 CPU 的實作，健康狀態是 `degraded`，訊息為 `GPU failed, using the CPU: gpu/Device: no Vulkan GPU with a compute queue`；兩者擷取的特徵相同，CPU 的較慢。

點選 `orb_matcher`，看到 `on_pair` 的頻率與 `orb_extractor` 相同。資料播完時（約 3 分鐘），`orb_matcher` 的 `ON_EOS` 在終端機印出整段的統計。

`orb::Features` 是行程內型別，不能 tap；要觀察特徵本身，看詳情面板的統計，或讓 block 另外輸出一個訊息型別（例如畫上 keypoint 的影像）。

## 確認

- `fw check graphs/my_slam.graph.yaml` 印出 `ok (1 box(es), 3 block(s))`。
- 執行中 `orb_matcher` 的 `on_pair` 約 20 Hz。

## 延伸閱讀

- [Algorithm：class 形式](../concepts/algorithm-class.md)：`ON_SYNC`、處理函式的參數順序
- [Algorithm：函式形式](../concepts/algorithm-function.md)：佇列、`sync`、Context 與平行運算
- [共享資源](../concepts/resources.md)：宣告與使用、鎖
- [資料型別](../concepts/types.md)：行程內型別

---

上一步：[A1. 讀取錄製檔](a1-bag-driver.md)　下一步：[A3. Tracking 與 local mapping](a3-tracking-mapping.md)

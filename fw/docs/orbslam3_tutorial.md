# 教學：用 fw 寫出 ORB-SLAM3 的架構

這份教學從空專案開始，一步步把雙目 + IMU 版的 ORB-SLAM3 拆成 fw 的 block，最後得到一個可以編譯、可以跑、可以錄製與重播的完整骨架。演算法內部都先寫成 `TODO`，並標出對應的 ORB-SLAM3 原始碼位置；要學的是架構怎麼搭，不是 SLAM 怎麼算。

讀之前請先照 [`usage.md`](usage.md) 第 2～4 節把環境建好，能跑起 `graphs/example.graph.yaml`。規則的完整定義在 [`robot-framework-plan.md`](../../robot-framework-plan.md)，文中的「plan」都是指它。以下所有指令都在開發容器的專案資料夾內執行。

**第 1～13 章的每個檔案與指令，都從這份文件原樣抽出來，在 `fw-humble:0.1.0`（arm64）逐章編譯、執行過。** 輸出範例是實際跑出來的。只有第 14 章（把 TODO 換成真演算法）沒有實測，該章開頭會再說明。

| 章 | 內容 | 你會學到 |
|---|---|---|
| [1](#1-先設計再寫程式) | 先設計 | 執行緒怎麼拆成 block、怎麼分框、資料放埠還是放資源 |
| [2](#2-建專案與設定建置) | 建專案 | `CMakeLists.txt`、`package.xml` 每一行的用途，第三方函式庫、`.msg` 放哪 |
| [3](#3-型別) | 型別 | 什麼時候用 `.msg`、行程內型別、`TypeAdapter`、`VIEW` |
| [4](#4-參數) | 參數 | `FW_PARAMS` 的規則、YAML、一個檔案接多個埠 |
| [5](#5-driver感測器) | driver | 接 SDK、時間戳記、停得下來 |
| [6](#6-第一段資料流前端) | 前端 | 函式 block、函式簽名的規則、`sync`、第一次跑起來 |
| [7](#7-多個觸發埠imu-預積分) | IMU | 多個處理函式、`ON`、`STREAM` |
| [8](#8-共享資源與回饋tracking-與-local-mapping) | Tracking | `fw::Shared`、class block、可選輸出、環、filesystem plugin |
| [9](#9-後端鎖外計算) | 後端 | 鎖外長計算、丟棄策略、`THREADS`、零複製轉送 |
| [10](#10-存檔與觀測) | 存檔與觀測 | `store:`、定時 block、tap、健康狀態 |
| [11](#11-接上-ros跨行程) | 接 ROS | 跨框、ROS 輸出、ROS service |
| [12](#12-錄製重播離線評估) | 重播 | 換掉 driver、`use_sim_time`、job 模式 |
| [13](#13-加新-block-的固定流程) | 流程 | 之後每加一個 block 要做的事 |
| [14](#14-把-todo-換成真的演算法) | 填演算法 | ORB-SLAM3 的跨執行緒呼叫要怎麼改（未實測） |
| [15](#15-錯誤訊息對照表) | 排錯 | 實際跑出來的錯誤訊息與解法 |

## 1. 先設計，再寫程式

fw 專案最重要的決定都在寫第一行之前：**哪些東西是 block、誰跟誰同框、資料走埠還是放資源**。這三件事定了，後面幾乎是填空。

### 1.1 ORB-SLAM3 原本長什麼樣

`System` 開三條主要執行緒，共用一個由許多 mutex 保護的 `Atlas`（`src/System.cc`）：

```text
TrackStereo() ──► Tracking（呼叫者的執行緒）
                     │ mpLocalMapper->InsertKeyFrame()
                     ▼
                  LocalMapping 執行緒 ──（局部 BA 就在這條執行緒上跑）
                     │ mpLoopCloser->InsertKeyFrame()
                     ▼
                  LoopClosing 執行緒 ──► 另開 GBA 執行緒
     三者都直接讀寫 Atlas，並互相呼叫：AcceptKeyFrames()、RequestStop()、UpdateFrameIMU()...
```

要搬到 fw，最大的改變是**執行緒消失了**。排程器決定誰在哪條 worker 上跑，block 之間只能透過埠和資源溝通，不能互相呼叫。

### 1.2 拆分的五個判斷

每個功能依序問這五個問題：

1. **有獨立的計算、輸入輸出講得清楚嗎？** 是就做成一個 block。左右影像的 ORB 抽取是，雙目匹配也是。
2. **主動產生資料（有自己的迴圈），還是被資料叫起來？** 主動的是 driver（相機、IMU），其他是 algorithm。
3. **有狀態嗎？** 沒有就寫成函式，有就寫成 class。class 的成員只屬於這個 block，別人碰不到。
4. **會跑很久嗎，又需要共享狀態？** 資源的鎖在整次呼叫期間都持有，所以長計算不可以直接拿鎖。拆成三段：短鎖把資料**複製**出來 → 不碰資源的純函式計算 → 短鎖**寫回**。local BA 和 GBA 都這樣拆。
5. **這份狀態是多方都要改，還是只有一方改？** 只有一方改、其他人要讀快照，走輸出埠；多方要讀寫，才做成 `fw::Shared` 資源。Atlas 屬於後者。

### 1.3 拆出來的結果

| 實例 | 註冊名稱 | 寫法 | 觸發 | Atlas | 對應 ORB-SLAM3 |
|---|---|---|---|---|---|
| `cam` | `stereo_camera` | driver | 自己的迴圈 | | `TrackStereo()` 的呼叫者 |
| `imu` | `imu` | driver | 自己的迴圈 | | `GrabImuData()` 的呼叫者 |
| `orb_l`、`orb_r` | `orb_extract` | 函式，可重入 | 影像 | | `ORBextractor`（同一份程式兩個實例） |
| `match` | `stereo_match` | 函式 | 左右特徵配對 | | `Frame::ComputeStereoMatches` |
| `preint` | `ImuPreintegrate` | class，2 個處理函式 | IMU 或 frame | | `Tracking::PreintegrateIMU` |
| `tracking` | `Tracking` | class | frame 與預積分配對 | 讀 | `Tracking::Track` |
| `lm` | `local_mapping` | 函式 | 新 keyframe | **寫** | `LocalMapping::Run` 的建圖部分 |
| `lba` | `local_ba` | 函式 | 局部 window | | `Optimizer::LocalInertialBA` |
| `loop` | `loop_detect` | 函式 | keyframe | 讀 | `LoopClosing::NewDetectCommonRegions` |
| `gba` | `global_ba` | 函式，多執行緒 | 迴路問題 | | `Optimizer::GlobalBundleAdjustemnt` |
| `apply` | `AtlasApply` | class，3 個處理函式 | BA 結果、修正、重置 | **寫** | `CorrectLoop` 與 BA 的寫回 |
| `export` | `map_export` | 函式 | 每秒 | 讀 | `Viewer`（改成輸出點雲） |
| `reset` | `reset_in` | ROS service | 外部呼叫 | | `System::Reset` |
| `ros` | `slam_ros_out` | ROS 輸出 | 跨框送達 | | 對外 topic |

實例名稱寫在圖上，同一種 block 可以有多個實例；註冊名稱來自巨集的第一個參數（函式名或 class 名，**大小寫要一致**，所以是 `algorithm: Tracking`，不是 `tracking`）。

資料流如下，資源另外標在最後一行：

```text
框 slam（下圖中 ros 以外全部）；框 io（只有 ros）

 cam.left  ─► orb_l ─┐
 cam.right ─► orb_r ─┴► match ─┬──────────────► tracking ─ pose, state ───────────► 框 io: ros ─► /slam/pose
                               └► preint ─preint─►  ▲  │                                       ─► /slam/state
 imu ──────────────────────────────┘                │  │ new_kf
                                       lm.done ─────┤  ▼
                                                    │  lm ─ window ─► lba ─ result ─┐
                               apply.version ───────┘  │                            ▼
                                                       └ to_loop ─► loop ─► gba ─► apply ◄── reset ◄─ /slam/reset

 export（每秒）─ cloud ───────────────────────────────────────────────────────────► 框 io: ros ─► /slam/map

 資源 atlas：tracking、loop、export 讀；lm、apply 寫
```

### 1.4 分框

一個框是一個行程。規則只有兩條，都會由載入檢查把關：

- **用到同一個資源的 block 必須同框**，所以碰 Atlas 的五個都在 `slam`。
- **跨框的型別必須有 `.msg` 形式**。`KeyFrame`、`LocalBaProblem` 內含 `cv::Mat` 與指標，不適合序列化，所以它們連接的 block 也留在 `slam`。

剩下要不要分框是你的選擇。分框的好處是崩潰隔離與可以調整優先權，代價是序列化。這裡把對外輸出獨立成 `io` 框並調低優先權：ROS 那端卡住或掛掉，SLAM 本體不受影響。

### 1.5 埠的型別先想好

| 資料 | 選擇 | 原因 |
|---|---|---|
| 影像 | `fw::Image` | 框架提供，框內零複製，需要時可錄、可跨框 |
| IMU、位姿、點雲 | `sensor_msgs::msg::Imu` 等 | 現成的 `.msg` 直接當內部型別，最省事 |
| 特徵、frame、keyframe、BA 問題 | 自訂行程內 struct | 只在框內流動，不需要序列化 |
| 追蹤狀態、地圖摘要 | 自訂 `.msg` | 要給 ROS 看，但沒有現成訊息 |
| Atlas | 自訂行程內 struct，加 `VIEW` | 不可能序列化整份；tap 只看摘要 |
| 參數 | `FW_PARAMS` 結構 | 由 YAML 驗證與熱更新 |

第 3 章有完整的選擇方式。

## 2. 建專案與設定建置

```bash
fw new orbslam3_fw        # 在容器外的做法見 usage.md 第 3 節
cd orbslam3_fw
rm -rf drivers/example_* algorithms/example graphs/example*
```

專案根目錄就是一個 ament package，同時也是 colcon 工作區。

### 2.1 `package.xml`

**`package.xml`**

```xml
<?xml version="1.0"?>
<?xml-model href="http://download.ros.org/schema/package_format3.xsd" schematypens="http://www.w3.org/2001/XMLSchema"?>
<package format="3">
  <name>orbslam3_fw</name>
  <version>0.0.1</version>
  <description>ORB-SLAM3 as fw blocks</description>
  <maintainer email="you@example.com">you</maintainer>
  <license>GPLv3</license>

  <buildtool_depend>ament_cmake</buildtool_depend>
  <buildtool_depend>rosidl_default_generators</buildtool_depend>
  <exec_depend>rosidl_default_runtime</exec_depend>
  <member_of_group>rosidl_interface_packages</member_of_group>

  <depend>std_msgs</depend>
  <depend>sensor_msgs</depend>
  <depend>geometry_msgs</depend>
  <depend>std_srvs</depend>

  <export>
    <build_type>ament_cmake</build_type>
  </export>
</package>
```

- 每個 `find_package` 的 ROS 套件都要有對應的 `<depend>`。
- 有 `msg/` 時，`rosidl_default_generators`、`rosidl_default_runtime` 和 `<member_of_group>` 這三行都要加。少了 `member_of_group` 會得到 `Packages installing interfaces must include '<member_of_group>rosidl_interface_packages</member_of_group>'`。

### 2.2 `CMakeLists.txt`

**`CMakeLists.txt`**

```cmake
cmake_minimum_required(VERSION 3.16)
project(orbslam3_fw LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(ament_cmake REQUIRED)
find_package(fw REQUIRED)
find_package(rosidl_default_generators REQUIRED)
find_package(std_msgs REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(geometry_msgs REQUIRED)
find_package(std_srvs REQUIRED)
find_package(OpenCV REQUIRED COMPONENTS core)

# The .msg types of this project (msg/): needed by whatever crosses a box, is recorded, or goes to ROS
rosidl_generate_interfaces(${PROJECT_NAME}
  msg/TrackingState.msg
  msg/AtlasSummary.msg
  DEPENDENCIES std_msgs)
rosidl_get_typesupport_target(slam_msgs_target ${PROJECT_NAME} rosidl_typesupport_cpp)

# The algorithm core; libs/ is not collected by fw_add_blocks()
add_subdirectory(libs/orbslam3_core)

fw_add_blocks(LIBRARIES
  fw::ros
  fw::image
  orbslam3_core
  ${slam_msgs_target}
  ${sensor_msgs_TARGETS}
  ${geometry_msgs_TARGETS}
  ${std_srvs_TARGETS})

ament_package()
```

每一處都有踩過的理由：

| 寫法 | 為什麼 |
|---|---|
| `LANGUAGES C CXX` | rosidl 會產生 C 程式碼。`fw new` 已經這樣寫；舊版產生的專案是 `LANGUAGES CXX`，要自己加上 C，否則得到 `Cannot determine link language for target "orbslam3_fw__rosidl_generator_c"` |
| `rosidl_generate_interfaces` 在 `fw_add_blocks` 之前 | blocks 要用到它產生的標頭 |
| `rosidl_get_typesupport_target` | 取得「這個專案自己的 `.msg`」的連結目標，別的套件用 `_TARGETS`，自己的要這樣取 |
| `fw::ros` | 用到任何 ROS 型別、ROS 邊界 block、tap 就要連 |
| `fw::image` | 用到 `fw::Image` 就要連，否則建置最後一步報 `undefined symbol: ...image_to_ros...` |
| `${sensor_msgs_TARGETS}` | **`.msg` 套件連 `_TARGETS`**，它會一併帶入標頭路徑。`_LIBRARIES` 只有函式庫：`std_srvs` 用 `_LIBRARIES` 會得到 `fatal error: std_srvs/srv/trigger.hpp: No such file or directory`（`fw::ros` 自己依賴的套件會剛好被帶到，所以有時候也能過，不要依賴這件事） |
| `add_subdirectory(libs/orbslam3_core)` | `fw_add_blocks` 只收 `drivers/`、`algorithms/`、`types/`、`params/`、`filesystem/plugins/`，其他資料夾不會自動編譯 |

要對 blocks 再加編譯設定，`fw_add_blocks` 之後可以用它留下的變數：

```cmake
target_include_directories(${FW_BLOCKS_TARGET} PRIVATE /some/include)
```

`fw_add_blocks` 編完會立刻載入 `.so` 產生 manifest，所以**連結少了東西會在建置時就失敗**，訊息是 `fw manifest: cannot load ...: undefined symbol: ...`。這是好事：不必等到執行才發現。第 15 章有解法。

### 2.3 自訂 `.msg`

要給外部看的型別放在 `msg/`，產生的 C++ 型別是 `orbslam3_fw::msg::TrackingState`，標頭是 `orbslam3_fw/msg/tracking_state.hpp`（檔名由 CamelCase 轉成 snake_case）。

**`msg/TrackingState.msg`**

```text
uint8 NOT_INITIALIZED=0
uint8 OK=1
uint8 LOST=2

uint8 state
uint32 tracked_points
uint64 frames
```

**`msg/AtlasSummary.msg`**

```text
uint32 maps
uint64 keyframes
uint64 map_points
uint64 version
```

**為什麼放在同一個 package：** 專案根目錄本身就是 package，colcon 找到它就不再往子資料夾找，放在 `orbslam3_fw/slam_msgs/` 不會被建置。同一個 package 最簡單；真的要獨立成另一個 package（例如要給別的專案用），工作區要往上提一層，兩個 package 並列放在 `src/` 下。

### 2.4 演算法核心放 `libs/`

**原則：核心不認識 fw。** block 只是薄薄一層轉接，這樣演算法可以單獨測試，也可以從上游合併更新。

**`libs/orbslam3_core/CMakeLists.txt`**

```cmake
add_library(orbslam3_core STATIC src/orb_extractor.cpp)
# Linked into the blocks' shared library: without this the link fails with "recompile with -fPIC"
set_target_properties(orbslam3_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(orbslam3_core PUBLIC include)
target_link_libraries(orbslam3_core PUBLIC ${OpenCV_LIBS})
```

**`libs/orbslam3_core/include/orbslam3_core/orb_extractor.hpp`**

```cpp
#pragma once

#include <vector>

#include <opencv2/core.hpp>

namespace orbslam3_core {

struct OrbSettings {
    int n_features = 1200;
    float scale_factor = 1.2f;
    int n_levels = 8;
};

// No fw here: the core knows nothing about the framework
void extract_orb(const cv::Mat& image, const OrbSettings& settings, std::vector<cv::KeyPoint>& keypoints,
                 cv::Mat& descriptors);

}  // namespace orbslam3_core
```

**`libs/orbslam3_core/src/orb_extractor.cpp`**

```cpp
#include "orbslam3_core/orb_extractor.hpp"

namespace orbslam3_core {

void extract_orb(const cv::Mat& image, const OrbSettings& settings, std::vector<cv::KeyPoint>& keypoints,
                 cv::Mat& descriptors) {
    // TODO: ORB_SLAM3::ORBextractor::operator() (src/ORBextractor.cc)
    (void)image;
    keypoints.assign(static_cast<std::size_t>(settings.n_features), cv::KeyPoint());
    descriptors = cv::Mat::zeros(settings.n_features, 32, CV_8UC1);
}

}  // namespace orbslam3_core
```

靜態或動態函式庫怎麼選：

- **靜態（這裡的做法）：** 直接連進 blocks 的 `.so`。要 `POSITION_INDEPENDENT_CODE ON`，少了它在 amd64 上會得到 `recompile with -fPIC`（arm64 上可能照樣能過，所以不要靠測試發現）。
- **動態：** 還要加 `install(TARGETS orbslam3_core LIBRARY DESTINATION lib)`。不裝的話建置會過（建置時找得到），但 `fw check` 與執行時報 `cannot load ...: liborbslam3_core.so: cannot open shared object file`。

### 2.5 系統套件

基底映像已有 Eigen 3.4、OpenCV 4.5。其他依賴加在專案的 `.devcontainer/Dockerfile`，再執行 `Dev Containers: Rebuild Container`：

```dockerfile
FROM fw-humble:0.1.0
RUN apt-get update \
 && apt-get install -y --no-install-recommends libboost-serialization-dev libssl-dev \
 && rm -rf /var/lib/apt/lists/*
```

上面這兩個是 ORB-SLAM3 存地圖要用的（`-lboost_serialization -lcrypto`）。Pangolin 不用裝，視覺化不在 SLAM 行程內。硬體裝置加在 `.devcontainer/devcontainer.json` 的 `runArgs`，例如 `"--device=/dev/video0"`。

## 3. 型別

### 3.1 怎麼選

依序問：

1. **已經有合適的 `.msg` 嗎？** 直接用。不需要註冊，可以錄、可以跨框：`sensor_msgs::msg::Imu`。
2. **它需要離開框嗎（跨框、錄完整內容、給 ROS）？**
   - 不需要 → **行程內型別**：一般的 struct，加一行 `FW_REGISTER_TYPE`。絕大多數內部型別屬於這種。
   - 需要 → 寫自己的 `.msg`（第 2.3 節），block 直接用產生的型別。
3. **只有在序列化時才想轉換，框內要用原生型別？** 用 `rclcpp::TypeAdapter`。`fw::Image` 是這樣：框內 `cv::Mat` 零複製，跨框才轉成 `sensor_msgs/Image`。這是最麻煩的選項，只在原生型別很重、而且有語意對等的 `.msg` 時才值得。
4. **不能序列化，但想看個大概？** 行程內型別加 `VIEW`：單向、可有損地轉成某個 `.msg`，只給 tap 用。

### 3.2 常見的誤區：把特徵硬接到 `sensor_msgs/Image`

參考 `fw/ros/msgs/image.hpp` 寫自訂型別時，很容易照抄成這樣：

```cpp
// Do not do this
template <>
struct rclcpp::TypeAdapter<orb::Features, sensor_msgs::msg::Image> { ... };
FW_REGISTER_TYPE(orb::Features, "orb/Features", sensor_msgs::msg::Image)
```

`TypeAdapter` 的意思是「這個型別**就是**那個訊息的另一種表示法」。特徵不是影像，這樣宣告後 `ros2 topic echo` 與 RViz 都會把描述子當影像解讀，轉換函式也要自己實作，沒定義就是 `undefined symbol`。

特徵只在 `slam` 框內流動，**它根本不需要 `.msg` 形式**。寫成行程內型別就好，下面一行註冊搞定。如果之後真的想看特徵，加一個 `FeatureSummary.msg` 和 `VIEW`，或另外開一個 block 輸出可序列化的版本。

### 3.3 本專案的型別

**`types/slam_types.hpp`**

```cpp
#pragma once

// The messages between the SLAM blocks. All of them are in-process types: no .msg form, so they cannot cross a box.

#include <cstddef>
#include <cstdint>
#include <vector>

#include <opencv2/core.hpp>

#include "fw/fw.hpp"

namespace slam {

struct KeyFrameId {
    std::uint64_t value = 0;
};

struct MapVersion {
    std::uint64_t value = 0;
};

struct OrbFeatures {
    std::vector<cv::KeyPoint> keypoints;
    cv::Mat descriptors;
};

struct StereoFrame {
    Msg<OrbFeatures> left;   // held, not copied
    Msg<OrbFeatures> right;
    // TODO: the stereo matches (Frame::ComputeStereoMatches: mvuRight, mvDepth)
};

struct ImuPreint {
    std::size_t samples = 0;
    double dt = 0;
    // TODO: IMU::Preintegrated (src/ImuTypes.cc)
};

struct KeyFrame {
    KeyFrameId id;
    Msg<StereoFrame> frame;
    // TODO: the pose, the new map points of a stereo keyframe (Tracking::CreateNewKeyFrame)
};

struct LocalBaProblem {
    KeyFrameId newest;
    std::size_t keyframes = 0;
    // TODO: a copy of the local window (Optimizer::LocalBundleAdjustment / LocalInertialBA read it from the map)
};

struct BaResult {
    KeyFrameId newest;
    // TODO: the optimized poses and points, by id
};

struct LoopProblem {
    KeyFrameId query;
    std::size_t keyframes = 0;
    // TODO: a copy of the pose graph, the Sim3 of the loop (LoopClosing::NewDetectCommonRegions)
};

struct Correction {
    KeyFrameId query;
    // TODO: the corrected poses (LoopClosing::CorrectLoop, RunGlobalBundleAdjustment)
};

}  // namespace slam

// Outside any namespace. The name is the type's ID in the manifest and in the error messages.
FW_REGISTER_TYPE(slam::KeyFrameId, "slam/KeyFrameId")
FW_REGISTER_TYPE(slam::MapVersion, "slam/MapVersion")
FW_REGISTER_TYPE(slam::OrbFeatures, "slam/OrbFeatures")
FW_REGISTER_TYPE(slam::StereoFrame, "slam/StereoFrame")
FW_REGISTER_TYPE(slam::ImuPreint, "slam/ImuPreint")
FW_REGISTER_TYPE(slam::KeyFrame, "slam/KeyFrame")
FW_REGISTER_TYPE(slam::LocalBaProblem, "slam/LocalBaProblem")
FW_REGISTER_TYPE(slam::BaResult, "slam/BaResult")
FW_REGISTER_TYPE(slam::LoopProblem, "slam/LoopProblem")
FW_REGISTER_TYPE(slam::Correction, "slam/Correction")
```

規則：

- `FW_REGISTER_TYPE` **放在全域範圍**（任何 namespace 之外），型別寫完整名稱。
- 型別名稱慣例是 `"專案/名稱"`，它就是 manifest 與錯誤訊息裡顯示的 ID，也是圖上 `type:` 要寫的字串。不可以含 `/msg/`、`/srv/`。
- `.msg` 型別不要註冊，寫了會編譯錯誤。
- 忘了註冊的訊息很明確：`fw: type has no stable type ID; add FW_REGISTER_TYPE(T, "pkg/Name") at global scope`。
- 這些宣告放標頭，由所有用到的 `.cpp` include。`FW_REGISTER_ALGORITHM` 這類 block 的註冊則相反，只放在 `.cpp`。
- 埠的型別不能有頂層逗號（巨集會切開）：`std::map<int, int>` 要先 `using IntMap = std::map<int, int>;`。

`StereoFrame` 裡放的是 `Msg<OrbFeatures>`，不是 `OrbFeatures`。`Msg<T>` 是框架的信封（資料的共享指標加時間戳記），存起來只是參考計數 +1，所以一路傳到 `KeyFrame` 都不會複製描述子。

`types/`、`params/` 底下的 `.cpp` 也會被編譯進 blocks，放實作沒有問題（第 8 章的 `atlas.cpp` 就是）。

## 4. 參數

參數不走 ROS parameter。值只來自 YAML 檔，型別由 `FW_PARAMS` 宣告，啟動時驗證，改檔即熱更新。

**`params/slam_params.hpp`**

```cpp
#pragma once

#include <string>

#include "fw/fw.hpp"

namespace slam {

struct StereoCameraParams {
    std::string device;
    double fps = 20;
    int width = 640;
    int height = 480;
};

struct ImuParams {
    std::string device;
    double rate = 200;
};

struct OrbParams {
    int n_features = 1200;
    double scale_factor = 1.2;
    int n_levels = 8;
};

struct CameraIntrinsics {
    double fx = 0;
    double fy = 0;
    double cx = 0;
    double cy = 0;
    double baseline = 0;
};

}  // namespace slam

// Outside any namespace, after the structure, with the full name
FW_PARAMS(slam::StereoCameraParams,
          FIELD(device, DESC("the camera's device path")),
          FIELD(fps, RANGE(1, 120), DESC("frames per second")),
          FIELD(width, RANGE(1, 4096)),
          FIELD(height, RANGE(1, 4096)))
FW_PARAMS(slam::ImuParams,
          FIELD(device, DESC("the IMU's device path")),
          FIELD(rate, RANGE(1, 2000), DESC("samples per second")))
FW_PARAMS(slam::OrbParams,
          FIELD(n_features, DEFAULT(1200), RANGE(1, 20000)),
          FIELD(scale_factor, DEFAULT(1.2), RANGE(1.01, 2)),
          FIELD(n_levels, DEFAULT(8), RANGE(1, 16)))
FW_PARAMS(slam::CameraIntrinsics,
          FIELD(fx, RANGE(0, 10000)), FIELD(fy, RANGE(0, 10000)),
          FIELD(cx), FIELD(cy),
          FIELD(baseline, RANGE(0, 10), DESC("meters")))
```

**`config/drivers/stereo_camera.yaml`**

```yaml
device: /dev/video0
fps: 20
width: 640
height: 480
```

**`config/drivers/imu.yaml`**

```yaml
device: /dev/ttyUSB0
rate: 200
```

**`config/orb.yaml`**

```yaml
n_features: 1200
scale_factor: 1.2
n_levels: 8
```

**`config/camera.yaml`**

```yaml
intrinsics:
  fx: 458.0
  fy: 457.0
  cx: 367.0
  cy: 248.0
  baseline: 0.11
```

規則：

- **`FW_PARAMS` 必須在全域範圍**、在 struct 定義之後，型別寫完整名稱。寫在 namespace 裡得到的是很難看懂的 `'TypeName' is not a class template` 與 `explicit specialization of non-template 'slam::fw::TypeName'`。看到 `slam::fw::` 這種奇怪的名字，就是這個原因。
- struct 自己可以在 namespace 裡，要放在一個 `.hpp`。不要定義在廠商 SDK 的標頭裡：SDK 用自己的設定結構，在 driver 內轉換，這樣 SDK 換掉時參數不用動。
- 要從 YAML 讀的成員都要有 `FIELD`，型別限數值、bool、string、固定長度陣列、`std::vector` 與巢狀 `FW_PARAMS`。
- `DEFAULT` 決定這個欄位能不能不寫。**全部欄位都有 `DEFAULT` 時，參數埠可以不接線**；否則不接線是載入錯誤。C++ 成員的預設值（`int n = 3`）不算，框架不猜。
- YAML 多寫的鍵、少寫的鍵、型別錯、超出 `RANGE` 都在載入時報錯，並附行列號。

**一個埠接哪份參數寫在圖上，叫做連線：**

```yaml
- config://orb.yaml -> [orb_l.params, orb_r.params]     # 一個檔案給多個埠
- config://camera.yaml#/intrinsics -> [match.cam, tracking.cam]   # 只取檔案的一段（JSON Pointer）
```

一個 URI 只能對應一種結構。要在一個檔案放多種結構，就用 `#/` 指到不同片段。兩台相同型號的相機要用不同設定時，也是這樣：

```yaml
- config://cameras.yaml#/left  -> cam_l.params
- config://cameras.yaml#/right -> cam_r.params
```

參數一律經連線傳入：圖上的 block 沒有 `params:` 鍵，YAML 是唯一的值來源。

## 5. driver：感測器

driver 是一個函式，框架給它專屬執行緒，它跑自己的迴圈。

**`drivers/stereo_camera/stereo_camera.cpp`**

```cpp
// One driver with two ports: both images of a pair carry the same stamp, so stereo_match can pair them exactly.

#include <chrono>

#include "fw/fw.hpp"
#include "fw/ros/msgs/image.hpp"
#include "params/slam_params.hpp"

namespace {

void stereo_camera(fw::DriverContext& ctx) {
    const auto p = ctx.params<slam::StereoCameraParams>();  // a snapshot: reopening the device needs a new configure

    // TODO: open the camera SDK here (p->device). A failure here throws: the box reports the driver's error.
    fw::SystemClock clock;
    const auto period = std::chrono::duration_cast<fw::Duration>(std::chrono::duration<double>(1.0 / p->fps));

    // TODO: replace sleep_for by the SDK's grab with a timeout of about 100 ms. Never block without a timeout:
    // the driver must see ctx.ok() turn false, or the box cannot stop.
    while (ctx.sleep_for(period)) {
        const fw::Time stamp = clock.now();  // TODO: the exposure time from the SDK
        cv::Mat left(p->height, p->width, CV_8UC1, cv::Scalar(0));
        cv::Mat right(p->height, p->width, CV_8UC1, cv::Scalar(0));
        ctx.emit("left", fw::Image{std::move(left), "mono8", "cam_left"}, stamp);
        ctx.emit("right", fw::Image{std::move(right), "mono8", "cam_right"}, stamp);
    }
}

}  // namespace

FW_REGISTER_DRIVER(stereo_camera,
    PARAMS(slam::StereoCameraParams),
    OUTPUTS(("left", fw::Image), ("right", fw::Image)));
```

**`drivers/imu/imu.cpp`**

```cpp
// sensor_msgs/Imu used directly: a .msg type needs no registration, can be recorded and can cross boxes.

#include <chrono>

#include <sensor_msgs/msg/imu.hpp>

#include "fw/fw.hpp"
#include "params/slam_params.hpp"

namespace {

void imu(fw::DriverContext& ctx) {
    const auto p = ctx.params<slam::ImuParams>();
    fw::SystemClock clock;
    const auto period = std::chrono::duration_cast<fw::Duration>(std::chrono::duration<double>(1.0 / p->rate));
    while (ctx.sleep_for(period)) {
        sensor_msgs::msg::Imu sample;  // TODO: read the sensor
        sample.linear_acceleration.z = 9.81;
        ctx.emit("imu", std::move(sample), clock.now());
    }
}

}  // namespace

// STREAM: integrated data, every sample counts. Inputs with no queue of their own take this depth.
FW_REGISTER_DRIVER(imu,
    PARAMS(slam::ImuParams),
    OUTPUTS(("imu", sensor_msgs::msg::Imu, STREAM(800))));
```

要點：

| 主題 | 做法 |
|---|---|
| 迴圈條件 | `while (ctx.ok())` 或 `while (ctx.sleep_for(d))`，兩者在要停止時都會變 false |
| 讀感測器 | **一定要設逾時**（約 100 ms）。無限等待的話，框停不下來，`stop_timeout` 後以結束碼 3 結束 |
| 中途返回 | 框還在跑時 `run()` 返回是錯誤：`run() returned while the box is active without ctx.eos()`。資料有盡頭的 driver（讀檔）在最後呼叫 `ctx.eos()` 再返回 |
| 開不了裝置 | 直接 `throw`。會看到 `block 'cam' reports error (driver): run() threw: cannot open /dev/video0` |
| 時間戳記 | `emit` 的第三個參數，**填感測器的取樣時間**。整個框架的同步都只看它 |
| 參數 | `ctx.params<T>()` 回傳快照，持有期間不變。要熱更新就在迴圈裡重新呼叫；裝置路徑這種只在開頭讀一次，就是改了要重新啟動 |
| 輸出 | 用 `std::move` 交出去，之後不要再碰。下游拿到的都是 const |

### 接廠商 SDK

SDK 的標頭與 `.cpp` 放在 driver 的資料夾就會一起編譯，第三方的預編譯函式庫則要在 `CMakeLists.txt` 的 `fw_add_blocks(LIBRARIES ...)` 列出。幾個容易卡住的地方：

- 只有宣告、沒有定義的類別（例如 `explicit GStreamCamera(const CamConfig&);` 而沒有實作）能過編譯，但建置最後一步會報 `fw manifest: cannot load ...: undefined symbol: _ZN13GStreamCameraC1ERK9CamConfig`。用 `c++filt` 解開符號名稱就知道缺什麼：要嘛補實作，要嘛連上函式庫。
- 標頭用到 `cv::Mat` 就要自己 `#include <opencv2/core.hpp>`，不要靠別的標頭順便帶進來。
- `fw scaffold` 不認得你的自訂型別，會把 `slam/LocalBaProblem` 寫成 `TODO_slam_LocalBaProblem`。這是故意的（不改就編不過），把它換成 C++ 型別名稱即可；scaffold 也不會替你補 `#include`。

### 為什麼是一個 driver 兩個埠，不是兩個相機實例

雙目要配對，配對靠時間戳記。一個 driver 兩個埠可以保證左右用**同一個**曝光時間，下游用 `SYNC_EXACT` 精確配對。

如果硬體真的是兩支各自出圖的相機、時間戳記不會完全相同，就把同一個 mono driver 實例化兩次（`cam_l`、`cam_r`，用第 4 章的片段分開設定），`stereo_match` 改用容忍值：

```cpp
OPTIONS(SYNC_SLOP(5ms))     // pair items within 5 ms of each other
```

**配不起來不是錯誤**，`fw check` 完全正常，`match` 只是一直不被呼叫。時間戳記差 1 ms 配上 `SYNC_EXACT` 就會這樣。框架會在資料開始被丟、卻還沒配成過任何一組時警示一次：

```text
sync block 'match': items are being dropped and no group has formed yet; check that the stamps of its ports line up (warned once)
```

如果是跑到一半才配不起來，這條不會出現（組形成後的跳過是常態，例如兩個埠速率不同），要靠第 10.3 節的 `input_timeout`。

## 6. 第一段資料流：前端

### 6.1 函式 block

**`algorithms/features/orb_extract.cpp`**

```cpp
#include "fw/fw.hpp"
#include "fw/ros/msgs/image.hpp"
#include "orbslam3_core/orb_extractor.hpp"
#include "params/slam_params.hpp"
#include "types/slam_types.hpp"

namespace {

void orb_extract(const fw::Image& image, const slam::OrbParams& p, slam::OrbFeatures& out) {
    orbslam3_core::OrbSettings settings;
    settings.n_features = p.n_features;
    settings.scale_factor = static_cast<float>(p.scale_factor);
    settings.n_levels = p.n_levels;
    orbslam3_core::extract_orb(image.mat, settings, out.keypoints, out.descriptors);
}

}  // namespace

// A pure function: no state, so several calls may run at the same time
FW_REGISTER_ALGORITHM(orb_extract,
    INPUTS(("image", fw::Image, trigger),
           ("params", slam::OrbParams, latest)),
    OUTPUTS(("features", slam::OrbFeatures)),
    OPTIONS(FW_REENTRANT));
```

**`algorithms/features/stereo_match.cpp`**

```cpp
#include "fw/fw.hpp"
#include "params/slam_params.hpp"
#include "types/slam_types.hpp"

namespace {

void stereo_match(Msg<slam::OrbFeatures> left, Msg<slam::OrbFeatures> right, const slam::CameraIntrinsics& cam,
                  slam::StereoFrame& frame) {
    (void)cam;  // TODO: Frame::ComputeStereoMatches (src/Frame.cc)
    frame.left = std::move(left);
    frame.right = std::move(right);
}

}  // namespace

FW_REGISTER_ALGORITHM(stereo_match,
    INPUTS(("left", slam::OrbFeatures, sync),
           ("right", slam::OrbFeatures, sync),
           ("cam", slam::CameraIntrinsics, latest)),
    OUTPUTS(("frame", slam::StereoFrame)),
    OPTIONS(SYNC_EXACT));
```

**函式簽名就是 block 的介面**，框架用模板檢查，寫錯是編譯錯誤。參數順序固定：

```text
[fw::Context& ctx,]  INPUTS 依宣告順序  →  RESOURCES 依宣告順序  →  OUTPUTS 依宣告順序
```

輸入與輸出的寫法決定所有權：

| 參數 | 意思 | 什麼時候用 |
|---|---|---|
| `const T&` | 借用，零複製 | 預設 |
| `Msg<T>` | 持有，零複製，可以存起來，可以 `.stamp()` | 要留著或要讀時間戳記 |
| `T` | 框架複製一份給你改 | 真的要就地修改 |
| `fw::Optional<const T&>`、`fw::Optional<Msg<T>>` | latest 輸入，尚無值時為空 | 沒值也要能跑 |
| `T&`（輸出） | 預設建構後交給你寫，**每次都會送出** | 預設 |
| `fw::Optional<T>&`（輸出） | 沒設值就不送，下游不觸發 | 不一定有結果時 |
| `Msg<T>&`、`fw::Optional<Msg<T>>&`（輸出） | 轉送收到的訊息，保留原時間戳記 | 零複製轉送 |

輸入埠的觸發策略：

| 策略 | 行為 | 例子 |
|---|---|---|
| `trigger` | 來一筆跑一次 | `image` |
| `sync` | 多個埠依時間戳記配對後才跑 | `left` + `right` |
| `latest` | 不觸發，跑的時候取最新值；**沒有值時處理函式不會跑** | 參數、回饋 |

輸出的時間戳記自動繼承觸發它的資料：`orb_extract` 的輸出和輸入影像同一個時間，`stereo_match` 才配得起來。不需要自己傳遞時間。

`FW_REENTRANT` 表示同一個實例可以同時跑多次。只有純函式（或成員唯讀）才可以加。兩個實例 `orb_l`、`orb_r` 本來就能同時跑，它影響的是同一實例來不及處理時。

### 6.2 暫時的探針

行程內型別沒有 topic，也不能 tap。圖還沒接完時，最快的觀察方法是接一個會印東西的 block，記得 `fflush`：

**`algorithms/debug/probes.cpp`**

```cpp
// Temporary sinks: in-process types have no topic and no tap, so while building the graph a printf is the way to look.

#include <cstddef>
#include <cstdio>

#include "fw/fw.hpp"
#include "types/slam_types.hpp"

namespace {

class FrameProbe {
public:
    void operator()(const slam::StereoFrame& frame) {
        if (++count_ % 20 != 0) return;
        std::printf("frame_probe: %zu frames, the last has %zu + %zu features\n", count_, frame.left->keypoints.size(),
                    frame.right->keypoints.size());
        std::fflush(stdout);
    }

private:
    std::size_t count_ = 0;
};

class PreintProbe {
public:
    void operator()(const slam::ImuPreint& preint) {
        if (++count_ % 20 != 0) return;
        std::printf("preint_probe: %zu frames, the last integrated %zu IMU samples\n", count_, preint.samples);
        std::fflush(stdout);
    }

private:
    std::size_t count_ = 0;
};

}  // namespace

FW_REGISTER_ALGORITHM_CLASS(FrameProbe, INPUTS(("frame", slam::StereoFrame, trigger)));
FW_REGISTER_ALGORITHM_CLASS(PreintProbe, INPUTS(("preint", slam::ImuPreint, trigger)));
```

### 6.3 第一張圖

**`graphs/step1_front.graph.yaml`**

```yaml
version: 1
ros_distro: humble
boxes:
  slam:
    workers: 3
    blocks:
      cam:   { driver: stereo_camera }
      orb_l: { algorithm: orb_extract }
      orb_r: { algorithm: orb_extract }
      match: { algorithm: stereo_match }
      probe: { algorithm: FrameProbe }
edges:
  - config://drivers/stereo_camera.yaml -> cam.params
  - config://orb.yaml                   -> [orb_l.params, orb_r.params]
  - config://camera.yaml#/intrinsics    -> match.cam
  - cam.left       -> orb_l.image
  - cam.right      -> orb_r.image
  - orb_l.features -> match.left
  - orb_r.features -> match.right
  - match.frame    -> probe.frame
```

```bash
colcon build && source install/setup.bash
fw check graphs/step1_front.graph.yaml
fw launch graphs/step1_front.graph.yaml      # Ctrl-C 停止
```

```text
graphs/step1_front.graph.yaml: ok (1 box(es), 5 block(s))
...
[fw_container_slam-1] frame_probe: 20 frames, the last has 1200 + 1200 features
[fw_container_slam-1] frame_probe: 40 frames, the last has 1200 + 1200 features
```

每 1 秒一行（20 fps）。**養成習慣：每加一段就跑一次**，一次接完整張圖再除錯會很痛苦。

## 7. 多個觸發埠：IMU 預積分

預積分有兩種事件：IMU 來了要累積，frame 來了要結算輸出。兩個觸發埠不能用單一函式表達（寫了是編譯錯誤），要用 `ON` 各自指定處理函式。

**`algorithms/imu/imu_preintegrate.cpp`**

```cpp
#include <deque>

#include <sensor_msgs/msg/imu.hpp>

#include "fw/fw.hpp"
#include "types/slam_types.hpp"

namespace {

class ImuPreintegrate {
public:
    // Only buffers: never slow, so the blocking detection has nothing to say about it
    void on_imu(Msg<sensor_msgs::msg::Imu> sample) { pending_.push_back(std::move(sample)); }

    void on_frame(Msg<slam::StereoFrame> frame, slam::ImuPreint& out) {
        // TODO: IMU::Preintegrated::IntegrateNewMeasurement (Tracking::PreintegrateIMU)
        // Samples newer than the frame stay for the next one.
        while (!pending_.empty() && pending_.front().stamp().ns <= frame.stamp().ns) {
            ++out.samples;
            pending_.pop_front();
        }
    }

private:
    std::deque<Msg<sensor_msgs::msg::Imu>> pending_;
};

}  // namespace

// Two trigger ports, so two handlers, each declaring what it may touch. The output inherits the frame's stamp.
FW_REGISTER_ALGORITHM_CLASS(ImuPreintegrate,
    OUTPUTS(("preint", slam::ImuPreint)),
    ON(("imu", sensor_msgs::msg::Imu, trigger), &ImuPreintegrate::on_imu, MAX_WAIT(fw::unbounded)),
    ON(("frame", slam::StereoFrame, trigger, QUEUE(8, drop_oldest)), &ImuPreintegrate::on_frame, EMITS("preint")));
```

幾個重點：

- **一個 block 同時只跑一個處理函式**，所以 `pending_` 不用上鎖。這是 class block 最大的好處。
- **宣告多個處理函式之後，每個都要列出自己能碰什麼**：`USES` 是 latest 埠與資源，`EMITS` 是輸出。參數順序是「觸發輸入 → `USES` 依序 → `EMITS` 依序」。沒列的不能用，宣告了卻沒人用則是編譯錯誤。
- **`STREAM(800)` 寫在 driver 的輸出**（第 5 章）：IMU 每筆都要，這裡的 `imu` 埠沒寫佇列，自動採用 800。如果沒有 `STREAM`，預設深度 1 會悄悄丟資料，積分結果就錯了。
- **`MAX_WAIT(fw::unbounded)`**：框架會偵測「資料等太久」並警示。這個處理函式只是緩衝，偵測對它沒有意義，所以明確關掉。
- `frame` 的佇列設 8：這筆如果丟了，下一章的 `tracking` 就少一組配對。寫在 `ON` 裡是這個 block 的預設，圖上也可以覆寫（`queue: { frame: 16 }`）。
- 輸出繼承 **frame** 的時間戳記，所以下一章能用 `SYNC_EXACT` 和 frame 配對。

**`graphs/step2_imu.graph.yaml`**

```yaml
version: 1
ros_distro: humble
boxes:
  slam:
    workers: 3
    blocks:
      cam:    { driver: stereo_camera }
      imu:    { driver: imu }
      orb_l:  { algorithm: orb_extract }
      orb_r:  { algorithm: orb_extract }
      match:  { algorithm: stereo_match }
      preint: { algorithm: ImuPreintegrate }
      probe:  { algorithm: PreintProbe }
edges:
  - config://drivers/stereo_camera.yaml -> cam.params
  - config://drivers/imu.yaml           -> imu.params
  - config://orb.yaml                   -> [orb_l.params, orb_r.params]
  - config://camera.yaml#/intrinsics    -> match.cam
  - cam.left       -> orb_l.image
  - cam.right      -> orb_r.image
  - orb_l.features -> match.left
  - orb_r.features -> match.right
  - match.frame    -> preint.frame
  - imu.imu        -> preint.imu
  - preint.preint  -> probe.preint
```

注意 `match.frame` 這次只接到 `preint.frame`。接多個就寫成清單，資料不會被複製。

```bash
colcon build && source install/setup.bash
fw launch graphs/step2_imu.graph.yaml
```

```text
[fw_container_slam-1] preint_probe: 20 frames, the last integrated 9 IMU samples
```

200 Hz 除以 20 fps，理論上每幀 10 筆。實際跑出來是 7～9 筆（主機越忙越少），因為這裡的 IMU 是用 `sleep_for` 模擬的，頻率會低於 200 Hz；換成真的感測器就看硬體的時鐘。

## 8. 共享資源與回饋：Tracking 與 Local Mapping

### 8.1 Atlas：`fw::Shared` 資源

**`types/atlas.hpp`**

```cpp
#pragma once

// The map shared by the SLAM blocks: a fw::Shared resource, declared under resources: in the graph.

#include <cstdint>
#include <filesystem>
#include <vector>

#include <orbslam3_fw/msg/atlas_summary.hpp>

#include "types/slam_types.hpp"

namespace slam {

struct Atlas {
    // TODO: ORB_SLAM3::Atlas (maps, keyframes, map points, the covisibility graph)
    std::vector<Msg<KeyFrame>> keyframes;
    std::uint64_t restored_keyframes = 0;
    std::uint64_t version = 0;

    std::uint64_t keyframe_count() const { return restored_keyframes + keyframes.size(); }
};

// For store: found through ADL, so they stay in the type's namespace
void fw_save(const Atlas& atlas, const std::filesystem::path& file);
void fw_load(Atlas& atlas, const std::filesystem::path& file);

// For the resource tap: a light summary, computed under the read lock
void atlas_summary(const Atlas& atlas, orbslam3_fw::msg::AtlasSummary& out);

}  // namespace slam

FW_REGISTER_TYPE(slam::Atlas, "slam/Atlas", VIEW(orbslam3_fw::msg::AtlasSummary, &slam::atlas_summary))
```

**`types/atlas.cpp`**

```cpp
#include "types/atlas.hpp"

#include <fstream>
#include <stdexcept>

namespace slam {

void fw_save(const Atlas& atlas, const std::filesystem::path& file) {
    // TODO: System::SaveAtlas (boost serialization)
    std::ofstream(file) << atlas.keyframe_count() << "\n";
}

void fw_load(Atlas& atlas, const std::filesystem::path& file) {
    // TODO: System::LoadAtlas
    std::ifstream in(file);
    if (!(in >> atlas.restored_keyframes)) throw std::runtime_error("not an atlas file: " + file.string());
}

void atlas_summary(const Atlas& atlas, orbslam3_fw::msg::AtlasSummary& out) {
    out.maps = 1;
    out.keyframes = atlas.keyframe_count();
    out.version = atlas.version;
}

}  // namespace slam
```

型別本身沒有什麼特別，**不需要繼承任何東西，也不要自己放 mutex**。「它是共享資源」是由 block 的 `RESOURCES` 與圖上的 `resources:` 決定的。`fw_save`、`VIEW` 第 10 章才用到，先放著。

### 8.2 詞袋：filesystem plugin

ORB 詞袋約 150 MB，載入要好幾秒，多個 block 要用，而且載入後不會變。這種「從檔案來、唯讀」的東西做成 plugin，圖上看起來就是一個資料來源：

**`types/vocabulary.hpp`**

```cpp
#pragma once

#include <string>

#include "fw/fw.hpp"

namespace slam {

struct OrbVocabulary {
    std::string file;
    // TODO: ORB_SLAM3::ORBVocabulary (Thirdparty/DBoW2)
};

}  // namespace slam

FW_REGISTER_TYPE(slam::OrbVocabulary, "slam/OrbVocabulary")
```

**`filesystem/plugins/vocab/vocab.cpp`**

```cpp
// vocab://x is <project>/vocab/x

#include <filesystem>
#include <stdexcept>

#include "fw/fw.hpp"
#include "fw/plugin.hpp"
#include "types/vocabulary.hpp"

namespace {

struct VocabPlugin {
    void on_configure(fw::PluginContext& ctx) {
        if (!std::filesystem::exists(ctx.path())) throw std::runtime_error("no vocabulary at " + ctx.path());
        slam::OrbVocabulary vocabulary;
        vocabulary.file = ctx.path();  // TODO: ORBVocabulary::loadFromTextFile (takes seconds, so once and only here)
        ctx.emit("vocab", std::move(vocabulary));
    }
};

}  // namespace

FW_REGISTER_FS_PLUGIN(VocabPlugin, PREFIX("vocab"),
    ONE_INSTANCE,                                     // the same file is loaded once in the whole graph
    OUTPUTS(("vocab", slam::OrbVocabulary, GUARANTEED)),  // always has a value once configured
    ON_CONFIGURE(&VocabPlugin::on_configure));
```

```bash
mkdir -p vocab
tar -xzf /path/to/ORB_SLAM3/Vocabulary/ORBvoc.txt.tar.gz -C vocab
```

（骨架階段只檢查檔案存在，`echo placeholder > vocab/ORBvoc.txt` 也能跑。大檔案記得加進 `.gitignore`。）

- **前綴就是資料夾名稱**：`vocab://ORBvoc.txt` 對應 `<專案>/vocab/ORBvoc.txt`，不能另外指定。檔案在其他磁碟就用 symlink。
- plugin 在所有 block 之前 configure，這裡丟出的例外會讓框啟動失敗並印出訊息。
- `GUARANTEED` 承諾 configure 完一定有值，用到它的 block 不用處理「還沒有值」的情況。
- `ONE_INSTANCE` 避免同一份大資料被載入兩次。
- 輸出是行程內型別，所以用到它的 block 都要和它同框。

### 8.3 Tracking：class、可選輸出、回饋

**`algorithms/tracking/tracking.cpp`**

```cpp
#include <geometry_msgs/msg/pose_stamped.hpp>
#include <orbslam3_fw/msg/tracking_state.hpp>

#include "fw/fw.hpp"
#include "params/slam_params.hpp"
#include "types/atlas.hpp"
#include "types/slam_types.hpp"
#include "types/vocabulary.hpp"

namespace {

using orbslam3_fw::msg::TrackingState;

class Tracking {
public:
    void operator()(Msg<slam::StereoFrame> frame, const slam::ImuPreint& preint, const slam::OrbVocabulary& vocab,
                    const slam::CameraIntrinsics& cam, const slam::KeyFrameId& lm_done, const slam::MapVersion& map_version,
                    fw::Read<slam::Atlas> atlas, geometry_msgs::msg::PoseStamped& pose,
                    fw::Optional<slam::KeyFrame>& new_kf, TrackingState& state) {
        (void)preint;  // TODO: Tracking::PredictStateIMU
        (void)vocab;   // TODO: Tracking::Relocalization
        (void)cam;
        (void)map_version;  // TODO: Map::GetLastBigChangeIdx: drop the motion model after a big change
        (void)atlas;        // TODO: Tracking::TrackWithMotionModel, TrackLocalMap (under this read lock)
        ++frames_;
        pose.header.frame_id = "map";
        pose.pose.orientation.w = 1;

        state.state = atlas->keyframe_count() > 0 ? TrackingState::OK : TrackingState::NOT_INITIALIZED;
        state.frames = frames_;

        // Tracking only reads the map. A new keyframe, the first one included (Tracking::StereoInitialization), is
        // handed to local_mapping, the writer.
        const bool lm_idle = lm_done.value >= last_sent_;  // LocalMapping::AcceptKeyFrames
        const bool want = frames_ % 10 == 1;               // TODO: Tracking::NeedNewKeyFrame
        if (lm_idle && want) {
            slam::KeyFrame kf;
            kf.id.value = ++last_sent_;
            kf.frame = std::move(frame);
            new_kf = std::move(kf);  // left empty: nothing is sent, nothing downstream runs
        }
    }

private:
    std::uint64_t frames_ = 0;
    std::uint64_t last_sent_ = 0;
};

}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Tracking,
    INPUTS(("frame", slam::StereoFrame, sync),
           ("preint", slam::ImuPreint, sync),
           ("vocab", slam::OrbVocabulary, latest),
           ("cam", slam::CameraIntrinsics, latest),
           ("lm_done", slam::KeyFrameId, latest, INIT(slam::KeyFrameId{})),   // on a cycle: needs a first value
           ("map_version", slam::MapVersion, latest, INIT(slam::MapVersion{}))),
    RESOURCES(("atlas", slam::Atlas, read)),
    OUTPUTS(("pose", geometry_msgs::msg::PoseStamped),
            ("new_kf", slam::KeyFrame, STREAM(16)),
            ("state", TrackingState)),
    OPTIONS(SYNC_EXACT));
```

**讀共享資源。** `fw::Read<slam::Atlas> atlas` 用起來像指標（`atlas->...`、`*atlas`）。框架在呼叫前取讀鎖、返回後放開，你不會碰到鎖。等鎖時也不占 worker。

**可選輸出。** `new_kf` 沒設值就不送，下游不會被觸發。`pose`、`state` 是 `T&`，每次都送。

**回饋取代互相呼叫。** 原本 Tracking 直接問 `mpLocalMapper->AcceptKeyFrames()`；這裡改成 Local Mapping 做完就從 `done` 送出編號，Tracking 比對「我送出的都做完了沒」。

**環。** `tracking.new_kf → lm → lm.done → tracking.lm_done` 是一個環。環有三條規則，都由載入檢查把關：

| 規則 | 意思 |
|---|---|
| R1 | 環上至少一條 `latest`，否則會無限觸發 |
| R2 | 環上的 `latest` 要有初值（`INIT`），否則**兩邊都在等對方的第一筆，永遠啟動不了** |
| R3 | `sync` 埠不能在環上 |

把 `INIT` 拿掉會看到：

```text
error: R2: latest input 'tracking.lm_done' is on a cycle and handler 'tracking.operator()' needs a value to run, so start-up would deadlock; add INIT(value) to the port in 'Tracking' or declare the parameter as fw::Optional<const T&> / fw::Optional<Msg<T>>
```

`latest` 埠沒有接上游也可以，只要有 `INIT`：這一章的 `map_version` 還沒有人送，一直是初值。第 9 章接上。

**Tracking 只讀地圖。** 原版的 `Tracking::StereoInitialization` 與 `CreateNewKeyFrame` 會直接寫 Atlas。這裡一律交給唯一的寫入者 `lm`：第一個 keyframe 就是初始地圖。這樣 tracking 就不必拿寫鎖，也不會擋住其他讀取者。

### 8.4 Local Mapping：寫入資源、轉送

**`algorithms/mapping/local_mapping.cpp`**

```cpp
#include "fw/fw.hpp"
#include "types/atlas.hpp"
#include "types/slam_types.hpp"

namespace {

// The write lock is held for the whole call: only the short edits here. BA runs outside it, on a copy.
void local_mapping(Msg<slam::KeyFrame> kf, fw::Write<slam::Atlas> atlas, slam::LocalBaProblem& window,
                   fw::Optional<Msg<slam::KeyFrame>>& to_loop, slam::KeyFrameId& done) {
    // TODO: LocalMapping::ProcessNewKeyFrame, MapPointCulling, CreateNewMapPoints, SearchInNeighbors
    atlas->keyframes.push_back(kf);

    window.newest = kf->id;  // TODO: copy the local window out of the atlas
    window.keyframes = atlas->keyframes.size();
    done = kf->id;
    to_loop = std::move(kf);  // the same keyframe, no copy
}

}  // namespace

FW_REGISTER_ALGORITHM(local_mapping,
    INPUTS(("new_kf", slam::KeyFrame, trigger)),
    RESOURCES(("atlas", slam::Atlas, write)),
    OUTPUTS(("window", slam::LocalBaProblem),
            ("to_loop", slam::KeyFrame, STREAM(16)),
            ("done", slam::KeyFrameId)));
```

- `fw::Write<slam::Atlas>` 取的是寫鎖，**整個函式期間都持有**，所以這裡只放短操作。
- 輸出是在**函式返回、鎖放開之後**才送出的，不會持鎖觸發下游。
- `to_loop` 是 `fw::Optional<Msg<KeyFrame>>&`，把收到的訊息原樣轉送，零複製，時間戳記也不變。
- 上一章的 `tracking.new_kf` 宣告了 `STREAM(16)`，所以 `new_kf` 自動是深度 16；`to_loop` 同理。

### 8.5 把它們接起來

**`graphs/step3_tracking.graph.yaml`**

```yaml
version: 1
ros_distro: humble
boxes:
  slam:
    workers: 4
    blocks:
      cam:      { driver: stereo_camera }
      imu:      { driver: imu }
      orb_l:    { algorithm: orb_extract }
      orb_r:    { algorithm: orb_extract }
      match:    { algorithm: stereo_match }
      preint:   { algorithm: ImuPreintegrate }
      tracking: { algorithm: Tracking }
      lm:       { algorithm: local_mapping }
    resources:
      atlas:    { type: slam/Atlas }
edges:
  - config://drivers/stereo_camera.yaml -> cam.params
  - config://drivers/imu.yaml           -> imu.params
  - config://orb.yaml                   -> [orb_l.params, orb_r.params]
  - config://camera.yaml#/intrinsics    -> [match.cam, tracking.cam]
  - vocab://ORBvoc.txt                  -> tracking.vocab
  - cam.left        -> orb_l.image
  - cam.right       -> orb_r.image
  - orb_l.features  -> match.left
  - orb_r.features  -> match.right
  - match.frame     -> [tracking.frame, preint.frame]
  - imu.imu         -> preint.imu
  - preint.preint   -> tracking.preint
  - tracking.new_kf -> lm.new_kf
  - lm.done         -> tracking.lm_done
  - atlas           -> [tracking.atlas, lm.atlas]
taps:
  - { output: tracking.state, publish: true }
  - { resource: atlas, period: 2s, publish: true }
```

- `resources:` 宣告在框底下，`type:` 寫的是 **`FW_REGISTER_TYPE` 的字串**（`slam/Atlas`），不是 C++ 名稱。寫錯會得到 `resource 'atlas' is Atlas, the port takes slam/Atlas`。
- 資源也用連線接到 block。讀或寫由 block 的 `RESOURCES` 決定，圖上不用寫。
- 這張圖的 `lm.window`、`lm.to_loop` 還沒接，沒接的輸出就只是沒人收，不是錯誤。
- 暫時用 tap 觀察。`TrackingState` 是 `.msg`，直接發佈；Atlas 透過 `VIEW` 發佈摘要。

```bash
colcon build && source install/setup.bash
fw launch graphs/step3_tracking.graph.yaml
```

另開終端（同樣先 `source install/setup.bash`）：

```bash
ros2 topic echo --once /fw/tap/slam/tracking/state
ros2 topic echo --once /fw/tap/slam/atlas
```

```text
state: 1
tracked_points: 0
frames: 181
---
maps: 1
keyframes: 23
map_points: 0
version: 0
```

`keyframes` 會持續增加，表示 `tracking → lm → tracking` 的環有在轉。

## 9. 後端：鎖外計算

這一章是整個架構的重點。原版靠 `mMutexMapUpdate`、`RequestStop()`、`mbAbortBA` 協調；fw 裡用的是第 1.2 節第 4 條的三段式，不需要任何旗標。

### 9.1 Local BA

上一章的 `lm` 已經在寫鎖內把局部 window 複製進 `LocalBaProblem` 了。計算本身是純函式：

**`algorithms/mapping/local_ba.cpp`**

```cpp
#include <chrono>
#include <thread>

#include "fw/fw.hpp"
#include "types/slam_types.hpp"

namespace {

// Touches no resource: tracking keeps reading the map while this runs
void local_ba(const slam::LocalBaProblem& window, slam::BaResult& result) {
    // TODO: Optimizer::LocalInertialBA / LocalBundleAdjustment, on the copy
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    result.newest = window.newest;
}

}  // namespace

// Depth 1, keep the newest: a window older than the next one is dropped, the role of LocalMapping's abort flag
FW_REGISTER_ALGORITHM(local_ba,
    INPUTS(("window", slam::LocalBaProblem, trigger, QUEUE(1, drop_oldest))),
    OUTPUTS(("result", slam::BaResult)));
```

**它沒有 `RESOURCES`，所以 BA 算多久都不會擋住 tracking。** 佇列深度 1、保留最新，新 window 進來時，還沒開始算的舊 window 直接丟掉，近似原版「新 keyframe 來就中止 BA」的行為（差異見第 14 章）。

### 9.2 寫回

**`algorithms/mapping/atlas_apply.cpp`**

```cpp
#include <std_srvs/srv/trigger.hpp>

#include "fw/fw.hpp"
#include "types/atlas.hpp"
#include "types/slam_types.hpp"

namespace {

class AtlasApply {
public:
    void on_ba(const slam::BaResult& r, fw::Write<slam::Atlas> atlas, slam::MapVersion& version) {
        (void)r;  // TODO: write the poses back; skip what was culled meanwhile
        version.value = ++atlas->version;
    }

    void on_correction(const slam::Correction& c, fw::Write<slam::Atlas> atlas, slam::MapVersion& version) {
        (void)c;  // TODO: LoopClosing::CorrectLoop; propagate to the keyframes added during GBA
        version.value = ++atlas->version;
    }

    void on_reset(const std_srvs::srv::Trigger::Request&, fw::Responder<std_srvs::srv::Trigger> responder,
                  fw::Write<slam::Atlas> atlas, slam::MapVersion& version) {
        atlas->keyframes.clear();  // TODO: Atlas::clearAtlas
        atlas->restored_keyframes = 0;
        version.value = ++atlas->version;
        std_srvs::srv::Trigger::Response response;
        response.success = true;
        response.message = "atlas cleared";
        responder.reply(std::move(response));
    }
};

}  // namespace

// Several handlers: each lists its resources (USES) and outputs (EMITS). Parameter order: the trigger, USES, EMITS.
FW_REGISTER_ALGORITHM_CLASS(AtlasApply,
    RESOURCES(("atlas", slam::Atlas, write)),
    OUTPUTS(("version", slam::MapVersion)),
    ON(("ba", slam::BaResult, trigger, QUEUE(4, drop_oldest)), &AtlasApply::on_ba, USES("atlas"), EMITS("version")),
    ON(("corr", slam::Correction, trigger, QUEUE(4, drop_oldest)), &AtlasApply::on_correction, USES("atlas"), EMITS("version")),
    SERVES(("reset", std_srvs::srv::Trigger), &AtlasApply::on_reset, USES("atlas"), EMITS("version")));
```

- 這是第二個寫入者，鎖由框架排隊，`lm` 和 `apply` 不會同時執行。
- 計算期間地圖可能已經變了（keyframe 被剔除、新增）。**寫回時一定要處理這件事**，這是三段式唯一的代價。回傳結果用 id 對應，不要用指標。
- `ba`、`corr` 設佇列深度 4：這兩個是結果，不應該丟。
- `version` 由多個處理函式送出，對應原版的 `Map::GetLastBigChangeIdx`，回饋到 `tracking.map_version`。又多一個環，但 `map_version` 已有 `INIT`。
- `SERVES` 第 11 章才接，沒接也沒關係。

### 9.3 Loop closing 與 Global BA

**`algorithms/loop/loop_detect.cpp`**

```cpp
#include "fw/fw.hpp"
#include "types/atlas.hpp"
#include "types/slam_types.hpp"
#include "types/vocabulary.hpp"

namespace {

void loop_detect(Msg<slam::KeyFrame> kf, const slam::OrbVocabulary& vocab, fw::Read<slam::Atlas> atlas,
                 fw::Optional<slam::LoopProblem>& problem) {
    (void)vocab;  // TODO: LoopClosing::NewDetectCommonRegions (DBoW2, Sim3)
    if (kf->id.value % 5 != 0) return;
    slam::LoopProblem p;
    p.query = kf->id;
    p.keyframes = atlas->keyframes.size();  // TODO: copy the pose graph while holding the read lock
    problem = std::move(p);
}

}  // namespace

FW_REGISTER_ALGORITHM(loop_detect,
    INPUTS(("kf", slam::KeyFrame, trigger),
           ("vocab", slam::OrbVocabulary, latest)),
    RESOURCES(("atlas", slam::Atlas, read)),
    OUTPUTS(("problem", slam::LoopProblem)));
```

**`algorithms/loop/global_ba.cpp`**

```cpp
#include <chrono>
#include <thread>

#include "fw/fw.hpp"
#include "types/slam_types.hpp"

namespace {

void global_ba(fw::Context& ctx, const slam::LoopProblem& problem, slam::Correction& corr) {
    // TODO: Optimizer::GlobalBundleAdjustemnt / FullInertialBA. The linearization runs inside the budget:
    fw::parallel_for(ctx, 0, problem.keyframes, [](std::size_t) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    });
    corr.query = problem.query;
}

}  // namespace

// 4 threads in total, the worker running it included
FW_REGISTER_ALGORITHM(global_ba,
    INPUTS(("problem", slam::LoopProblem, trigger, QUEUE(4, drop_oldest))),
    OUTPUTS(("corr", slam::Correction)),
    OPTIONS(THREADS(4)));
```

**多執行緒要宣告。** `THREADS(4)` 表示這個 block 執行時總共用 4 條執行緒，含執行它的 worker。`fw::parallel_for` 在這個預算內切工作；要用的話 `fw::Context&` 放第一個參數，不占埠。

不要在 block 裡自己開 `std::thread`，也盡量不要用 OpenMP：block 會在不同 worker 上跑，libgomp 為每條呼叫它的執行緒各留一組，數量會累積。框架偵測到多出來的執行緒會警示。

預算檢查：`worker 數 + Σ(THREADS − 1)` 不應超過圖上的 `cores`。這裡是 `4 + 3 = 7`，加上第 11 章 `io` 框的 1 條剛好 8。超過時會看到 `box 'slam' needs 9 threads ... more than the 8 cores of the target machine`，只是警示。`cores` 要寫**目標機器**的核心數；沒寫就取目前這台，開發機和機器人不同時會誤判。

### 9.4 跑起來

**`graphs/step4_backend.graph.yaml`**

```yaml
version: 1
ros_distro: humble
cores: 8
boxes:
  slam:
    workers: 4
    stop_timeout: 60s
    blocks:
      cam:      { driver: stereo_camera }
      imu:      { driver: imu }
      orb_l:    { algorithm: orb_extract }
      orb_r:    { algorithm: orb_extract }
      match:    { algorithm: stereo_match }
      preint:   { algorithm: ImuPreintegrate }
      tracking: { algorithm: Tracking }
      lm:       { algorithm: local_mapping }
      lba:      { algorithm: local_ba }
      loop:     { algorithm: loop_detect }
      gba:      { algorithm: global_ba }
      apply:    { algorithm: AtlasApply }
    resources:
      atlas:    { type: slam/Atlas }
edges:
  - config://drivers/stereo_camera.yaml -> cam.params
  - config://drivers/imu.yaml           -> imu.params
  - config://orb.yaml                   -> [orb_l.params, orb_r.params]
  - config://camera.yaml#/intrinsics    -> [match.cam, tracking.cam]
  - vocab://ORBvoc.txt                  -> [tracking.vocab, loop.vocab]
  - cam.left        -> orb_l.image
  - cam.right       -> orb_r.image
  - orb_l.features  -> match.left
  - orb_r.features  -> match.right
  - match.frame     -> [tracking.frame, preint.frame]
  - imu.imu         -> preint.imu
  - preint.preint   -> tracking.preint
  - tracking.new_kf -> lm.new_kf
  - lm.done         -> tracking.lm_done
  - lm.window       -> lba.window
  - lm.to_loop      -> loop.kf
  - lba.result      -> apply.ba
  - loop.problem    -> gba.problem
  - gba.corr        -> apply.corr
  - apply.version   -> tracking.map_version
  - atlas           -> [tracking.atlas, lm.atlas, loop.atlas, apply.atlas]
taps:
  - { resource: atlas, period: 2s, publish: true }
```

`stop_timeout: 60s`：Ctrl-C 時框會把框內資料處理完才停（排空），GBA 也會跑完，預設的 5 s 不夠。

```bash
colcon build && source install/setup.bash
fw check graphs/step4_backend.graph.yaml
```

```text
warning: R5: trigger input 'lba.window' is on a cycle with queue depth 1; feedback events may be dropped
graphs/step4_backend.graph.yaml: ok (1 box(es), 12 block(s))
```

這個警示是在提醒：環上的佇列深度 1 可能丟資料。**這裡是刻意的**（第 9.1 節），所以留著。框架不猜你的意圖，每條警示都要自己判斷：其他環上的埠我們都調大了，所以只剩這一條。

```bash
fw launch graphs/step4_backend.graph.yaml
ros2 topic echo --once /fw/tap/slam/atlas     # 另一個終端
```

```text
maps: 1
keyframes: 27
map_points: 0
version: 32
```

`version` 跟著增加，表示 `lm → lba → apply → tracking` 整條路通了。它比 `keyframes` 大，因為迴路修正也會讓它加一。

## 10. 存檔與觀測

### 10.1 定時 block：map_export

**`algorithms/export/map_export.cpp`**

```cpp
#include <sensor_msgs/msg/point_cloud2.hpp>

#include "fw/fw.hpp"
#include "types/atlas.hpp"

namespace {

void map_export(fw::Read<slam::Atlas> atlas, sensor_msgs::msg::PointCloud2& cloud) {
    cloud.header.frame_id = "map";
    cloud.width = static_cast<std::uint32_t>(atlas->keyframe_count());  // TODO: Map::GetAllMapPoints
    cloud.height = 1;
}

}  // namespace

// Only a timer triggers it. The stamp of what it sends is the ROS clock at that moment.
FW_REGISTER_ALGORITHM(map_export,
    RESOURCES(("atlas", slam::Atlas, read)),
    OUTPUTS(("cloud", sensor_msgs::msg::PointCloud2)),
    PERIOD(1s));
```

只有定時觸發的 block 用 `PERIOD`，參數直接從資源開始。它的輸出時間戳記是當下的 ROS 時鐘，因為沒有觸發資料可以繼承。

### 10.2 存檔：`store:`

```yaml
resources:
  atlas: { type: slam/Atlas, store: "data://atlas/atlas.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
```

只要型別有 `fw_save`、`fw_load`（第 8.1 節，**要和型別同一個 namespace**，靠 ADL 找到），就能這樣用：

| 時機 | 行為 |
|---|---|
| configure | 呼叫 `fw_load`。檔案不存在時，有 `create_if_missing` 才以預設建構，否則是錯誤 |
| 所有使用者 cleanup 之後 | 呼叫 `fw_save`，寫到 `.partial` → fsync → 改名，崩潰不會留下半個檔案 |
| 崩潰或 cleanup 失敗 | 不存，檔案維持上次的內容 |

`keep` 一定要搭配 `backup_on_open`（只寫 `keep` 是 `keep applies with backup_on_open` 錯誤）。備份在 `data/atlas/atlas.txt.backups/`，用 `fw data backups data://atlas/atlas.txt` 列出，`fw data restore` 還原。執行中不會自動存檔。

`fw_save` 只管把內容寫到它收到的路徑，`.partial` 與改名由框架負責。

### 10.3 觀測

| 想看什麼 | 方法 |
|---|---|
| `.msg` 型別的輸出 | tap：`{ output: tracking.state, publish: true }` → `/fw/tap/<框>/<block>/<埠>` |
| 錄成 mcap | tap 加 `record: true`，框要設 `tap_record: out://taps/{box}-{start}.mcap` |
| 行程內型別的輸出 | 在型別註冊加 `VIEW`，用法同上 |
| 資源 | `{ resource: atlas, period: 5s, publish: true }`，型別要有 `VIEW`。沒有寫入的週期會跳過 |
| 每個 block 的速率、丟棄 | 編輯器點 block 看詳情面板（`usage.md` 第 8 節） |
| 健康狀態 | `ros2 topic echo /diagnostics`，每個框、每個 block 一項 |
| block 丟例外 | 記錄後跳過該次。log 有 `block 'lba' handler 'local_ba' threw: solver failed`，`/diagnostics` 顯示 `2 exception(s) in the last stats window` |
| **輸入長時間沒資料** | 圖上加 `input_timeout` |

最後一項專門抓「圖是對的，但資料沒有來」，包括配對不起來：

```yaml
tracking: { algorithm: Tracking, input_timeout: { frame: 2s } }
```

超過時間就轉為 degraded，log 與 `/diagnostics` 都會顯示 `no data on 'frame' for more than 2000.0 ms`。設在下游的 `tracking` 上，就能抓到前面整段（相機、ORB、配對）任何一處斷掉。

關鍵路徑都值得設。第 11 章的圖沒有加，是為了讓內容單純。

**VIEW 會持有鎖。** 非 COW 型別的資源 tap 在轉換期間持有讀鎖，所以 `atlas_summary` 要輕，`period` 不要設太短。

### 10.4 執行中改參數

`fw params set`、`diff`、`commit` 的用法見 `usage.md` 第 6 節，對這個專案一樣：

```bash
fw params set 'config://orb.yaml#/n_features' 2000
```

**只在啟動時讀的參數改了不會生效。** algorithm 的 latest 參數埠下次呼叫就拿到新值；driver 要重新呼叫 `ctx.params<T>()`。`stereo_camera` 只在開頭讀一次，所以改 `fps` 要重啟。

## 11. 接上 ROS：跨行程

### 11.1 ROS 邊界 block

**`algorithms/ros/slam_ros.cpp`**

```cpp
// The ROS boundary: only ports and types here. The topic and service names are in the graph.

#include <geometry_msgs/msg/pose_stamped.hpp>
#include <orbslam3_fw/msg/tracking_state.hpp>
#include <sensor_msgs/msg/point_cloud2.hpp>
#include <std_srvs/srv/trigger.hpp>

#include "fw/fw.hpp"
#include "fw/ros/service.hpp"
#include "fw/ros_io.hpp"

namespace {
// What the external caller gets when the call inside the graph fails
void reset_failed(fw::CallStatus, const std::string& error, std_srvs::srv::Trigger::Response& response) {
    response.success = false;
    response.message = error;
}
}  // namespace

FW_REGISTER_ROS_OUTPUT(slam_ros_out,
    INPUTS(("pose", geometry_msgs::msg::PoseStamped, trigger),
           ("state", orbslam3_fw::msg::TrackingState, trigger),
           ("cloud", sensor_msgs::msg::PointCloud2, trigger)));

FW_REGISTER_ROS_SERVICE_IN(reset_in, std_srvs::srv::Trigger, &reset_failed);
```

這類 block 只宣告埠與型別，**外部名稱寫在圖上**：

```yaml
ros:   { ros: slam_ros_out, topics: { pose: /slam/pose, state: /slam/state, cloud: /slam/map } }
reset: { ros: reset_in, service: { name: /slam/reset, timeout: 2s } }
```

圖上的種類鍵是 `ros:`，不是 `algorithm:`，要和註冊種類一致。

| 需求 | 巨集 | 圖上 |
|---|---|---|
| 訂閱外部 topic | `FW_REGISTER_ROS_INPUT` | `topics:`、`stamp: header / header_or_receive / receive` |
| 發佈到外部 | `FW_REGISTER_ROS_OUTPUT` | `topics:`、`stamp: envelope / message`、`qos:` |
| 發佈 TF | `FW_REGISTER_TF_OUTPUT` | 見 plan §4.7 |
| 外部呼叫圖內 | `FW_REGISTER_ROS_SERVICE_IN` | `service: { name, timeout }`（`timeout` 必填） |
| 圖內呼叫外部 | `FW_REGISTER_ROS_SERVICE_OUT` | `service: { name }` |

**時間戳記：** handler 要讀訊息的信封時間時，參數寫成 `fw::Msg<T>`，再呼叫 `msg.stamp()`；例如 `fw::Msg<fw::Image> image` 可用 `image.stamp().ns` 取得奈秒時間。只收 `const T&` 的 handler 不會收到 envelope。ROS 輸入的 `fw::Image` 預設從 `sensor_msgs/Image.header.stamp` 取時間；有 `header` 的 ROS 輸出型別則預設把 envelope stamp 寫回 `header.stamp`。

無資料事件可用 `fw::Empty`，並 `#include "fw/ros/msgs/std.hpp"`，其 ROS topic 型別是官方 `std_msgs/msg/Empty`。`fw::Empty` 在 fw 內仍有 envelope timestamp，但 ROS `Empty` 本身沒有 header，外部發來時框架只能用接收當下的 ROS clock 時間；要把原始曝光時間跨 ROS topic 傳遞，請用帶 `Header` 的訊息，例如 `sensor_msgs/msg/Image`。

fw 為 ROS 基礎訊息提供同名型別，跨框 wire type 仍是官方訊息，依 ROS 套件分檔：`fw/ros/msgs/std.hpp`（`std_msgs`）、`geometry.hpp`（`geometry_msgs`，含 `PoseWithCovarianceStamped` 等 covariance 型別）、`sensor.hpp`（`sensor_msgs`，例如 `fw::Imu`、`fw::LaserScan`）、`nav.hpp`（`nav_msgs`，例如 `fw::Odometry`）、`image.hpp`（`fw::Image`），`all.hpp` 則包含 Image 以外的全部型別。連結時要帶對應套件，例如 `fw_add_blocks(LIBRARIES fw::ros ${sensor_msgs_TARGETS})`。

欄位與 ROS 同名，只有時間戳不同：ROS 訊息頂層的 `header` 在 fw 型別上只留 `frame_id`，時間一律用 `fw::Msg<T>` 的 `.stamp()` 讀取，送出時由框架寫入 `header.stamp`。同框與跨框因此讀到同一個時間。`fw::Header` 是例外：它本身的 `stamp` 是 payload 資料，例如 `fw::Path::StampedPose::header` 裡每個位姿各自的時間。

**Service：** `reset_in` 有一個呼叫埠 `call`，接到提供者：`reset.call -> apply.reset`。`AtlasApply::on_reset` 用 `fw::Responder` 回應。呼叫連線必須同框，所以 `reset` 放在 `slam`，不是 `io`。第三個參數 `reset_failed` 是內部呼叫失敗時給外部呼叫者的回應，簽名是 `void(fw::CallStatus, const std::string&, Response&)`。

### 11.2 完整的圖

**`graphs/slam_live.graph.yaml`**

```yaml
version: 1
ros_distro: humble
cores: 8

boxes:
  slam:
    workers: 4
    stop_timeout: 60s
    tap_record: out://taps/{box}-{start}.mcap
    blocks:
      cam:      { driver: stereo_camera }
      imu:      { driver: imu }
      orb_l:    { algorithm: orb_extract }
      orb_r:    { algorithm: orb_extract }
      match:    { algorithm: stereo_match }
      preint:   { algorithm: ImuPreintegrate }
      tracking: { algorithm: Tracking }
      lm:       { algorithm: local_mapping }
      lba:      { algorithm: local_ba }
      loop:     { algorithm: loop_detect }
      gba:      { algorithm: global_ba }
      apply:    { algorithm: AtlasApply }
      export:   { algorithm: map_export }
      reset:    { ros: reset_in, service: { name: /slam/reset, timeout: 2s } }
    resources:
      atlas:    { type: slam/Atlas, store: "data://atlas/atlas.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
  io:
    workers: 1
    priority: { nice: 10 }
    blocks:
      ros:      { ros: slam_ros_out, topics: { pose: /slam/pose, state: /slam/state, cloud: /slam/map } }

edges:
  - config://drivers/stereo_camera.yaml -> cam.params
  - config://drivers/imu.yaml           -> imu.params
  - config://orb.yaml                   -> [orb_l.params, orb_r.params]
  - config://camera.yaml#/intrinsics    -> [match.cam, tracking.cam]
  - vocab://ORBvoc.txt                  -> [tracking.vocab, loop.vocab]
  - cam.left        -> orb_l.image
  - cam.right       -> orb_r.image
  - orb_l.features  -> match.left
  - orb_r.features  -> match.right
  - match.frame     -> [tracking.frame, preint.frame]
  - imu.imu         -> preint.imu
  - preint.preint   -> tracking.preint
  - tracking.new_kf -> lm.new_kf
  - lm.done         -> tracking.lm_done
  - lm.window       -> lba.window
  - lm.to_loop      -> loop.kf
  - lba.result      -> apply.ba
  - loop.problem    -> gba.problem
  - gba.corr        -> apply.corr
  - apply.version   -> tracking.map_version
  - reset.call      -> apply.reset
  - atlas           -> [tracking.atlas, lm.atlas, loop.atlas, apply.atlas, export.atlas]
  - tracking.pose   -> ros.pose
  - tracking.state  -> ros.state
  - export.cloud    -> ros.cloud

taps:
  - { resource: atlas, period: 5s, record: true }
  - { output: tracking.state, publish: true }
  - { output: cam.left, record: true }
  - { output: cam.right, record: true }
  - { output: imu.imu, record: true }
```

`io` 框的 `priority: { nice: 10 }` 讓出 CPU 給 SLAM。跨框連線（`tracking.pose -> ros.pose` 等）不需要特別寫，框架看到兩端在不同框就走 ROS，topic 是 `/fw/<框>/<block>/<埠>`。

框架會擋掉不能跨框的連線，你馬上就會知道分框分錯：

```text
error: connection 'lm.window -> lba.window' (box 'slam' -> 'io') carries the in-process type 'slam/LocalBaProblem' (no .msg form), which cannot cross boxes; place both blocks in one box, or have the block output a .msg version (§4.5)
error: connection 'atlas -> export.atlas': 'export' is in box 'io', resource 'atlas' in 'slam'; a resource is used in its own box only (§4.4)
```

```bash
colcon build && source install/setup.bash
fw check graphs/slam_live.graph.yaml
fw launch graphs/slam_live.graph.yaml
```

另開終端：

```bash
ros2 topic list | grep slam
ros2 topic echo --once /slam/state
ros2 topic echo --once /slam/pose
ros2 service call /slam/reset std_srvs/srv/Trigger
```

```text
state: 1
tracked_points: 0
frames: 192
---
header:
  stamp:
    sec: 1793945674
    nanosec: 747841629
  frame_id: map
...
std_srvs.srv.Trigger_Response(success=True, message='atlas cleared')
```

按 Ctrl-C 後，`data/atlas/atlas.txt` 會寫入 keyframe 數量，下次啟動時由 `fw_load` 載回。

## 12. 錄製、重播、離線評估

這是把演算法從硬體解放出來的一章。

### 12.1 錄製

第 11 章的圖已經有這幾行，跑一段就會在 `out/taps/` 產生 mcap：

```yaml
taps:
  - { output: cam.left, record: true }
  - { output: cam.right, record: true }
  - { output: imu.imu, record: true }
```

原始影像會很大，正式使用時把這些 tap 拿掉，要錄時才打開（編輯器可以執行中開關）。每次啟動都會產生一份新檔案，把最新的放到 bags：

```bash
cp "$(ls -t out/taps/slam-*.mcap | head -1)" bags/corridor.mcap
```

### 12.2 重播 driver

只要一行宣告，**埠的名稱和型別跟現場的 driver 相同**，圖的其他部分就不用改：

**`drivers/slam_bag/slam_bag.cpp`**

```cpp
#include <sensor_msgs/msg/imu.hpp>

#include "fw/ros/msgs/image.hpp"
#include "fw/ros/mcap_driver.hpp"

// The same port names, types and STREAM as stereo_camera + imu: the rest of the graph does not change
FW_REGISTER_MCAP_DRIVER(slam_bag,
  OUTPUTS(("left", fw::Image), ("right", fw::Image), ("imu", sensor_msgs::msg::Imu, STREAM(800))));
```

型別要逐字相同：第 5 章的 `imu` 用的是 `sensor_msgs::msg::Imu`，這裡寫成 `fw::Imu` 的話，`bag.imu -> preint.imu` 會因為型別不同而接不起來（兩者是不同的埠型別，見第 11 章）。`STREAM(800)` 也要照抄，不然重播時 `preint.imu` 會用預設深度 1，IMU 資料就悄悄丟了。

**`config/drivers/slam_bag.yaml`**

```yaml
rate: 1.0
lossless: false
```

**`graphs/slam_replay.graph.yaml`**

```yaml
version: 1
ros_distro: humble
cores: 8
use_sim_time: true

boxes:
  slam:
    workers: 4
    stop_timeout: 60s
    tap_record: out://taps/{box}-{start}.mcap
    blocks:
      bag:      { driver: slam_bag, file: bags://corridor.mcap,
                  topics: { left: /fw/tap/slam/cam/left, right: /fw/tap/slam/cam/right, imu: /fw/tap/slam/imu/imu } }
      orb_l:    { algorithm: orb_extract }
      orb_r:    { algorithm: orb_extract }
      match:    { algorithm: stereo_match }
      preint:   { algorithm: ImuPreintegrate }
      tracking: { algorithm: Tracking }
      lm:       { algorithm: local_mapping }
      lba:      { algorithm: local_ba }
      loop:     { algorithm: loop_detect }
      gba:      { algorithm: global_ba }
      apply:    { algorithm: AtlasApply }
      export:   { algorithm: map_export }
      reset:    { ros: reset_in, service: { name: /slam/reset, timeout: 2s } }
    resources:
      atlas:    { type: slam/Atlas, store: "data://atlas/replay.txt", create_if_missing: true }
  io:
    workers: 1
    priority: { nice: 10 }
    blocks:
      ros:      { ros: slam_ros_out, topics: { pose: /slam/pose, state: /slam/state, cloud: /slam/map } }

edges:
  - config://drivers/slam_bag.yaml      -> bag.params
  - config://orb.yaml                   -> [orb_l.params, orb_r.params]
  - config://camera.yaml#/intrinsics    -> [match.cam, tracking.cam]
  - vocab://ORBvoc.txt                  -> [tracking.vocab, loop.vocab]
  - bag.left        -> orb_l.image
  - bag.right       -> orb_r.image
  - orb_l.features  -> match.left
  - orb_r.features  -> match.right
  - match.frame     -> [tracking.frame, preint.frame]
  - bag.imu         -> preint.imu
  - preint.preint   -> tracking.preint
  - tracking.new_kf -> lm.new_kf
  - lm.done         -> tracking.lm_done
  - lm.window       -> lba.window
  - lm.to_loop      -> loop.kf
  - lba.result      -> apply.ba
  - loop.problem    -> gba.problem
  - gba.corr        -> apply.corr
  - apply.version   -> tracking.map_version
  - reset.call      -> apply.reset
  - atlas           -> [tracking.atlas, lm.atlas, loop.atlas, apply.atlas, export.atlas]
  - tracking.pose   -> ros.pose
  - tracking.state  -> ros.state
  - export.cloud    -> ros.cloud

taps:
  - { resource: atlas, period: 5s, record: true }
  - { output: tracking.state, publish: true }
```

和 `slam_live` 只差幾處：`use_sim_time: true`（必填，時間由 bag 驅動）、`bag` 取代 `cam` 與 `imu`、存檔位置換一個以免蓋掉現場地圖。檔案與 topic 是「接到哪裡」所以寫在圖上，播放速度是「怎麼運作」所以是參數。

要錄的 topic 名稱就是 tap 名稱：`/fw/tap/<框>/<block>/<埠>`。外部錄的 bag 改寫成它自己的 topic。`.db3` 要先用 `ros2 bag convert` 轉成 `.mcap`。

```bash
fw launch graphs/slam_replay.graph.yaml
```

### 12.3 離線評估

要跑完整份資料、一筆都不丟、跑完自己結束，就用 job 模式加 `lossless`：

**`config/drivers/slam_bag_eval.yaml`**

```yaml
rate: 1.0
lossless: true
```

**`graphs/slam_eval.graph.yaml`**

```yaml
version: 1
mode: job
ros_distro: humble
cores: 8
use_sim_time: true

boxes:
  slam:
    workers: 4
    stop_timeout: 60s
    tap_record: out://taps/{box}-{start}.mcap
    blocks:
      bag:      { driver: slam_bag, file: bags://corridor.mcap,
                  topics: { left: /fw/tap/slam/cam/left, right: /fw/tap/slam/cam/right, imu: /fw/tap/slam/imu/imu } }
      orb_l:    { algorithm: orb_extract }
      orb_r:    { algorithm: orb_extract }
      match:    { algorithm: stereo_match }
      preint:   { algorithm: ImuPreintegrate }
      tracking: { algorithm: Tracking }
      lm:       { algorithm: local_mapping }
      lba:      { algorithm: local_ba }
      loop:     { algorithm: loop_detect }
      gba:      { algorithm: global_ba }
      apply:    { algorithm: AtlasApply }
      export:   { algorithm: map_export }
    resources:
      atlas:    { type: slam/Atlas, store: "data://atlas/eval.txt", create_if_missing: true }
  io:
    workers: 1
    priority: { nice: 10 }
    blocks:
      ros:      { ros: slam_ros_out, topics: { pose: /slam/pose, state: /slam/state, cloud: /slam/map } }

edges:
  - config://drivers/slam_bag_eval.yaml     -> bag.params
  - config://orb.yaml                   -> [orb_l.params, orb_r.params]
  - config://camera.yaml#/intrinsics    -> [match.cam, tracking.cam]
  - vocab://ORBvoc.txt                  -> [tracking.vocab, loop.vocab]
  - bag.left        -> orb_l.image
  - bag.right       -> orb_r.image
  - orb_l.features  -> match.left
  - orb_r.features  -> match.right
  - match.frame     -> [tracking.frame, preint.frame]
  - bag.imu         -> preint.imu
  - preint.preint   -> tracking.preint
  - tracking.new_kf -> lm.new_kf
  - lm.done         -> tracking.lm_done
  - lm.window       -> lba.window
  - lm.to_loop      -> loop.kf
  - lba.result      -> apply.ba
  - loop.problem    -> gba.problem
  - gba.corr        -> apply.corr
  - apply.version   -> tracking.map_version
  - atlas           -> [tracking.atlas, lm.atlas, loop.atlas, apply.atlas, export.atlas]
  - tracking.pose   -> ros.pose
  - tracking.state  -> ros.state
  - export.cloud    -> ros.cloud

taps:
  - { resource: atlas, period: 5s, record: true }
  - { output: tracking.pose, record: true }
```

- `mode: job`：所有資料來源結束後，排空、存檔，然後結束。
- `lossless: true`：等框內閒置才送下一筆，不丟資料，速度也不受現實時間限制（骨架上十幾秒的資料不到 2 秒跑完）。
- `tracking.pose` 的 tap 就是輸出的軌跡，事後從 mcap 取出來評估。
- 永不結束的來源（ROS 輸入、`ros_service_in`）在 job 模式會警示，所以拿掉 `reset`。

```bash
fw launch graphs/slam_eval.graph.yaml; echo "exit $?"
```

```text
[fw_container_slam-2] [INFO] [...] [slam]: box 'slam': every block has ended (EOS)
[fw_container_io-1] [INFO] [...] [io]: box 'io': every block has ended (EOS)
exit 0
```

`lossless` 的時序和現場不同（每個 block 都做完才送下一筆），適合驗證**結果**，不能用來評估**即時效能**。

## 13. 加新 block 的固定流程

之後新增任何 block，都走同一個流程：

1. **想清楚介面**：輸入、輸出、觸發策略、碰哪些資源、會不會跑很久。回頭問第 1.2 節的五個問題。
2. **型別**：第 3.1 節。新型別加到 `types/` 並 `FW_REGISTER_TYPE`。
3. **參數**：要調的值放 `FW_PARAMS`，建立 `config/` 下的 YAML。
4. **骨架**：`fw scaffold <名稱> --kind algorithm --input a=slam/Foo --output b=slam/Bar`，或從本教學複製一個最接近的。
5. **註冊**：選寫法。

   | 情況 | 寫法 |
   |---|---|
   | 沒狀態，一個觸發來源 | `FW_REGISTER_ALGORITHM(fn, INPUTS(...), OUTPUTS(...))` |
   | 有狀態，一個觸發來源 | `FW_REGISTER_ALGORITHM_CLASS(Cls, INPUTS(...), OUTPUTS(...))` + `operator()` |
   | 多個觸發來源 | `FW_REGISTER_ALGORITHM_CLASS(Cls, ON(...), ON(...), ...)` |
   | 只有定時 | `PERIOD(t)`；同時有資料觸發用 `ON_PERIOD(t, &Cls::fn, ...)` |
   | 要在啟動或停止時做事 | `ON_CONFIGURE`、`ON_ACTIVATE`、`ON_DEACTIVATE`、`ON_CLEANUP`，有寫才呼叫 |
   | 要在資料結束時收尾 | `ON_EOS` |

   完整子句見 plan 附錄 A。
6. **接線**：改圖，或在編輯器拖（`usage.md` 第 8 節）。
7. **驗證**：`colcon build && source install/setup.bash && fw check <圖>`。新檔案不用改 CMake；新的外部依賴才要改 `CMakeLists.txt` 與 `package.xml`。
8. **跑**：先接探針或 tap，確認資料有來，再接下游。

## 14. 把 TODO 換成真的演算法

> **這一章未實測。** 到第 13 章為止都跑過，但下面是讀 ORB-SLAM3 原始碼整理的改寫方向，沒有人真的做完過。做的過程中如果遇到框架不夠用的地方，請回報，不要繞過去。

### 14.1 整理核心

把 `src/`、`include/`、`Thirdparty/` 放進 `libs/orbslam3_core/`，然後：

- **移除：** `System`、`Viewer`、`FrameDrawer`、`MapDrawer`，以及 `find_package(Pangolin)`。
- **移除：** 所有 `std::thread`、`Run()` 迴圈、`Settings` 讀檔（改成第 4 章的參數）。
- **注意編譯選項：** 上游的 `CMakeLists.txt` 在 Release 下用 `-march=native` 與 C++11。fw 用 C++17。**所有傳遞 Eigen 型別的程式碼（核心、Thirdparty、blocks）必須用相同的選項**，否則 Eigen 的對齊假設不一致，會在執行時莫名崩潰。在 `add_subdirectory` 與 `fw_add_blocks` 之前統一設定。
- **Thirdparty：** 上游把 DBoW2、g2o 編成 `.so`。用 `add_subdirectory` 加進來，靜態或動態的做法見第 2.4 節。

### 14.2 跨執行緒呼叫怎麼改

這張表是工作量的核心。所有名稱都查過上游原始碼：

| 原版 | fw 中 |
|---|---|
| `mpLocalMapper->InsertKeyFrame()`（Tracking） | `tracking.new_kf` 輸出 |
| `mpLoopCloser->InsertKeyFrame()`（LocalMapping） | `lm.to_loop` 輸出 |
| `mpLocalMapper->AcceptKeyFrames()`、`KeyframesInQueue()` | `lm.done → tracking.lm_done` 回饋 |
| `mpLocalMapper->IsInitializing()` | 再加一條回饋，或放進 Atlas 由 `Read` 取得 |
| `mpLocalMapper->RequestStop()`、`isStopped()`、`Release()`、`EmptyQueue()`、`SetNotStop()` | **刪除**。原本要停下 LocalMapping 才能改地圖，現在 `apply` 的寫鎖本身就排除了 `lm` |
| `mMutexMapUpdate` | `fw::Write<Atlas>` |
| `mbAbortBA` | `lba` 佇列深度 1（差異見下） |
| `mbStopGBA`、GBA 執行緒 | `global_ba` block |
| `mpTracker->UpdateFrameIMU()`（LocalMapping、LoopClosing 呼叫） | **改別人的私有狀態，不能照搬。** 開一條 `latest` 回饋到 Tracking，由 Tracking 自己套用，以時間戳記判斷是不是新值 |
| `mpTracker->mState`、`mCurrentFrame`、`mLastFrame`、`GetLastKeyFrame()`、`GetMatchesInliers()` | **讀別人的私有狀態。** 需要的值放進 `KeyFrame` 訊息或 Atlas |
| `Map::GetLastBigChangeIdx()` | `apply.version → tracking.map_version` |
| Tracking 寫 Atlas：`StereoInitialization`（`AddKeyFrame`、`AddMapPoint`）、`CreateNewKeyFrame`（`new MapPoint`） | 新點放進 `KeyFrame` 訊息，由 `lm` 寫入 |
| `LocalMapping::InitializeIMU` | 長計算，同樣三段式：另開 `imu_init` block，`apply` 多一個 `ON` 寫回，並回饋給 Tracking |

### 14.3 要拆開的函式

`Optimizer::LocalBundleAdjustment`、`LocalInertialBA`、`GlobalBundleAdjustemnt` 目前是一個函式做完三件事：從地圖建問題、最佳化、寫回。**要拆成三段**，這是最花工的部分：

| 階段 | 放在 | 鎖 |
|---|---|---|
| 從 Atlas 建 g2o 問題需要的資料（複製值，不留指標） | `lm`、`loop` | 持有 |
| 建 g2o graph 並最佳化 | `lba`、`gba` | 無 |
| 依 id 寫回，略過已刪除的物件 | `apply` | 持有 |

### 14.4 和原版行為不同的地方

- **BA 不會被中止。** 原版 `mbAbortBA` 能讓執行中的 g2o 提早結束；這裡佇列深度 1 只丟「還沒開始」的 window，執行中的會跑完。需要的話限制迭代次數。
- **新迴路不會打斷 GBA。** 原版會中止舊 GBA 重來，這裡排隊。
- **物件層級的 mutex 要留著。** `KeyFrame::mMutexPose`、`MapPoint::mMutexFeatures` 等不要拿掉：Tracking 在**讀鎖**內呼叫 `IncreaseVisible()`、`IncreaseFound()`，這些會寫入物件，多個讀取者可能同時進行。
- **讀鎖持有時間。** Tracking 整次呼叫都持有讀鎖。寫入者會排隊等它，新的讀取者又排在寫入者後面（`writer_pref`）。如果發現 tracking 被拖慢，在編輯器看資源的等待統計，把寫入者的鎖內工作再拆小。

### 14.5 每個 TODO 對應的上游位置

| block | 上游函式 |
|---|---|
| `orb_extract` | `ORBextractor::operator()`（`src/ORBextractor.cc`） |
| `stereo_match` | `Frame::ComputeStereoMatches`（`src/Frame.cc`） |
| `ImuPreintegrate` | `Tracking::PreintegrateIMU`、`IMU::Preintegrated`（`src/ImuTypes.cc`） |
| `Tracking` | `Tracking::Track`、`TrackWithMotionModel`、`TrackReferenceKeyFrame`、`TrackLocalMap`、`Relocalization`、`NeedNewKeyFrame`（`src/Tracking.cc`） |
| `local_mapping` | `LocalMapping::ProcessNewKeyFrame`、`MapPointCulling`、`CreateNewMapPoints`、`SearchInNeighbors`、`KeyFrameCulling`（`src/LocalMapping.cc`） |
| `local_ba` | `Optimizer::LocalBundleAdjustment`、`LocalInertialBA`（`src/Optimizer.cc`） |
| `loop_detect` | `LoopClosing::NewDetectCommonRegions`（`src/LoopClosing.cc`） |
| `global_ba` | `Optimizer::GlobalBundleAdjustemnt`、`FullInertialBA`（`src/Optimizer.cc`） |
| `AtlasApply` | `LoopClosing::CorrectLoop`、`MergeLocal`、`RunGlobalBundleAdjustment` 的寫回部分 |
| `fw_save`、`fw_load` | `System::SaveAtlas`、`LoadAtlas`（`src/System.cc`） |

**建議順序：** `orb_extract` → `stereo_match` → `ImuPreintegrate`（用第 12 章的重播固定輸入，每步都能比對上游的中間結果）→ `Tracking` + `local_mapping`（先不做 BA 與迴路，只驗證能持續追蹤）→ `local_ba` + `AtlasApply` → `loop_detect` + `global_ba`。每一步都有可以跑的圖，這正是骨架的價值。

## 15. 錯誤訊息對照表

訊息是故意改錯後實際跑出來的；只有 `-fPIC` 與結束碼 3 兩列沒有實際觸發，是依規則寫的。`fw check` 看得到的錯誤，編輯器的 Problems 面板也看得到。

### 建置時

| 訊息 | 原因 | 解法 |
|---|---|---|
| `Cannot determine link language for target "..._rosidl_generator_c"` | 有 `.msg`，但 `project()` 只寫 CXX（舊版 `fw new` 產生的專案） | `project(x LANGUAGES C CXX)` |
| `Packages installing interfaces must include '<member_of_group>...` | `package.xml` 少一行 | 第 2.1 節 |
| `fatal error: std_srvs/srv/trigger.hpp: No such file or directory` | 連結時用 `_LIBRARIES`，或沒 `find_package` | 用 `${std_srvs_TARGETS}`，第 2.2 節 |
| `'TypeName' is not a class template`、`explicit specialization of non-template 'slam::fw::TypeName'` | `FW_PARAMS` 或 `FW_REGISTER_TYPE` 寫在 namespace 裡 | 移到全域範圍，型別寫完整名稱 |
| `fw: type has no stable type ID; add FW_REGISTER_TYPE(T, "pkg/Name") at global scope` | 埠的型別沒註冊，或註冊的標頭沒 include | 第 3.3 節 |
| `fw: .msg types get their type ID automatically; remove FW_REGISTER_TYPE` | 對 `.msg` 型別註冊 | 刪掉 |
| `fw: a class block with a single handler implements operator(); with several handlers, declare them with ON / ON_PERIOD` | 多個 trigger 埠寫在 `INPUTS` | 改 `ON`，第 7 章 |
| `fw: on_error is void(fw::CallStatus, const std::string& error, Srv::Response& response)` | `FW_REGISTER_ROS_SERVICE_IN` 的第三個參數簽名錯 | 照訊息改 |
| `fw manifest: cannot load ...: undefined symbol: _ZN2fw6detail12image_to_ros...` | 用了 `fw::Image` 但沒連 | `fw_add_blocks(LIBRARIES fw::image ...)` |
| `fw manifest: cannot load ...: undefined symbol: ...` | 宣告了沒定義，或函式庫沒連 | `echo '<符號>' \| c++filt` 看缺什麼 |
| `recompile with -fPIC`（amd64） | 靜態函式庫沒開 PIC | 第 2.4 節 |
| `1 package had stderr output`，內容只有 `GLOB mismatch!` | 偵測到新檔案 | 不用管 |

### `fw check` 時

| 訊息 | 原因 | 解法 |
|---|---|---|
| `block type 'tracking' is in no package's manifest (searched: orbslam3_fw, fw)` | 名稱大小寫錯，或沒重建、沒 source | 用註冊名稱；`fw manifest` 列出全部 |
| `block type 'X' is in no package's manifest (searched: fw)`（沒有你的 package） | 還沒 `colcon build` 成功或沒 source | `source install/setup.bash` |
| `connection 'atlas -> tracking.atlas': resource 'atlas' is Atlas, the port takes slam/Atlas` | `type:` 寫了 C++ 名稱 | 寫註冊字串 |
| `R2: latest input '...' is on a cycle and handler '...' needs a value to run` | 環上的 latest 沒初值 | 加 `INIT`，第 8.3 節 |
| `R5: trigger input '...' is on a cycle with queue depth 1` | 警示，環上可能丟資料 | 要保留每筆就加深，刻意的就不用管 |
| `connection '...' carries the in-process type '...', which cannot cross boxes` | 行程內型別跨框 | 放同框，或輸出 `.msg` 版本 |
| `'export' is in box 'io', resource 'atlas' in 'slam'; a resource is used in its own box only` | 資源跨框 | 放同框 |
| `edge 'a.x -> b.y': type A does not match input type B` | 埠型別不同 | 檢查連線 |
| `resource 'atlas': keep applies with backup_on_open` | 單獨寫 `keep` | 加 `backup_on_open: true` |
| `config/orb.yaml:1:1: unknown key 'n_feature' in slam::OrbParams (did you mean 'n_features'?)` | YAML 打錯 | 改 YAML |
| `config/orb.yaml:3:11: /n_levels: 80 is outside RANGE(1, 16)` | 超出範圍 | 改 YAML |
| `parameter port 'x.y' is not connected, and T has fields without DEFAULT (...)` | 參數埠沒接 | 接 `config://`，或給 `DEFAULT` |
| `box 'slam' needs 9 threads ... more than the 8 cores` | 警示，超出預算 | 減 `workers` 或 `threads:`，第 9.3 節 |

### 執行時

| 現象或訊息 | 原因 | 解法 |
|---|---|---|
| `cannot load ...: libX.so: cannot open shared object file` | 動態函式庫沒 install，或沒 source | 第 2.4 節 |
| `block 'vocab://nothing.txt' reports error (lifecycle): configure: no vocabulary at ...`，結束碼 1 | plugin 在 configure 丟例外 | 檢查檔案 |
| `block 'cam' reports error (driver): run() threw: ...` | driver 丟例外，其他 block 繼續 | 看訊息；driver 不會自動重來 |
| `run() returned while the box is active without ctx.eos()` | driver 中途返回 | 迴圈條件；有盡頭的呼叫 `ctx.eos()` |
| `block 'lba' handler 'local_ba' threw: ...` | 處理函式丟例外，該次跳過，繼續跑 | 看訊息；`on_error` 可改策略（plan §5） |
| `sync block 'match': items are being dropped and no group has formed yet; ...` | 各 sync 埠的時間戳記對不上，或某個埠沒資料 | 第 5 章；確認同一個曝光時間，或改用 `SYNC_SLOP`。只是啟動時一方先到的話，之後會正常配對，可以忽略 |
| **block 一直沒被呼叫，也沒有錯誤** | 三種可能：跑到一半 `sync` 配不起來、用到的 `latest` 埠沒值（沒 `INIT`、上游沒送）、上游根本沒出資料 | 加 `input_timeout`（第 10.3 節），在編輯器詳情面板看 `dropped`、`unpaired`，接探針往上游查 |
| 停止時 `deactivate: discarded N blocked item(s): sync items that never paired, or latest inputs that never arrived` | 同上 | 同上 |
| IMU 積分結果怪、筆數不對 | 輸出沒宣告 `STREAM`，被預設深度 1 丟掉 | 第 7 章 |
| Ctrl-C 後結束碼 3 | driver 無限等待，或 `stop_timeout` 太短 | 第 5 章；調大 `stop_timeout` |

更多一般性的除錯方法（崩潰紀錄、gdb、紀錄檔位置）見 `usage.md` 第 9 節。

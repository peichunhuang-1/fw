[fw 教學](../README.md) › 概念

# 資料型別

在埠上流動的每一種型別都需要一個穩定的名稱，稱為**型別 ID**。圖檔、錄製檔與編輯器都以它識別型別。選擇型別時依序考慮：

1. ROS 已有合適的訊息時直接使用，不需註冊，可以跨框、可以錄製。
2. 資料只在一個框內流動時，寫成一般的 struct 並以 `FW_REGISTER_TYPE` 註冊。大部分的內部型別屬於這一類。
3. 資料要離開框，而沒有現成的訊息時，自行定義 `.msg`。
4. 無法序列化、但希望在 ROS 上觀察其摘要時，為型別加上 `VIEW`。
5. 框內想使用原生型別，跨框時才轉換為訊息時，使用 `TypeAdapter`。

2、4、5 的型別都是同一個 struct，差別只在它離開框時怎麼辦；在編輯器裡是型別頁的三選一（[區塊編輯器](../reference/tools.md#型別離開框時)）。

## 行程內型別

**`types/ekf_state.hpp`、`types/scan.hpp`**（節錄）

```cpp
namespace ekf_nav {
struct EkfState {
    double x = 0, y = 0, yaw = 0, v = 0;
    double cov[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::uint64_t updates = 0;
};

struct Scan {  // a deskewed cloud in the map frame
    std::vector<float> xy;  // x0 y0 x1 y1 ...
    EkfState at;
};
}  // namespace ekf_nav

FW_REGISTER_TYPE(ekf_nav::EkfState, "ekf_nav/EkfState")
FW_REGISTER_TYPE(ekf_nav::Scan, "ekf_nav/Scan")
```

`FW_REGISTER_TYPE` 與 `FW_PARAMS` 一樣必須寫在全域範圍。型別 ID 建議採用 `專案/名稱` 的形式，不可包含 `/msg/` 或 `/srv/`。供多個檔案使用的型別放在 `types/` 下的標頭檔。

行程內型別沒有序列化的形式，因此不能跨框，也不能直接 tap。`ekf_nav` 的 `EkfState`、`Scan`、`Correction` 等都只在 `est` 框內流動；要送到其他框的位姿另以 ROS 訊息輸出。

型別名稱中含有逗號時（如 `std::map<std::string, int>`），巨集會在逗號處切開，必須先以 `using` 取別名。

基本型別已由框架註冊，同樣是行程內型別：

| C++ | 型別 ID |
|---|---|
| `bool` | `fw/bool` |
| `int`、`std::int32_t` | `fw/int32` |
| `std::int64_t` | `fw/int64` |
| `float` | `fw/float32` |
| `double` | `fw/float64` |
| `std::string` | `fw/string` |

## ROS 訊息

ROS 的訊息型別可以直接作為埠的型別，不需註冊，型別 ID 即 `sensor_msgs/msg/Imu` 的形式。專案要在 `package.xml` 加上相依，並在 `CMakeLists.txt` 中找到套件、連結其 target：

```xml
<depend>sensor_msgs</depend>
```

```cmake
find_package(sensor_msgs REQUIRED)
fw_add_blocks(LIBRARIES fw::ros ${sensor_msgs_TARGETS})
```

應使用 `_TARGETS` 而非 `_LIBRARIES`，只有前者帶有標頭檔路徑。

框架另外提供一組與常用訊息對應的型別（`fw::Imu`、`fw::Pose`、`fw::Image` 等，標頭檔在 `fw/ros/msgs/`），在框內使用較方便，跨框時仍是官方的訊息。`fw::Image` 內含 `cv::Mat`。這些型別的時間戳記存於信封，以 `Msg<T>::stamp()` 讀取。型別 ID 的大小寫有別：`fw/int32` 是 `std::int32_t`，`fw/Int32` 是對應 `std_msgs/msg/Int32` 的 `fw::Int32`，兩者不能互接。

## 自訂訊息

`ekf_nav` 需要對外發布 EKF 的狀態摘要，由於沒有現成的訊息可用，因此自行定義：

**`msg/EkfStatus.msg`**

```text
float64 x
float64 y
float64 yaw
float64 cov_trace
uint64 updates
uint64 gps_updates
uint64 corrections
```

專案本身即是 ROS package，訊息就在同一個 package 內產生：

**`CMakeLists.txt`**

```cmake
find_package(rosidl_default_generators REQUIRED)

rosidl_generate_interfaces(${PROJECT_NAME}
  msg/GridSummary.msg
  msg/EkfStatus.msg
  DEPENDENCIES std_msgs)
rosidl_get_typesupport_target(own_msgs_target ${PROJECT_NAME} rosidl_typesupport_cpp)

fw_add_blocks(LIBRARIES
  fw::ros
  ${own_msgs_target}
  ${std_msgs_TARGETS}
  ${sensor_msgs_TARGETS}
  ${geometry_msgs_TARGETS}
  ${nav_msgs_TARGETS}
  ${std_srvs_TARGETS})
```

`package.xml` 需加入 `rosidl_default_generators`、`rosidl_default_runtime` 與 `rosidl_interface_packages` 群組，完整內容見 [`fw/tests/fixtures/ekf_nav/package.xml`](../../tests/fixtures/ekf_nav/package.xml)。之後以 `#include <ekf_nav/msg/ekf_status.hpp>` 引用，型別 ID 為 `ekf_nav/msg/EkfStatus`。

## VIEW

佔據格地圖 `ekf_nav::Grid` 不適合整份序列化，但仍需要在錄製檔中呈現其概況。`VIEW` 為行程內型別指定一個單向的轉換函式，把它轉成一個訊息：

```cpp
void grid_summary(const Grid& g, ekf_nav::msg::GridSummary& out);   // tiles, cells_hit, version

FW_REGISTER_TYPE(ekf_nav::Grid, "ekf_nav/Grid", VIEW(ekf_nav::msg::GridSummary, &ekf_nav::grid_summary))
```

有 `VIEW` 的型別可以 tap（發布或錄製的是轉換後的訊息），但仍然不能跨框。轉換只在 tap 開啟時進行。

## TypeAdapter

`TypeAdapter` 讓一個原生型別在框內直接傳遞、跨框時自動轉換為訊息，做法是特化 `rclcpp::TypeAdapter`，再於註冊時指明對應的訊息：

```cpp
struct Celsius { double v = 0; };

template <>
struct rclcpp::TypeAdapter<Celsius, std_msgs::msg::Float64> {
    using is_specialized = std::true_type;
    using custom_type = Celsius;
    using ros_message_type = std_msgs::msg::Float64;
    static void convert_to_ros_message(const custom_type& s, ros_message_type& d) { d.data = s.v; }
    static void convert_to_custom(const ros_message_type& s, custom_type& d) { d.v = s.data; }
};
FW_REGISTER_TYPE(Celsius, "learn/Celsius", std_msgs::msg::Float64)
```

只有當型別確實是該訊息的另一種表示法時才適合這樣做，`fw::Image` 之於 `sensor_msgs/msg/Image` 即是一例。不應將不相干的資料套用於現成的訊息，否則 `ros2 topic echo` 與 RViz 會將其解讀為其他內容。

`fw scaffold` 會寫出這個特化，兩個轉換留給你填。每個轉換裡會用註解列出兩邊的欄位。訊息的 `header.stamp` 不用設，fw 會把 envelope 的時間戳寫進去：

```bash
fw scaffold learn/Celsius --kind adapter --to std_msgs/msg/Float64   # 專案已有的型別：寫成 types/celsius_ros.hpp
fw scaffold Celsius --kind type --field v:double --to std_msgs/msg/Float64   # 新型別，adapter 寫在同一個標頭檔
```

已有的型別，它的 `FW_REGISTER_TYPE` 一行寫完、從行首開始時（`--kind type` 寫的就是這樣），指令直接改它的標頭檔：在這一行之前加上新檔案的 `#include`，並把訊息加為第三個參數。寫成別的樣子時，標頭檔不會被改動，指令改為印出這兩行，要你加在 struct 之後、namespace 結束之後。`CMakeLists.txt` 與 `package.xml` 缺該訊息的套件時，也會一併補上。一個型別只會以一種訊息跨框，所以已經有 `.msg` 形式的型別會被拒絕。

[fw 教學](../README.md) › [範例教學](README.md) › B1. 機器人與測試世界

# B1. 機器人與測試世界

B 章從空資料夾做出 `diffbot_fw`：一台雙輪差速機器人的控制，從馬達的力矩一路到走到目標。這一章完成後，專案裡有機器人的描述，並有一張圖在測試世界中執行，讀出機器人的真實位置。

這一章用到這些前面沒有用過的東西：

- **robot.yaml**：機器人的描述，列出感測器、致動器與硬體參數。它屬於機器人，不屬於演算法；同一份描述給模擬的世界與 fw 讀
- **robots:**：圖跑在哪一台機器人上
- **sim target**：同一張圖在模擬的世界裡執行。只有碰硬體的 block 換成連到世界的 bridge，其他 block 是同一份程式
- **測試世界 `fw_sim_mock`**：隨 fw 安裝，不需要模擬器，依 `robot.yaml` 產生感測器與致動器，並有簡單的馬達與差速底盤模型

## B1.1 建立專案

在本機的 VS Code 執行命令面板的 `fw: New project…`（fw-host，[A0.2](a0-start.md#a02-擴充功能)），選 fw 版本與資料夾，名稱輸入 `diffbot_fw`，再按 **Open in Container**（需要 Dev Containers 擴充功能；沒裝時會提議安裝）。不使用介面時：

```bash
docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/work" -w /work ghcr.io/peichunhuang-1/fw-humble:0.3.0 fw new diffbot_fw
code diffbot_fw
```

`fw new` 產生的資料夾見[專案的結構](../concepts/project.md#專案的結構)。本教學之後的指令都在專案資料夾 `diffbot_fw/` 裡、開發容器的終端機中執行（Reopen in Container 之後，VS Code 的終端機就開在這裡；在本機的終端機先 `cd diffbot_fw`）。兩張範例圖之後不用，先刪除：

```bash
rm -r graphs/example*.graph.yaml
```

範例的三個 block（`drivers/example_count`、`drivers/example_pulse`、`algorithms/example`）在 B2 寫好第一個 block 之後再刪：專案裡一個 `.cpp` 都沒有時，`fw_add_blocks()` 會以 `no sources under drivers/, algorithms/, ...` 停止建置。

## B1.2 描述機器人

機器人的描述放在專案的 `robots/diffbot/`，資料夾的名稱就是機器人的名稱。真實的機器人通常有自己的 repo，由好幾個專案共用；這個範例只有一個專案用它，所以放在專案裡。

**`robots/diffbot/robot.yaml`**

```yaml
# diffbot: two driven wheels (left, right) and a caster. The robot's description, shared by the simulated world and
# by fw (robots: in a graph). Its folder is named as its name: under a robots root it is /robots/diffbot.
fw_robot: 1
name: diffbot
model: urdf/diffbot.urdf
sensors:
  encoders:  { kind: joint_state, joints: [left, right] }            # every physics step: the wheels' encoders
  imu:       { kind: imu,    frame: imu_link,       rate: 200 }
  cam_left:  { kind: camera, frame: cam_left_link,  rate: 20, width: 752, height: 480 }
  cam_right: { kind: camera, frame: cam_right_link, rate: 20, width: 752, height: 480 }
actuators:
  motors: { kind: joint_effort, joints: [left, right] }              # the motors' torques
truth: [base_link]
hardware:
  wheel_radius: { value: 50,  unit: mm,    doc: "wheel radius, to the tread" }
  track:        { value: 0.3, unit: m,     doc: "between the wheels' contact points" }
  max_speed:    { value: 20,  unit: rad/s, doc: "the top speed a wheel is commanded" }
  max_torque:   { value: 1.5, unit: N*m,   doc: "the most torque a motor gives, at the wheel" }
  encoder_cpr:  { value: 4096, unit: 1,    doc: "encoder counts per wheel turn" }
```

| 段落 | 內容 |
|---|---|
| `sensors` | 世界送出的資料：兩輪的編碼器（`joint_state`，每個 physics step 一筆）、IMU、雙目相機（B6 給 ORB-SLAM3 用） |
| `actuators` | 世界接收的命令：兩個馬達的力矩（`joint_effort`） |
| `truth` | 只有世界知道的真值，這裡是車身 `base_link` 的位姿；測試與評估用 |
| `hardware` | 硬體參數，名稱與單位由機器人的作者決定。B2 起的 block 由 `robot://diffbot/hardware` 取得，不寫在專案的參數檔裡 |

`model` 指向機器人的 URDF，模擬器以它建出機器人；fw 和測試世界 `fw_sim_mock` 都不讀它，所以缺了它 B1–B5 也照樣能跑。從範例複製。`<fw>` 是你在 [A0.3](a0-start.md#a03-兩個範例專案) clone 的 fw repo（含 submodule）。專案的容器看不到那個資料夾，所以請在你本機的終端機、於專案資料夾執行；容器看得到專案資料夾，檔案馬上就在：

```bash
mkdir -p robots/diffbot/urdf
cp <fw>/examples/diffbot_fw/robots/diffbot/urdf/diffbot.urdf robots/diffbot/urdf/
```

`robot.yaml` 的完整格式見[模擬](../concepts/sim.md#機器人與世界)。

## B1.3 啟動測試世界

`fw_sim_mock` 是 fw 附帶的測試世界：它讀 `robot.yaml`，替每個感測器送出資料、接收每個致動器的命令，並遵循與 Isaac Sim 相同的協定（[模擬的協定](../reference/sim-protocol.md)），所以 fw 這邊分不出兩者。在專案的終端機另開一個分頁執行：

```bash
fw_sim_mock --robot robots/diffbot/robot.yaml:r1 \
    --motor 0.01,0.02,0.05,1.5 --encoder-cpr 4096 --diff-drive 0.05,0.3
```

| 選項 | 意義 |
|---|---|
| `--robot <robot.yaml>:r1` | 放入一台機器人，實例名稱 `r1`；它的 topic 在 `/r1/` 之下 |
| `--motor J,B,FC,TMAX` | 馬達模型：轉動慣量（kg·m²）、黏滯阻尼（N·m·s/rad）、庫倫摩擦（N·m）、力矩上限（N·m）。沒有這個選項時，`joint_effort` 的命令不會使輪子轉動 |
| `--encoder-cpr 4096` | 編碼器每轉的計數：角度以 2π/4096 為單位 |
| `--diff-drive 0.05,0.3` | 差速底盤：輪半徑 0.05 m、輪距 0.3 m。兩輪的轉動推動車身，`truth/base_link` 跟著移動 |

選項的完整說明見[模擬](../concepts/sim.md)的 `fw_sim_mock` 一節。在另一個終端機確認世界已經開啟：

```bash
fw sim world
```

```text
world 'mock': proto 1, realtime, ROS humble, epoch 0 (ROS_DOMAIN_ID 0 (not set), RMW rmw_cyclonedds_cpp)
  r1 (diffbot): encoders, imu, cam_left, cam_right, motors, truth/base_link
/clock: … per second, … x real time
```

第一行的 `ROS_DOMAIN_ID` 與 RMW 是你這台機器自己的設定。

測試世界也送出兩部相機的影像（灰階的平面），這會拖慢它；B1–B5 不需要相機，`/clock` 的速率低於 1.00× 不影響結果。

## B1.4 第一張圖

在命令面板執行 `fw: New empty graph`，名稱 `drive`：它寫出 `graphs/drive.graph.yaml`，內含一個空的 box `main`，並以畫布開啟。先按畫布工具列的 **Build** 建置一次（等同於命令面板的 `fw: Build`，或在終端機執行 `colcon build`）：畫布以專案的 `install/setup.bash` 執行 fw，第一次建置之前 robot 節點列不出機器人的資源（建置結束之前，畫布上方的提示列寫著 `fw check did not run: … install/setup.bash does not exist`，並附一個 **Build** 按鈕；在那之前 palette 是空的，並寫明原因）。畫布上方的 robot 節點寫著 `No robot configured (required for Sim)`：

1. 按 **Add robot…**，選 **A robot.yaml…**，在檔案對話框裡選 `diffbot/robot.yaml`（對話框從專案的 `robots/` 開始；共用的機器人則由 `fw_sim` 管理並自動唯讀掛載在 `/robots`，見[模擬](../concepts/sim.md#機器人與世界)）。B1.3 的世界開著時，清單還會列出 `r1 (diffbot)`（*in the running world*），世界一回應（幾秒內，清單頂端的忙碌條還在跑）就加在最下面：不要選它，選了它機器人會叫 `r1` 而不是 `diffbot`。圖檔多了 `robots:`，路徑相對於圖檔所在的資料夾：

   ```yaml
   robots:
     diffbot: { kind: diffbot, path: ../robots/diffbot }
   ```

   `diffbot` 是圖給這台機器人取的名字（`robot://diffbot/...` 用它），`kind` 是 `robot.yaml` 的 `name:`。
2. 工具列的 **Real | Sim** 切到 **Sim**。robot 節點列出 `diffbot` 的感測器、致動器與 hardware；每台相機還多一列自己的 `camera_info`，所以 `fw sim world` 列出的六個資源在節點上是八列（**Add robot…** 清單裡世界的那一項照資源算：`6 resources`）。世界開著時，節點上方顯示 `world mock · realtime` 與 `drives r1`。
3. 雙擊 box 的名稱 `main`，改名為 `drive`。把 robot 節點的 `truth/base_link` 那一列拖到框內的空白處：這會建立一個**只存在於世界**的 block（`targets: [sim]`），它的輸出綁到世界的 `truth/base_link`。編輯器先問輸出的名稱，預設為資源的名字 `base_link`：輸入 `pose`，也就是之後章節用的名稱。接著在畫布上請你輸入 block 的名稱：輸入 `truth`。
4. 點選 `truth`；畫布右上角的 **Details** 列寫著它的名稱，一開始是收合的：按一下展開詳情面板。在詳情面板的 **Startup taps (saved in graph file)** 勾選輸出 `pose` 的 **publish**：每次執行都把它發布到 `/fw/tap/drive/truth/pose`。詳情面板寫著 `Only in the world`：這種 block 沒有程式碼，它的 port 就是它的綁定。

圖檔的內容：

**`graphs/drive.graph.yaml`**

```yaml
version: 1
ros_distro: humble
robots:
  diffbot: { kind: diffbot, path: ../robots/diffbot }
boxes:
  drive:
    blocks:
      truth: { sim: { pose: truth/base_link }, targets: [sim] }
taps:
  - { output: truth.pose, publish: true }
```

編輯器寫出的檔案多一行空的 `edges: []`，與沒有這行意思相同。

只存在於世界的 block 不寫種類（`algorithm:`、`driver:` …）：它沒有程式，埠就是它的綁定，型別是世界的訊息型別，這裡是 `nav_msgs/msg/Odometry`。在 real target 下它和它的連線都會拿掉，所以這張圖在機器人上什麼也不做。

## B1.5 在世界裡執行

專案已在 B1.4 建置過（**Build**，或 `colcon build && source install/setup.bash`）；按 **Run · sim**，等同於：

```bash
fw launch graphs/drive.graph.yaml --target sim
```

在另一個終端機看 tap：

```bash
ros2 topic echo --once /fw/tap/drive/truth/pose --field pose.pose.position
```

```text
x: 0.0
y: 0.0
z: 0.0
```

機器人停在原點：還沒有任何 block 送出馬達的力矩。B2 讀編碼器，B3 讓輪子轉起來。

## 確認

- `fw check graphs/drive.graph.yaml --target sim` 印出 `ok (1 box(es), 1 block(s))`。
- `fw sim world` 列出 `r1 (diffbot)` 與它的六個資源。
- 執行中 `/fw/tap/drive/truth/pose` 有資料。

## 延伸閱讀

- [模擬](../concepts/sim.md)：機器人與世界、綁定、bridge、時間
- [錄製、回放與重播](../concepts/recording.md#tap)：tap

---

上一步：[A0. 環境與資料](a0-start.md)　下一步：[B2. 馬達與編碼器](b2-motors.md)

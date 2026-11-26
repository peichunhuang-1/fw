[fw 教學](../README.md) › 概念

# 模擬

同一張圖既能在機器人上跑，也能在模擬的世界裡跑。抽換的只有碰到硬體的 block（device 與 driver）：在 **sim target** 下，框架把它們各自換成一個連到世界的 **bridge**，埠完全相同。其他 block，包括致動者和它的 `SAFE_STOP`、`WATCHDOG`，在兩個 target 下都是同一份程式。

世界是另一個程式：放了機器人的模擬器，例如 Isaac Sim。它遵守[模擬器協定](../reference/sim-protocol.md)。沒有模擬器時可以用 `tools/fw_sim_mock.py` 測試，它是一個遵守同一份協定的世界。

> 現況：支援 realtime 模式與世界的 reset。lockstep 模式尚未支援。一次啟動只驅動世界裡的一台機器人。同一張圖為兩台機器人各啟動一次還不支援，因為 fw 自己的 topic（`/fw/...`）會撞名。

## 機器人與世界

機器人由它自己 repo 裡的 `robot.yaml` 描述：有哪些感測器、致動器，以及可以取得 ground truth 的 link（[機器人描述](../reference/sim-protocol.md#機器人描述)）。圖在最外層指名它：

```yaml
sim: { robot: ../../rover, instance: r1 }   # robot.yaml 或它所在的資料夾，相對於圖檔
```

| 鍵 | 意義 |
|---|---|
| `robot` | 必填。`robot.yaml`（或放它的資料夾），相對於圖檔 |
| `instance` | 世界裡有好幾台同種機器人時，世界給這台取的名字；`fw launch --instance` 可以覆寫 |
| `mode` | `realtime`（預設）或 `lockstep`（尚未支援） |

這個檔案和圖一起讀，所以 `fw check` 不需要世界就能檢查綁定。

## 把 block 綁到世界

device 或 driver 寫明它的哪個埠對應機器人的哪個資源：

```yaml
boxes:
  ctl:
    blocks:
      wheels: { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
      imu:    { driver: ImuSerial, sim: { imu: imu } }
      truth:  { sim: { pose: truth/base_link }, targets: [sim] }
```

- `sim:` 的鍵是這個 block 的埠，值是機器人的資源：感測器（`imu`；相機的 `front/camera_info`）、致動器（`wheels`），或 ground truth 的 link（`truth/base_link`）。
- 輸出綁感測器，device 的寫入輸入綁致動器。
- block 的每個輸出與每個寫入輸入都必須綁定。沒綁的是錯誤，訊息會列出它，因為在世界裡它會悄悄地沒有資料。
- block 的參數（它的 `latest` 輸入）bridge 用不到，sim target 下接到它們的連線會拿掉。
- `targets: [sim]` 讓 block 只存在於世界，`targets: [real]` 只存在於機器人上。在另一個 target 下，這個 block 和它的連線都會拿掉。只存在於世界的 block 不寫種類：它的埠就是它的綁定，型別取世界的 msg 型別。

在 real target 下，`sim:` 不會用到。

### 型別

綁定的埠傳的是世界的訊息，所以埠型別的 `.msg` 形式必須是該資源的 msg 型別。`JointState` 的埠可以直接綁 `joint_state` 感測器。原生型別則透過它的 `.msg` 形式綁定：用那個 msg 註冊它，並寫一個 `TypeAdapter`（[TypeAdapter](types.md#typeadapter)）。沒有 `.msg` 形式的型別不能綁定。`fw check` 會說明缺了什麼：

```text
error: sim target: 'wheels.cmd' has the type 'drive/MotorCommand' (.msg form drive_msgs/msg/MotorCommand) and the world's 'wheels' is sensor_msgs/msg/JointState; to bind it, register drive::MotorCommand with that message (FW_REGISTER_TYPE(drive::MotorCommand, "drive/MotorCommand", sensor_msgs::msg::JointState) and a rclcpp::TypeAdapter, §4.5)
```

一個型別只有一個 `.msg` 形式，實機 device 與世界共用它。要模擬的 device，它的型別就選世界的 msg 當 `.msg` 形式。

## bridge 做什麼

| bridge | 取代 | 讀 | 寫 |
|---|---|---|---|
| `fw/sim/Device` | device | 被讀取時（group 的每個週期，不在 group 時依它的週期），送出每個輸出在上次讀取之後收到的最新一筆世界訊息 | 寫給它的值當場在寫入者的執行緒上，發到致動器的命令 topic |
| `fw/sim/Source` | driver，或只存在於世界的 block | 世界的訊息一到就送出 | |

- device 的 bridge 仍然是 device：留在原本的 group 裡，週期一開始先讀它再執行成員，也只有致動者能寫它（[Device 與致動者](device.md)）。
- 硬體不會被開啟：被換掉的 block 的函式（`ON_CONFIGURE`、讀、寫）一個都不會被呼叫。
- 命令與 `SAFE_STOP` 的停止值都只是寫給 device 的一般值，所以兩者都會送到世界。世界會保持最後一個命令直到下一個；命令停了要停下來，靠的是致動者的 `WATCHDOG`，和實機一樣。
- 有 header 的訊息以它的 `header.stamp`（模擬時間）當時間戳。
- 重播或 job 時，bridge 和 device 一樣不開啟，除非 `actuate: true`。

sim target 下，沒有 `sim:` 的 device 是錯誤，因為它會開啟硬體。沒有 `sim:` 的 driver 給警告，因為它讀的可能是檔案或網路，不一定是硬體。

## 執行

```text
fw check rover.graph.yaml                       # real target；圖有 sim: 時也檢查 sim target
fw launch rover.graph.yaml --target sim [--instance r1]
```

圖有 `sim:` 時，`fw check` 也會檢查 sim target，只有該 target 才有的訊息前面標 `sim target:`。`--target sim` 則只檢查它。替這種圖寫出的 launch file 有 `target` 與 `instance` 兩個 launch 參數（`ros2 launch <檔案> target:=real` 就是在機器人上跑）。

sim target 下，每個框：

1. 最多等 10 秒，等世界出現（`/fw_sim/world`）。沒有世界、協定版本或 ROS 版本不同、世界的模式與圖不同時，不啟動。
2. 決定它驅動哪一台機器人：`instance` 指名的那台，否則是世界裡唯一一台同種的機器人。有好幾台時不啟動，訊息會列出它們。
3. 檢查圖綁定的每個資源都在那台機器人上，種類也和 `robot.yaml` 寫的一樣。
4. 在機器人的 namespace 裡執行（`/r1/ctl`），並使用 `use_sim_time`。bridge 的 topic 相對於這個 namespace，所以是 `/r1/joints`、`/r1/wheels/cmd`；圖上其他的 topic 照寫的名稱。
5. activate 之前向世界發 hello，停止時發 bye。
6. activate 之後，世界的 `/clock` 5 秒都沒有動就不再繼續執行：世界暫停了，或是沒有發布 `/clock`。

```text
error: box 'ctl' cannot start in the simulated world: the world has several rover: r1, r2; name one (sim: instance: in the graph, or fw launch --instance)
```

## 世界重新開始時

世界可以重新開始（reset）：場景回到起點，時鐘也是。這時圖上的每個框不必重新啟動，而是依序：

1. 停止，和 deactivate 一樣。致動者執行 `SAFE_STOP(deactivate)`，停止值會送到世界；已經收到的資料會處理完。
2. 告訴世界它準備好了。世界等所有框都準備好，再重設場景與時鐘。
3. 世界說 start 時，框重新 activate，所有狀態依一般的 activate 規則重設（[生命週期](basics.md#生命週期)）。device 的 bridge 不會送出 reset 之前收到的資料。

```text
[fw:ctl] the simulated world starts over (epoch 1): stopping
[fw:ctl] the simulated world started again (epoch 1)
```

每次 reset 開始一個新的 epoch，比目前舊的 epoch 的 reset 或 start 一律忽略。

## 時間

世界是唯一的時鐘。`PERIOD`、group、`WATCHDOG` 與 `input_timeout` 都跟著它的 `/clock` 走，所以世界發布 `/clock` 的間隔不能長於圖上最短的週期。世界暫停時什麼都不計時，暫停不會觸發 watchdog。時鐘倒退時（世界重新開始），group 從新的時間重新起算週期，`WATCHDOG` 與 `input_timeout` 也從新的時間起算。

## 在編輯器裡

尚未支援。預計加入：在畫布上把埠綁到世界的資源、一個代表世界的節點，以及 real / sim 的切換。

[fw 教學](../README.md) › 概念

# 模擬

同一張圖既能在機器人上跑，也能在模擬的世界裡跑。抽換的只有碰到硬體的 block（device 與 driver）：在 **sim target** 下，框架把它們各自換成一個連到世界的 **bridge**，埠完全相同。其他 block，包括致動者和它的 `SAFE_STOP`、`WATCHDOG`，在兩個 target 下都是同一份程式。

世界是另一個程式：放了機器人的模擬器，例如 Isaac Sim。它遵守[模擬器協定](../reference/sim-protocol.md)。沒有模擬器時可以用 `fw_sim_mock`（隨 fw 安裝；原始碼在 `tools/fw_sim_mock.py`） 測試，它是一個遵守同一份協定的世界。

`fw_sim_mock` 依 `robot.yaml` 放置機器人，以運動學模型移動它，感測器送出合成的資料（相機影像是合成的圖樣）。以下選項讓它更接近實際的馬達：

```bash
fw_sim_mock --robot robots/diffbot/robot.yaml:r1 --mode lockstep \
    --motor 0.01,0.02,0.05,1.5 --encoder-cpr 4096 --diff-drive 0.05,0.3
```

| 選項 | 意思 |
|---|---|
| `--motor J,B,FC,TMAX` | `joint_effort` 的關節是馬達：保持最後收到的力矩（限制在 `TMAX` N·m 內），轉動慣量 `J`（kg·m²），受黏滯阻尼 `B`（N·m·s/rad）與庫倫摩擦 `FC`（N·m）；靜止時力矩不超過摩擦就不動。沒有這個選項時，一個力矩命令只把 effort × dt 加到速度上一次 |
| `--encoder-cpr N` | `joint_state` 是編碼器：位置以每圈 `N` 格取整，不給速度（由機器人端估測） |
| `--diff-drive RADIUS,TRACK` | 左右輪（`left`、`right`，或 `fl`／`rl` 與 `fr`／`rr`）的轉速推動車體，而不是 `base_twist` |
| `--dt`、`--rtf`、`--reset-after`、`--duration` | 物理步長（預設 0.002 s）、realtime 的速度倍率、啟動後幾秒重置一次、幾秒後結束 |

`fw_sim_mock --help` 列出全部選項；執行中可從標準輸入下 `reset`、`pause`、`resume`、`status`、`quit`。

> 現況：支援 realtime 與 lockstep 兩種模式，以及世界的 reset。一次啟動只驅動世界裡的一台機器人。同一張圖為兩台機器人各啟動一次還不支援，因為 fw 自己的 topic（`/fw/...`）會撞名。

## 機器人與世界

機器人由它自己 repo 裡的 `robot.yaml` 描述：有哪些感測器、致動器，以及可以取得 ground truth 的 link（[機器人描述](../reference/sim-protocol.md#機器人描述)）。圖在最外層的 `robots:` 指名它，用的是圖自己給它的名字，兩個 target 共用同一項。`sim:` 寫世界的設定：

```yaml
robots:
  rover: { kind: rover, path: /robots/rover, instance: r1 }   # kind：robot.yaml 的 name；path：它的資料夾（不寫：只有名字）
sim: { mode: lockstep }
```

| 鍵 | 意義 |
|---|---|
| `kind` | 必填。機器人 `robot.yaml` 的 `name:` |
| `path` | 機器人的資料夾（或它的 `robot.yaml`），相對於圖檔或絕對路徑。在 robot 根目錄下是 `/robots/<kind>`，資料夾名稱必須等於 kind |
| `instance` | sim target 下世界的實例（也是它的 topic 的 namespace），世界裡有好幾台同種機器人時寫；`fw launch --instance` 可以覆寫。不寫：世界裡唯一的那個同種實例 |

有 `path` 時，`robot.yaml` 和圖一起讀，所以 `fw check` 不需要世界就能檢查綁定。只寫名字（沒有 `path`）時，`fw check` 只檢查綁定的埠名稱；資源和型別在框連上世界時才檢查，編輯器的 world 節點也會列出世界建好的資源。

| `sim:` 的鍵 | 意義 |
|---|---|
| `mode` | `realtime`（預設）或 `lockstep`（[lockstep](#lockstep)） |
| `step_timeout` | lockstep：框等待一步的資料多久，之後就不再等；預設 2s |

編輯器在 **Sim** 下由 robot 節點寫這兩個鍵：**mode** 選單，以及 lockstep 時的 **step timeout**。選回 `realtime` 會拿掉 `mode`；`sim:` 因此空了時，有 block 綁定到世界就整個拿掉，沒有的話留下 `sim: {}`，讓圖保有 sim target。

圖有 `sim:`，或有 block 綁定到世界（block 的 `sim:`）時，才有 sim target；只有 `robots:` 的圖沒有。目前一張圖只有一台機器人；第二台會報錯「multi-robot is not supported yet」。

`sim:` 不再指名機器人：舊的 `robot` 與 `instance` 鍵是錯誤，訊息會寫出 `robots:` 裡該怎麼寫。編輯器的 **Add robot…** 會把機器人寫進 `robots:`，並拿掉舊鍵。

機器人的名字只能用 `a-z`、`0-9` 與 `_`：`robots:` 的鍵、`kind`、`instance`，以及 `robot.yaml` 的 `name:` 都是。

robot 的根目錄：共用的機器人與世界放在主機固定的根目錄 `~/.local/share/fw/assets/` 下（`robots/` 與 `worlds/`），由 `fw_sim` 負責管理。`fw new` 產生的 `.devcontainer/devcontainer.json` 會自動在啟動前建立目錄，並把 `~/.local/share/fw/assets/robots` 掛在 dev container 的 `/robots`；舊專案可用 `fw robots migrate` 更新掛載，Rebuild Container 後生效。fw 只在你同步機器人時寫這個資料夾。

### 兩邊是同一台機器人

圖可以用專案自己的機器人（`path: ../robots/rover`），世界用的是共用資料夾裡同名的那一台。兩份內容不同時，topic 照樣連得上，行為卻會不對，例如頻率、frame 或關節名不同。因此 box 連上世界時會比對，不是同一台就不啟動，並列出每一處不同。

規則只有一條，不分是哪個欄位，fw 不認識的欄位也算：兩份 `robot.yaml` 讀成資料後要完全相同，`model:` 指到的檔案內容也要相同。

| 差異 | 算不算不同 |
|---|---|
| 註解、縮排、`{ }` 或換行的寫法、`200` 與 `200.0` | 不算 |
| 同一層的欄位換順序 | 不算 |
| 欄位在另一層，多了、少了或值不同 | 算 |
| 清單的順序，例如 `[fl, fr]` 與 `[fr, fl]` | 算 |

URDF 再指到的 mesh 不比對，同步時會一起複製。真的是另一台機器人，就給它另一個 `name:`。圖只寫 `kind`、沒有 `path` 時沒有東西可比：機器人是什麼由世界決定。

讓兩邊相同：

- 畫布切到 Sim 時，robot 節點標示它和共用的是否相同；選取它，詳情面板的 **Shared robot** 列出每一處不同，並有 **Update the shared robot…**（專案 → 共用）與 **Take the shared robot…**（共用 → 專案）。
- 指令是 `fw robots diff` 與 `fw robots sync`（[指令](../reference/commands.md)）。

世界載入機器人之後檔案才改的話，要在 fw sim 裡 Reload 那台機器人，錯誤訊息會這樣寫。有 sim target 的圖，`fw check` 在啟動前就會對不同的機器人提出警告。

## 機器人的硬體參數

機器人的硬體參數（輪半徑、輪距、馬達的最高轉速）屬於機器人，不屬於演算法。它們只寫一次，寫在機器人 `robot.yaml` 的 `hardware:`，名字與單位由機器人作者決定（[機器人描述](../reference/sim-protocol.md#硬體參數)）。block 用一個埠整包接收，型別是 `FW_HARDWARE` 結構（[參數](params.md#來自機器人的硬體參數)），fw 在載入圖時逐欄填入。

1. 機器人（`/robots/rover/robot.yaml`）：
   ```yaml
   hardware:
     wheel_radius: { value: 60,   unit: mm,    doc: "wheel radius, to the tread" }
     track:        { value: 0.34, unit: m }
     max_wheel:    { value: 30,   unit: rad/s }
   ```
2. block 的結構，用演算法自己的名字與單位（`params/drive_geometry.hpp`）：
   ```cpp
   struct DriveGeometry { double wheel_radius = 0; double track = 0; double max_speed = 0; };
   FW_HARDWARE(ekf_nav::DriveGeometry,
               FIELD(wheel_radius, UNIT("m")), FIELD(track, UNIT("m")), FIELD(max_speed, UNIT("rad/s")))
   ```
   它和參數一樣是 `latest` 輸入：`INPUTS(("hw", ekf_nav::DriveGeometry, latest), ...)`。
3. 圖：一條連線，加上名字不同的欄位：
   ```yaml
   robots:
     rover: { kind: rover, path: /robots/rover }
   boxes:
     drive:
       blocks:
         speed:  { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }   # 欄位：機器人的項目
         motors: { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
   edges:
     - robot://rover/hardware -> [speed.hw, motors.hw]
   ```
4. block 拿到什麼：每個欄位取 block 的 `hardware:` 指定的項目，沒指定就取同名的項目，並換算成欄位的 `UNIT`（60 mm → 0.06）。之後和 `config://` 檔案的值一樣讀進結構：`hw.wheel_radius == 0.06`、`hw.track == 0.34`、`hw.max_speed == 30`。在 configure 時送一次，之後不會變。
5. 來源：real target 下是機器人的 `robot.yaml`（`path`；只有名字的機器人沒有，在 real 下是錯誤）。sim target 下是世界送來的（`instances[].hardware`）；也有 `path` 時，兩邊要是[同一台機器人](#兩邊是同一台機器人)。

以下在 `fw check` 與啟動時都是錯誤：

- `FW_HARDWARE` 的埠只接 `robot://<robot>/hardware`：`config://` 檔案、其他 block 的輸出、沒有連線都會被拒絕。
- 每個欄位都要找到項目；找不到時指出是哪一個，並列出機器人最接近的名字。
- 單位相同或可換算（`mm` 到 `m`、`rpm` 到 `rad/s`）；不同維度的單位會被拒絕。
- `robot://` 是唯讀的：寫入它的連線與 `fw params set robot://...` 都會被拒絕。
- `FW_HARDWARE` 的欄位不能有 `DEFAULT` 或 `RANGE`，數字一定要有 `UNIT`（編譯錯誤）。

fw 分辨不出來的：把硬體值宣告成一般參數（`FW_PARAMS` 結構裡的 `wheel_radius`，從 `config://` 給值），或在程式裡寫成常數。機器人的值請只寫在它的 `robot.yaml`；其餘靠 review。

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
- 一個致動器只能由一個 block 寫入。兩個 block 綁到同一個致動器時，不論在同一個框或不同的框、手寫的或由子圖放置的，都是錯誤，因為它們會互相搶奪同一組關節。其他 block 的命令應送到寫入它的那個 block。感測器則可由多個 block 讀取。
- block 的每個輸出與每個寫入輸入都必須綁定。沒綁的是錯誤，訊息會列出它，因為在世界裡它會悄悄地沒有資料。
- block 的參數（它的 `latest` 輸入）bridge 用不到，sim target 下接到它們的連線會拿掉。
- `targets: [sim]` 讓 block 只存在於世界，`targets: [real]` 只存在於機器人上。在另一個 target 下，這個 block 和它的連線都會拿掉。只存在於世界的 block 不寫種類：它的埠就是它的綁定，型別取世界的 msg 型別。但一個埠接到的輸入若都要同一個 fw 型別，而該型別的 `.msg` 形式正是世界的 msg 型別（例如 `fw::Image` 之於 `sensor_msgs/msg/Image`），埠就取這個型別，因此可以直接接到 fw 原生型別的輸入；輸入要的型別不一致時，仍取世界的 msg 型別，`fw check` 會指出不相符的連線。

在 real target 下，`sim:` 不會用到。

### 型別

綁定的埠傳的是世界的訊息，所以埠型別的 `.msg` 形式必須是該資源的 msg 型別。`JointState` 的埠可以直接綁 `joint_state` 感測器。原生型別則透過它的 `.msg` 形式綁定：用那個 msg 註冊它，並寫一個 `TypeAdapter`（[TypeAdapter](types.md#typeadapter)）。這個 adapter 可以用 `fw scaffold <type> --kind adapter --to <msg>` 產生。沒有 `.msg` 形式的型別不能綁定。`fw check` 會說明缺了什麼：

```text
error: sim target: 'wheels.cmd' has the type 'drive/MotorCommand' (.msg form drive_msgs/msg/MotorCommand) and the world's 'wheels' is sensor_msgs/msg/JointState; to bind it, register drive::MotorCommand with that message (FW_REGISTER_TYPE(drive::MotorCommand, "drive/MotorCommand", sensor_msgs::msg::JointState) and a rclcpp::TypeAdapter)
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
- 有 header 的訊息以它的 `header.stamp`（模擬時間）當時間戳。0 也是一個時間（世界從 0 起算，reset 後也是），不會被換成收到的時間。
- 重播或 job 時，bridge 和 device 一樣不開啟，除非 `actuate: true`。

sim target 下，沒有 `sim:` 的 device 是錯誤，因為它會開啟硬體。沒有 `sim:` 的 driver 給警告，因為它讀的可能是檔案或網路，不一定是硬體。

## 執行

```text
fw check rover.graph.yaml                       # real target；圖有 sim: 時也檢查 sim target
fw launch rover.graph.yaml --target sim [--instance r1]
fw sim world rover.graph.yaml                   # 不啟動任何東西：世界、它的 /clock，以及這張圖能不能在裡面執行
```

圖有 `sim:` 時，`fw check` 也會檢查 sim target，只有其中一個 target 才有的訊息前面標 `real target:` 或 `sim target:`。例如感測器只存在於世界（`targets: [sim]`）的圖，在 real target 下沒有東西接到讀取它們的 block，這些訊息就標著 `real target:`。`fw check --json` 不加前綴，改以每筆診斷的 `targets` 表示。`--target sim` 則只檢查它。替這種圖寫出的 launch file 有 `target` 與 `instance` 兩個 launch 參數（`ros2 launch <檔案> target:=real` 就是在機器人上跑）。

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
3. 世界說 start 時，框重新 activate，所有狀態依一般的 activate 規則重設（[生命週期](basics.md#生命週期)）。device 的 bridge 不會送出 reset 之前收到的資料。reset 之前的世界資料若在這之後才到（時間戳不早於框停下的時間），每個輸入都會丟掉，直到新 epoch 的第一則，最多丟 1 秒；統計裡記為 `old_epoch`。[lockstep](#lockstep) 時不會有遲到的資料：世界與每個框送出的都到達之後，世界才重新開始。

```text
[fw:ctl] the simulated world starts over (epoch 1): stopping
[fw:ctl] the simulated world started again (epoch 1)
```

每次 reset 開始一個新的 epoch，比目前舊的 epoch 的 reset 或 start 一律忽略。block 的成員變數在 reset 前後保留（它是被 deactivate 再 activate，不是重建）；狀態應該隨世界重新開始的 block，在 `ON_ACTIVATE` 裡重設它。

## lockstep

realtime 模式下，世界依自己的步調前進，圖在一步之內能做完多少，取決於機器有多快。`mode: lockstep` 時，世界與圖輪流進行：每個框都處理完這一步，世界才推進下一步，所以不論誰快誰慢，同一次執行的結果都相同。

每一步，框會：

1. 等世界這一步送出的感測器資料全部到達。
2. 把自己的時間推進到這一步的時間。這時才執行到期的工作（`PERIOD`、group 週期、device 的讀取），所以它們看得到這些資料。
3. 等所有工作都執行完、佇列清空，再告訴世界。跨到其他框的資料、送往世界的命令都會在途中計數，所以世界也會等它們到達。

不需要其他設定：圖的 `sim: { mode: lockstep }` 與世界的模式必須相同。lockstep 下框之間的連線一律改為 reliable，因為每一步都要等送出的資料全部到達。

- group 內的順序是確定的。group 外，同一步的資料可能由多個 worker 平行處理，讀 `latest` 輸入的 block 看到它們的先後可能不同。需要逐位元重現的部分應放進 group，或讓該框 `workers: 1`。lockstep 的圖裡有這種 block 時，`fw check` 會為每個框給一則 note，列出那些 `latest` 輸入。
- 資料一直沒到（世界掉了一筆）時，這一步會等 `step_timeout`，之後框不再等並發出警告；這次執行已不是決定性的：

  ```text
  [fw:ctl] warning: lockstep: step 840: 1 message(s) on /r1/joints did not arrive within 2000 ms; going on without them (this run is not deterministic)
  ```

- 執行中途才啟動的框，從它看到的第一個 step 起算。
- 世界與框只互相等待，不等圖外旁聽的節點。用 `ros2 bag record` 之類的工具錄下一次執行時，偶爾（約每 100 次啟動一次）會少了某個框最先送出的幾則：那時工具還沒有連上。要從第一則開始的紀錄，用 fw 自己的錄製（[錄製檔](recording.md#錄製檔)）：它在框裡寫檔，不需要連線。或等工具收到第一則之後，再讓世界 reset，從新的 epoch 開始比對。

## 時間

世界是唯一的時鐘。`PERIOD`、group、`WATCHDOG` 與 `input_timeout` 都跟著它的 `/clock` 走，所以世界發布 `/clock` 的間隔不能長於圖上最短的週期。世界暫停時什麼都不計時，暫停不會觸發 watchdog。時鐘倒退時（世界重新開始），group 從新的時間重新起算週期，`WATCHDOG` 與 `input_timeout` 也從新的時間起算。

## 在編輯器裡

每張圖都有 **Real | Sim** 兩個 target。切換在畫布工具列的 **Run** 旁邊（亮的那一個是目前的 target），分頁標題列（右上角）也有同一個切換鈕。它決定畫布顯示哪個 target，也決定 **Run** 怎麼執行：按鈕寫 **Run · real** 或 **Run · sim**，Sim 時是 `fw launch --target sim`。Problems 與畫布上的標示只列目前 target 的訊息（以及兩個 target 都有的）；只有另一個 target 才有的訊息不列出，而是在切換鈕的那一側顯示數量，例如 **Real ⚠2**，滑鼠移上去說明切過去才看得到。還沒選機器人的圖也可以切到 Sim，只是沒有世界可跑，`fw check` 會說缺機器人。

切到 Sim 時：

- robot 節點列出機器人的感測器與致動器（`fw check` 讀過 `robot.yaml` 之後才會出現）。
- 每個綁定畫成一條綠色虛線：輸出接到感測器，致動器接到 device 的寫入輸入。有 `sim:` 的 block 標上 **sim**，表示它在這個 target 下會換成 bridge。
- 從 device 或 driver 的埠拖到 world 的資源，就寫入它的 `sim:`；刪掉那條線就拿掉綁定，最後一個拿掉時 `sim:` 也一起拿掉。方向或型別不合的線放不下去，提示會說明原因，例如：

  ```text
  imu.imu is sensor_msgs/msg/Imu, and joints is sensor_msgs/msg/JointState
  ```

  原生型別缺 `.msg` 形式或 TypeAdapter 時，提示也會列出要註冊的 C++ 型別。如果那是專案自己的型別，而且還沒有 `.msg` 形式，提示會附上 **Write a TypeAdapter…**：它以 `fw scaffold --kind adapter` 產生對應到該資源訊息的 adapter，在型別的標頭檔裡 include 它並把訊息加為 `FW_REGISTER_TYPE` 的第三個參數，再開啟新檔案。標頭檔的 `FW_REGISTER_TYPE` 不是一行寫完時，標頭檔不會被改動，改為一併開啟它，並說明要手動改什麼。填好並建置後，再拉一次就能綁定。
- group 收合成一個節點時，它的 device 可綁定的埠（每個輸出與寫入輸入）在 Sim 下一律露在節點上，不能隱藏：綁定從這裡拉，綁定線也畫在這裡。group 的分頁裡沒有 robot 節點。
- world 節點會顯示執行中的世界（每 15 秒用 `fw sim world` 看一次，**Look again** 立即再看）：世界的名字、模式、`/clock` 的速率，以及圖能不能在裡面執行。每個綁定的資源旁有圓點：實心表示世界有在發布（或訂閱）它的 topic。世界有好幾台同種機器人時，可以從 **instance** 選單挑一台（`sim: instance:`）。
- 選取 device 或 driver 時，詳情面板有 **Sim binding**：每個可綁定的埠一個下拉選單，只列出合適的資源。
- 從 world 的感測器拖到畫布的空白處，會建立一個只存在於世界的 block（`targets: [sim]`），它的一個輸出綁到該感測器，例如 ground truth。拖到這種 block 上則替它加一個輸出；它詳情面板 **Sim binding** 下的 **Add an output…** 也可以。**New block…** 的 **from the world (sim only)** 也能建立，它列出世界（世界沒開時是 robot.yaml）的感測器與 truth link。每張圖都有這個選項：圖還沒有機器人時，會先請你選一台，選完直接列出它的感測器。
- 只存在於另一個 target 的 block 顯示為淡色。
- 機器人的硬體參數：有 `robots:` 時，robot 節點在兩個 target 下都在畫布上（Real 下只有硬體參數）。它的 **hardware** 埠就是機器人全部的硬體參數：拖到 block 的 `FW_HARDWARE` 輸入，就寫入 `robot://<robot>/hardware -> block.port`；block 在 group 裡時，這個輸入一律露在 group 的節點上，拖到那裡。機器人命名不同的欄位，在 block 的 `hardware:` 裡對應：選取 block，詳情面板的 **Hardware** 每個欄位一個選單，只列單位相容的項目並附上換算後的值；機器人沒有同名項目時，問題列表裡那一則有 **Map <欄位> to <項目>**，一鍵寫入名字最接近的那個。從它拉到其他輸入，或從別處拉進 `FW_HARDWARE` 輸入，都會被拒絕並說明原因。
- robot 節點的 **New struct…** 寫出一個 `FW_HARDWARE` 結構，在[區塊編輯器](../reference/tools.md#區塊編輯器)裡完成：**From robot.yaml** 列出機器人的項目，可以逐一或全部加入，每個欄位用它的名字與單位（名字相同，block 就不必寫 `hardware:`），也可以自己加欄位。**New block…** 的種類 **hardware** 開啟同一個頁面。
- 每張圖的畫布上都有 robot 節點。還沒選機器人時，它寫 `No robot configured (required for Sim)`。節點上有 **Add robot…**（已有機器人時是 **Change robot…**；同命令面板的 **fw: Add robot… / Change robot…**）：列出專案自己的機器人（`robots/<name>/`，並寫出和共用的是否相同）、共用的 `/robots/<kind>` 機器人（由 `fw_sim` 管理）、執行中世界的機器人、以及任意位置的 `robot.yaml`，選的那一台寫進 `robots:`。清單立刻出現；執行中世界的機器人等世界回應（幾秒，清單在忙）才加在最下面，原本反白的那一項不會跳開。換機器人時，圖裡的名字不變（`robot://<名字>/` 的線照樣成立），只換 kind、路徑與 instance；`sim:` 舊的 `robot` 與 `instance` 會拿掉（寫在那裡的 instance 留給這台機器人）。從執行中的世界選時，機器人名字取世界的 instance，這一側也有它的資料夾時一併寫入，並切到 Sim。
- 新專案會自動把主機固定的 `~/.local/share/fw/assets/robots` 掛在 `/robots`。若開啟舊專案而這個 container 還沒掛載 `/robots`，且圖的機器人在 `/robots` 之下（或有 `robot://` 線而沒有資料夾）時，robot 節點顯示 **not mounted** 與 **Update .devcontainer…** 按鈕，hardware 埠寫 not mounted，編輯器也跳出一次警告，按下去就執行 `fw robots migrate` 寫入固定掛載並提議 Rebuild Container；`fw check` 則是錯誤。
- 圖裡（子圖除外）每個 block 的型別列上有一個小切換鈕，顯示它存在於哪裡：**real+sim**、**real** 或 **sim**。點一下換到下一個，並寫入它的 `targets:`（兩者都有時拿掉 `targets:`）。不在目前 target 的 block 以虛線框、淡色顯示，但切換鈕維持清楚，可以直接點回來。只存在於世界的 block 顯示固定的 **sim**，不能點：它沒有種類可以在機器人上執行。在畫布上，它的接腳可以連到型別由該訊息解碼而來的輸入（例如 `sensor_msgs/msg/Image` 連到 `fw::Image`），規則與 `fw check` 相同。它的綁定就是它的接腳，因此刪除最後一條綁定線時，block 會一起刪除，連同它的連線與 tap（可以復原）。要建立這種 block，從機器人節點把一個 sensor 拖到畫布的空白處，或用 New block 的 from the world (sim only)：兩者都一次建立 block 並綁定該 sensor。圖檔有錯誤而 `fw check` 無法讀取時，機器人節點保留上一次讀取到的資源與綁定線。工具列的 Run 寫出會執行哪個 target（**Run · real** 或 **Run · sim**）。

world 節點的位置和其他節點一樣存在 layout 檔，Real 與 Sim 各有一份排版。

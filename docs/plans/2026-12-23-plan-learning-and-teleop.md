# 設計與分期計畫：遙控（手把）與學習類 block

> 狀態：2026-12-23 定方向（第二版），**未開始實作**。合併 [2026-12-20 中長期計畫](2026-12-20-plan-roadmap.md) 的第 3 組（手把）與第 4 組（學習類 block）。
>
> 依據：2026-12-22 至 12-23 與使用者的兩輪調查與逐點回覆；一份可操作的介面草圖（claude.ai 的 Design canvas「fw 學習型 block 與遙控的介面草圖」，只有使用者看得到）；以及一份對第一版的審查，它對照了框架規則與程式碼，第二版依審查修正（§2）。§10 的待決事項有預設值，開工到那一項時再確認。
>
> 本檔是當時的設計紀錄。各期做完時，規則寫回 [framework/](framework/README.md)，使用者看得到的行為寫進 `fw/docs/`（中英兩份）。

## 1. 定案摘要

| 項目 | 定案內容 |
|---|---|
| **第一個情境** | 遙控 → 錄示範 → 訓練 → 部署。不是「LLM 下任務」。分期照這個閉環排（§9）。 |
| **fw 的定位** | fw 不實作學習演算法（PPO 等在 Python 的 trainer）。fw 提供：機器人與介面的唯一來源（契約）、部署、用同一份控制圖做 sim2sim 驗證、收資料，以及可多開的環境（§8）。 |
| **模擬與實機一致** | 控制圖在 real 與 sim 兩個 target 下不改。幾何只來自機器人的模型檔（URDF 等）；每一台的校正值在 `calib://`，不在 robot.yaml。 |
| **快慢的界線** | 界線是「計算」和「等待」，不是樹和 block。計算型的工作是一般 block；等待型的工作（Python 行程、HTTP、Jev、遠端 GPU）在 IO 層等，做成 CALLS 的提供者，不占 worker（框架計畫 §4.3「不提供同步呼叫」、§5 第三方的規則）。下游要不要等，自己用 `latest` + `fw::Optional` 決定。 |
| **模型 block 分兩種** | 計算型的 `fw/Model`（行程內 ONNX）是一個 algorithm，可以進控制迴圈 group；等待型的是「呼叫者 + 提供者」兩個節點。兩種各有自己的 fallback，不互相 fallback（§5.4）。 |
| **Python** | 長期必須支援（訓練）。不嵌進 `fw_container`：Python worker 是一個提供者，監督一個 Python 行程，以共享記憶體傳 tensor。 |
| **Fallback** | 圖上明寫，能在圖編輯器裡編輯（details 面板），不能只靠文字編輯器。wrapper 關掉函式庫自己的靜默 fallback（例如 ONNX Runtime 的 `session.disable_cpu_ep_fallback=1`）。 |
| **Adaptor** | 轉換 block → 輸入輸出都是 tensor 的模型 block → 轉換 block。框架的任務是讓「寫轉換」變得容易。 |
| **手把是 device** | 手把有寫通道（LED、震動），之後的主從手臂（小手拉大手）、力回饋搖桿寫的是推向人手的力，所以照框架的定義是 device。寫它的必須是有 `SAFE_STOP` 的致動者：力回饋裝置斷線或出錯時，力要歸零。主從手臂這類裝置這一輪只確認介面放得下，不實作。 |
| **手把的通道** | SDL 的標準配置，用 `sensor_msgs/Joy`；用 SDL2 的 GameController API 讀，不自己讀 evdev。 |
| **手把在模擬中** | 手把是機器人身上的一種感測器（robot.yaml 的 `kind: gamepad`，只表示「有一個手把接收器」）；接上哪一支由 SDL 自動認出，不用 config 指定，圖也不必為了 real 或 sim 改寫。沒有實體手把時，從 fw_sim 側欄打開虛擬手把，像旁觀相機那樣。 |
| **安全停止** | 安全值一律在致動者的 `SAFE_STOP`，不在 device（device 不能有 `SAFE_STOP`）：輪子送零、四足進 damping、無人機請飛控的 failsafe、手把關掉震動。 |
| **遙控的模式** | manual / auto 是明確的模式，用按鍵切換。manual 下放開 deadman 就是停車；auto 必須明確切入，不會因為放開 deadman 而自動交給自主策略（§3.4）。 |
| **robot.yaml 的版本** | 讀者對不認得的 kind 只警告並略過，不報錯；`fw_robot: 2`，之後新增 kind 不再升版。**在 0.3.0 前的修正裡做（`fix/before-0.3.0`，2026-12-23 時尚未 commit）**（§4）。 |
| **多開** | 多開是 world 的事：圖和契約永遠只描述一隻，N 不寫在圖檔裡。介面只看其中一份（可以選）。分兩層：少量完整的 box（評估、收示範），和行程內的 Container 池（訓練時把 C++ 控制器放進迴圈）（§8）。 |
| **GPU 批次** | 不自己寫 GPU 物理，包現成的後端，而且先只包一家（§8.4）。 |
| **Reward** | 程式在 Python，權重在 `config://` 的參數檔；圖上是訓練圖裡的一個 task 節點，看得到它讀什麼、每一項 reward 和權重、終止條件（§8.5）。 |

## 2. 第二版改了什麼

第一版的審查對照了框架規則與程式碼。下列各點核對屬實，第二版照著改：

| 第一版 | 問題 | 第二版 |
|---|---|---|
| 安全值「由 device 定義」 | device 不能有 `SAFE_STOP`（編譯期錯誤）；停止的邏輯在致動者，real 與 sim 才跑同一份 | 安全值在致動者的 `SAFE_STOP` |
| `fw/Priority` 的 `active` 直接接手把的 `feedback` | 寫 device 的必須是有 `SAFE_STOP` 的致動者（`check_devices`） | `PadFeedback` 致動者寫 `feedback` |
| 自己讀 evdev | 各家手把的對應表不同，USB 與藍牙也不同 | 用 SDL2（gamecontrollerdb） |
| 虛擬手把「不發布 imu」 | sim 綁定要求被抽換的 device 每個輸出都要綁 | 陀螺儀、觸控板拆成另外的選用 block |
| 每台的校正值與手把型號放在 `robot://hardware` | sim 啟動時 robot.yaml 與 world 的 hardware 逐項比對；校正值本來就有 `calib://` | 校正值在 `calib://`；手把型號自動認出 |
| 放開 deadman 後 `fw/Priority` 逾時，交給自主策略 | 操作者放開 deadman 是想停車，機器人卻自己動起來 | 明確的 manual / auto 模式 |
| 「換 provider 仍是同一個節點」，又說等待型的是 CALLS 提供者 | CALLS 必在兩個 block 之間且不能進 group；計算型與等待型不能放在同一份 fallback 清單 | 模型 block 分兩種，各自 fallback |
| 部署圖原封不動當子圖；圖裡寫 `world`、`instances`、reward 權重 | 子圖不能有 `boxes`、`robots`、`sim`、`mode`、`taps`，且在一個 box 裡；參數值只來自 YAML 檔；N 寫進圖也和「圖只描述一隻」矛盾 | 共用的是控制子圖；N 是啟動參數；權重在 `config://` |
| 訓練圖引用部署圖，裡面的 policy 和 trainer 衝突 | 不能 fan-in，也不做圖檔繼承 | 控制子圖裡沒有 policy |
| `joint_pd` 送 q、dq、kp、kd、tau_ff | Humble 沒有帶 kp、kd 的標準訊息，模擬器端不能被迫編譯 `fw_msgs` | `JointState`（q、dq、tau_ff）+ robot.yaml 裡固定的 kp、kd |
| 新增 kind「不用升 `fw_robot`」 | 對 0.2 的讀者是不相容的變更 | 寫第一版時沒有對照最新的程式：0.3.0 前的修正裡改成略過並升到 `fw_robot: 2`（§4） |
| 模型快取唯讀掛載，卻在容器裡按 Pull | 容器裡寫不進唯讀的快取 | 由主機端（fw-host）代為下載 |
| `fw-learn` 在 L3，L1 卻要產生 dataset 並部署 BC policy；中間插了 HTTP、Jev | 第一個閉環缺工具 | `fw-learn` 的最小部分提前到 L1，HTTP、Jev 往後 |
| N 份完整的 `fw_container` 用於訓練 | 每份有好幾個行程和 DDS participant；domain ID 超過 101 會撞 port；`/clock`、`/fw_sim/step` 是全域的 | 分兩層：少量完整的 box；行程內的 Container 池（核心 Container 不依賴 ROS） |
| 同時包四家 GPU 後端；GPU 與 CPU box 的合併模式 | 四家的介面差異大；合併模式幾乎沒有合理的工作點 | 先包一家；合併模式降為探索項 |
| URDF 自動轉 MJCF、USD | 閉鏈、碰撞、材質、drive 的轉換是無底洞 | 每種後端的模型檔由機器人作者放在 robot repo |
| 跨行程傳 DLPack；`fw::Tensor` 可指向 GPU | DLPack 是行程內的指標結構 | 共享記憶體另訂協定；device 欄位先只接受 CPU |
| robot.yaml 整檔的 hash；`fw-model.yaml` 與 ONNX metadata 並存 | 加註解或加一個無關的感測器就讓所有模型失效；兩份會不同步 | 只比對契約用到的部分；ONNX 的 metadata 是唯一真值 |
| 相機時間戳對齊放到 L6 | L1 就要從 mcap 產生 dataset | 對齊與 episode 標記移到 L0、L1 |

## 3. 手把（L0）

### 3.1 device

- 照週期讀（非阻塞地把 SDL 的事件讀完），符合 device「讀必須很快返回」；輸出頻率固定。
- 寫入（LED、震動）非阻塞：寫不進去就丟掉，計入 `write_errors`，不卡住送出端的執行緒。
- 斷線時重新連線也不阻塞：在讀取裡以限定的頻率嘗試。
- 重播與 `mode: job` 時，框架照現有規則不開啟 device；這兩種情境不需要手把。
- 實機上要讀 `/dev/input`（與 DualSense 的進階功能需要的 `/dev/hidraw*`）。開發容器裡的模擬由 fw_sim 在主機上讀手把，容器不需要 `/dev/input`。人在迴圈裡的情境要用 `realtime`。

### 3.2 輸出與相關的 block

| block | 埠 | 型別 | 內容 |
|---|---|---|---|
| `Gamepad`（device） | `joy` | `sensor_msgs/msg/Joy` | 固定 6 軸、21 鍵，SDL 的順序（下列）。靜止時每個通道是 0，這支手把沒有的通道也讀 0，不送 NaN。搖桿照 ROS 慣例，左、上為正（SDL 的 Y 軸向下為正，要反向）；扳機 0（放開）到 1（按到底）。 |
| | `info` | `diagnostic_msgs/msg/DiagnosticStatus` | 是否連線、型號、有哪些通道、電量 |
| | `feedback`（寫通道） | `sensor_msgs/msg/JoyFeedbackArray` | LED、震動 |
| `GamepadImu`（device，選用） | `imu` | `sensor_msgs/msg/Imu` | 有陀螺儀的手把才有資料；要用才放進圖 |
| `GamepadTouch`（device，選用） | `touch` | 待定 | 觸控板的手指；要用才放進圖 |
| `PadFeedback`（致動者） | 寫 `Gamepad.feedback` | | 由模式決定 LED 的顏色、切換時震動；`SAFE_STOP` 關掉震動、LED 改成停止的顏色 |

SDL 的順序（和 ROS 2 的 `game_controller_node` 相同）：

- 按鍵：0 A(✕)、1 B(○)、2 X(□)、3 Y(△)、4 BACK、5 GUIDE、6 START、7 LEFTSTICK、8 RIGHTSTICK、9 LEFTSHOULDER、10 RIGHTSHOULDER、11–14 DPAD 上下左右、15 MISC1、16–19 PADDLE1–4、20 TOUCHPAD。
- 軸：0 LEFTX、1 LEFTY、2 RIGHTX、3 RIGHTY、4 TRIGGERLEFT、5 TRIGGERRIGHT。

斷線時：degraded，由 `info` 回報；所有通道照週期送靜止的值，不送 EOS。deadman 鍵因此是 0，teleop 的處理和放開 deadman 相同。

**力回饋裝置**（主從手臂、力回饋搖桿）：同樣的形式（device 讀位置、寫力；寫它的致動者在 `SAFE_STOP` 把力歸零）。這一輪只確認介面放得下，不實作。

### 3.3 機器人與模擬

- robot.yaml 新增感測器 `kind: gamepad`（只表示有一個手把接收器），與致動器 `kind: gamepad_feedback`。fw_sim 對每個 `gamepad` 都建出 `joy`、`info`、`feedback`；虛擬手把有陀螺儀或觸控板時才建 `imu`、`touch`。
- 用到它們的 robot.yaml 寫 `fw_robot: 2`；較舊的 fw 0.3.0 會警告並略過，0.2 會說版本不同（§4）。kind 的表格與 `sim-protocol.md` 一起改。
- 手把型號、各鍵的對應來自 SDL；需要覆寫時放 `config://`，不放 robot.yaml。
- sim 綁定照現有規則：sim target 下 device 換成 bridge。
- fw_sim：側欄的 instance 底下有 `pad · gamepad`，點了打開虛擬手把面板（同旁觀相機的 webview）。來源可選「這個面板」或「這台主機上的手把」。按鍵預設「點一下鎖住」（滑鼠一次只能按一個），也可以用鍵盤操作。

### 3.4 遙控與模式

- `Teleop`（基本套件）：deadman 鍵、軸的對應與比例在參數裡（`config://`，hot reload）。
- 模式 manual / auto，由手把的按鍵切換，模式本身是一個輸出（接 `PadFeedback` 的 LED）：
  - manual：按住 deadman 時送遙控的命令；放開時送零（明確的停止），不交給其他來源。
  - auto：必須明確按鍵切入。auto 中按下 deadman 立即切回 manual；放開 deadman 不會回到 auto。
  - 選擇來源依模式，不靠「誰比較新」：自主端的命令經過 `fw/Gate`（`when` 接「現在是 auto」，`init: false`），再和 `Teleop` 的命令用 `fw/Merge` 合併；`Teleop` 只在 manual 送。**不用 `fw/Select`**（2027-01-03 改，原因見 §12）。
- 任何來源停了（不再有新的命令），致動器的 WATCHDOG 讓它 `SAFE_STOP`。
- 錄示範：手把的鍵標記 episode 的開始、結束、作廢。這些標記怎麼寫進現有的錄音 session，L0 設計。diffbot 改成可以遙控。

## 4. robot.yaml 的版本（0.3.0 前的修正裡做）

計畫要的規則，正在 0.3.0 前的修正裡做（2026-12-23 核對 `fix/before-0.3.0` 的工作目錄，fw 與 fw_sim 都還沒 commit）：

- 讀者遇到不認得的感測器或致動器 kind 時發一則警告並略過它（`fw/src/robot_file.cpp`）；圖綁到被略過的項目時照常報錯。
- `fw_robot: 2` 的格式與 1 相同，表示檔案裡可能有舊版不認得的 kind；只用舊有 kind 的檔案可以留在 1。fw 讀 1 和 2（`sim_protocol.hpp`），fw_sim 也是（`FW_ROBOT_SUPPORTED = [1, 2]`）；規則寫在 `sim-protocol.md`。
- 所以新增 `gamepad`、`gamepad_feedback`、`joint_pd` 都不必升版；用到它們的 robot.yaml 寫 `fw_robot: 2`。

## 5. 模型與契約（L1、L2、L3）

### 5.1 `fw::Tensor`

- 一個 port 帶一組有名字的 tensor，和 KServe v2 / Open Inference Protocol 對齊。
- 有 `.msg` 形式 `fw_msgs/msg/Tensor`，沒有 view（「`.msg` 形式和 view 二選一」，04-05）。
- 行程內的記憶體排列照 DLPack。device 欄位現在就定下來（排列屬於 ABI），但先只接受 CPU，其他值一律拒收。
- 跨行程（Python worker）用共享記憶體，另訂配置、offset 與釋放的協定（Python 端保留 tensor 時 C++ 不能覆寫）；Python 在自己的行程裡再包成 DLPack。L2 設計。

### 5.2 轉換 block

- 三種難度：C++ 的 helper、`fw scaffold --kind tensor_in`、內建的 `fw/ToTensor` / `fw/FromTensor`。
- 內建的轉換要一個新機制：**依圖檔的設定產生 descriptor**（埠的名字與數目、每個埠的型別、trigger / latest）。現有的內建泛型只有一個型別變數 `T`、埠數固定，做不到。
- 用 `rosidl_typesupport_introspection_cpp` 依欄位路徑取值，所以只適用有 `.msg` 形式的型別；自訂的 C++ struct 用 helper 或 scaffold。
- `fw/ToTensor` 的運算：比例與偏移、四元數 → 機體座標的重力方向（projected gravity）、取前 N 幀的歷史、上一個動作（`last_action`）。
- `last_action` 是回饋線（policy 的輸出接回 obs）。已查：它不違反 group 的拓撲排序與 R1。要處理兩件事：
  1. 圖檔的 `init:` 目前只給 `fw/Gate` / `fw/Switch` 的 `when`，所以用 `fw::Optional`（第一次補零），或擴充圖檔的初值；
  2. R5 會把這個環上的 `obs -> policy` 誤報成警告，要修正判斷。
- `fw/FromTensor`：取第幾格、乘多少、放進哪個欄位；一個 policy 的輸出可以拆給兩種致動器（例如輪足的腿和輪子）。

### 5.3 模型的契約

sim2real 最常出事的不是幾何，是這份契約對不上。所以它只寫一次，訓練端和部署端都讀它，`fw check` 比對轉換 block 的設定和契約。

- **唯一真值**：ONNX 的 `metadata_props`。沒有 metadata 的格式（TorchScript、`safetensors`）才用旁邊的 `fw-model.yaml`。
- 內容：
  - 機器人的種類，以及**契約用到的那部分**的 hash（關節名、用到的感測器與致動器、用到的硬體數值），不是整個 robot.yaml；
  - policy 的頻率；
  - 模型自己的關節順序、預設姿勢；
  - 動作的意義（例如 `q_target = default_q + 0.25 * a`），與它假設的 kp、kd；
  - obs 的組成、順序、比例；
  - 有記憶的模型：記憶（hidden state、KV cache）的名字與形狀，以 ONNX 的輸入輸出明寫（`h_in → h_out`），由模型 block 保存。
- 記憶的歸零：activate 時歸零（lockstep 的重置會經過 deactivate → activate，所以照樣成立）。模式切換與輸入逾時時也要歸零，但框架目前沒有「模式切換」的事件，`input_timeout` 也不通知 block 的 handler，要設計（§10）。
- 匯入：pull 下來的模型沒有契約時，從常見格式匯入（Isaac Lab 的 `env.yaml`、mjlab、rsl_rl、LeRobot）；匯入不了，就在編輯器裡填。
- 編輯器：把模型拖進圖，依契約長出 obs / policy / act 三個節點；關節依名字對到 robot.yaml，對不上的在 Problems 裡附一鍵修正（關節對應表）。

### 5.4 兩種模型 block

| | 計算型 `fw/Model` | 等待型（呼叫者 + 提供者） |
|---|---|---|
| 提供者 | 行程內 ONNX（ONNX Runtime） | Python worker（L2）；HTTP：Open Inference Protocol、OpenAI 相容的 structured output、Jev（L3）；gRPC / KServe（L6） |
| 在哪裡等 | 不等，在 worker 上計算 | IO 層（CALLS 的 `TIMEOUT`、`MAX_INFLIGHT`） |
| 可否進控制迴圈 group | 可以 | 不可以 |
| fallback | 設定期：候選依序（例如 cuda、cpu、量化版），第一個能用的就用；用到的不是第一個時標 degraded；全都不能用時 box 不啟動並說明原因 | 設定期：提供者的端點清單。執行期的逾時、忙碌由圖處理（呼叫者回什麼、下游怎麼接） |
| 同一份清單的契約 | 必須一致，`fw check` 檢查 | 同左 |

- ONNX Runtime 設 `intra_op_num_threads=1`，計入框的執行緒預算。
- 呼叫者送出呼叫就返回，回應才送出結果；回應的時間戳記是請求的那份輸入的。「等回應時只留最新的輸入、回應後再送」是呼叫者自己的工作（`MAX_INFLIGHT` 滿了時 `CALLS` 會直接回 `busy`），提供一個內建的呼叫者 helper；要注意 deactivate 排空時收到 `abandoned` 不能重試。
- lockstep：進行中的 CALLS 會讓 world 等它，而 `TIMEOUT` 用的是實際時間，結果不確定。所以遠端模型在 lockstep 下要用錄下的回應或 mock；沒有的話只能跑 realtime。
- 重播：mcap driver 只能取代資料來源，不能取代 `SERVES` 的提供者。「錄下的提供者」（重播時照錄下的回應回答）要設計（L3）。
- Jev（TypeSafe AI）：`state` + `questions`（`noul`、`choice`、`score`），沒有 seed，所以答案照常錄下、重播時用錄下的。呼叫者輸出 `fw/float64`，接內建的 `fw/Compare` 與 `fw/Gate` 就是一個決策。逾時預設送 0（當成不安全），可改成沿用上一個答案。

### 5.5 取得、固定版本與 fallback 的介面

- 來源：`hf://`、`https://`（要附 sha256）、`wandb://`、`s3://`、本機檔。格式：`.onnx` 直接跑；TorchScript 先轉 ONNX（要 Python）；`safetensors` + 設定（LeRobot、transformers）走 Python worker 加對應的 loader；只有網址、沒有權重，不行。
- 每個模型參照都要固定到版本，否則 `fw pack` 拒絕；固定的版本寫進專案的 lock 檔（進 git）。
- 快取在主機的 assets root 下，唯讀掛進容器（照固定根目錄的「fw 只讀不管」）。下載由主機端代做：命令列與編輯器的 Pull 按鈕都轉給 fw-host。設定階段（configure）不下載。
- API key 放主機的環境變數，以 devcontainer 的 `${localEnv:…}` 轉進容器；圖裡只有名字，不進 git。
- 部署到實機時權重怎麼過去（打包進 `.deb`，或在機器人上依 lock 檔下載）：待決（§10）。
- fallback 清單是模型的 instance key，在 details 面板裡排順序、刪、加、Pull。
- 上傳：`push` 到 HF、W&B、S3，附上自動產生的 model card（含契約）。

### 5.6 致動器：`joint_pd` 與安全停止

- `joint_pd`：命令是 `sensor_msgs/msg/JointState`，`position`、`velocity`、`effort` 當 q、dq、tau_ff；kp、kd 是 robot.yaml 裡這個致動器的固定參數（大部分 policy 的增益是固定的；每一步都會變的增益之後再議）。模擬器只用 Humble 的標準訊息，不必編譯 `fw_msgs`。
- 模擬器在物理步長裡照同樣的 kp、kd 算力矩，不能交給自己的位置控制器。實作依後端而定：MuJoCo 在物理步長裡算；Isaac 用 articulation drive 的 stiffness / damping，不逐步送力矩（顯式高增益在 PhysX 上容易發散）。這是四足與人形 sim2real 的第一大坑。
- 實機上 PD 在馬達的控制器裡跑，fw 送目標與增益；policy 的 50 Hz 與 PD 的 1 kHz 因此不在同一個 group。
- 安全停止在致動者的 `SAFE_STOP`：四足進 damping（kp = 0、kd > 0），無人機請飛控的 failsafe。
- 起立、趴下等「斜坡到某個姿勢」的動作：一個內建 block，或行為樹的動作節點。

## 6. Python：`fw-learn`

`fw-learn` 是 pip 套件，和 fw 分開發版（預設，§10）。

- **L1 的最小部分**：
  - 讀 robot.yaml（和部署讀同一份）；
  - 把 mcap 錄音讀成 dataset：多個 box 的錄音、不同頻率的感測器依時間戳對齊，照 episode 標記切段；
  - 匯出時把契約寫進 ONNX（`fw_learn.export(policy, robot=…, obs=…, action=…, rate=…)`）。
- **L2**：
  - 契約的匯入器（Isaac Lab、mjlab、rsl_rl、LeRobot）；
  - robot.yaml 補上致動器動態與誤差範圍：armature、摩擦、減速比、力矩-轉速曲線、感測器雜訊與延遲、tolerances（質量、摩擦、馬達強度、延遲的範圍）。規格書上的數字只寫這一次；
  - 匯出 LeRobot 格式（parquet + mp4）；
  - 離線的 reward：在 job 模式下對錄音跑 reward，產生帶 reward 欄位的 dataset。
- 不做 URDF → MJCF、USD 的自動轉換：每種後端的模型檔由機器人作者放在 robot repo（robot.yaml 的 `model:` 已接受 `.urdf`、`.usd`，加上 MJCF），`fw-learn` 只輸出致動器參數與隨機化設定。

## 7. 訓練圖與 task 節點

- **控制子圖**：把部署圖裡「obs → 轉換 → act → 致動者」那部分做成子圖（一個 box 內，不含 policy）。部署圖與訓練圖都引用它，所以兩邊是同一份。
- **部署圖**：控制子圖 + `fw/Model`（policy）+ 感測器、device、遙控。
- **訓練圖**：控制子圖 + 在 policy 的位置接 trainer 的 bridge + task 節點。
- **task 節點**：程式在 Python（例如 `train/walk_task.py:Walk`），輸入是圖上的線（obs、world 的真值），各項 reward 的權重與終止條件在 `config://task.yaml`，details 面板編輯的是那個參數檔。特權觀測（給 critic）也是它的輸入。
- 真值：現在的 `truth:` 只有 odometry；接觸力等真值要在協定裡新增。
- 執行時的顯示：先只顯示宣告與 `fw check` 的結果，並連到 trainer 的紀錄（TensorBoard、W&B）；在編輯器裡即時顯示各項 reward 要一條回報通道，之後再議。
- N（份數）不寫在圖檔裡，是啟動參數或 fw_sim 那一側的設定。

## 8. 多開的環境（L4、L5）

### 8.1 原則

多開是 world 的事。被選中的那一份在編輯器、錄影、顯示裡和現在一樣；其他的在跑但看不到。**在學習的 policy 永遠在 trainer**；多開的是「環境」，加上迴圈裡的控制子圖與傳統控制器。

### 8.2 第一層：少量完整的 box

N 份完整的 `fw_container`，連同 DDS 與 fw_sim，份數少（例如 4–16）。用途：用真的部署圖做 sim2sim 評估、用 MPC 或腳本專家收示範資料。要做的：

1. 每份的 namespace。domain ID 在 Linux 上只有 0–101 安全；用前綴的話，跨框的 topic、flow、tap、shm ring、`fw_agent`，以及全域的 `/clock`、`/fw_sim/step`、`/fw_sim/control` 都要改協定。
2. 只重置其中一份的 epoch（現在是整個 world 一個 epoch）。
3. 匯總的監控：幾份在跑、degraded、crash；一份 crash 不停掉整輪，自動重啟。
4. 錄音可選「只錄被選中的」或「全錄」（收資料要全錄）。

### 8.3 第二層：行程內的 Container 池

核心的 Container 不依賴 ROS（附錄 A–D）。以 pybind11 在一個 Python 行程裡開 N 個 Container，每份跑控制子圖與 C++ 控制器，不經過 DDS；物理在 trainer 的模擬器裡。用途：混合控制（RL 加上 C++ 的 MPC、WBC、安全濾波）的訓練。要做的：

1. Container 在沒有 ROS 的情況下由外部逐步推進（給輸入、跑一步、取輸出）的介面。
2. Python 的 VecEnv：一次送 N 份動作、收 N 份 obs，per-env 重置。
3. 量測每秒步數，作為 L5 的依據。

### 8.4 GPU 批次後端（L5）

- fw_sim 先只包一家現成的批次後端。fw_sim 已有 MuJoCo 後端，預設先包 mjlab（§10）。
- 轉換與 `joint_pd` 的張量版由同一份契約產生，**和 C++ 版做等價測試**（同一份輸入，輸出在容許誤差內）。
- per-env 的重置與隨機化（範圍來自 robot.yaml 的 tolerances）。
- GPU 批次與 CPU box 逐份對接的合併模式：只當探索項，N 大時開不起那麼多 CPU box，N 小時又不需要 GPU 批次。

## 9. 分期

| 期 | 內容 | repo |
|---|---|---|
| **L0 遙控** | `Gamepad`（SDL2）、選用的 `GamepadImu` / `GamepadTouch`、`PadFeedback` 致動者、`kind: gamepad` 與 `gamepad_feedback`、fw_sim 的虛擬手把與主機手把、`Teleop` 與 manual / auto 模式（`fw/Gate` + `fw/Merge`）、episode 標記、diffbot 遙控；確認力回饋裝置的介面放得下 | fw、fw_sim、diffbot_fw |
| **L1 第一個閉環** | `joint_pd` 與致動者的安全停止；`fw::Tensor`；依設定產生 descriptor 的 `fw/ToTensor` / `fw/FromTensor`；ONNX metadata 的契約與 `fw check`；計算型 `fw/Model`（行程內 ONNX）與它的 fallback 介面；模型的取得、lock、由 fw-host 下載；`fw-learn` 的最小部分；diffbot 的 BC policy 部署 | fw、fw_sim、fw-learn（新）、diffbot_fw |
| **L2 Python** | 呼叫者 + 提供者的機制與內建的呼叫者 helper；Python worker（共享記憶體協定）；契約的匯入器；robot.yaml 的致動器動態與 tolerances；LeRobot 格式；離線 reward | fw、fw-learn |
| **L3 遠端模型** | HTTP 提供者（Open Inference Protocol、OpenAI 相容、Jev）、`fw/Compare`、`fw/Gate`、secrets、錄下的提供者（重播與 lockstep） | fw |
| **L4 多開** | §8.2 與 §8.3；控制子圖與訓練圖、task 節點、真值的新增 | fw、fw_sim、fw-learn |
| **L5 GPU 批次** | §8.4 | fw_sim、fw-learn |
| **L6 之後** | gRPC / KServe、VLA 與 JEPA、機械臂（主從手臂遙控、action chunk 執行器、夾爪）、無人機（`body_rate_thrust` 等致動器、PX4 SITL 等外掛後端） | — |

每期做完：規則寫回 `framework/`，使用者看得到的行為寫進 `fw/docs/`（中英兩份），一期一個 PR。

## 10. 待決事項（有預設值，開工到那一項時確認）

| # | 問題 | 預設 |
|---|---|---|
| 1 | 實機上手把的接收端在哪裡：機器人上，還是操作者的筆電（多機）？ | 機器人上；多機另議 |
| 2 | 軸的正負與扳機的值域。已對照原始碼（joy 3.3.0，2027-01-03）：`game_controller_node` 把六個軸全部反向，所以左、上為正，扳機按到底是 **−1**，不是 1（§12） | 左、上為正，扳機 0–1；和 `game_controller_node` 只差扳機的正負，寫進文件 |
| 3 | `GamepadTouch` 的輸出型別 | L0 設計 |
| 4 | 部署到實機時權重怎麼過去：打包進 `.deb`，或在機器人上依 lock 檔下載 | L1 開工時決定 |
| 5 | 「模式切換」的框架事件、`input_timeout` 通知 block（記憶的歸零要用） | L1 設計 |
| 6 | `fw-learn` 是否和 fw 分開發版 | 分開；C++ 的 block 留在 fw |
| 7 | 第一層多開的 namespace：domain ID 或前綴 | L4 實測後決定 |
| 8 | GPU 批次先包哪一家 | mjlab |
| 9 | 無人機何時列入 | L6 |

## 11. 調查時查到的事實

- ONNX Runtime 會把不支援的節點靜默放到 CPU 執行；`session.disable_cpu_ep_fallback=1` 讓建立 session 直接失敗。TensorRT 會逐層選精度，除非設 `OBEY_PRECISION_CONSTRAINTS`。Ollama 依 VRAM 把層分到 GPU 與 CPU，也是靜默的。PyTorch 的 `PYTORCH_ENABLE_MPS_FALLBACK=1` 是明示選用的例子。LiteLLM 有 `fallbacks`，OpenRouter 有 `models` 清單。
- Jev（TypeSafe AI 的 System One）：非生成式的結構化評估模型；託管、閉源；Cloudflare Workers AI 的 `/ai/run` 或 Vercel 的 `experimental_decide`；模型 id `typesafe/jev`（1.13）與 `typesafe/jev-1.14.0`；影像輸入為 beta；32k context；延遲 70–500 ms（廠商數字）。
- 平行環境的原理：一個模擬器、N 份狀態，同一批 GPU 運算一次推進全部；模型、運算核心、時鐘、policy 的權重共用，狀態、隨機化參數、亂數、有記憶模型的記憶各一份，逐列重置。CPU 多程序（Stable-Baselines3 的 `SubprocVecEnv`、EnvPool）是另一條路，慢一到兩個數量級，但什麼程式都能放進迴圈。
- Linux 上 DDS 的 domain ID 只有 0–101 安全，102 起探索用的 port 落在暫用 port 範圍（[2026-12-21-other-rmw](issues/2026-12-21-other-rmw.md)）。

## 12. L0 開工前的準備（2027-01-03）

**前置工作都已就緒**：

| L0 要用的 | 狀態 |
|---|---|
| 依模式選來源 | 內建的 `fw/Gate` 與 `fw/Merge` 已有，不需要新的 block |
| 新的 kind 不會弄壞舊的讀者 | `fw_robot: 2` 與「不認得的 kind 只警告並略過」已在 0.3.0 |
| 停止的安全值 | 致動者的 `SAFE_STOP` 與 WATCHDOG 已有 |
| 手把 block 自己判斷要不要降級 | `ctx.exceptions()`（[手把之前的框架工作](2026-12-30-plan-sync-groups-and-exception-count.md) §2） |

**原本的 `fw/Select` 不能用**（讀 `src/builtin_blocks.cpp` 查到）：它的兩個來源都是 `latest` 埠，`when` 每到一次就送一次目前的值。

- 自主端停了，它仍一直重送最後一筆命令，致動器一直收到「新」命令，WATCHDOG 不會觸發，車子照舊命令繼續走。§3.4 要的是「任何來源停了就 `SAFE_STOP`」。
- 兩個來源都送過值之前它什麼都不送，所以自主端還沒啟動時，遙控也動不了。

`fw/Gate` 與 `fw/Merge` 只在來源真的送來時才轉送，兩個問題都沒有。L0 的測試要包含這兩種情形：auto 中自主端停掉要 `SAFE_STOP`；自主端從未啟動時 manual 要能動。

**查到的事實**：

- **軸**：`game_controller_node` 對每個軸乘上 −1（為了左、上為正），扳機也一起反了，放開是 0、按到底是 −1。它的死區預設 0.05，過了死區從 0 開始算，輸出連續。
- **SDL2**：Ubuntu 22.04 是 2.0.20，有我們要的功能（LED、陀螺儀、觸控板都是 2.0.14 加入的）。執行時的套件約 13 MB；開發用的約 222 MB，只放進建置用的映像，不進基底映像。
- **沒有手把也能測**：在 `fw-dev:humble` 裡實測，SDL 2.0.20 的虛擬搖桿（`SDL_JoystickAttachVirtual`）會被認成標準手把，軸、按鍵、拔除都讀得到，不需要 `/dev/input`。注意虛擬搖桿的扳機原始值 0 會讀成按下一半，測試一開始要先設成 −32768。它沒有 LED 與震動，那兩項要用實體手把試。
- **主機上的手把（fw_sim）**：VS Code 的 webview 可以用瀏覽器的 Gamepad API（1.151.1 實測：沒有被權限擋掉；手邊沒有手把，所以還沒有實際讀到按鍵）。虛擬手把的面板可以自己讀主機的手把，不必另寫主機端的 SDL 程式。限制：面板要看得到，且要先按一下手把的鍵，瀏覽器才會回報它；LED 不能設定，震動要實測。

**開工時第一個要確認的**（其餘照 §10）：

| 問題 | 預設 |
|---|---|
| `Gamepad` 放在哪裡。現在沒有「基本套件」，內建 block 都編進 `libfw_core` | 隨 `fw-humble` 出貨，但自成一個函式庫，用到才載入，核心不連結 SDL2 |
| 扳機的正負 | 0–1（按到底是 1）：看圖與寫程式都直覺 |
| fw_sim 讀主機手把 | 用面板的 Gamepad API；不能用時再考慮主機端的程式 |

**建議的 PR 順序**（一個接一個，不疊）：

1. fw：`Gamepad`、`PadFeedback`、`Teleop`（manual / auto）、協定的 `gamepad` 與 `gamepad_feedback`，以及文件。測試用 SDL 的虛擬搖桿。
2. fw_sim：兩個 kind、虛擬手把的面板、主機的手把。
3. diffbot_fw：改成可以遙控；之後才是 episode 標記與錄示範。

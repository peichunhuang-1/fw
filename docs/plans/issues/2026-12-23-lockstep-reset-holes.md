# lockstep 的 reset 有四個洞，done 有一個：結果不是每次都相同

> 狀態：**fw 端已修正（2026-12-23）**；`fw_sim` 的世界要跟著改（見「還要做的」）。用 TLA+ 模型檢查協定時找到，不是測試失敗。

## 怎麼找到的

把 lockstep 的協定（[sim-protocol.md](../../../fw/docs/reference/sim-protocol.md)）寫成 TLA+ 模型（`fw/tests/model/lockstep.tla`）：一個世界、兩個框、隨時可以 reset，由 TLC 把所有可能的先後順序都試過。模型要求：世界不會搶在這個 epoch 的任何訊息之前前進；一個 epoch 的東西不會用在另一個；不論重來幾次，世界都走得到最後一步。照當時的協定與程式寫，TLC 幾秒就給出反例。

## 找到的洞

| # | 發生什麼 | 後果 |
|---|---|---|
| 1 | 框在世界的起始時間就停下（連按兩次 reset），之後新 epoch 的每筆感測器資料，時間戳都不早於框停下的時間，全部被當成舊的丟掉；而且丟掉的條件永遠不會解除 | 那個輸入整個 epoch 收不到資料 |
| 2 | 世界剛送出一步就 reset，框還沒看到那一步，它的感測器資料又晚到（新 epoch 的第 0 步之後）：資料被丟掉，但算成新 epoch「已到達」的一筆 | 之後每一步框都少等一筆，永遠用前一步的資料；兩次執行的讀值不同 |
| 3 | 跨框的訊息在 start 之後才到：沒有任何檢查，直接當成新 epoch 的 | 新 epoch 開頭用到舊的訊息 |
| 4 | 第一次 reset 剛開始就再 reset：框還沒看到第 0 步，ready 的 `cmds` 仍從前一個 epoch 起算 | 世界等一批早就收過的命令，等滿 `reset_timeout`（10 s）才開始 |
| 5 | done 的筆數是在確認「框已閒置」**之後**才讀的；兩者之間到達的訊息算進「已收到」，但它的工作還沒執行 | 世界提早前進，那個訊息引起的命令晚一步作用。機率很低（本機約每 5000 則訊息一次），負載重時較高 |

第 5 個不是 TLC 直接指出的：模型裡「閒置」與「讀筆數」是同一個動作，對照程式時發現程式不是。它和 [2026-12-19-sim-reset-readings-shifted](2026-12-19-sim-reset-readings-shifted.md) 是同一個競速的另一半；那次修正讓「先讀筆數、再確認閒置」變得正確，但 lockstep 的主要路徑順序相反。

## 重現

- `fw_sim_lockstep` 的 run `f`：`reset unseen`（世界送出一步的資料後，在框看到那一步之前 reset，關節讀值晚 0.3 s 到）與 `reset twice`。修正前：第一筆讀值是前一步的（10 ms，應為 12 ms）；第二次 reset 等滿 10 s，`reset: lost: /r1/wheels/cmd: 62 commands sent, 1 arrived`。
- `boxes` 的 `settled_counts_are_of_work_that_ran`：修正前的順序 5 次都失敗，修正後約五百萬則訊息 0 次。
- `sim` 的 `a_reset_at_the_worlds_start_does_not_silence_an_input`、新測試 `sim_mock_reset`（世界端）。

## 修正

協定的新增欄位（`proto` 仍為 1，`proto_minor` 2；兩端新舊版本可以混用，舊的一端照原本的行為）：

1. lockstep 的 reset 帶 `sent`：世界在結束的 epoch 裡，每個 topic 送出的筆數。框等這些都到了才說 ready，所以沒有舊資料會落到新 epoch（洞 2），也就不必再靠時間戳丟資料（洞 1）。
2. ready 帶 `links`（和 done 相同），之後又有跨框訊息到達就再說一次；世界等每條連線收到的不少於送出的，才開始新的 epoch（洞 3）。
3. 命令的筆數從框說 ready 時起算，不是從看到第一步起算（洞 4）。
4. `Container::settled_counts`：閒置前後各讀一次筆數，相同才算數（洞 5）。
5. realtime 與舊的世界仍靠時間戳丟掉遲到的資料，但最多丟 1 秒（洞 1）。

模型改成新的協定後，TLC 試過所有順序（reset 一次 8 萬個狀態、兩次 180 萬個）都沒有違反；五條規則拿掉任何一條都會被指出。改協定或任一端的程式之前，先改模型：`fw/docker/check_model.sh`。

## 還要做的

- `fw_sim` 的世界：reset 帶 `sent`、等 ready 的 `links`、`proto_minor` 改為 2（和 `fw/tools/fw_sim_mock.py` 的 `begin_reset`、`finish_reset_if_ready` 相同）。在那之前，用 `fw_sim` 時洞 2、3 仍在，洞 1 最多影響 1 秒，洞 4、5 已修正。

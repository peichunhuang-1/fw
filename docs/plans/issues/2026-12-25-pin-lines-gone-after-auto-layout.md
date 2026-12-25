# 群組分頁連按 Auto layout 後，接到接腳的連線消失

> 狀態：**已修正（2026-12-25）**。0.3.0-rc.8 的使用者實測發現；編輯器的錯，圖檔與執行都不受影響。

## 現象

在群組的分頁（例如 Real 下的 `wheel_loop`）快速連按 **Auto layout**，有時少了好幾條線，只剩 block 之間的兩條；切到 Sim 再切回來就恢復。

同一個原因的另一個現象：在整張圖上連按 Auto layout 之後，「fit view」按鈕按了沒有反應。

## 原因

外框（box、group）的大小由裡面的 block 算出，每次 block 有變動就重新做一個節點物件交給 React Flow。

- React Flow 量過一個節點之後，才知道它的接腳在哪裡。拿到同一個節點的新物件時，只有物件帶著 `measured`（節點的大小）才保留量到的結果，否則丟掉、等重新測量。我們的外框只給了 `width` 與 `height`，沒有 `measured`。
- 重新測量由節點元件的 effect 觸發，條件是「已測量」這個狀態在兩次 render 之間有變化。測量的結果直接寫進 React Flow 的表，不經過 render；如果下一個新物件在 render 之前就到，結果被丟掉，而元件前後兩次看到的都是「未測量」，effect 不再執行，之後也不會再量。
- 接腳的位置未知時，React Flow 不畫接到它的線。group 的外框是接腳所在的節點，所以消失的都是接到接腳的線。切到 Sim 時接腳的數目與位置會變（`wheel_loop` 多出 `motors.torque`），`PinSide` 因此要求重新測量，線才回來。
- 「fit view」等所有節點都有 `measured` 才動作，外框一直沒有。

block 沒有這個問題：排版時保留了 React Flow 量到的 `measured`。

## 重現與修正

- **重現：** 真的瀏覽器、真的 extension host，在 `wheel_loop` 分頁一輪連按數次 Auto layout，60 輪中 15 輪少線。整張圖連按之後按 fit view，30 輪都沒有反應。
- **修正：** `webview/graph/layout.ts` 的外框一併給 `measured`，大小是我們自己算的，和 `width`、`height` 相同。接腳移動時 `PinSide` 本來就會要求 React Flow 重新測量，因此保留的位置不會過期。
- **測試：** `unit_groups` 的 `the frames, made again with every change of a node, keep the ends React Flow measured on them` 以 React Flow 自己的 `adoptUserNodes` 檢查，未修時必定失敗。`editor.test.ts` 的 `Auto layout pressed quickly in a group's tab…` 在真的 VS Code 裡連按 15 輪。
- **驗證：** 修正後同樣的操作，60 輪沒有少線，fit view 30 輪都有反應；每條線的兩端在 Auto layout、拖動每個 block、切到 Sim 再切回之後都在埠上。

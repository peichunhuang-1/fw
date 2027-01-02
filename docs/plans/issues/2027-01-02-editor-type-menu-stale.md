# Block 編輯器的型別選單漏掉剛寫好的型別；測試 `a menu of types has those of the files…` 偶發失敗

> 狀態：**處理中（2027-01-02）**，修正在 PR #67，待合併。是編輯器的競態，不是測試的問題；既有的，與發現時的分支無關。

## 現象

本機跑全部 VS Code 測試時（2027-01-02，同時在別的容器編譯 fw），195 項中 `Symbol Editor WebviewPanel (2a.3)` 的 `a menu of types has those of the files as they are when it is opened` 失敗一次：新的型別檔寫好之後打開選單，等了 20 s 仍然沒有新型別。

使用者看到的是：剛建立的型別不在選單裡，要關掉再打開一次才有。

## 原因

打開型別選單會執行 `fw types` 重讀（`src/spec_editor.ts` 的 `refreshTypes`）。同一個專案已經有一個 `fw types` 在跑時，`SpecClient.types()` 直接共用那一個的結果（`typesInFlight`）。那一個可能在檔案寫入之前就讀完了檔案，而它結束後沒有人再問一次，所以選單一直是舊的。

機器忙的時候 `fw types` 跑得久，測試「打開、關閉、寫檔、再打開」的四步都落在第一次執行之內，就會發生。

## 修正

`refreshTypes` 問的是「檔案現在的樣子」：有執行中的先等它結束，再重新執行一次；等待期間來問的共用後面那一次。編輯器分頁開啟時的第一次讀取維持共用。單元測試讓第一次執行停在半路，寫入之後再問，沒有修正時每次都失敗。

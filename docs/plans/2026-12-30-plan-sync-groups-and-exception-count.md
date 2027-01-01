# 多組 sync 與例外次數查詢（0.4.0 以後）

> 狀態：2026-12-30 建立，**收集中（未開始）**。從 [小修計畫](2026-12-26-plan-small-fixes.md) 的 S1、S3 移來：兩者都要改 ABI（descriptor 或 `fw::Context` 的 vtable），不是小修，只能進 minor 版本（0.4.0 或之後）。和其他工作的先後由使用者排。

## 1. 多組 sync（原 S1）

**現況**：一個 block 至多一組 `sync` 埠（函式與 class 形式皆然）。`fw/include/fw/descriptor.hpp` 裡 `sync_exact`、`sync_slop`、`sync_timeout` 都是整個 block 一份，不是一組一份。無法在同一 block 內宣告兩組彼此獨立的配對，例如 `(a, b)` 與 `(c, d)`。

**目標**：class 形式支援多組 `ON_SYNC`，每組有自己的 `SYNC_TIMEOUT`、`SYNC_EXACT` / `SYNC_SLOP`。

**要決定的**：

- 宣告方式：`ON_SYNC(handler, a, b)` 直接列埠（組由 handler 決定），或另有 `SYNC_GROUP(name, a, b)`。函式形式是否維持只能一組。
- 一個埠能否屬於兩組（建議不行：一則訊息只配一次）。
- 各組的佇列（sync 預設 10）、配對與丟棄的統計、health 的來源要分組。
- 牽動：descriptor（ABI）、配對器（`src/`）、manifest 與 `fw_spec`（升版本）、Block 編輯器（sync 埠要能分組）、`fw check`、docs（`algorithm-class.md`、`algorithm-function.md`，中英兩份）。
- 是否有「拆成兩個 block」做不到的實際案例；動工前先寫下一個。

## 2. `fw::Context` 查詢例外次數（原 S3）

**現況**：`fw::Context`（`fw/include/fw/call.hpp`）只有 `call`、`report`、`threads`、`parallel_chunks`。框架已經在數例外（`src/container_core.hpp` 每個 handler 的 `exceptions` counter，`src/container_errors.cpp` 拿它把 block 轉成 degraded，一整個統計視窗沒有例外才清掉），但 block 的程式碼拿不到，只能自己在 `try/catch` 裡數。

**目標**：block 能查自己的例外次數（總數，或最近一個統計視窗內的次數），例如據此自己降級、重置狀態或回報 error。

**要決定的**：

- 介面：`ctx.exceptions()` 回總數，或回 `{ total, window }`；是整個 block 還是指定 handler。
- `Context` 是純虛擬類別，加虛擬函式會改 vtable：只能進 minor 版本，並更新 ABI 版本號。
- 與既有行為的關係：例外已讓 block 變 degraded，`on_error` 已能處置；docs 要說清楚三者（自動 degraded、`ctx.report`、自己查次數）各在什麼時候用。
- docs：`basics.md` 的錯誤處理範例（小修計畫 §2 `basics.md` 第 6 項）做完後補上用法。
- 測試：計數與統計視窗的清除、多執行緒（`THREADS`、`FW_REENTRANT`）下的正確性。

## 3. 寫入檔案的 plugin 安全寫入（原小修計畫 S33 的 (b)）

**現況**：寫入埠的 handler 直接對 `ctx.path()` 寫；寫到一半當掉，檔案就是壞的，也沒有備份。`fw::File` 資源有 `backup_on_open`、`after_crash`，`out://` 用 `write_file`（寫完並 fsync），plugin 都沒有。小修只做了 (a)：文件說明 plugin 自己要怎麼寫。

**目標**：`PluginContext` 提供安全寫入：先寫暫存檔，eos 或 cleanup 時 fsync 再 rename 到位；或讓 plugin 套用 `fw::File` 的備份選項。

**要決定的**：

- 介面：`ctx.write_file()` 一次寫完，或 `ctx.open_output()` 回一個串流、結束時才換上。
- 執行中被讀（別的程式看著檔案）時看到的是舊檔還是寫到一半的。
- `PluginContext` 加虛擬函式會改 vtable：只能進 minor 版本，並更新 ABI 版本號。


# 0.2.1 之後的中長期計畫

> 狀態：2026-12-20 定，依使用者排的先後（由急到不急）。第 1 組已完成；第 2 至 4 組各自開工時，另寫一份 `<日期>-plan-<主題>.md` 細部計畫，並在本檔與 [README](README.md) 的「計畫一覽」更新狀態。相關的組可以合併成一份計畫。

順序的理由：CI 慢多半是因為它一直找到真的 bug，所以先處理 bug 與測試，再加新功能。

## 0.3.1 與 0.4.0（2026-12-27 定）

- **0.3.1（patch）**：稽核修正，與 `ros_distro` 的協定說明（世界端回報實際載入的 ROS；線上傳的值不變）。ABI 不變。
- **editor 與 viewer 開 `noUncheckedIndexedAccess`**：自己一個 PR，使用者看不到差別，不發版；0.3.1 之後隨時可以合併。
- **0.4.0（minor）**：fw 的 JSON 改用 nlohmann/json，和第 3、4 組一起發，範例專案只跟一次 minor。
  - 只換讀 JSON 的地方，YAML 仍用 yaml-cpp。nlohmann 只有標頭：只在 `.cpp` 裡 include，不進公開標頭，`.deb` 不多一個 Depends。
  - 以 Ubuntu 22.04 的 `nlohmann-json3-dev` 3.10.5 為準，fw-dev 映像加上它；[2026-12-03 計畫](2026-12-03-plan-ux-and-packaging.md)第 1 條「`fw_doc_engine` 僅連結 tinyxml2 與標準庫」改為也可用 nlohmann（只有標頭）。
  - 以前被寬鬆收下的 JSON（註解、單引號、尾端逗號）之後會被拒絕：寫進 0.4.0 的發行說明。
- **合併的順序**：發行只在 `main` 上打 tag，所以 0.3.1 正式版打完之前，nlohmann 的 PR 與 0.4 的功能都不合併進 `main`。之後 `main` 就是 0.4 的開發線：nlohmann 的 PR 先合併，第 3、4 組各自從 `main` 開分支，不長在它的分支上。

## 1. 測試與 CI（已完成，2026-12-20）

1. ui-lab：把還沒跑過的任務跑完（B3 至 B6，在 v0.2.1-rc.2 上），需要時補任務；要不要把畫面放進教學的圖，由 mentor 判斷。結果在 `ui-lab/findings/05` 至 `08`，找到的編輯器問題已修正。
2. 分支清理：列出不用或過時的分支，使用者確認後刪除（遠端只留 `main`）。
3. CI 的整理：push 前常見的問題（ABI、偶發失敗）寫在 [CONTRIBUTING.md](../../CONTRIBUTING.md)「Problems that came back」；何時發行、升哪一位版本，以及範例專案如何對應 fw 的版本，寫在 [RELEASING.md](../../RELEASING.md)。PR 的 CI 會把 `.deb` 的 ABI 與同一個 minor 版本的第一個發行比對。

## 2. 機器人與世界的固定根目錄（已實作並合併，0.3.0 預發布中：[2026-12-20-plan-assets-root.md](2026-12-20-plan-assets-root.md)）

問題：開發容器看不到容器外的資料夾，robots root 只能打完整路徑才找得到。

- fw 與 fw_sim 用到的機器人與世界，都放在一個固定的根目錄下。路徑待提案。
- 可以從遠端拉下來，也可以從本機資料夾搬進來。本機資料夾沒有版控的話，強制 `git init`。
- 介面要提供版控、fetch 與刪除：使用者不會知道根目錄在哪裡。

## 2.5 預設 RMW 改為 Cyclone DDS（已實作並合併，2026-12-21；0.3.0 預發布中）

- 起因：Humble 的 Fast DDS 2.6 在多個行程同時拆除時崩潰（`fw_job` 偶發失敗；官方 demo node 的 `ros2 launch` 按 Ctrl-C 也會），上游已在 2.14、3.x 修正但拒絕 backport 到 2.6.x。細節與要做的事：[2026-12-21-job-box-crashes-after-eos](issues/2026-12-21-job-box-crashes-after-eos.md)「下一步」。
- 範圍：fw（`.deb`、映像、預設環境、`fw doctor`、文件）與 fw_sim（world 容器、擴充功能的預設）一起改；屬下一個 minor 版本。和第 3 組的先後由使用者排。

## 2.8 小修與文件整理（進行中：[2026-12-26-plan-small-fixes.md](2026-12-26-plan-small-fixes.md)）

- 起因：全功能實測 `fw` 並逐頁重整中文文件（`fw/docs/`）的過程中，收集到的框架／編輯器小修項目與文件補強清單。
- 排在第 3 組（手把與學習類 block）之前；細節與清單見 [2026-12-26-plan-small-fixes.md](2026-12-26-plan-small-fixes.md)。

## 2.9 手把之前的框架工作（已做完，最後一個 PR #68 等合併：[2026-12-30-plan-sync-groups-and-exception-count.md](2026-12-30-plan-sync-groups-and-exception-count.md)）

- 多組 sync、例外次數查詢、plugin 的安全寫入、圖檔還只能改文字的設定、介面操作對應的 `fw` 指令、隱藏框架自己的 ROS topic 與 service。
- 排在第 2.8 組之後、第 3、4 組之前（2027-01-02 定）。

## 3. 手把（gamepad）的 driver block（與第 4 組合併成一份計畫，2026-12-23 定方向、未開始：[2026-12-23-plan-learning-and-teleop.md](2026-12-23-plan-learning-and-teleop.md)）

> 調查後改成 device（有寫入的輸入 `feedback`），robot.yaml 新增 `kind: gamepad`；細節以新計畫為準。

- 放在基本套件裡，支援 PS5 與其他常見的手把。
- 由 config 選手把的種類與 `/dev` 路徑。輸出是一個向量：固定的常用通道（例如 4 軸 + 4 鍵），加上額外的通道。通道的劃分要先調查。
- diffbot 改成可以遙控；orb_slam3 裝在車上，當作同步實驗的平台。
- 模擬中可以像使用者的監視攝影機一樣，加上一個手把。

## 4. 學習類 block（LLM、決策模型、RL、JEPA）（與第 3 組合併：[2026-12-23-plan-learning-and-teleop.md](2026-12-23-plan-learning-and-teleop.md)）

- 以黑盒子套件提供，輸入輸出與 adaptor 要設計。
- 依使用者 2026-12-14 的調查：以 ModelRef URI 描述模型（例如 `lmstudio://<模型>`、`hf://<權重>`，可固定到特定版本，讓同一張圖每次行為一致）；由 Resolver 偵測本地 runtime、必要時拉取、失敗時 fallback；底層三種 Provider：HTTP、gRPC / KServe、行程內。

# docs/plans：fw 的計畫與紀錄

這個資料夾放**對本專案的計畫與紀錄**，給開發與維護框架的人看。框架**怎麼用**寫在 `fw/docs/`（入口 `fw/docs/README.md`），兩者不混放。入口與「現行或歷史」的分別見 [docs/README.md](../README.md)。

| 位置 | 內容 | 現行或歷史 |
|---|---|---|
| [framework/](framework/README.md) | 框架計畫：設計規則、里程碑紀錄、待決事項、介面改進計畫（附錄 F）。入口 `framework/README.md` 是交接摘要與章節目錄 | 現行：設計規則的單一出處 |
| [issues/](issues/) | 一次失敗或問題一個檔（`<日期>-<主題>.md`）：看到什麼、原因、修正、怎麼驗證。多數是 CI 或壓測的偶發失敗（[CONTRIBUTING.md](../../CONTRIBUTING.md)「When a check fails」），也有使用者回報的問題。每個檔在 [framework/07-08-risks-open-items.md](framework/07-08-risks-open-items.md) 有一列 | 歷史；未修的以那一列為準 |
| `<日期>-plan-<主題>.md` | 一項變更的設計與分期：決定、規則、階段、驗證與進度 | 實作期間是現行；實作後規則寫回框架計畫，本檔成為歷史 |
| `<日期>-gitnexus-plan-<主題>.md` | 單一變更的實作計畫（由 gitnexus-plan 產生）：步驟、證據與測試 | 歷史 |

## 計畫一覽

狀態取自各檔開頭的「狀態」（2026-12-20 整理）；細節以各檔為準。

| 計畫 | 狀態 |
|---|---|
| [2026-11-20 樹的 EOS 狀態機](2026-11-20-gitnexus-plan-tree-eos-state-machine.md) | 已實作（[issue](issues/2026-11-20-tree-eos-reader-hang.md) 已修正） |
| [2026-11-25 effector 與 group](2026-11-25-plan-effector-and-group.md) | 已實作；effector、sampler 隨後由 device 取代，group 的規則在框架計畫 §4.3 |
| [2026-11-26 device](2026-11-26-plan-device.md) | 已實作（三期） |
| [2026-11-26 與 Isaac Sim 嫁接](2026-11-26-plan-isaac-sim.md) | 部分實作（協定、mock、realtime、reset、lockstep）；Isaac 那一側在 fw_sim repo |
| [2026-11-27 模擬的易用性](2026-11-27-plan-sim-usability.md) | 草稿；部分項目已做，各列有標示 |
| [2026-11-28 Refactor](2026-11-28-plan-refactor.md) | 部分階段已完成，見檔頭 |
| [2026-11-30 Block 編輯器](2026-11-30-plan-block-editor.md) | 已完成（2026-12-03） |
| [2026-11-30 Block 編輯器的 spec](2026-11-30-plan-block-editor-spec.md) | 定案；`fw_spec` 1.0，變更照它升版本 |
| [2026-12-03 效能基準](2026-12-03-plan-benchmark-and-performance.md) | 部分實作；首次基線在 [benchmarks/](../benchmarks/) |
| [2026-12-03 使用者體驗與套件](2026-12-03-plan-ux-and-packaging.md) | 部分實作，見檔頭的實作進度 |
| [2026-12-05 以子專案重建範例](2026-12-05-plan-examples.md) | 已實作：diffbot_fw、orb_slam3_fw 是 submodule |
| [2026-12-07 子圖後續](2026-12-07-plan-subgraph-followup.md) | 第 1 至 4 階段已完成 |
| [2026-12-13 Bug hunt](2026-12-13-bug-hunt.md) | 21 個確認的 bug 都已修正 |
| [2026-12-15 發行、版本與 CI](2026-12-15-plan-release-ci.md) | 已完成；規則在 [RELEASING.md](../../RELEASING.md)、[CONTRIBUTING.md](../../CONTRIBUTING.md)，未做的在該檔 §7 |
| [2026-12-20 0.2.1 之後的中長期計畫](2026-12-20-plan-roadmap.md) | 第 1 組（測試與 CI）已完成；第 2 組（下表）與 2.5（預設 RMW 改為 Cyclone DDS）已實作並合併，0.3.0 預發布中；2.8（小修與文件整理）進行中；第 3 組（手把）與第 4 組（學習類 block）合併成 [2026-12-23 的計畫](2026-12-23-plan-learning-and-teleop.md)，未開始 |
| [2026-12-20 機器人與世界的固定根目錄](2026-12-20-plan-assets-root.md) | 已實作並合併，0.3.0 預發布中（2026-12-22）：`fw` 的 F0–F3、`fw_sim` 的 S0–S2；`~/.local/share/fw/assets/`、`fw` 只讀不管、`fw_sim` 全權管理 + `fw-host` 多版本啟動器 |
| [2026-12-23 遙控與學習類 block](2026-12-23-plan-learning-and-teleop.md) | 定方向（第二版），未開始；分 L0（手把）至 L6，待決事項在 §10 |
| [2026-12-26 小修與文件整理](2026-12-26-plan-small-fixes.md) | 進行中：§1 的小修已實作（2027-01-02），剩 S47；§2 的文件重整做了五頁（分支 `docs/concepts-restructure`，等 PR #68 合併後開 PR）；§3 的教學在維護者自己的 git；排在手把之前（roadmap 2.8），包含全功能測試與文件檢閱記錄的框架／編輯器小修與文件補強 |
| [2026-12-30 手把之前的框架工作](2026-12-30-plan-sync-groups-and-exception-count.md) | 已做完，排在遙控與學習類 block 之前：多組 sync、例外次數查詢、plugin 安全寫入（三項都改 ABI，PR #68 等合併）；已合併的：圖檔還只能改文字的設定（S37）、介面操作對應的 `fw` 指令、隱藏框架自己的 ROS topic 與 service |

## 整理的慣例

- 規則只有一個出處：框架計畫。實作計畫與 issue 指向它，不另立規則；設計與分期計畫的規則只在實作期間由它持有，實作後寫回框架計畫。
- 介面的缺口與建議寫進附錄 F；定案後寫回 §4.9，實作記入 §6。
- 使用者看得到的行為一改，`fw/docs/` 對應的頁要一起改，中文與英文（`fw/docs/en/`）兩份都要改；兩份的標題、表格與程式碼區塊逐頁對應。
- 新的計畫寫好後，在上面的「計畫一覽」加一列；狀態改變時更新它。

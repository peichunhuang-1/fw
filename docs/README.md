# docs：給開發與維護 fw 的人

這裡是 fw 本身的設計與紀錄。**怎麼使用 fw** 不在這裡，在 [`fw/docs/`](../fw/docs/README.md)（中英兩份，隨 fw 安裝）。

先看哪裡：

| 想知道 | 看這裡 |
|---|---|
| fw 是什麼、怎麼安裝 | 根目錄的 [README.md](../README.md) |
| 一個改動怎麼進 `main`、CI 跑什麼、CI 失敗怎麼辦 | [CONTRIBUTING.md](../CONTRIBUTING.md) |
| 怎麼發行 fw 與範例專案、版本怎麼升、範例怎麼對齊 fw | [RELEASING.md](../RELEASING.md) |
| 框架的設計規則（現行的單一出處） | [plans/framework/](plans/framework/README.md) |
| 已知問題、風險、待決事項 | [plans/framework/07-08-risks-open-items.md](plans/framework/07-08-risks-open-items.md) |
| 某次失敗或問題的經過 | [plans/issues/](plans/issues/) |
| 一項變更當時怎麼設計、做到哪裡 | [plans/](plans/README.md) |
| 效能的基準結果 | [benchmarks/](benchmarks/)（怎麼跑、怎麼讀：[基準測試](../fw/docs/reference/benchmarks.md)） |
| 用 agent 測試 UI | [ui-lab/](../ui-lab/README.md) |

**現行的規則與歷史的紀錄分開讀。** 根目錄的三份文件、`plans/framework/` 與 `fw/docs/` 是現行的：改了程式就要一起改。`plans/` 的計畫檔、`plans/issues/`、`benchmarks/` 是當時的紀錄：寫下之後不再追著程式改，結論已寫回現行文件的，以現行文件為準。

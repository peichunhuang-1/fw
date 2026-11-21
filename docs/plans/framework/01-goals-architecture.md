# §1–§3 目標、架構分層、底層選型

> fw 框架計畫 · [目錄](README.md)

## 1. 目標

建立一套以「資料流」為核心的機器人開發框架，讓開發者：

1. 只需寫**純函式形式的演算法**與**驅動程式**，不需接觸 ROS 2 API（編譯仍需 ROS 2 環境與固定工具鏈）
2. 透過**圖形化 block 編輯器**串接 drivers、algorithms、filesystem，完全不寫程式
3. 以 **installed package**（header + 函式庫，§5 發布形式）取得框架，不需閱讀框架原始碼
4. 在同行程內預設**零複製**，並由開發者自行決定是否複製
5. 對外通訊（ROS 2、Web、gRPC 等）集中在 **transport 層**翻譯，內部保持抽象

**非目標**：確定性執行與逐訊息一致的重播。實際運行本身即非確定性，重播用於重現輸入資料。

---

## 2. 架構分層

| 層 | 職責 | 使用者是否撰寫 |
|---|---|---|
| **filesystem** | 以 root 資料夾為基準管理 config、map 等檔案；參數以「檔案路徑 + YAML key」定址；可擴充 plugin | 框架提供 YAML 參數 plugin，使用者可自寫 plugin |
| **drivers** | 讀取感測器、mcap 檔或既有 ROS topic，以輸出埠送給演算法；只有輸出埠 | 是（放在 `$project_root/drivers/`） |
| **algorithms** | 純函式 in/out，可在 class 內暫存狀態；輸入來源為 driver、filesystem、其他 algorithm 的輸出，或共享資源（§4.4） | 是；框架內建 if/gate、基本運算等 |
| **components** | 決定 block 間連線、行程配置（行程框）與對外暴露內容 | 否，以圖形編輯器完成 |
| **transport** | 將內部型別翻譯為外部訊息（目前只提供 ROS 2；protobuf、JSON 等未實作，§8） | 視需求撰寫轉換規則 |

**ROS 2 的角色**：行程框**內部**由框架自行排程與傳遞資料（§4.3、§4.10）；ROS 2 負責行程框**之間**的通訊（同一台機器上的框之間可改走框架自己的共享記憶體連線，§4.3「同機快速連線」）、driver 生態、生命週期、時鐘、rosbag2/mcap 與工具鏈。

---

## 3. 底層選型紀錄

| 候選 | 結論 | 主要理由 |
|---|---|---|
| **ROS 2** | ✅ 採用 | ARM 平台成熟、驅動生態完整、rosbag2 支援 mcap（Humble 需 `rosbag2_storage_mcap` 並指定 storage，Jazzy 起為預設）、支援 Type Adaptation、Lifecycle Node、工具鏈完整 |
| Apollo Cyber RT（minhanghuang/CyberRT CMake 版） | ❌ | 社群維護者單人；ARM 平台（Jetson、RK3588）有崩潰與節點被丟棄問題；跨機器 RTPS 收不到資料；退出時 segfault；訊息綁 protobuf |
| dora-rs | ❌ | C++ 為 Tier 2 支援，整合需 Rust 工具鏈 |
| NVIDIA Holoscan | ❌ | 偏 NVIDIA 平台，圖以程式碼組成，改圖需重編譯 |
| copper-rs | ❌ | 僅支援 Rust，圖為編譯期靜態 |

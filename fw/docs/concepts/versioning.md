# 版本與 ABI

fw 有兩個版本號：**fw 版本**與 **ABI 標記**。前者說明這是哪一版 fw，後者說明用它建置的 block 函式庫能不能被另一版 fw 載入。本篇說明兩者的規則、檢查的位置，以及升級 fw 之後要做什麼。

## 兩個版本號

| | 寫在哪裡 | 看得到的地方 |
|---|---|---|
| fw 版本 | `fw/CMakeLists.txt` 的 `project(fw VERSION …)`，採語意化版本（`主.次.修補`） | `fw doctor`（`--json` 的 `fw_version`）、錄製檔的 `fw_run`、`.deb` 的相依 |
| ABI 標記 | `fw/include/fw/descriptor.hpp` 的 `FW_ABI_VERSION`，加上 CPU 架構與編譯器的主版本 | `fw manifest` 與 `fw packages --json` 的 `abi`（`version` / `arch` / `compiler`） |

ABI 標記是三者一起比較的：`FW_ABI_VERSION`、架構（`arm64`、`x86_64`）與編譯器（例如 `gcc11`）。同一版 fw 以不同主版本的編譯器建置，ABI 也不同。

## 載入時的檢查

檢查分兩層，都在載入 block 函式庫時發生：

- 函式庫連結到一個以 ABI 版本命名的符號（`fw_abi_v13`），只有同一 ABI 版本的 fw 提供它，所以 ABI 版本不同的函式庫在載入時就因找不到這個符號而失敗；
- 每個 block 的描述（descriptor）帶著建置它時的完整 ABI 標記，fw 註冊 block 時與自己的標記比較，**不相同就拒絕這個 block**，錯誤訊息列出兩邊的標記（`descriptor ABI … , framework ABI …`）。

因此不會出現「載入了但行為錯誤」的情況。

`fw packages` 不載入函式庫，只讀各套件的 `fw_manifest.json`，事先標出每個套件的狀態：

| 狀態 | 意思 |
|---|---|
| `ok` | 與目前的 fw 相容 |
| `mismatch` | 以另一個 ABI 建置，`abi_detail` 說明兩邊的標記；載入時會被拒絕，需要重新建置 |
| `v1-legacy` | 舊格式（manifest v1）的套件，標記相同或未記錄；沒有 v2 才有的資訊（子圖、樹、型別文件），相容與否以載入時的檢查為準 |
| `unknown` | manifest v2 以上卻沒有記錄 ABI；無法事先判斷，以載入時的檢查為準 |

編輯器的 fw Library 在 Installed Packages 中以同樣的狀態標示每個套件。

## 什麼變更會提升 ABI

`FW_ABI_VERSION` 在 block 函式庫與 fw 之間的二進位約定改變時提升，也就是用舊 fw 建置的 `.so` 交給新 fw 載入會出錯的變更：

- descriptor 的結構（欄位、順序、大小）改變，例如新增埠的型別資訊、原始碼位置、處理函式的種類；
- 註冊巨集展開的內容改變，使 block 交給 fw 的函式或資料不同；
- 標頭中 inline 的型別（訊息、資源、`Msg<T>` 等）的記憶體配置改變。

`descriptor.hpp` 的註解逐一記錄了每次提升的原因（目前為 12）。

只改 CLI、編輯器、文件、`fw check` 的規則，或 fw 內部（不在標頭中 inline）的實作時，ABI 不變。

## fw 版本與 ABI 的關係

- **修補版**（`0.2.0` → `0.2.1`）：不提升 ABI，也不改變 block 用到的東西。fw 發行時會檢查：修補版的 `FW_ABI_VERSION` 與該次版的第一版（`0.2.0`）不同，或 `abidiff` 判定其函式庫與之不相容，就不會發行。
- **次版**（`0.2` → `0.3`）：可能提升 ABI；發行說明會註明。任何不相容的變更都進新的次版。
- 某版的預發行版是 `X.Y.Z-rc.N`（套件版本為 `X.Y.Z~rc.N`，apt 將它排在 `X.Y.Z` 之前）。
- 1.0 之前，次版也可能改變 graph 檔或 API；`fw check` 會指出需要修改的地方。

無論 ABI 是否改變，fw 升級後一律重新建置專案最單純，見下方步驟。

## .deb 套件的相依

`fw pack` 產生的 `.deb` 一律寫明它能搭配的 fw：**從建置它的 fw 到下一個次版之前**。以 fw 0.2.1 建置的，寫入 `Depends: fw-humble (>= 0.2.1), fw-humble (<< 0.3~)`。因此：

| 安裝的 fw | 以 0.2.1 建置的套件 |
|---|---|
| 0.2.1、0.2.2……（之後的修補版） | 可以安裝：修補版不改變 ABI |
| 0.2.0（較舊） | 拒絕：它可能用到 0.2.1 才加入的東西 |
| 0.3.0，或其預發行版 0.3.0-rc.1 | 拒絕：次版可能改變 ABI |

- 在 fw 版本不合的機器上，`apt-get install` 會拒絕安裝這個套件，而不是裝上之後在載入時失敗。
- 把 fw 升級到新的次版（`apt-get install fw-humble`）時，apt 會要求一併移除或更新為舊次版建置的套件。

下限取已安裝的 `fw-humble` 套件的版本（預發行版亦同）；fw 不是以套件安裝（由原始碼建置）時，取 fw 版本。fw 升級到新的次版後，要以它重新執行 `fw pack`，產生新的 `.deb`；只升修補版時，舊的 `.deb` 仍可安裝。`fw pack --verify` 會確認產生的套件帶有這個相依。

其他相依來自兩處：

- 執行檔與函式庫連結到的系統函式庫（例如 `libopencv-core4.5d`），由 `dpkg-shlibdeps` 決定。
- `package.xml` 的 `<depend>`，由 `rosdep` 換成 apt 套件名稱（`eigen` 是 `libeigen3-dev`）。rosdep 沒有答案時，只有在這台機器上裝有同名的 ROS 套件（`/opt/ros/humble` 或 `AMENT_PREFIX_PATH` 中有 `share/<名稱>/package.xml`）才寫成 `ros-humble-<名稱>`。其他的情況下，`fw pack` 會在建置之前停下，列出這些相依。原因通常是 rosdep 還沒有初始化，執行 `sudo rosdep init`（每台機器一次）與 `rosdep update` 之後再打包即可。

只寫在 YAML 裡的使用，沒有任何函式庫連結到，建置也看不出來：`graphs/` 下的圖、子圖與樹檔放置另一個已安裝 package 的子圖（`pkg://<package>/...`）、使用它的 block 型別、它的樹檔或它的 URI 前綴。這些 package 必須是 `package.xml` 的相依（只在執行時需要時寫 `<exec_depend>`，同時建置於其上時寫 `<depend>`）。少了的話，`fw check` 會給出警告（`package_depend`），`fw pack` 會在建置前停下並列出用到它們的地方。只計入專案自己的檔案直接寫出的使用：另一個 package 的子圖內部用到的 package，是那個 package 的相依，apt 會隨它一起安裝，所以子圖不論巢狀幾層，每個 package 只需寫出自己直接用到的。`systems/` 下的圖不會安裝，不在檢查之列（[B6](../example/b6-system.md#b61-為何放在-systems)）。

安裝 `.deb` 的機器要能從 apt 的來源取得這些套件。在新的容器裡，先執行 `sudo apt-get update`，否則 apt 的套件清單是空的，所有尚未安裝的相依都會顯示為「not installable」。

## 升級 fw 之後

在專案資料夾中，以新的環境重新建置：

```bash
source /opt/ros/humble/setup.bash
source /opt/fw/setup.bash
rm -rf build install log
colcon build
source install/setup.bash
fw packages          # 每個套件都應是 ok
fw check graphs/<graph>.graph.yaml
fw skill --update    # 更新 .claude/skills/fw/SKILL.md，使它指向新版的文件
```

刪除 `build/`、`install/`、`log/` 是為了確保沒有任何 `.so` 仍以舊的標頭建置。`fw packages` 中仍為 `mismatch` 的套件是安裝在其他 prefix（例如 `/opt/ros/humble`）的套件，需要以新版 fw 重新建置並重新打包。

開發容器（`.devcontainer/`）的基底映像是 fw 該版本的發行映像 `ghcr.io/peichunhuang-1/fw-humble:<版本>`，寫在 `.devcontainer/Dockerfile` 的 `FROM`；升級時一併修改那裡的版本並重建容器。fw 的 repository 仍為私有期間，每台機器要先以可讀取套件（`read:packages`）的 token 執行一次 `docker login ghcr.io`。要試用本機建置的 fw（`fw/docker/build_base.sh` 產生的 `fw-humble:<版本>`）而不改檔案，在主機設定 `FW_IMAGE=fw-humble:<版本>` 再重建容器：`devcontainer.json` 會把它傳給 Dockerfile。

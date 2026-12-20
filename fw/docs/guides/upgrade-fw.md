[fw 教學](../README.md) › 操作指南

# 升級 fw

把專案換到新版的 fw：重建專案、確認套件與圖、更新開發容器。哪些升級需要重建、`.deb` 能裝在哪些版本上，規則見[版本與 ABI](../concepts/versioning.md)。

升級要做哪些，看版本：

| 升級 | 專案 | 專案的 `.deb` |
|---|---|---|
| 修補版（`0.2.0` → `0.2.1`） | 不改也能建置與執行；重建仍是最簡單的確認方式 | 仍可安裝 |
| 次版（`0.2` → `0.3`） | 重建（下面），再照 `fw check` 指出的修改 | 以新版 fw 重新打包 |

## 重建專案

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

## 開發容器

開發容器（`.devcontainer/`）的基底映像是 fw 該版本的發行映像 `ghcr.io/peichunhuang-1/fw-humble:<版本>`，寫在 `.devcontainer/Dockerfile` 的 `FROM`；升級時一併修改那裡的版本並重建容器。要試用本機建置的 fw（`fw/docker/build_base.sh` 產生的 `fw-humble:<版本>`）而不改檔案，在主機設定 `FW_IMAGE=fw-humble:<版本>` 再重建容器：`devcontainer.json` 會把它傳給 Dockerfile。

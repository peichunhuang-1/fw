# 附錄 E：ORB-SLAM3 移植筆記

> fw 框架計畫 · [目錄](README.md)

這個附錄屬於另一個專案：把 ORB-SLAM3 改寫為 fw 專案（原始碼在 fw 之外，由使用者自行進行）。它留在這裡是因為 §4.13 的範例以它為前提，而且移植時遇到的框架問題會回到本文件。E.0–E.7 是「把 Atlas 改成 COW 型別」的流程（原 `fw/docs/orbslam3_atlas_cow.md`）；E.8 是移植演算法本體的筆記（原 `fw/docs/orbslam3_tutorial.md` 第 14 章，文中的章節編號指那份舊教學，block 的骨架也在其中，可由 git 歷史取回，最後存在於 commit `880163e`）。

## E.0 流程：把 ORB-SLAM3 的 Atlas 改成 COW 型別

> 狀態：評估完成，風險對策已定案，尚未開始（2026-11-10）
> 前提：§4.13 的 Tracking 範例假設 Atlas 是 COW 型別、資源設為 `versioned`
> 原始碼：`~/Desktop/ORB_SLAM3`（以下行號皆指這份）。成本數字是依資料結構推算的量級，**沒有實測**

原 ORB-SLAM3 教學（`orbslam3_tutorial.md`，2026-11-14 併入 `fw/docs/tutorial.md`，後者於 2026-11-15 拆分時這部分沒有留下；兩者都可由 git 歷史取回，見 §0.2）第 8 章的 Atlas 是普通 struct 加 `writer_pref`。這份文件說明怎麼把它改成 `FW_COW_TYPE`，好讓資源可以設成 `versioned`（§4.4）。內容依序是：為什麼要改、現況、目標結構、四個階段的步驟與驗收條件、成本、風險。

---

## E.1 為什麼要改

| | `writer_pref`（教學現況） | `versioned`（改完） |
|---|---|---|
| tracking 讀地圖 | local BA 寫回、迴路修正期間要等鎖 | 永不等待，讀最近一次發布的版本 |
| behavior block 的 Tracking 樹（§4.13） | 整個 tick 持有讀鎖，寫入者要等這一幀做完 | 每個 tick 固定一個版本，不持有鎖 |
| tracking 寫地圖（初始化、開新地圖） | 要拿寫鎖，會擋住其他讀取者，所以教學改成交給 `lm` | 直接寫，只與其他寫入者排隊 |
| BA 的輸入 | 要手動複製 local window 與姿態圖（教學第 9 章的兩個 TODO） | `problem.atlas = *atlas`，O(1)，GBA 跑幾秒都拿著同一個一致的快照 |
| 原版的同步機制 | 每個物件 3～4 把 mutex，加上 `mMutexMapUpdate`、`RequestStop` | 全部不需要 |

這件事和教學第 14 章「把 TODO 換成真的演算法」本來就要做的事（拿掉執行緒與 mutex）高度重疊，只是多了「指標改成 id」這一層。

---

## E.2 現況：一張指標網，而且讀取時也在寫

### 2.1 指標互相引用

| 物件 | 指標欄位 | 位置 |
|---|---|---|
| `Atlas` | `mspMaps`、`mpCurrentMap`、`mvpCameras`、`mpKeyFrameDB`、`mpORBVocabulary` | `include/Atlas.h:144–160` |
| `Map` | `mspKeyFrames`、`mspMapPoints`、`mvpReferenceMapPoints`、`mpKFinitial`、`mpKFlowerID`、`mpFirstRegionKF`、`mvpKeyFrameOrigins` | `include/Map.h:140–175` |
| `KeyFrame` | `mvpMapPoints`、`mConnectedKeyFrameWeights`（`map<KeyFrame*,int>`，共視圖）、`mvpOrderedConnectedKeyFrames`、`mpParent` / `mspChildrens`（spanning tree）、`mspLoopEdges`、`mspMergeEdges`、`mPrevKF` / `mNextKF`、`mvpLoopCandKFs`、`mvpMergeCandKFs`、`mpMap`、`mpImuPreintegrated` | `include/KeyFrame.h:409–485` |
| `MapPoint` | `mObservations`（`map<KeyFrame*, tuple<int,int>>`）、`mpRefKF`、`mpReplaced`、`mpHostKF`、`mpMap` | `include/MapPoint.h:204–245` |
| `KeyFrameDatabase` | `mvInvertedFile`（詞 → `list<KeyFrame*>`） | `include/KeyFrameDatabase.h:91` |

**已經存在的 id 版本：** save/load 時，ORB-SLAM3 會把指標轉成 id 再轉回來（`PreSave` / `PostLoad`），對應的欄位是 `mvBackupMapPointsId`、`mBackupConnectedKeyFrameIdWeights`、`mvBackupChildrensId`、`mvBackupLoopEdgesId`、`mBackupObservationsId1/2`、`mBackupRefKFId`、`mvBackupInvertedFileId`。換句話說，id 版的結構定義已經有了，可以照抄。g2o 的頂點本來也是用 `mnId`。

### 2.2 物件上的暫存欄位

各個演算法把這些欄位當成「這一輪的標記或暫存」，所以**讀取的過程中也在寫地圖**。COW 下，每一次寫都會觸發 tile 複製。

**`KeyFrame`（`include/KeyFrame.h:324–369`）**

| 用途 | 欄位 | 寫入者 |
|---|---|---|
| tracking 的去重標記 | `mnTrackReferenceForFrame` | Tracking（`UpdateLocalKeyFrames`） |
| 融合的去重標記 | `mnFuseTargetForKF` | LocalMapping（`SearchInNeighbors`） |
| local BA 的範圍標記 | `mnBALocalForKF`、`mnBAFixedForKF`、`mnBALocalForMerge`、`mnNumberOfOpt` | Optimizer |
| 位置辨識的查詢暫存 | `mnLoopQuery` / `mnLoopWords` / `mLoopScore`、`mnRelocQuery` / `mnRelocWords` / `mRelocScore`、`mnMergeQuery` / `mnMergeWords` / `mMergeScore`、`mnPlaceRecognitionQuery` / `mnPlaceRecognitionWords` / `mPlaceRecognitionScore`、`mbCurrentPlaceRecognition` | KeyFrameDatabase |
| GBA 的結果暫存 | `mTcwGBA`、`mTcwBefGBA`、`mVwbGBA`、`mVwbBefGBA`、`mBiasGBA`、`mnBAGlobalForKF` | Optimizer、LoopClosing |
| 地圖合併的暫存 | `mTcwMerge`、`mTcwBefMerge`、`mTwcBefMerge`、`mVwbMerge`、`mVwbBefMerge`、`mBiasMerge`、`mnMergeCorrectedForKF`、`mnMergeForKF`、`mfScaleMerge` | LoopClosing |

**`MapPoint`（`include/MapPoint.h:171–197`）**

| 用途 | 欄位 | 寫入者 |
|---|---|---|
| tracking 的投影暫存（每幀） | `mTrackProjX/Y`、`mTrackDepth`、`mTrackDepthR`、`mTrackProjXR/YR`、`mbTrackInView`、`mbTrackInViewR`、`mnTrackScaleLevel(R)`、`mTrackViewCos(R)` | Tracking（`SearchLocalPoints`、`Frame::isInFrustum`） |
| tracking 的去重標記（每幀） | `mnTrackReferenceForFrame`、`mnLastFrameSeen` | Tracking |
| BA、融合、迴路的標記 | `mnBALocalForKF`、`mnFuseCandidateForKF`、`mnLoopPointForKF`、`mnCorrectedByKF`、`mnCorrectedReference`、`mnBAGlobalForKF`、`mnBALocalForMerge` | LocalMapping、LoopClosing、Optimizer |
| GBA、合併的結果暫存 | `mPosGBA`、`mPosMerge`、`mNormalVectorMerge` | Optimizer、LoopClosing |

### 2.3 Tracking 每一幀都寫地圖

- 計數：`IncreaseVisible` / `IncreaseFound`（`src/Tracking.cc:2093, 3013, 3357, 3379`）
- 暫存欄位：`src/Tracking.cc:2761–2767, 3444–3596`

這兩項不處理，COW 就沒有意義：tracking 每幀會複製幾千個點的 tile。

---

## E.3 目標結構

```text
Atlas (FW_COW_TYPE)
├─ maps:      TiledMap<MapId, MapInfo>          IMU initialized flags, BA1/BA2, origin KF, change index,
│                                               big-change index, merged_into (no member id sets: see the tile rules)
├─ map_kfs:   TiledMap<pair<MapId, KfId>, Empty>   which keyframes belong to which map, one entry per tile
├─ map_mps:   TiledMap<pair<MapId, MpId>, Empty>   same for map points
├─ keyframes: TiledMap<KfId, KeyFrameTile>      mutable part only, about 12 KB: pose, velocity, bias, map point ids,
│                                               connection weights, spanning tree, loop/merge edges, map_id
│             KeyFrameTile::preint = shared_ptr<const IMU::Preintegrated>   replaced (not changed) when the bias changes
│             KeyFrameTile::features = Msg<const KeyFrameFeatures>   keypoints, descriptors, BoW, grid: about 150 KB,
│                                                                    never changes after creation, shared, never copied
├─ points:    TiledMap<MpId, MapPointTile>      one point per tile: position, normal, descriptor, observations,
│                                               ref KF, bad / replaced, visible / found counters, map_id
├─ kfdb:      TiledMap<pair<WordId, Chunk>, Postings>   BoW inverted index, each postings chunk holds at most B
│                                                       keyframes (e.g. 64); appends touch only the last chunk
└─ current_map, next_kf_id, next_mp_id, version (trivially copyable)
```

```cpp
struct Atlas {
    fw::TiledMap<MapId, MapInfo> maps;
    fw::TiledMap<MapKf, Empty, MapKfHash> map_kfs;          // MapKf = pair<MapId, KfId>
    fw::TiledMap<MapMp, Empty, MapMpHash> map_mps;
    fw::TiledMap<KfId, KeyFrameTile> keyframes;
    fw::TiledMap<MpId, MapPointTile> points;
    fw::TiledMap<WordChunk, Postings, WordChunkHash> kfdb;  // WordChunk = pair<WordId, Chunk>
    MapId current_map = 0;
    std::uint64_t next_kf_id = 0, next_mp_id = 0, version = 0;
};
FW_COW_TYPE(slam::Atlas, maps, map_kfs, map_mps, keyframes, points, kfdb, current_map, next_kf_id, next_mp_id, version)
```

**最關鍵的一刀：KeyFrame 拆成「不會變的特徵」和「會變的狀態」。** 不拆的話，每次更新共視圖都要複製鄰居 KF 的整份特徵（約 20 × 150 KB）。原版 `KeyFrame.h:377–397` 那些 `const` 成員（`mvKeys`、`mvKeysUn`、`mvuRight`、`mvDepth`、`mDescriptors`、尺度表、相機內參）本來就不會變，加上建立後只算一次的 `mBowVec`、`mFeatVec`、`mGrid`，正好是切開的位置。

**tile 內容的規則（寫進型別的註解）：**
- **tile 的大小必須有上限，不能隨地圖變大而增長。** 第一次 `edit()` 一個 tile 時要整個複製它；tile 裡若有隨地圖增長的容器（例如「這張地圖所有 KF 的 id」、常見詞的整串 postings），每次寫入就是 O(n)，整段運行累計 O(n²)，比原版差一個量級。會增長的集合一律拆成「一筆一個 tile」（`map_kfs`）或固定大小的塊（`kfdb`）。KF 的共視邊、點的觀測數有自然上限，可以留在 tile 裡
- tile 必須是值語意：複製一份後，改副本不影響原本。可以有 `std::vector`、`std::map` 等容器，複製 tile 時會整份複製
- 指向不可變資料的 `Msg<const T>`（`shared_ptr<const T>`）可以放，例如 `features`
- **`cv::Mat` 是淺拷貝**：複製 tile 時，新舊版本共用同一塊像素或描述子資料。tile 裡的 Mat 只能整個替換（`desc = other.clone()`），不能改內容。原版 `MapPoint::ComputeDistinctiveDescriptors` 就是整個替換，但每個寫 Mat 的地方都要檢查
- 不可以有可變的裸指標或 `shared_ptr<T>`（非 const）。最容易踩到的是 `mpImuPreintegrated`：原版 `KeyFrame::SetNewBias` 會呼叫 `mpImuPreintegrated->SetNewBias(b)` 原地修改，`LocalMapping::InitializeIMU` 與 `Optimizer` 的慣性 BA 也是。照搬成 `shared_ptr<Preintegrated>` 的話，`edit()` 複製 tile 時只複製了指標，舊版本會跟著被改，而且不會有任何錯誤。正確的寫法是存成 `shared_ptr<const Preintegrated>`，換 bias 時複製一份、在副本上 `SetNewBias`、再整個換掉（教學[分塊地圖](../../../fw/docs/concepts/tiled-map.md#tile-裡的指標)）。2026-11-20 起由框架在編譯時檢查：`TiledMap` 的 tile 須為 tile 型別，struct 以 `FW_TILE_TYPE` 宣告（`cv::Mat` 等以 `FW_TILE_UNCHECKED` 放行），`FW_COW_TYPE` 的成員也不可含指標
- 相機（`GeometricCamera*`，多型）與詞彙表不放進 Atlas：詞彙表已是 latest 輸入 `vocab`（教學第 8 章），相機改成 latest 輸入 `cam`，或放在 `MapInfo` 裡用值存參數

**big O：** 照上面的結構，每個操作的複雜度與原版相同，差的只有常數：
- 用 id 查 tile 是 O(log₃₂ n)，原版解指標是 O(1)。32⁴ 約 100 萬，實際最多 4～5 層，等同常數；熱迴圈用下面的快取指標就回到 O(1)
- 寫入一個物件：原版改一個欄位 O(1)；這裡是同一次寫入中第一次 `edit()` 時複製索引節點與整個 tile，O(log n + tile 大小)，之後同一次寫入再改它是原地改
- 迴路修正改寫整張圖：兩者都是 O(n)，這裡多一次複製，短時間內同時存在兩份地圖
- `KeyFrameDatabase::erase` 原版本來就是線性掃描 postings，分塊後不變；要更快可以在 KF 的 tile 記下它在每個詞的哪一塊

**讀取的成本與做法：** 用 id 查 tile，要走 32 叉 trie 3～4 層，每次約 50～100 ns，比解指標慢。`TrackLocalMap` 每幀要查幾千到上萬次，約多出 1 ms（幀預算 30～50 ms）。在同一個版本內，`find()` 回傳的 `const Tile*` 一直有效（版本被持有期間 tile 不會被釋放），所以熱迴圈前先查一次、存成指標重複用，效果等同原版的指標。

---

## E.4 步驟

每一步都要能單獨驗證，下一步才開始。驗收指標一律是 EuRoC 上的 ATE（絕對軌跡誤差），比較對象是第 0 步記下的基準。

### 第 0 步：基準

1. 原版 ORB-SLAM3 跑 EuRoC 的 stereo-inertial（至少 MH_01、MH_03、MH_05、V1_02、V2_02，難易各半），每個序列跑 5 次
2. 記下每個序列 ATE 的中位數與範圍、keyframe 數、map point 數、迴路次數、每幀 tracking 時間的中位數與 p99
3. 存成 `bench/baseline.csv`，之後每一步都用同一個腳本產生同一種表

原版本身是非確定性的（多執行緒），所以比較的是「範圍有沒有重疊」，不是逐位相同。

4. **確定性 harness**（風險 3 的主要對策，見第 7 節）：讓原版依序執行，每次跑出逐位元相同的結果
   - 每幀呼叫 Tracking；產生新 KF 時同步跑一輪 LocalMapping（把 `LocalMapping::Run()` 迴圈的一輪抽成函式）；LoopClosing 同步跑，或先關掉
   - 固定亂數種子：原版只有 `TwoViewReconstruction.cc:81` 設過，PnP、Sim3 的 RANSAC 要補
   - 每幀輸出 state、inlier 數、位姿（原始 bit）、新增的 KF 與點的數量；每個 KF 輸出 local BA 的結果與剔除的點數
   - 跑兩次確認逐位元相同，存成 `bench/trace_baseline/`。約改 200～300 行原版程式

### 第 1 步：暫存欄位搬出地圖（仍用指標）

逐一處理第 2.2 節表格的每一列，改成演算法自己的區域狀態：

| 原本的寫法 | 改成 |
|---|---|
| 去重標記：`pKF->mnTrackReferenceForFrame = mCurrentFrame.mnId` | 保留原版的幀號技巧，但陣列由演算法持有：`std::vector<FrameId> seen` 以 id 為索引（第 3 步前用 `mnId`），不用清空、O(1)，複雜度與原版相同 |
| BA 範圍標記：`mnBALocalForKF`、`mnBAFixedForKF` | Optimizer 內的 local / fixed 集合（`Map` 已有 `msOptKFs`、`msFixedKFs` 可參考） |
| 查詢暫存：`mnLoopQuery`、`mLoopScore` 等 | `KeyFrameDatabase::Detect*` 內的 `unordered_map<KeyFrame*, Score>` |
| 投影暫存：`mTrackProjX` 等 | Tracking 內以 map point 為鍵的 `unordered_map`，或與 `mvpLocalMapPoints` 平行的 vector |
| GBA / 合併的結果暫存：`mTcwGBA`、`mPosGBA` 等 | GBA 的結果結構（教學第 9 章的 `GlobalBaResult`），由 `apply` 一次寫回 |

**欄位依「誰寫、誰讀」分三類，搬法不同：**

| 類別 | 例子 | 搬法 |
|---|---|---|
| A. 一個函式內用完 | `mnFuseTargetForKF`（LocalMapping）、`mnLoopQuery` / `mnRelocQuery`（KeyFrameDatabase） | 演算法自己的區域狀態 |
| B. 同一輪、跨函式（其實是藏起來的參數或回傳值） | `mbTrackInView`、`mTrackProjX`：`Frame::isInFrustum` 寫，`ORBmatcher::SearchByProjection` 讀；`mnCorrectedByKF`：`LoopClosing` 寫，`Optimizer` 讀 | 一個「這一輪的 context」結構，當參數傳下去 |
| C. 跨模組（算與套用分開） | `mnBAGlobalForKF`、`mTcwGBA`、`mPosGBA`：`Optimizer` 算，`LoopClosing` / `LocalMapping` 套用並沿 spanning tree 傳播 | GBA 的結果結構（第 7 節風險 1 的「傳播」規則） |

死欄位直接刪掉：`mnLoopPointForKF`（只在 `MapPoint.cc` 初始化）、`mnNumberOfOpt`（只在 `KeyFrame.cc`）。

**迭代順序不能變：** 搬出來的集合只用來判斷「是否在裡面」，迭代仍走原本的 vector。改用 `unordered_set` 迭代會改變浮點運算的順序，harness 就無法逐位元比對。

**計數（第 2.3 節）：** `mnVisible` / `mnFound` 只給 `LocalMapping::MapPointCulling` 算 found / visible 比例用。改成 tracking 在本地累加，隨 `new_kf` 一起送出，由 `lm` 寫回地圖。行為差異是計數晚幾幀才反映到地圖上（下一個 keyframe 之前）。

**驗收：**
- harness 的輸出與 `bench/trace_baseline/` **逐位元相同**（計數延後寫回那一組除外：它會改變 `MapPointCulling` 的時機，所以放在最後單獨做，只用 ATE 驗收）
- ATE 範圍和基準重疊
- `grep` 確認第 2.2 節的欄位已全部從 `KeyFrame.h` / `MapPoint.h` 移除（不是只停止使用）
- 每幀 tracking 時間沒有明顯變慢

這一步最容易改出錯：搬錯通常不會崩潰，只會讓追蹤品質下降（例如去重用的狀態沒有每幀失效，或 `SearchLocalPoints` 兩段迴圈拿到不同份的「已配對」狀態）。所以每搬一組欄位就跑一次 harness，第一個不一致的幀就指出是哪一組搬錯。

### 第 2 步：拆開 KeyFrame 的不可變部分（仍用指標）

1. 新增 `KeyFrameFeatures`，把第 3 節列的不可變成員搬進去；`KeyFrame` 持有 `std::shared_ptr<const KeyFrameFeatures>`
2. `Frame` → `KeyFrame` 的建構改成先建 `KeyFrameFeatures`
3. 存檔格式：`KeyFrameFeatures` 單獨序列化

**驗收：** harness 輸出與第 1 步逐位元相同；記憶體用量不增加。

### 第 2.5 步：指標集合改成依 id 排序（仍用指標）

原版的 `std::set<KeyFrame*>`、`std::set<MapPoint*>`（`mspKeyFrames`、`mspChildrens`、`mspLoopEdges` 等）依位址排序，第 3 步換成 id 後順序一定會變。先在這一步把比較函式改成依 `mnId`，順序的改變集中在這裡。

**驗收：** ATE 範圍和基準重疊（順序變了，不能逐位元比對）；之後重新產生 harness 的基準 `bench/trace_ordered/`。

### 第 3 步：指標改成 id，換成 COW 結構

1. 定義 `KfId`、`MpId`、`MapId`、`WordId`（強型別，不用裸的 `unsigned long`）
2. 依第 3 節建立 `Atlas`、`KeyFrameTile`、`MapPointTile`、`MapInfo`、`Postings`，欄位照抄第 2.1 節的 `mvBackup*` 結構
3. 改寫用到指標的模組（約 1.5～2 萬行，大多是機械式改寫：`pKF->GetPose()` → `atlas.keyframes.find(id)->pose`）：
   - `Tracking`、`LocalMapping`、`LoopClosing`
   - `Optimizer`、`G2oTypes`
   - `ORBmatcher`、`KeyFrameDatabase`、`Frame`
   - `MapPoint` / `KeyFrame` 的成員函式（多數改成以 `Atlas&` 為參數的自由函式）
4. 刪掉所有 mutex、`mMutexMapUpdate`、`RequestStop` / `Release` 協調
5. `PreSave` / `PostLoad` 不再需要；`fw_save` / `fw_load` 直接序列化 id 結構

**驗收：**
- harness 輸出與 `bench/trace_ordered/` 逐位元相同
- ATE 範圍和基準重疊
- `FW_COW_TYPE(slam::Atlas, ...)` 編譯通過（成員檢查由框架做）
- 規模測試：地圖從 100 個 KF 長到 1000 個時，每次插入 KF 的時間不隨之線性增加（抓「tile 隨地圖增長」的錯誤）
- 單元測試：複製 Atlas 後修改副本，原本的內容不變（每種 tile 各一個測試，特別是含 `cv::Mat` 的 `MapPointTile`）
- 每幀 tracking 時間增加不超過 2 ms（第 3 節的估計是約 1 ms）

### 第 4 步：接上 fw

1. 圖上的資源改成 `atlas: { type: slam::Atlas, policy: versioned }`，先設 `max_retained_tiles` 觀察
2. 教學第 8、9 章的 TODO 換掉：tracking 直接寫（初始化、開新地圖）、BA 輸入改成整份 `*atlas`
3. Tracking 換成 behavior block（§4.13 的範例）

**驗收：**
- 在 fw 上跑同一組 EuRoC（mcap 重播，`lossless`），ATE 範圍和基準重疊
- 資源統計：`retained` 平時有上限，迴路修正後回落
- tracking 在資源統計裡的等鎖時間（`wait`）為 0

---

## E.5 寫入成本（推估）

| 寫入 | 頻率 | 改到的範圍 | 每次大約複製 |
|---|---|---|---|
| lm 插入 KF（建點、融合、剔除） | 每個 KF，約 2～3 Hz | 共視的約 20 個 KF、數千個點 | 1～2 MB（含索引節點） |
| Local BA 寫回 | 每個 KF | window 約 20 個 KF、約 3000 個點 | 約 1 MB |
| IMU 初始化與尺度修正 | 前 15 秒約 3 次 | 整張地圖（地圖還小） | 小 |
| 迴路修正、GBA、地圖合併 | 很少 | 幾乎整張地圖 | 1000 KF + 10 萬點約 30 MB，每次一份 |
| tracking 初始化、重置、開新地圖 | 很少 | 少量 | 小 |
| lm 寫回計數（第 1 步的做法） | 每個 KF | 上一段時間被看到的點 | 和插入 KF 重疊，幾乎不增加 |

平時的配置量約每秒幾 MB，只有迴路修正時尖峰一次。§4.4 對「一次改寫大範圍」的建議是改用 `writer_pref`；這裡的判斷是迴路修正很少發生，一次整份複製可以接受，換來 tracking 永不等鎖。這個判斷要在 arm64 板子上實測確認（§8 的壓力測試）。

舊版本由讀取者持有期間不會釋放：GBA 跑幾秒，這段時間舊版本整份留著，最壞情況是兩份地圖的記憶體。

---

## E.6 不在這份流程內

- 地圖大於 RAM（§4.8 的 disk–RAM 工作集）：ORB-SLAM3 的 Atlas 一般都放得進 RAM，之後真的需要再說
- 跨框讀 Atlas：照教學，由 `map_export` 定期匯出摘要
- localization-only 模式：結構上不影響，之後加在 Tracking 樹的分支

---

## E.7 風險與對策（2026-11-10 定案）

### 風險 1：計算期間地圖已經變了

原版靠停住其他執行緒避免這個問題：`CorrectLoop` 先 `RequestStop` LocalMapping、`EmptyQueue()` 把佇列裡的 KF 先插入，並持有 `mMutexMapUpdate` 擋住 tracking；local BA 遇到迴路修正就設 `mbAbortBA` 中止。COW 下沒有人會被停住，改成寫回時處理。

**範圍：** 寫入者拿到的 COW 副本一定來自最新版本，所以在寫入函式裡算的東西不會過期。`lm` 的建點、融合、剔除都在寫入函式內，不受影響。會過期的只有在舊版本上算好、之後才寫回的結果。

**原則：** 在舊版本上算的結果都帶基準的 change index（放在 `MapInfo`），能用相對量就用相對量；寫回端依結果的種類，明確選「套用、重新錨定、丟棄」其中一種：

| 結果 | 寫回前可能發生的事 | 規則 | 原版的對應 |
|---|---|---|---|
| tracking 的 `new_kf` → `lm` | 迴路修正把 KF 移位；點被剔除或取代 | **重新錨定**：`new_kf` 帶相對 reference KF 的位姿，`lm` 用最新版本中 ref KF 的位姿換算世界座標；點 id 不存在或 bad 就跳過，被取代就改用取代它的點 | `EmptyQueue()`；`isBad()` / `GetReplaced()` |
| local BA 結果 → `apply` | 迴路修正或地圖合併 | **丟棄**：結果的 change index 比最新版本的舊就丟掉，計入統計；否則照常寫回，中途被刪的 KF 或點跳過 | `mbAbortBA` |
| 迴路修正 → `apply` | `lm` 又插入了 KF 和點 | **傳播**：快照之後才插入的 KF 沿 spanning tree 從父節點套用同一個修正，點跟著 reference KF | GBA 結束時的傳播（`LoopClosing.cc:2351`，與 `LocalMapping.cc:1330` 共用） |
| GBA 結果 → `apply` | 同上 | 照原版的傳播 | 同上 |
| tracking 的上一幀、速度 | 修正發生在兩個 tick 之間 | **照原版**：每個 tick 比較固定版本中的 change index 與上次看到的值，變了就設 `map_updated`，從上一個 KF 預測（`Tracking.cc:1746, 1890`），上一幀用 `mlRelativeFramePoses` 重新錨定（`:2781`） | 同左 |
| 地圖合併 | 地圖 id 改了 | `MapInfo` 加 `merged_into`，帶舊地圖 id 的結果沿著它找到新地圖 | 停住 LocalMapping、擋住 tracking |

真正新寫的只有第一列的重新錨定，其餘原版都有可參照的程式。

### 風險 2：重構量大，數值不一定和原版一樣

第 4 節每一步的驗收（harness 逐位元比對，加上 ATE）。

### 風險 3：暫存欄位搬錯，症狀不明顯

這些欄位實際上是函式之間借放在地圖物件上的參數與回傳值（第 1 步的 A / B / C 分類）。從類別刪掉欄位後，漏改的地方會編譯失敗，所以不會漏；風險是改得能編譯、能跑，但行為悄悄變了，只表現為 ATE 小幅變差，容易被原版本身的浮動蓋過。

**對策：** 第 0 步的確定性 harness 加上逐位元比對。第 1、2、3 步不改數學，輸出必須和基準完全相同，第一個不一致的幀直接指出搬錯的那一組。配合兩條規則：搬出來的集合不改變迭代順序；會改變順序的修改集中在第 2.5 步，單獨用 ATE 驗收。

## E.8 移植 ORB-SLAM3：把骨架換成真的演算法

> **這一章未實測。** 到第 13 章為止都跑過，但下面是讀 ORB-SLAM3 原始碼整理的改寫方向，沒有人真的做完過。做的過程中如果遇到框架不夠用的地方，請回報，不要繞過去。

### 整理核心

把 `src/`、`include/`、`Thirdparty/` 放進 `libs/orbslam3_core/`，然後：

- **移除：** `System`、`Viewer`、`FrameDrawer`、`MapDrawer`，以及 `find_package(Pangolin)`。
- **移除：** 所有 `std::thread`、`Run()` 迴圈、`Settings` 讀檔（改成第 4 章的參數）。
- **注意編譯選項：** 上游的 `CMakeLists.txt` 在 Release 下用 `-march=native` 與 C++11。fw 用 C++17。**所有傳遞 Eigen 型別的程式碼（核心、Thirdparty、blocks）必須用相同的選項**，否則 Eigen 的對齊假設不一致，會在執行時莫名崩潰。在 `add_subdirectory` 與 `fw_add_blocks` 之前統一設定。
- **Thirdparty：** 上游把 DBoW2、g2o 編成 `.so`。用 `add_subdirectory` 加進來，靜態或動態的做法見第 2.4 節。

### 跨執行緒呼叫怎麼改

這張表是工作量的核心。所有名稱都查過上游原始碼：

| 原版 | fw 中 |
|---|---|
| `mpLocalMapper->InsertKeyFrame()`（Tracking） | `tracking.new_kf` 輸出 |
| `mpLoopCloser->InsertKeyFrame()`（LocalMapping） | `lm.to_loop` 輸出 |
| `mpLocalMapper->AcceptKeyFrames()`、`KeyframesInQueue()` | `lm.done → tracking.lm_done` 回饋 |
| `mpLocalMapper->IsInitializing()` | 再加一條回饋，或放進 Atlas 由 `Read` 取得 |
| `mpLocalMapper->RequestStop()`、`isStopped()`、`Release()`、`EmptyQueue()`、`SetNotStop()` | **刪除**。原本要停下 LocalMapping 才能改地圖，現在 `apply` 的寫鎖本身就排除了 `lm` |
| `mMutexMapUpdate` | `fw::Write<Atlas>` |
| `mbAbortBA` | `lba` 佇列深度 1（差異見下） |
| `mbStopGBA`、GBA 執行緒 | `global_ba` block |
| `mpTracker->UpdateFrameIMU()`（LocalMapping、LoopClosing 呼叫） | **改別人的私有狀態，不能照搬。** 開一條 `latest` 回饋到 Tracking，由 Tracking 自己套用，以時間戳記判斷是不是新值 |
| `mpTracker->mState`、`mCurrentFrame`、`mLastFrame`、`GetLastKeyFrame()`、`GetMatchesInliers()` | **讀別人的私有狀態。** 需要的值放進 `KeyFrame` 訊息或 Atlas |
| `Map::GetLastBigChangeIdx()` | `apply.version → tracking.map_version` |
| Tracking 寫 Atlas：`StereoInitialization`（`AddKeyFrame`、`AddMapPoint`）、`CreateNewKeyFrame`（`new MapPoint`） | 新點放進 `KeyFrame` 訊息，由 `lm` 寫入 |
| `LocalMapping::InitializeIMU` | 長計算，同樣三段式：另開 `imu_init` block，`apply` 多一個 `ON` 寫回，並回饋給 Tracking |

### 要拆開的函式

`Optimizer::LocalBundleAdjustment`、`LocalInertialBA`、`GlobalBundleAdjustemnt` 目前是一個函式做完三件事：從地圖建問題、最佳化、寫回。**要拆成三段**，這是最花工的部分：

| 階段 | 放在 | 鎖 |
|---|---|---|
| 從 Atlas 建 g2o 問題需要的資料（複製值，不留指標） | `lm`、`loop` | 持有 |
| 建 g2o graph 並最佳化 | `lba`、`gba` | 無 |
| 依 id 寫回，略過已刪除的物件 | `apply` | 持有 |

### 和原版行為不同的地方

- **BA 不會被中止。** 原版 `mbAbortBA` 能讓執行中的 g2o 提早結束；這裡佇列深度 1 只丟「還沒開始」的 window，執行中的會跑完。需要的話限制迭代次數。
- **新迴路不會打斷 GBA。** 原版會中止舊 GBA 重來，這裡排隊。
- **物件層級的 mutex 要留著。** `KeyFrame::mMutexPose`、`MapPoint::mMutexFeatures` 等不要拿掉：Tracking 在**讀鎖**內呼叫 `IncreaseVisible()`、`IncreaseFound()`，這些會寫入物件，多個讀取者可能同時進行。
- **讀鎖持有時間。** Tracking 整次呼叫都持有讀鎖。寫入者會排隊等它，新的讀取者又排在寫入者後面（`writer_pref`）。如果發現 tracking 被拖慢，在編輯器看資源的等待統計，把寫入者的鎖內工作再拆小。

### 每個 TODO 對應的上游位置

| block | 上游函式 |
|---|---|
| `orb_extract` | `ORBextractor::operator()`（`src/ORBextractor.cc`） |
| `stereo_match` | `Frame::ComputeStereoMatches`（`src/Frame.cc`） |
| `ImuPreintegrate` | `Tracking::PreintegrateIMU`、`IMU::Preintegrated`（`src/ImuTypes.cc`） |
| `Tracking` | `Tracking::Track`、`TrackWithMotionModel`、`TrackReferenceKeyFrame`、`TrackLocalMap`、`Relocalization`、`NeedNewKeyFrame`（`src/Tracking.cc`） |
| `local_mapping` | `LocalMapping::ProcessNewKeyFrame`、`MapPointCulling`、`CreateNewMapPoints`、`SearchInNeighbors`、`KeyFrameCulling`（`src/LocalMapping.cc`） |
| `local_ba` | `Optimizer::LocalBundleAdjustment`、`LocalInertialBA`（`src/Optimizer.cc`） |
| `loop_detect` | `LoopClosing::NewDetectCommonRegions`（`src/LoopClosing.cc`） |
| `global_ba` | `Optimizer::GlobalBundleAdjustemnt`、`FullInertialBA`（`src/Optimizer.cc`） |
| `AtlasApply` | `LoopClosing::CorrectLoop`、`MergeLocal`、`RunGlobalBundleAdjustment` 的寫回部分 |
| `fw_save`、`fw_load` | `System::SaveAtlas`、`LoadAtlas`（`src/System.cc`） |

**建議順序：** `orb_extract` → `stereo_match` → `ImuPreintegrate`（用第 12 章的重播固定輸入，每步都能比對上游的中間結果）→ `Tracking` + `local_mapping`（先不做 BA 與迴路，只驗證能持續追蹤）→ `local_ba` + `AtlasApply` → `loop_detect` + `global_ba`。每一步都有可以跑的圖，這正是骨架的價值。

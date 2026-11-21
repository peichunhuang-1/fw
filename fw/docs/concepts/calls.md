[fw 教學](../README.md) › 概念

# 呼叫連線

一個 block 需要向另一個 block 提出請求、得到回應後再繼續時，使用呼叫連線。它的形式與 ROS service 相同，服務型別是任何帶有巢狀 `Request` 與 `Response` 的型別，ROS 的 `.srv` 可以直接使用。

呼叫是非阻塞的：`ctx.call()` 立刻返回，回應到達時觸發另一個處理函式。

```cpp
struct AddSrv {
    struct Request  { int a = 0; int b = 0; };
    struct Response { int sum = 0; };
};
FW_REGISTER_TYPE(AddSrv::Request, "learn/AddRequest")
FW_REGISTER_TYPE(AddSrv::Response, "learn/AddResponse")

struct Adder {      // the provider
    void serve(const AddSrv::Request& req, fw::Responder<AddSrv> res) {
        AddSrv::Response r;
        r.sum = req.a + req.b;
        res.reply(r);        // or move res into a member and reply later
    }
};

struct Asker {      // the caller
    int n = 0;
    void on_x(fw::Context& ctx, const Reading&) { ctx.call("add", AddSrv::Request{++n, 100}); }
    void on_reply(const fw::Reply<AddSrv>& r, fw::Optional<int>& out) {
        if (r.ok()) out = r.response().sum;
    }
};

FW_REGISTER_ALGORITHM_CLASS(Adder, SERVES(("add", AddSrv), &Adder::serve));
FW_REGISTER_ALGORITHM_CLASS(Asker,
    OUTPUTS(("sum", int)),
    ON(("x", Reading, trigger, QUEUE(16, drop_oldest)), &Asker::on_x, USES("add")),
    CALLS(("add", AddSrv, MAX_INFLIGHT(4), TIMEOUT(1s)), &Asker::on_reply, EMITS("sum")));
```

圖上是一條由呼叫者指向提供者的連線，回應不另外畫出：

```yaml
edges:
  - ask.add -> add.add
```

| 語法 | 意義 |
|---|---|
| `CALLS((埠, Srv, 選項...), &C::on_reply, EMITS(...))` | 宣告呼叫埠與回應的處理函式 |
| `MAX_INFLIGHT(n)` | 同時進行中的呼叫數上限（預設 1），超過時立即回應 `busy` |
| `TIMEOUT(t)` | 回應的時限（預設 1 s），以實際時間計算 |
| `USES("埠")` | 要在其中呼叫 `ctx.call()` 的處理函式必須列出該呼叫埠 |
| `SERVES((埠, Srv), &C::serve)` | 宣告提供的服務 |

框架保證每次呼叫恰好收到一個回應，呼叫者不會無限期等待。`r.status()` 為下列之一：

| 狀態 | 意義 |
|---|---|
| `ok` | 成功；只有此時可以讀取 `r.response()` |
| `failed` | 提供者以 `res.fail("原因")` 回報失敗，原因由 `r.error()` 取得 |
| `timeout` | 超過 `TIMEOUT`。遲到的回應會被丟棄 |
| `busy` | 超過 `MAX_INFLIGHT` |
| `unavailable` | 沒有可以回應的提供者 |
| `abandoned` | 提供者沒有回應就丟棄了 `Responder`，或框正在停止 |

`timeout` 與 `busy` 適合重試，但應有次數上限；`abandoned` 表示提供者已放棄該請求，不應重試。回應中的 `r.request()` 是原本的請求，呼叫者可以用它對應自己的狀態。`fw::Responder` 可以移動、不可複製，存入成員即可稍後回應。

呼叫連線限於同一個框內，一個呼叫埠只能接一個提供者，一個提供者可以服務多個呼叫者。呼叫連線在環的檢查中視為一條 `trigger` 連線，因此互相呼叫的兩個 block 在載入時就會被擋下。框架不提供同步的呼叫，因為等待回應時會占用 worker，互相呼叫將造成死結。

呼叫連線適用於粗粒度的請求，例如對齊、存檔、重定位，每秒數次以內。一次運算中需要上千次的細粒度查詢（碰撞檢查、距離查詢）則不適用，因為每次呼叫都須經過排程器往返；這類需求應以讀取共享資源的方式實作。

`ekf_nav` 的 EKF 以 `SERVES` 提供重設服務，呼叫者則是 ROS 邊界上的 `nav_reset_in`，它把外部的 ROS service 請求轉成圖內的呼叫（[ROS service 與 TF](boxes-ros.md#ros-service-與-tf)）：

```cpp
SERVES(("reset", std_srvs::srv::Trigger), &Ekf::on_reset)
```

```yaml
edges:
  - reset.call -> ekf.reset
```

[fw documentation](../README.md) › Concepts

# Call connections

When a block needs to send a request to another block and continue once it has the response, it uses a call connection. Its form is the same as a ROS service: the service type is any type with nested `Request` and `Response` types, and ROS `.srv` types can be used directly.

Calls are non-blocking: `ctx.call()` returns immediately, and the response triggers another handler when it arrives.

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

In the graph, a call is one connection from the caller to the provider; the response is not drawn separately:

```yaml
edges:
  - ask.add -> add.add
```

| Syntax | Meaning |
|---|---|
| `CALLS((port, Srv, options...), &C::on_reply, EMITS(...))` | Declares a call port and its reply handler |
| `MAX_INFLIGHT(n)` | The maximum number of calls in progress at once (default 1); beyond it, the reply is `busy` immediately |
| `TIMEOUT(t)` | The time limit for the reply (default 1 s), in real time |
| `USES("port")` | A handler that calls `ctx.call()` must list that call port |
| `SERVES((port, Srv), &C::serve)` | Declares a provided service |

The framework guarantees that every call receives exactly one reply, so a caller never waits indefinitely. `r.status()` is one of:

| Status | Meaning |
|---|---|
| `ok` | Success; only then may `r.response()` be read |
| `failed` | The provider reported failure with `res.fail("reason")`; `r.error()` gives the reason |
| `timeout` | `TIMEOUT` was exceeded. A late response is discarded |
| `busy` | `MAX_INFLIGHT` was exceeded |
| `unavailable` | No provider can respond |
| `abandoned` | The provider discarded its `Responder` without replying, or the box is stopping |

`timeout` and `busy` are suitable for retrying, with a limit on attempts; `abandoned` means the provider gave up the request and it should not be retried. `r.request()` in the reply is the original request, which the caller can use to match it with its own state. `fw::Responder` is movable but not copyable; store it in a member to reply later.

Call connections are limited to one box. A call port connects to exactly one provider, and a provider can serve several callers. In cycle checking a call connection counts as a `trigger` connection, so two blocks calling each other are rejected at load time. The framework provides no synchronous calls, because waiting for a reply would occupy a worker and mutual calls would deadlock.

Call connections suit coarse-grained requests, such as alignment, saving or relocalization, at no more than a few per second. They do not suit fine-grained queries made thousands of times in one computation (collision checks, distance queries), because each call makes a round trip through the scheduler; implement those by reading a shared resource.

The EKF of `ekf_nav` provides a reset service with `SERVES`. The caller is `nav_reset_in` on the ROS boundary, which turns an external ROS service request into a call inside the graph ([ROS services and TF](boxes-ros.md#ros-services-and-tf)):

```cpp
SERVES(("reset", std_srvs::srv::Trigger), &Ekf::on_reset)
```

```yaml
edges:
  - reset.call -> ekf.reset
```

[fw documentation](../README.md) › [Example tutorial](README.md) › 0. Design and mathematics

# 0. Design and mathematics: data flow, data structures and the algorithms of ekf_nav

This chapter builds nothing. It can be read before step 1, or consulted at any point during the tutorial. It answers three questions:

- Why fw organizes programs as data-flow graphs, and the reasoning behind its rules (triggers, queues, cycles) ([0.1](#01-data-flow));
- Which data structures the framework uses, why they were chosen, and what they cost ([0.2](#02-data-structures));
- What each block of the example project `ekf_nav` computes ([0.3](#03-the-mathematics-of-ekf_nav)), and where it is deliberately simplified for teaching ([0.4](#04-deliberate-simplifications-in-the-example)).

Numbers in the text come from three sources: those taken from code or configuration files cite the file; those derived from formulas are marked "derived"; measurements taken from the specification (the framework plan, `docs/plans/framework/`) cite their source and measurement environment.

## 0.1 Data flow

### The graph is the computation

fw describes robot software as a directed graph $G=(V,E)$: nodes are the handlers of blocks, and an edge connects an output port to an input port. A block declares only which ports it has and their types, without knowing what they connect to; the wiring is in the graph file. There are four reasons for this design:

| Design | Reason | In `ekf_nav` |
|---|---|---|
| Wiring separate from code | A block is a function that depends only on its own input and output types, so the same code can be used in different graphs | Step 10 replaces the four simulated drivers with one driver reading mcap, without changing a line of the algorithms |
| Parallelism determined by data dependencies | Handlers not connected by a path in the graph do not depend on each other and can run at the same time; those chained in a line run one after another on the same thread, saving one scheduling step | `deskew`, `kfr` and `tfm` depend only on `ekf.state` and are independent of each other |
| Edges are the only data channel | So data can be observed and recorded on edges (taps), and an edge can be switched from passing pointers to inter-process transport without changing blocks | Splitting into boxes in step 5 |
| State has an explicit location | No hidden global variables: state exists only in block members, output ports, or declared shared resources | `Grid` and `PoseGraph` are resources; the state of `Ekf` is its own members |

A handler **can run** when its triggering input has data and every `latest` port it declares has a value. One block instance runs only one handler at a time ([Threads and reentrancy](../concepts/basics.md#threads-and-reentrancy)).

### Differences from a Kahn process network

The classic form of the data-flow model is the Kahn process network (KPN): each process takes data from **unbounded** FIFOs with **blocking reads**. Kahn proved such networks deterministic: the output sequences are determined by the input sequences alone, independent of scheduling order.

fw departs from KPN in three places, so it is **not** deterministic (the specification lists "deterministic execution and message-by-message identical replay" as a non-goal):

| Departure | KPN | fw | Why |
|---|---|---|---|
| Queues | Unbounded, never drop data | Bounded depth; when full, data is dropped by policy | Memory use is bounded: $\sum(\text{depth}\times\text{data size})$. When processing falls behind, latency must not grow without bound |
| Reads | Block until data is available | `latest` ports do not block; they take the newest value present | A control loop needs "the newest pose now", not "the $k$-th pose". Which value is read depends on arrival time, so outputs are no longer a function of the input sequences |
| Triggers | Data only | Also timers (`PERIOD`) | Timers follow the clock, not the data |

The trade-off is explicit: a robot would rather drop stale data than wait, at the cost that the same input can produce different outputs under different loads. Replay (step 10) therefore guarantees reproducing the inputs, not reproducing every output.

### Triggers, queues and latency

The three trigger policies correspond to three kinds of data:

| Policy | Nature of the data | Mechanism |
|---|---|---|
| `trigger` | Events: every value matters, or the newest is enough | A bounded FIFO; each value triggers the handler once |
| `latest` | State: only the current value matters | A single slot; a new value overwrites the old, without triggering |
| `sync` | Data that must be paired (such as the left and right images of a stereo camera) | Matched by timestamp; triggers once a set is complete |

**`trigger` queues.** Let the arrival rate of an input be $\lambda$ and the mean execution time of its handler $s$. The handlers of one block are mutually exclusive, so for **the whole block** the utilization is the sum over its handlers:

$$\rho = \sum_h \lambda_h s_h$$

With $\rho<1$ the queue is stable; with $\rho>1$ it stays full and drops about $\lambda-1/s$ values per second. `Ekf` handles imu 200 + odom 50 + gps 5 + corr 10 + timer 50 = 315 executions per second (rates in [`config/`](../../../examples/ekf_nav/config/) and [`Ekf.cpp`](../../../examples/ekf_nav/algorithms/Ekf/Ekf.cpp)), so its weighted mean execution time must be below $1/315\approx 3.2\,\text{ms}$. The framework's waiting-time detection looks at the same thing from another angle: it warns when the p95 waiting time of a handler exceeds the allowed value and the time was mostly taken by another handler of the same block.

**Depth and latency.** When a queue is full, `drop_oldest` lets new data displace the oldest. At most $d-1$ values are ahead of new data, so the wait before processing is at most about $d\cdot s$: depth trades off how old data may be against how much may be dropped. The default depth of 1 means "only the newest", suited to state such as poses and maps.

**Streams of values.** For integrated data (IMU angular velocity, wheel speed), no value may be lost: losing one loses a segment of integration $\omega\,\Delta t$. If the receiver pauses for $T$ seconds, $\lambda T$ values arrive meanwhile; to lose none, the depth must hold them all (the relation $L=\lambda W$ between mean queue length $L$ and mean wait $W$ is the same product):

$$n \ge \lambda\,T$$

The three drivers of `ekf_nav` declare `STREAM(n)`: imu at 200 Hz with `STREAM(800)` and wheel at 50 Hz with `STREAM(200)`, both 4 seconds; gps at 5 Hz with `STREAM(16)`, about 3.2 seconds ([`imu_fake.cpp`](../../../examples/ekf_nav/drivers/imu_fake/imu_fake.cpp), [`wheel_fake.cpp`](../../../examples/ekf_nav/drivers/wheel_fake/wheel_fake.cpp), [`gps_fake.cpp`](../../../examples/ekf_nav/drivers/gps_fake/gps_fake.cpp)). The imu port of `Ekf` also declares `MAX_WAIT(fw::unbounded)`, turning off waiting-time detection for that port; this stream has a 4-second buffer to wait in.

**`sync` matching.** Let the first timestamps in the ports' queues be $t_1,\dots,t_k$; the **time difference** of this set is

$$\Delta = \max_i t_i - \min_i t_i$$

Only advancing the port with the oldest timestamp can make $\Delta$ smaller, so each step compares only the oldest value with its successor: if advancing makes $\Delta$ smaller, the oldest is skipped; if larger, the current set is sent. Each value is used at most once, and the amortized cost per arrival is $O(k)$. For two ports this is globally optimal; with three or more, $\Delta$ is not necessarily unimodal and matching may stop at a local minimum (the implementation is a pure function in [`sync_match.hpp`](../../../src/sync_match.hpp)). `ekf_nav` does not use `sync`: the EKF updates for each sensor separately, for the reason given in [0.3](#ekf).

### Cycles

Feedback loops are common (the EKF's state goes to scan matching, whose correction returns to the EKF), but cycles in a graph carry two risks, each prevented by one of the load-time rules R1–R3 ([Cycles and feedback](../concepts/feedback.md)).

**Endless triggering.** Take the handler-level graph $T$: when handler $h$ sends an output connected to a `trigger`, `sync` or call input of handler $h'$, there is an edge $h\to h'$. If $T$ has a cycle, each round of a value produces at least one new value, which never stops by itself. R1 requires $T$ to be acyclic. A `latest` connection carries state rather than events and is not part of $T$, so one `latest` connection on a cycle cuts it.

**Waiting for each other at startup.** A handler on a cycle waits for a `latest` value that only the cycle's downstream produces: a circular wait, in which nothing can run first. R2 requires `latest` ports on a cycle to have an `INIT`, giving the cycle an initial value. This is the same as in discrete-time feedback systems: feedback without a delay element is an algebraic loop and numerically undefined; `latest` with `INIT` is that unit delay $z^{-1}$. R3 forbids `sync` on a cycle, because `sync` waits for all of its inputs, and an input on the cycle would wait for its own output.

`ekf_nav` has two cycles, both broken at handler level:

- `ekf.state → deskew.pose → … → match.corr → ekf.corr`: `deskew.pose` is a `latest` with `INIT`; moreover `on_corr` has no `EMITS`, so the cycle ends there, and there is no edge from `corr` back to anywhere else.
- `pg.problem → opt.problem → opt.result → pg.result`: both are `trigger`, but `on_result` has no `EMITS`, so the cycle ends at the second handler of `pg` and does not return to `on_kf`. This is why the rules analyze per handler rather than per block.

**Feedback is always late.** Suppose a correction $\Delta$ measures the error $e$ at the time, is applied $d$ correction periods later, with proportion $g$ applied each time:

$$e_{k+1} = e_k - g\,e_{k-d}$$

This discrete delay system is stable if and only if $0<g<2\sin\dfrac{\pi}{2(2d+1)}$.

| Delay $d$ (periods) | 0 | 1 | 2 | 3 | 7 | 8 |
|---|---|---|---|---|---|---|
| Upper bound of $g$ | 2 | 1.00 | 0.618 | 0.445 | 0.209 | 0.185 |

The `corr_gain` of `Ekf` defaults to $g=0.2$ (range 0 to 1, see [`ekf_params.hpp`](../../../examples/ekf_nav/params/ekf_params.hpp)), so it is stable for delays up to 7 correction periods; scans are at 10 Hz, so 7 periods are 0.7 seconds. The longer the delay, the smaller the gain must be: something to keep in mind when setting the parameters of a feedback cycle in a graph. (This is a first-order model; in the example, the correction of `scan_match` is in fact always 0; see [0.4](#04-deliberate-simplifications-in-the-example).)

### Boxes and the cost of boundaries

An edge within a box costs one pointer pass (one reference-count increment); an edge between boxes is serialized, transported and deserialized, at a cost proportional to the data size. This is the basis of "splitting into boxes is a decision of the graph, not of the code": the benefits of boxes (crash isolation, separate priorities, restarting a single box) are paid for with the cost of their boundaries.

The specification records a measurement between two boxes on the same machine (a VM on a Mac): the sensor data of `ekf_nav` is 265 values per second (200 + 50 + 5 + 10), and the transport cost per value is about 209 µs with rclcpp and Fast DDS, and about 51 µs with the framework's own shared-memory ring. Multiplied out, the former takes about 5.5% of a core and the latter about 1.4% (derived). `link: shm` is therefore an option for cross-box connections ([Fast same-machine connections](../concepts/boxes-ros.md#fast-same-machine-connections)).

## 0.2 Data structures

| Data structure | Used for | Why it was chosen | Cost |
|---|---|---|---|
| `shared_ptr<const T>` | Every value within a box | Passing is $O(1)$, independent of data size; `const` plus "no writers after publication" means no data races without any locks | Modifying requires a copy (made by the framework when the signature says `T`) |
| A bounded FIFO per input port | `trigger` ports | Bounded memory; a single upstream, so sequence numbers, end signals and statistics have a clear meaning | Drops data when full, with a policy chosen by the user |
| A single slot | `latest` ports | Reading is one pointer copy; always the newest | No history |
| A persistent hash trie (`fw::TiledMap`) | `versioned` resources, snapshots | Copying is $O(1)$; the cost of a write depends only on the range changed; readers never wait | A write copies its path and tiles; unsuitable for data rewritten as a whole |
| A read-write lock, acquired by the scheduler | `writer_pref` resources | Works with any type, without requiring COW | Readers may wait for a write |
| A bounded MPSC ring | Tap queues | Senders never wait, so however slow recording is, it never blocks a worker | When full, observation records are dropped, never the data flow |
| A shared-memory ring (a sequence lock per slot) | `link: shm` | Writers never wait for readers | When full, the oldest is overwritten |

### Zero copy and ownership

Within a box, values are passed as `shared_ptr<const T>`. One lidar scan of `ekf_nav` is 3000 points × 12 bytes = 36 kB (`point_step` is 12), and the `Scan` after `deskew` is 3000 points × 2 `float`s = 24 kB, sent to two downstream blocks, `match` and `paint`. With pointers, both read the same memory; if each downstream made its own copy, an extra $10\times(36+24\times 2)\,\text{kB}\approx 0.8\,\text{MB}$ would be copied per second (derived), and with larger images or point clouds that number grows a hundredfold.

Safety comes from types, not locks: data flowing through ports is always `const`, and after publication no party can write it, so several downstream blocks can read at once without synchronization. State that must be modified can only go through resources, which is where locks or versions exist.

Signatures determine ownership (`const T&` borrows, `Msg<T>` holds, `T` copies), so that a copy is visible in the code rather than decided implicitly by the framework.

### Queues and order of arrival

Each input port has exactly one upstream (no fan-in). This is not a restriction for its own sake: it gives every queue a single producer, so sequence numbers are contiguous, a gap is a loss, an end signal is the end of the one upstream, and the overflow statistics belong to one source. If several upstreams fed one queue, the framework would have to decide the interleaving, a decision that belongs to the algorithm (use `fw/Merge` when needed, or one port each).

A block's runnable data is processed first-in first-out in **order of arrival** across all ports, not in port declaration order, so no port can starve.

### A persistent hash trie: `fw::TiledMap`

The map is used by several blocks at once: `paint` writes it, `match` and `export` read it. The simplest approach is one lock, but readers would wait for the writer. The approach of `versioned` resources: each write produces and publishes a new version, and a reader gets the complete version current at publication, releasing it only when done, never waiting. This requires copying a version to be cheap, which is what persistent data structures are for.

```text
version 1 ─► [tile 0] [tile 1 ] [tile 2] [tile 3]
version 2 ─► [tile 0] [tile 1'] [tile 2] [tile 3]     only the changed tile and the index nodes leading to it are new
```

The index is a hash array mapped trie: each level uses 5 bits of the hash to choose one of 32 branches, and nodes are stored as a bitmap plus densely packed branches, so they take space only for branches that hold data.

| Operation | Cost |
|---|---|
| Copying the whole map | $O(1)$: a new root pointer and owner mark |
| Reading one tile (`find`) | $O(\text{depth})$, without locks |
| Modifying one tile (`edit`) | Copies the path to it (at most "depth" index nodes) plus the tile; the cost is proportional to the number of tiles changed, independent of the map's size |
| Finding the differences between two versions (`for_each_changed`) | Shared subtrees are skipped; proportional to the size of the difference |

With a uniform hash, the depth is about $\lceil\log_{32}n\rceil$: 4 for $n=10^6$ tiles ($32^4=1{,}048{,}576$). The maximum depth is bounded by the number of hash bits (13 levels for 64 bits) and does not grow without limit as the map grows.

`TiledMap` uses the value `Hash` gives directly, without further mixing. libstdc++'s `std::hash` is the identity function for integers, so the bit distribution of the keys is the shape of the tree: the `tile_key` of `ekf_nav` puts `ty` in the low 32 bits and `tx` in the high 32 bits, so level 1 separates by `ty`, tiles with the same `ty` have only one branch at levels 2 through 6, and only level 7 separates by `tx`, for a path of about 8 levels (derived). The cost is still constant and independent of the map's size; for a shallower tree, give `TiledMap` a well-mixing hash as its third template parameter.

Copying is $O(1)$ without interference thanks to **owner marks**: each map carries a mark, and nodes and tiles record the mark that created them; `edit` modifies nodes with its own mark in place and copies others first, stamping them with its own mark. When a map is copied, both source and copy get new marks, so everything from before the copy becomes "someone else's" for both, and whoever modifies it afterwards copies first. Modifying the same tile several times within one handler call copies it only once.

**Why tiles, not cells.** A persistent structure per cell would make every 2-byte cell carry an index of at least one pointer (8 bytes). The `Tile` of `ekf_nav` is 8×8 cells of `uint16_t`, 128 bytes, which at 0.2 m resolution is 1.6 m square ([`grid.hpp`](../../../examples/ekf_nav/types/grid.hpp)). A write copies at least one tile; tiles that are too large copy too many unchanged cells, while tiles that are too small make the index costly. 128 bytes are two cache lines, and neighboring points of one scan mostly fall into the same tile.

Converting a cell to its tile uses integer floor division:

$$c=\lfloor p/r\rfloor,\qquad \text{tile}=c\gg 3=\lfloor c/8\rfloor,\qquad \text{position in the tile}=c\,\&\,7=c\bmod 8$$

For negative numbers, the bit operations `>> 3` and `& 7` are floor division and a non-negative remainder respectively (two's complement), so tile boundaries stay uniform when coordinates cross the origin.

**The scale of this example.** The room's walls are at ±15 m (`radius + 5` in [`lidar_fake.cpp`](../../../examples/ekf_nav/drivers/lidar_fake/lidar_fake.cpp)); each of the four walls takes about 20 tiles, so the whole map is about 80 tiles, about 10 kB (derived). A full copy is no larger than that, so in this example COW saves little. Its value lies in large maps: the cost of a write depends only on the number of tiles it touches.

**Retained tiles.** An old version a reader holds is not freed before it is released, so memory is "the current tiles" plus "the tiles retained by old versions". A resource can set `max_retained_tiles` to warn beyond a limit (`ekf_nav` sets 100000).

**Choosing between locks and COW.** `versioned` requires a COW type. `PoseGraph` contains a `std::vector` and is not one, so it uses the default `writer_pref` and avoids long holds by computing outside the lock: under the lock, `PoseGraphBlock` copies only the latest 400 poses ($400\times 32\,\text{B}\approx 13\,\text{kB}$) into a `LoopProblem`; `optimize` computes outside the lock, and when the result returns, a short lock is taken again to merge it by id. Two sequences increasing by id are merged with two pointers in a single pass, at a cost of $O(n+m)$ (`on_result` in [`PoseGraphBlock.cpp`](../../../examples/ekf_nav/algorithms/PoseGraphBlock/PoseGraphBlock.cpp)). The merge aligns by id, so poses added during the computation are never overwritten.

**Acquiring locks never deadlocks.** The scheduler acquires a resource's locks all at once when dispatching: if it cannot, it places the whole block on the resource's wait list, and the worker moves on to other work, holding nothing; several resources are acquired in a fixed global order. A deadlock requires four conditions at once (mutual exclusion, hold and wait, no preemption, circular wait): all-or-nothing acquisition rules out hold and wait, and the fixed order rules out circular wait.

### Rings that never block a worker

**The tap queue.** Recording and publishing are done by another thread; the worker only puts a pointer in the queue. This is Vyukov's bounded queue: a sender claims a slot with one compare-and-swap, marks it written with a sequence number after writing, and is refused rather than waiting when it is full ([`tap_ring.hpp`](../../../src/tap_ring.hpp)). However slow or preempted the tap thread is, it can never block a worker, so real-time boxes suffer no priority inversion; the cost is that a full queue drops observation records, not the data flow.

**Shared-memory connections.** Each output has a ring, and the $k$-th message is written to slot $k \bmod \text{depth}$. Each slot has a sequence number: set to $2k+1$ before writing and $2k+2$ after. A reader reads the sequence number before and after copying; if the two differ, the copy was overwritten midway (torn) and is discarded and read again. The writer therefore never needs to wait for readers; a reader whose cursor falls behind by more than the depth knows how many values it missed ([`shm_ring.cpp`](../../../src/ros/shm_ring.cpp)). Readers are woken with a futex, and the system call is made only when a reader is asleep, so the cross-process cost is almost only that one wake-up.

## 0.3 The mathematics of ekf_nav

### Trajectory and sensors

The robot drives at constant speed $v=1\,\text{m/s}$ on a circle of radius $R=10\,\text{m}$ ([`truth.hpp`](../../../examples/ekf_nav/drivers/truth.hpp)):

$$\omega=\frac{v}{R},\quad x=R\cos\omega t,\quad y=R\sin\omega t,\quad \psi=\omega t+\frac{\pi}{2}$$

All four fake sensors add noise to this ground truth:

| Sensor | Output | Noise |
|---|---|---|
| imu | Angular velocity $\omega+n$ (and the centripetal acceleration $v\omega+n$, which the EKF does not use) | $n\sim\mathcal N(0,0.01^2)$ |
| wheel | Linear velocity $v(1+n)$ | Multiplicative, $n\sim\mathcal N(0,0.01^2)$ |
| gps | A WGS84 fix of $(x,y)+n$ around the site `site_lat` / `site_lon` (`GpsLocal` turns it back into metres from the first fixes) | $n\sim\mathcal N(0,0.5^2)$ (50 times the noise parameter) |
| lidar | 3000 rays, the distance to the walls of a square room $+n$ | $n\sim\mathcal N(0,0.01^2)$ |

A lidar ray's distance is the intersection of the ray with a wall: a ray in direction $(d_x,d_y)$ from $(x,y)$ reaches the wall $x=\pm W$ after $(\pm W-x)/d_x$, taking the nearest positive value of the four walls, where $W=R+5=15\,\text{m}$.

### EKF

`Ekf` is a planar extended Kalman filter with state $(x,y,\psi,v)$ and a diagonal covariance $P=\operatorname{diag}(P_{xx},P_{yy},P_{\psi\psi})$. Each step of a full EKF is

$$x^-=f(x,u),\quad P^-=FPF^\top+Q,\qquad K=P^-H^\top(HP^-H^\top+R)^{-1},\quad x=x^-+K(z-h(x^-)),\quad P=(I-KH)P^-$$

The example implements its **decoupled** form, with a scalar recursion for each quantity.

**Prediction** (per IMU value, with $\Delta t$ the time since the previous value, capped at 0.1 s):

$$\psi\leftarrow\psi+\omega\,\Delta t,\quad x\leftarrow x+v\cos\psi\,\Delta t,\quad y\leftarrow y+v\sin\psi\,\Delta t$$
$$P_{xx}\leftarrow P_{xx}+q_{pos}\Delta t,\quad P_{yy}\leftarrow P_{yy}+q_{pos}\Delta t,\quad P_{\psi\psi}\leftarrow P_{\psi\psi}+q_{yaw}\Delta t$$

This is $P^-=FPF^\top+Q$ with the off-diagonal terms of $F$ (how heading error turns into position error) dropped: the position uncertainty grows only by $q_{pos}$, underestimating the position error that accumulates from heading error.

**GPS update** (the measurement is the state itself, $H=1$, done for each axis separately):

$$K=\frac{P}{P+R},\quad x\leftarrow x+K(z-x),\quad P\leftarrow(1-K)P$$

This is a scalar Kalman filter. In information form it reads more easily: $\dfrac1{P^+}=\dfrac1{P^-}+\dfrac1R$, that is, the precisions (inverse variances) of two independent estimates add; $K$ is the weight of the new measurement in the weighted average.

**Steady state.** GPS arrives every $T=0.2\,\text{s}$, with $R=1.0$ (`r_gps`) and $q_{pos}=0.01$; between two GPS values the IMU adds $q_{pos}T$ to $P$. In steady state, $P$ is the same before and after an update:

$$P=\frac{(P+qT)\,R}{P+qT+R}\ \Longrightarrow\ P^2+qT\,P-qT\,R=0\ \Longrightarrow\ P=\frac{-qT+\sqrt{(qT)^2+4qTR}}{2}$$

Substituting gives $P\approx0.0437\,\text{m}^2$ ($\sigma\approx0.21\,\text{m}$) and gain $K\approx0.044$ (derived, and checked by iterating the recursion): each GPS value pulls the estimate only 4.4% toward the measurement, relying on the prediction for the rest. This is the filter's own estimate of its uncertainty, smaller than the GPS noise ($\sigma=0.5\,\text{m}$), because the estimate is a weighted average of many measurements and predictions. The configuration gives `r_gps` as 1.0 ($\sigma=1\,\text{m}$), larger than the true $0.25\,\text{m}^2$, so the filter is conservative. During a 3-second GPS outage (the `dropout_every` setting) there are no updates, and $P$ grows by $q_{pos}=0.01$ per second, to about $0.0437+0.03=0.0737$ after 3 seconds, $\sigma\approx0.27\,\text{m}$.

**Why `sync` is not needed.** When measurement noises are independent and measurements are linear, two sequential updates give the same result as one joint update. The EKF can therefore update for each sensor as it arrives, without waiting for a complete set; `sync` is for data that is meaningless when half of it is missing.

**Velocity and corrections.** Wheel speed updates the velocity $v\leftarrow v+K(v_{odom}-v)$, where $K=P_{xx}/(P_{xx}+r_{odom})$. The state has no variance of its own for $v$, so $P_{xx}$ is borrowed as the gain's numerator here, and $P$ is not updated. The `corr` input (the scan matcher's correction) is applied with a fixed gain, $x\leftarrow x+g\,\Delta x$, also leaving $P$ unchanged; $g$ is the `corr_gain` of the previous section.

### Scans, the map and matching

**Coordinate transformation.** `scan_deskew` transforms points from the body frame into the map frame with the newest pose, a planar rigid transformation:

$$\begin{pmatrix}x'\\y'\end{pmatrix}=\begin{pmatrix}x\\y\end{pmatrix}+\begin{pmatrix}\cos\psi&-\sin\psi\\\sin\psi&\cos\psi\end{pmatrix}\begin{pmatrix}p_x\\p_y\end{pmatrix}$$

"Deskew" in the name refers to compensating for the robot's motion during a scan; this implementation uses one pose for the whole scan and does not perform that compensation.

**Occupancy grid.** Each cell stores how many times the lidar hit it (saturating at 65535); `grid_update` adds one for each point of a scan, and a cell counts as occupied above 2. A probabilistic occupancy grid stores log-odds $l=\ln\frac{p}{1-p}$, and each observation is an addition, $l_t=l_{t-1}+\ell(z_t)$, so accumulation is what a Bayesian update looks like in log space; counting corresponds to having only the "hit" observation, with $\ell=1$ and no updates of free cells traversed by rays. The example only counts.

**Matching.** Scan matching searches near the pose for a correction $\xi=(\Delta x,\Delta y,\Delta\psi)$ that puts the most scan points on occupied cells:

$$\hat\xi=\arg\max_\xi\sum_i\mathbf 1\big[N(\lfloor T_\xi\,p_i/r\rfloor)>2\big]$$

`scan_match` computes only the score at $\xi=0$ (the number of points on occupied cells, `hits`), with one hash lookup per point; with $N=3000$ points, that is about 3000 lookups per scan. It sets the correction $\Delta x$ to 0 (as the code comment says: the simulator has no drift to correct, and what is measured here is the cost).

**Output.** `map_export` converts $160\times160$ cells around the origin ($160\times0.2=32\,\text{m}$ square) into an `OccupancyGrid`: 100 (occupied) for counts above 2, −1 (unknown) where the tile does not exist; cells in an existing tile with a count of at most 2 are output as 0 (free), so a cell the lidar never hit is also shown as free when another cell in its tile was hit.

### The pose graph

**Keyframes.** `Keyframer` sends a keyframe when the distance from the previous keyframe $\sqrt{\Delta x^2+\Delta y^2}\ge$ `min_dist`. One lap is $2\pi R\approx62.8\,\text{m}$ long and `min_dist` is 1.0, so a lap has about 63 keyframes; `loop_every` is 40, so optimization is triggered about every 40 seconds (derived).

**The optimization problem.** Pose-graph optimization looks for the poses $x_i\in SE(2)$ that minimize the error over all relative-pose constraints:

$$\min_x\sum_{(i,j)}\big\|e_{ij}(x_i,x_j)\big\|^2_{\Omega_{ij}},\qquad e_{ij}=\log\big(z_{ij}^{-1}\,x_i^{-1}x_j\big)$$

where $z_{ij}$ is the measured relative pose and $\Omega_{ij}$ its information matrix. It is commonly solved with Gauss–Newton: each iteration solves the sparse linear system $H\,\Delta x=-b$ with $H=\sum J^\top\Omega J$, at a cost that grows with the number of poses, which is why it runs outside the lock and the problem is limited to the latest 400 poses. The example's `optimize` is a **placeholder**: it performs some meaningless trigonometry with `fw::parallel_for` and sleeps for 50 ms, to demonstrate that a long computation does not hold a resource's lock and that a block can use several threads; it does not solve the problem above.

**TF.** `tf_maker` converts the heading $\psi$ into a quaternion about the $z$ axis, $q=(0,0,\sin\frac\psi2,\cos\frac\psi2)$, of unit length ($\sin^2+\cos^2=1$).

### The mission

The battery's discrete model (one step every 500 ms):

$$L_{k+1}=\operatorname{clip}\big(L_k\pm r\cdot0.5,\;0,\;100\big)$$

It drains at $r=0.5$ per second (`drain_per_s`) and charges at $r=5$ per second (`charge_per_s`): draining from 100 to 20 takes 160 seconds, and charging from 20 to 95 about 15 seconds (derived, [`mission.yaml`](../../../examples/ekf_nav/config/mission.yaml)).

Every node of a behavior tree returns one of three states: `SUCCESS`, `FAILURE` or `RUNNING`. The structure of `mission`:

```text
Fallback
├─ ReactiveSequence ─ battery_ok(level ≥ 20), patrol
└─ dock ─ Sleep 1 s, Charge(until level ≥ 95)
```

`Sequence` succeeds only if all children succeed (failing at the first failure), and `Fallback` runs until the first success (succeeding at the first success); `Reactive` means re-evaluating from the first child on every tick. So while patrolling, every tick re-checks the charge; the moment it drops below 20, `battery_ok` fails, the patrol is interrupted, and `Fallback` moves on to `dock`. While `dock` runs, `Fallback` keeps ticking it without re-checking the charge, until it reaches 95. The threshold for starting to charge (20) differs from the threshold for stopping (95); this hysteresis keeps the robot from switching back and forth between patrolling and charging while the charge hovers around 20. `bat.level → mission.battery` and `mission.charging → bat.charging` are two `latest` connections forming a feedback cycle between the battery and the mission.

## 0.4 Deliberate simplifications in the example

The point of `ekf_nav` is to demonstrate the framework, not the best algorithms. The table below lists the simplifications, so that you know where to start when a real implementation is needed.

| Block | What the example does | The complete method |
|---|---|---|
| `Ekf` prediction | A diagonal covariance, dropping the off-diagonal terms of $F$ | $P^-=FPF^\top+Q$, with $F$ including the coupling of heading into position |
| `Ekf` wheel update | Borrows $P_{xx}$ as the velocity gain and does not update $P$ | Put $v$ in the state and covariance, with an ordinary Kalman update |
| `Ekf` correction | A fixed gain `corr_gain`, leaving $P$ unchanged | Treat the matching result as a measurement with its covariance, with a Kalman update |
| `GpsLocal` | An equirectangular projection about the mean of the first fixes, on a sphere of radius 6378137 m | A local ENU frame on the WGS84 ellipsoid |
| `scan_deskew` | One pose per scan, coordinate transformation only | Interpolate the pose by each point's sampling time, compensating for motion during the scan |
| `grid_update` | Counts hits, without updating free cells traversed by rays | Log-odds, updating free cells along the rays |
| `scan_match` | Computes only the score at $\xi=0$; the correction is always 0 | Search around $\xi$, or maximize with gradients |
| `optimize` | Placeholder computation and a 50 ms sleep | Pose-graph optimization (Gauss–Newton or Levenberg–Marquardt) |

None of these simplifications affect the framework's part: the behavior of ports, queues, cycles, resources and taps is the same after switching to complete algorithms.

---

Next: [1. Setting up the environment](01-setup.md)

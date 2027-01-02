// Compile-fail cases for FW_REGISTER_ALGORITHM; CMake builds each with -DCASE_<name>.

#include <map>

#include "fw/fw.hpp"

void two_in(const int&, const int&, int&) {}
void one_in(const int&, int&) {}
void double_in(const double&, int&) {}
void optional_in(fw::Optional<const int&>, int&) {}
void map_in(const std::map<int, int>&, int&) {}
void map_out(const int&, std::map<int, int>&) {}

struct SyncCases {
    void on_one(const int&) {}
    void on_two(const int&, const int&) {}
    void on_opt(fw::Optional<const int&>, fw::Optional<const int&>) {}
    void on_plain(const int&, const int&) {}
};

#if defined(CASE_on_sync_one_port)
FW_REGISTER_ALGORITHM_CLASS(SyncCases, ON_SYNC((("a", int)), &SyncCases::on_one));
#elif defined(CASE_sync_timeout_alone)
FW_REGISTER_ALGORITHM_CLASS(SyncCases, ON(("a", int, trigger), &SyncCases::on_one),
                            SYNC_TIMEOUT(std::chrono::seconds(1), &SyncCases::on_one));
#elif defined(CASE_sync_timeout_not_optional)
FW_REGISTER_ALGORITHM_CLASS(SyncCases, ON_SYNC((("a", int), ("b", int)), &SyncCases::on_two),
                            SYNC_TIMEOUT(std::chrono::seconds(1), &SyncCases::on_plain));
#elif defined(CASE_slop_and_exact)
FW_REGISTER_ALGORITHM_CLASS(SyncCases, ON_SYNC((("a", int), ("b", int)), &SyncCases::on_two),
                            OPTIONS(SYNC_EXACT, SYNC_SLOP(std::chrono::seconds(1))));
#elif defined(CASE_on_sync_slop_and_exact)
FW_REGISTER_ALGORITHM_CLASS(SyncCases, ON_SYNC((("a", int), ("b", int)), &SyncCases::on_two, SYNC_EXACT,
                                               SYNC_SLOP(std::chrono::seconds(1))));
#elif defined(CASE_on_sync_slop)
FW_REGISTER_ALGORITHM_CLASS(SyncCases, ON(("a", int, trigger), &SyncCases::on_one, SYNC_EXACT));
#elif defined(CASE_port_in_two_sync_groups)
FW_REGISTER_ALGORITHM_CLASS(SyncCases, ON_SYNC((("a", int), ("b", int)), &SyncCases::on_two),
                            ON_SYNC((("b", int), ("c", int)), &SyncCases::on_plain));
#elif defined(CASE_sync_timeout_of_which_group)
FW_REGISTER_ALGORITHM_CLASS(SyncCases, ON_SYNC((("a", int), ("b", int)), &SyncCases::on_two),
                            ON_SYNC((("c", int), ("d", int)), &SyncCases::on_plain), OPTIONS(SYNC_EXACT),
                            SYNC_TIMEOUT(std::chrono::seconds(1), &SyncCases::on_opt));
#endif

#if defined(CASE_two_triggers)
FW_REGISTER_ALGORITHM(two_in, INPUTS(("a", int, trigger), ("b", int, trigger)), OUTPUTS(("o", int)));
#elif defined(CASE_no_trigger)
FW_REGISTER_ALGORITHM(one_in, INPUTS(("a", int, latest)), OUTPUTS(("o", int)));
#elif defined(CASE_wrong_type)
FW_REGISTER_ALGORITHM(double_in, INPUTS(("a", int, trigger)), OUTPUTS(("o", int)));
#elif defined(CASE_optional_on_trigger)
FW_REGISTER_ALGORITHM(optional_in, INPUTS(("a", int, trigger)), OUTPUTS(("o", int)));
#elif defined(CASE_comma_in_input_type)
FW_REGISTER_ALGORITHM(map_in, INPUTS(("m", std::map<int, int>, trigger)), OUTPUTS(("o", int)));
#elif defined(CASE_comma_in_output_type)
FW_REGISTER_ALGORITHM(map_out, INPUTS(("a", int, trigger)), OUTPUTS(("m", std::map<int, int>)));
#elif defined(CASE_misspelled_option)
FW_REGISTER_ALGORITHM(one_in, INPUTS(("a", int, trigger, QUEU(1, drop_oldest))), OUTPUTS(("o", int)));
#elif defined(CASE_misspelled_policy)
FW_REGISTER_ALGORITHM(one_in, INPUTS(("a", int, triger)), OUTPUTS(("o", int)));
#elif defined(CASE_unknown_clause)
FW_REGISTER_ALGORITHM(one_in, INPUT(("a", int, trigger)), OUTPUTS(("o", int)));
#elif defined(CASE_unknown_block_option)
FW_REGISTER_ALGORITHM(one_in, INPUTS(("a", int, trigger)), OUTPUTS(("o", int)), OPTIONS(REENTRANT));
#elif defined(CASE_stream_on_input)
FW_REGISTER_ALGORITHM(one_in, INPUTS(("a", int, trigger, STREAM(10))), OUTPUTS(("o", int)));
#else
struct H {
    void on_a(const int&, int&) {}
    void on_a_p(const int&, const int&, int&) {}
    void on_b(const int&) {}
    void on_b_d(const int&, double&) {}
    void cfg() {}
};
struct Other {
    void f(const int&) {}
};
struct NoCall {};
#if defined(CASE_uses_unknown)
FW_REGISTER_ALGORITHM_CLASS(H, OUTPUTS(("o", int)), ON(("a", int, trigger), &H::on_a_p, USES("nope"), EMITS("o")),
                            ON(("b", int, trigger), &H::on_b));
#elif defined(CASE_uses_trigger_port)
FW_REGISTER_ALGORITHM_CLASS(H, OUTPUTS(("o", int)), ON(("a", int, trigger), &H::on_a_p, USES("b"), EMITS("o")),
                            ON(("b", int, trigger), &H::on_b));
#elif defined(CASE_emits_unknown)
FW_REGISTER_ALGORITHM_CLASS(H, OUTPUTS(("o", int)), ON(("a", int, trigger), &H::on_a, EMITS("o")),
                            ON(("b", int, trigger), &H::on_a, EMITS("x")));
#elif defined(CASE_latest_unused)
FW_REGISTER_ALGORITHM_CLASS(H, INPUTS(("p", int, latest)), OUTPUTS(("o", int)),
                            ON(("a", int, trigger), &H::on_a, EMITS("o")), ON(("b", int, trigger), &H::on_b));
#elif defined(CASE_output_not_emitted)
FW_REGISTER_ALGORITHM_CLASS(H, OUTPUTS(("o", int)), ON(("a", int, trigger), &H::on_b),
                            ON(("b", int, trigger), &H::on_b));
#elif defined(CASE_multi_with_trigger_inputs)
FW_REGISTER_ALGORITHM_CLASS(H, INPUTS(("c", int, trigger)), OUTPUTS(("o", int)),
                            ON(("a", int, trigger), &H::on_a, EMITS("o")), ON(("b", int, trigger), &H::on_b));
#elif defined(CASE_reentrant_multi)
FW_REGISTER_ALGORITHM_CLASS(H, OUTPUTS(("o", int)), ON(("a", int, trigger), &H::on_a, EMITS("o")),
                            ON(("b", int, trigger), &H::on_b), OPTIONS(FW_REENTRANT));
#elif defined(CASE_handler_param_type)
FW_REGISTER_ALGORITHM_CLASS(H, OUTPUTS(("o", int)), ON(("a", int, trigger), &H::on_b_d, EMITS("o")),
                            ON(("b", int, trigger), &H::on_b));
#elif defined(CASE_handler_other_class)
FW_REGISTER_ALGORITHM_CLASS(H, OUTPUTS(("o", int)), ON(("a", int, trigger), &H::on_a, EMITS("o")),
                            ON(("b", int, trigger), &Other::f));
#elif defined(CASE_lifecycle_emits)
FW_REGISTER_ALGORITHM_CLASS(H, OUTPUTS(("o", int)), ON(("a", int, trigger), &H::on_a, EMITS("o")),
                            ON_CONFIGURE(&H::cfg, EMITS("o")));
#elif defined(CASE_class_without_call_op)
FW_REGISTER_ALGORITHM_CLASS(NoCall, INPUTS(("a", int, trigger)));
#elif defined(CASE_unknown_handler_option)
FW_REGISTER_ALGORITHM_CLASS(H, OUTPUTS(("o", int)), ON(("a", int, trigger), &H::on_a, EMIT("o")),
                            ON(("b", int, trigger), &H::on_b));
#elif defined(CASE_init_on_trigger)
FW_REGISTER_ALGORITHM(one_in, INPUTS(("a", int, trigger, INIT(0))), OUTPUTS(("o", int)));
#elif defined(CASE_driver_params)
void drv(fw::DriverContext&) {}
FW_REGISTER_DRIVER(drv, OUTPUTS(("o", int)), PARAMS(int));
#elif defined(CASE_params_range_on_string)
struct P {
    std::string name;
};
FW_PARAMS(P, FIELD(name, RANGE(0, 1)))
static const auto& schema = fw::params_schema<P>();
#elif defined(CASE_hardware_default)
struct Hd {
    double r = 0;
};
FW_HARDWARE(Hd, FIELD(r, UNIT("m"), DEFAULT(0.1)))
static const auto& schema = fw::params_schema<Hd>();
#elif defined(CASE_hardware_no_unit)
struct Hn {
    double r = 0;
};
FW_HARDWARE(Hn, FIELD(r))
static const auto& schema = fw::params_schema<Hn>();
#elif defined(CASE_hardware_group)
struct Hg {
    double r = 0;
};
FW_HARDWARE(Hg, GROUP("g", FIELD(r, UNIT("m"))))
static const auto& schema = fw::params_schema<Hg>();
#elif defined(CASE_hardware_unit_on_bool)
struct Hb {
    bool b = false;
};
FW_HARDWARE(Hb, FIELD(b, UNIT("m")))
static const auto& schema = fw::params_schema<Hb>();
#elif defined(CASE_params_field_type)
struct P {
    std::map<int, int> m;
};
FW_PARAMS(P, FIELD(m))
static const auto& schema = fw::params_schema<P>();
#elif defined(CASE_plugin_hook_signature)
struct Pl {
    void on_configure() {}
};
FW_REGISTER_FS_PLUGIN(Pl, PREFIX("pl"), OUTPUTS(("o", int)), ON_CONFIGURE(&Pl::on_configure));
#elif defined(CASE_plugin_no_prefix)
struct Pl {
    void on_configure(fw::PluginContext&) {}
};
FW_REGISTER_FS_PLUGIN(Pl, OUTPUTS(("o", int)), ON_CONFIGURE(&Pl::on_configure));
#endif
#endif

// ---- call connections ----
struct Svc {
    struct Request {
        int x;
    };
    struct Response {
        int y;
    };
};
FW_REGISTER_TYPE(Svc::Request, "cf/Svc_Request")
FW_REGISTER_TYPE(Svc::Response, "cf/Svc_Response")
struct CallBlock {
    void on_a(const int&) {}
    void on_reply(const fw::Reply<Svc>&) {}
    void serve_bad(const Svc::Request&) {}
    void on_eos() {}
};
#if defined(CASE_calls_unused)
FW_REGISTER_ALGORITHM_CLASS(CallBlock, ON(("a", int, trigger), &CallBlock::on_a),
                            CALLS(("svc", Svc), &CallBlock::on_reply));
#elif defined(CASE_serve_signature)
FW_REGISTER_ALGORITHM_CLASS(CallBlock, SERVES(("svc", Svc), &CallBlock::serve_bad));
#elif defined(CASE_eos_uses_call)
FW_REGISTER_ALGORITHM_CLASS(CallBlock, ON(("a", int, trigger), &CallBlock::on_a, USES("svc")),
                            CALLS(("svc", Svc), &CallBlock::on_reply), ON_EOS(&CallBlock::on_eos, USES("svc")));
#elif defined(CASE_unknown_call_option)
FW_REGISTER_ALGORITHM_CLASS(CallBlock, ON(("a", int, trigger), &CallBlock::on_a, USES("svc")),
                            CALLS(("svc", Svc, RETRIES(3)), &CallBlock::on_reply));
#endif

// ---- type registration ----
#if defined(CASE_reserved_type_name)
struct Reserved {};
FW_REGISTER_TYPE(Reserved, "pkg/msg/Reserved")
#endif

// ---- COW types ----
#if defined(CASE_cow_member_missing) || defined(CASE_cow_member_order) || defined(CASE_cow_member_type)
struct CowGrid {
    double res;
    fw::TiledMap<int, int> tiles;
#if defined(CASE_cow_member_type)
    std::vector<int> cells;
#endif
};
#if defined(CASE_cow_member_missing)
FW_COW_TYPE(CowGrid, tiles);
#elif defined(CASE_cow_member_order)
FW_COW_TYPE(CowGrid, tiles, res);
#else
FW_COW_TYPE(CowGrid, res, tiles, cells);
#endif
#endif
#if defined(CASE_cow_member_pointer)
struct PtrGrid {
    double res;
    double* scratch;  // trivially copyable, but every version would share what it points to
    fw::TiledMap<int, int> tiles;
};
FW_COW_TYPE(PtrGrid, res, scratch, tiles);
#endif

// ---- tile types ----
#if defined(CASE_tile_mutable_shared_ptr) || defined(CASE_tile_undeclared) || defined(CASE_tile_member_missing)
struct Preintegrated {
    double bias = 0;
    void set_new_bias(double b) { bias = b; }
};
#endif
#if defined(CASE_tile_mutable_shared_ptr)
namespace slam {
struct KeyFrameTile {
    double bias;
    std::shared_ptr<Preintegrated> preint;  // set_new_bias through it would change every older version
};
FW_TILE_TYPE(KeyFrameTile, bias, preint);
}  // namespace slam
#elif defined(CASE_tile_undeclared)
struct KeyFrameTile {
    double bias;
    std::shared_ptr<const Preintegrated> preint;
};
fw::TiledMap<int, KeyFrameTile> keyframes;
#elif defined(CASE_tile_member_missing)
struct KeyFrameTile {
    double bias;
    std::shared_ptr<const Preintegrated> preint;
};
FW_TILE_TYPE(KeyFrameTile, bias);
#elif defined(CASE_tile_raw_pointer)
fw::TiledMap<int, int*> pointers;
#endif

// ---- file resources ----
#if defined(CASE_file_write)
void fwrite_(const int&, fw::File&) {}
FW_REGISTER_ALGORITHM(fwrite_, INPUTS(("x", int, trigger)), RESOURCES(("db", fw::File, write)));
#elif defined(CASE_shared_read_write)
struct RwGrid {};
FW_REGISTER_TYPE(RwGrid, "cf/RwGrid")
void rw_(const int&, fw::Write<RwGrid>) {}
FW_REGISTER_ALGORITHM(rw_, INPUTS(("x", int, trigger)), RESOURCES(("g", RwGrid, read_write)));
#elif defined(CASE_file_param_type)
void fparam_(const int&, const fw::File&) {}
FW_REGISTER_ALGORITHM(fparam_, INPUTS(("x", int, trigger)), RESOURCES(("db", fw::File, read_write)));
#endif

// ---- BT algorithms ----
fw::bt::Status bt_one(const int&, int&) { return fw::bt::Status::SUCCESS; }
fw::bt::Status bt_cond(const int&) { return fw::bt::Status::SUCCESS; }
void bt_void(const int&, int&) {}
struct BtNoCopy {
    BtNoCopy() = default;
    BtNoCopy(const BtNoCopy&) = delete;
};
FW_REGISTER_TYPE(BtNoCopy, "cf/BtNoCopy")
struct BtRes {};
FW_REGISTER_TYPE(BtRes, "cf/BtRes")
struct BtC {
    fw::bt::Status tick(const int&) { return fw::bt::Status::SUCCESS; }
    fw::bt::Status tick_out(int&) { return fw::bt::Status::SUCCESS; }
    void tick_void(const int&) {}
    fw::bt::Status start(const int&) { return fw::bt::Status::RUNNING; }
    fw::bt::Status running(const int&) { return fw::bt::Status::RUNNING; }
    void halted() {}
    fw::bt::Status halted_status() { return fw::bt::Status::SUCCESS; }
    void halted_uses(const int&) {}
    fw::bt::Status tick_inout(fw::InOut<int>&) { return fw::bt::Status::SUCCESS; }
    fw::bt::Status tick_ref(int&) { return fw::bt::Status::SUCCESS; }
    fw::bt::Status tick_nocopy(fw::InOut<BtNoCopy>&) { return fw::bt::Status::SUCCESS; }
    fw::bt::Status tick_wres(fw::Write<BtRes>) { return fw::bt::Status::SUCCESS; }
    fw::bt::Status tick_opt(fw::Optional<const int&>) { return fw::bt::Status::SUCCESS; }
    void cfg_inout(fw::InOut<int>&) {}
    void on_a(const int&) {}
};
#if defined(CASE_bt_trigger_input)
FW_REGISTER_BT_ACTION(bt_one, INPUTS(("a", int, trigger)), OUTPUTS(("o", int)));
#elif defined(CASE_bt_on_clause)
FW_REGISTER_BT_ACTION_CLASS(BtC, ON(("a", int, trigger), &BtC::on_a), ON_TICK(&BtC::tick, USES("a")));
#elif defined(CASE_bt_period)
FW_REGISTER_BT_ACTION(bt_one, INPUTS(("a", int, latest)), OUTPUTS(("o", int)), PERIOD(std::chrono::seconds(1)));
#elif defined(CASE_bt_reentrant)
FW_REGISTER_BT_ACTION(bt_one, INPUTS(("a", int, latest)), OUTPUTS(("o", int)), OPTIONS(FW_REENTRANT));
#elif defined(CASE_bt_return_void)
FW_REGISTER_BT_ACTION(bt_void, INPUTS(("a", int, latest)), OUTPUTS(("o", int)));
#elif defined(CASE_bt_tick_return_void)
FW_REGISTER_BT_ACTION_CLASS(BtC, INPUTS(("a", int, latest)), ON_TICK(&BtC::tick_void, USES("a")));
#elif defined(CASE_bt_halted_returns_status)
FW_REGISTER_BT_ACTION_CLASS(BtC, INPUTS(("a", int, latest)), ON_START(&BtC::start, USES("a")),
                            ON_RUNNING(&BtC::running, USES("a")), ON_HALTED(&BtC::halted_status));
#elif defined(CASE_bt_halted_uses)
FW_REGISTER_BT_ACTION_CLASS(BtC, INPUTS(("a", int, latest)), ON_START(&BtC::start, USES("a")),
                            ON_RUNNING(&BtC::running, USES("a")), ON_HALTED(&BtC::halted_uses, USES("a")));
#elif defined(CASE_bt_stateful_incomplete)
FW_REGISTER_BT_ACTION_CLASS(BtC, INPUTS(("a", int, latest)), ON_START(&BtC::start, USES("a")),
                            ON_RUNNING(&BtC::running, USES("a")));
#elif defined(CASE_bt_tick_and_start)
FW_REGISTER_BT_ACTION_CLASS(BtC, INPUTS(("a", int, latest)), ON_TICK(&BtC::tick, USES("a")),
                            ON_START(&BtC::start, USES("a")), ON_RUNNING(&BtC::running, USES("a")),
                            ON_HALTED(&BtC::halted));
#elif defined(CASE_bt_class_no_handler)
FW_REGISTER_BT_ACTION_CLASS(BtC, INPUTS(("a", int, latest)));
#elif defined(CASE_bt_condition_output)
FW_REGISTER_BT_CONDITION(bt_one, INPUTS(("a", int, latest)), OUTPUTS(("o", int)));
#elif defined(CASE_bt_condition_write_resource)
FW_REGISTER_BT_CONDITION_CLASS(BtC, RESOURCES(("r", BtRes, write)), ON_TICK(&BtC::tick_wres, USES("r")));
#elif defined(CASE_bt_condition_inout)
FW_REGISTER_BT_CONDITION_CLASS(BtC, INPUTS(("a", int, inout)), ON_TICK(&BtC::tick_inout, USES("a")));
#elif defined(CASE_bt_condition_start)
FW_REGISTER_BT_CONDITION_CLASS(BtC, INPUTS(("a", int, latest)), ON_START(&BtC::start, USES("a")),
                               ON_RUNNING(&BtC::running, USES("a")), ON_HALTED(&BtC::halted));
#elif defined(CASE_bt_reserved_name)
FW_REGISTER_BT_CONDITION(bt_cond, INPUTS(("name", int, latest)));
#elif defined(CASE_bt_inout_wrong_param)
FW_REGISTER_BT_ACTION_CLASS(BtC, INPUTS(("a", int, inout)), ON_TICK(&BtC::tick_ref, USES("a")));
#elif defined(CASE_bt_inout_on_latest)
FW_REGISTER_BT_ACTION_CLASS(BtC, INPUTS(("a", int, latest)), ON_TICK(&BtC::tick_inout, USES("a")));
#elif defined(CASE_bt_inout_not_copyable)
FW_REGISTER_BT_ACTION_CLASS(BtC, INPUTS(("a", BtNoCopy, inout)), ON_TICK(&BtC::tick_nocopy, USES("a")));
#elif defined(CASE_bt_lifecycle_inout)
FW_REGISTER_BT_ACTION_CLASS(BtC, INPUTS(("a", int, inout)), ON_TICK(&BtC::tick_inout, USES("a")),
                            ON_CONFIGURE(&BtC::cfg_inout, USES("a")));
#elif defined(CASE_bt_on_tick_in_algorithm)
FW_REGISTER_ALGORITHM_CLASS(BtC, ON(("a", int, trigger), &BtC::on_a), ON_TICK(&BtC::tick, USES("a")));
#elif defined(CASE_inout_in_algorithm)
void alg_inout(const int&, fw::InOut<int>&) {}
FW_REGISTER_ALGORITHM(alg_inout, INPUTS(("t", int, trigger), ("a", int, inout)));
#elif defined(CASE_bt_latest_unused)
FW_REGISTER_BT_ACTION_CLASS(BtC, INPUTS(("a", int, latest), ("b", int, latest)), ON_TICK(&BtC::tick, USES("a")));
#elif defined(CASE_enum_not_scoped)
enum PlainEnum { PA, PB };
FW_ENUM(PlainEnum, "cf/PlainEnum", PA, PB)
#endif

// Actuators: an algorithm class with SAFE_STOP
struct EffCases {
    void on_cmd(const int&) {}
    void on_cmd_out(const int&, fw::Optional<int>&) {}
    void on_latest(const int&) {}
    bool on_estop(const bool& e) { return e; }
    void estop_void(const bool&) {}
    void stop(fw::StopReason) {}
    void stop_out(fw::StopReason, fw::Optional<int>&) {}
    void stop_plain() {}
    void stop_latest(fw::StopReason, const int&) {}
    void on_period() {}
    void on_end() {}
    void operator()(const int&) {}
};

#if defined(CASE_actuator_emergency_without_safe_stop)
FW_REGISTER_ALGORITHM_CLASS(EffCases, ON(("a", int, trigger), &EffCases::on_cmd),
                            ON_EMERGENCY(("e", bool, trigger), &EffCases::on_estop));
#elif defined(CASE_actuator_watchdog_without_safe_stop)
FW_REGISTER_ALGORITHM_CLASS(EffCases, ON(("a", int, trigger), &EffCases::on_cmd),
                            WATCHDOG("a", std::chrono::milliseconds(100)));
#elif defined(CASE_actuator_on_eos)
FW_REGISTER_ALGORITHM_CLASS(EffCases, ON(("a", int, trigger), &EffCases::on_cmd), ON_EOS(&EffCases::on_end),
                            SAFE_STOP(&EffCases::stop));
#elif defined(CASE_actuator_two_safe_stops)
FW_REGISTER_ALGORITHM_CLASS(EffCases, ON(("a", int, trigger), &EffCases::on_cmd), SAFE_STOP(&EffCases::stop),
                            SAFE_STOP(&EffCases::stop));
#elif defined(CASE_safe_stop_emits_unknown)
FW_REGISTER_ALGORITHM_CLASS(EffCases, OUTPUTS(("o", int)), ON(("a", int, trigger), &EffCases::on_cmd_out, EMITS("o")),
                            SAFE_STOP(&EffCases::stop_out, EMITS("x")));
#elif defined(CASE_emergency_emits)
FW_REGISTER_ALGORITHM_CLASS(EffCases, OUTPUTS(("o", int)), ON(("a", int, trigger), &EffCases::on_cmd_out, EMITS("o")),
                            ON_EMERGENCY(("e", bool, trigger), &EffCases::on_estop, EMITS("o")),
                            SAFE_STOP(&EffCases::stop_out, EMITS("o")));
#elif defined(CASE_emergency_returns_void)
FW_REGISTER_ALGORITHM_CLASS(EffCases, ON(("a", int, trigger), &EffCases::on_cmd),
                            ON_EMERGENCY(("e", bool, trigger), &EffCases::estop_void), SAFE_STOP(&EffCases::stop));
#elif defined(CASE_safe_stop_signature)
FW_REGISTER_ALGORITHM_CLASS(EffCases, ON(("a", int, trigger), &EffCases::on_cmd), SAFE_STOP(&EffCases::stop_plain));
#elif defined(CASE_safe_stop_uses_not_optional)
FW_REGISTER_ALGORITHM_CLASS(EffCases, INPUTS(("l", int, latest)), ON(("a", int, trigger), &EffCases::on_cmd, USES("l")),
                            SAFE_STOP(&EffCases::stop_latest, USES("l")));
#elif defined(CASE_watchdog_latest)
FW_REGISTER_ALGORITHM_CLASS(EffCases, INPUTS(("l", int, latest)), ON(("a", int, trigger), &EffCases::on_cmd, USES("l")),
                            SAFE_STOP(&EffCases::stop), WATCHDOG("l", std::chrono::milliseconds(100)));
#elif defined(CASE_watchdog_unknown)
FW_REGISTER_ALGORITHM_CLASS(EffCases, ON(("a", int, trigger), &EffCases::on_cmd), SAFE_STOP(&EffCases::stop),
                            WATCHDOG("b", std::chrono::milliseconds(100)));
#endif

// Devices
struct DevCases {
    void read(fw::ReadContext&) {}
    void read_plain() {}
    void write(const int&) {}
    void write_out(const int&, int&) {}
    void stop(fw::StopReason) {}
};
void dev_fn(const int&) {}
#if defined(CASE_device_trigger_input)
FW_REGISTER_DEVICE(DevCases, INPUTS(("a", int, trigger)), ON(("b", int, trigger), &DevCases::write));
#elif defined(CASE_device_no_handlers)
FW_REGISTER_DEVICE(DevCases, INPUTS(("p", int, latest)));
#elif defined(CASE_device_outputs_without_read)
FW_REGISTER_DEVICE(DevCases, OUTPUTS(("o", int)), ON(("b", int, trigger), &DevCases::write));
#elif defined(CASE_device_safe_stop)
FW_REGISTER_DEVICE(DevCases, ON(("b", int, trigger), &DevCases::write), SAFE_STOP(&DevCases::stop));
#elif defined(CASE_device_read_no_context)
FW_REGISTER_DEVICE(DevCases, OUTPUTS(("o", int)), ON_READ(&DevCases::read_plain));
#elif defined(CASE_device_on_emits)
FW_REGISTER_DEVICE(DevCases, OUTPUTS(("o", int)), ON_READ(&DevCases::read),
                   ON(("b", int, trigger), &DevCases::write_out, EMITS("o")));
#elif defined(CASE_device_period_without_read)
FW_REGISTER_DEVICE(DevCases, ON(("b", int, trigger), &DevCases::write), PERIOD(std::chrono::milliseconds(10)));
#elif defined(CASE_device_resources)
FW_REGISTER_DEVICE(DevCases, RESOURCES(("r", int, write)), ON(("b", int, trigger), &DevCases::write));
#elif defined(CASE_on_read_in_algorithm)
FW_REGISTER_ALGORITHM_CLASS(DevCases, INPUTS(("x", int, trigger)), ON_READ(&DevCases::read));
#endif

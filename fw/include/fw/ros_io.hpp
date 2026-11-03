#pragma once

// ROS boundary blocks (§4.7, §4.12): fixed-port templates bound to external ROS topics in the graph.
//
//   FW_REGISTER_ROS_INPUT(velodyne_in, OUTPUTS(("points", sensor_msgs::msg::PointCloud2)));
//   FW_REGISTER_ROS_OUTPUT(odom_out, INPUTS(("odom", nav_msgs::msg::Odometry, trigger)));
//   FW_REGISTER_TF_OUTPUT(tf_pub, INPUTS(("odom", geometry_msgs::msg::TransformStamped, trigger)));
//
//   g.add("lidar", "velodyne_in").block("lidar").ros["points"] = {"/velodyne_points"};
//   g.add("out", "odom_out").block("out").ros["odom"] = {"/odom", fw::RosStamp::message};
//
// The topic names, the stamp conversion (§4.3) and the QoS are set per port in the graph; the port types are
// fixed at registration so that connections are type-checked. Port types need a .msg form (§4.5); ROS output
// ports are written with trigger like any input port.

#include <type_traits>
#include <utility>

#include "fw/descriptor.hpp"
#include "fw/register.hpp"

namespace fw::detail {

template <class L> struct all_wire;
template <class... P>
struct all_wire<tlist<P...>> : std::bool_constant<(has_wire_type<typename P::type>::value && ...)> {};

template <class L> struct all_trigger;
template <class... P>
struct all_trigger<tlist<P...>> : std::bool_constant<(std::is_same_v<typename P::policy, trigger_t> && ...)> {};

template <class... Cs>
BlockDescriptor build_ros_input(const char* name, const Cs&... cs) {
    static_assert(sizeof...(Cs) == 1 && count_inst<OutputsClause, Cs...> == 1,
                  "fw: a ROS input takes exactly one OUTPUTS clause; its topics are bound in the graph (§4.7)");
    auto outs = get_clause<OutputsClause>(cs...);
    using OutputList = typename ports_of<decltype(outs)>::type;
    static_assert(names_unique<OutputList>::value, "fw: output port names must be unique within a block");
    static_assert(all_wire<OutputList>::value,
                  "fw: ROS input ports carry ROS topics, so their types need a .msg form (a .msg type, or "
                  "FW_REGISTER_TYPE with one, see section 4.5)");
    BlockDescriptor d;
    d.name = name;
    d.kind = BlockKind::ros_input;
    d.outputs = out_descs(outs.ports, std::make_index_sequence<tlen<OutputList>::value>{});
    return d;
}

template <class... Cs>
BlockDescriptor build_ros_output(const char* name, const Cs&... cs) {
    static_assert(sizeof...(Cs) == 1 && count_inst<InputsClause, Cs...> == 1,
                  "fw: a ROS output takes exactly one INPUTS clause; its topics are bound in the graph (§4.12)");
    auto ins = get_clause<InputsClause>(cs...);
    using InputList = typename ports_of<decltype(ins)>::type;
    static_assert(names_unique<InputList>::value, "fw: input port names must be unique within a block");
    static_assert(all_wire<InputList>::value,
                  "fw: ROS output ports carry ROS topics, so their types need a .msg form (a .msg type, or "
                  "FW_REGISTER_TYPE with one, see section 4.5)");
    static_assert(all_trigger<InputList>::value,
                  "fw: ROS output ports publish every message they receive; latest and sync do not apply (§4.12)");
    BlockDescriptor d;
    d.name = name;
    d.kind = BlockKind::ros_output;
    d.inputs = in_descs(ins.ports, std::make_index_sequence<tlen<InputList>::value>{});
    return d;
}

inline BlockDescriptor as_tf_output(BlockDescriptor d) {
    d.tf_output = true;
    return d;
}

}  // namespace fw::detail

#define FW_REGISTER_ROS_INPUT(name, ...) \
    FW_DETAIL_REGISTER(::fw::detail::build_ros_input(#name FW_DETAIL_CLAUSES(__VA_ARGS__)))

#define FW_REGISTER_ROS_OUTPUT(name, ...) \
    FW_DETAIL_REGISTER(::fw::detail::build_ros_output(#name FW_DETAIL_CLAUSES(__VA_ARGS__)))

// TF output (§4.12): ports of geometry_msgs/msg/TransformStamped or tf2_msgs/msg/TFMessage, published on /tf, or on
// /tf_static for ports marked static_ in the graph
#define FW_REGISTER_TF_OUTPUT(name, ...) \
    FW_DETAIL_REGISTER(::fw::detail::as_tf_output(::fw::detail::build_ros_output(#name FW_DETAIL_CLAUSES(__VA_ARGS__))))

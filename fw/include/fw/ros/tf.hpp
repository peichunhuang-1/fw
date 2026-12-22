#pragma once

// TF: fw::TfBuffer and the built-in blocks of library fw_tf
//
//   tf_in      ROS input: outputs "tf" and "tf_static" (tf2_msgs/msg/TFMessage) from /tf and /tf_static
//   tf_buffer  algorithm: inputs "tf" and "tf_static", output "buffer" (fw::TfBuffer), read with latest
//
//   g.add("tf", "tf_in").add("tfb", "tf_buffer");
//   g.connect("tf.tf", "tfb.tf").connect("tf.tf_static", "tfb.tf_static").connect("tfb.buffer", "loc.tf");
//
// On replay an mcap driver's TFMessage ports take the place of tf_in. fw::TfBuffer is an in-process type, so
// each box that needs it runs its own tf_buffer.

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <geometry_msgs/msg/transform_stamped.hpp>
#include <tf2_msgs/msg/tf_message.hpp>

#include "fw/time.hpp"
#include "fw/type_id.hpp"

namespace fw {

// An immutable TF tree with a time history per parent -> child edge. Each update returns a new value that shares
// all unchanged history with the old one (only the last block of an edge's history is copied), so passing it
// downstream costs a pointer and a reader always sees one consistent tree.
class TfBuffer {
public:
    struct Lookup {
        bool ok = false;
        std::string error;                               // why the lookup failed
        geometry_msgs::msg::TransformStamped transform;  // header.frame_id = target, child_frame_id = source
        explicit operator bool() const { return ok; }
    };

    explicit TfBuffer(Duration cache = std::chrono::seconds(10));

    // The transform of `source` in `target` at `time` (tf2's lookupTransform(target, source, time)): it maps data
    // in the source frame into the target frame. time 0: the latest time every dynamic edge on the path has data.
    // Between samples the translation is interpolated linearly and the rotation by slerp; outside them it fails.
    Lookup lookup(const std::string& target, const std::string& source, Time time) const;

    // A new buffer with the transforms added. Static transforms have no history (the latest one holds at every
    // time); a child that gets a new parent starts a new history.
    TfBuffer with(const std::vector<geometry_msgs::msg::TransformStamped>& transforms, bool is_static) const;

    std::vector<std::string> frames() const;
    Duration cache() const { return cache_; }

private:
    struct Sample {
        std::int64_t ns;
        double t[3];
        double q[4];  // x, y, z, w
    };
    using Chunk = std::vector<Sample>;  // sorted by time
    struct Edge {
        std::string parent;
        bool is_static = false;
        std::vector<std::shared_ptr<const Chunk>> chunks;  // sorted, consecutive
    };
    using Edges = std::map<std::string, std::shared_ptr<const Edge>>;  // by child frame

    static bool sample_at(const Edge& e, std::int64_t ns, Sample& out, std::string& error, const std::string& child);
    static std::int64_t newest(const Edge& e);

    Duration cache_;
    std::shared_ptr<const Edges> edges_;
};

}  // namespace fw

FW_REGISTER_TYPE(fw::TfBuffer, "fw/TfBuffer")

#pragma once

#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "fw/descriptor.hpp"

namespace fw {

// Global registry (§4.1). Lives in libfw_core, so every dlopen'ed .so shares one instance.
// Registration happens during static initialization and therefore never throws: duplicate names,
// ABI mismatches etc. are recorded in errors() for the loader to report.
class Registry {
public:
    static Registry& instance();

    bool add(BlockDescriptor desc);
    // A problem found while registering (e.g. a FW_PARAMS structure that names a key twice)
    void add_error(std::string error);

    // nullptr when not found
    const BlockDescriptor* find(const std::string& name) const;

    // Filesystem plugins (§4.8). A source factory makes a plugin for the port it feeds (built-in config://: its output
    // has the parameter type of that port); its descriptors are kept here, one per port type.
    using SourceFactory = BlockDescriptor (*)(const InputPortDesc& target, std::string& error);
    void add_source_factory(const std::string& prefix, SourceFactory make);
    // The plugin of a prefix for a port (null with `error` set: unknown prefix, or the factory refused the port)
    const BlockDescriptor* plugin(const std::string& prefix, const InputPortDesc& target, std::string& error);
    // A writer factory makes a plugin for the type written into it (built-in out:// and state://, §4.8): one per type,
    // kept here. A prefix may have a source factory and a writer factory that make the same descriptor (state://).
    // source: the output written from (null for a WriteFile<T> call); the factory refuses a type it cannot write. A
    // variant names the descriptor apart from the source factory's (config:// with a proposal port: "config:<type>+propose")
    using WriterFactory = BlockDescriptor (*)(TypeId type, const OutputPortDesc* source, std::string& error);
    void add_writer_factory(const std::string& prefix, WriterFactory make, std::string variant = {});
    // The plugin of a prefix that a connection writes `type` into (§4.8); null with `error` set when there is none
    const BlockDescriptor* writer_plugin(const std::string& prefix, TypeId type, std::string& error,
                                         const OutputPortDesc* source = nullptr);
    bool writer_factory(const std::string& prefix) const;  // made per type
    std::vector<std::string> prefixes() const;

    // The node of a shared resource of this type (§4.4): its version output, and the value's type (from a resource
    // port that uses it). One per type.
    const BlockDescriptor* resource_block(const ResourcePortDesc& port);
    std::vector<std::string> names() const;
    std::vector<std::string> errors() const;

    // FW_ENUM types (§4.13). The same type registered again (another .so) must list the same names and values.
    void add_enum(EnumDesc desc);
    const EnumDesc* find_enum(TypeId type) const;  // nullptr when the type is no FW_ENUM
    std::vector<TypeId> enum_types() const;

private:
    mutable std::mutex mu_;
    std::deque<BlockDescriptor> blocks_;  // deque: add() does not invalidate pointers returned by find()
    std::deque<EnumDesc> enums_;
    std::vector<std::string> errors_;
    std::vector<std::pair<std::string, SourceFactory>> factories_;
    struct Writer {
        std::string prefix;
        WriterFactory make;
        std::string variant;
    };
    std::vector<Writer> writer_factories_;
};

// Empty when a descriptor matches this framework's (libfw_core) ABI, else how it differs
std::string abi_mismatch(const AbiTag& tag);

// The message types a simulated world sends (sim-protocol.md), as an output port of that type ("out"): a block that
// exists only in the world has its ports from them. fw_ros adds the types of the protocol's sensor kinds.
void add_world_type(OutputPortDesc port);
const OutputPortDesc* world_type(const std::string& type);

}  // namespace fw

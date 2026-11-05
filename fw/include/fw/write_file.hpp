#pragma once

// Write confirmation (§4.8): a block calls a writer plugin's SERVES port to write a value and gets the answer once
// it is on disk (written and fsync'ed), or failed.
//
//   CALLS(("save", fw::WriteFile<TsdfMap>, TIMEOUT(30s)), &MapSaver::on_saved)
//   ctx.call("save", fw::WriteFile<TsdfMap>::Request{map});          // in a handler that USES "save"
//   void MapSaver::on_saved(const fw::Reply<fw::WriteFile<TsdfMap>>& r) { if (r.ok()) use(r.response().path); }
//
// A writer plugin serves it: SERVES(("save", fw::WriteFile<T>), &Cls::on_save) with
// void on_save(fw::PluginContext&, const fw::WriteFile<T>::Request& req, fw::Responder<fw::WriteFile<T>> res),
// reading req.value(). The request keeps the value behind a shared pointer with its serialization, so built-in
// writers that are made per type at load time (out://) can write it without knowing T.

#include <memory>
#include <string>
#include <type_traits>

#include "fw/descriptor.hpp"
#include "fw/detail/wire_codec.hpp"
#include "fw/type_id.hpp"

namespace fw {

// The type-independent part of a write request
struct WriteFileData {
    std::shared_ptr<const void> payload;  // the value
    TypeId type;                          // its type
    TypeId wire;                          // its .msg form ("pkg/msg/Type"); empty for an in-process type
    const WireCodec* codec = nullptr;     // its .msg serialization; null for an in-process type or without ROS 2
};

template <class T>
struct WriteFileRequest : WriteFileData {  // no members of its own: it is a WriteFileData
    WriteFileRequest() = default;
    WriteFileRequest(T v) {  // NOLINT: built from the value, as ctx.call("save", fw::WriteFile<T>::Request{v})
        payload = std::make_shared<const T>(std::move(v));
        type = type_id<T>();
        wire = type_info<T>().wire;
        codec = detail::codec_for<T>();
    }
    const T& value() const { return *static_cast<const T*>(payload.get()); }
};

struct WriteFileResponse {
    std::string path;  // the file written
};

template <class T>
struct WriteFile {
    using Request = WriteFileRequest<T>;
    using Response = WriteFileResponse;
};

namespace detail {
// Type IDs of WriteFile<T>'s request: one per T, kept for the process
const std::string& write_file_request_id(TypeId value_type);
}  // namespace detail

template <class T>
struct TypeName<WriteFileRequest<T>> {
    static constexpr bool registered = true;
    static TypeId id() { return detail::write_file_request_id(type_id<T>()); }
};

}  // namespace fw

FW_REGISTER_TYPE(fw::WriteFileResponse, "fw/WriteFileResponse")

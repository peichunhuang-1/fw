#pragma once

// Shared resources (§4.4 fw::Shared<T>): state several blocks of one box read and write in place. The box owns it;
// blocks declare a resource port and the graph connects the box's resource to it. The framework takes the lock
// before the handler runs and releases it when it returns: the handler gets
//
//   RESOURCES(("map", VoxelGrid, read))                 ->  fw::Read<VoxelGrid>    (const access)
//   RESOURCES(("map", VoxelGrid, write))                ->  fw::Write<VoxelGrid>   (in place)
//   RESOURCES(("map", VoxelGrid, read, NONBLOCKING))    ->  fw::Optional<fw::Read<VoxelGrid>>: empty when a writer
//                                                           holds it (the handler does not wait)
//
// Keep no pointer or reference into the resource after the handler returns: the lock is gone then.

#include <cstdint>

#include "fw/type_id.hpp"

namespace fw {

template <class T>
class Read {
public:
    explicit Read(const T* p) : p_(p) {}
    const T& operator*() const { return *p_; }
    const T* operator->() const { return p_; }

private:
    const T* p_;
};

template <class T>
class Write {
public:
    explicit Write(T* p) : p_(p) {}
    T& operator*() const { return *p_; }
    T* operator->() const { return p_; }

private:
    T* p_;
};

// What a resource's version port sends after each write (§4.4): a number that grows with every write
struct ResourceVersion {
    std::uint64_t version = 0;
};

}  // namespace fw

FW_REGISTER_TYPE(fw::ResourceVersion, "fw/ResourceVersion")

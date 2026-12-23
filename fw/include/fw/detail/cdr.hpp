#pragma once

// Writes and reads a ROS message the way ROS 2 sends it (CDR: XCDR1, little endian), from its introspection type
// support. What there is to do for a type is worked out once; Cyclone DDS's rmw_serialize works it out again for every
// message, which takes 10 us and 266 allocations for an Imu that is written in 13 ns.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <rosidl_typesupport_introspection_cpp/field_types.hpp>
#include <rosidl_typesupport_introspection_cpp/message_introspection.hpp>

namespace fw::detail {

class CdrFormat {
public:
    using Members = rosidl_typesupport_introspection_cpp::MessageMembers;

    // null: the type has a field that is left to the RMW (a wstring, a long double)
    static std::unique_ptr<const CdrFormat> of(const Members& type) {
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        std::unique_ptr<CdrFormat> f(new CdrFormat);
        if (f->add(type, 0)) return f;
#endif
        return nullptr;
    }

    // Of the whole message, its encapsulation header included
    std::size_t size(const void* msg) const { return kHead + all<false>(bytes_of(msg), nullptr, 0); }
    void write(const void* msg, std::uint8_t* to) const {
        static constexpr std::uint8_t little_endian[kHead] = {0, 1, 0, 0};
        std::memcpy(to, little_endian, kHead);
        all<true>(bytes_of(msg), to + kHead, 0);
    }
    // Into a message that is new. False: these bytes are no such message, or one in big endian; what is in msg then is
    // of no use
    bool read(const std::uint8_t* from, std::size_t size, void* msg) const {
        if (size < kHead || from[0] != 0 || from[1] != 1) return false;
        Input in{from + kHead, size - kHead};
        return get_all(in, static_cast<std::uint8_t*>(msg));
    }
    // Where write() puts a number that lies `offset` bytes into the message
    std::size_t position(const void* msg, std::size_t offset) const {
        std::size_t at = 0;
        for (const Step& s : steps_) {
            if (s.kind == Step::numbers && s.offset <= offset && offset < s.offset + s.bytes)
                return kHead + aligned(at, s.align) + (offset - s.offset);
            at = one<false>(s, bytes_of(msg), nullptr, at);
        }
        throw std::logic_error("fw: the message has no number there");
    }

private:
    using Member = rosidl_typesupport_introspection_cpp::MessageMember;
    static constexpr std::size_t kHead = 4;  // the encapsulation header; alignment counts from behind it

    struct Step {
        enum Kind {
            numbers,       // a run of them that lies in the message as in CDR
            text,          // a std::string
            number_list,   // a list whose elements lie in memory as in CDR
            bool_list,     // a std::vector<bool>
            text_list,     // a list of std::string
            message_list,  // a list of messages, one after the other
        } kind;
        std::size_t offset;                          // in the message
        std::size_t bytes = 0;                       // numbers: of the run; a list: of one element, in memory
        std::size_t align = 1;                       // numbers and number_list
        const Member* list = nullptr;                // how to reach a list's elements
        bool counted = false;                        // a sequence says its length first; an array does not
        bool byte_vector = false;                    // number_list: a std::vector<std::uint8_t>
        std::unique_ptr<const CdrFormat> element{};  // message_list
    };

    static const std::uint8_t* bytes_of(const void* msg) { return static_cast<const std::uint8_t*>(msg); }
    static std::size_t aligned(std::size_t at, std::size_t align) { return (at + align - 1) & ~(align - 1); }

    // ---- what there is to do, worked out from the type ----

    static std::size_t width(std::uint8_t type) {  // a number's; 0: it is not one, or not one fw writes
        using namespace rosidl_typesupport_introspection_cpp;
        switch (type) {
            case ROS_TYPE_BOOLEAN:
            case ROS_TYPE_OCTET:
            case ROS_TYPE_CHAR:
            case ROS_TYPE_UINT8:
            case ROS_TYPE_INT8: return 1;
            case ROS_TYPE_UINT16:
            case ROS_TYPE_INT16: return 2;
            case ROS_TYPE_UINT32:
            case ROS_TYPE_INT32:
            case ROS_TYPE_FLOAT: return 4;
            case ROS_TYPE_UINT64:
            case ROS_TYPE_INT64:
            case ROS_TYPE_DOUBLE: return 8;
            default: return 0;
        }
    }

    bool add(const Members& type, std::size_t base) {
        for (std::uint32_t i = 0; i < type.member_count_; ++i)
            if (!add(type.members_[i], base + type.members_[i].offset_)) return false;
        return true;
    }

    bool add(const Member& m, std::size_t offset) {
        using namespace rosidl_typesupport_introspection_cpp;
        const std::size_t number = width(m.type_id_);
        const auto* message = m.type_id_ == ROS_TYPE_MESSAGE ? static_cast<const Members*>(m.members_->data) : nullptr;
        if (!number && !message && m.type_id_ != ROS_TYPE_STRING) return false;
        const bool sequence = m.is_array_ && (m.array_size_ == 0 || m.is_upper_bound_);
        if (number && !sequence) {
            const std::size_t bytes = number * (m.is_array_ ? m.array_size_ : 1);
            if (m.type_id_ == ROS_TYPE_BOOLEAN) bools_.push_back({offset, bytes});
            return add_numbers(offset, number, bytes);
        }
        if (message && !m.is_array_) return add(*message, offset);  // its fields, as if they were this one's
        Step s{Step::text, offset};
        if (m.is_array_) {
            s.kind = Step::text_list;
            s.list = &m;
            s.counted = sequence;
        }
        if (number) {
            s.kind = m.type_id_ == ROS_TYPE_BOOLEAN ? Step::bool_list : Step::number_list;
            s.bytes = s.align = number;
            s.byte_vector = number == 1 && s.kind == Step::number_list && m.type_id_ != ROS_TYPE_INT8 &&
                            !m.is_upper_bound_;
        } else if (message) {
            s.bytes = message->size_of_;
            s.element = of(*message);
            if (!s.element) return false;
            s.kind = Step::message_list;
            const std::vector<Step>& steps = s.element->steps_;
            if (steps.size() == 1 && steps[0].kind == Step::numbers && steps[0].bytes == s.bytes &&
                s.element->bools_.empty()) {
                s.kind = Step::number_list;  // nothing but numbers without a gap
                s.align = steps[0].align;
                s.element.reset();
            }
        }
        steps_.push_back(std::move(s));
        return true;
    }

    bool add_numbers(std::size_t offset, std::size_t align, std::size_t bytes) {
        if (!steps_.empty()) {  // right behind the run before, in the message and in CDR: a part of it
            Step& run = steps_.back();
            if (run.kind == Step::numbers && run.offset + run.bytes == offset && align <= run.align &&
                run.bytes % align == 0) {
                run.bytes += bytes;
                return true;
            }
        }
        steps_.push_back(Step{Step::numbers, offset, bytes, align});
        return true;
    }

    // How much of n bytes to copy with one memcpy: all of them, or, where a large one takes three times as long as many
    // small ones, a piece. That is on AMD from Zen 3 on, as long as glibc (before 2.40) copies with `rep movsb` there
    static std::size_t piece_of(std::size_t n) {
#if defined(__x86_64__)
        if (n >= (std::size_t{512} << 10) && __builtin_cpu_is("amd")) return 8128;
#endif
        return n;
    }

    // ---- writing: from position `at` to the one returned. Without kWrite only the positions are worked out ----

    template <bool kWrite>
    static std::size_t put(std::uint8_t* to, std::size_t at, std::size_t align, const void* from, std::size_t n) {
        const std::size_t start = aligned(at, align);
        if constexpr (kWrite) {
            std::memset(to + at, 0, start - at);
            std::memcpy(to + start, from, n);
        }
        return start + n;
    }

    template <bool kWrite>
    static std::size_t put_text(std::uint8_t* to, std::size_t at, const std::string& s) {
        const auto n = static_cast<std::uint32_t>(s.size() + 1);  // its NUL counts
        return put<kWrite>(to, put<kWrite>(to, at, 4, &n, 4), 1, s.c_str(), n);
    }

    template <bool kWrite>
    std::size_t all(const std::uint8_t* msg, std::uint8_t* to, std::size_t at) const {
        for (const Step& s : steps_) at = one<kWrite>(s, msg, to, at);
        return at;
    }

    template <bool kWrite>
    static std::size_t one(const Step& s, const std::uint8_t* msg, std::uint8_t* to, std::size_t at) {
        const std::uint8_t* field = msg + s.offset;
        if (s.kind == Step::numbers) return put<kWrite>(to, at, s.align, field, s.bytes);
        if (s.kind == Step::text) return put_text<kWrite>(to, at, *reinterpret_cast<const std::string*>(field));
        const std::size_t n = s.list->size_function(field);
        if (s.counted) {
            const auto count = static_cast<std::uint32_t>(n);
            at = put<kWrite>(to, at, 4, &count, 4);
        }
        if (n == 0) return at;
        if (s.kind == Step::bool_list) {
            for (std::size_t i = 0; kWrite && i < n; ++i) {
                bool v = false;
                s.list->fetch_function(field, i, &v);
                to[at + i] = v;
            }
            return at + n;
        }
        const void* const first = s.list->get_const_function(field, 0);
        if (s.kind == Step::number_list) {
            const std::uint8_t* from = bytes_of(first);
            std::size_t left = n * s.bytes;
            const std::size_t piece = piece_of(left);
            for (; left > piece; from += piece, left -= piece) at = put<kWrite>(to, at, s.align, from, piece);
            return put<kWrite>(to, at, s.align, from, left);
        }
        for (std::size_t i = 0; i < n; ++i)
            at = s.kind == Step::text_list ? put_text<kWrite>(to, at, static_cast<const std::string*>(first)[i])
                                           : s.element->all<kWrite>(bytes_of(first) + i * s.bytes, to, at);
        return at;
    }

    // ---- reading: false when the bytes end too early or cannot be what the type says ----

    struct Input {
        const std::uint8_t* from;
        std::size_t size;
        std::size_t at = 0;

        const std::uint8_t* take(std::size_t align, std::size_t n) {  // null: there are not so many
            const std::size_t start = aligned(at, align);
            if (start > size || n > size - start) return nullptr;
            at = start + n;
            return from + start;
        }
        bool count(std::uint32_t& n) {
            const std::uint8_t* const p = take(4, 4);
            if (p) std::memcpy(&n, p, 4);
            return p != nullptr;
        }
    };

    static bool get_text(Input& in, std::string& s) {
        std::uint32_t n = 0;  // with its NUL
        if (!in.count(n)) return false;
        const auto* const p = reinterpret_cast<const char*>(in.take(1, n));
        if (!p || (n && p[n - 1] != '\0')) return false;
        s.assign(p, n ? n - 1 : 0);
        return true;
    }

    // resize() would fill it with zeros first, which takes as long as the copy
    static void get_bytes(const std::uint8_t* from, std::size_t n, std::vector<std::uint8_t>& to) {
        to.clear();
        to.reserve(n);
        const std::size_t piece = piece_of(n);
        for (; n > piece; from += piece, n -= piece) to.insert(to.end(), from, from + piece);
        to.insert(to.end(), from, from + n);
    }

    bool get_all(Input& in, std::uint8_t* msg) const {
        for (const Step& s : steps_)
            if (!get(s, in, msg + s.offset)) return false;
        for (const auto& [offset, n] : bools_)  // any byte may have been sent; a bool is 0 or 1
            for (std::uint8_t* b = msg + offset; b != msg + offset + n; ++b) *b = *b != 0;
        return true;
    }

    static bool get(const Step& s, Input& in, std::uint8_t* field) {
        if (s.kind == Step::numbers) return get_numbers(in, s.align, s.bytes, field);
        if (s.kind == Step::text) return get_text(in, *reinterpret_cast<std::string*>(field));
        if (s.counted) {
            std::uint32_t n = 0;  // more than can follow: not even room is made for them
            if (!in.count(n) || n > (in.size - in.at) / (s.kind == Step::number_list ? s.bytes : 1)) return false;
            if (s.byte_vector) {
                get_bytes(in.take(1, n), n, *reinterpret_cast<std::vector<std::uint8_t>*>(field));
                return true;
            }
            s.list->resize_function(field, n);
        }
        const std::size_t n = s.list->size_function(field);
        if (n == 0) return true;
        if (s.kind == Step::bool_list) {
            const std::uint8_t* const p = in.take(1, n);
            for (std::size_t i = 0; p && i < n; ++i) {
                const bool v = p[i] != 0;
                s.list->assign_function(field, i, &v);
            }
            return p != nullptr;
        }
        void* const first = s.list->get_function(field, 0);
        if (s.kind == Step::number_list) return get_numbers(in, s.align, n * s.bytes, first);
        for (std::size_t i = 0; i < n; ++i)
            if (s.kind == Step::text_list ? !get_text(in, static_cast<std::string*>(first)[i])
                                          : !s.element->get_all(in, static_cast<std::uint8_t*>(first) + i * s.bytes))
                return false;
        return true;
    }

    static bool get_numbers(Input& in, std::size_t align, std::size_t n, void* to) {
        const std::uint8_t* const p = in.take(align, n);
        if (p) std::memcpy(to, p, n);
        return p != nullptr;
    }

    struct Bools {
        std::size_t offset, n;
    };
    std::vector<Step> steps_;
    std::vector<Bools> bools_;  // among the numbers
};

}  // namespace fw::detail

#pragma once

// fw::TiledMap and COW types (§4.4): the copy-on-write state behind snapshots and versioned resources.
//
//   fw::TiledMap<Key, Tile, Hash = std::hash<Key>>    sparse key -> tile; copying it costs O(1) and shares every tile
//
//   const Tile* find(key) const          read only (nullptr: no such tile)
//   fw::TileRef<Tile> edit(key)          a tile to change: copied first when it is shared, default constructed when
//                                        absent. Use it with ->, [] or set(); it throws once it is no longer valid:
//                                        after the map is copied, assigned, moved, erased from or destroyed, and after
//                                        the handler that got it from a resource returns
//   bool erase(key)
//   size(), empty(), for_each(fn(key, const Tile&)), for_each_changed(older, fn(key, const Tile* now))
//
// A struct holding maps is a COW type when every member is listed, in declaration order (checked at compile time):
//
//   struct VoxelGrid { double res; fw::TiledMap<Idx3, Block> tiles; };
//   FW_COW_TYPE(VoxelGrid, res, tiles)
//
// Its members may only be fw::TiledMap, COW types, or trivially copyable types without pointers: anything else
// would be copied whole on every versioned write, or shared behind the framework's back.
//
// A tile must have value semantics: changing a copy never changes the original, since edit() copies a shared tile
// with its copy constructor and a pointer copied that way still points at what every older version sees. Checked
// when the map is instantiated (fw::is_tile_v<T>):
//
//   numbers, enums, fw::Time, std::chrono durations and time points, std::bitset, std::complex
//   std::array, C arrays, std::vector, deque, list, basic_string, (unordered_)(multi)set and map, pair, tuple,
//       optional, variant: of tiles
//   std::shared_ptr<const T>, std::weak_ptr<const T>, fw::Msg<T>: immutable data, replaced whole, never changed
//   fw::TiledMap and COW types
//   a struct declared with FW_TILE_TYPE(T, members...) in T's own namespace: every member, in declaration order,
//       each a tile type (the error names the member that is not)
//   a type declared with FW_TILE_UNCHECKED(T): its author vouches for it (cv::Mat: only ever replaced whole)
//
// Rejected: T* to data, references, std::shared_ptr<T> / std::weak_ptr<T> to mutable T, std::unique_ptr,
// std::function, and any other class.
//
// Sharing works by owner tokens: a map changes in place only the nodes and tiles it made since it was last copied;
// copying it gives both sides new tokens, so neither changes what the other still sees. Tile accounting (which
// account each tile is counted in) is for statistics only; tiles are freed by reference counting.

#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "fw/detail/pp.hpp"

namespace fw {

namespace detail {

// Where tiles are counted (§4.4): tiles and approximate bytes (sizeof(Tile) each). Shared by the tiles charged to
// it; freed with the last of them.
struct TileAccount {
    std::atomic<std::int64_t> refs{1};
    std::atomic<std::int64_t> tiles{0};
    std::atomic<std::int64_t> bytes{0};
};
TileAccount* new_tile_account();
void retain(TileAccount* a);
void release(TileAccount* a);
void charge(TileAccount* a, std::int64_t bytes);    // one tile more (in the process total too)
void uncharge(TileAccount* a, std::int64_t bytes);  // one tile less
struct TileTotals {
    std::int64_t tiles = 0, bytes = 0;
};
TileTotals tile_totals();  // every live tile of every map in the process
// Owner tokens are unique in the process: they come from the core library, never from one .so's own counter
std::uint64_t new_cow_token();

struct MapEpoch {
    std::atomic<std::uint64_t> value{0};
};

struct CowAccess;

// TileOk<T>::value: T can be a tile or a member of one (defined with the COW types below)
template <class T, class = void>
struct TileOk;

}  // namespace detail

template <class T>
class Msg;
struct Time;

template <class K, class Tile, class Hash>
class TiledMap;

// A tile being changed (TiledMap::edit). It checks on every use that the map still owns the tile.
template <class Tile>
class TileRef {
public:
    Tile* operator->() const {
        check();
        return p_;
    }
    template <class I>
    decltype(auto) operator[](I&& i) const {
        check();
        return (*p_)[std::forward<I>(i)];
    }
    void set(Tile v) const {
        check();
        *p_ = std::move(v);
    }

private:
    template <class, class, class>
    friend class TiledMap;
    TileRef(Tile* p, std::shared_ptr<const detail::MapEpoch> e)
        : p_(p), epoch_(std::move(e)), at_(epoch_->value.load(std::memory_order_acquire)) {}
    void check() const {
        if (epoch_->value.load(std::memory_order_acquire) != at_)
            throw std::logic_error(
                "fw: a TiledMap tile reference was used after it became invalid: the map was copied, assigned, moved, "
                "erased from or destroyed, or the handler that got it from a resource returned (§4.4). Call edit() again.");
    }
    Tile* p_;
    std::shared_ptr<const detail::MapEpoch> epoch_;
    std::uint64_t at_;
};

template <class Key, class Tile, class Hash = std::hash<Key>>
class TiledMap {
public:
    using key_type = Key;
    using tile_type = Tile;
    static_assert(detail::TileOk<std::remove_cv_t<Tile>>::value,
                  "fw: a tile must have value semantics (§4.4): numbers, enums, std containers, std::array, pair, "
                  "tuple, optional or variant of tiles, std::shared_ptr<const T>, fw::Msg<T>, or a struct declared "
                  "with FW_TILE_TYPE (FW_TILE_UNCHECKED to vouch for a type). No T*, references or "
                  "std::shared_ptr<T> to mutable data: a copied pointer still points at what older versions see");

    TiledMap() : token_(detail::new_cow_token()) {}
    TiledMap(const TiledMap& o) : root_(o.root_), size_(o.size_), token_(detail::new_cow_token()) { o.shared_out(); }
    TiledMap(TiledMap&& o) noexcept
        : root_(std::move(o.root_)), size_(o.size_), token_(o.token_.load(std::memory_order_relaxed)), account_(o.account_) {
        o.size_ = 0;
        o.account_ = nullptr;
        o.token_.store(detail::new_cow_token(), std::memory_order_relaxed);
        o.invalidate();
    }
    TiledMap& operator=(const TiledMap& o) {
        if (this == &o) return *this;
        invalidate();
        root_ = o.root_;
        size_ = o.size_;
        token_.store(detail::new_cow_token(), std::memory_order_relaxed);
        drop_account();  // the tiles it now holds are counted where they were made
        o.shared_out();
        return *this;
    }
    TiledMap& operator=(TiledMap&& o) noexcept {
        if (this == &o) return *this;
        invalidate();
        drop_account();
        root_ = std::move(o.root_);
        size_ = o.size_;
        token_.store(o.token_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        account_ = o.account_;
        o.size_ = 0;
        o.account_ = nullptr;
        o.token_.store(detail::new_cow_token(), std::memory_order_relaxed);
        o.invalidate();
        return *this;
    }
    ~TiledMap() {
        invalidate();
        drop_account();
    }

    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }

    const Tile* find(const Key& k) const {
        const std::size_t h = Hash{}(k);
        const Node* n = root_.get();
        unsigned shift = 0;
        while (n) {
            if (shift >= hash_bits) {
                for (const auto& s : n->slots)
                    if (s.leaf->key == k) return &s.leaf->tile;
                return nullptr;
            }
            const std::uint32_t bit = std::uint32_t{1} << index(h, shift);
            if (!(n->bitmap & bit)) return nullptr;
            const Slot& s = n->slots[pos(n->bitmap, bit)];
            if (s.leaf) return s.leaf->hash == h && s.leaf->key == k ? &s.leaf->tile : nullptr;
            n = s.child.get();
            shift += bits;
        }
        return nullptr;
    }

    TileRef<Tile> edit(const Key& k) {
        Leaf* l = edit_at(root_, k, Hash{}(k), 0);
        return TileRef<Tile>(&l->tile, epoch());
    }

    bool erase(const Key& k) {
        if (!find(k)) return false;
        invalidate();
        erase_at(root_, k, Hash{}(k), 0);
        if (root_ && root_->slots.empty()) root_.reset();
        --size_;
        return true;
    }

    template <class F>
    void for_each(F&& fn) const {
        if (root_) walk(*root_, fn);
    }

    // Tiles that differ from `older` (another version of the same map): fn(key, tile) for each tile added or edited
    // since (an edited tile counts even if its content ended up the same), fn(key, nullptr) for each one erased.
    // Shared parts are skipped: the cost follows the difference, not the map's size.
    template <class F>
    void for_each_changed(const TiledMap& older, F&& fn) const {
        diff(root_.get(), older.root_.get(), 0, fn);
    }

private:
    friend struct detail::CowAccess;
    static constexpr unsigned bits = 5;
    static constexpr unsigned hash_bits = sizeof(std::size_t) * 8;

    struct Leaf {
        Key key;
        std::size_t hash;
        Tile tile;
        std::uint64_t owner;
        std::atomic<detail::TileAccount*> account;
        Leaf(const Key& k, std::size_t h, Tile t, std::uint64_t o, detail::TileAccount* a)
            : key(k), hash(h), tile(std::move(t)), owner(o), account(a) {
            detail::retain(a);
            detail::charge(a, sizeof(Tile));
        }
        Leaf(const Leaf&) = delete;
        Leaf& operator=(const Leaf&) = delete;
        ~Leaf() {
            detail::TileAccount* a = account.load(std::memory_order_acquire);
            detail::uncharge(a, sizeof(Tile));
            detail::release(a);
        }
        // Counted in `to` from now on (the caller holds a reference, so it is not being destroyed)
        void recharge(detail::TileAccount* to) {
            if (account.load(std::memory_order_acquire) == to) return;
            detail::retain(to);
            detail::charge(to, sizeof(Tile));
            detail::TileAccount* old = account.exchange(to, std::memory_order_acq_rel);
            detail::uncharge(old, sizeof(Tile));
            detail::release(old);
        }
    };
    struct Node;
    struct Slot {
        std::shared_ptr<Node> child;
        std::shared_ptr<Leaf> leaf;
    };
    // A trie node: 32 slots indexed by 5 hash bits (bitmap + packed slots). Past the last hash bits, a collision
    // node lists its leaves.
    struct Node {
        std::uint64_t owner = 0;
        std::uint32_t bitmap = 0;
        std::vector<Slot> slots;
    };

    static unsigned index(std::size_t h, unsigned shift) { return static_cast<unsigned>((h >> shift) & 31u); }
    static std::size_t pos(std::uint32_t bitmap, std::uint32_t bit) {
        return static_cast<std::size_t>(__builtin_popcount(bitmap & (bit - 1)));
    }

    std::uint64_t token() const { return token_.load(std::memory_order_relaxed); }

    // Copied from: neither side may change in place what the other now shares
    void shared_out() const {
        token_.store(detail::new_cow_token(), std::memory_order_relaxed);
        invalidate();
    }
    void invalidate() const {
        if (epoch_) epoch_->value.fetch_add(1, std::memory_order_acq_rel);
    }
    std::shared_ptr<const detail::MapEpoch> epoch() {
        if (!epoch_) epoch_ = std::make_shared<detail::MapEpoch>();
        return epoch_;
    }
    detail::TileAccount* account() {
        if (!account_) account_ = detail::new_tile_account();
        return account_;
    }
    void drop_account() {
        if (account_) detail::release(account_);
        account_ = nullptr;
    }

    Node* own(std::shared_ptr<Node>& p) {
        if (!p) {
            p = std::make_shared<Node>();
            p->owner = token();
        } else if (p->owner != token()) {
            auto c = std::make_shared<Node>(*p);
            c->owner = token();
            p = std::move(c);
        }
        return p.get();
    }
    Leaf* own(std::shared_ptr<Leaf>& l) {
        if (l->owner != token()) l = std::make_shared<Leaf>(l->key, l->hash, l->tile, token(), account());
        return l.get();
    }
    std::shared_ptr<Leaf> new_leaf(const Key& k, std::size_t h) {
        ++size_;
        return std::make_shared<Leaf>(k, h, Tile{}, token(), account());
    }

    Leaf* edit_at(std::shared_ptr<Node>& p, const Key& k, std::size_t h, unsigned shift) {
        Node* n = own(p);
        if (shift >= hash_bits) {
            for (auto& s : n->slots)
                if (s.leaf->key == k) return own(s.leaf);
            n->slots.push_back({nullptr, new_leaf(k, h)});
            return n->slots.back().leaf.get();
        }
        const std::uint32_t bit = std::uint32_t{1} << index(h, shift);
        const std::size_t i = pos(n->bitmap, bit);
        if (!(n->bitmap & bit)) {
            n->bitmap |= bit;
            n->slots.insert(n->slots.begin() + static_cast<std::ptrdiff_t>(i), Slot{nullptr, new_leaf(k, h)});
            return n->slots[i].leaf.get();
        }
        Slot& s = n->slots[i];
        if (s.leaf) {
            if (s.leaf->hash == h && s.leaf->key == k) return own(s.leaf);
            // Another key here: push it one level down (shared as it is), then go on there
            auto c = std::make_shared<Node>();
            c->owner = token();
            const unsigned next = shift + bits;
            if (next < hash_bits) c->bitmap = std::uint32_t{1} << index(s.leaf->hash, next);
            c->slots.push_back({nullptr, std::move(s.leaf)});
            s.leaf.reset();
            s.child = std::move(c);
        }
        return edit_at(s.child, k, h, shift + bits);
    }

    void erase_at(std::shared_ptr<Node>& p, const Key& k, std::size_t h, unsigned shift) {
        Node* n = own(p);
        if (shift >= hash_bits) {
            for (auto it = n->slots.begin(); it != n->slots.end(); ++it)
                if (it->leaf->key == k) {
                    n->slots.erase(it);
                    return;
                }
            return;
        }
        const std::uint32_t bit = std::uint32_t{1} << index(h, shift);
        const std::size_t i = pos(n->bitmap, bit);
        Slot& s = n->slots[i];
        if (s.child) {
            erase_at(s.child, k, h, shift + bits);
            if (!s.child->slots.empty()) return;
        }
        n->slots.erase(n->slots.begin() + static_cast<std::ptrdiff_t>(i));
        n->bitmap &= ~bit;
    }

    template <class F>
    static void walk(const Node& n, F& fn) {
        for (const auto& s : n.slots) {
            if (s.leaf)
                fn(static_cast<const Key&>(s.leaf->key), static_cast<const Tile&>(s.leaf->tile));
            else
                walk(*s.child, fn);
        }
    }
    static void leaves(const Node* n, std::vector<const Leaf*>& out) {
        if (!n) return;
        for (const auto& s : n->slots) {
            if (s.leaf)
                out.push_back(s.leaf.get());
            else
                leaves(s.child.get(), out);
        }
    }
    static void leaves(const Slot* s, std::vector<const Leaf*>& out) {
        if (!s) return;
        if (s->leaf)
            out.push_back(s->leaf.get());
        else
            leaves(s->child.get(), out);
    }
    template <class F>
    static void report(const std::vector<const Leaf*>& now, const std::vector<const Leaf*>& old, F& fn) {
        for (const Leaf* a : now) {
            const Leaf* same = nullptr;
            for (const Leaf* b : old)
                if (b->key == a->key) same = b;
            if (same != a) fn(static_cast<const Key&>(a->key), static_cast<const Tile*>(&a->tile));
        }
        for (const Leaf* b : old) {
            bool kept = false;
            for (const Leaf* a : now) kept = kept || a->key == b->key;
            if (!kept) fn(static_cast<const Key&>(b->key), static_cast<const Tile*>(nullptr));
        }
    }
    template <class F>
    static void diff(const Node* a, const Node* b, unsigned shift, F& fn) {
        if (a == b) return;
        if (!a || !b || shift >= hash_bits) {
            std::vector<const Leaf*> la, lb;
            leaves(a, la);
            leaves(b, lb);
            report(la, lb, fn);
            return;
        }
        for (unsigned i = 0; i < 32; ++i) {
            const std::uint32_t bit = std::uint32_t{1} << i;
            const Slot* sa = (a->bitmap & bit) ? &a->slots[pos(a->bitmap, bit)] : nullptr;
            const Slot* sb = (b->bitmap & bit) ? &b->slots[pos(b->bitmap, bit)] : nullptr;
            if (!sa && !sb) continue;
            if (sa && sb && sa->child && sb->child) {
                diff(sa->child.get(), sb->child.get(), shift + bits, fn);
                continue;
            }
            if (sa && sb && sa->leaf && sa->leaf == sb->leaf) continue;
            std::vector<const Leaf*> la, lb;
            leaves(sa, la);
            leaves(sb, lb);
            report(la, lb, fn);
        }
    }

    // For the framework (detail::CowAccess): count every tile of this map in `to`
    void bind(detail::TileAccount* to) {
        if (account_ == to) return;
        detail::retain(to);
        drop_account();
        account_ = to;
        std::vector<const Leaf*> all;
        leaves(root_.get(), all);
        for (const Leaf* l : all) const_cast<Leaf*>(l)->recharge(to);
    }
    // For the framework: a writer's copy keeps charging the account of the version it was copied from
    void adopt_account(const TiledMap& from) {
        if (account_ == from.account_ || !from.account_) return;
        detail::retain(from.account_);
        drop_account();
        account_ = from.account_;
    }

    std::shared_ptr<Node> root_;
    std::size_t size_ = 0;
    mutable std::atomic<std::uint64_t> token_;
    mutable std::shared_ptr<detail::MapEpoch> epoch_;  // made by the first edit()
    detail::TileAccount* account_ = nullptr;           // new tiles are counted here; made with the first one
};

// ---- COW types ----

// CowTraits<T>::value: T is a COW type (fw::TiledMap, or declared with FW_COW_TYPE)
template <class T, class = void>
struct CowTraits {
    static constexpr bool value = false;
};
template <class K, class Tile, class H>
struct CowTraits<TiledMap<K, Tile, H>> {
    static constexpr bool value = true;
};

namespace detail {

template <class T>
struct is_tiled_map : std::false_type {};
template <class K, class Tile, class H>
struct is_tiled_map<TiledMap<K, Tile, H>> : std::true_type {};

// ---- tile types ----

// A struct declared with FW_TILE_TYPE or FW_TILE_UNCHECKED (found by ADL in its namespace)
template <class T, class = void>
struct tile_declared : std::false_type {};
template <class T>
struct tile_declared<T, std::void_t<decltype(fw_tile_type_declared(static_cast<const T*>(nullptr)))>> : std::true_type {};

template <class T, class>
struct TileOk
    : std::bool_constant<std::is_arithmetic_v<T> || std::is_enum_v<T> || std::is_null_pointer_v<T> ||
                         std::is_member_pointer_v<T> ||
                         (std::is_pointer_v<T> && std::is_function_v<std::remove_pointer_t<T>>) ||
                         is_tiled_map<T>::value || CowTraits<T>::value || tile_declared<T>::value> {};

template <class... Ts>
struct TilesOk : std::bool_constant<(TileOk<std::remove_cv_t<Ts>>::value && ...)> {};

template <class E, std::size_t N>
struct TileOk<E[N]> : TilesOk<E> {};
template <class E, std::size_t N>
struct TileOk<std::array<E, N>> : TilesOk<E> {};
template <class E, class A>
struct TileOk<std::vector<E, A>> : TilesOk<E> {};
template <class E, class A>
struct TileOk<std::deque<E, A>> : TilesOk<E> {};
template <class E, class A>
struct TileOk<std::list<E, A>> : TilesOk<E> {};
template <class C, class Tr, class A>
struct TileOk<std::basic_string<C, Tr, A>> : TilesOk<C> {};
template <class K, class C, class A>
struct TileOk<std::set<K, C, A>> : TilesOk<K> {};
template <class K, class C, class A>
struct TileOk<std::multiset<K, C, A>> : TilesOk<K> {};
template <class K, class H, class E, class A>
struct TileOk<std::unordered_set<K, H, E, A>> : TilesOk<K> {};
template <class K, class H, class E, class A>
struct TileOk<std::unordered_multiset<K, H, E, A>> : TilesOk<K> {};
template <class K, class V, class C, class A>
struct TileOk<std::map<K, V, C, A>> : TilesOk<K, V> {};
template <class K, class V, class C, class A>
struct TileOk<std::multimap<K, V, C, A>> : TilesOk<K, V> {};
template <class K, class V, class H, class E, class A>
struct TileOk<std::unordered_map<K, V, H, E, A>> : TilesOk<K, V> {};
template <class K, class V, class H, class E, class A>
struct TileOk<std::unordered_multimap<K, V, H, E, A>> : TilesOk<K, V> {};
template <class A, class B>
struct TileOk<std::pair<A, B>> : TilesOk<A, B> {};
template <class... Ts>
struct TileOk<std::tuple<Ts...>> : TilesOk<Ts...> {};
template <class E>
struct TileOk<std::optional<E>> : TilesOk<E> {};
template <class... Ts>
struct TileOk<std::variant<Ts...>> : TilesOk<Ts...> {};
// Shared, so immutable: replaced whole, never changed (what it points to is its own author's business)
template <class E>
struct TileOk<std::shared_ptr<E>> : std::bool_constant<std::is_const_v<E>> {};
template <class E>
struct TileOk<std::weak_ptr<E>> : std::bool_constant<std::is_const_v<E>> {};
template <class E>
struct TileOk<Msg<E>> : std::true_type {};
// Values with a class type of their own
template <>
struct TileOk<Time> : std::true_type {};
template <class R, class P>
struct TileOk<std::chrono::duration<R, P>> : std::true_type {};
template <class C, class D>
struct TileOk<std::chrono::time_point<C, D>> : std::true_type {};
template <std::size_t N>
struct TileOk<std::bitset<N>> : std::true_type {};
template <class E>
struct TileOk<std::complex<E>> : std::true_type {};

template <class M>
constexpr bool cow_member_ok() {
    return is_tiled_map<M>::value || CowTraits<M>::value ||
           (std::is_trivially_copyable_v<M> && TileOk<M>::value);
}

// The members listed, laid out in order with their natural alignment, give exactly T's offsets and size: a member
// left out would leave a hole (only one smaller than the next member's alignment could hide in padding)
template <class T, std::size_t N>
constexpr bool cow_layout_ok(const std::size_t (&size)[N], const std::size_t (&align)[N], const std::size_t (&offset)[N]) {
    std::size_t at = 0, max_align = 1;
    for (std::size_t i = 0; i < N; ++i) {
        at = (at + align[i] - 1) / align[i] * align[i];
        if (offset[i] != at) return false;
        at += size[i];
        if (align[i] > max_align) max_align = align[i];
    }
    at = (at + max_align - 1) / max_align * max_align;
    return at == sizeof(T) && max_align == alignof(T);
}

// Visits every TiledMap inside a COW value (members of members included)
template <class T, class F>
void cow_maps(T& t, F& fn);
template <class F>
struct CowMapVisit {
    F& fn;
    template <class M>
    void operator()(M& m) const {
        cow_maps(m, fn);
    }
};
template <class T, class F>
void cow_maps(T& t, F& fn) {
    using U = std::remove_const_t<T>;
    if constexpr (is_tiled_map<U>::value)
        fn(t);
    else if constexpr (CowTraits<U>::value)
        CowTraits<U>::members(t, CowMapVisit<F>{fn});
}
// The same over two values of one type, member by member
template <class T, class F>
void cow_map_pairs(T& a, const T& b, F& fn);
template <class F>
struct CowPairVisit {
    F& fn;
    template <class M>
    void operator()(M& a, const M& b) const {
        cow_map_pairs(a, b, fn);
    }
};
template <class T, class F>
void cow_map_pairs(T& a, const T& b, F& fn) {
    if constexpr (is_tiled_map<T>::value)
        fn(a, b);
    else if constexpr (CowTraits<T>::value)
        CowTraits<T>::member_pairs(a, b, CowPairVisit<F>{fn});
}

struct CowAccess {
    template <class M>
    static void bind(M& m, TileAccount* a) { m.bind(a); }
    template <class M>
    static void adopt(M& m, const M& from) { m.adopt_account(from); }
    template <class M>
    static void freeze(M& m) { m.invalidate(); }
};

struct BindFn {
    TileAccount* a;
    template <class M>
    void operator()(M& m) const { CowAccess::bind(m, a); }
};
struct FreezeFn {
    template <class M>
    void operator()(M& m) const { CowAccess::freeze(m); }
};
struct AdoptFn {
    template <class M>
    void operator()(M& m, const M& from) const { CowAccess::adopt(m, from); }
};
struct CountFn {
    std::int64_t tiles = 0, bytes = 0;
    template <class M>
    void operator()(const M& m) {
        tiles += static_cast<std::int64_t>(m.size());
        bytes += static_cast<std::int64_t>(m.size() * sizeof(typename M::tile_type));
    }
};

}  // namespace detail

// T can be a tile (§4.4): see the top of this file
template <class T>
inline constexpr bool is_tile_v = detail::TileOk<std::remove_cv_t<T>>::value;

}  // namespace fw

// FW_COW_TYPE(T, members...) at global scope: every member of T, in declaration order (§4.4)
#define FW_DETAIL_COW_OK(m) ::fw::detail::cow_member_ok<std::remove_cv_t<decltype(fw_cow_self::m)>>()
#define FW_DETAIL_COW_VISIT(m) v(t.m)
#define FW_DETAIL_COW_VISIT2(m) v(a.m, b.m)
#define FW_DETAIL_COW_SIZE(m) sizeof(decltype(fw_cow_self::m))
#define FW_DETAIL_COW_ALIGN(m) alignof(decltype(fw_cow_self::m))
#define FW_DETAIL_COW_OFFSET(m) offsetof(fw_cow_self, m)
#define FW_COW_TYPE(T, ...)                                                                                            \
    template <>                                                                                                        \
    struct fw::CowTraits<T> {                                                                                          \
        using fw_cow_self = T;                                                                                         \
        static constexpr bool value = true;                                                                            \
        template <class Self, class V>                                                                                 \
        static void members(Self& t, V v) {                                                                            \
            (FW_PP1_MAP(FW_DETAIL_COW_VISIT, __VA_ARGS__));                                                            \
        }                                                                                                              \
        template <class V>                                                                                             \
        static void member_pairs(T& a, const T& b, V v) {                                                              \
            (FW_PP1_MAP(FW_DETAIL_COW_VISIT2, __VA_ARGS__));                                                           \
        }                                                                                                              \
        static constexpr bool members_ok() {                                                                           \
            const bool ok[] = {FW_PP1_MAP(FW_DETAIL_COW_OK, __VA_ARGS__)};                                             \
            for (bool b : ok)                                                                                          \
                if (!b) return false;                                                                                  \
            return true;                                                                                               \
        }                                                                                                              \
        static constexpr bool layout_ok() {                                                                            \
            _Pragma("GCC diagnostic push") _Pragma("GCC diagnostic ignored \"-Winvalid-offsetof\"")                    \
            const std::size_t size[] = {FW_PP1_MAP(FW_DETAIL_COW_SIZE, __VA_ARGS__)};                                  \
            const std::size_t align[] = {FW_PP1_MAP(FW_DETAIL_COW_ALIGN, __VA_ARGS__)};                                \
            const std::size_t offset[] = {FW_PP1_MAP(FW_DETAIL_COW_OFFSET, __VA_ARGS__)};                              \
            _Pragma("GCC diagnostic pop")                                                                              \
            return ::fw::detail::cow_layout_ok<T>(size, align, offset);                                                \
        }                                                                                                              \
    };                                                                                                                 \
    static_assert(fw::CowTraits<T>::members_ok(),                                                                      \
                  "fw: FW_COW_TYPE members may only be fw::TiledMap, COW types or trivially copyable types without "  \
                  "pointers (§4.4): anything else is copied whole on every versioned write, or shared behind the "     \
                  "framework's back. A struct member is declared with FW_TILE_TYPE");                                \
    static_assert(fw::CowTraits<T>::layout_ok(),                                                                       \
                  "fw: FW_COW_TYPE must list every member of the type, in declaration order (§4.4)")

// FW_TILE_TYPE(T, members...) in T's own namespace: T can be a tile, or a member of one (§4.4). Lists every member
// of T, in declaration order, and checks each is a tile type: the error names the one that is not
#define FW_DETAIL_TILE_MEMBER(m)                                                                                      \
    (void)[] {                                                                                                         \
        static_assert(::fw::is_tile_v<decltype(fw_tile_self::m)>,                                                    \
                      "fw: FW_TILE_TYPE: member `" #m "` is not a tile type (§4.4): a T*, a reference or a "         \
                      "std::shared_ptr<T> to mutable data still points at what older versions see after the tile "   \
                      "is copied (use std::shared_ptr<const T>, replaced whole), and a struct needs FW_TILE_TYPE");  \
    }
#define FW_DETAIL_TILE_SIZE(m) sizeof(decltype(fw_tile_self::m))
#define FW_DETAIL_TILE_ALIGN(m) alignof(decltype(fw_tile_self::m))
#define FW_DETAIL_TILE_OFFSET(m) offsetof(fw_tile_self, m)
#define FW_TILE_TYPE(T, ...)                                                                                           \
    [[maybe_unused]] inline void fw_tile_type_declared(const T*) {                                                     \
        using fw_tile_self = T;                                                                                        \
        (FW_PP1_MAP(FW_DETAIL_TILE_MEMBER, __VA_ARGS__));                                                              \
        _Pragma("GCC diagnostic push") _Pragma("GCC diagnostic ignored \"-Winvalid-offsetof\"")                        \
        constexpr std::size_t size[] = {FW_PP1_MAP(FW_DETAIL_TILE_SIZE, __VA_ARGS__)};                                 \
        constexpr std::size_t align[] = {FW_PP1_MAP(FW_DETAIL_TILE_ALIGN, __VA_ARGS__)};                               \
        constexpr std::size_t offset[] = {FW_PP1_MAP(FW_DETAIL_TILE_OFFSET, __VA_ARGS__)};                             \
        _Pragma("GCC diagnostic pop")                                                                                  \
        static_assert(::fw::detail::cow_layout_ok<T>(size, align, offset),                                             \
                      "fw: FW_TILE_TYPE must list every member of the type, in declaration order (§4.4)");            \
    }                                                                                                                  \
    static_assert(true)

// FW_TILE_UNCHECKED(T) in T's own namespace: T can be a tile, on its author's word (e.g. cv::Mat, only ever
// replaced whole; a class with private members)
#define FW_TILE_UNCHECKED(T)                                                                                           \
    [[maybe_unused]] inline void fw_tile_type_declared(const T*) {}                                                   \
    static_assert(true)

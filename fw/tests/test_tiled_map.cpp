// fw::TiledMap and COW types: copy-on-write sharing, owner tokens, TileRef invalidation, the trie
// under many keys and hash collisions, for_each_changed, tile accounting, FW_COW_TYPE, tile types (is_tile_v)
#include <array>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "check.hpp"
#include "fw/msg.hpp"
#include "fw/tiled_map.hpp"
#include "fw/time.hpp"

namespace {

using Map = fw::TiledMap<int, std::array<int, 4>>;

// Every key lands in one hash bucket: the trie runs out of hash bits and keeps a collision node
struct SameHash {
    std::size_t operator()(int) const { return 42; }
};
// Keys that share their low hash bits: deep paths
struct LowBits {
    std::size_t operator()(int k) const { return static_cast<std::size_t>(k) << 40; }
};

template <class M>
std::map<int, int> contents(const M& m) {
    std::map<int, int> out;
    m.for_each([&](const int& k, const std::array<int, 4>& t) { out[k] = t[0]; });
    return out;
}

bool throws(const std::function<void()>& f) {
    try {
        f();
    } catch (const std::logic_error&) { return true; }
    return false;
}

struct Grid {
    double res;
    Map tiles;
    int layer;
};

struct Nested {
    Grid grid;
    fw::TiledMap<int, double> extra;
};

struct MapCounter {
    int& maps;
    template <class M>
    void operator()(M&) const {
        ++maps;
    }
};

}  // namespace

FW_COW_TYPE(Grid, res, tiles, layer);
FW_COW_TYPE(Nested, grid, extra);

static_assert(fw::CowTraits<Map>::value && fw::CowTraits<Grid>::value && fw::CowTraits<Nested>::value);
static_assert(!fw::CowTraits<std::vector<int>>::value);

// Tile types: value semantics, so a copied tile never shares what it can change
namespace tiles {
struct Pre {
    double bias = 0;
};
struct Cell {
    float occ;
    std::int32_t hits;
};
FW_TILE_TYPE(Cell, occ, hits);
struct KfTile {
    double bias[3];
    std::vector<Cell> cells;
    std::map<int, std::string> names;
    std::shared_ptr<const Pre> preint;
    std::optional<std::array<Cell, 4>> best;
    std::variant<int, std::pair<double, Cell>> pick;
    fw::Time stamp;
};
FW_TILE_TYPE(KfTile, bias, cells, names, preint, best, pick, stamp);
class Opaque {
public:
    int get() const { return x_; }

private:
    int x_ = 0;
};
FW_TILE_UNCHECKED(Opaque);
}  // namespace tiles
static_assert(fw::is_tile_v<int> && fw::is_tile_v<std::array<std::uint16_t, 64>> && fw::is_tile_v<tiles::KfTile>);
static_assert(fw::is_tile_v<tiles::Opaque> && fw::is_tile_v<std::shared_ptr<const tiles::Pre>> &&
              fw::is_tile_v<fw::Msg<int>>);
static_assert(fw::is_tile_v<std::chrono::nanoseconds> && fw::is_tile_v<Map>);
static_assert(!fw::is_tile_v<int*> && !fw::is_tile_v<int&> && !fw::is_tile_v<std::shared_ptr<tiles::Pre>>);
static_assert(!fw::is_tile_v<std::weak_ptr<tiles::Pre>> && !fw::is_tile_v<std::unique_ptr<const int>>);
static_assert(!fw::is_tile_v<std::function<void()>> && !fw::is_tile_v<tiles::Pre> && !fw::is_tile_v<std::vector<int*>>);

TEST_CASE(find_edit_erase) {
    Map m;
    CHECK(m.empty() && !m.find(1));
    m.edit(1)[0] = 10;
    m.edit(2)->at(0) = 20;
    CHECK(m.size() == 2 && (*m.find(1))[0] == 10 && (*m.find(2))[0] == 20 && !m.find(3));
    m.edit(1).set({11, 0, 0, 0});
    CHECK((*m.find(1))[0] == 11 && m.size() == 2);
    CHECK(m.erase(1) && !m.erase(1) && m.size() == 1 && !m.find(1));
    CHECK(m.erase(2) && m.empty());
}

TEST_CASE(copies_share_and_diverge) {
    Map a;
    for (int i = 0; i < 100; ++i) a.edit(i)[0] = i;
    const Map b = a;  // a snapshot
    a.edit(5)[0] = 500;
    a.edit(200)[0] = 200;
    a.erase(7);
    CHECK((*b.find(5))[0] == 5 && !b.find(200) && b.find(7) && b.size() == 100);
    CHECK((*a.find(5))[0] == 500 && a.find(200) && !a.find(7) && a.size() == 100);
    // Unchanged tiles are the same object in both
    CHECK(a.find(6) == b.find(6) && a.find(5) != b.find(5));
    // Editing a copy leaves the source alone
    Map c = b;
    c.edit(1)[0] = -1;
    CHECK((*b.find(1))[0] == 1 && (*c.find(1))[0] == -1);
    // A tile is copied once per edit generation: the second edit changes it in place
    Map d = b;
    d.edit(3)[0] = 30;
    const auto* first = d.find(3);
    d.edit(3)[1] = 31;
    CHECK(d.find(3) == first && (*first)[0] == 30 && (*first)[1] == 31 && (*b.find(3))[0] == 3);
}

TEST_CASE(tile_refs_become_invalid) {
    Map m;
    auto r = m.edit(1);
    r[0] = 1;
    auto other = m.edit(2);  // editing another key keeps r valid
    r[1] = 2;
    other[0] = 3;
    {
        const Map snap = m;  // a copy: writing through r would change the snapshot
        CHECK(throws([&] { r[0] = 99; }));
        CHECK((*snap.find(1))[0] == 1);
    }
    auto r2 = m.edit(1);
    m.erase(2);
    CHECK(throws([&] { r2->at(0) = 5; }));
    auto r3 = m.edit(1);
    Map moved = std::move(m);
    CHECK(throws([&] { r3.set({}); }));
    auto r4 = moved.edit(1);
    Map assigned;
    assigned = moved;
    CHECK(throws([&] { r4[0] = 1; }));
    {
        Map gone;
        auto r5 = gone.edit(1);
        auto keep = r5;
        (void)keep;
    }
}

TEST_CASE(many_keys_and_collisions) {
    std::mt19937 rng(7);
    Map m;
    std::map<int, int> ref;
    std::vector<Map> snaps;
    std::vector<std::map<int, int>> refs;
    for (int step = 0; step < 20000; ++step) {
        const int k = static_cast<int>(rng() % 3000);
        if (rng() % 4 == 0) {
            CHECK(m.erase(k) == (ref.erase(k) == 1));
        } else {
            const int v = static_cast<int>(rng());
            m.edit(k)[0] = v;
            ref[k] = v;
        }
        if (step % 2000 == 0) {
            snaps.push_back(m);
            refs.push_back(ref);
        }
    }
    CHECK(m.size() == ref.size() && contents(m) == ref);
    for (std::size_t i = 0; i < snaps.size(); ++i)
        CHECK(contents(snaps[i]) == refs[i] && snaps[i].size() == refs[i].size());

    fw::TiledMap<int, std::array<int, 4>, SameHash> c;
    for (int i = 0; i < 50; ++i) c.edit(i)[0] = i;
    const auto cs = c;
    c.erase(10);
    c.edit(11)[0] = -11;
    CHECK(c.size() == 49 && !c.find(10) && (*c.find(11))[0] == -11 && (*cs.find(11))[0] == 11 && cs.size() == 50);
    fw::TiledMap<int, std::array<int, 4>, LowBits> d;
    for (int i = 0; i < 64; ++i) d.edit(i)[0] = i;
    for (int i = 0; i < 64; i += 2) d.erase(i);
    CHECK(d.size() == 32 && d.find(1) && !d.find(2) && (*d.find(63))[0] == 63);
}

TEST_CASE(changed_since) {
    Map a;
    for (int i = 0; i < 1000; ++i) a.edit(i)[0] = i;
    const Map old = a;
    a.edit(3)[0] = 33;
    a.edit(5000)[0] = 1;
    a.erase(9);
    std::map<int, bool> seen;  // key -> present now
    a.for_each_changed(old, [&](const int& k, const std::array<int, 4>* t) { seen[k] = t != nullptr; });
    CHECK((seen == std::map<int, bool>{{3, true}, {9, false}, {5000, true}}));
    seen.clear();
    a.for_each_changed(a, [&](const int& k, const std::array<int, 4>*) { seen[k] = true; });
    CHECK(seen.empty());
    fw::TiledMap<int, std::array<int, 4>, SameHash> c;
    for (int i = 0; i < 10; ++i) c.edit(i)[0] = i;
    const auto cold = c;
    c.edit(4)[0] = 0;
    c.erase(6);
    seen.clear();
    c.for_each_changed(cold, [&](const int& k, const std::array<int, 4>* t) { seen[k] = t != nullptr; });
    CHECK((seen == std::map<int, bool>{{4, true}, {6, false}}));
}

TEST_CASE(tile_accounting) {
    const auto base = fw::detail::tile_totals();
    {
        Map a;
        for (int i = 0; i < 10; ++i) a.edit(i);
        CHECK(fw::detail::tile_totals().tiles == base.tiles + 10);
        CHECK(fw::detail::tile_totals().bytes ==
              base.bytes + 10 * static_cast<std::int64_t>(sizeof(std::array<int, 4>)));
        Map b = a;  // shares: no new tiles
        CHECK(fw::detail::tile_totals().tiles == base.tiles + 10);
        b.edit(1);  // copied
        CHECK(fw::detail::tile_totals().tiles == base.tiles + 11);
        a.erase(1);  // b has its own copy of tile 1, so a's goes
        CHECK(fw::detail::tile_totals().tiles == base.tiles + 10);
    }
    CHECK(fw::detail::tile_totals().tiles == base.tiles);

    // A resource's account: binding counts its tiles there; copies keep them counted while they live
    fw::detail::TileAccount* acc = fw::detail::new_tile_account();
    {
        Grid g{0.1, {}, 0};
        for (int i = 0; i < 5; ++i) g.tiles.edit(i);
        fw::detail::BindFn bind{acc};
        fw::detail::cow_maps(g, bind);
        CHECK(acc->tiles.load() == 5);
        Grid reader = g;         // a reader keeps a copy
        reader.tiles.edit(100);  // its own new tile: not the resource's
        CHECK(acc->tiles.load() == 5);
        Grid next = g;  // a writer's copy keeps charging the resource
        fw::detail::AdoptFn adopt;
        fw::detail::cow_map_pairs(next, g, adopt);
        next.tiles.edit(1);
        next.tiles.edit(6);
        CHECK(acc->tiles.load() == 7);  // 5 shared + copy of 1 + new 6
        fw::detail::cow_maps(next, bind);
        g = next;  // the old version goes; reader still holds the old tile 1
        fw::detail::CountFn count;
        fw::detail::cow_maps(static_cast<const Grid&>(g), count);
        CHECK(count.tiles == 6 && acc->tiles.load() - count.tiles == 1);  // one retained, by the reader
        // A map assigned in from elsewhere is counted in the resource once bound
        Map foreign;
        for (int i = 0; i < 3; ++i) foreign.edit(50 + i);
        g.tiles = foreign;
        fw::detail::cow_maps(g, bind);
        // next's 6, the reader's old tile 1, and the 3 foreign ones (shared with `foreign`, counted once)
        CHECK(acc->tiles.load() == 10);
    }
    CHECK(acc->tiles.load() == 0);
    fw::detail::release(acc);
}

TEST_CASE(nested_cow_types) {
    Nested n{};
    n.grid.tiles.edit(1)[0] = 1;
    n.extra.edit(2).set(2.5);
    int maps = 0;
    MapCounter c{maps};
    fw::detail::cow_maps(n, c);
    CHECK(maps == 2);
    const Nested copy = n;
    n.extra.edit(2).set(3.5);
    CHECK(*copy.extra.find(2) == 2.5 && *n.extra.find(2) == 3.5);
}

int main() { return fwtest::run_all(); }

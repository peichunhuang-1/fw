// Tile accounts and owner tokens of fw::TiledMap (§4.4): one counter for the whole process, in the core library
#include "fw/tiled_map.hpp"

namespace fw::detail {

namespace {
std::atomic<std::int64_t> total_tiles{0}, total_bytes{0};
std::atomic<std::uint64_t> next_token{1};
}  // namespace

TileAccount* new_tile_account() { return new TileAccount(); }

void retain(TileAccount* a) { a->refs.fetch_add(1, std::memory_order_relaxed); }

void release(TileAccount* a) {
    if (a->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) delete a;
}

void charge(TileAccount* a, std::int64_t bytes) {
    a->tiles.fetch_add(1, std::memory_order_relaxed);
    a->bytes.fetch_add(bytes, std::memory_order_relaxed);
    total_tiles.fetch_add(1, std::memory_order_relaxed);
    total_bytes.fetch_add(bytes, std::memory_order_relaxed);
}

void uncharge(TileAccount* a, std::int64_t bytes) {
    a->tiles.fetch_sub(1, std::memory_order_relaxed);
    a->bytes.fetch_sub(bytes, std::memory_order_relaxed);
    total_tiles.fetch_sub(1, std::memory_order_relaxed);
    total_bytes.fetch_sub(bytes, std::memory_order_relaxed);
}

TileTotals tile_totals() { return {total_tiles.load(std::memory_order_relaxed), total_bytes.load(std::memory_order_relaxed)}; }

std::uint64_t new_cow_token() { return next_token.fetch_add(1, std::memory_order_relaxed); }

}  // namespace fw::detail

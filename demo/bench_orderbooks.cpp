
#include "OrderBookHeap.h"
#include "tick_orderbook.h"

#include <benchmark/benchmark.h>

#include <chrono>
#include <cstdint>
#include <random>
#include <vector>

namespace {

constexpr std::size_t kBatch = 64;        // operations per timed batch (add / match / cancel)
constexpr std::size_t kMixBatch = 10000;  // operations per timed batch (random mix)
constexpr Quantity kBigQty = 2'000'000'000u;  // resting "base" orders that never run out

using Clock = std::chrono::steady_clock;

// ---- Adapters: one small wrapper per book so the benchmarks are written once. ----------

struct TickBook {
    OrderBook book;
    TickBook(std::size_t capacity, Price levels) : book("AAPL", capacity, 1, levels, 1) {}
    Quantity add(const Order& o) { return book.add(o).remaining; }
    bool cancel(OrderId id) { return book.cancel(id); }
};

struct HeapBook {
    OrderBookHeap book;
    HeapBook(std::size_t capacity, Price /*levels*/) : book("AAPL", capacity) {}
    Quantity add(const Order& o) { return book.submitOrder(o).remaining; }
    bool cancel(OrderId id) { return book.cancel(id); }
};

// ---- Helpers ---------------------------------------------------------------------------

Order limitOrder(OrderId id, Side side, Price price, Quantity qty) {
    return Order("AAPL", qty, side, OrderType::Limit, price, id);
}
Order marketOrder(OrderId id, Side side, Quantity qty) {
    return Order("AAPL", qty, side, OrderType::Market, 0, id);
}

double secondsBetween(Clock::time_point a, Clock::time_point b) {
    return std::chrono::duration<double>(b - a).count();
}

// Resting base orders: buys at 1..mid-1 and sells at mid+1..L, `perLevel` orders on every
// level. Returns the orders in the order they were added.
template <class Book>
std::vector<Order> fillBase(Book& b, Price levels, int perLevel, Quantity qty, OrderId& nextId,
                            bool buys, bool sells) {
    const Price mid = levels / 2;
    std::vector<Order> added;
    if (buys) {
        for (Price p = 1; p < mid; ++p) {
            for (int k = 0; k < perLevel; ++k) {
                added.push_back(limitOrder(nextId++, Side::Buy, p, qty));
                b.add(added.back());
            }
        }
    }
    if (sells) {
        for (Price p = mid + 1; p <= levels; ++p) {
            for (int k = 0; k < perLevel; ++k) {
                added.push_back(limitOrder(nextId++, Side::Sell, p, qty));
                b.add(added.back());
            }
        }
    }
    return added;
}

void finish(benchmark::State& state, double timedSeconds, std::size_t opsPerIteration,
            std::uint64_t sink) {
    const double ops = static_cast<double>(state.iterations()) * static_cast<double>(opsPerIteration);
    state.SetItemsProcessed(static_cast<std::int64_t>(ops));
    state.counters["ns_per_op"] = timedSeconds * 1e9 / ops;
    benchmark::DoNotOptimize(sink);
}

// ---- 1. Add a resting order (no match) -------------------------------------------------
// Book: one resting order on every level of both sides. Timed: kBatch limit orders that land
// on existing levels and do not cross. Reset (untimed): cancel those kBatch orders.
template <class Book>
void BM_AddResting(benchmark::State& state) {
    const Price levels = state.range(0);
    const Price mid = levels / 2;
    Book book(static_cast<std::size_t>(levels) + kBatch + 16, levels);
    OrderId nextId = 1;
    fillBase(book, levels, 1, kBigQty, nextId, true, true);

    std::mt19937_64 rng(12345);
    std::vector<Order> batch;
    batch.reserve(kBatch);
    for (std::size_t i = 0; i < kBatch; ++i) {
        const bool buy = rng() & 1;
        const Price price = buy ? 1 + static_cast<Price>(rng() % static_cast<unsigned long>(mid - 1))
                                : mid + 1 + static_cast<Price>(rng() % static_cast<unsigned long>(levels - mid));
        batch.push_back(limitOrder(nextId++, buy ? Side::Buy : Side::Sell, price,
                                   static_cast<Quantity>(1 + rng() % 10)));
    }

    std::uint64_t sizeSum = 0;
    for (const Order& o : batch) sizeSum += o.size;

    std::uint64_t sink = 0;
    double timed = 0;
    for (auto _ : state) {
        const auto t0 = Clock::now();
        for (const Order& o : batch) sink += book.add(o);
        const auto t1 = Clock::now();
        const double s = secondsBetween(t0, t1);
        state.SetIterationTime(s);
        timed += s;
        for (const Order& o : batch) book.cancel(o.orderId);  // reset, not timed
    }
    // Sanity check: nothing may have traded, so every order kept its full size.
    if (sink != sizeSum * static_cast<std::uint64_t>(state.iterations())) {
        state.SkipWithError("AddResting: an order traded, the benchmark is not measuring what it says");
    }
    finish(state, timed, kBatch, sink);
}

// ---- 2. Add an order that matches -------------------------------------------------------
// Book: two resting sells of size 1 on every sell level. Timed: kBatch buy limit orders of
// size 1 at the top price, each fully matching the best resting sell (so a level empties
// every second order). Reset (untimed): add the consumed sells back.
template <class Book>
void BM_AddMatching(benchmark::State& state) {
    const Price levels = state.range(0);
    Book book(static_cast<std::size_t>(levels) * 2 + kBatch + 16, levels);
    OrderId nextId = 1;
    const std::vector<Order> sells = fillBase(book, levels, 2, 1, nextId, false, true);

    std::vector<Order> batch;
    batch.reserve(kBatch);
    for (std::size_t i = 0; i < kBatch; ++i) {
        batch.push_back(limitOrder(nextId++, Side::Buy, levels, 1));
    }

    std::uint64_t sink = 0;
    double timed = 0;
    for (auto _ : state) {
        const auto t0 = Clock::now();
        for (const Order& o : batch) sink += book.add(o);
        const auto t1 = Clock::now();
        const double s = secondsBetween(t0, t1);
        state.SetIterationTime(s);
        timed += s;
        // The kBatch best sells were consumed (lowest price first, oldest first): put them back.
        for (std::size_t i = 0; i < kBatch; ++i) book.add(sells[i]);
    }
    // Sanity check: every incoming order must have filled completely (remaining 0).
    if (sink != 0) {
        state.SkipWithError("AddMatching: an order did not fully match, the benchmark is not measuring what it says");
    }
    finish(state, timed, kBatch, sink);
    const double matches = static_cast<double>(kBatch) * state.iterations();
    state.counters["matches/sec"] = matches / timed;
}

// ---- 3. Cancel -------------------------------------------------------------------------
// Book: two resting orders on every level of both sides. Timed: cancel kBatch randomly chosen
// orders (some of them leave a level empty). Reset (untimed): add them back.
template <class Book>
void BM_Cancel(benchmark::State& state) {
    const Price levels = state.range(0);
    Book book(static_cast<std::size_t>(levels) * 2 + 16, levels);
    OrderId nextId = 1;
    const std::vector<Order> base = fillBase(book, levels, 2, kBigQty, nextId, true, true);

    std::mt19937_64 rng(777);
    std::vector<std::size_t> pick(base.size());
    for (std::size_t i = 0; i < pick.size(); ++i) pick[i] = i;
    std::shuffle(pick.begin(), pick.end(), rng);
    pick.resize(kBatch);

    std::uint64_t sink = 0;
    double timed = 0;
    for (auto _ : state) {
        const auto t0 = Clock::now();
        for (const std::size_t i : pick) sink += book.cancel(base[i].orderId);
        const auto t1 = Clock::now();
        const double s = secondsBetween(t0, t1);
        state.SetIterationTime(s);
        timed += s;
        for (const std::size_t i : pick) book.add(base[i]);  // reset, not timed
    }
    // Sanity check: every cancel must have found its order.
    if (sink != kBatch * static_cast<std::uint64_t>(state.iterations())) {
        state.SkipWithError("Cancel: a cancel did not find its order, the benchmark is not measuring what it says");
    }
    finish(state, timed, kBatch, sink);
}

// ---- 4. Random mix ---------------------------------------------------------------------
// Book: one huge resting order on every level of both sides (they never run out). Timed:
// kMixBatch operations, 55% limit orders priced within +-L/4 of the middle (many cross),
// 10% market orders, 35% cancels of a random earlier order from this batch (a cancel of an
// order that already traded does nothing). Reset (untimed): cancel every limit order of the batch.
enum class OpKind : std::uint8_t { Limit, Market, Cancel };
struct Op {
    OpKind kind;
    Order order;
    OrderId cancelId;
};

template <class Book>
void BM_RandomMix(benchmark::State& state) {
    const Price levels = state.range(0);
    const Price mid = levels / 2;
    const Price spread = std::max<Price>(2, levels / 4);
    Book book(static_cast<std::size_t>(levels) + kMixBatch + 16, levels);
    OrderId nextId = 1;
    fillBase(book, levels, 1, kBigQty, nextId, true, true);

    std::mt19937_64 rng(2024);
    std::vector<Op> ops;
    ops.reserve(kMixBatch);
    std::vector<OrderId> limitIds;
    for (std::size_t i = 0; i < kMixBatch; ++i) {
        const unsigned roll = static_cast<unsigned>(rng() % 100);
        const Side side = (rng() & 1) ? Side::Buy : Side::Sell;
        const Quantity qty = static_cast<Quantity>(1 + rng() % 10);
        if (roll < 55 || limitIds.empty()) {
            Price price = mid - spread + static_cast<Price>(rng() % static_cast<unsigned long>(2 * spread + 1));
            price = std::clamp<Price>(price, 1, levels);
            const OrderId id = nextId++;
            ops.push_back({OpKind::Limit, limitOrder(id, side, price, qty), 0});
            limitIds.push_back(id);
        } else if (roll < 65) {
            ops.push_back({OpKind::Market, marketOrder(nextId++, side, qty), 0});
        } else {
            ops.push_back({OpKind::Cancel, marketOrder(0, Side::Buy, 1),
                           limitIds[rng() % limitIds.size()]});
        }
    }

    std::uint64_t sink = 0;
    double timed = 0;
    for (auto _ : state) {
        const auto t0 = Clock::now();
        for (const Op& op : ops) {
            if (op.kind == OpKind::Cancel) {
                sink += book.cancel(op.cancelId);
            } else {
                sink += book.add(op.order);
            }
        }
        const auto t1 = Clock::now();
        const double s = secondsBetween(t0, t1);
        state.SetIterationTime(s);
        timed += s;
        for (const OrderId id : limitIds) book.cancel(id);  // reset, not timed
    }
    finish(state, timed, kMixBatch, sink);
}

}  // namespace

BENCHMARK_TEMPLATE(BM_AddResting, TickBook)->Arg(100)->Arg(1000)->Arg(10000)->UseManualTime();
BENCHMARK_TEMPLATE(BM_AddResting, HeapBook)->Arg(100)->Arg(1000)->Arg(10000)->UseManualTime();
BENCHMARK_TEMPLATE(BM_AddMatching, TickBook)->Arg(100)->Arg(1000)->Arg(10000)->UseManualTime();
BENCHMARK_TEMPLATE(BM_AddMatching, HeapBook)->Arg(100)->Arg(1000)->Arg(10000)->UseManualTime();
BENCHMARK_TEMPLATE(BM_Cancel, TickBook)->Arg(100)->Arg(1000)->Arg(10000)->UseManualTime();
BENCHMARK_TEMPLATE(BM_Cancel, HeapBook)->Arg(100)->Arg(1000)->Arg(10000)->UseManualTime();
BENCHMARK_TEMPLATE(BM_RandomMix, TickBook)->Arg(100)->Arg(1000)->Arg(10000)->UseManualTime();
BENCHMARK_TEMPLATE(BM_RandomMix, HeapBook)->Arg(100)->Arg(1000)->Arg(10000)->UseManualTime();

BENCHMARK_MAIN();
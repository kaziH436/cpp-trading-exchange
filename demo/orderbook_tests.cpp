//   1. Core behavior (matching, price priority, FIFO, market orders, pool, cancel)
//   2. Ladder specifics (price range and tick checks, best-level pointers, decimal conversion)
//   3. Randomized comparison against a simple reference book (actual one is complicated and may require beyond orderbook tests)
#include "tick_orderbook.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <random>
#include <utility>
#include <vector>

namespace {

using Status = OrderBook::SubmitStatus;


constexpr int kDecimals = 2;
constexpr Price kMinPrice = 8000;   // 80.00
constexpr Price kMaxPrice = 12000;  // 120.00
constexpr Price kTick = 10;         // 0.10

Order limit(const OrderBook& b, OrderId id, Side side, double price, Quantity qty) {
    return Order("AAPL", qty, side, OrderType::Limit, b.decToInt(price), id);
}

Order market(OrderId id, Side side, Quantity qty) {
    return Order("AAPL", qty, side, OrderType::Market, 0, id);
}

std::optional<double> bidOf(const OrderBook& b) {
    const auto p = b.bestBid();
    if (!p) return std::nullopt;
    return b.InttoDouble(*p);
}

std::optional<double> askOf(const OrderBook& b) {
    const auto p = b.bestAsk();
    if (!p) return std::nullopt;
    return b.InttoDouble(*p);
}

using D = std::optional<double>;

class LadderBookTest : public ::testing::Test {
protected:
    OrderBook book{"AAPL", 64, kMinPrice, kMaxPrice, kTick, kDecimals};
};

TEST_F(LadderBookTest, OrdersRestWhenNothingToMatch) {
    EXPECT_EQ(book.add(limit(book, 1, Side::Buy, 99.0, 10)).status, Status::RestingInBook);
    EXPECT_EQ(book.add(limit(book, 2, Side::Sell, 101.0, 7)).status, Status::RestingInBook);
    EXPECT_EQ(bidOf(book), D(99.0));
    EXPECT_EQ(askOf(book), D(101.0));
    EXPECT_EQ(book.restingOrderCount(), 2u);
}

TEST_F(LadderBookTest, ExactMatchFillsBothOrders) {
    book.add(limit(book, 1, Side::Sell, 100.0, 10));
    const auto result = book.add(limit(book, 2, Side::Buy, 100.0, 10));
    EXPECT_EQ(result.status, Status::FilledCompletely);
    EXPECT_EQ(result.remaining, 0u);
    EXPECT_EQ(book.restingOrderCount(), 0u);
    EXPECT_FALSE(book.bestAsk().has_value());
}

TEST_F(LadderBookTest, ExactMatchSellIncoming) {
    book.add(limit(book, 1, Side::Buy, 100.0, 10));
    EXPECT_EQ(book.add(limit(book, 2, Side::Sell, 100.0, 10)).status, Status::FilledCompletely);
    EXPECT_FALSE(book.bestBid().has_value());
}

TEST_F(LadderBookTest, IncomingLargerThanRestingRestsRemainder) {
    book.add(limit(book, 1, Side::Sell, 100.0, 4));
    const auto result = book.add(limit(book, 2, Side::Buy, 100.0, 10));
    EXPECT_EQ(result.status, Status::RestingInBook);
    EXPECT_EQ(result.remaining, 6u);
    EXPECT_EQ(bidOf(book), D(100.0));
    EXPECT_FALSE(book.bestAsk().has_value());
}

TEST_F(LadderBookTest, IncomingSmallerThanRestingLeavesRestingPartiallyFilled) {
    book.add(limit(book, 1, Side::Sell, 100.0, 10));
    EXPECT_EQ(book.add(limit(book, 2, Side::Buy, 100.0, 3)).status, Status::FilledCompletely);
    EXPECT_EQ(askOf(book), D(100.0));
    EXPECT_TRUE(book.cancel(1));
}

TEST_F(LadderBookTest, BuyTakesTheLowestAskFirst) {
    book.add(limit(book, 1, Side::Sell, 102.0, 5));
    book.add(limit(book, 2, Side::Sell, 100.0, 5));
    book.add(limit(book, 3, Side::Sell, 101.0, 5));
    EXPECT_EQ(book.add(limit(book, 4, Side::Buy, 102.0, 5)).status, Status::FilledCompletely);
    EXPECT_EQ(askOf(book), D(101.0));
    EXPECT_FALSE(book.cancel(2));  // the 100 ask was filled first
}

TEST_F(LadderBookTest, SellTakesTheHighestBidFirst) {
    book.add(limit(book, 1, Side::Buy, 98.0, 5));
    book.add(limit(book, 2, Side::Buy, 100.0, 5));
    book.add(limit(book, 3, Side::Buy, 99.0, 5));
    EXPECT_EQ(book.add(limit(book, 4, Side::Sell, 98.0, 5)).status, Status::FilledCompletely);
    EXPECT_EQ(bidOf(book), D(99.0));
    EXPECT_FALSE(book.cancel(2));
}

TEST_F(LadderBookTest, SamePriceIsFirstInFirstOut) {
    book.add(limit(book, 1, Side::Sell, 100.0, 5));
    book.add(limit(book, 2, Side::Sell, 100.0, 5));
    book.add(limit(book, 3, Side::Sell, 100.0, 5));
    book.add(limit(book, 4, Side::Buy, 100.0, 5));
    EXPECT_FALSE(book.cancel(1));
    book.add(limit(book, 5, Side::Buy, 100.0, 5));
    EXPECT_FALSE(book.cancel(2));
    EXPECT_TRUE(book.cancel(3));
}

TEST_F(LadderBookTest, LargeOrderSweepsSeveralPriceLevels) {
    book.add(limit(book, 1, Side::Sell, 100.0, 5));
    book.add(limit(book, 2, Side::Sell, 101.0, 5));
    book.add(limit(book, 3, Side::Sell, 102.0, 5));
    const auto result = book.add(limit(book, 4, Side::Buy, 101.0, 12));
    EXPECT_EQ(result.status, Status::RestingInBook);
    EXPECT_EQ(result.remaining, 2u);  // 100 and 101 consumed, 102 is above the limit
    EXPECT_EQ(askOf(book), D(102.0));
    EXPECT_EQ(bidOf(book), D(101.0));
}

TEST_F(LadderBookTest, MarketSellFillsAgainstBids) {
    book.add(limit(book, 1, Side::Buy, 100.0, 5));
    EXPECT_EQ(book.add(market(2, Side::Sell, 5)).status, Status::FilledCompletely);
    EXPECT_EQ(book.restingOrderCount(), 0u);
}

TEST_F(LadderBookTest, PoolFullIsReportedAndSlotsAreReused) {
    OrderBook small("AAPL", 2, kMinPrice, kMaxPrice, kTick, kDecimals);
    EXPECT_EQ(small.add(limit(small, 1, Side::Buy, 90.0, 1)).status, Status::RestingInBook);
    EXPECT_EQ(small.add(limit(small, 2, Side::Buy, 91.0, 1)).status, Status::RestingInBook);
    const auto result = small.add(limit(small, 3, Side::Buy, 92.0, 1));
    EXPECT_EQ(result.status, Status::PoolFull);
    EXPECT_EQ(result.remaining, 1u);
    EXPECT_TRUE(small.cancel(1));
    EXPECT_EQ(small.add(limit(small, 4, Side::Buy, 93.0, 1)).status, Status::RestingInBook);
}

TEST_F(LadderBookTest, SlotsAreReusedAfterFills) {
    OrderBook small("AAPL", 2, kMinPrice, kMaxPrice, kTick, kDecimals);
    OrderId id = 1;
    for (int round = 0; round < 50; ++round) {
        EXPECT_EQ(small.add(limit(small, id++, Side::Sell, 100.0, 2)).status, Status::RestingInBook);
        EXPECT_EQ(small.add(limit(small, id++, Side::Buy, 100.0, 2)).status, Status::FilledCompletely);
    }
    EXPECT_EQ(small.restingOrderCount(), 0u);
}

TEST_F(LadderBookTest, CancelOnlyOrderRemovesItsPrice) {
    book.add(limit(book, 1, Side::Buy, 100.0, 5));
    EXPECT_TRUE(book.cancel(1));
    EXPECT_FALSE(book.cancel(1));
    EXPECT_FALSE(book.bestBid().has_value());
}

TEST_F(LadderBookTest, CancelHeadMiddleAndTailOfOneLevel) {
    for (OrderId id = 1; id <= 4; ++id) {
        book.add(limit(book, id, Side::Sell, 100.0, 5));
    }
    EXPECT_TRUE(book.cancel(2));  // middle
    EXPECT_TRUE(book.cancel(4));  // tail
    EXPECT_TRUE(book.cancel(1));  // head
    EXPECT_EQ(book.restingOrderCount(), 1u);
    EXPECT_EQ(book.add(limit(book, 5, Side::Buy, 100.0, 5)).status, Status::FilledCompletely);
    EXPECT_EQ(book.restingOrderCount(), 0u);
}

TEST_F(LadderBookTest, CancelingAPriceInTheMiddleOfTheLadderKeepsBestPriceCorrect) {
    for (OrderId id = 1; id <= 10; ++id) {
        book.add(limit(book, id, Side::Sell, 100.0 + static_cast<double>(id), 1));
    }
    EXPECT_TRUE(book.cancel(5));
    EXPECT_TRUE(book.cancel(9));
    EXPECT_TRUE(book.cancel(3));
    const std::vector<double> expected{101.0, 102.0, 104.0, 106.0, 107.0, 108.0, 110.0};
    for (double p : expected) {
        EXPECT_EQ(askOf(book), D(p));
        EXPECT_EQ(book.add(market(1000 + static_cast<OrderId>(p), Side::Buy, 1)).status,
                  Status::FilledCompletely);
    }
    EXPECT_FALSE(book.bestAsk().has_value());
}

TEST_F(LadderBookTest, CancelingBidPricesKeepsMaxOrder) {
    for (OrderId id = 1; id <= 8; ++id) {
        book.add(limit(book, id, Side::Buy, 100.0 - static_cast<double>(id), 1));
    }
    EXPECT_TRUE(book.cancel(1));  // best bid 99 removed from the top
    EXPECT_EQ(bidOf(book), D(98.0));
    EXPECT_TRUE(book.cancel(4));
    EXPECT_TRUE(book.cancel(8));
    EXPECT_EQ(bidOf(book), D(98.0));
}

// 2. Ladder specifics

TEST(LadderConstruction, OneSlotLadderStillMatches) {
    OrderBook b("AAPL", 4, 10000, 10000, 1, kDecimals);  // 100.00 to 100.00
    EXPECT_EQ(b.add(limit(b, 1, Side::Sell, 100.0, 5)).status, Status::RestingInBook);
    EXPECT_EQ(askOf(b), D(100.0));
    EXPECT_EQ(b.add(limit(b, 2, Side::Buy, 100.0, 5)).status, Status::FilledCompletely);
    EXPECT_EQ(b.restingOrderCount(), 0u);
    EXPECT_FALSE(b.bestAsk().has_value());
}

TEST_F(LadderBookTest, PriceBelowTheLadderIsRejected) {
    const auto result = book.add(limit(book, 1, Side::Buy, 79.0, 10));
    EXPECT_EQ(result.status, Status::PriceOutOfRange);
    EXPECT_EQ(result.orderId, 1u);
    EXPECT_EQ(result.remaining, 10u);
    EXPECT_EQ(book.restingOrderCount(), 0u);
    EXPECT_FALSE(book.bestBid().has_value());
}

TEST_F(LadderBookTest, FirstAndLastTicksAreAccepted) {
    const double lowest = book.InttoDouble(kMinPrice);
    const double highest = book.InttoDouble(kMaxPrice);
    EXPECT_EQ(book.add(limit(book, 1, Side::Buy, lowest, 1)).status, Status::RestingInBook);
    EXPECT_EQ(book.add(limit(book, 2, Side::Sell, highest, 1)).status, Status::RestingInBook);
    EXPECT_EQ(bidOf(book), D(80.0));
    EXPECT_EQ(askOf(book), D(120.0));
}

TEST_F(LadderBookTest, AnOutOfRangeOrderDoesNotUseAPoolSlot) {
    OrderBook small("AAPL", 1, kMinPrice, kMaxPrice, kTick, kDecimals);
    EXPECT_EQ(small.add(limit(small, 1, Side::Buy, 125.0, 1)).status, Status::PriceOutOfRange);
    EXPECT_EQ(small.add(limit(small, 2, Side::Buy, 100.0, 1)).status, Status::RestingInBook);
}

TEST_F(LadderBookTest, AMarketOrderIsNotCheckedAgainstTheLadder) {
    // Market orders carry price 0, which is below this ladder, and must still trade.
    book.add(limit(book, 1, Side::Sell, 100.0, 5));
    EXPECT_EQ(book.add(market(2, Side::Buy, 5)).status, Status::FilledCompletely);
}

TEST(LadderTicks, ALadderWhoseMinimumIsNotZeroIndexesCorrectly) {
    OrderBook b("AAPL", 16, 9997, 10005, 1, kDecimals);  // 99.97 to 100.05, tick 0.01
    b.add(limit(b, 1, Side::Buy, 99.98, 4));
    b.add(limit(b, 2, Side::Buy, 100.0, 7));
    b.add(limit(b, 3, Side::Buy, 100.0, 5));
    b.add(limit(b, 4, Side::Buy, 100.01, 2));
    b.add(limit(b, 5, Side::Sell, 100.02, 3));
    b.add(limit(b, 6, Side::Sell, 100.03, 1));
    b.add(limit(b, 7, Side::Sell, 100.05, 6));
    EXPECT_EQ(bidOf(b), D(100.01));
    EXPECT_EQ(askOf(b), D(100.02));
}

TEST_F(LadderBookTest, RestingAtANewBestPriceMovesTheBestPointer) {
    book.add(limit(book, 1, Side::Buy, 90.0, 1));
    EXPECT_EQ(bidOf(book), D(90.0));
    book.add(limit(book, 2, Side::Buy, 95.0, 1));
    EXPECT_EQ(bidOf(book), D(95.0));
    book.add(limit(book, 3, Side::Buy, 92.0, 1));  // worse than the best: no change
    EXPECT_EQ(bidOf(book), D(95.0));

    book.add(limit(book, 4, Side::Sell, 110.0, 1));
    EXPECT_EQ(askOf(book), D(110.0));
    book.add(limit(book, 5, Side::Sell, 105.0, 1));
    EXPECT_EQ(askOf(book), D(105.0));
    book.add(limit(book, 6, Side::Sell, 108.0, 1));  // worse than the best: no change
    EXPECT_EQ(askOf(book), D(105.0));
}

TEST_F(LadderBookTest, BestBidStepsDownPastEmptySlotsWhenCanceled) {
    book.add(limit(book, 1, Side::Buy, 82.0, 1));
    book.add(limit(book, 2, Side::Buy, 90.0, 1));
    book.add(limit(book, 3, Side::Buy, 100.0, 1));
    EXPECT_TRUE(book.cancel(3));
    EXPECT_EQ(bidOf(book), D(90.0));
    EXPECT_TRUE(book.cancel(2));
    EXPECT_EQ(bidOf(book), D(82.0));
    EXPECT_TRUE(book.cancel(1));
    EXPECT_FALSE(book.bestBid().has_value());
}

TEST_F(LadderBookTest, BestAskStepsUpPastEmptySlotsWhenCanceled) {
    book.add(limit(book, 1, Side::Sell, 118.0, 1));
    book.add(limit(book, 2, Side::Sell, 110.0, 1));
    book.add(limit(book, 3, Side::Sell, 100.0, 1));
    EXPECT_TRUE(book.cancel(3));
    EXPECT_EQ(askOf(book), D(110.0));
    EXPECT_TRUE(book.cancel(2));
    EXPECT_EQ(askOf(book), D(118.0));
    EXPECT_TRUE(book.cancel(1));
    EXPECT_FALSE(book.bestAsk().has_value());
}

TEST_F(LadderBookTest, BestPointersStepOutwardWhenLevelsAreFilled) {
    book.add(limit(book, 1, Side::Sell, 100.0, 1));
    book.add(limit(book, 2, Side::Sell, 105.0, 1));
    book.add(limit(book, 3, Side::Sell, 115.0, 1));
    book.add(limit(book, 4, Side::Buy, 95.0, 1));
    book.add(limit(book, 5, Side::Buy, 90.0, 1));
    book.add(limit(book, 6, Side::Buy, 85.0, 1));

    EXPECT_EQ(book.add(market(10, Side::Buy, 1)).status, Status::FilledCompletely);
    EXPECT_EQ(askOf(book), D(105.0));
    EXPECT_EQ(book.add(market(11, Side::Buy, 1)).status, Status::FilledCompletely);
    EXPECT_EQ(askOf(book), D(115.0));

    EXPECT_EQ(book.add(market(12, Side::Sell, 1)).status, Status::FilledCompletely);
    EXPECT_EQ(bidOf(book), D(90.0));
    EXPECT_EQ(book.add(market(13, Side::Sell, 1)).status, Status::FilledCompletely);
    EXPECT_EQ(bidOf(book), D(85.0));
}

TEST_F(LadderBookTest, CancelingANonBestLevelLeavesTheBestPointerAlone) {
    book.add(limit(book, 1, Side::Buy, 100.0, 1));
    book.add(limit(book, 2, Side::Buy, 90.0, 1));
    book.add(limit(book, 3, Side::Sell, 110.0, 1));
    book.add(limit(book, 4, Side::Sell, 119.0, 1));
    EXPECT_TRUE(book.cancel(2));
    EXPECT_TRUE(book.cancel(4));
    EXPECT_EQ(bidOf(book), D(100.0));
    EXPECT_EQ(askOf(book), D(110.0));
}

TEST_F(LadderBookTest, CancelingOneOfTwoOrdersAtABestPriceKeepsThatLevel) {
    book.add(limit(book, 1, Side::Buy, 100.0, 1));
    book.add(limit(book, 2, Side::Buy, 100.0, 1));
    book.add(limit(book, 3, Side::Buy, 95.0, 1));
    EXPECT_TRUE(book.cancel(1));
    EXPECT_EQ(bidOf(book), D(100.0));
    EXPECT_TRUE(book.cancel(2));
    EXPECT_EQ(bidOf(book), D(95.0));
}

TEST_F(LadderBookTest, AnEmptiedSlotCanBeUsedAgain) {
    book.add(limit(book, 1, Side::Sell, 100.0, 5));
    EXPECT_EQ(book.add(limit(book, 2, Side::Buy, 100.0, 5)).status, Status::FilledCompletely);
    EXPECT_FALSE(book.bestAsk().has_value());
    EXPECT_EQ(book.add(limit(book, 3, Side::Sell, 100.0, 3)).status, Status::RestingInBook);
    EXPECT_EQ(askOf(book), D(100.0));
    EXPECT_EQ(book.add(limit(book, 4, Side::Buy, 100.0, 3)).status, Status::FilledCompletely);
    EXPECT_EQ(book.restingOrderCount(), 0u);
}

// Decimal conversion

TEST(LadderConversion, DecimalToIntegerAndBack) {
    OrderBook b("AAPL", 4, kMinPrice, kMaxPrice, kTick, 2);
    EXPECT_EQ(b.decToInt(80.1), 8010);
    EXPECT_EQ(b.decToInt(80.01), 8001);
    EXPECT_EQ(b.decToInt(1.15), 115);  // plain truncation would give 114
    EXPECT_DOUBLE_EQ(b.InttoDouble(8010), 80.1);
    EXPECT_DOUBLE_EQ(b.InttoDouble(8001), 80.01);
}

TEST(LadderConversion, DecimalsSettingChangesTheScale) {
    OrderBook tenths("AAPL", 4, 800, 1200, 1, 1);
    EXPECT_EQ(tenths.decToInt(80.1), 801);
    EXPECT_DOUBLE_EQ(tenths.InttoDouble(801), 80.1);

    OrderBook cents("AAPL", 4, 8000, 12000, 1, 2);
    EXPECT_EQ(cents.decToInt(80.1), 8010);
    EXPECT_DOUBLE_EQ(cents.InttoDouble(8010), 80.1);
}

TEST(LadderConversion, FinerPriceOrdersBelowCoarserPrice) {
    OrderBook b("AAPL", 8, 8000, 12000, 1, 2);
    b.add(limit(b, 1, Side::Buy, 80.01, 1));
    b.add(limit(b, 2, Side::Buy, 80.1, 1));
    EXPECT_EQ(bidOf(b), D(80.1));
    EXPECT_TRUE(b.cancel(2));
    EXPECT_EQ(bidOf(b), D(80.01));
}

TEST(LadderConversion, SmallerDecimalDoesNotCrossLargerOne) {
    OrderBook b("AAPL", 8, 8000, 12000, 1, 2);
    b.add(limit(b, 1, Side::Sell, 80.1, 5));
    EXPECT_EQ(b.add(limit(b, 2, Side::Buy, 80.01, 5)).status, Status::RestingInBook);
    EXPECT_EQ(b.restingOrderCount(), 2u);
    EXPECT_EQ(b.add(limit(b, 3, Side::Buy, 80.1, 5)).status, Status::FilledCompletely);
    EXPECT_EQ(b.restingOrderCount(), 1u);
}

TEST(LadderConversion, PriceOffTheTickIsRejected) {
    OrderBook b("AAPL", 4, kMinPrice, kMaxPrice, kTick, 2);  // tick 0.10
    EXPECT_EQ(b.add(limit(b, 1, Side::Buy, 80.11, 1)).status, Status::PriceOutOfRange);
    EXPECT_EQ(b.add(limit(b, 2, Side::Buy, 80.1, 1)).status, Status::RestingInBook);
    EXPECT_EQ(bidOf(b), D(80.1));
}

// =====================================================================================
// 3. Randomized comparison against a simple reference book
// =====================================================================================
// The reference book keeps every resting order in a plain list and, for every match,
// searches the whole list for the best price, breaking ties by arrival sequence.

class ReferenceBook {
public:
    struct Resting {
        OrderId id;
        Side side;
        Price price;
        Quantity remaining;
        std::uint64_t sequence;  // lower = earlier in line
    };

    std::pair<Status, Quantity> submit(OrderId id, Side side, OrderType type, Price price,
                                       Quantity quantity) {
        Quantity remaining = quantity;
        std::vector<Resting>& opposite = (side == Side::Buy) ? sells_ : buys_;

        while (remaining > 0) {
            const auto best = bestOf(opposite);
            if (best == opposite.end()) break;
            const bool priceOk = type == OrderType::Market ||
                                 (side == Side::Buy ? best->price <= price : best->price >= price);
            if (!priceOk) break;

            const Quantity amount = std::min(remaining, best->remaining);
            remaining -= amount;
            best->remaining -= amount;
            if (best->remaining == 0) {
                opposite.erase(best);
            }
        }

        if (remaining == 0) {
            return {Status::FilledCompletely, 0};
        }
        if (type == OrderType::Limit) {
            (side == Side::Buy ? buys_ : sells_)
                .push_back(Resting{id, side, price, remaining, ++sequence_});
            return {Status::RestingInBook, remaining};
        }
        return {Status::MarketRemainderCanceled, remaining};
    }

    bool cancel(OrderId id) {
        return eraseById(buys_, id) || eraseById(sells_, id);
    }

    std::size_t restingCount() const { return buys_.size() + sells_.size(); }
    std::optional<Price> bestBid() const {
        if (buys_.empty()) return std::nullopt;
        Price best = buys_.front().price;
        for (const Resting& r : buys_) best = std::max(best, r.price);
        return best;
    }
    std::optional<Price> bestAsk() const {
        if (sells_.empty()) return std::nullopt;
        Price best = sells_.front().price;
        for (const Resting& r : sells_) best = std::min(best, r.price);
        return best;
    }

private:
    // Best order of one side: best price first (highest for buys, lowest for sells), then the
    // earliest sequence. The side is found from the orders themselves.
    static std::vector<Resting>::iterator bestOf(std::vector<Resting>& orders) {
        auto best = orders.end();
        for (auto it = orders.begin(); it != orders.end(); ++it) {
            if (best == orders.end()) {
                best = it;
                continue;
            }
            const bool betterPrice = (it->side == Side::Buy) ? it->price > best->price
                                                             : it->price < best->price;
            if (betterPrice || (it->price == best->price && it->sequence < best->sequence)) {
                best = it;
            }
        }
        return best;
    }

    static bool eraseById(std::vector<Resting>& orders, OrderId id) {
        const auto it = std::find_if(orders.begin(), orders.end(),
                                     [id](const Resting& r) { return r.id == id; });
        if (it == orders.end()) return false;
        orders.erase(it);
        return true;
    }

    std::vector<Resting> buys_;
    std::vector<Resting> sells_;
    std::uint64_t sequence_ = 0;
};

TEST(LadderBookRandomized, MatchesTheReferenceBookOnEveryOperation) {
    // Ladder from 90.00 to 110.00 in steps of 1.00, stored as cents.
    constexpr Price kRandomMin = 9000;
    constexpr Price kRandomMax = 11000;
    OrderBook book("AAPL", 50000, kRandomMin, kRandomMax, 100, 2);
    ReferenceBook reference;
    std::mt19937_64 rng(424242);
    OrderId nextId = 1;

    for (int step = 0; step < 30000; ++step) {
        const auto roll = rng() % 100;
        if (nextId > 1 && roll < 10) {
            const OrderId id = 1 + rng() % (nextId - 1);
            ASSERT_EQ(book.cancel(id), reference.cancel(id)) << "step " << step;
        } else {
            const OrderId id = nextId++;
            const Side side = (rng() & 1) ? Side::Buy : Side::Sell;
            const Quantity quantity = static_cast<Quantity>(1 + rng() % 30);
            const bool isMarket = (rng() % 25) == 0;
            // Dollar prices from 85.0 to 115.0, some of them outside the ladder.
            const double priceDollars = static_cast<double>(85 + rng() % 31);
            const Price price = book.decToInt(priceDollars);
            const Order order = isMarket ? market(id, side, quantity)
                                         : limit(book, id, side, priceDollars, quantity);
            const auto got = book.add(order);

            if (!isMarket && (price < kRandomMin || price > kRandomMax)) {
                ASSERT_EQ(static_cast<int>(got.status), static_cast<int>(Status::PriceOutOfRange))
                    << "step " << step;
                ASSERT_EQ(got.remaining, quantity) << "step " << step;
            } else {
                const auto want = reference.submit(
                    id, side, isMarket ? OrderType::Market : OrderType::Limit, price, quantity);
                ASSERT_EQ(static_cast<int>(got.status), static_cast<int>(want.first)) << "step " << step;
                ASSERT_EQ(got.remaining, want.second) << "step " << step;
            }
        }

        ASSERT_EQ(book.restingOrderCount(), reference.restingCount()) << "step " << step;
        ASSERT_EQ(book.bestBid(), reference.bestBid()) << "step " << step;
        ASSERT_EQ(book.bestAsk(), reference.bestAsk()) << "step " << step;
        if (book.bestBid() && book.bestAsk()) {
            ASSERT_LT(book.InttoDouble(*book.bestBid()), book.InttoDouble(*book.bestAsk()))
                << "crossed book at step " << step;
        }
    }
}

}  
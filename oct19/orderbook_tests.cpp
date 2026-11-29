// Google Test suite for the tick-indexed ladder order book (OrderBook in order_book.h).
//
// Sections:
//   1. Core behavior (matching, price priority, FIFO, market orders, pool, cancel)
//   2. Ladder specifics (price range and tick checks, best-level pointers, level counts)
//   3. Randomized comparison against a deliberately simple reference book
//
// The heap-only features (update, disconnect, self-trade prevention, Order::setRemaining)
// are not part of the ladder book, so their tests are not included here.

#include "order_book.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using Status = OrderBook::SubmitStatus;

// Default ladder used by most tests: prices 80..120, one unit per tick.
constexpr Price kMinPrice = 80;
constexpr Price kMaxPrice = 120;
constexpr Price kTick = 1;

// Orders default to client 1. Tests that need several clients pass one explicitly.
Order limit(OrderId id, Side side, Price price, Quantity qty, ClientId client = 1,
            const char* ticker = "AAPL") {
    return Order(ticker, qty, side, OrderType::Limit, price, client, id);
}

Order market(OrderId id, Side side, Quantity qty, ClientId client = 1) {
    return Order("AAPL", qty, side, OrderType::Market, 0, client, id);
}

class LadderBookTest : public ::testing::Test {
protected:
    OrderBook book{"AAPL", 64, kMinPrice, kMaxPrice, kTick};
};

// =====================================================================================
// 1. Core behavior
// =====================================================================================

TEST_F(LadderBookTest, StartsEmpty) {
    EXPECT_EQ(book.ticker(), "AAPL");
    EXPECT_EQ(book.restingOrderCount(), 0u);
    EXPECT_EQ(book.heldMarketRemainderCount(), 0u);
    EXPECT_FALSE(book.bestBid().has_value());
    EXPECT_FALSE(book.bestAsk().has_value());
    EXPECT_EQ(book.priceLevelCount(Side::Buy), 0u);
    EXPECT_EQ(book.priceLevelCount(Side::Sell), 0u);
}

TEST_F(LadderBookTest, InvalidTickerThrows) {
    EXPECT_THROW(OrderBook("", 4, kMinPrice, kMaxPrice, kTick), std::invalid_argument);
    EXPECT_THROW(OrderBook("TOOLONGXX", 4, kMinPrice, kMaxPrice, kTick), std::invalid_argument);
}

TEST_F(LadderBookTest, WrongTickerIsIgnored) {
    const auto result = book.submitOrder(limit(1, Side::Buy, 100, 10, 1, "MSFT"));
    EXPECT_EQ(result.status, Status::IgnoredWrongTicker);
    EXPECT_EQ(result.orderId, 1u);
    EXPECT_EQ(result.remaining, 10u);
    EXPECT_EQ(book.restingOrderCount(), 0u);
}

TEST_F(LadderBookTest, OrdersRestWhenNothingToMatch) {
    EXPECT_EQ(book.submitOrder(limit(1, Side::Buy, 99, 10)).status, Status::RestingInBook);
    EXPECT_EQ(book.submitOrder(limit(2, Side::Sell, 101, 7)).status, Status::RestingInBook);
    EXPECT_EQ(book.bestBid(), std::optional<Price>(99));
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(101));
    EXPECT_EQ(book.restingOrderCount(), 2u);
}

TEST_F(LadderBookTest, ExactMatchFillsBothOrders) {
    book.submitOrder(limit(1, Side::Sell, 100, 10, 1));
    const auto result = book.submitOrder(limit(2, Side::Buy, 100, 10, 2));
    EXPECT_EQ(result.status, Status::FilledCompletely);
    EXPECT_EQ(result.remaining, 0u);
    EXPECT_EQ(book.restingOrderCount(), 0u);
    EXPECT_EQ(book.priceLevelCount(Side::Sell), 0u);
}

TEST_F(LadderBookTest, ExactMatchSellIncoming) {
    book.submitOrder(limit(1, Side::Buy, 100, 10, 1));
    EXPECT_EQ(book.submitOrder(limit(2, Side::Sell, 100, 10, 2)).status, Status::FilledCompletely);
    EXPECT_FALSE(book.bestBid().has_value());
}

TEST_F(LadderBookTest, IncomingLargerThanRestingRestsRemainder) {
    book.submitOrder(limit(1, Side::Sell, 100, 4, 1));
    const auto result = book.submitOrder(limit(2, Side::Buy, 100, 10, 2));
    EXPECT_EQ(result.status, Status::RestingInBook);
    EXPECT_EQ(result.remaining, 6u);
    EXPECT_EQ(book.bestBid(), std::optional<Price>(100));
    EXPECT_FALSE(book.bestAsk().has_value());
}

TEST_F(LadderBookTest, IncomingSmallerThanRestingLeavesRestingPartiallyFilled) {
    book.submitOrder(limit(1, Side::Sell, 100, 10, 1));
    EXPECT_EQ(book.submitOrder(limit(2, Side::Buy, 100, 3, 2)).status, Status::FilledCompletely);
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(100));
    EXPECT_TRUE(book.cancel(1));
}

TEST_F(LadderBookTest, BuyTakesTheLowestAskFirst) {
    book.submitOrder(limit(1, Side::Sell, 102, 5, 1));
    book.submitOrder(limit(2, Side::Sell, 100, 5, 1));
    book.submitOrder(limit(3, Side::Sell, 101, 5, 1));
    EXPECT_EQ(book.submitOrder(limit(4, Side::Buy, 102, 5, 2)).status, Status::FilledCompletely);
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(101));
    EXPECT_FALSE(book.cancel(2));  // the 100 ask was filled first
}

TEST_F(LadderBookTest, SellTakesTheHighestBidFirst) {
    book.submitOrder(limit(1, Side::Buy, 98, 5, 1));
    book.submitOrder(limit(2, Side::Buy, 100, 5, 1));
    book.submitOrder(limit(3, Side::Buy, 99, 5, 1));
    EXPECT_EQ(book.submitOrder(limit(4, Side::Sell, 98, 5, 2)).status, Status::FilledCompletely);
    EXPECT_EQ(book.bestBid(), std::optional<Price>(99));
    EXPECT_FALSE(book.cancel(2));
}

TEST_F(LadderBookTest, SamePriceIsFirstInFirstOut) {
    book.submitOrder(limit(1, Side::Sell, 100, 5, 1));
    book.submitOrder(limit(2, Side::Sell, 100, 5, 1));
    book.submitOrder(limit(3, Side::Sell, 100, 5, 1));
    EXPECT_EQ(book.priceLevelCount(Side::Sell), 1u);
    book.submitOrder(limit(4, Side::Buy, 100, 5, 2));
    EXPECT_FALSE(book.cancel(1));
    book.submitOrder(limit(5, Side::Buy, 100, 5, 2));
    EXPECT_FALSE(book.cancel(2));
    EXPECT_TRUE(book.cancel(3));
}

TEST_F(LadderBookTest, LargeOrderSweepsSeveralPriceLevels) {
    book.submitOrder(limit(1, Side::Sell, 100, 5, 1));
    book.submitOrder(limit(2, Side::Sell, 101, 5, 1));
    book.submitOrder(limit(3, Side::Sell, 102, 5, 1));
    const auto result = book.submitOrder(limit(4, Side::Buy, 101, 12, 2));
    EXPECT_EQ(result.status, Status::RestingInBook);
    EXPECT_EQ(result.remaining, 2u);  // 100 and 101 consumed, 102 is above the limit
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(102));
    EXPECT_EQ(book.bestBid(), std::optional<Price>(101));
}

TEST_F(LadderBookTest, MarketOrdersFillAndHoldRemainder) {
    book.submitOrder(limit(1, Side::Sell, 100, 5, 1));
    book.submitOrder(limit(2, Side::Sell, 101, 5, 1));
    EXPECT_EQ(book.submitOrder(market(3, Side::Buy, 8, 2)).status, Status::FilledCompletely);
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(101));

    const auto held = book.submitOrder(market(4, Side::Buy, 10, 2));
    EXPECT_EQ(held.status, Status::MarketRemainderHeld);
    EXPECT_EQ(held.remaining, 8u);  // only 2 shares were left to take
    EXPECT_EQ(book.heldMarketRemainderCount(), 1u);
    EXPECT_FALSE(book.cancel(4));  // held orders are not cancelable
}

TEST_F(LadderBookTest, MarketSellFillsAgainstBids) {
    book.submitOrder(limit(1, Side::Buy, 100, 5, 1));
    EXPECT_EQ(book.submitOrder(market(2, Side::Sell, 5, 2)).status, Status::FilledCompletely);
    EXPECT_EQ(book.restingOrderCount(), 0u);
}

TEST_F(LadderBookTest, PoolFullIsReportedAndSlotsAreReused) {
    OrderBook small("AAPL", 2, kMinPrice, kMaxPrice, kTick);
    EXPECT_EQ(small.submitOrder(limit(1, Side::Buy, 90, 1)).status, Status::RestingInBook);
    EXPECT_EQ(small.submitOrder(limit(2, Side::Buy, 91, 1)).status, Status::RestingInBook);
    const auto result = small.submitOrder(limit(3, Side::Buy, 92, 1));
    EXPECT_EQ(result.status, Status::PoolFull);
    EXPECT_EQ(result.remaining, 1u);
    EXPECT_TRUE(small.cancel(1));
    EXPECT_EQ(small.submitOrder(limit(4, Side::Buy, 93, 1)).status, Status::RestingInBook);
}

TEST_F(LadderBookTest, SlotsAreReusedAfterFills) {
    OrderBook small("AAPL", 3, kMinPrice, kMaxPrice, kTick);
    OrderId id = 1;
    for (int round = 0; round < 50; ++round) {
        EXPECT_EQ(small.submitOrder(limit(id++, Side::Sell, 100, 2, 1)).status, Status::RestingInBook);
        EXPECT_EQ(small.submitOrder(limit(id++, Side::Buy, 100, 2, 2)).status, Status::FilledCompletely);
    }
    EXPECT_EQ(small.restingOrderCount(), 0u);
}

TEST_F(LadderBookTest, CancelUnknownIdReturnsFalse) {
    EXPECT_FALSE(book.cancel(12345));
}

TEST_F(LadderBookTest, CancelOnlyOrderRemovesItsPrice) {
    book.submitOrder(limit(1, Side::Buy, 100, 5));
    EXPECT_TRUE(book.cancel(1));
    EXPECT_FALSE(book.cancel(1));
    EXPECT_EQ(book.priceLevelCount(Side::Buy), 0u);
    EXPECT_FALSE(book.bestBid().has_value());
}

TEST_F(LadderBookTest, CancelHeadMiddleAndTailOfOneLevel) {
    for (OrderId id = 1; id <= 4; ++id) {
        book.submitOrder(limit(id, Side::Sell, 100, 5, 1));
    }
    EXPECT_TRUE(book.cancel(2));  // middle
    EXPECT_TRUE(book.cancel(4));  // tail
    EXPECT_TRUE(book.cancel(1));  // head
    EXPECT_EQ(book.restingOrderCount(), 1u);
    EXPECT_EQ(book.submitOrder(limit(5, Side::Buy, 100, 5, 2)).status, Status::FilledCompletely);
    EXPECT_EQ(book.restingOrderCount(), 0u);
}

TEST_F(LadderBookTest, CancelingAPriceInTheMiddleOfTheLadderKeepsBestPriceCorrect) {
    for (OrderId id = 1; id <= 10; ++id) {
        book.submitOrder(limit(id, Side::Sell, 100 + static_cast<Price>(id), 1, 1));
    }
    EXPECT_TRUE(book.cancel(5));
    EXPECT_TRUE(book.cancel(9));
    EXPECT_TRUE(book.cancel(3));
    EXPECT_EQ(book.priceLevelCount(Side::Sell), 7u);
    const std::vector<Price> expected{101, 102, 104, 106, 107, 108, 110};
    for (Price p : expected) {
        EXPECT_EQ(book.bestAsk(), std::optional<Price>(p));
        EXPECT_EQ(book.submitOrder(market(1000 + static_cast<OrderId>(p), Side::Buy, 1, 2)).status,
                  Status::FilledCompletely);
    }
    EXPECT_FALSE(book.bestAsk().has_value());
}

TEST_F(LadderBookTest, CancelingBidPricesKeepsMaxOrder) {
    for (OrderId id = 1; id <= 8; ++id) {
        book.submitOrder(limit(id, Side::Buy, 100 - static_cast<Price>(id), 1, 1));
    }
    EXPECT_TRUE(book.cancel(1));  // best bid 99 removed from the top
    EXPECT_EQ(book.bestBid(), std::optional<Price>(98));
    EXPECT_TRUE(book.cancel(4));
    EXPECT_TRUE(book.cancel(8));
    EXPECT_EQ(book.bestBid(), std::optional<Price>(98));
    EXPECT_EQ(book.priceLevelCount(Side::Buy), 5u);
}

// =====================================================================================
// 2. Ladder specifics
// =====================================================================================

TEST(LadderConstruction, RejectsAnInvalidTickSizeOrRange) {
    EXPECT_THROW(OrderBook("AAPL", 4, 100, 200, 0), std::invalid_argument);   // tick of zero
    EXPECT_THROW(OrderBook("AAPL", 4, 200, 100, 1), std::invalid_argument);   // max below min
    EXPECT_NO_THROW(OrderBook("AAPL", 4, 100, 100, 1));                       // a one-slot ladder
}

TEST(LadderConstruction, OneSlotLadderStillMatches) {
    OrderBook b("AAPL", 4, 100, 100, 1);
    EXPECT_EQ(b.submitOrder(limit(1, Side::Sell, 100, 5)).status, Status::RestingInBook);
    EXPECT_EQ(b.bestAsk(), std::optional<Price>(100));
    EXPECT_EQ(b.submitOrder(limit(2, Side::Buy, 100, 5, 2)).status, Status::FilledCompletely);
    EXPECT_EQ(b.restingOrderCount(), 0u);
    EXPECT_FALSE(b.bestAsk().has_value());
}

TEST_F(LadderBookTest, PriceBelowTheLadderIsRejected) {
    const auto result = book.submitOrder(limit(1, Side::Buy, kMinPrice - 1, 10));
    EXPECT_EQ(result.status, Status::PriceOutOfRange);
    EXPECT_EQ(result.orderId, 1u);
    EXPECT_EQ(result.remaining, 10u);
    EXPECT_EQ(book.restingOrderCount(), 0u);
    EXPECT_FALSE(book.bestBid().has_value());
}

TEST_F(LadderBookTest, PriceAboveTheLadderIsRejected) {
    const auto result = book.submitOrder(limit(1, Side::Sell, kMaxPrice + 1, 10));
    EXPECT_EQ(result.status, Status::PriceOutOfRange);
    EXPECT_EQ(result.remaining, 10u);
    EXPECT_EQ(book.restingOrderCount(), 0u);
    EXPECT_FALSE(book.bestAsk().has_value());
}

TEST_F(LadderBookTest, FirstAndLastTicksAreAccepted) {
    EXPECT_EQ(book.submitOrder(limit(1, Side::Buy, kMinPrice, 1)).status, Status::RestingInBook);
    EXPECT_EQ(book.submitOrder(limit(2, Side::Sell, kMaxPrice, 1)).status, Status::RestingInBook);
    EXPECT_EQ(book.bestBid(), std::optional<Price>(kMinPrice));
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(kMaxPrice));
}

TEST_F(LadderBookTest, AnOutOfRangeOrderDoesNotUseAPoolSlot) {
    OrderBook small("AAPL", 1, kMinPrice, kMaxPrice, kTick);
    EXPECT_EQ(small.submitOrder(limit(1, Side::Buy, kMaxPrice + 5, 1)).status, Status::PriceOutOfRange);
    EXPECT_EQ(small.submitOrder(limit(2, Side::Buy, 100, 1)).status, Status::RestingInBook);
}

TEST_F(LadderBookTest, AMarketOrderIsNotCheckedAgainstTheLadder) {
    // Market orders carry price 0, which is below this ladder, and must still trade.
    book.submitOrder(limit(1, Side::Sell, 100, 5));
    EXPECT_EQ(book.submitOrder(market(2, Side::Buy, 5, 2)).status, Status::FilledCompletely);
}

TEST(LadderTicks, OffTickPricesAreRejectedAndOnTickPricesWork) {
    OrderBook b("AAPL", 16, 100, 200, 5);  // valid prices: 100, 105, ..., 200
    EXPECT_EQ(b.submitOrder(limit(1, Side::Buy, 103, 1)).status, Status::PriceOutOfRange);
    EXPECT_EQ(b.submitOrder(limit(2, Side::Buy, 101, 1)).status, Status::PriceOutOfRange);
    EXPECT_EQ(b.submitOrder(limit(3, Side::Buy, 105, 1)).status, Status::RestingInBook);
    EXPECT_EQ(b.submitOrder(limit(4, Side::Sell, 199, 1)).status, Status::PriceOutOfRange);
    EXPECT_EQ(b.submitOrder(limit(5, Side::Sell, 205, 1)).status, Status::PriceOutOfRange);
    EXPECT_EQ(b.submitOrder(limit(6, Side::Sell, 200, 1)).status, Status::RestingInBook);
    EXPECT_EQ(b.restingOrderCount(), 2u);
}

TEST(LadderTicks, BestPricesAreReportedInPriceUnitsNotSlotNumbers) {
    OrderBook b("AAPL", 16, 100, 200, 5);
    b.submitOrder(limit(1, Side::Buy, 115, 1));
    b.submitOrder(limit(2, Side::Buy, 120, 1));
    b.submitOrder(limit(3, Side::Sell, 150, 1));
    b.submitOrder(limit(4, Side::Sell, 135, 1));
    EXPECT_EQ(b.bestBid(), std::optional<Price>(120));
    EXPECT_EQ(b.bestAsk(), std::optional<Price>(135));
    // A buy at 135 takes the 135 ask exactly, so prices round-trip through the slot index.
    EXPECT_EQ(b.submitOrder(limit(5, Side::Buy, 135, 1, 2)).status, Status::FilledCompletely);
    EXPECT_EQ(b.bestAsk(), std::optional<Price>(150));
}

TEST(LadderTicks, ALadderWhoseMinimumIsNotZeroIndexesCorrectly) {
    OrderBook b("AAPL", 16, 9997, 10005, 1);  // the example from the slide, in cents
    b.submitOrder(limit(1, Side::Buy, 9998, 4));
    b.submitOrder(limit(2, Side::Buy, 10000, 7));
    b.submitOrder(limit(3, Side::Buy, 10000, 5));
    b.submitOrder(limit(4, Side::Buy, 10001, 2));
    b.submitOrder(limit(5, Side::Sell, 10002, 3));
    b.submitOrder(limit(6, Side::Sell, 10003, 1));
    b.submitOrder(limit(7, Side::Sell, 10005, 6));
    EXPECT_EQ(b.bestBid(), std::optional<Price>(10001));
    EXPECT_EQ(b.bestAsk(), std::optional<Price>(10002));
    EXPECT_EQ(b.priceLevelCount(Side::Buy), 3u);
    EXPECT_EQ(b.priceLevelCount(Side::Sell), 3u);
}

TEST_F(LadderBookTest, RestingAtANewBestPriceMovesTheBestPointer) {
    book.submitOrder(limit(1, Side::Buy, 90, 1));
    EXPECT_EQ(book.bestBid(), std::optional<Price>(90));
    book.submitOrder(limit(2, Side::Buy, 95, 1));
    EXPECT_EQ(book.bestBid(), std::optional<Price>(95));
    book.submitOrder(limit(3, Side::Buy, 92, 1));  // worse than the best: no change
    EXPECT_EQ(book.bestBid(), std::optional<Price>(95));

    book.submitOrder(limit(4, Side::Sell, 110, 1));
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(110));
    book.submitOrder(limit(5, Side::Sell, 105, 1));
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(105));
    book.submitOrder(limit(6, Side::Sell, 108, 1));  // worse than the best: no change
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(105));
}

TEST_F(LadderBookTest, BestBidStepsDownPastEmptySlotsWhenCanceled) {
    book.submitOrder(limit(1, Side::Buy, 82, 1));
    book.submitOrder(limit(2, Side::Buy, 90, 1));
    book.submitOrder(limit(3, Side::Buy, 100, 1));
    EXPECT_TRUE(book.cancel(3));
    EXPECT_EQ(book.bestBid(), std::optional<Price>(90));
    EXPECT_TRUE(book.cancel(2));
    EXPECT_EQ(book.bestBid(), std::optional<Price>(82));
    EXPECT_TRUE(book.cancel(1));
    EXPECT_FALSE(book.bestBid().has_value());
}

TEST_F(LadderBookTest, BestAskStepsUpPastEmptySlotsWhenCanceled) {
    book.submitOrder(limit(1, Side::Sell, 118, 1));
    book.submitOrder(limit(2, Side::Sell, 110, 1));
    book.submitOrder(limit(3, Side::Sell, 100, 1));
    EXPECT_TRUE(book.cancel(3));
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(110));
    EXPECT_TRUE(book.cancel(2));
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(118));
    EXPECT_TRUE(book.cancel(1));
    EXPECT_FALSE(book.bestAsk().has_value());
}

TEST_F(LadderBookTest, BestPointersStepOutwardWhenLevelsAreFilled) {
    book.submitOrder(limit(1, Side::Sell, 100, 1, 1));
    book.submitOrder(limit(2, Side::Sell, 105, 1, 1));
    book.submitOrder(limit(3, Side::Sell, 115, 1, 1));
    book.submitOrder(limit(4, Side::Buy, 95, 1, 1));
    book.submitOrder(limit(5, Side::Buy, 90, 1, 1));
    book.submitOrder(limit(6, Side::Buy, 85, 1, 1));

    EXPECT_EQ(book.submitOrder(market(10, Side::Buy, 1, 2)).status, Status::FilledCompletely);
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(105));
    EXPECT_EQ(book.submitOrder(market(11, Side::Buy, 1, 2)).status, Status::FilledCompletely);
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(115));

    EXPECT_EQ(book.submitOrder(market(12, Side::Sell, 1, 2)).status, Status::FilledCompletely);
    EXPECT_EQ(book.bestBid(), std::optional<Price>(90));
    EXPECT_EQ(book.submitOrder(market(13, Side::Sell, 1, 2)).status, Status::FilledCompletely);
    EXPECT_EQ(book.bestBid(), std::optional<Price>(85));
}

TEST_F(LadderBookTest, CancelingANonBestLevelLeavesTheBestPointerAlone) {
    book.submitOrder(limit(1, Side::Buy, 100, 1));
    book.submitOrder(limit(2, Side::Buy, 90, 1));
    book.submitOrder(limit(3, Side::Sell, 110, 1));
    book.submitOrder(limit(4, Side::Sell, 119, 1));
    EXPECT_TRUE(book.cancel(2));
    EXPECT_TRUE(book.cancel(4));
    EXPECT_EQ(book.bestBid(), std::optional<Price>(100));
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(110));
    EXPECT_EQ(book.priceLevelCount(Side::Buy), 1u);
    EXPECT_EQ(book.priceLevelCount(Side::Sell), 1u);
}

TEST_F(LadderBookTest, CancelingOneOfTwoOrdersAtABestPriceKeepsThatLevel) {
    book.submitOrder(limit(1, Side::Buy, 100, 1));
    book.submitOrder(limit(2, Side::Buy, 100, 1));
    book.submitOrder(limit(3, Side::Buy, 95, 1));
    EXPECT_TRUE(book.cancel(1));
    EXPECT_EQ(book.bestBid(), std::optional<Price>(100));
    EXPECT_EQ(book.priceLevelCount(Side::Buy), 2u);
    EXPECT_TRUE(book.cancel(2));
    EXPECT_EQ(book.bestBid(), std::optional<Price>(95));
    EXPECT_EQ(book.priceLevelCount(Side::Buy), 1u);
}

TEST_F(LadderBookTest, AnEmptiedSlotCanBeUsedAgain) {
    book.submitOrder(limit(1, Side::Sell, 100, 5, 1));
    EXPECT_EQ(book.submitOrder(limit(2, Side::Buy, 100, 5, 2)).status, Status::FilledCompletely);
    EXPECT_FALSE(book.bestAsk().has_value());
    EXPECT_EQ(book.submitOrder(limit(3, Side::Sell, 100, 3, 1)).status, Status::RestingInBook);
    EXPECT_EQ(book.bestAsk(), std::optional<Price>(100));
    EXPECT_EQ(book.priceLevelCount(Side::Sell), 1u);
    EXPECT_EQ(book.submitOrder(limit(4, Side::Buy, 100, 3, 2)).status, Status::FilledCompletely);
    EXPECT_EQ(book.restingOrderCount(), 0u);
}

TEST_F(LadderBookTest, LevelCountsTrackEachSideSeparately) {
    book.submitOrder(limit(1, Side::Buy, 99, 1));
    book.submitOrder(limit(2, Side::Buy, 99, 1));   // same slot, still one level
    book.submitOrder(limit(3, Side::Buy, 98, 1));
    book.submitOrder(limit(4, Side::Sell, 101, 1));
    EXPECT_EQ(book.priceLevelCount(Side::Buy), 2u);
    EXPECT_EQ(book.priceLevelCount(Side::Sell), 1u);
    EXPECT_TRUE(book.cancel(1));
    EXPECT_EQ(book.priceLevelCount(Side::Buy), 2u);
    EXPECT_TRUE(book.cancel(2));
    EXPECT_EQ(book.priceLevelCount(Side::Buy), 1u);
    EXPECT_EQ(book.priceLevelCount(Side::Sell), 1u);
}

TEST_F(LadderBookTest, ToStringOfAnEmptyBookShowsBothSidesEmpty) {
    const std::string text = book.toString();
    EXPECT_NE(text.find("OrderBook: AAPL"), std::string::npos);
    const auto firstEmpty = text.find("(empty)");
    ASSERT_NE(firstEmpty, std::string::npos);
    EXPECT_NE(text.find("(empty)", firstEmpty + 1), std::string::npos);
}

TEST_F(LadderBookTest, ToStringListsBestPriceFirstOnBothSides) {
    book.submitOrder(limit(1, Side::Buy, 98, 1));
    book.submitOrder(limit(2, Side::Buy, 100, 1));
    book.submitOrder(limit(3, Side::Buy, 99, 1));
    book.submitOrder(limit(4, Side::Sell, 104, 1));
    book.submitOrder(limit(5, Side::Sell, 102, 1));
    book.submitOrder(limit(6, Side::Sell, 103, 1));
    const std::string text = book.toString();

    const auto bids = text.find("BUYS");
    const auto sells = text.find("SELLS");
    ASSERT_NE(bids, std::string::npos);
    ASSERT_NE(sells, std::string::npos);

    const auto b100 = text.find("Price 100:");
    const auto b99 = text.find("Price 99:");
    const auto b98 = text.find("Price 98:");
    EXPECT_TRUE(bids < b100 && b100 < b99 && b99 < b98 && b98 < sells);

    const auto s102 = text.find("Price 102:");
    const auto s103 = text.find("Price 103:");
    const auto s104 = text.find("Price 104:");
    EXPECT_TRUE(sells < s102 && s102 < s103 && s103 < s104);
}

// =====================================================================================
// 3. Randomized comparison against a simple reference book
// =====================================================================================
// The reference book keeps every resting order in a plain list and, for every match,
// searches the whole list for the best price, breaking ties by arrival sequence. It is slow
// but easy to trust. The ladder book must give the same answer to every operation.
// The ladder book has no self-trade prevention, so same-client orders trade normally here.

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
        ++held_;
        return {Status::MarketRemainderHeld, remaining};
    }

    bool cancel(OrderId id) {
        return eraseById(buys_, id) || eraseById(sells_, id);
    }

    std::size_t restingCount() const { return buys_.size() + sells_.size(); }
    std::size_t heldCount() const { return held_; }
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
    std::size_t levelCount(Side side) const {
        std::set<Price> prices;
        for (const Resting& r : (side == Side::Buy ? buys_ : sells_)) prices.insert(r.price);
        return prices.size();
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
    std::size_t held_ = 0;
    std::uint64_t sequence_ = 0;
};

TEST(LadderBookRandomized, MatchesTheReferenceBookOnEveryOperation) {
    // Ladder 90..110 with a nonzero base. Orders are generated from 85..115, so some
    // limit orders land outside the ladder and must be rejected without touching the book.
    constexpr Price kRandomMin = 90;
    constexpr Price kRandomMax = 110;
    OrderBook book("AAPL", 50000, kRandomMin, kRandomMax, 1);
    ReferenceBook reference;
    std::mt19937_64 rng(424242);
    OrderId nextId = 1;

    for (int step = 0; step < 30000; ++step) {
        const auto roll = rng() % 100;
        if (nextId > 1 && roll < 10) {  // cancel
            const OrderId id = 1 + rng() % (nextId - 1);
            ASSERT_EQ(book.cancel(id), reference.cancel(id)) << "step " << step;
        } else {  // submit
            const OrderId id = nextId++;
            const ClientId client = 1 + rng() % 4;
            const Side side = (rng() & 1) ? Side::Buy : Side::Sell;
            const Quantity quantity = static_cast<Quantity>(1 + rng() % 30);
            const bool isMarket = (rng() % 25) == 0;
            const Price price = static_cast<Price>(85 + rng() % 31);
            const Order order = isMarket ? market(id, side, quantity, client)
                                         : limit(id, side, price, quantity, client);
            const auto got = book.submitOrder(order);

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
        ASSERT_EQ(book.heldMarketRemainderCount(), reference.heldCount()) << "step " << step;
        ASSERT_EQ(book.bestBid(), reference.bestBid()) << "step " << step;
        ASSERT_EQ(book.bestAsk(), reference.bestAsk()) << "step " << step;
        ASSERT_EQ(book.priceLevelCount(Side::Buy), reference.levelCount(Side::Buy)) << "step " << step;
        ASSERT_EQ(book.priceLevelCount(Side::Sell), reference.levelCount(Side::Sell)) << "step " << step;
        // The ladder must never be left crossed: matching runs before any order rests.
        if (book.bestBid() && book.bestAsk()) {
            ASSERT_LT(*book.bestBid(), *book.bestAsk()) << "crossed book at step " << step;
        }
    }
}

}  // namespace
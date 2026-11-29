#pragma once

#include "../oct12/mem_pool.h"
#include "../oct19/order.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
using namespace std; 

class OrderBook {
public:
    enum class SubmitStatus {
        RestingInBook,
        FilledCompletely,
        IgnoredWrongTicker,
        DuplicateActiveOrderId,
        PoolFull,
        MarketRemainderHeld,
        PriceOutOfRange
    };

    struct SubmitResult {
        SubmitStatus status;
        OrderId orderId;
        Quantity remaining;
    };

    // One OrderBook manages exactly one ticker.
    // poolCapacity is fixed for the lifetime of this book.
    // The price ladder covers minPrice..maxPrice in steps of tickSize and is
    // fixed for the lifetime of this book. Limit orders outside that range, or
    // not on a tick boundary, are rejected with PriceOutOfRange.
    explicit OrderBook(std::string_view ticker,
                       std::size_t poolCapacity,
                       Price minPrice,
                       Price maxPrice,
                       Price tickSize)
        : ticker_(validatedTicker(ticker)),
          pool_(poolCapacity),
          minPrice_(minPrice),
          tickSize_(tickSize),
          ladder_(validatedTickCount(minPrice, maxPrice, tickSize)) {
        orderIdToIndex_.reserve(poolCapacity);
        heldMarketOrderIndices_.reserve(poolCapacity);
    };

    OrderBook() = delete;
    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    const std::string& ticker() const noexcept { return ticker_; }

    std::size_t restingOrderCount() const noexcept {
        return orderIdToIndex_.size();
    }

    // Best resting prices read from the cached best-level indices (O(1)).
    std::optional<Price> bestBid() const {
        if (bestBidIdx_ == kNoLevel) {
            return std::nullopt;
        }
        return indexToPrice(bestBidIdx_);
    }

    std::optional<Price> bestAsk() const {
        if (bestAskIdx_ == kNoLevel) {
            return std::nullopt;
        }
        return indexToPrice(bestAskIdx_);
    }

    // These orders are intentionally kept outside the book while the market-order
    // remainder policy remains unresolved. They are not resting orders and cannot
    // be canceled through cancel(), whose lookup contains resting orders only.
    std::size_t heldMarketRemainderCount() const noexcept {
        return heldMarketOrderIndices_.size();
    }

    // Main entry point for an incoming order. This invokes matching first, then
    // rests any unfilled limit-order quantity. Wrong-ticker orders are ignored.
    SubmitResult submitOrder(Order incoming) {
        const OrderId id = incoming.orderId;
        const Quantity submittedRemaining = incoming.remaining;

        if (incoming.tickerView() != std::string_view(ticker_)) {
            return {SubmitStatus::IgnoredWrongTicker, id, submittedRemaining};
        }

        // Limit orders must land on a ladder slot. Market orders carry no price.
        if (incoming.type == OrderType::Limit && !isPriceOnLadder(incoming.price)) {
            return {SubmitStatus::PriceOutOfRange, id, submittedRemaining};
        }

        // Only active resting IDs are kept in this map. The caller is responsible
        // for ensuring IDs are globally unique, including after orders complete.
        if (orderIdToIndex_.contains(id)) {
            return {SubmitStatus::DuplicateActiveOrderId, id, submittedRemaining};
        }

        // New submitted orders should not already be linked into another queue.
        incoming.prev = kNullIndex;
        incoming.next = kNullIndex;

        // Keep the incoming order in the pool while it is being matched, as in
        // the supplied pseudocode. Capacity must allow a slot for this order.
        const auto incomingIndex = pool_.allocate(std::move(incoming));
        if (incomingIndex == MemPool<Order>::kInvalidIndex) {
            return {SubmitStatus::PoolFull, id, submittedRemaining};
        }

        match(incomingIndex);

        Order& processed = pool_.get(incomingIndex);
        if (processed.remaining == 0) {
            const Quantity remaining = processed.remaining;
            pool_.deallocate(incomingIndex);
            return {SubmitStatus::FilledCompletely, id, remaining};
        }

        if (processed.type == OrderType::Limit) {
            const Quantity remaining = processed.remaining;
            rest(incomingIndex);
            return {SubmitStatus::RestingInBook, id, remaining};
        }

        // ON HOLD, as requested: keep the unfilled market order outside the book.
        // It is not added to orderIdToIndex_ and will not be re-matched automatically.
        const Quantity remaining = processed.remaining;
        heldMarketOrderIndices_.push_back(incomingIndex);
        return {SubmitStatus::MarketRemainderHeld, id, remaining};
    }

    // Returns true if a resting order was canceled; false if its ID is not active
    // in the book (including orders that have already completed).
    bool cancel(OrderId orderId) {
        const auto idIt = orderIdToIndex_.find(orderId);
        if (idIt == orderIdToIndex_.end()) {
            return false;
        }

        const std::uint32_t index = idIt->second;
        const Order& order = pool_.get(index);
        const Side side = order.side;
        const std::uint32_t levelIndex = priceToIndex(order.price);

        unlinkOrder(levelIndex, index, side);

        orderIdToIndex_.erase(idIt);
        pool_.deallocate(index);
        return true;
    }

    // Prints both sides best-price-first, with FIFO order within each price level.
    // Prices are displayed in the integer units used by Order::price.
    std::string toString() const {
        std::ostringstream out;
        out << "OrderBook: " << ticker_ << '\n';
        out << "BUYS (highest price first)\n";
        writeBuys(out);
        out << "SELLS (lowest price first)\n";
        writeSells(out);
        return out.str();
    }

    std::size_t priceLevelCount(Side side) const noexcept {
        return side == Side::Buy ? bidLevelCount_ : askLevelCount_;
    }

private:
    struct PriceLevel {
        std::uint32_t head = kNullIndex;
        std::uint32_t tail = kNullIndex;
    };

    // "No best level" marker for bestBidIdx_ / bestAskIdx_.
    static constexpr std::uint32_t kNoLevel = std::numeric_limits<std::uint32_t>::max();

    static std::string validatedTicker(std::string_view ticker) {
        if (ticker.empty() || ticker.size() >= Order::kTickerCapacity) {
            throw std::invalid_argument(
                "OrderBook ticker must contain between 1 and " +
                std::to_string(Order::kTickerCapacity - 1) + " characters");
        }
        return std::string(ticker);
    }

    // Number of ladder slots needed to cover minPrice..maxPrice in tickSize steps.
    static std::size_t validatedTickCount(Price minPrice, Price maxPrice, Price tickSize) {
        const auto lo = static_cast<std::int64_t>(minPrice); // why are all 64 bits? whats the diff between 32 and 64 and which to use? maybe 0.01 and .1 will be 10k and thats less than 2^32? so size_t is possible
        const auto hi = static_cast<std::int64_t>(maxPrice);
        const auto tick = static_cast<std::int64_t>(tickSize);
        if (tick <= 0) {
            throw std::invalid_argument("OrderBook tick size must be positive");
        }
        if (hi < lo) {
            throw std::invalid_argument("OrderBook max price must not be below min price");
        }
        const std::int64_t count = (hi - lo) / tick + 1;
        if (count >= static_cast<std::int64_t>(kNoLevel)) {
            throw std::invalid_argument("OrderBook price range has too many ticks");
        }
        return static_cast<std::size_t>(count);
    }

    // True if price is inside the ladder and exactly on a tick boundary.
    bool isPriceOnLadder(Price price) const {
        const std::int64_t offset =
            static_cast<std::int64_t>(price) - static_cast<std::int64_t>(minPrice_);
        const auto tick = static_cast<std::int64_t>(tickSize_);
        if (offset < 0 || offset % tick != 0) {
            return false;
        }
        return static_cast<std::size_t>(offset / tick) < ladder_.size();
    }

    // Caller must have checked isPriceOnLadder(price).
    std::uint32_t priceToIndex(Price price) const { // whats teh data type, is it int or float or??
        const std::int64_t offset =
            static_cast<std::int64_t>(price) - static_cast<std::int64_t>(minPrice_);
        return static_cast<std::uint32_t>(offset / static_cast<std::int64_t>(tickSize_));
    }

    Price indexToPrice(std::uint32_t index) const {
        return static_cast<Price>(static_cast<std::int64_t>(minPrice_) +
                                  static_cast<std::int64_t>(index) *
                                      static_cast<std::int64_t>(tickSize_));
    }

    static bool priceAllowsTrade(const Order& incoming, Price bestOppositePrice) {
        if (incoming.type == OrderType::Market) {
            return true;
        }
        if (incoming.side == Side::Buy) {
            return bestOppositePrice <= incoming.price;
        }
        return bestOppositePrice >= incoming.price;
    }

    // A slot just went from empty to holding its first order. Keeps the level
    // counter and the cached best index for that side up to date.
    void levelBecameNonEmpty(std::uint32_t levelIndex, Side side) {
        if (side == Side::Buy) {
            ++bidLevelCount_;
            if (bestBidIdx_ == kNoLevel || levelIndex > bestBidIdx_) {
                bestBidIdx_ = levelIndex;
            }
        } else {
            ++askLevelCount_;
            if (bestAskIdx_ == kNoLevel || levelIndex < bestAskIdx_) {
                bestAskIdx_ = levelIndex;
            }
        }
    }

    // A slot just lost its last order. If it was the best level on its side,
    // step outward to the next non-empty slot (amortized cheap; worst O(range)).
    void levelBecameEmpty(std::uint32_t levelIndex, Side side) {
        if (side == Side::Buy) {
            --bidLevelCount_;
            if (levelIndex == bestBidIdx_) {
                bestBidIdx_ = nextBidBelow(levelIndex);
            }
        } else {
            --askLevelCount_;
            if (levelIndex == bestAskIdx_) {
                bestAskIdx_ = nextAskAbove(levelIndex);
            }
        }
    }

    // Bids are always at or below bestBidIdx_ and asks always above it, so any
    // non-empty slot found while stepping down from a bid is also a bid.
    std::uint32_t nextBidBelow(std::uint32_t from) const {
        if (bidLevelCount_ == 0) {
            return kNoLevel;
        }
        for (std::uint32_t i = from; i > 0;) {
            --i;
            if (ladder_[i].head != kNullIndex) {
                return i;
            }
        }
        return kNoLevel;
    }

    std::uint32_t nextAskAbove(std::uint32_t from) const {
        if (askLevelCount_ == 0) {
            return kNoLevel;
        }
        for (std::size_t i = static_cast<std::size_t>(from) + 1; i < ladder_.size(); ++i) {
            if (ladder_[i].head != kNullIndex) {
                return static_cast<std::uint32_t>(i);
            }
        }
        return kNoLevel;
    }

    void match(std::uint32_t incomingIndex) {
        while (pool_.get(incomingIndex).remaining > 0) {
            if (!matchOne(incomingIndex)) {
                break;
            }
        }
    }

    // Attempts one trade against the cached best level on the opposite side.
    // Returns false if the book is empty on that side or the best price is not eligible.
    bool matchOne(std::uint32_t incomingIndex) {
        Order& incoming = pool_.get(incomingIndex);
        const std::uint32_t bestIndex =
            (incoming.side == Side::Buy) ? bestAskIdx_ : bestBidIdx_;
        if (bestIndex == kNoLevel) {
            return false;
        }

        if (!priceAllowsTrade(incoming, indexToPrice(bestIndex))) {
            return false;
        }

        const std::uint32_t restingIndex = ladder_[bestIndex].head;
        if (restingIndex == kNullIndex) {
            throw std::logic_error("Price level has no head order");
        }

        Order& resting = pool_.get(restingIndex);
        const Quantity tradedQuantity = std::min(incoming.remaining, resting.remaining);
        if (tradedQuantity == 0) {
            throw std::logic_error("Cannot match an order with zero remaining quantity");
        }

        incoming.fill(tradedQuantity);
        resting.fill(tradedQuantity);

        if (resting.isFilled()) {
            removeFilledHead(bestIndex, restingIndex);
        }
        // If the resting order is only partially filled, it remains at the head.
        return true;
    }

    void removeFilledHead(std::uint32_t levelIndex, std::uint32_t restingIndex) {
        Order& resting = pool_.get(restingIndex);
        const OrderId completedOrderId = resting.orderId;
        const Side restingSide = resting.side;
        const std::uint32_t nextIndex = resting.next;

        PriceLevel& level = ladder_[levelIndex];
        level.head = nextIndex;
        if (nextIndex != kNullIndex) {
            pool_.get(nextIndex).prev = kNullIndex;
        } else {
            level.tail = kNullIndex;
        }

        if (level.head == kNullIndex) {
            levelBecameEmpty(levelIndex, restingSide);
        }

        orderIdToIndex_.erase(completedOrderId);
        pool_.deallocate(restingIndex);
    }

    void rest(std::uint32_t orderIndex) {
        const Order& order = pool_.get(orderIndex);
        const OrderId orderId = order.orderId;

        const auto [idIt, inserted] = orderIdToIndex_.emplace(orderId, orderIndex);
        if (!inserted) {
            throw std::logic_error("Order ID is already present in the active-order map");
        }

        try {
            appendToPriceLevel(priceToIndex(order.price), orderIndex, order.side);
        } catch (...) {
            orderIdToIndex_.erase(idIt);
            throw;
        }
    }

    void appendToPriceLevel(std::uint32_t levelIndex, std::uint32_t orderIndex, Side side) {
        Order& order = pool_.get(orderIndex);
        PriceLevel& level = ladder_[levelIndex];
        const bool wasEmpty = (level.tail == kNullIndex);

        order.next = kNullIndex;
        order.prev = level.tail;

        if (level.tail == kNullIndex) {
            // First order at this price level.
            level.head = orderIndex;
        } else {
            // Connect the previous tail to the new order.
            pool_.get(level.tail).next = orderIndex;
        }

        level.tail = orderIndex;

        if (wasEmpty) {
            levelBecameNonEmpty(levelIndex, side);
        }
    }

    void unlinkOrder(std::uint32_t levelIndex, std::uint32_t orderIndex, Side side) {
        Order& order = pool_.get(orderIndex);
        PriceLevel& level = ladder_[levelIndex];
        const std::uint32_t previousIndex = order.prev;
        const std::uint32_t nextIndex = order.next;

        if (previousIndex != kNullIndex) {
            pool_.get(previousIndex).next = nextIndex;
        } else {
            level.head = nextIndex;
        }

        if (nextIndex != kNullIndex) {
            pool_.get(nextIndex).prev = previousIndex;
        } else {
            level.tail = previousIndex;
        }

        if (level.head == kNullIndex) {
            levelBecameEmpty(levelIndex, side);
        }
    }

    void writeLevel(std::ostringstream& out, std::uint32_t levelIndex) const {
        out << "  Price " << indexToPrice(levelIndex) << ":\n";

        std::uint32_t currentIndex = ladder_[levelIndex].head;
        while (currentIndex != kNullIndex) {
            const Order& order = pool_.get(currentIndex);
            out << "    " << order.toString() << '\n';
            currentIndex = order.next;
        }
    }

    // Walks down from the best bid; every non-empty slot on the way is a bid.
    void writeBuys(std::ostringstream& out) const {
        if (bestBidIdx_ == kNoLevel) {
            out << "  (empty)\n";
            return;
        }
        for (std::uint32_t i = bestBidIdx_ + 1; i > 0;) {
            --i;
            if (ladder_[i].head != kNullIndex) {
                writeLevel(out, i);
            }
        }
    }

    // Walks up from the best ask; every non-empty slot on the way is an ask.
    void writeSells(std::ostringstream& out) const {
        if (bestAskIdx_ == kNoLevel) {
            out << "  (empty)\n";
            return;
        }
        for (std::size_t i = bestAskIdx_; i < ladder_.size(); ++i) {
            if (ladder_[i].head != kNullIndex) {
                writeLevel(out, static_cast<std::uint32_t>(i));
            }
        }
    }

    std::string ticker_;
    MemPool<Order> pool_;
    Price minPrice_;
    Price tickSize_;
    // One flat ladder shared by both sides: slot = (price - minPrice_) / tickSize_.
    // Invariant: every bid sits at or below bestBidIdx_, every ask at or above
    // bestAskIdx_, and bestBidIdx_ < bestAskIdx_ whenever both exist.
    std::vector<PriceLevel> ladder_;
    std::uint32_t bestBidIdx_ = kNoLevel;
    std::uint32_t bestAskIdx_ = kNoLevel;
    std::size_t bidLevelCount_ = 0;
    std::size_t askLevelCount_ = 0;
    std::unordered_map<OrderId, std::uint32_t> orderIdToIndex_;
    std::vector<std::uint32_t> heldMarketOrderIndices_;
};
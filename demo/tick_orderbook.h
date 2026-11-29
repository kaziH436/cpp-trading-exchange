#pragma once

#include "mem_pool.h"
#include "order.h"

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

// index is the vector [ (max - min) / tick]: price
// the index points to a linked list: orders are based on a fifo for the same price so time priority,the orders will have quantity 
// add an order: index into the price, put it into the linked list based on time priority (hence at the end of the linked list)
// to match: have a bestask ptr and have a bestbidptr to start the search
// if there is a remain, make the new quantity be the remainder
// canceling: have a hashmap that has order ids as key and value is the order. remove that from the hashmap if there is a cancellation and from the linked list and mempool
// modification: have a hashmap that has order ids as key and value is the order. make the requested moficiation in the linked list    
    // increase the quantity: appends the whole order id to the back 
    // decrease the quantity: stays order id where it is 
    // increase the price: finding a new slot 
    // decrease the price: finding a new slot 
// orders are coming in from the mempool
// works for both limit and market orders 

class OrderBook {
public:
    enum class SubmitStatus {
        RestingInBook,
        FilledCompletely,
        IgnoredWrongTicker,
        DuplicateActiveOrderId,
        PoolFull,
        MarketRemainderCanceled,  
        PriceOutOfRange
    };

    struct SubmitResult {
        SubmitStatus status;
        OrderId orderId;
        Quantity remaining;
    };

    enum class ModifyStatus {
        Modified,
        FilledCompletely,  
        NotFound,          
        InvalidQuantity,   
        PriceOutOfRange // icnlude the if statement
    };


    explicit OrderBook(string_view ticker,
                       size_t poolCapacity,
                       Price minPrice,
                       Price maxPrice,
                       Price tickSize)
        : ticker_(ticker),
          pool_(poolCapacity),
          minPrice_(minPrice),
          tickSize_(tickSize),
          ladder_(tickCount(minPrice, maxPrice, tickSize)) {
        orderIdToIndex_.reserve(poolCapacity);
    };

    const string& ticker() const noexcept { return ticker_; }

    size_t restingOrderCount() const noexcept {
        return orderIdToIndex_.size();
    }


    optional<Price> bestBid() const {
        if (bestBidIdx_ == NotFound) {
            return nullopt;
        }
        return indexToPrice(bestBidIdx_);
    }

    optional<Price> bestAsk() const {
        if (bestAskIdx_ == NotFound) {
            return nullopt;
        }
        return indexToPrice(bestAskIdx_);
    }

    SubmitResult add(Order incoming) {
        const OrderId id = incoming.orderId;
        const Quantity submittedRemaining = incoming.size;

        if (incoming.tickerView() != string_view(ticker_)) { // matching prices of the right ticker
            return {SubmitStatus::IgnoredWrongTicker, id, submittedRemaining};
        }
        if (incoming.type == OrderType::Limit && !onLadder(incoming.price)) {
            return {SubmitStatus::PriceOutOfRange, id, submittedRemaining};
        }
        
        // New submitted orders should not already be in the queue
        incoming.prev = kNullIndex;
        incoming.next = kNullIndex;

        // in_use flag for pool
        const auto incomingIndex = pool_.allocate(move(incoming));
        if (incomingIndex == MemPool<Order>::kInvalidIndex) {
            return {SubmitStatus::PoolFull, id, submittedRemaining};
        }

        match(incomingIndex);

        Order& processed = pool_.get(incomingIndex);
        const Quantity remaining = processed.size;
        if (processed.size == 0) {
            pool_.deallocate(incomingIndex);
            return {SubmitStatus::FilledCompletely, id, remaining};
        }

        if (processed.type == OrderType::Limit) {
            addToMap(incomingIndex);
            return {SubmitStatus::RestingInBook, id, remaining};
        }

        pool_.deallocate(incomingIndex); // remaining of a market order gets deallocated since it can't be in a price slot 
        return {SubmitStatus::MarketRemainderCanceled, id, remaining};
    }


    bool cancel(OrderId orderId) {
        const auto pool_idx = orderIdToIndex_.find(orderId);
        if (pool_idx == orderIdToIndex_.end()) { 
            return false;
        }

        const uint32_t index = pool_idx->second;
        const Order& order = pool_.get(index);
        const Side side = order.side;
        const uint32_t levelIndex = priceToIndex(order.price);

        unlink(levelIndex, index, side);

        orderIdToIndex_.erase(pool_idx);
        pool_.deallocate(index);
        return true;
    }

    ModifyStatus modify(OrderId orderId, Quantity newQuantity, Price newPrice) {
        const auto pool_idx = orderIdToIndex_.find(orderId);
        if (pool_idx == orderIdToIndex_.end()) {
            return ModifyStatus::NotFound;
        }
        if (newQuantity == 0) {
            return ModifyStatus::InvalidQuantity;
        }
        if (!onLadder(newPrice)) {
            return ModifyStatus::PriceOutOfRange;
        }

        const uint32_t orderIndex = pool_idx->second;
        Order& order = pool_.get(orderIndex);
        const Side side = order.side;
        const uint32_t oldLevel = priceToIndex(order.price);

        
        if (newPrice == order.price) {

            // Quantity increased: lose time priority
            if (newQuantity > order.size &&
                ladder_[oldLevel].tail != orderIndex) {

                unlink(oldLevel, orderIndex, side);
                order.size(newQuantity);
                linkAtTail(oldLevel, orderIndex, side);

            } else {
                // Quantity decreased or order is already at the tail
                order.size(newQuantity);
            }
            return ModifyStatus::Modified;
        } else {
        // New price: take it out of the old slot then treat it like an incoming order at the new price
            unlink(oldLevel, orderIndex, side);
            orderIdToIndex_.erase(pool_idx);
            if (newQuantity ! = order.size) {
                order.size = newQuantity
            }
            order.price = newPrice;
            order.prev = kNullIndex;
            order.next = kNullIndex;

            match(orderIndex);

            if (order.size == 0) { // matched the full size of the order 
                pool_.deallocate(orderIndex);
                return ModifyStatus::FilledCompletely;
            }
            addToMap(orderIndex);
            return ModifyStatus::Modified;
        }
    }

private:
    struct PriceLevel {
        uint32_t head = kNullIndex;
        uint32_t tail = kNullIndex;
    };

    // set default to max possible value
    static constexpr uint32_t NotFound = numeric_limits<uint32_t>::max();

    static size_t tickCount(Price minPrice, Price maxPrice, Price tickSize) {
        const auto lo = static_cast<int64_t>(minPrice);
        const auto hi = static_cast<int64_t>(maxPrice);
        const auto tick = static_cast<int64_t>(tickSize);
        const int64_t count = (hi - lo) / tick + 1;
        return static_cast<size_t>(count);
    }

    // True if price is inside the ladder and exactly on a tick boundary.
    bool onLadder(Price price) const {
        const int64_t offset =
            static_cast<int64_t>(price) - static_cast<int64_t>(minPrice_);
        const auto tick = static_cast<int64_t>(tickSize_);
        if (offset < 0 || offset % tick != 0) {
            return false;
        }
        return static_cast<size_t>(offset / tick) < ladder_.size();
    }

    // 
    uint32_t priceToIndex(Price price) const {
        const int64_t offset = static_cast<int64_t>(price) - static_cast<int64_t>(minPrice_);
        return static_cast<uint32_t>(offset / static_cast<int64_t>(tickSize_));
    }

    Price indexToPrice(uint32_t index) const {
        return static_cast<Price>(static_cast<int64_t>(minPrice_) + static_cast<int64_t>(index) *
                                      static_cast<int64_t>(tickSize_));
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


    void levelOpened(uint32_t levelIndex, Side side) {
        if (side == Side::Buy) {
            ++bidLevelCount_;
            if (bestBidIdx_ == NotFound || levelIndex > bestBidIdx_) {
                bestBidIdx_ = levelIndex;
            }
        } else {
            ++askLevelCount_;
            if (bestAskIdx_ == NotFound || levelIndex < bestAskIdx_) {
                bestAskIdx_ = levelIndex;
            }
        }
    }

    // if a price slot lost its last order and the bestptr was pointing at it, change where the bestptr is pointing at
    void levelClosed(uint32_t levelIndex, Side side) {
        if (side == Side::Buy) {
            --bidLevelCount_; // can't use the level as a bid since there aren't orders it in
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

    // finds the next place for the bestptr 
    uint32_t nextBidBelow(uint32_t from) const {
        if (bidLevelCount_ == 0) {
            return NotFound;
        }
        for (uint32_t i = from; i > 0;) {
            --i;
            if (ladder_[i].head != kNullIndex) {
                return i;
            }
        }
        return NotFound;
    }

    uint32_t nextAskAbove(uint32_t from) const {
        if (askLevelCount_ == 0) {
            return NotFound;
        }
        for (size_t i = static_cast<size_t>(from) + 1; i < ladder_.size(); ++i) {
            if (ladder_[i].head != kNullIndex) {
                return static_cast<uint32_t>(i);
            }
        }
        return NotFound;
    }

    void match(uint32_t incomingIndex) {
        while (pool_.get(incomingIndex).size> 0) {
            if (!matchOne(incomingIndex)) {
                break;
            }
        }
    }

    bool matchOne(uint32_t incomingIndex) {
        Order& incoming = pool_.get(incomingIndex);
        const uint32_t bestIndex =
            (incoming.side == Side::Buy) ? bestAskIdx_ : bestBidIdx_;
        if (bestIndex == NotFound) {
            return false;
        }

        if (!priceAllowsTrade(incoming, indexToPrice(bestIndex))) {
            return false;
        }

        const uint32_t restingIndex = ladder_[bestIndex].head;
        if (restingIndex == kNullIndex) {
            throw logic_error("Best index is suppose to have an order and since head is missing, it doesn't.");
        }

        Order& resting = pool_.get(restingIndex);
        const Quantity tradedQuantity = min(incoming.size, resting.size);
        if (tradedQuantity == 0) {
            throw logic_error("Cannot match an order with zero quantity");
        }

        incoming.fill(tradedQuantity);
        resting.fill(tradedQuantity);

        if (resting.isFilled()) {
            popFilledHead(bestIndex, restingIndex);
        }
        // If the resting order is only partially filled, it remains at the head.
        return true;
    }


    void popFilledHead(uint32_t levelIndex, uint32_t restingIndex) {
        Order& resting = pool_.get(restingIndex);
        const OrderId completedOrderId = resting.orderId;
        const Side restingSide = resting.side;
        const uint32_t nextIndex = resting.next;

        PriceLevel& level = ladder_[levelIndex];
        level.head = nextIndex; // make the .next be the new head
        if (nextIndex != kNullIndex) {
            pool_.get(nextIndex).prev = kNullIndex;
        } else {
            level.tail = kNullIndex;
        }

        if (level.head == kNullIndex) { // if no order is left
            levelClosed(levelIndex, restingSide);
        }

        orderIdToIndex_.erase(completedOrderId);
        pool_.deallocate(restingIndex);
    }

    // Registers the order in the active-order map and links it at the back of its level.
    void addToMap(uint32_t orderIndex) {
        const Order& order = pool_.get(orderIndex);
        const OrderId orderId = order.orderId;

        const auto [pool_idx, inserted] = orderIdToIndex_.emplace(orderId, orderIndex);
        if (!inserted) {
            throw logic_error("Order ID is already present in the active-order map");
        }

        try {
            linkAtTail(priceToIndex(order.price), orderIndex, order.side);
        } catch (...) {
            orderIdToIndex_.erase(pool_idx);
            throw;
        }
    }

    // Puts the order at the back of the FIFO list of its level 
    void linkAtTail(uint32_t levelIndex, uint32_t orderIndex, Side side) {
        Order& order = pool_.get(orderIndex);
        PriceLevel& level = ladder_[levelIndex];
        order.next = kNullIndex;
        order.prev = level.tail;

        if (level.head == kNullIndex && level.tail == kNullIndex) {
            level.head = orderIndex;
            levelOpened(levelIndex, side);
        } else {
            pool_.get(level.tail).next = orderIndex;
        }
        level.tail = orderIndex;
    }

    // remove from linked list
    void unlink(uint32_t levelIndex, uint32_t orderIndex, Side side) {
        Order& order = pool_.get(orderIndex);
        PriceLevel& level = ladder_[levelIndex];
        const uint32_t previousIndex = order.prev;
        const uint32_t nextIndex = order.next;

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
            levelClosed(levelIndex, side);
        }
    }

    void writeLevel(ostringstream& out, uint32_t levelIndex) const {
        out << "  Price " << indexToPrice(levelIndex) << ":\n";

        uint32_t currentIndex = ladder_[levelIndex].head;
        while (currentIndex != kNullIndex) {
            const Order& order = pool_.get(currentIndex);
            out << "    " << order.toString() << '\n';
            currentIndex = order.next;
        }
    }

    // Walks down from the best bid; every non-empty slot on the way is a bid.
    void writeBuys(ostringstream& out) const {
        if (bestBidIdx_ == NotFound) {
            return;
        }
        for (uint32_t i = bestBidIdx_ + 1; i > 0;) {
            --i;
            if (ladder_[i].head != kNullIndex) {
                writeLevel(out, i);
            }
        }
    }

    // Walks up from the best ask; every non-empty slot on the way is an ask.
    void writeSells(ostringstream& out) const {
        if (bestAskIdx_ == NotFound) {
            out << "  (empty)\n";
            return;
        }
        for (size_t i = bestAskIdx_; i < ladder_.size(); ++i) {
            if (ladder_[i].head != kNullIndex) {
                writeLevel(out, static_cast<uint32_t>(i));
            }
        }
    }

    string ticker_;
    MemPool<Order> pool_;
    Price minPrice_;
    Price tickSize_;
    //  every bid sits at or below bestBidIdx_, every ask at or above
    vector<PriceLevel> ladder_;
    uint32_t bestBidIdx_ = NotFound;
    uint32_t bestAskIdx_ = NotFound;
    size_t bidLevelCount_ = 0; // for finding the next bid or ask
    size_t askLevelCount_ = 0;
    unordered_map<OrderId, uint32_t> orderIdToIndex_; 
};
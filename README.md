# cpp-trading-exchange

A high-performance trading exchange engine written in C++26.

The exchange implements core matching-engine components: order intake, a price-time-priority matching algorithm, and market-data dissemination — built with low-latency primitives (lock-free queues, memory pools, RDTSC timing).

## Quick start

```bash
bazel build //...   # build everything
bazel test //...    # run all tests
```

See [BAZEL_BUILD.md](BAZEL_BUILD.md) for full build instructions, available targets, and compiler flags.

## Project layout

```
common/      # shared low-latency utilities (lock-free queue, memory pool, logging)
exchange/
  matcher/        # price-time-priority matching engine
  order_server/   # order intake and session management
  market_data/    # market-data feed handler
examples/    # standalone benchmarks and demos
```
- cpp: goes through the logic of different operations like adding order 
- h files is an interface 

# Tick Vector Implementation

## 1. Data Structure
- **Tick Vector:** A vector where each index represents a price level.
  - Index = `(price - minPrice) / tickSize`
  - Each index points to a linked list of orders at that price.
- **Linked List (FIFO):**
  - Orders at the same price are maintained in FIFO order to enforce time priority.
  - Each order contains a quantity.

## 2. Adding an Order
- Calculate the vector index based on the order's price.
- Locate the corresponding linked list.
- Append the order to the end of the linked list to maintain FIFO time priority.

## 3. Matching Orders
- Maintain two pointers to start the search:
  - **Best Ask Pointer:** Points to the lowest available ask price.
  - **Best Bid Pointer:** Points to the highest available bid price.
- Match orders based on price priority and FIFO time priority.
- If an order is partially filled, update its quantity to the remaining quantity.

## 4. Canceling an Order
- Maintain a hashmap where:
  - **Key:** Order ID
  - **Value:** Order (reference/pointer to the order)
- When an order is canceled:
  1. Find the order using its ID in the hashmap.
  2. Remove the order from the corresponding linked list.
  3. Remove the order from the hashmap.
  4. Release the order's memory back to the memory pool.

## 5. Modifying an Order
- Use the hashmap to locate the order by its ID.
- Apply the requested modification to the order in the linked list.

### Modification Rules
- **Increase Quantity:** Move the entire order to the back of the linked list to reset its time priority.
- **Decrease Quantity:** Keep the order in its current position in the linked list.
- **Increase Price:** Move the order to the linked list at its new price level.
- **Decrease Price:** Move the order to the linked list at its new price level.

## 6. Memory Management
- Orders are allocated from the memory pool.
- The hashmap and linked lists maintain references to orders stored in the memory pool.

## 7. Order Types
- Supports both **Limit Orders** and **Market Orders**.


# MemPool optimization 

| | **Initial: `slots` + `in_use` flags** | **Optimized: `slots` + trackingFreeSlot vector + `first_free_slot`** |
|---|---|---|
| **Data structure** | `vector<Slot>` for the orders and `vector<bool>` with one free/used flag per slot | `vector<Slot>` for the orders, `vector<uint32_t>` holding a marker or a link per slot, and one integer, `first_free_slot` |
| **How a free slot is found** | Scan the flags from slot 0 until one says free | `first_free_slot` already holds the first free slot |
| **`allocate`** (used by `add`) | **O(n)**: the scan grows as the pool fills | **O(1)**: read `first_free_slot`, move it to the next free slot |
| **`get`** and **`get` (const)** | O(1) | O(1) |
| **`deallocate`** (used by `cancel`) | O(1) | O(1): put the freed slot at the front of the chain |


# OrderBook optimization 

| | **Heap: max heap for bids, min heap for asks** (`OrderBookHeap`) | **Optimized: tick-indexed vector (ladder)** (`OrderBook`) |
|---|---|---|
| **Data structure** | One binary heap per side. `head` and `tail` are pool indices of the oldest and newest order at that price, which form a doubly linked list. Finding a price is a linear scan (no price hash table) | One `vector` of price levels shared by both sides, slot = `(price - minPrice) / tickSize`. Each slot holds `{head, tail}` of the same doubly linked list. Cached `bestBid` and `bestAsk` indices |
| **How orders are stored** | Memory pool plus a hash map from order ID to pool index | Same |
| **best order** | O(1) (top of the heap) | O(1) (cached best index) |
| **Modify order increasing the price** | **O(L)** scan to check the price, then O(log L) heap push | **O(1)**: index by arithmetic, link at the tail, update the best index with one compare |
| **Remove an emptied best price (after a fill)** | O(log L) heap pop | Step the best index to the next non-empty slot: amortized cheap, worst case O(T) |
| **Cancellation that removes an order** | **O(L)**: a scan finds the price's heap entry, then O(1) unlink | **O(1)**: index by arithmetic, O(1) unlink |
| **Cancellation that leaves a price with no orders** | **O(L)** scan plus **O(L)** heap rebuild (`make_heap`) | O(1) unlink. If it was the best price, step the best index to the next non-empty slot: amortized cheap, worst case O(T) |
| **Price range** | Any price | Fixed window when build. Prices outside it, or off a tick, are rejected (`PriceOutOfRange`) |


# System design

## Components

```mermaid
flowchart LR
    Caller["Caller (tests, gateway)"]

    subgraph OB["OrderBook (order_book.h)"]
        LAD["ladder_: vector of PriceLevel (head, tail), one slot per tick"]
        BEST["bestBidIdx_ and bestAskIdx_: cached best slots"]
        IDM["orderIdToIndex_: hash map, order ID to pool index"]
    end

    subgraph POOL["MemPool of Order (mem_pool.h)"]
        SL["slots: vector of raw Order storage"]
        TR["tracking: vector, kOccupied or next free slot"]
        FH["free_head: first free slot"]
    end

    Caller -->|"add, cancel, modify"| OB
    BEST -->|"slot number"| LAD
    LAD -->|"head and tail pool indices"| SL
    IDM -->|"pool index"| SL
    OB -->|"allocate, get, deallocate"| POOL
    TR --- FH
```

### Ladder example

```mermaid
flowchart LR
    BB["bestBidIdx_ = 1"]
    BA["bestAskIdx_ = 2"]

    subgraph LAD["ladder_ (slot = price - 98)"]
        S0["slot 0, price 98: empty"]
        S1["slot 1, price 99: head 3, tail 3"]
        S2["slot 2, price 100: head 0, tail 1"]
        S3["slot 3, price 101: empty"]
        S4["slot 4, price 102: head 2, tail 2"]
        S5["slots 5 to 7, prices 103 to 105: empty"]
    end

    subgraph POOL["Orders in the pool (linked by prev and next)"]
        D["pool 3: order D, buy 99"]
        A["pool 0: order A, sell 100"]
        B["pool 1: order B, sell 100"]
        C["pool 2: order C, sell 102"]
    end

    BB --> S1
    BA --> S2
    S1 --> D
    S2 -->|"head"| A
    S2 -->|"tail"| B
    S4 --> C
    A -->|"next"| B
    B -->|"prev"| A
```

Time priority comes from the list: A is oldest at 100, so it trades first. A new order at 100 is linked after B, and the slot's `tail` moves to it.


# Order book benchmark: tick ladder vs heap

Google Benchmark results for two order book data structures at 10,000 price levels. Both books use the same `Order` and the same `MemPool`.


![Order book: cost per operation by workload](order_book_chart.png)

## Numbers behind the chart

Median `ns_per_op` of 5 repetitions at 10,000 price levels (lower is faster).

| Workload | Tick ladder (ns/op) | Heap (ns/op) | Heap ÷ tick |
|---|---:|---:|---:|
| Add a resting order | 21.7 | 659.8 | 30.5x |
| Add an order that matches | 21.9 | 32.6 | 1.5x |
| Cancel | 14.7 | 623.9 | 42.6x |
| Random mix | 15.2 | 157.3 | 10.4x |

## How it was measured

- Command: `./bench_orderbooks --benchmark_repetitions=5 --benchmark_report_aggregates_only=true`
- Prices are integers 1 to 10,000. In the add, match and cancel workloads every price level of both sides holds at least one resting order, so each side has about 5,000 levels.
- Each timed batch contains only the operations. The book is put back to its starting state outside the timed section.

| Workload | What is timed (per batch) |
|---|---|
| Add a resting order | 64 limit orders that rest without trading |
| Add an order that matches | 64 buy orders that each fully match one resting sell |
| Cancel | 64 random cancels |
| Random mix | 10,000 operations: 55% limit orders, 10% market orders, 35% cancels |


## What the numbers show

- The heap has to scan its price entries on every add and cancel, because a heap cannot search by price. That is why those two workloads are 30x to 43x slower at this size.
- The tick ladder indexes straight to the price slot, so its cost does not depend on how many levels exist.


## Limits of this benchmark
- The ladder's weak spot is not tested. When the best level empties, the ladder scans forward to the next occupied slot. Here the occupied levels are next to each other, so that scan is short. A sparse book with big gaps would cost the ladder more.


## limitations
- self-trade prevention not implemented
- multithreading
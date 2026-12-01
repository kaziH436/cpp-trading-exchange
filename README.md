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


# benchmark results between different order book data structures 
# Order book benchmark: tick ladder vs heap

Google Benchmark results for the two order book data structures. Both books use the same `Order` and the same `MemPool`.

- **Tick ladder:** `OrderBook` in `tick_orderbook.h` (a vector of price slots, indexed by price).
- **Heap:** `OrderBookHeap` in `heap_orderbook.h` (one binary heap per side, one entry per price).

## How it was measured

- Command: `./bench_orderbooks --benchmark_repetitions=5 --benchmark_report_aggregates_only=true`
- Machine (from the benchmark header): a Mac with 10 cores, L1 data cache 64 KiB, L1 instruction cache 128 KiB, L2 4 MiB (as reported by the library). The header's "24 MHz" is the timer frequency the library reported, not the CPU speed, and it warned that it could not set thread affinity.
- Each number is the **median of 5 repetitions** of `ns_per_op` (time for one operation). The relative spread (cv) across the repetitions was at most 3.2%, and below 2% for almost every row.
- Price levels = the number of distinct prices (100, 1,000 or 10,000). Prices are integers 1 to L. In the add, match and cancel workloads every level of both sides holds at least one resting order, so each side has about L/2 levels.
- Before benchmarking, `verify_books.cpp` sent identical random orders to both books and found no difference in results.

| Workload | What is timed (per batch) |
|---|---|
| Add a resting order | 64 limit orders that rest without trading |
| Add an order that matches | 64 buy orders that each fully match one resting sell |
| Cancel | 64 random cancels |
| Random mix | 10,000 operations: 55% limit orders, 10% market orders, 35% cancels |

## Results

### Add a resting order

```mermaid
xychart-beta
    title "Add a resting order: ns per operation (lower is better)"
    x-axis "price levels" ["100", "1,000", "10,000"]
    y-axis "ns per operation" 0 --> 730
    line [21.4, 21.7, 21.7]
    line [29.0, 95.2, 659.8]
```

Lines, in the order they are listed in the chart source: **tick ladder** first, **heap** second. In the Mermaid chart the lower, flatter line is the tick ladder.

| Price levels | Tick ladder (ns/op) | Heap (ns/op) | Heap ÷ tick |
|---:|---:|---:|---:|
| 100 | 21.4 | 29.0 | 1.4x |
| 1,000 | 21.7 | 95.2 | 4.4x |
| 10,000 | 21.7 | 659.8 | 30.5x |

### Add an order that matches

```mermaid
xychart-beta
    title "Add an order that matches: ns per operation (lower is better)"
    x-axis "price levels" ["100", "1,000", "10,000"]
    y-axis "ns per operation" 0 --> 40
    line [21.9, 21.9, 21.9]
    line [30.0, 30.8, 32.6]
```

Lines, in the order they are listed in the chart source: **tick ladder** first, **heap** second. In the Mermaid chart the lower, flatter line is the tick ladder.

| Price levels | Tick ladder (ns/op) | Heap (ns/op) | Heap ÷ tick |
|---:|---:|---:|---:|
| 100 | 21.9 | 30.0 | 1.4x |
| 1,000 | 21.9 | 30.8 | 1.4x |
| 10,000 | 21.9 | 32.6 | 1.5x |

### Cancel

```mermaid
xychart-beta
    title "Cancel: ns per operation (lower is better)"
    x-axis "price levels" ["100", "1,000", "10,000"]
    y-axis "ns per operation" 0 --> 690
    line [18.1, 15.7, 14.7]
    line [32.9, 122.3, 623.9]
```

Lines, in the order they are listed in the chart source: **tick ladder** first, **heap** second. In the Mermaid chart the lower, flatter line is the tick ladder.

| Price levels | Tick ladder (ns/op) | Heap (ns/op) | Heap ÷ tick |
|---:|---:|---:|---:|
| 100 | 18.1 | 32.9 | 1.8x |
| 1,000 | 15.7 | 122.3 | 7.8x |
| 10,000 | 14.7 | 623.9 | 42.6x |

### Random mix

```mermaid
xychart-beta
    title "Random mix: ns per operation (lower is better)"
    x-axis "price levels" ["100", "1,000", "10,000"]
    y-axis "ns per operation" 0 --> 180
    line [15.1, 15.1, 15.2]
    line [17.9, 34.2, 157.3]
```

Lines, in the order they are listed in the chart source: **tick ladder** first, **heap** second. In the Mermaid chart the lower, flatter line is the tick ladder.

| Price levels | Tick ladder (ns/op) | Heap (ns/op) | Heap ÷ tick |
|---:|---:|---:|---:|
| 100 | 15.1 | 17.9 | 1.2x |
| 1,000 | 15.1 | 34.2 | 2.3x |
| 10,000 | 15.2 | 157.3 | 10.4x |

## Summary at 10,000 price levels

| Workload | Tick ladder (ns/op) | Heap (ns/op) | Heap ÷ tick |
|---|---:|---:|---:|
| Add a resting order | 21.7 | 659.8 | 30.5x |
| Add an order that matches | 21.9 | 32.6 | 1.5x |
| Cancel | 14.7 | 623.9 | 42.6x |
| Random mix | 15.2 | 157.3 | 10.4x |

## What the numbers show

- **The tick ladder stays flat as the number of levels grows.** Its add, match and random-mix times are about the same at 100, 1,000 and 10,000 levels.
- **The heap gets slower with more levels on add and cancel.** A heap cannot search by price, so every add and cancel scans the price entries on that side. Add goes from 29.0 to 659.8 ns and cancel from 32.9 to 623.9 ns between 100 and 10,000 levels.
- **Matching is close.** Matching only touches the top of the heap, so the heap book stays within about 1.4x to 1.5x of the ladder even at 10,000 levels.

## Limits of this benchmark

- Every level in these workloads is occupied, so the heap holds about L/2 entries per side. A real book usually has fewer active levels, which would favor the heap.
- The ladder's weak spot is not tested. When the best level empties, the ladder scans forward for the next occupied slot, and here the occupied levels are next to each other, so that scan is short. A sparse book with big gaps would cost the ladder more.
- Tick cancel gets slightly faster as levels increase (18.1, 15.7, 14.7 ns). The code does the same work at every size, so I can't explain this from the algorithm. It is probably a memory or cache effect, and I haven't verified it.


## limitations
- self-trade prevention not implemented
- multithreading
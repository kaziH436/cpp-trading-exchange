# cpp-trading-exchange

A high-performance trading exchange engine written in C++26.

The exchange implements core matching-engine components: order intake, a price-time-priority matching algorithm, and market-data dissemination — built with low-latency primitives (lock-free queues, memory pools, RDTSC timing).

## Quick start

```bash
bazel build //...   # build everything
bazel test //...    # run all tests
```

See [BAZEL_BUILD.md](BAZEL_BUILD.md) for full build instructions, available targets, and compiler flags.

## Project layout, fix it based on the real structure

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

`L` = number of distinct prices on one side of the book (heap version).
`T` = number of ticks in the price window (ladder version).

| | **Heap: max heap for bids, min heap for asks** (`OrderBookHeap`) | **Optimized: tick-indexed vector (ladder)** (`OrderBook`) |
|---|---|---|
| **Data structure** | One binary heap per side (a `vector` kept as a heap), one entry per price: `{price, head, tail}`. `head` and `tail` are pool indices of the oldest and newest order at that price, which form a doubly linked list. Finding a price is a linear scan (no price hash table) | One flat `vector` of price levels shared by both sides, slot = `(price - minPrice) / tickSize`. Each slot holds `{head, tail}` of the same doubly linked list. Cached `bestBid` and `bestAsk` indices |
| **Order storage and cancel lookup** | Memory pool plus a hash map from order ID to pool index | Same |
| **Time priority** | Doubly linked list at each price (first in, first out) | Same |
| **Best price / best order** | O(1) (top of the heap) | O(1) (cached best index) |
| **Order at a new price** | **O(L)** scan to check the price is not already there, then O(log L) heap push | **O(1)**: index by arithmetic, link at the tail, update the best index with one compare |
| **Order at an existing price** | **O(L)** scan to find the price, then O(1) append | **O(1)**: index by arithmetic, link at the tail |
| **Remove an emptied best price (after a fill)** | O(log L) heap pop | Step the best index to the next non-empty slot: amortized cheap, worst case O(T) |
| **Cancel that leaves the price non-empty** | **O(L)**: a scan finds the price's heap entry, then O(1) unlink | **O(1)**: index by arithmetic, O(1) unlink |
| **Cancel that empties a price** | **O(L)** scan plus **O(L)** heap rebuild (`make_heap`) | O(1) unlink. If it was the best price, step the best index to the next non-empty slot: amortized cheap, worst case O(T) |
| **Price range** | Any price | Fixed window set at construction. Prices outside it, or off a tick, are rejected (`PriceOutOfRange`) |
| **Memory** | Reserved up front: 2 heaps x `poolCapacity` entries x 16 bytes. For a 100,000-order pool that is about 3.2 MB, of which only the `L` used entries hold prices | Allocated up front: `T` slots x 8 bytes (`head` and `tail`). For a 10,000-tick window that is about 80 KB |
| **Operations implemented** | add, cancel, update, disconnect, self-trade prevention | add, cancel, modify (quantity and price) |

# system design

# benchmark results between different data structures 
  # Takeaway for the best data structure

## limitations
- self-trade prevention not implemented
- multithreading
- 
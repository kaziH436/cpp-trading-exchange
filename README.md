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

limitations for market order (edge cases)
- when the opposite side is empty and part of a market order is still unfilled, what should happen to that remainder since there isn't a price?
  - cancelling the order 


# system design
# go over the code functions in tick_order, test.cpp, mem_pool.h
# benchmark results between different data structures so 1. different operations per data structures and 2. different workloads
  # Takeaway for the best data structure
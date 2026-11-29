# C++ Multithreading

## Handling Multiple Clients Calling `placeOrder()` Simultaneously

- Each client runs on a separate thread.
- These client threads are separate from the trading engine's thread.
- When multiple threads attempt to write to the same data structure at the same time, a **mutex (mutual exclusion)** is needed.
- Queue of events when writing to the same data structure at the same time:
  - 

---

# Liquidity-Taking Strategies

## 1. Following the Trend

- **Idea:** Follow the existing direction of an asset's price movement.

### How Do We Define the Trend?

- **Moving Average Crossover Algorithm:**
  - Calculate two moving averages of an asset's price:
    - Short-term moving average
    - Long-term moving average

### Trading Signals

- Buy signal:
- Sell signal:

### Other Factors

- If the quantity is higher, the order book will go through more depths, and the price may be lower.
- Public perception of the trade.

## 2. Mean Reversion

**Idea:** Two highly similar companies have stock prices that move together. If their prices diverge for no fundamental reason, you bet that the gap will eventually close.

- **Divergence:** The price of one stock goes down while the price of the other goes up.
- Track the historical spread (standard deviation) between their prices.
- Calculate the z-score of the spread to determine how far it deviates from the historical average.
- Based on macroeconomics.

---

# Market Making

**Idea:** Provide liquidity on an exchange.

- Does not bet on whether prices will go up or down.
- Aims for stable profits without much risk.
- Makes small profits per trade that add up over time.
- High liquidity means:
  - The bid-offer spread is small.
  - Trading volumes are large.

### ETF Trading Based on NAV

- **Market Price > NAV:**
  - Sell the ETF.

- **Market Price < NAV:**
  - Buy the ETF.

---

# Factors of Trading

1. **Price**
2. **Market Position:** How much investment is going into sectors such as technology or oil.
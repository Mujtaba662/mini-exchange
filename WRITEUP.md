# Building a mini exchange: what I built, what I measured, what I learned

## Goal

Build every part of a trading round trip, measure where the time goes, and make it faster one change at a time with a number before and after each change.

The round trip: an order changes the book → the exchange publishes market data → a trader reads it, decides, and sends an order → the exchange matches it and replies.

## 1. Matching engine

A limit order book for one symbol with price-time priority: the best price trades first, and at the same price the oldest order trades first. Trades happen at the resting order's price. Prices are integer ticks, never floats.

The first version used `std::map` for price levels, `std::list` for the orders at each price, and `std::unordered_map` from order id to its position. These are easy to get right, and getting it right came first: a randomized test runs hundreds of thousands of random orders and cancels through this book and through a deliberately simple reference book (one vector, scanned every time), and requires them to agree on every trade after every operation.

## 2. Protocol

Every message is a packed, fixed-size struct with a 4-byte header: total length, type, version. Fixed sizes mean the reader knows how many bytes to wait for as soon as it has the header, and decoding is one `memcpy`, with no parsing and no allocation.

TCP is a byte stream, not a message stream: one `recv()` can return half a message or five messages glued together. `FrameReader` buffers the bytes and hands out only whole messages. The test feeds 5,000 messages through it in random chunk sizes from 1 to 70 bytes.

One bug the tests found: when an order sweeps several price levels, the exchange sends one BookUpdate per level. A receiver that checked its book after every update saw a "wrong" top of book halfway through the sweep. The fix was an end-of-event flag on the last update of each event, and receivers check only then. Real feeds solve the same problem the same way.

## 3. Network layer

One thread, one `epoll` loop, everything non-blocking.

- **Order entry over TCP.** `TCP_NODELAY` is on, so small replies aren't held back waiting to be batched by the kernel (Nagle's algorithm). Replies are queued per connection and written with one `send()`; if the socket buffer is full, the rest waits for `EPOLLOUT`. A client more than 64 MB behind on reading is disconnected instead of letting it use up the exchange's memory.
- **Market data over UDP.** UDP never waits, which is the point: a slow receiver must not slow the exchange down. The cost is that datagrams can be dropped, so every message has a sequence number and receivers count gaps.
- **Cancel on disconnect.** When a session drops, its resting orders are pulled and everyone sees it in the market data. Otherwise orders from a crashed client would stay live.

The matching logic (`Engine`) has no sockets in it. The server turns bytes into calls and calls into bytes. That split made the engine testable with plain function calls, including a test where a receiver that only sees the public feed has to end up with the exchange's exact book after 200,000 random messages.

## 4. Trading client

The trader subscribes to the feed, rebuilds the book level by level, and checks its top of book against the one the exchange includes in every update. Across every run: 0 sequence gaps and 0 mismatches.

Every 10th market event it reacts: if it has no order resting it joins the best bid with a 1-lot buy, otherwise it cancels. Both sockets are polled in a busy loop instead of sleeping in `epoll_wait`, because waking a sleeping thread costs microseconds.

## 5. Measurement and optimization

### What gets measured

All timestamps come from `CLOCK_MONOTONIC`, which is the same clock in every process on one machine, so the exchange's send time can be compared with the trader's receive time.

- **Decision time:** datagram read → order encoded. Pure application work.
- **Tick-to-trade:** datagram read → `send()` returned. Decision time plus handing the order to the kernel.
- **Round trip:** just before `send()` → Ack read back.
- **Exchange time per message:** inside the server, from a decoded message to its replies and market data being sent.

I report p50, p99 and p99.9 instead of averages. In trading the slow tail is what costs money, and an average hides it.

One measurement mistake worth remembering: I first started the round-trip clock *after* `send()` returned, and got a round trip shorter than tick-to-trade, which is impossible. On loopback, `send()` can return after the other process has already processed the order and replied. The clock now starts just before `send()`.

### Optimization 1: the order book (1.8x throughput)

The first book's cost was memory, not logic: every order allocated a list node and a hash node, and the price levels were scattered around the heap in a tree. `FastOrderBook` keeps the exact same behavior (it passes every test the first one does) with a different layout:

| Problem | Change |
|---|---|
| Finding a price level walks a tree | Levels live in one array indexed by price |
| After a level empties, finding the next best price means searching | A bitmap marks non-empty prices; the next one is found with count-leading/trailing-zero instructions on 64-bit words |
| Every order allocates memory | Orders live in one preallocated pool, linked by 32-bit indexes, with a free list for reuse |
| `std::unordered_map` allocates per entry and scatters entries | A flat open-addressing hash table with linear probing and backward-shift deletion |

The trade-off is a price band: prices must fall inside the array. Real exchanges have price bands too.

A lesson from tuning the hash table: my first version mixed the id bits with a multiplicative hash, and the fast book came out *slower* at p50 than the original. Exchange order ids are sequential, so using the low bits directly puts recent orders in neighboring slots, and most cancels and fills hit recent orders. That one change made the table cache-friendly. On my desktop (Ryzen 7 7800X3D) the book went from 9.7M to 17.6M ops/s, with p50 60 → 30 ns and p99 200 → 110 ns. On a 2-vCPU cloud VM the gain was bigger, 4.4M → 11.6M (2.7x): the 7800X3D's 96 MB L3 cache already hides much of the original book's pointer chasing, so the layout change matters more on ordinary hardware.

### Optimization 2: market data batching (smaller than expected)

The exchange was spending microseconds per message, but matching takes tens of nanoseconds, so nearly all of it was `sendto()`, once per market data message. Packing all of one event's messages into one datagram (like Nasdaq's feed does) cut datagrams by about 14% and improved the exchange's p99, but barely moved the median. Most events are a single order that rests and produces a single message, so there was little to batch. `--no-batch` keeps the old behavior for comparison.

### Optimization 3: reply first

The exchange originally sent public market data before the private Ack, so every Ack waited behind a `sendto()`. It now writes the sender's reply first. `--md-first` restores the old order. `scripts/compare_modes.sh` runs every mode back to back.

### Where the time goes

| | p50 |
|---|---|
| Trader decision | 0.05 µs |
| Matching an order | ~0.03 µs |
| Tick-to-trade, total | 10 µs |
| Order round trip, total | 19 µs |

The gap between the first two rows and the totals is system calls and waking processes.

The code I wrote is now a small fraction of the total. The rest is the Linux network stack, which is why trading firms use kernel bypass (Solarflare/OpenOnload, DPDK, or FPGAs) and pin each busy-polling thread to its own CPU core.

## What I'd do next

- **Pin threads to cores** (`taskset`) and compare `--spin` on a machine with spare cores.
- **Snapshots and recovery:** a trader that joins late can't rebuild levels it never saw updates for. Real feeds offer a snapshot channel and a way to request retransmission of missed sequence numbers.
- **Multicast** instead of one unicast datagram per subscriber.
- **A journal:** write every incoming message to disk before acting on it so the exchange can be replayed after a crash.
- **Multiple symbols**, one book per symbol.
- **Kernel bypass** to attack the part of the latency that is now the kernel's, not mine.

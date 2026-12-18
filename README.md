# mini-exchange

A small stock exchange in C++20, built to learn how low-latency trading systems work end to end: a matching engine, a binary protocol, an epoll network server, a UDP market data feed, a trading client that reacts to that feed, and latency measurement at every step.

```
                 TCP (orders, acks, fills)                UDP (market data)
 ┌──────────┐ ───────────────────────────▶ ┌──────────────────┐ ─────────────────────▶ ┌──────────┐
 │ flow_gen │ ◀─────────────────────────── │  exchange_server │                        │  trader  │
 └──────────┘                              │  epoll loop      │ ◀───────────────────── │          │
  random order flow                        │  Engine          │   TCP (orders, acks)   │ rebuilds │
  (makes a busy market)                    │  FastOrderBook   │ ─────────────────────▶ │ the book,│
                                           └──────────────────┘                        │ reacts,  │
                                                                                       │ measures │
                                                                                       └──────────┘
```

## Status

- [x] **1. Matching engine**: limit orders, cancels, price-time priority, tests, baseline benchmark
- [x] **2. Binary protocol**: fixed-size packed messages for orders, acks, fills, and market data
- [x] **3. Network layer**: TCP order entry with epoll, UDP market data with sequence numbers
- [x] **4. Trading client**: rebuilds the book from the feed, checks it, and sends orders
- [x] **5. Measure and optimize**: tick-to-trade and round-trip percentiles; a rebuilt order book 1.8x faster; batched market data
- [x] **6. Write-up**: [docs/WRITEUP.md](docs/WRITEUP.md)

## Build and run

Needs Linux (the server uses epoll; on Windows use WSL), a C++20 compiler (g++ 10+), and CMake 3.16+.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

cd build && ctest --output-on-failure && cd ..   # all tests, including a live end-to-end run
./build/bench                                     # old vs new order book
scripts/run_demo.sh 10 20000                      # exchange + trader + order flow, 10 s at 20k msgs/s
scripts/compare_modes.sh 3 5                      # the network-side optimizations, side by side
```

Or run the pieces by hand in three terminals:

```bash
./build/exchange_server                       # orders on TCP 9000, market data on UDP 9001
./build/trader --seconds 15                   # start before the flow so its book starts in sync
./build/flow_gen --rate 20000 --seconds 10
```

`./build/exchange_cli` is still there for typing orders by hand against the original book.

## The pieces

| Part | Files | What it does |
|---|---|---|
| Order books | `order_book.*`, `fast_order_book.*` | `OrderBook` is the original, built on std containers. `FastOrderBook` has the same interface and behavior, rebuilt for speed (below). |
| Protocol | `protocol.hpp` | Packed fixed-size messages with a 4-byte header (length, type, version). `FrameReader` turns a TCP byte stream into whole messages. |
| Engine | `engine.*` | Validates orders, runs them through the book, sends private replies to the owning session and public market data to everyone. No sockets, so it is tested with plain function calls. |
| Server | `apps/exchange_server.cpp`, `net.*` | One-thread epoll loop. Non-blocking sockets, `TCP_NODELAY`, per-connection output buffers, cancel-on-disconnect, slow-client protection. |
| Market data | `md_book.hpp` | A receiver's level-by-level copy of the book. Checks sequence numbers for dropped datagrams and checks its top of book against the exchange's after every event. |
| Trader | `apps/trader.cpp` | Busy-polls the feed and its TCP connection, reacts to every Nth event by joining the bid or cancelling, and records latency. |
| Flow generator | `apps/flow_gen.cpp` | Sends a steady rate of random orders and cancels around a drifting price so there's a market to react to. |

### Protocol

| Message | Direction | Size | Fields |
|---|---|---|---|
| NewOrder | client → exchange | 25 B | client order id, price (ticks), qty, side |
| Cancel | client → exchange | 12 B | client order id |
| Ack | exchange → owner | 20 B | client order id, exchange order id |
| Reject | exchange → owner | 13 B | client order id, reason |
| Fill | exchange → owner | 29 B | client order id, price, qty, leaves qty, side |
| CancelAck | exchange → owner | 12 B | client order id |
| BookUpdate | exchange → all (UDP) | 54 B | seq, send time, price, new level qty, best bid, best ask, side, end-of-event flag |
| TradePrint | exchange → all (UDP) | 33 B | seq, send time, price, qty, aggressor side |

All the market data caused by one incoming order goes out in a single datagram, and only the last BookUpdate of the event carries the end-of-event flag, so a receiver checks its book only once the whole sweep has arrived.

## Results

Measured on an AMD Ryzen 7 7800X3D, Ubuntu 24.04 on WSL2. `./build/bench` and `scripts/run_demo.sh` reproduce everything here.

### Order book (`./build/bench`, 2M operations: 65% adds, 35% cancels)

| | throughput | p50 | p99 | p99.9 |
|---|---|---|---|---|
| OrderBook (std::map, std::list, std::unordered_map) | 9.7M ops/s | 60 ns | 200 ns | 1.6 µs |
| FastOrderBook | **17.6M ops/s** | **30 ns** | **110 ns** | **1.4 µs** |

Each measurement includes 20 to 40 ns of timer overhead, so the fast book's real median is in the single-digit to low tens of nanoseconds. On a 2-vCPU cloud VM with slower memory the gap was larger (4.4M vs 11.6M ops/s, 2.7x): the 7800X3D's 96 MB L3 cache hides a lot of the original book's pointer chasing.

### Full system (`scripts/run_demo.sh 10 20000`: 10 s of 20k msgs/s background flow)

| Measurement | p50 | p99 | p99.9 |
|---|---|---|---|
| Decision time in the trader (parse, update book, decide, encode) | 0.05 µs | 0.12 µs | 3.1 µs |
| Tick-to-trade (datagram read → order handed to the kernel) | 10.0 µs | 17.2 µs | 30.6 µs |
| Feed latency (exchange send stamp → trader read) | 6.8 µs | 15.0 µs | 27.0 µs |
| Order round trip (send → Ack back) | 19.2 µs | 36.2 µs | 57.4 µs |
| Exchange time per message (match + send replies and market data) | 6.9 µs | 15.4 µs | 25.8 µs |

The trader's own logic takes 50 ns; matching takes about 30 ns. Nearly everything else is the kernel's network stack (`send()`, `sendto()`, waking the other process), which is why real trading firms use kernel-bypass networking. Market data stayed exact: 242,899 messages with 0 sequence gaps and 0 book mismatches.

## Testing

| Suite | Checks | What it covers |
|---|---|---|
| `tests` | 4.9M | Every order book rule, run against **both** books, plus 400,000 random operations per book compared against a slow reference book after every step, plus wide-price and hash-growth tests for the fast book |
| `test_protocol` | 10k | Message sizes, round trips, bad headers, and 5,000 messages fed through the framer in random split sizes |
| `test_engine` | 29 | Acks, fills to both sides, rejects, cancel-on-disconnect, and 200,000 random messages after which a feed-only receiver must hold the exchange's exact book |
| `end_to_end` | live | Starts the real server, trader, and flow generator over real sockets and fails on any feed gap or book mismatch |

All of it also passes under AddressSanitizer and UndefinedBehaviorSanitizer:

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
cmake --build build-asan -j && cd build-asan && ctest --output-on-failure
```

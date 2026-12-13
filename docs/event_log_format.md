# Event Log (WAL) Binary Format — v1

Every accepted mutating command (`AddLimit`, `AddMarket`, `Cancel`) is appended to an append-only Write-Ahead Log (WAL) as a fixed-size **48-byte little-endian record** before/alongside execution. Replaying the log from offset `0` rebuilds an identical `OrderBook` state deterministically.

## Record Layout (48 Bytes)

| Offset | Size | Type | Field | Description |
| :---: | :---: | :--- | :--- | :--- |
| `0` | 4 | `uint32_t` | `magic` | Constant `0x4C4F4231` (ASCII `"LOB1"` in big-endian hex) |
| `4` | 1 | `uint8_t` | `version` | Format version (`1`) |
| `5` | 1 | `uint8_t` | `type` | `1` = `AddLimit`, `2` = `AddMarket`, `3` = `Cancel` |
| `6` | 1 | `uint8_t` | `side` | `0` = `Buy`, `1` = `Sell` (`0` for `Cancel`) |
| `7` | 1 | `uint8_t` | `flags` | Reserved (`0`) |
| `8` | 8 | `uint64_t` | `seq` | Strictly increasing 1-based WAL sequence number |
| `16` | 8 | `uint64_t` | `order_id` | Client/exchange order ID |
| `24` | 8 | `int64_t` | `price` | Integer ticks (`0` for `AddMarket` and `Cancel`) |
| `32` | 8 | `uint64_t` | `quantity` | Order quantity (`0` for `Cancel`) |
| `40` | 4 | `uint32_t` | `reserved` | Zero-filled padding (`0`) |
| `44` | 4 | `uint32_t` | `crc32` | IEEE 802.3 CRC32 (poly `0xEDB88320`) over bytes `[0..43]` |

## Crash Recovery & Truncation Rules

1. **Torn partial tail (`file_size - offset < 48`):** Caused by a crash mid-write. Truncated cleanly to `offset` (last complete valid record).
2. **Corrupted final record (`offset + 48 == file_size` with bad magic/version/seq/CRC32):** Caused by a crash mid-flush on the last record. Truncated cleanly to `offset`.
3. **Mid-log corruption (`offset + 48 < file_size` with bad record):** Not a crash tail—signals storage corruption. Replay aborts with `std::runtime_error` instead of silently discarding orders.
4. **Restart continuity:** After replay returns `last_seq`, the writer reopens in append mode initialized with `initial_seq = last_seq` so subsequent records continue at `last_seq + 1`.

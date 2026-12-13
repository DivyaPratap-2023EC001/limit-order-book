#pragma once

#include "lob/order_book.hpp"
#include "lob/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace lob {

inline constexpr std::size_t   kWalRecordSize = 48;
inline constexpr std::uint32_t kWalMagic      = 0x4C4F4231u;  // "LOB1"
inline constexpr std::uint8_t  kWalVersion    = 1;

enum class EventType : std::uint8_t {
    AddLimit  = 1,
    AddMarket = 2,
    Cancel    = 3,
};

struct EventRecord {
    EventType type{EventType::AddLimit};
    Side      side{Side::Buy};
    Sequence  seq{0};
    OrderId   order_id{0};
    Price     price{0};
    Quantity  quantity{0};
};

enum class FlushMode : std::uint8_t {
    EveryRecord,  // flush user-space buffer after every append
    EveryN,       // flush every N records (or when buffer fills)
    Manual,       // flush only when buffer fills, flush() is called, or on close
};

struct FlushPolicy {
    FlushMode   mode{FlushMode::EveryRecord};
    std::size_t flush_every_n{64};
    std::size_t buffer_bytes{64 * 1024};
    bool        sync_on_flush{false};  // true => call fdatasync() on each flush
};

struct ReplayStats {
    std::size_t records_replayed{0};
    std::size_t trades_replayed{0};
    Sequence    last_seq{0};
    OrderId     max_order_id{0};
    bool        had_corrupt_tail{false};
    std::size_t truncated_bytes{0};
};

// Pure serialization & checksum utilities (little-endian, zero UB).
std::uint32_t compute_crc32(const std::uint8_t* data, std::size_t len) noexcept;
std::array<std::uint8_t, kWalRecordSize> encode_record(const EventRecord& rec) noexcept;
bool decode_record(const std::array<std::uint8_t, kWalRecordSize>& raw, EventRecord& out) noexcept;

class EventLogWriter {
public:
    EventLogWriter(const std::filesystem::path& path,
                   FlushPolicy policy = {},
                   Sequence initial_seq = 0,
                   bool append = false);
    ~EventLogWriter();

    EventLogWriter(const EventLogWriter&) = delete;
    EventLogWriter& operator=(const EventLogWriter&) = delete;

    Sequence append_limit(OrderId id, Side side, Price price, Quantity quantity);
    Sequence append_market(OrderId id, Side side, Quantity quantity);
    Sequence append_cancel(OrderId id);

    void flush();
    void close();

    Sequence    last_seq() const noexcept { return seq_; }
    std::size_t buffered_bytes() const noexcept { return buffer_.size(); }
    bool        is_open() const noexcept { return fd_ >= 0; }

private:
    Sequence append_record(EventRecord rec);

    int                       fd_{-1};
    FlushPolicy               policy_{};
    Sequence                  seq_{0};
    std::size_t               records_since_flush_{0};
    std::vector<std::uint8_t> buffer_;
};

// Replays a WAL into `book`. If the file does not exist, returns zeroed ReplayStats.
// When `truncate_corrupt_tail` is true, a torn/corrupted final record is truncated cleanly.
// Corruption before the final record always throws std::runtime_error.
ReplayStats replay_event_log(const std::filesystem::path& path,
                             OrderBook& book,
                             bool truncate_corrupt_tail = true);

}  // namespace lob

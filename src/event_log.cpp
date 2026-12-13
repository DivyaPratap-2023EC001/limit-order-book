#include "lob/event_log.hpp"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace lob {

namespace {

constexpr std::array<std::uint32_t, 256> make_crc32_table() noexcept {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        table[i] = c;
    }
    return table;
}

inline constexpr auto kCrcTable = make_crc32_table();

void write_u32_le(std::uint8_t* dst, std::uint32_t v) noexcept {
    dst[0] = static_cast<std::uint8_t>(v & 0xFFu);
    dst[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

void write_u64_le(std::uint8_t* dst, std::uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) {
        dst[i] = static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFu);
    }
}

std::uint32_t read_u32_le(const std::uint8_t* src) noexcept {
    return static_cast<std::uint32_t>(src[0]) |
           (static_cast<std::uint32_t>(src[1]) << 8) |
           (static_cast<std::uint32_t>(src[2]) << 16) |
           (static_cast<std::uint32_t>(src[3]) << 24);
}

std::uint64_t read_u64_le(const std::uint8_t* src) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<std::uint64_t>(src[i]) << (i * 8);
    }
    return v;
}

void write_all(int fd, const std::uint8_t* data, std::size_t len) {
    std::size_t written = 0;
    while (written < len) {
        const ssize_t n = ::write(fd, data + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            throw std::runtime_error(std::string("WAL write failed: ") + std::strerror(errno));
        }
        written += static_cast<std::size_t>(n);
    }
}

}  // namespace

std::uint32_t compute_crc32(const std::uint8_t* data, std::size_t len) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i) {
        crc = kCrcTable[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

std::array<std::uint8_t, kWalRecordSize> encode_record(const EventRecord& rec) noexcept {
    std::array<std::uint8_t, kWalRecordSize> raw{};
    write_u32_le(raw.data() + 0, kWalMagic);
    raw[4] = kWalVersion;
    raw[5] = static_cast<std::uint8_t>(rec.type);
    raw[6] = static_cast<std::uint8_t>(rec.side);
    raw[7] = 0;
    write_u64_le(raw.data() + 8, rec.seq);
    write_u64_le(raw.data() + 16, rec.order_id);
    write_u64_le(raw.data() + 24, static_cast<std::uint64_t>(rec.price));
    write_u64_le(raw.data() + 32, rec.quantity);
    write_u32_le(raw.data() + 40, 0);
    const std::uint32_t crc = compute_crc32(raw.data(), 44);
    write_u32_le(raw.data() + 44, crc);
    return raw;
}

bool decode_record(const std::array<std::uint8_t, kWalRecordSize>& raw, EventRecord& out) noexcept {
    if (read_u32_le(raw.data() + 0) != kWalMagic) return false;
    if (raw[4] != kWalVersion) return false;

    const std::uint8_t type_val = raw[5];
    if (type_val < 1 || type_val > 3) return false;

    const std::uint8_t side_val = raw[6];
    if (side_val > 1) return false;

    const std::uint32_t expected_crc = read_u32_le(raw.data() + 44);
    if (compute_crc32(raw.data(), 44) != expected_crc) return false;

    out.type     = static_cast<EventType>(type_val);
    out.side     = static_cast<Side>(side_val);
    out.seq      = read_u64_le(raw.data() + 8);
    out.order_id = read_u64_le(raw.data() + 16);
    out.price    = static_cast<Price>(read_u64_le(raw.data() + 24));
    out.quantity = read_u64_le(raw.data() + 32);
    return true;
}

EventLogWriter::EventLogWriter(const std::filesystem::path& path,
                               FlushPolicy policy,
                               Sequence initial_seq,
                               bool append)
    : policy_(policy), seq_(initial_seq) {
    if (policy_.buffer_bytes < kWalRecordSize) {
        policy_.buffer_bytes = kWalRecordSize;
    }
    if (policy_.mode == FlushMode::EveryN && policy_.flush_every_n == 0) {
        policy_.flush_every_n = 1;
    }

    int flags = O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC);
    fd_ = ::open(path.c_str(), flags, 0644);
    if (fd_ < 0) {
        throw std::runtime_error("Failed to open WAL file '" + path.string() +
                                 "': " + std::strerror(errno));
    }
    buffer_.reserve(policy_.buffer_bytes);
}

EventLogWriter::~EventLogWriter() {
    try {
        close();
    } catch (...) {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }
}

Sequence EventLogWriter::append_limit(OrderId id, Side side, Price price, Quantity quantity) {
    return append_record(EventRecord{EventType::AddLimit, side, 0, id, price, quantity});
}

Sequence EventLogWriter::append_market(OrderId id, Side side, Quantity quantity) {
    return append_record(EventRecord{EventType::AddMarket, side, 0, id, 0, quantity});
}

Sequence EventLogWriter::append_cancel(OrderId id) {
    return append_record(EventRecord{EventType::Cancel, Side::Buy, 0, id, 0, 0});
}

Sequence EventLogWriter::append_record(EventRecord rec) {
    if (fd_ < 0) {
        throw std::runtime_error("Cannot append to closed WAL writer");
    }

    rec.seq = ++seq_;
    const auto raw = encode_record(rec);

    if (buffer_.size() + raw.size() > policy_.buffer_bytes) {
        flush();
    }
    buffer_.insert(buffer_.end(), raw.begin(), raw.end());
    ++records_since_flush_;

    const bool should_flush =
        (policy_.mode == FlushMode::EveryRecord) ||
        (policy_.mode == FlushMode::EveryN && records_since_flush_ >= policy_.flush_every_n);
    if (should_flush) {
        flush();
    }
    return rec.seq;
}

void EventLogWriter::flush() {
    if (fd_ < 0) return;
    if (!buffer_.empty()) {
        write_all(fd_, buffer_.data(), buffer_.size());
        buffer_.clear();
        records_since_flush_ = 0;
    }
    if (policy_.sync_on_flush) {
        if (::fdatasync(fd_) < 0) {
            throw std::runtime_error(std::string("WAL fdatasync failed: ") + std::strerror(errno));
        }
    }
}

void EventLogWriter::close() {
    if (fd_ < 0) return;
    flush();
    if (::close(fd_) < 0) {
        fd_ = -1;
        throw std::runtime_error(std::string("WAL close failed: ") + std::strerror(errno));
    }
    fd_ = -1;
}

ReplayStats replay_event_log(const std::filesystem::path& path,
                             OrderBook& book,
                             bool truncate_corrupt_tail) {
    ReplayStats stats{};
    if (!std::filesystem::exists(path)) {
        return stats;
    }

    const auto file_size = static_cast<std::size_t>(std::filesystem::file_size(path));
    if (file_size == 0) {
        return stats;
    }

    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Failed to open WAL for replay: " + path.string());
    }

    std::vector<Trade> trades;
    trades.reserve(16);

    std::size_t offset = 0;
    Sequence expected_seq = 1;
    std::array<std::uint8_t, kWalRecordSize> raw{};

    while (offset < file_size) {
        const std::size_t remaining = file_size - offset;

        if (remaining < kWalRecordSize) {
            if (!truncate_corrupt_tail) {
                throw std::runtime_error("Torn partial WAL tail at offset " + std::to_string(offset));
            }
            in.close();
            std::filesystem::resize_file(path, offset);
            stats.had_corrupt_tail = true;
            stats.truncated_bytes = remaining;
            break;
        }

        in.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(kWalRecordSize));
        if (static_cast<std::size_t>(in.gcount()) != kWalRecordSize) {
            throw std::runtime_error("Unexpected short read from WAL at offset " + std::to_string(offset));
        }

        EventRecord rec{};
        const bool decoded = decode_record(raw, rec) && (rec.seq == expected_seq);
        if (!decoded) {
            const bool is_final_record = (offset + kWalRecordSize == file_size);
            if (is_final_record && truncate_corrupt_tail) {
                in.close();
                std::filesystem::resize_file(path, offset);
                stats.had_corrupt_tail = true;
                stats.truncated_bytes = kWalRecordSize;
                break;
            }
            throw std::runtime_error("Corrupt WAL record at offset " + std::to_string(offset));
        }

        switch (rec.type) {
            case EventType::AddLimit:
                book.add_limit(rec.order_id, rec.side, rec.price, rec.quantity, trades);
                stats.trades_replayed += trades.size();
                break;
            case EventType::AddMarket:
                book.add_market(rec.order_id, rec.side, rec.quantity, trades);
                stats.trades_replayed += trades.size();
                break;
            case EventType::Cancel:
                book.cancel(rec.order_id);
                break;
        }

        ++stats.records_replayed;
        stats.last_seq = rec.seq;
        if (rec.order_id > stats.max_order_id) stats.max_order_id = rec.order_id;
        ++expected_seq;
        offset += kWalRecordSize;
    }

    return stats;
}

}  // namespace lob

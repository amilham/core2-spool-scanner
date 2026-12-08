// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace scanner_update {
constexpr uint8_t kCommandMagic = 0xB2;
constexpr uint8_t kStatusMagic = 0xB3;
constexpr size_t kHeaderBytes = 10;
constexpr size_t kPacketBytes = 244;
constexpr size_t kChunkBytes = kPacketBytes - kHeaderBytes;
constexpr size_t kStatusBytes = 20;

enum class Operation : uint8_t {
    Status = 1, EnrollData = 2, EnrollCommit = 3, ManifestBegin = 4,
    ManifestData = 5, ManifestCommit = 6, Data = 7, Commit = 8, Cancel = 9
};
enum class Phase : uint8_t {
    Idle = 0, Key = 1, ConfirmKey = 2, Manifest = 3, Payload = 4,
    Complete = 5, Error = 6
};
enum class Code : uint8_t {
    Ok = 0, Closed = 1, Busy = 2, Malformed = 3, Sequence = 4,
    OwnerRequired = 5, Signature = 6, Incompatible = 7, Storage = 8,
    Hash = 9, Cancelled = 10, Timeout = 11
};

inline uint32_t get32(const uint8_t* bytes) {
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) |
           (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
}
inline void put32(uint8_t* bytes, uint32_t value) {
    for (unsigned i = 0; i != 4; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
}

struct Frame {
    Operation operation{};
    uint32_t session = 0;
    uint32_t offset = 0;
    const uint8_t* payload = nullptr;
    size_t length = 0;
};
inline bool parseFrame(const uint8_t* bytes, size_t length, Frame& frame) {
    if (!bytes || length < kHeaderBytes || length > kPacketBytes ||
        bytes[0] != kCommandMagic || bytes[1] < 1 || bytes[1] > 9) return false;
    frame.operation = static_cast<Operation>(bytes[1]);
    frame.session = get32(bytes + 2);
    frame.offset = get32(bytes + 6);
    frame.payload = bytes + kHeaderBytes;
    frame.length = length - kHeaderBytes;
    if ((frame.operation == Operation::Status || frame.operation == Operation::Cancel) && frame.offset != 0)
        return false;
    const bool carriesData = frame.operation == Operation::EnrollData ||
                             frame.operation == Operation::ManifestData ||
                             frame.operation == Operation::Data;
    return frame.session != 0 && (carriesData ? frame.length != 0 : frame.length == 0);
}

// Only the immediately preceding successful chunk can be retried. The bytes
// must match too: an ACK loss never permits a different rewrite at that offset.
class ChunkCursor {
public:
    enum class Result { Append, Duplicate, OutOfOrder, Invalid };
    void reset(uint32_t total) { total_ = total; next_ = 0; previousLength_ = 0; }
    Result classify(uint32_t offset, const uint8_t* data, size_t length) const {
        if (!data || length == 0 || length > kChunkBytes || offset > total_ ||
            length > total_ - offset) return Result::Invalid;
        if (previousLength_ && offset == previousOffset_ && length == previousLength_ &&
            std::memcmp(data, previous_, length) == 0) return Result::Duplicate;
        return offset == next_ ? Result::Append : Result::OutOfOrder;
    }
    void accepted(const uint8_t* data, size_t length) {
        previousOffset_ = next_;
        previousLength_ = length;
        std::memcpy(previous_, data, length);
        next_ += static_cast<uint32_t>(length);
    }
    uint32_t next() const { return next_; }
    uint32_t total() const { return total_; }
    bool complete() const { return total_ != 0 && next_ == total_; }
private:
    uint32_t total_ = 0;
    uint32_t next_ = 0;
    uint32_t previousOffset_ = 0;
    size_t previousLength_ = 0;
    uint8_t previous_[kChunkBytes]{};
};
}  // namespace scanner_update

// SPDX-License-Identifier: GPL-3.0-only
// Bambu HKDF parameters: Bambu-Research-Group/RFID-Tag-Guide/deriveKeys.py.
// Portable SHA-256/HMAC implementation using the SHA-256 specification.
#include "BambuCore.h"

#include <cstring>

namespace bambu {
namespace {

class Sha256 {
public:
    Sha256() : length_(0), used_(0) {
        const uint32_t initial[8] = {
            0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
            0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
        std::memcpy(state_, initial, sizeof(state_));
    }

    void update(const uint8_t* bytes, size_t count) {
        length_ += static_cast<uint64_t>(count) * 8;
        while (count) {
            const size_t room = sizeof(buffer_) - used_;
            const size_t take = count < room ? count : room;
            std::memcpy(buffer_ + used_, bytes, take);
            used_ += take;
            bytes += take;
            count -= take;
            if (used_ == sizeof(buffer_)) {
                compress(buffer_);
                used_ = 0;
            }
        }
    }

    void finish(uint8_t digest[32]) {
        buffer_[used_++] = 0x80;
        if (used_ > 56) {
            std::memset(buffer_ + used_, 0, sizeof(buffer_) - used_);
            compress(buffer_);
            used_ = 0;
        }
        std::memset(buffer_ + used_, 0, 56 - used_);
        for (size_t i = 0; i < 8; ++i) {
            buffer_[63 - i] = static_cast<uint8_t>(length_ >> (8 * i));
        }
        compress(buffer_);
        for (size_t i = 0; i < 8; ++i) {
            for (size_t j = 0; j < 4; ++j) {
                digest[4 * i + j] = static_cast<uint8_t>(state_[i] >> (24 - 8 * j));
            }
        }
    }

private:
    static uint32_t rotate(uint32_t value, unsigned bits) {
        return (value >> bits) | (value << (32 - bits));
    }

    void compress(const uint8_t block[64]) {
        static const uint32_t constants[64] = {
            0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
            0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
            0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
            0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
            0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
            0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
            0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
            0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
            0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
            0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
            0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
            0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
            0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
            0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
            0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
            0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};
        uint32_t schedule[64];
        for (size_t i = 0; i < 16; ++i) {
            schedule[i] = (static_cast<uint32_t>(block[4 * i]) << 24) |
                          (static_cast<uint32_t>(block[4 * i + 1]) << 16) |
                          (static_cast<uint32_t>(block[4 * i + 2]) << 8) |
                          static_cast<uint32_t>(block[4 * i + 3]);
        }
        for (size_t i = 16; i < 64; ++i) {
            const uint32_t a = schedule[i - 15];
            const uint32_t b = schedule[i - 2];
            const uint32_t small0 = rotate(a, 7) ^ rotate(a, 18) ^ (a >> 3);
            const uint32_t small1 = rotate(b, 17) ^ rotate(b, 19) ^ (b >> 10);
            schedule[i] = schedule[i - 16] + small0 + schedule[i - 7] + small1;
        }
        uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
        uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
        for (size_t i = 0; i < 64; ++i) {
            const uint32_t big1 = rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25);
            const uint32_t choice = (e & f) ^ (~e & g);
            const uint32_t t1 = h + big1 + choice + constants[i] + schedule[i];
            const uint32_t big0 = rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22);
            const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = big0 + majority;
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
        state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
    }

    uint32_t state_[8];
    uint64_t length_;
    uint8_t buffer_[64];
    size_t used_;
};

void hmacSha256(const uint8_t* key, size_t keyLength,
                const uint8_t* message, size_t messageLength, uint8_t output[32]) {
    uint8_t paddedKey[64] = {};
    if (keyLength > sizeof(paddedKey)) {
        Sha256 keyHash;
        keyHash.update(key, keyLength);
        keyHash.finish(paddedKey);
    } else {
        std::memcpy(paddedKey, key, keyLength);
    }
    for (size_t i = 0; i < sizeof(paddedKey); ++i) paddedKey[i] ^= 0x36;
    Sha256 inner;
    inner.update(paddedKey, sizeof(paddedKey));
    inner.update(message, messageLength);
    uint8_t innerDigest[32];
    inner.finish(innerDigest);
    for (size_t i = 0; i < sizeof(paddedKey); ++i) paddedKey[i] ^= 0x36 ^ 0x5c;
    Sha256 outer;
    outer.update(paddedKey, sizeof(paddedKey));
    outer.update(innerDigest, sizeof(innerDigest));
    outer.finish(output);
}

}  // namespace

bool deriveKeys(const uint8_t* uid, size_t uidLength, uint8_t keys[16][6]) {
    if (!keys) return false;
    if (!uid || (uidLength != 4 && uidLength != 7 && uidLength != 10)) {
        std::memset(keys, 0, 96);
        return false;
    }
    // Copy before writing output so callers can safely use overlapping storage.
    uint8_t uidCopy[10];
    std::memcpy(uidCopy, uid, uidLength);
    const uint8_t salt[16] = {
        0x9a, 0x75, 0x9c, 0xf2, 0xc4, 0xf7, 0xca, 0xff,
        0x22, 0x2c, 0xb9, 0x76, 0x9b, 0x41, 0xbc, 0x96};
    const uint8_t info[7] = {'R', 'F', 'I', 'D', '-', 'A', 0};
    uint8_t prk[32];
    hmacSha256(salt, sizeof(salt), uidCopy, uidLength, prk);

    uint8_t previous[32];
    uint8_t message[32 + sizeof(info) + 1];
    uint8_t expanded[96];
    size_t previousLength = 0;
    for (uint8_t counter = 1; counter <= 3; ++counter) {
        if (previousLength) std::memcpy(message, previous, previousLength);
        std::memcpy(message + previousLength, info, sizeof(info));
        message[previousLength + sizeof(info)] = counter;
        hmacSha256(prk, sizeof(prk), message, previousLength + sizeof(info) + 1,
                   previous);
        std::memcpy(expanded + (counter - 1) * 32, previous, sizeof(previous));
        previousLength = sizeof(previous);
    }
    std::memcpy(keys, expanded, sizeof(expanded));
    return true;
}

}  // namespace bambu

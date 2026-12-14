#include "moonlite/core/hash.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace moonlite {

namespace {

constexpr uint32_t kIV[8] = {
    0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
    0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19,
};

constexpr uint8_t kMsgPerm[16] = {2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8};

constexpr uint32_t kFlagChunkStart = 1u << 0;
constexpr uint32_t kFlagChunkEnd = 1u << 1;
constexpr uint32_t kFlagParent = 1u << 2;
constexpr uint32_t kFlagRoot = 1u << 3;
constexpr uint32_t kFlagKeyedHash = 1u << 4;

constexpr size_t kBlockLen = 64;
constexpr size_t kChunkLen = 1024;

inline uint32_t rotr32(uint32_t x, int n) noexcept {
    return (x >> n) | (x << (32 - n));
}

inline uint32_t load_le32(const uint8_t* p) noexcept {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

inline void store_le32(uint8_t* p, uint32_t v) noexcept {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
}

inline void g(std::array<uint32_t, 16>& state, size_t a, size_t b, size_t c, size_t d, uint32_t mx, uint32_t my) noexcept {
    state[a] = state[a] + state[b] + mx;
    state[d] = rotr32(state[d] ^ state[a], 16);
    state[c] = state[c] + state[d];
    state[b] = rotr32(state[b] ^ state[c], 12);
    state[a] = state[a] + state[b] + my;
    state[d] = rotr32(state[d] ^ state[a], 8);
    state[c] = state[c] + state[d];
    state[b] = rotr32(state[b] ^ state[c], 7);
}

inline void round_fn(std::array<uint32_t, 16>& state, const std::array<uint32_t, 16>& m) noexcept {
    g(state, 0, 4, 8, 12, m[0], m[1]);
    g(state, 1, 5, 9, 13, m[2], m[3]);
    g(state, 2, 6, 10, 14, m[4], m[5]);
    g(state, 3, 7, 11, 15, m[6], m[7]);
    g(state, 0, 5, 10, 15, m[8], m[9]);
    g(state, 1, 6, 11, 12, m[10], m[11]);
    g(state, 2, 7, 8, 13, m[12], m[13]);
    g(state, 3, 4, 9, 14, m[14], m[15]);
}

std::array<uint32_t, 16> compress(const std::array<uint32_t, 8>& cv,
                                  const uint8_t block[kBlockLen],
                                  uint64_t counter,
                                  uint32_t block_len,
                                  uint32_t flags) noexcept {
    std::array<uint32_t, 16> m{};
    for (size_t i = 0; i < 16; ++i) {
        m[i] = load_le32(block + i * 4);
    }

    std::array<uint32_t, 16> state{
        cv[0], cv[1], cv[2], cv[3],
        cv[4], cv[5], cv[6], cv[7],
        kIV[0], kIV[1], kIV[2], kIV[3],
        uint32_t(counter), uint32_t(counter >> 32), block_len, flags,
    };

    for (int r = 0; r < 7; ++r) {
        round_fn(state, m);
        if (r < 6) {
            std::array<uint32_t, 16> next_m{};
            for (size_t i = 0; i < 16; ++i) next_m[i] = m[kMsgPerm[i]];
            m = next_m;
        }
    }

    for (size_t i = 0; i < 8; ++i) {
        state[i] ^= state[i + 8];
        state[i + 8] ^= cv[i];
    }
    return state;
}

struct Output {
    std::array<uint32_t, 8> input_cv{};
    uint8_t block[kBlockLen]{};
    uint64_t counter{0};
    uint32_t block_len{0};
    uint32_t flags{0};

    std::array<uint32_t, 8> chaining_value() const noexcept {
        auto out = compress(input_cv, block, counter, block_len, flags);
        std::array<uint32_t, 8> cv{};
        for (size_t i = 0; i < 8; ++i) cv[i] = out[i];
        return cv;
    }

    Hash256 root_hash() const noexcept {
        auto out = compress(input_cv, block, 0, block_len, flags | kFlagRoot);
        Hash256 res{};
        for (size_t i = 0; i < 8; ++i) {
            store_le32(res.data() + i * 4, out[i]);
        }
        return res;
    }
};

Output hash_chunk_with_iv(const std::array<uint32_t, 8>& iv,
                           const uint8_t* data,
                           size_t len,
                           uint64_t chunk_counter,
                           uint32_t base_flags) noexcept {
    std::array<uint32_t, 8> cv = iv;

    size_t offset = 0;
    uint32_t blocks = 0;
    while (len - offset > kBlockLen) {
        uint8_t block[kBlockLen];
        std::memcpy(block, data + offset, kBlockLen);
        const uint32_t flags = base_flags | (blocks == 0 ? kFlagChunkStart : 0u);
        auto out = compress(cv, block, chunk_counter, kBlockLen, flags);
        for (size_t i = 0; i < 8; ++i) cv[i] = out[i];
        offset += kBlockLen;
        ++blocks;
    }

    Output final_out;
    final_out.input_cv = cv;
    std::memset(final_out.block, 0, kBlockLen);
    const size_t rem = len - offset;
    if (rem > 0) {
        std::memcpy(final_out.block, data + offset, rem);
    }
    final_out.counter = chunk_counter;
    final_out.block_len = static_cast<uint32_t>(rem);
    final_out.flags = base_flags | (blocks == 0 ? kFlagChunkStart : 0u) | kFlagChunkEnd;
    return final_out;
}

Output parent_output_with_iv(const std::array<uint32_t, 8>& iv,
                             const std::array<uint32_t, 8>& left_cv,
                             const std::array<uint32_t, 8>& right_cv,
                             uint32_t base_flags) noexcept {
    Output out;
    out.input_cv = iv;
    for (size_t i = 0; i < 8; ++i) {
        store_le32(out.block + i * 4, left_cv[i]);
        store_le32(out.block + 32 + i * 4, right_cv[i]);
    }
    out.counter = 0;
    out.block_len = kBlockLen;
    out.flags = base_flags | kFlagParent;
    return out;
}

Hash256 blake3_impl(const std::array<uint32_t, 8>& iv, std::span<const std::byte> data, uint32_t base_flags) noexcept {
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(data.data());
    const size_t total_len = data.size();

    if (total_len <= kChunkLen) {
        return hash_chunk_with_iv(iv, bytes, total_len, 0, base_flags).root_hash();
    }

    std::array<std::array<uint32_t, 8>, 64> cv_stack{};
    size_t stack_len = 0;

    auto push_cv = [&](std::array<uint32_t, 8> new_cv, uint64_t total_chunks) {
        while ((total_chunks & 1ULL) == 0ULL && stack_len > 0) {
            new_cv = parent_output_with_iv(iv, cv_stack[--stack_len], new_cv, base_flags).chaining_value();
            total_chunks >>= 1ULL;
        }
        cv_stack[stack_len++] = new_cv;
    };

    size_t offset = 0;
    uint64_t chunk_idx = 0;
    while (total_len - offset > kChunkLen) {
        auto out = hash_chunk_with_iv(iv, bytes + offset, kChunkLen, chunk_idx, base_flags);
        ++chunk_idx;
        push_cv(out.chaining_value(), chunk_idx);
        offset += kChunkLen;
    }

    Output last_out = hash_chunk_with_iv(iv, bytes + offset, total_len - offset, chunk_idx, base_flags);
    while (stack_len > 0) {
        last_out = parent_output_with_iv(iv, cv_stack[--stack_len], last_out.chaining_value(), base_flags);
    }
    return last_out.root_hash();
}

} // namespace

Hash256 blake3_256(std::span<const std::byte> data) noexcept {
    std::array<uint32_t, 8> iv;
    std::copy(std::begin(kIV), std::end(kIV), iv.begin());
    return blake3_impl(iv, data, 0u);
}

Hash256 blake3_keyed_256(const Hash256& key, std::span<const std::byte> data) noexcept {
    std::array<uint32_t, 8> key_words{};
    for (size_t i = 0; i < 8; ++i) {
        key_words[i] = load_le32(key.data() + i * 4);
    }
    return blake3_impl(key_words, data, kFlagKeyedHash);
}

std::string hash_to_hex(const Hash256& h) noexcept {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (uint8_t b : h) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

} // namespace moonlite

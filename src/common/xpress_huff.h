#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "common/types.h"

namespace xpress {

// Pure C++ implementation of Microsoft [MS-XCA] 2.2 LZ77+Huffman (XPRESS_HUFF | RAW),
// compatible with Windows cabinet.dll COMPRESS_ALGORITHM_XPRESS_HUFF | COMPRESS_RAW.
inline bool DecompressHuff(const u8* src, size_t src_size, u8* dst, size_t dst_size) {
    if (dst_size == 0) {
        return true;
    }
    if (!src || src_size < 256) {
        return false;
    }

    struct Tables {
        u16 sym[1u << 15];
        u8 len[1u << 15];
    };
    static thread_local Tables tbl;

    size_t in_pos = 0;
    size_t out_pos = 0;

    while (out_pos < dst_size) {
        if (in_pos + 256 > src_size) {
            return false;
        }

        // 1. Read 512 4-bit Huffman code lengths (256 bytes: low nibble = even symbol, high nibble = odd symbol).
        u8 lengths[512];
        u32 count[16] = {};
        for (u32 i = 0; i < 256; ++i) {
            const u8 b = src[in_pos++];
            const u8 lo = b & 0x0Fu;
            const u8 hi = b >> 4;
            lengths[i * 2] = lo;
            lengths[i * 2 + 1] = hi;
            ++count[lo];
            ++count[hi];
        }
        count[0] = 0;

        // 2. Build canonical MSB-first 15-bit lookup table.
        u32 next_code[16] = {};
        u32 code = 0;
        for (u32 bits = 1; bits <= 15; ++bits) {
            code = (code + count[bits - 1]) << 1;
            next_code[bits] = code;
        }
        // Validate Kraft inequality (complete prefix code or single-symbol edge case).
        u32 total_filled = 0;
        for (u32 s = 0; s < 512; ++s) {
            const u8 l = lengths[s];
            if (!l) {
                continue;
            }
            const u32 c = next_code[l]++;
            const u32 shift = 15u - l;
            const u32 start = c << shift;
            const u32 fill = 1u << shift;
            if (start + fill > (1u << 15)) {
                return false;
            }
            std::fill_n(tbl.sym + start, fill, static_cast<u16>(s));
            std::fill_n(tbl.len + start, fill, l);
            total_filled += fill;
        }
        if (total_filled == 0) {
            return false;
        }

        // 3. Initialize 32-bit MSB-first bitstream from two 16-bit LE words.
        auto read_u16_le = [&]() -> u32 {
            if (in_pos + 2 > src_size) {
                return 0;
            }
            const u32 v = static_cast<u32>(src[in_pos]) | (static_cast<u32>(src[in_pos + 1]) << 8);
            in_pos += 2;
            return v;
        };

        u32 bit_buf = (read_u16_le() << 16) | read_u16_le();
        int bit_count = 16; // extra bits available beyond the top 16 (total valid = bit_count + 16)

        auto consume = [&](int n) {
            bit_buf <<= n;
            bit_count -= n;
            if (bit_count < 0) {
                bit_buf |= read_u16_le() << (-bit_count);
                bit_count += 16;
            }
        };

        const size_t chunk_end = std::min(dst_size, out_pos + 65536u);

        while (out_pos < chunk_end) {
            const u32 idx = bit_buf >> 17; // top 15 bits
            const u16 s = tbl.sym[idx];
            const u8 l = tbl.len[idx];
            if (!l) {
                return false;
            }
            consume(l);

            if (s < 256) {
                dst[out_pos++] = static_cast<u8>(s);
                continue;
            }

            if (s == 256 && in_pos >= src_size && out_pos >= dst_size) {
                break;
            }

            const u32 sym = static_cast<u32>(s) - 256u;
            u32 match_len = sym & 0x0Fu;
            const u32 offset_bits = sym >> 4;

            if (match_len == 15) {
                if (in_pos >= src_size) {
                    return false;
                }
                const u8 extra = src[in_pos++];
                if (extra == 255) {
                    if (in_pos + 2 > src_size) {
                        return false;
                    }
                    match_len = static_cast<u32>(src[in_pos]) | (static_cast<u32>(src[in_pos + 1]) << 8);
                    in_pos += 2;
                    if (match_len == 0) {
                        if (in_pos + 4 > src_size) {
                            return false;
                        }
                        match_len = static_cast<u32>(src[in_pos]) | (static_cast<u32>(src[in_pos + 1]) << 8) |
                                    (static_cast<u32>(src[in_pos + 2]) << 16) | (static_cast<u32>(src[in_pos + 3]) << 24);
                        in_pos += 4;
                    }
                } else {
                    match_len = 15u + extra;
                }
            }
            match_len += 3;

            u32 offset = 1u << offset_bits;
            if (offset_bits > 0) {
                offset += bit_buf >> (32u - offset_bits);
                consume(static_cast<int>(offset_bits));
            }

            if (offset == 0 || offset > out_pos || out_pos + match_len > dst_size) {
                return false;
            }
            for (u32 i = 0; i < match_len; ++i) {
                dst[out_pos] = dst[out_pos - offset];
                ++out_pos;
            }
        }

        // If another chunk follows, consume the chunk-ending EOF symbol (256) if present.
        if (out_pos < dst_size && in_pos < src_size) {
            const u32 idx = bit_buf >> 17;
            if (tbl.sym[idx] == 256 && tbl.len[idx] != 0) {
                consume(tbl.len[idx]);
            }
        }
    }

    return out_pos == dst_size;
}

} // namespace xpress

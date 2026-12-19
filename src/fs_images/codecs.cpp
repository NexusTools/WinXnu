#include "fs_images/codecs.h"

#include <algorithm>
#include <cstring>
#include <limits>

#include <bzlib.h>
#include <lzma.h>
#include <lzfse.h>
#pragma warning(push)
#pragma warning(disable: 4244)
extern "C" {
#include <lzvn_decode_base.h>
}
#pragma warning(pop)
#include <zlib.h>

#include <cstdlib>

extern "C" void bz_internal_error(int /*errcode*/) {
    std::abort();
}

namespace winxnu::fs {

namespace {

bool inflate_impl(const uint8_t* src,
                  size_t src_len,
                  int window_bits,
                  std::vector<uint8_t>& out,
                  size_t expected_size,
                  std::string* out_err) {
    out.clear();
    if (src_len == 0) {
        return true;
    }

    z_stream strm{};
    strm.next_in = const_cast<Bytef*>(src);
    strm.avail_in = static_cast<uInt>(std::min<size_t>(src_len, std::numeric_limits<uInt>::max()));
    size_t in_consumed = strm.avail_in;

    int ret = inflateInit2(&strm, window_bits);
    if (ret != Z_OK) {
        if (out_err) {
            *out_err = "inflateInit2 failed: " + std::to_string(ret);
        }
        return false;
    }

    size_t chunk = expected_size > 0 ? std::min<size_t>(expected_size, 4u * 1024u * 1024u) : 65536u;
    std::vector<uint8_t> buf(chunk);

    do {
        if (strm.avail_in == 0 && in_consumed < src_len) {
            size_t rem = src_len - in_consumed;
            uInt take = static_cast<uInt>(std::min<size_t>(rem, std::numeric_limits<uInt>::max()));
            strm.next_in = const_cast<Bytef*>(src + in_consumed);
            strm.avail_in = take;
            in_consumed += take;
        }

        strm.next_out = buf.data();
        strm.avail_out = static_cast<uInt>(buf.size());
        ret = inflate(&strm, Z_NO_FLUSH);

        if (ret != Z_OK && ret != Z_STREAM_END && ret != Z_BUF_ERROR) {
            inflateEnd(&strm);
            if (out_err) {
                *out_err = "inflate failed: " + std::to_string(ret);
            }
            return false;
        }

        size_t produced = buf.size() - strm.avail_out;
        if (produced > 0) {
            out.insert(out.end(), buf.data(), buf.data() + produced);
        }

        if (ret == Z_BUF_ERROR && produced == 0 && in_consumed >= src_len) {
            break;
        }
    } while (ret != Z_STREAM_END);

    inflateEnd(&strm);
    if (ret != Z_STREAM_END) {
        if (out_err) {
            *out_err = "inflate truncated stream";
        }
        return false;
    }
    return true;
}

} // namespace

bool decompress_zlib(const uint8_t* src,
                     size_t src_len,
                     std::vector<uint8_t>& out,
                     size_t expected_size,
                     std::string* out_err) {
    return inflate_impl(src, src_len, MAX_WBITS, out, expected_size, out_err);
}

bool decompress_raw_deflate(const uint8_t* src,
                            size_t src_len,
                            std::vector<uint8_t>& out,
                            size_t expected_size,
                            std::string* out_err) {
    return inflate_impl(src, src_len, -MAX_WBITS, out, expected_size, out_err);
}

bool decompress_bzip2(const uint8_t* src,
                      size_t src_len,
                      std::vector<uint8_t>& out,
                      size_t expected_size,
                      std::string* out_err) {
    out.clear();
    if (src_len == 0) {
        return true;
    }

    bz_stream strm{};
    int ret = BZ2_bzDecompressInit(&strm, 0, 0);
    if (ret != BZ_OK) {
        if (out_err) {
            *out_err = "BZ2_bzDecompressInit failed: " + std::to_string(ret);
        }
        return false;
    }

    strm.next_in = reinterpret_cast<char*>(const_cast<uint8_t*>(src));
    size_t in_consumed = std::min<size_t>(src_len, std::numeric_limits<unsigned int>::max());
    strm.avail_in = static_cast<unsigned int>(in_consumed);

    size_t chunk = expected_size > 0 ? std::min<size_t>(expected_size, 4u * 1024u * 1024u) : 65536u;
    std::vector<uint8_t> buf(chunk);

    do {
        if (strm.avail_in == 0 && in_consumed < src_len) {
            size_t rem = src_len - in_consumed;
            unsigned int take = static_cast<unsigned int>(std::min<size_t>(rem, std::numeric_limits<unsigned int>::max()));
            strm.next_in = reinterpret_cast<char*>(const_cast<uint8_t*>(src + in_consumed));
            strm.avail_in = take;
            in_consumed += take;
        }

        strm.next_out = reinterpret_cast<char*>(buf.data());
        strm.avail_out = static_cast<unsigned int>(buf.size());
        ret = BZ2_bzDecompress(&strm);

        if (ret != BZ_OK && ret != BZ_STREAM_END) {
            BZ2_bzDecompressEnd(&strm);
            if (out_err) {
                *out_err = "BZ2_bzDecompress failed: " + std::to_string(ret);
            }
            return false;
        }

        size_t produced = buf.size() - strm.avail_out;
        if (produced > 0) {
            out.insert(out.end(), buf.data(), buf.data() + produced);
        }
    } while (ret != BZ_STREAM_END);

    BZ2_bzDecompressEnd(&strm);
    return true;
}

bool decompress_xz_or_lzma(const uint8_t* src,
                           size_t src_len,
                           std::vector<uint8_t>& out,
                           size_t expected_size,
                           std::string* out_err) {
    out.clear();
    if (src_len == 0) {
        return true;
    }

    lzma_stream strm = LZMA_STREAM_INIT;
    lzma_ret ret = lzma_auto_decoder(&strm, UINT64_MAX, 0);
    if (ret != LZMA_OK) {
        if (out_err) {
            *out_err = "lzma_auto_decoder failed: " + std::to_string(static_cast<int>(ret));
        }
        return false;
    }

    strm.next_in = src;
    strm.avail_in = src_len;

    size_t chunk = expected_size > 0 ? std::min<size_t>(expected_size, 4u * 1024u * 1024u) : 65536u;
    std::vector<uint8_t> buf(chunk);

    do {
        strm.next_out = buf.data();
        strm.avail_out = buf.size();
        ret = lzma_code(&strm, LZMA_FINISH);
        size_t produced = buf.size() - strm.avail_out;
        if (produced > 0) {
            out.insert(out.end(), buf.data(), buf.data() + produced);
        }
        if (ret != LZMA_OK && ret != LZMA_STREAM_END) {
            lzma_end(&strm);
            if (out_err) {
                *out_err = "lzma_code failed: " + std::to_string(static_cast<int>(ret));
            }
            return false;
        }
    } while (ret != LZMA_STREAM_END);

    lzma_end(&strm);
    return true;
}

bool decompress_lzfse(const uint8_t* src,
                      size_t src_len,
                      std::vector<uint8_t>& out,
                      size_t expected_size,
                      std::string* out_err) {
    out.clear();
    if (src_len == 0) {
        return true;
    }

    size_t cap = expected_size > 0 ? expected_size : std::max<size_t>(src_len * 4, 4096u);
    constexpr size_t kMaxCap = 256u * 1024u * 1024u;
    std::vector<uint8_t> scratch(lzfse_decode_scratch_size());

    for (;;) {
        out.resize(cap);
        size_t written = lzfse_decode_buffer(out.data(), out.size(), src, src_len, scratch.data());
        if (written == 0) {
            if (out_err) {
                *out_err = "lzfse_decode_buffer failed";
            }
            return false;
        }
        if (written < out.size()) {
            out.resize(written);
            return true;
        }
        if (expected_size > 0 && cap == expected_size) {
            return true;
        }
        if (cap >= kMaxCap) {
            if (out_err) {
                *out_err = "lzfse output exceeded cap";
            }
            return false;
        }
        cap = std::min(cap * 2, kMaxCap);
    }
}

bool decompress_lzvn(const uint8_t* src,
                     size_t src_len,
                     std::vector<uint8_t>& out,
                     size_t expected_size,
                     std::string* out_err) {
    out.clear();
    if (src_len == 0) {
        return true;
    }

    size_t cap = expected_size > 0 ? expected_size : std::max<size_t>(src_len * 4, 4096u);
    constexpr size_t kMaxCap = 256u * 1024u * 1024u;

    for (;;) {
        out.resize(cap);
        lzvn_decoder_state state{};
        state.src = src;
        state.src_end = src + src_len;
        state.dst = out.data();
        state.dst_begin = out.data();
        state.dst_end = out.data() + out.size();
        state.dst_current = out.data();
        lzvn_decode(&state);
        size_t written = static_cast<size_t>(state.dst - out.data());
        if (written == 0) {
            if (out_err) {
                *out_err = "lzvn_decode failed";
            }
            return false;
        }
        if (state.end_of_stream || written < out.size() || (expected_size > 0 && cap == expected_size)) {
            out.resize(written);
            return true;
        }
        if (cap >= kMaxCap) {
            if (out_err) {
                *out_err = "lzvn output exceeded cap";
            }
            return false;
        }
        cap = std::min(cap * 2, kMaxCap);
    }
}

bool decompress_adc(const uint8_t* src,
                    size_t src_len,
                    std::vector<uint8_t>& out,
                    size_t expected_size,
                    std::string* out_err) {
    out.clear();
    if (expected_size > 0) {
        out.reserve(expected_size);
    }

    size_t pos = 0;
    while (pos < src_len) {
        const uint8_t b = src[pos++];
        if (b & 0x80u) {
            // Literal run: length = (b & 0x7F) + 1
            const size_t len = static_cast<size_t>(b & 0x7Fu) + 1u;
            if (pos + len > src_len) {
                if (out_err) {
                    *out_err = "ADC literal run truncated";
                }
                return false;
            }
            out.insert(out.end(), src + pos, src + pos + len);
            pos += len;
        } else if (b & 0x40u) {
            // 3-byte match: length = (b & 0x3F) + 4, 16-bit big-endian offset
            if (pos + 2 > src_len) {
                if (out_err) {
                    *out_err = "ADC 3-byte match truncated";
                }
                return false;
            }
            const size_t len = static_cast<size_t>(b & 0x3Fu) + 4u;
            const size_t offset = (static_cast<size_t>(src[pos]) << 8) | static_cast<size_t>(src[pos + 1]);
            pos += 2;
            const size_t dist = offset + 1u;
            if (dist > out.size()) {
                if (out_err) {
                    *out_err = "ADC 3-byte match offset out of range";
                }
                return false;
            }
            for (size_t i = 0; i < len; ++i) {
                out.push_back(out[out.size() - dist]);
            }
        } else {
            // 2-byte match: length = ((b & 0x3C) >> 2) + 3, 10-bit offset
            if (pos + 1 > src_len) {
                if (out_err) {
                    *out_err = "ADC 2-byte match truncated";
                }
                return false;
            }
            const size_t len = static_cast<size_t>((b & 0x3Cu) >> 2) + 3u;
            const size_t offset = (static_cast<size_t>(b & 0x03u) << 8) | static_cast<size_t>(src[pos]);
            pos += 1;
            const size_t dist = offset + 1u;
            if (dist > out.size()) {
                if (out_err) {
                    *out_err = "ADC 2-byte match offset out of range";
                }
                return false;
            }
            for (size_t i = 0; i < len; ++i) {
                out.push_back(out[out.size() - dist]);
            }
        }
    }

    return true;
}

bool compress_zlib(const uint8_t* src,
                   size_t src_len,
                   std::vector<uint8_t>& out,
                   int level,
                   std::string* out_err) {
    uLongf bound = compressBound(static_cast<uLong>(src_len));
    out.resize(bound);
    int ret = compress2(out.data(), &bound, src, static_cast<uLong>(src_len), level);
    if (ret != Z_OK) {
        out.clear();
        if (out_err) {
            *out_err = "compress2 failed: " + std::to_string(ret);
        }
        return false;
    }
    out.resize(bound);
    return true;
}

bool compress_bzip2(const uint8_t* src,
                    size_t src_len,
                    std::vector<uint8_t>& out,
                    int block_size_100k,
                    std::string* out_err) {
    unsigned int dst_len = static_cast<unsigned int>(src_len + src_len / 100 + 600);
    out.resize(dst_len);
    int ret = BZ2_bzBuffToBuffCompress(
        reinterpret_cast<char*>(out.data()),
        &dst_len,
        reinterpret_cast<char*>(const_cast<uint8_t*>(src)),
        static_cast<unsigned int>(src_len),
        block_size_100k,
        0,
        30);
    if (ret != BZ_OK) {
        out.clear();
        if (out_err) {
            *out_err = "BZ2_bzBuffToBuffCompress failed: " + std::to_string(ret);
        }
        return false;
    }
    out.resize(dst_len);
    return true;
}

bool compress_xz(const uint8_t* src,
                 size_t src_len,
                 std::vector<uint8_t>& out,
                 uint32_t preset,
                 std::string* out_err) {
    size_t bound = lzma_stream_buffer_bound(src_len);
    out.resize(bound);
    size_t out_pos = 0;
    lzma_ret ret = lzma_easy_buffer_encode(
        preset,
        LZMA_CHECK_CRC64,
        nullptr,
        src,
        src_len,
        out.data(),
        &out_pos,
        out.size());
    if (ret != LZMA_OK) {
        out.clear();
        if (out_err) {
            *out_err = "lzma_easy_buffer_encode failed: " + std::to_string(static_cast<int>(ret));
        }
        return false;
    }
    out.resize(out_pos);
    return true;
}

bool compress_lzfse(const uint8_t* src,
                    size_t src_len,
                    std::vector<uint8_t>& out,
                    std::string* out_err) {
    out.resize(src_len + 4096u);
    std::vector<uint8_t> scratch(lzfse_encode_scratch_size());
    size_t written = lzfse_encode_buffer(out.data(), out.size(), src, src_len, scratch.data());
    if (written == 0) {
        out.clear();
        if (out_err) {
            *out_err = "lzfse_encode_buffer failed";
        }
        return false;
    }
    out.resize(written);
    return true;
}

} // namespace winxnu::fs

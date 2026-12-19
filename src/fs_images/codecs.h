#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace winxnu::fs {

// Decompression functions. Return true on success and populate `out`.
// If `expected_size > 0`, it is used as a sizing hint / upper bound check where applicable.

bool decompress_zlib(const uint8_t* src,
                     size_t src_len,
                     std::vector<uint8_t>& out,
                     size_t expected_size = 0,
                     std::string* out_err = nullptr);

bool decompress_raw_deflate(const uint8_t* src,
                            size_t src_len,
                            std::vector<uint8_t>& out,
                            size_t expected_size = 0,
                            std::string* out_err = nullptr);

bool decompress_bzip2(const uint8_t* src,
                      size_t src_len,
                      std::vector<uint8_t>& out,
                      size_t expected_size = 0,
                      std::string* out_err = nullptr);

bool decompress_xz_or_lzma(const uint8_t* src,
                           size_t src_len,
                           std::vector<uint8_t>& out,
                           size_t expected_size = 0,
                           std::string* out_err = nullptr);

bool decompress_lzfse(const uint8_t* src,
                      size_t src_len,
                      std::vector<uint8_t>& out,
                      size_t expected_size = 0,
                      std::string* out_err = nullptr);

bool decompress_lzvn(const uint8_t* src,
                     size_t src_len,
                     std::vector<uint8_t>& out,
                     size_t expected_size = 0,
                     std::string* out_err = nullptr);

// Apple Data Compression (ADC) native C++20 decoder (used in UDIF DMG chunk type 0x80000004).
bool decompress_adc(const uint8_t* src,
                    size_t src_len,
                    std::vector<uint8_t>& out,
                    size_t expected_size = 0,
                    std::string* out_err = nullptr);

// Compression helpers (primarily for tests and round-trip verification).
bool compress_zlib(const uint8_t* src,
                   size_t src_len,
                   std::vector<uint8_t>& out,
                   int level = 6,
                   std::string* out_err = nullptr);

bool compress_bzip2(const uint8_t* src,
                    size_t src_len,
                    std::vector<uint8_t>& out,
                    int block_size_100k = 1,
                    std::string* out_err = nullptr);

bool compress_xz(const uint8_t* src,
                 size_t src_len,
                 std::vector<uint8_t>& out,
                 uint32_t preset = 1,
                 std::string* out_err = nullptr);

bool compress_lzfse(const uint8_t* src,
                    size_t src_len,
                    std::vector<uint8_t>& out,
                    std::string* out_err = nullptr);

} // namespace winxnu::fs

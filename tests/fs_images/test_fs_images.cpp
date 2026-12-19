#include "test_harness.h"

#include "fs_images/aea_decrypt.h"
#include "fs_images/apfs_reader.h"
#include "fs_images/block_device.h"
#include "fs_images/codecs.h"
#include "fs_images/hfsplus_reader.h"
#include "fs_images/iso9660_reader.h"
#include "fs_images/partition_map.h"
#include "fs_images/pbzx_cpio.h"
#include "fs_images/udif_dmg.h"
#include "fs_images/xar_pkg.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace winxnu::fs;

void put_be16(std::vector<uint8_t>& b, size_t off, uint16_t v) {
    b[off + 0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    b[off + 1] = static_cast<uint8_t>(v & 0xFFu);
}

void put_be32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    b[off + 0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    b[off + 1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    b[off + 2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    b[off + 3] = static_cast<uint8_t>(v & 0xFFu);
}

void put_be64(std::vector<uint8_t>& b, size_t off, uint64_t v) {
    put_be32(b, off, static_cast<uint32_t>(v >> 32));
    put_be32(b, off + 4, static_cast<uint32_t>(v & 0xFFFFFFFFu));
}

void put_le16(std::vector<uint8_t>& b, size_t off, uint16_t v) {
    b[off + 0] = static_cast<uint8_t>(v & 0xFFu);
    b[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void put_le32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    b[off + 0] = static_cast<uint8_t>(v & 0xFFu);
    b[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    b[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    b[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void put_le64(std::vector<uint8_t>& b, size_t off, uint64_t v) {
    put_le32(b, off, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    put_le32(b, off + 4, static_cast<uint32_t>(v >> 32));
}

std::string base64_encode(const std::vector<uint8_t>& in) {
    static const char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    int val = 0;
    int bits = -6;
    for (uint8_t c : in) {
        val = (val << 8) + c;
        bits += 8;
        while (bits >= 0) {
            out.push_back(kTbl[(val >> bits) & 0x3F]);
            bits -= 6;
        }
    }
    if (bits > -6) {
        out.push_back(kTbl[((val << 8) >> (bits + 8)) & 0x3F]);
    }
    while (out.size() % 4 != 0) {
        out.push_back('=');
    }
    return out;
}

std::vector<uint8_t> make_sample_data() {
    std::vector<uint8_t> d;
    const std::string line = "WinXNU disk-image and codec verification payload line.\n";
    for (int i = 0; i < 64; ++i) {
        d.insert(d.end(), line.begin(), line.end());
    }
    return d;
}

std::vector<uint8_t> build_odc_cpio_entry(const std::string& name, const std::vector<uint8_t>& data, uint32_t mode) {
    std::vector<uint8_t> out;
    char hdr[80] = {};
    const size_t name_sz = name.size() + 1;
    std::snprintf(hdr, sizeof(hdr),
                  "070707"       // magic (6)
                  "000000"       // dev (6)
                  "000001"       // ino (6)
                  "%06o"         // mode (6)
                  "000000"       // uid (6)
                  "000000"       // gid (6)
                  "000001"       // nlink (6)
                  "000000"       // rdev (6)
                  "00000000000"  // mtime (11)
                  "%06o"         // namesize (6)
                  "%011llo",     // filesize (11)
                  static_cast<unsigned>(mode & 0xFFFFu),
                  static_cast<unsigned>(name_sz),
                  static_cast<unsigned long long>(data.size()));
    out.insert(out.end(), hdr, hdr + 76);
    out.insert(out.end(), name.begin(), name.end());
    out.push_back(0);
    out.insert(out.end(), data.begin(), data.end());
    return out;
}

} // namespace

WINXNU_TEST(codecs_roundtrip_all) {
    const auto sample = make_sample_data();
    std::vector<uint8_t> comp, dec;
    std::string err;

    REQUIRE(compress_zlib(sample.data(), sample.size(), comp, 6, &err));
    REQUIRE(decompress_zlib(comp.data(), comp.size(), dec, sample.size(), &err));
    REQUIRE_EQ(dec.size(), sample.size());
    CHECK(dec == sample);

    REQUIRE(compress_bzip2(sample.data(), sample.size(), comp, 1, &err));
    REQUIRE(decompress_bzip2(comp.data(), comp.size(), dec, sample.size(), &err));
    REQUIRE_EQ(dec.size(), sample.size());
    CHECK(dec == sample);

    REQUIRE(compress_xz(sample.data(), sample.size(), comp, 1, &err));
    REQUIRE(decompress_xz_or_lzma(comp.data(), comp.size(), dec, sample.size(), &err));
    REQUIRE_EQ(dec.size(), sample.size());
    CHECK(dec == sample);

    REQUIRE(compress_lzfse(sample.data(), sample.size(), comp, &err));
    REQUIRE(decompress_lzfse(comp.data(), comp.size(), dec, sample.size(), &err));
    REQUIRE_EQ(dec.size(), sample.size());
    CHECK(dec == sample);
}

WINXNU_TEST(codec_adc_native) {
    // Literal "ABAB" (0x83 'A' 'B' 'A' 'B') + 2-byte match len=6 dist=2 (0x0C|0x00, 0x01)
    const uint8_t adc[] = {0x83, 'A', 'B', 'A', 'B', 0x0C, 0x01};
    std::vector<uint8_t> out;
    std::string err;
    REQUIRE(decompress_adc(adc, sizeof(adc), out, 10, &err));
    const std::string got(reinterpret_cast<const char*>(out.data()), out.size());
    CHECK_EQ(got, std::string("ABABABABAB"));
}

WINXNU_TEST(lru_block_cache_eviction) {
    LruBlockCache cache(2, 4);
    cache.put(1, std::vector<uint8_t>{1, 1, 1, 1});
    cache.put(2, std::vector<uint8_t>{2, 2, 2, 2});

    std::vector<uint8_t> out;
    CHECK(cache.get(1, out)); // 1 is now MRU, 2 is LRU
    cache.put(3, std::vector<uint8_t>{3, 3, 3, 3}); // evicts 2

    CHECK(!cache.get(2, out));
    CHECK(cache.get(1, out));
    CHECK(cache.get(3, out));
    CHECK_EQ(cache.hits(), 3u);
    CHECK_EQ(cache.misses(), 1u);
}

WINXNU_TEST(aea_cng_crypto_helpers) {
    std::array<uint8_t, 32> digest{};
    const uint8_t msg[] = "winxnu-aea-test";
    std::string err;
    REQUIRE(AeaArchive::sha256(msg, sizeof(msg) - 1, digest, &err));

    std::array<uint8_t, 32> mac{};
    const uint8_t key[] = "secret-key";
    REQUIRE(AeaArchive::hmac_sha256(key, sizeof(key) - 1, msg, sizeof(msg) - 1, mac, &err));

    std::array<uint8_t, 32> okm{};
    REQUIRE(AeaArchive::hkdf_sha256(key, sizeof(key) - 1, nullptr, 0, msg, sizeof(msg) - 1,
                                    okm.data(), okm.size(), &err));

    std::array<uint8_t, 32> aes_key{};
    std::array<uint8_t, 16> iv{};
    aes_key[0] = 0x42;
    iv[15] = 0x01;
    std::vector<uint8_t> pt = make_sample_data();
    std::vector<uint8_t> ct(pt.size());
    std::vector<uint8_t> rt(pt.size());
    REQUIRE(AeaArchive::aes256_ctr(aes_key, iv, pt.data(), ct.data(), pt.size(), &err));
    REQUIRE(AeaArchive::aes256_ctr(aes_key, iv, ct.data(), rt.data(), ct.size(), &err));
    CHECK(rt == pt);
}

WINXNU_TEST(xar_pbzx_cpio_streaming) {
    // 1. Build a cpio (odc) payload containing "SharedSupport.dmg".
    const std::vector<uint8_t> payload_file = {'H', 'e', 'l', 'l', 'o', 'P', 'K', 'G'};
    auto cpio = build_odc_cpio_entry("SharedSupport.dmg", payload_file, 0100644);
    auto trailer = build_odc_cpio_entry("TRAILER!!!", {}, 0);
    cpio.insert(cpio.end(), trailer.begin(), trailer.end());

    // 2. Wrap cpio in a pbzx stream (1 XZ-compressed chunk).
    std::vector<uint8_t> xz_chunk;
    std::string err;
    REQUIRE(compress_xz(cpio.data(), cpio.size(), xz_chunk, 1, &err));

    std::vector<uint8_t> pbzx(12 + 16 + xz_chunk.size(), 0);
    std::memcpy(pbzx.data(), "pbzx", 4);
    put_be64(pbzx, 4, 0x01000000ull);
    put_be64(pbzx, 12, 0x00000000ull); // last chunk
    put_be64(pbzx, 20, xz_chunk.size());
    std::memcpy(pbzx.data() + 28, xz_chunk.data(), xz_chunk.size());

    // 3. Wrap pbzx in a XAR archive.
    std::string xml =
        "<xar><toc><file id=\"1\"><name>Payload</name><type>file</type>"
        "<data><offset>0</offset><length>" + std::to_string(pbzx.size()) +
        "</length><size>" + std::to_string(pbzx.size()) +
        "</size><encoding style=\"application/octet-stream\"/></data>"
        "</file></toc></xar>";
    std::vector<uint8_t> toc_zlib;
    REQUIRE(compress_zlib(reinterpret_cast<const uint8_t*>(xml.data()), xml.size(), toc_zlib, 6, &err));

    std::vector<uint8_t> xar(28 + toc_zlib.size() + pbzx.size(), 0);
    put_be32(xar, 0, XarArchive::kMagic);
    put_be16(xar, 4, 28);
    put_be16(xar, 6, 1);
    put_be64(xar, 8, toc_zlib.size());
    put_be64(xar, 16, xml.size());
    put_be32(xar, 24, 1);
    std::memcpy(xar.data() + 28, toc_zlib.data(), toc_zlib.size());
    std::memcpy(xar.data() + 28 + toc_zlib.size(), pbzx.data(), pbzx.size());

    auto xar_dev = std::make_shared<MemoryBlockDevice>(std::move(xar));
    auto archive = XarArchive::open(xar_dev, &err);
    REQUIRE(archive != nullptr);

    const XarEntry* entry = archive->find_entry("Payload");
    REQUIRE(entry != nullptr);

    auto raw_pbzx = archive->entry_raw_device(*entry);
    std::vector<uint8_t> decoded_cpio;
    REQUIRE(decompress_pbzx(raw_pbzx, decoded_cpio, &err));

    bool found = false;
    REQUIRE(parse_cpio_stream(decoded_cpio, [&](const CpioEntry& ce) {
        if (ce.path == "SharedSupport.dmg") {
            found = true;
            CHECK(ce.data == payload_file);
        }
        return true;
    }, &err));
    CHECK(found);
}

WINXNU_TEST(udif_dmg_mixed_chunks) {
    // Sector 0: ZeroFill
    // Sector 1: Raw ('R' pattern)
    // Sector 2: Zlib ('Z' pattern)
    // Sector 3: Bzip2 ('B' pattern)
    std::vector<uint8_t> sec_raw(512, 'R');
    std::vector<uint8_t> sec_zlib(512, 'Z');
    std::vector<uint8_t> sec_bz2(512, 'B');

    std::vector<uint8_t> c_zlib, c_bz2;
    std::string err;
    REQUIRE(compress_zlib(sec_zlib.data(), sec_zlib.size(), c_zlib, 6, &err));
    REQUIRE(compress_bzip2(sec_bz2.data(), sec_bz2.size(), c_bz2, 1, &err));

    std::vector<uint8_t> data_fork;
    const uint64_t off_raw = 0;
    data_fork.insert(data_fork.end(), sec_raw.begin(), sec_raw.end());
    const uint64_t off_zlib = data_fork.size();
    data_fork.insert(data_fork.end(), c_zlib.begin(), c_zlib.end());
    const uint64_t off_bz2 = data_fork.size();
    data_fork.insert(data_fork.end(), c_bz2.begin(), c_bz2.end());

    // Build mish block (204-byte header + 5 * 40-byte runs)
    std::vector<uint8_t> mish(204 + 5 * 40, 0);
    put_be32(mish, 0, UdifDmgDevice::kMishSignature);
    put_be32(mish, 200, 5);

    auto write_run = [&](size_t idx, uint32_t type, uint64_t sec, uint64_t cnt, uint64_t coff, uint64_t clen) {
        size_t o = 204 + idx * 40;
        put_be32(mish, o + 0, type);
        put_be64(mish, o + 8, sec);
        put_be64(mish, o + 16, cnt);
        put_be64(mish, o + 24, coff);
        put_be64(mish, o + 32, clen);
    };
    write_run(0, static_cast<uint32_t>(UdifChunkType::ZeroFill), 0, 1, 0, 0);
    write_run(1, static_cast<uint32_t>(UdifChunkType::Raw), 1, 1, off_raw, sec_raw.size());
    write_run(2, static_cast<uint32_t>(UdifChunkType::Zlib), 2, 1, off_zlib, c_zlib.size());
    write_run(3, static_cast<uint32_t>(UdifChunkType::Bzip2), 3, 1, off_bz2, c_bz2.size());
    write_run(4, static_cast<uint32_t>(UdifChunkType::Terminator), 0, 0, 0, 0);

    std::string xml = "<plist><dict><key>resource-fork</key><dict><key>blkx</key><array><dict><key>Data</key><data>" +
                      base64_encode(mish) + "</data></dict></array></dict></dict></plist>";

    std::vector<uint8_t> dmg = data_fork;
    const uint64_t xml_off = dmg.size();
    dmg.insert(dmg.end(), xml.begin(), xml.end());

    std::vector<uint8_t> koly(512, 0);
    put_be32(koly, 0, UdifDmgDevice::kKolySignature);
    put_be32(koly, 4, 4);
    put_be32(koly, 8, 512);
    put_be64(koly, 32, data_fork.size());
    put_be64(koly, 216, xml_off);
    put_be64(koly, 224, xml.size());
    put_be64(koly, 492, 4);
    dmg.insert(dmg.end(), koly.begin(), koly.end());

    auto dev = UdifDmgDevice::open(std::make_shared<MemoryBlockDevice>(std::move(dmg)), 16, &err);
    REQUIRE(dev != nullptr);
    CHECK_EQ(dev->size(), 2048u);

    std::vector<uint8_t> buf(2048);
    REQUIRE_EQ(dev->read(0, buf.data(), buf.size(), &err), 2048u);
    CHECK_EQ(buf[0], uint8_t{0});
    CHECK_EQ(buf[512], static_cast<uint8_t>('R'));
    CHECK_EQ(buf[1024], static_cast<uint8_t>('Z'));
    CHECK_EQ(buf[1536], static_cast<uint8_t>('B'));
}

WINXNU_TEST(partition_map_gpt_and_apm) {
    // 1. GPT test
    std::vector<uint8_t> gpt_disk(512 * 4, 0);
    std::memcpy(gpt_disk.data() + 512, "EFI PART", 8);
    put_le64(gpt_disk, 512 + 72, 2); // entries at LBA 2
    put_le32(gpt_disk, 512 + 80, 1); // 1 entry
    put_le32(gpt_disk, 512 + 84, 128);
    // Entry 0 at LBA 2 (offset 1024)
    gpt_disk[1024] = 0xAA; // non-zero type GUID
    put_le64(gpt_disk, 1024 + 32, 3);
    put_le64(gpt_disk, 1024 + 40, 3);
    gpt_disk[1024 + 56] = 'O';
    gpt_disk[1024 + 58] = 'S';

    auto gpt_tbl = parse_partition_map(std::make_shared<MemoryBlockDevice>(gpt_disk));
    CHECK_EQ(static_cast<int>(gpt_tbl.scheme), static_cast<int>(PartitionScheme::Gpt));
    REQUIRE_EQ(gpt_tbl.partitions.size(), 1u);
    CHECK_EQ(gpt_tbl.partitions[0].name, std::string("OS"));
    CHECK_EQ(gpt_tbl.partitions[0].start_offset, 1536u);
    CHECK_EQ(gpt_tbl.partitions[0].length, 512u);

    // 2. APM test
    std::vector<uint8_t> apm_disk(512 * 4, 0);
    put_be16(apm_disk, 0, 0x4552u); // ER
    put_be16(apm_disk, 2, 512);
    put_be16(apm_disk, 512, 0x504Du); // PM
    put_be32(apm_disk, 512 + 4, 1);
    put_be32(apm_disk, 512 + 8, 2);
    put_be32(apm_disk, 512 + 12, 2);
    std::memcpy(apm_disk.data() + 512 + 16, "MacOS", 5);
    std::memcpy(apm_disk.data() + 512 + 48, "Apple_HFS", 9);

    auto apm_tbl = parse_partition_map(std::make_shared<MemoryBlockDevice>(apm_disk));
    CHECK_EQ(static_cast<int>(apm_tbl.scheme), static_cast<int>(PartitionScheme::Apm));
    REQUIRE_EQ(apm_tbl.partitions.size(), 1u);
    CHECK_EQ(apm_tbl.partitions[0].type_name, std::string("Apple_HFS"));

    // 3. Raw fallback
    std::vector<uint8_t> raw_disk(1024, 0);
    auto raw_tbl = parse_partition_map(std::make_shared<MemoryBlockDevice>(raw_disk));
    CHECK_EQ(static_cast<int>(raw_tbl.scheme), static_cast<int>(PartitionScheme::Raw));
    REQUIRE_EQ(raw_tbl.partitions.size(), 1u);
}

WINXNU_TEST(synthetic_apfs_reader) {
    // 4 blocks of 4096 bytes:
    // Block 0: NXSB container superblock
    // Block 1: APSB volume superblock
    // Block 2: FS root B-tree leaf node (dir_rec "/" -> "hello.txt", inode 16, extent -> block 3)
    // Block 3: file data "APFS!"
    constexpr uint32_t kBlk = 4096;
    std::vector<uint8_t> img(kBlk * 4, 0);

    // NXSB
    put_le32(img, 32, ApfsReader::kNxMagic);
    put_le32(img, 36, kBlk);
    put_le64(img, 160, 0); // no omap -> direct paddr
    put_le64(img, 184, 1); // volume 0 at block 1

    // APSB at block 1
    size_t apsb = kBlk * 1;
    put_le32(img, apsb + 32, ApfsReader::kApsbMagic);
    put_le64(img, apsb + 128, 0); // direct paddr
    put_le64(img, apsb + 136, 2); // fs root at block 2
    std::memcpy(img.data() + apsb + 704, "SyntheticAPFS", 13);

    // B-tree leaf node at block 2
    size_t bt = kBlk * 2;
    put_le16(img, bt + 32, 0x0003u); // BTNODE_ROOT | BTNODE_LEAF
    put_le32(img, bt + 36, 3);       // 3 keys
    put_le16(img, bt + 40, 0);       // toc_off
    put_le16(img, bt + 42, 24);      // toc_len (3 * 8 bytes)

    const size_t key_area = bt + 56 + 24;
    const size_t val_end = bt + kBlk - 40;
    size_t k_cur = 0;
    size_t v_cur = 0;

    auto add_kv = [&](size_t idx, const std::vector<uint8_t>& k, const std::vector<uint8_t>& v) {
        std::memcpy(img.data() + key_area + k_cur, k.data(), k.size());
        v_cur += v.size();
        std::memcpy(img.data() + val_end - v_cur, v.data(), v.size());
        size_t te = bt + 56 + idx * 8;
        put_le16(img, te + 0, static_cast<uint16_t>(k_cur));
        put_le16(img, te + 2, static_cast<uint16_t>(k.size()));
        put_le16(img, te + 4, static_cast<uint16_t>(v_cur));
        put_le16(img, te + 6, static_cast<uint16_t>(v.size()));
        k_cur += k.size();
    };

    // 1. Dir record: parent=2, name="hello.txt" -> inode 16
    std::string fname = "hello.txt";
    std::vector<uint8_t> k_dr(10 + fname.size() + 1, 0);
    put_le64(k_dr, 0, (9ull << 60) | ApfsReader::kRootDirInode);
    put_le16(k_dr, 8, static_cast<uint16_t>(fname.size() + 1));
    std::memcpy(k_dr.data() + 10, fname.data(), fname.size());
    std::vector<uint8_t> v_dr(18, 0);
    put_le64(v_dr, 0, 16);
    put_le16(v_dr, 16, 8); // DT_REG
    add_kv(0, k_dr, v_dr);

    // 2. Inode 16
    std::vector<uint8_t> k_ino(8, 0);
    put_le64(k_ino, 0, (3ull << 60) | 16ull);
    std::vector<uint8_t> v_ino(100, 0);
    put_le64(v_ino, 0, 2);
    put_le16(v_ino, 84, 0100644);
    put_le64(v_ino, 92, 5); // size
    add_kv(1, k_ino, v_ino);

    // 3. Extent for inode 16 -> phys block 3, len 5
    std::vector<uint8_t> k_ext(16, 0);
    put_le64(k_ext, 0, (8ull << 60) | 16ull);
    put_le64(k_ext, 8, 0);
    std::vector<uint8_t> v_ext(24, 0);
    put_le64(v_ext, 0, 5);
    put_le64(v_ext, 8, 3);
    add_kv(2, k_ext, v_ext);

    // File data at block 3
    std::memcpy(img.data() + kBlk * 3, "APFS!", 5);

    std::string err;
    auto reader = ApfsReader::open(std::make_shared<MemoryBlockDevice>(std::move(img)), 0, &err);
    REQUIRE(reader != nullptr);
    CHECK_EQ(reader->volume_name(), std::string("SyntheticAPFS"));

    std::vector<VfsDirEntry> entries;
    REQUIRE(reader->readdir("/", entries, &err));
    REQUIRE_EQ(entries.size(), 1u);
    CHECK_EQ(entries[0].name, std::string("hello.txt"));

    std::vector<uint8_t> data;
    REQUIRE(reader->open_read("/hello.txt", data, &err));
    CHECK_EQ(std::string(reinterpret_cast<const char*>(data.data()), data.size()), std::string("APFS!"));
}

WINXNU_TEST(synthetic_hfsplus_reader) {
    // 4 blocks of 4096 bytes:
    // Block 0: HFS+ volume header at offset 1024
    // Block 1-2: Catalog B-tree (node 0 = header node, node 1 = leaf node)
    // Block 3: File data "HFS+!"
    constexpr uint32_t kBlk = 4096;
    std::vector<uint8_t> img(kBlk * 4, 0);

    // Volume header at offset 1024
    put_be16(img, 1024 + 0, HfsPlusReader::kHfsPlusSignature);
    put_be32(img, 1024 + 40, kBlk);
    // Catalog fork at offset 1024 + 272
    put_be64(img, 1024 + 272 + 0, kBlk * 2); // logical size
    put_be32(img, 1024 + 272 + 16, 1);       // start_block = 1
    put_be32(img, 1024 + 272 + 20, 2);       // block_count = 2

    // B-tree header node (node 0 at block 1)
    size_t hdr_node = kBlk * 1;
    img[hdr_node + 8] = 1; // kBTHeaderNode
    put_be16(img, hdr_node + 14 + 18, kBlk); // node_size = 4096

    // B-tree leaf node (node 1 at block 2)
    size_t leaf = kBlk * 2;
    img[leaf + 8] = static_cast<uint8_t>(-1); // kBTLeafNode
    put_be16(img, leaf + 10, 2); // 2 records

    // Record 0: Root folder (CNID 2, name "TestHFS")
    size_t r0 = leaf + 14;
    put_be16(img, leaf + kBlk - 2, 14);
    const std::string vname = "TestHFS";
    put_be16(img, r0 + 0, static_cast<uint16_t>(6 + vname.size() * 2));
    put_be32(img, r0 + 2, 1); // parent = 1
    put_be16(img, r0 + 6, static_cast<uint16_t>(vname.size()));
    for (size_t i = 0; i < vname.size(); ++i) {
        put_be16(img, r0 + 8 + i * 2, static_cast<uint16_t>(vname[i]));
    }
    size_t d0 = r0 + 2 + 6 + vname.size() * 2;
    put_be16(img, d0 + 0, 1); // folder record
    put_be32(img, d0 + 8, 2); // CNID = 2

    // Record 1: File "hi.txt" (CNID 16, parent 2, block 3, len 5)
    size_t r1 = d0 + 88;
    put_be16(img, leaf + kBlk - 4, static_cast<uint16_t>(r1 - leaf));
    const std::string fname = "hi.txt";
    put_be16(img, r1 + 0, static_cast<uint16_t>(6 + fname.size() * 2));
    put_be32(img, r1 + 2, 2); // parent = 2
    put_be16(img, r1 + 6, static_cast<uint16_t>(fname.size()));
    for (size_t i = 0; i < fname.size(); ++i) {
        put_be16(img, r1 + 8 + i * 2, static_cast<uint16_t>(fname[i]));
    }
    size_t d1 = r1 + 2 + 6 + fname.size() * 2;
    put_be16(img, d1 + 0, 2); // file record
    put_be32(img, d1 + 8, 16); // CNID = 16
    put_be64(img, d1 + 88 + 0, 5); // data fork size = 5
    put_be32(img, d1 + 88 + 16, 3); // start_block = 3
    put_be32(img, d1 + 88 + 20, 1); // block_count = 1

    // File data at block 3
    std::memcpy(img.data() + kBlk * 3, "HFS+!", 5);

    std::string err;
    auto reader = HfsPlusReader::open(std::make_shared<MemoryBlockDevice>(std::move(img)), &err);
    REQUIRE(reader != nullptr);
    CHECK_EQ(reader->volume_name(), std::string("TestHFS"));

    std::vector<uint8_t> data;
    REQUIRE(reader->open_read("/hi.txt", data, &err));
    CHECK_EQ(std::string(reinterpret_cast<const char*>(data.data()), data.size()), std::string("HFS+!"));
}

WINXNU_TEST(synthetic_iso9660_reader) {
    // 20 sectors of 2048 bytes:
    // LBA 16: PVD
    // LBA 17: Terminator
    // LBA 18: Root directory
    // LBA 19: File "README.TXT" content "ISO9660!"
    constexpr uint32_t kSec = Iso9660Reader::kSectorSize;
    std::vector<uint8_t> img(kSec * 20, 0);

    // PVD at LBA 16
    size_t pvd = kSec * 16;
    img[pvd + 0] = 1;
    std::memcpy(img.data() + pvd + 1, "CD001", 5);
    std::memcpy(img.data() + pvd + 40, "WINXNU_ISO", 10);
    put_le16(img, pvd + 128, kSec);
    put_le32(img, pvd + 156 + 2, 18);    // root LBA
    put_le32(img, pvd + 156 + 10, kSec); // root len

    // Terminator at LBA 17
    size_t term = kSec * 17;
    img[term + 0] = 255;
    std::memcpy(img.data() + term + 1, "CD001", 5);

    // Root dir at LBA 18: entry for "README.TXT;1"
    size_t dir = kSec * 18;
    const std::string name = "README.TXT;1";
    uint8_t rec_len = static_cast<uint8_t>(33 + name.size() + ((33 + name.size()) % 2));
    img[dir + 0] = rec_len;
    put_le32(img, dir + 2, 19); // LBA 19
    put_le32(img, dir + 10, 8); // size 8
    img[dir + 25] = 0;          // regular file
    img[dir + 32] = static_cast<uint8_t>(name.size());
    std::memcpy(img.data() + dir + 33, name.data(), name.size());

    // File data at LBA 19
    std::memcpy(img.data() + kSec * 19, "ISO9660!", 8);

    std::string err;
    auto reader = Iso9660Reader::open(std::make_shared<MemoryBlockDevice>(std::move(img)), &err);
    REQUIRE(reader != nullptr);
    CHECK_EQ(reader->volume_name(), std::string("WINXNU_ISO"));

    std::vector<VfsDirEntry> entries;
    REQUIRE(reader->readdir("/", entries, &err));
    REQUIRE_EQ(entries.size(), 1u);
    CHECK_EQ(entries[0].name, std::string("README.TXT"));

    std::vector<uint8_t> data;
    REQUIRE(reader->open_read("/README.TXT", data, &err));
    CHECK_EQ(std::string(reinterpret_cast<const char*>(data.data()), data.size()), std::string("ISO9660!"));
}

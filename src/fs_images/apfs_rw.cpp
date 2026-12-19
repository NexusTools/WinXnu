#include "fs_images/apfs_rw.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <map>
#include <unordered_map>
#include <utility>

namespace winxnu::fs {
namespace {

constexpr std::uint64_t kSuperblockMagic = 0x0031534650415857ULL; // "WXAPFS1\0"
constexpr std::uint32_t kFormatVersion = 1;
constexpr std::uint64_t kBlockSize = ApfsRwContainer::kBlockSize;
constexpr std::uint64_t kFirstDataBlock = 2; // Blocks 0 and 1 are dual superblock slots.

struct Superblock {
    std::uint64_t magic = kSuperblockMagic;
    std::uint32_t version = kFormatVersion;
    std::uint32_t block_size = ApfsRwContainer::kBlockSize;
    std::uint64_t generation = 0;
    std::uint64_t metadata_block = 0;
    std::uint64_t metadata_size = 0;
    std::uint64_t metadata_checksum = 0;
    std::uint64_t next_free_block = kFirstDataBlock;
    std::uint64_t header_checksum = 0;
};

static_assert(sizeof(Superblock) <= ApfsRwContainer::kBlockSize, "Superblock must fit in one block");

std::uint64_t fnv1a_64(const void* data, std::size_t size, std::uint64_t seed = 14695981039346656037ULL) noexcept {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::uint64_t h = seed;
    for (std::size_t i = 0; i < size; ++i) {
        h ^= static_cast<std::uint64_t>(bytes[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

std::uint64_t compute_superblock_checksum(const Superblock& sb) noexcept {
    return fnv1a_64(&sb, offsetof(Superblock, header_checksum));
}

std::int64_t now_ns() noexcept {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
}

std::string fold_name(std::string_view name, bool case_sensitive) {
    std::string out(name);
    if (!case_sensitive) {
        for (char& ch : out) {
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<char>(ch - 'A' + 'a');
            }
        }
    }
    return out;
}

std::vector<std::string> split_path(std::string_view path) {
    std::vector<std::string> parts;
    std::size_t pos = 0;
    while (pos < path.size()) {
        while (pos < path.size() && path[pos] == '/') {
            ++pos;
        }
        if (pos >= path.size()) {
            break;
        }
        std::size_t end = path.find('/', pos);
        if (end == std::string_view::npos) {
            end = path.size();
        }
        std::string_view seg = path.substr(pos, end - pos);
        if (seg != "." && !seg.empty()) {
            parts.emplace_back(seg);
        }
        pos = end;
    }
    return parts;
}

std::wstring parent_directory_of(const std::wstring& path) {
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return L".";
    }
    if (slash == 0) {
        return path.substr(0, 1);
    }
    // Handle drive root like "C:\foo.apfs"
    if (slash == 2 && path[1] == L':') {
        return path.substr(0, 3);
    }
    return path.substr(0, slash);
}

// Binary writer/reader for metadata serialization.
class ByteWriter {
public:
    void write_bytes(const void* data, std::size_t size) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        buf_.insert(buf_.end(), p, p + size);
    }

    template <typename T>
    void write_pod(const T& v) {
        write_bytes(&v, sizeof(T));
    }

    void write_string(const std::string& s) {
        const std::uint64_t len = s.size();
        write_pod(len);
        if (len > 0) {
            write_bytes(s.data(), s.size());
        }
    }

    void write_blob(const std::vector<std::uint8_t>& b) {
        const std::uint64_t len = b.size();
        write_pod(len);
        if (len > 0) {
            write_bytes(b.data(), b.size());
        }
    }

    const std::vector<std::uint8_t>& data() const noexcept { return buf_; }

private:
    std::vector<std::uint8_t> buf_;
};

class ByteReader {
public:
    ByteReader(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    bool read_bytes(void* out, std::size_t n) {
        if (n > size_ - pos_) {
            return false;
        }
        if (n > 0) {
            std::memcpy(out, data_ + pos_, n);
            pos_ += n;
        }
        return true;
    }

    template <typename T>
    bool read_pod(T& out) {
        return read_bytes(&out, sizeof(T));
    }

    bool read_string(std::string& out) {
        std::uint64_t len = 0;
        if (!read_pod(len) || len > size_ - pos_) {
            return false;
        }
        out.resize(static_cast<std::size_t>(len));
        if (len > 0) {
            std::memcpy(out.data(), data_ + pos_, static_cast<std::size_t>(len));
            pos_ += static_cast<std::size_t>(len);
        }
        return true;
    }

    bool read_blob(std::vector<std::uint8_t>& out) {
        std::uint64_t len = 0;
        if (!read_pod(len) || len > size_ - pos_) {
            return false;
        }
        out.resize(static_cast<std::size_t>(len));
        if (len > 0) {
            std::memcpy(out.data(), data_ + pos_, static_cast<std::size_t>(len));
            pos_ += static_cast<std::size_t>(len);
        }
        return true;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
};

struct Inode {
    std::uint64_t id = 0;
    ApfsNodeType type = ApfsNodeType::File;
    std::uint32_t mode = 0644;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    std::uint32_t nlink = 1;
    std::uint64_t size = 0;
    std::int64_t atime_ns = 0;
    std::int64_t mtime_ns = 0;
    std::int64_t ctime_ns = 0;
    std::string symlink_target;
    // Keyed by logical block index (offset / kBlockSize) -> physical block number.
    std::map<std::uint64_t, std::uint64_t> block_map;
    // Keyed by folded name -> (original UTF-8 name, child inode id).
    std::map<std::string, std::pair<std::string, std::uint64_t>> children;
    // Extended attributes.
    std::map<std::string, std::vector<std::uint8_t>> xattrs;
};

struct Snapshot {
    std::string name;
    std::int64_t created_ns = 0;
    std::uint64_t root_inode_id = 1;
    std::uint64_t next_inode_id = 2;
    std::map<std::uint64_t, Inode> inodes;
};

struct Volume {
    std::string name;
    std::uint64_t volume_id = 0;
    ApfsVolumeRole role = ApfsVolumeRole::User;
    bool case_sensitive = false;
    std::uint64_t root_inode_id = 1;
    std::uint64_t next_inode_id = 2;
    std::map<std::uint64_t, Inode> inodes;
    std::map<std::string, Snapshot> snapshots;
};

void write_inode(ByteWriter& w, const Inode& ino) {
    w.write_pod(ino.id);
    const std::uint8_t type_u8 = static_cast<std::uint8_t>(ino.type);
    w.write_pod(type_u8);
    w.write_pod(ino.mode);
    w.write_pod(ino.uid);
    w.write_pod(ino.gid);
    w.write_pod(ino.nlink);
    w.write_pod(ino.size);
    w.write_pod(ino.atime_ns);
    w.write_pod(ino.mtime_ns);
    w.write_pod(ino.ctime_ns);
    w.write_string(ino.symlink_target);

    const std::uint64_t bm_count = ino.block_map.size();
    w.write_pod(bm_count);
    for (const auto& [lbn, pbn] : ino.block_map) {
        w.write_pod(lbn);
        w.write_pod(pbn);
    }

    const std::uint64_t ch_count = ino.children.size();
    w.write_pod(ch_count);
    for (const auto& [key, val] : ino.children) {
        w.write_string(key);
        w.write_string(val.first);
        w.write_pod(val.second);
    }

    const std::uint64_t xa_count = ino.xattrs.size();
    w.write_pod(xa_count);
    for (const auto& [k, v] : ino.xattrs) {
        w.write_string(k);
        w.write_blob(v);
    }
}

bool read_inode(ByteReader& r, Inode& ino) {
    std::uint8_t type_u8 = 0;
    if (!r.read_pod(ino.id) ||
        !r.read_pod(type_u8) ||
        !r.read_pod(ino.mode) ||
        !r.read_pod(ino.uid) ||
        !r.read_pod(ino.gid) ||
        !r.read_pod(ino.nlink) ||
        !r.read_pod(ino.size) ||
        !r.read_pod(ino.atime_ns) ||
        !r.read_pod(ino.mtime_ns) ||
        !r.read_pod(ino.ctime_ns) ||
        !r.read_string(ino.symlink_target)) {
        return false;
    }
    ino.type = static_cast<ApfsNodeType>(type_u8);

    std::uint64_t bm_count = 0;
    if (!r.read_pod(bm_count)) {
        return false;
    }
    ino.block_map.clear();
    for (std::uint64_t i = 0; i < bm_count; ++i) {
        std::uint64_t lbn = 0;
        std::uint64_t pbn = 0;
        if (!r.read_pod(lbn) || !r.read_pod(pbn)) {
            return false;
        }
        ino.block_map.emplace(lbn, pbn);
    }

    std::uint64_t ch_count = 0;
    if (!r.read_pod(ch_count)) {
        return false;
    }
    ino.children.clear();
    for (std::uint64_t i = 0; i < ch_count; ++i) {
        std::string key;
        std::string orig;
        std::uint64_t child_id = 0;
        if (!r.read_string(key) || !r.read_string(orig) || !r.read_pod(child_id)) {
            return false;
        }
        ino.children.emplace(std::move(key), std::make_pair(std::move(orig), child_id));
    }

    std::uint64_t xa_count = 0;
    if (!r.read_pod(xa_count)) {
        return false;
    }
    ino.xattrs.clear();
    for (std::uint64_t i = 0; i < xa_count; ++i) {
        std::string k;
        std::vector<std::uint8_t> v;
        if (!r.read_string(k) || !r.read_blob(v)) {
            return false;
        }
        ino.xattrs.emplace(std::move(k), std::move(v));
    }
    return true;
}

Status win32_error(const char* context, DWORD err = GetLastError()) {
    return Status::Error(ErrorCode::OsError, context, static_cast<std::uint32_t>(err));
}

bool read_exact_at(HANDLE h, std::uint64_t offset, void* buffer, std::size_t size) {
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
        return false;
    }
    auto* out = static_cast<std::uint8_t*>(buffer);
    std::size_t done = 0;
    while (done < size) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - done, 16u * 1024u * 1024u));
        DWORD read = 0;
        if (!ReadFile(h, out + done, chunk, &read, nullptr) || read == 0) {
            return false;
        }
        done += read;
    }
    return true;
}

bool write_exact_at(HANDLE h, std::uint64_t offset, const void* buffer, std::size_t size) {
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
        return false;
    }
    const auto* in = static_cast<const std::uint8_t*>(buffer);
    std::size_t done = 0;
    while (done < size) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - done, 16u * 1024u * 1024u));
        DWORD written = 0;
        if (!WriteFile(h, in + done, chunk, &written, nullptr) || written != chunk) {
            return false;
        }
        done += written;
    }
    return true;
}

} // namespace

struct ApfsRwContainer::Impl {
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::wstring path;
    bool sparse = false;
    std::uint64_t generation = 0;
    std::uint64_t next_free_block = kFirstDataBlock;
    std::uint64_t prev_meta_block = 0;
    std::uint64_t prev_meta_blocks = 0;
    std::uint64_t trimmed_blocks = 0;
    std::uint64_t next_volume_id = 1;

    std::vector<std::uint64_t> free_blocks;
    std::unordered_map<std::uint64_t, std::uint32_t> refcounts;
    std::map<std::string, Volume> volumes;
    std::vector<ApfsFirmlink> firmlinks;

    ~Impl() {
        close_handle();
    }

    void close_handle() noexcept {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    }

    bool enable_sparse() {
        DWORD bytes = 0;
        if (DeviceIoControl(handle, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &bytes, nullptr)) {
            sparse = true;
            return true;
        }
        BY_HANDLE_FILE_INFORMATION info{};
        if (GetFileInformationByHandle(handle, &info)) {
            sparse = (info.dwFileAttributes & FILE_ATTRIBUTE_SPARSE_FILE) != 0;
        }
        return sparse;
    }

    void trim_block_run(std::uint64_t start_block, std::uint64_t count) noexcept {
        if (handle == INVALID_HANDLE_VALUE || count == 0 || !sparse) {
            return;
        }
        FILE_ZERO_DATA_INFORMATION fzdi{};
        fzdi.FileOffset.QuadPart = static_cast<LONGLONG>(start_block * kBlockSize);
        fzdi.BeyondFinalZero.QuadPart = static_cast<LONGLONG>((start_block + count) * kBlockSize);
        DWORD bytes = 0;
        if (DeviceIoControl(handle, FSCTL_SET_ZERO_DATA, &fzdi, sizeof(fzdi), nullptr, 0, &bytes, nullptr)) {
            trimmed_blocks += count;
        }
    }

    std::uint64_t alloc_block() {
        std::uint64_t pbn = 0;
        if (!free_blocks.empty()) {
            pbn = free_blocks.back();
            free_blocks.pop_back();
        } else {
            pbn = next_free_block++;
        }
        refcounts[pbn] = 1;
        return pbn;
    }

    void inc_ref(std::uint64_t pbn) {
        ++refcounts[pbn];
    }

    void dec_ref(std::uint64_t pbn) {
        auto it = refcounts.find(pbn);
        if (it == refcounts.end()) {
            return;
        }
        if (it->second <= 1) {
            refcounts.erase(it);
            free_blocks.push_back(pbn);
            trim_block_run(pbn, 1);
        } else {
            --it->second;
        }
    }

    void release_inode_blocks(const Inode& ino) {
        for (const auto& [lbn, pbn] : ino.block_map) {
            (void)lbn;
            dec_ref(pbn);
        }
    }

    void inc_inode_blocks(const Inode& ino) {
        for (const auto& [lbn, pbn] : ino.block_map) {
            (void)lbn;
            inc_ref(pbn);
        }
    }

    bool read_block(std::uint64_t pbn, std::uint8_t* out) const {
        if (!read_exact_at(handle, pbn * kBlockSize, out, kBlockSize)) {
            std::memset(out, 0, kBlockSize);
            return false;
        }
        return true;
    }

    bool write_block(std::uint64_t pbn, const std::uint8_t* data) {
        return write_exact_at(handle, pbn * kBlockSize, data, kBlockSize);
    }

    Volume* find_volume(std::string_view name) {
        auto it = volumes.find(std::string(name));
        return it == volumes.end() ? nullptr : &it->second;
    }

    const Volume* find_volume(std::string_view name) const {
        auto it = volumes.find(std::string(name));
        return it == volumes.end() ? nullptr : &it->second;
    }

    Result<std::uint64_t> resolve_inode_id(const Volume& vol, std::string_view vpath) const {
        const auto parts = split_path(vpath);
        std::uint64_t cur = vol.root_inode_id;
        for (const auto& seg : parts) {
            auto it_ino = vol.inodes.find(cur);
            if (it_ino == vol.inodes.end()) {
                return Status::Error(ErrorCode::InternalError, "Broken inode chain");
            }
            if (it_ino->second.type != ApfsNodeType::Directory) {
                return Status::Error(ErrorCode::InvalidArgument, "Parent path component is not a directory");
            }
            const std::string key = fold_name(seg, vol.case_sensitive);
            auto it_ch = it_ino->second.children.find(key);
            if (it_ch == it_ino->second.children.end()) {
                return Status::Error(ErrorCode::NotFound, "Path not found");
            }
            cur = it_ch->second.second;
        }
        return cur;
    }

    struct ParentRef {
        std::uint64_t parent_id = 0;
        std::string orig_name;
        std::string folded_name;
    };

    Result<ParentRef> resolve_parent(const Volume& vol, std::string_view vpath) const {
        auto parts = split_path(vpath);
        if (parts.empty()) {
            return Status::Error(ErrorCode::InvalidArgument, "Root path has no parent");
        }
        const std::string leaf = parts.back();
        parts.pop_back();
        std::uint64_t cur = vol.root_inode_id;
        for (const auto& seg : parts) {
            auto it_ino = vol.inodes.find(cur);
            if (it_ino == vol.inodes.end() || it_ino->second.type != ApfsNodeType::Directory) {
                return Status::Error(ErrorCode::NotFound, "Parent directory not found");
            }
            const std::string key = fold_name(seg, vol.case_sensitive);
            auto it_ch = it_ino->second.children.find(key);
            if (it_ch == it_ino->second.children.end()) {
                return Status::Error(ErrorCode::NotFound, "Parent directory not found");
            }
            cur = it_ch->second.second;
        }
        auto it_parent = vol.inodes.find(cur);
        if (it_parent == vol.inodes.end() || it_parent->second.type != ApfsNodeType::Directory) {
            return Status::Error(ErrorCode::InvalidArgument, "Parent is not a directory");
        }
        return ParentRef{cur, leaf, fold_name(leaf, vol.case_sensitive)};
    }

    Status init_volume(std::string_view name, ApfsVolumeRole role, bool case_sensitive) {
        std::string key(name);
        if (volumes.contains(key)) {
            return Status::Error(ErrorCode::AlreadyExists, "Volume already exists");
        }
        Volume vol;
        vol.name = key;
        vol.volume_id = next_volume_id++;
        vol.role = role;
        vol.case_sensitive = case_sensitive;
        vol.root_inode_id = 1;
        vol.next_inode_id = 2;

        Inode root;
        root.id = 1;
        root.type = ApfsNodeType::Directory;
        root.mode = 0755;
        root.nlink = 2;
        const std::int64_t ts = now_ns();
        root.atime_ns = ts;
        root.mtime_ns = ts;
        root.ctime_ns = ts;
        vol.inodes.emplace(1, std::move(root));

        volumes.emplace(std::move(key), std::move(vol));
        return Status::Ok();
    }

    std::vector<std::uint8_t> serialize_metadata() const {
        ByteWriter w;
        w.write_pod(next_volume_id);
        w.write_pod(prev_meta_block);
        w.write_pod(prev_meta_blocks);

        const std::uint64_t free_count = free_blocks.size();
        w.write_pod(free_count);
        for (const std::uint64_t b : free_blocks) {
            w.write_pod(b);
        }

        const std::uint64_t ref_count = refcounts.size();
        w.write_pod(ref_count);
        for (const auto& [pbn, rc] : refcounts) {
            w.write_pod(pbn);
            w.write_pod(rc);
        }

        const std::uint64_t fl_count = firmlinks.size();
        w.write_pod(fl_count);
        for (const auto& fl : firmlinks) {
            w.write_string(fl.source_volume);
            w.write_string(fl.source_path);
            w.write_string(fl.target_volume);
            w.write_string(fl.target_path);
        }

        const std::uint64_t vol_count = volumes.size();
        w.write_pod(vol_count);
        for (const auto& [vname, vol] : volumes) {
            (void)vname;
            w.write_string(vol.name);
            w.write_pod(vol.volume_id);
            const std::uint8_t role_u8 = static_cast<std::uint8_t>(vol.role);
            w.write_pod(role_u8);
            const std::uint8_t cs_u8 = vol.case_sensitive ? 1 : 0;
            w.write_pod(cs_u8);
            w.write_pod(vol.root_inode_id);
            w.write_pod(vol.next_inode_id);

            const std::uint64_t ino_count = vol.inodes.size();
            w.write_pod(ino_count);
            for (const auto& [id, ino] : vol.inodes) {
                (void)id;
                write_inode(w, ino);
            }

            const std::uint64_t snap_count = vol.snapshots.size();
            w.write_pod(snap_count);
            for (const auto& [sname, snap] : vol.snapshots) {
                (void)sname;
                w.write_string(snap.name);
                w.write_pod(snap.created_ns);
                w.write_pod(snap.root_inode_id);
                w.write_pod(snap.next_inode_id);
                const std::uint64_t si_count = snap.inodes.size();
                w.write_pod(si_count);
                for (const auto& [id, ino] : snap.inodes) {
                    (void)id;
                    write_inode(w, ino);
                }
            }
        }
        return w.data();
    }

    bool deserialize_metadata(const std::vector<std::uint8_t>& blob) {
        ByteReader r(blob.data(), blob.size());
        if (!r.read_pod(next_volume_id) ||
            !r.read_pod(prev_meta_block) ||
            !r.read_pod(prev_meta_blocks)) {
            return false;
        }

        std::uint64_t free_count = 0;
        if (!r.read_pod(free_count)) {
            return false;
        }
        free_blocks.resize(static_cast<std::size_t>(free_count));
        for (std::uint64_t i = 0; i < free_count; ++i) {
            if (!r.read_pod(free_blocks[static_cast<std::size_t>(i)])) {
                return false;
            }
        }

        std::uint64_t ref_count = 0;
        if (!r.read_pod(ref_count)) {
            return false;
        }
        refcounts.clear();
        for (std::uint64_t i = 0; i < ref_count; ++i) {
            std::uint64_t pbn = 0;
            std::uint32_t rc = 0;
            if (!r.read_pod(pbn) || !r.read_pod(rc)) {
                return false;
            }
            refcounts.emplace(pbn, rc);
        }

        std::uint64_t fl_count = 0;
        if (!r.read_pod(fl_count)) {
            return false;
        }
        firmlinks.clear();
        firmlinks.reserve(static_cast<std::size_t>(fl_count));
        for (std::uint64_t i = 0; i < fl_count; ++i) {
            ApfsFirmlink fl;
            if (!r.read_string(fl.source_volume) ||
                !r.read_string(fl.source_path) ||
                !r.read_string(fl.target_volume) ||
                !r.read_string(fl.target_path)) {
                return false;
            }
            firmlinks.push_back(std::move(fl));
        }

        std::uint64_t vol_count = 0;
        if (!r.read_pod(vol_count)) {
            return false;
        }
        volumes.clear();
        for (std::uint64_t v = 0; v < vol_count; ++v) {
            Volume vol;
            std::uint8_t role_u8 = 0;
            std::uint8_t cs_u8 = 0;
            if (!r.read_string(vol.name) ||
                !r.read_pod(vol.volume_id) ||
                !r.read_pod(role_u8) ||
                !r.read_pod(cs_u8) ||
                !r.read_pod(vol.root_inode_id) ||
                !r.read_pod(vol.next_inode_id)) {
                return false;
            }
            vol.role = static_cast<ApfsVolumeRole>(role_u8);
            vol.case_sensitive = (cs_u8 != 0);

            std::uint64_t ino_count = 0;
            if (!r.read_pod(ino_count)) {
                return false;
            }
            for (std::uint64_t i = 0; i < ino_count; ++i) {
                Inode ino;
                if (!read_inode(r, ino)) {
                    return false;
                }
                const std::uint64_t id = ino.id;
                vol.inodes.emplace(id, std::move(ino));
            }

            std::uint64_t snap_count = 0;
            if (!r.read_pod(snap_count)) {
                return false;
            }
            for (std::uint64_t s = 0; s < snap_count; ++s) {
                Snapshot snap;
                std::uint64_t si_count = 0;
                if (!r.read_string(snap.name) ||
                    !r.read_pod(snap.created_ns) ||
                    !r.read_pod(snap.root_inode_id) ||
                    !r.read_pod(snap.next_inode_id) ||
                    !r.read_pod(si_count)) {
                    return false;
                }
                for (std::uint64_t i = 0; i < si_count; ++i) {
                    Inode ino;
                    if (!read_inode(r, ino)) {
                        return false;
                    }
                    const std::uint64_t id = ino.id;
                    snap.inodes.emplace(id, std::move(ino));
                }
                const std::string sname = snap.name;
                vol.snapshots.emplace(sname, std::move(snap));
            }

            const std::string vname = vol.name;
            volumes.emplace(vname, std::move(vol));
        }
        return true;
    }

    Status write_checkpoint() {
        const auto blob = serialize_metadata();
        const std::uint64_t meta_blocks = (blob.size() + kBlockSize - 1) / kBlockSize;
        const std::uint64_t meta_start = next_free_block;
        next_free_block += meta_blocks;

        // Write serialized metadata to a fresh contiguous region (CoW metadata).
        if (!write_exact_at(handle, meta_start * kBlockSize, blob.data(), blob.size())) {
            return win32_error("Failed to write APFS metadata blob");
        }
        const std::size_t pad = static_cast<std::size_t>(meta_blocks * kBlockSize - blob.size());
        if (pad > 0) {
            std::vector<std::uint8_t> zeros(pad, 0);
            if (!write_exact_at(handle, meta_start * kBlockSize + blob.size(), zeros.data(), zeros.size())) {
                return win32_error("Failed to pad APFS metadata blob");
            }
        }

        const std::uint64_t next_gen = generation + 1;
        Superblock sb;
        sb.generation = next_gen;
        sb.metadata_block = meta_start;
        sb.metadata_size = blob.size();
        sb.metadata_checksum = fnv1a_64(blob.data(), blob.size());
        sb.next_free_block = next_free_block;
        sb.header_checksum = compute_superblock_checksum(sb);

        std::array<std::uint8_t, kBlockSize> sb_page{};
        std::memcpy(sb_page.data(), &sb, sizeof(sb));

        const std::uint64_t slot_block = (next_gen % 2 == 0) ? 0 : 1;
        if (!write_block(slot_block, sb_page.data())) {
            return win32_error("Failed to write APFS superblock");
        }
        if (!FlushFileBuffers(handle)) {
            return win32_error("FlushFileBuffers failed during APFS commit");
        }

        // Previous metadata region is now superseded; reclaim its blocks via TRIM.
        if (prev_meta_blocks > 0) {
            trim_block_run(prev_meta_block, prev_meta_blocks);
        }
        prev_meta_block = meta_start;
        prev_meta_blocks = meta_blocks;
        generation = next_gen;
        return Status::Ok();
    }
};

ApfsRwContainer::ApfsRwContainer() : impl_(new Impl()) {}
ApfsRwContainer::~ApfsRwContainer() { delete impl_; }

ApfsRwContainer::ApfsRwContainer(ApfsRwContainer&& other) noexcept : impl_(other.impl_) {
    other.impl_ = nullptr;
}

ApfsRwContainer& ApfsRwContainer::operator=(ApfsRwContainer&& other) noexcept {
    if (this != &other) {
        delete impl_;
        impl_ = other.impl_;
        other.impl_ = nullptr;
    }
    return *this;
}

Result<ApfsRwContainer> ApfsRwContainer::create(const std::wstring& host_path) {
    if (host_path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "host_path must not be empty");
    }

    ApfsRwContainer c;
    c.impl_->path = host_path;
    c.impl_->handle = CreateFileW(
        host_path.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (c.impl_->handle == INVALID_HANDLE_VALUE) {
        return win32_error("CreateFileW failed for APFS container");
    }

    c.impl_->enable_sparse();

    // Create default APFS multi-volume layout matching macOS.
    (void)c.impl_->init_volume("System", ApfsVolumeRole::System, false);
    (void)c.impl_->init_volume("Data", ApfsVolumeRole::Data, false);
    (void)c.impl_->init_volume("Preboot", ApfsVolumeRole::Preboot, false);
    (void)c.impl_->init_volume("Update", ApfsVolumeRole::Update, false);
    (void)c.impl_->init_volume("Recovery", ApfsVolumeRole::Recovery, false);

    // Default firmlink: /System/Volumes/Data <-> /
    c.impl_->firmlinks.push_back(ApfsFirmlink{"System", "/System/Volumes/Data", "Data", "/"});

    Status st = c.impl_->write_checkpoint();
    if (!st.ok()) {
        return st;
    }
    return c;
}

Result<ApfsRwContainer> ApfsRwContainer::open(const std::wstring& host_path) {
    if (host_path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "host_path must not be empty");
    }

    ApfsRwContainer c;
    c.impl_->path = host_path;
    c.impl_->handle = CreateFileW(
        host_path.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (c.impl_->handle == INVALID_HANDLE_VALUE) {
        return win32_error("CreateFileW OPEN_EXISTING failed for APFS container");
    }

    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileInformationByHandle(c.impl_->handle, &info)) {
        c.impl_->sparse = (info.dwFileAttributes & FILE_ATTRIBUTE_SPARSE_FILE) != 0;
    }

    Superblock best{};
    bool found = false;
    std::array<std::uint8_t, kBlockSize> page{};
    for (std::uint64_t slot = 0; slot < 2; ++slot) {
        if (!c.impl_->read_block(slot, page.data())) {
            continue;
        }
        Superblock sb{};
        std::memcpy(&sb, page.data(), sizeof(sb));
        if (sb.magic != kSuperblockMagic ||
            sb.version != kFormatVersion ||
            sb.block_size != kBlockSize) {
            continue;
        }
        if (compute_superblock_checksum(sb) != sb.header_checksum) {
            continue;
        }
        if (!found || sb.generation > best.generation) {
            best = sb;
            found = true;
        }
    }

    if (!found) {
        return Status::Error(ErrorCode::IoError, "No valid APFS superblock found");
    }

    std::vector<std::uint8_t> blob(static_cast<std::size_t>(best.metadata_size));
    if (!read_exact_at(c.impl_->handle, best.metadata_block * kBlockSize, blob.data(), blob.size())) {
        return win32_error("Failed to read APFS metadata blob");
    }
    if (fnv1a_64(blob.data(), blob.size()) != best.metadata_checksum) {
        return Status::Error(ErrorCode::IoError, "APFS metadata checksum mismatch");
    }
    if (!c.impl_->deserialize_metadata(blob)) {
        return Status::Error(ErrorCode::IoError, "Failed to deserialize APFS metadata");
    }

    c.impl_->generation = best.generation;
    c.impl_->next_free_block = best.next_free_block;
    return c;
}

Status ApfsRwContainer::commit() {
    if (!is_open()) {
        return Status::Error(ErrorCode::InvalidArgument, "Container is not open");
    }
    return impl_->write_checkpoint();
}

void ApfsRwContainer::close() noexcept {
    if (impl_ != nullptr) {
        impl_->close_handle();
    }
}

bool ApfsRwContainer::is_open() const noexcept {
    return impl_ != nullptr && impl_->handle != INVALID_HANDLE_VALUE;
}

bool ApfsRwContainer::is_sparse() const noexcept {
    return impl_ != nullptr && impl_->sparse;
}

std::uint64_t ApfsRwContainer::generation() const noexcept {
    return impl_ != nullptr ? impl_->generation : 0;
}

std::uint64_t ApfsRwContainer::allocated_block_count() const noexcept {
    return impl_ != nullptr ? impl_->refcounts.size() : 0;
}

std::uint64_t ApfsRwContainer::trimmed_block_count() const noexcept {
    return impl_ != nullptr ? impl_->trimmed_blocks : 0;
}

std::wstring ApfsRwContainer::host_path() const {
    return impl_ != nullptr ? impl_->path : std::wstring{};
}

Result<HostDriveSpace> ApfsRwContainer::query_host_drive_space() const {
    if (impl_ == nullptr || impl_->path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "Container path is not set");
    }
    const std::wstring dir = parent_directory_of(impl_->path);
    ULARGE_INTEGER avail{};
    ULARGE_INTEGER total{};
    ULARGE_INTEGER free_bytes{};
    if (!GetDiskFreeSpaceExW(dir.c_str(), &avail, &total, &free_bytes)) {
        return win32_error("GetDiskFreeSpaceExW failed");
    }
    HostDriveSpace space;
    space.available_bytes = avail.QuadPart;
    space.total_bytes = total.QuadPart;
    space.free_bytes = free_bytes.QuadPart;
    return space;
}

Status ApfsRwContainer::create_volume(std::string_view name, ApfsVolumeRole role, bool case_sensitive) {
    if (!is_open()) {
        return Status::Error(ErrorCode::InvalidArgument, "Container is not open");
    }
    return impl_->init_volume(name, role, case_sensitive);
}

std::vector<ApfsVolumeInfo> ApfsRwContainer::list_volumes() const {
    std::vector<ApfsVolumeInfo> out;
    if (impl_ == nullptr) {
        return out;
    }
    out.reserve(impl_->volumes.size());
    for (const auto& [name, vol] : impl_->volumes) {
        (void)name;
        out.push_back(ApfsVolumeInfo{
            vol.name,
            vol.volume_id,
            vol.role,
            vol.case_sensitive,
            vol.snapshots.size(),
        });
    }
    return out;
}

Status ApfsRwContainer::add_firmlink(ApfsFirmlink firmlink) {
    if (!is_open()) {
        return Status::Error(ErrorCode::InvalidArgument, "Container is not open");
    }
    impl_->firmlinks.push_back(std::move(firmlink));
    return Status::Ok();
}

std::vector<ApfsFirmlink> ApfsRwContainer::list_firmlinks() const {
    return impl_ != nullptr ? impl_->firmlinks : std::vector<ApfsFirmlink>{};
}

Status ApfsRwContainer::mkdir(std::string_view volume, std::string_view path, std::uint32_t mode) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto pref = impl_->resolve_parent(*vol, path);
    if (!pref) {
        return pref.status();
    }
    auto& parent = vol->inodes.at(pref->parent_id);
    if (parent.children.contains(pref->folded_name)) {
        return Status::Error(ErrorCode::AlreadyExists, "Directory already exists");
    }
    Inode dir;
    dir.id = vol->next_inode_id++;
    dir.type = ApfsNodeType::Directory;
    dir.mode = mode;
    dir.nlink = 2;
    const std::int64_t ts = now_ns();
    dir.atime_ns = ts;
    dir.mtime_ns = ts;
    dir.ctime_ns = ts;
    const std::uint64_t id = dir.id;
    vol->inodes.emplace(id, std::move(dir));
    parent.children.emplace(pref->folded_name, std::make_pair(pref->orig_name, id));
    ++parent.nlink;
    parent.mtime_ns = ts;
    parent.ctime_ns = ts;
    return Status::Ok();
}

Status ApfsRwContainer::create_file(std::string_view volume, std::string_view path, std::uint32_t mode) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto pref = impl_->resolve_parent(*vol, path);
    if (!pref) {
        return pref.status();
    }
    auto& parent = vol->inodes.at(pref->parent_id);
    if (parent.children.contains(pref->folded_name)) {
        return Status::Error(ErrorCode::AlreadyExists, "File already exists");
    }
    Inode f;
    f.id = vol->next_inode_id++;
    f.type = ApfsNodeType::File;
    f.mode = mode;
    f.nlink = 1;
    const std::int64_t ts = now_ns();
    f.atime_ns = ts;
    f.mtime_ns = ts;
    f.ctime_ns = ts;
    const std::uint64_t id = f.id;
    vol->inodes.emplace(id, std::move(f));
    parent.children.emplace(pref->folded_name, std::make_pair(pref->orig_name, id));
    parent.mtime_ns = ts;
    parent.ctime_ns = ts;
    return Status::Ok();
}

Result<std::size_t> ApfsRwContainer::write_at(std::string_view volume,
                                              std::string_view path,
                                              std::uint64_t offset,
                                              std::span<const std::uint8_t> data) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto id_res = impl_->resolve_inode_id(*vol, path);
    if (!id_res) {
        return id_res.status();
    }
    auto& ino = vol->inodes.at(*id_res);
    if (ino.type != ApfsNodeType::File) {
        return Status::Error(ErrorCode::InvalidArgument, "Not a regular file");
    }

    std::size_t written = 0;
    std::array<std::uint8_t, kBlockSize> page{};
    while (written < data.size()) {
        const std::uint64_t cur_off = offset + written;
        const std::uint64_t lbn = cur_off / kBlockSize;
        const std::size_t in_block = static_cast<std::size_t>(cur_off % kBlockSize);
        const std::size_t chunk = std::min<std::size_t>(data.size() - written, kBlockSize - in_block);

        auto bm_it = ino.block_map.find(lbn);
        std::uint64_t pbn = 0;
        if (bm_it == ino.block_map.end()) {
            pbn = impl_->alloc_block();
            ino.block_map.emplace(lbn, pbn);
            page.fill(0);
        } else {
            pbn = bm_it->second;
            auto rc_it = impl_->refcounts.find(pbn);
            if (rc_it != impl_->refcounts.end() && rc_it->second > 1) {
                // Copy-on-Write split: allocate new block, copy existing contents if partial write.
                const std::uint64_t old_pbn = pbn;
                if (chunk < kBlockSize) {
                    (void)impl_->read_block(old_pbn, page.data());
                }
                const std::uint64_t new_pbn = impl_->alloc_block();
                bm_it->second = new_pbn;
                impl_->dec_ref(old_pbn);
                pbn = new_pbn;
            } else if (chunk < kBlockSize) {
                (void)impl_->read_block(pbn, page.data());
            }
        }

        std::memcpy(page.data() + in_block, data.data() + written, chunk);
        if (!impl_->write_block(pbn, page.data())) {
            return win32_error("Failed to write APFS data block");
        }
        written += chunk;
    }

    const std::uint64_t new_end = offset + data.size();
    if (new_end > ino.size) {
        ino.size = new_end;
    }
    const std::int64_t ts = now_ns();
    ino.mtime_ns = ts;
    ino.ctime_ns = ts;
    return written;
}

Result<std::vector<std::uint8_t>> ApfsRwContainer::read_at(std::string_view volume,
                                                           std::string_view path,
                                                           std::uint64_t offset,
                                                           std::size_t length) const {
    const Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto id_res = impl_->resolve_inode_id(*vol, path);
    if (!id_res) {
        return id_res.status();
    }
    const auto& ino = vol->inodes.at(*id_res);
    if (ino.type != ApfsNodeType::File) {
        return Status::Error(ErrorCode::InvalidArgument, "Not a regular file");
    }
    if (offset >= ino.size || length == 0) {
        return std::vector<std::uint8_t>{};
    }

    const std::size_t to_read = static_cast<std::size_t>(std::min<std::uint64_t>(length, ino.size - offset));
    std::vector<std::uint8_t> out(to_read, 0);
    std::array<std::uint8_t, kBlockSize> page{};

    std::size_t done = 0;
    while (done < to_read) {
        const std::uint64_t cur_off = offset + done;
        const std::uint64_t lbn = cur_off / kBlockSize;
        const std::size_t in_block = static_cast<std::size_t>(cur_off % kBlockSize);
        const std::size_t chunk = std::min<std::size_t>(to_read - done, kBlockSize - in_block);

        auto bm_it = ino.block_map.find(lbn);
        if (bm_it != ino.block_map.end()) {
            (void)impl_->read_block(bm_it->second, page.data());
            std::memcpy(out.data() + done, page.data() + in_block, chunk);
        }
        done += chunk;
    }
    return out;
}

Status ApfsRwContainer::truncate(std::string_view volume, std::string_view path, std::uint64_t new_size) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto id_res = impl_->resolve_inode_id(*vol, path);
    if (!id_res) {
        return id_res.status();
    }
    auto& ino = vol->inodes.at(*id_res);
    if (ino.type != ApfsNodeType::File) {
        return Status::Error(ErrorCode::InvalidArgument, "Not a regular file");
    }

    if (new_size < ino.size) {
        const std::uint64_t keep_blocks = (new_size + kBlockSize - 1) / kBlockSize;
        for (auto it = ino.block_map.lower_bound(keep_blocks); it != ino.block_map.end();) {
            impl_->dec_ref(it->second);
            it = ino.block_map.erase(it);
        }
    }
    ino.size = new_size;
    const std::int64_t ts = now_ns();
    ino.mtime_ns = ts;
    ino.ctime_ns = ts;
    return Status::Ok();
}

Status ApfsRwContainer::unlink(std::string_view volume, std::string_view path) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto pref = impl_->resolve_parent(*vol, path);
    if (!pref) {
        return pref.status();
    }
    auto& parent = vol->inodes.at(pref->parent_id);
    auto it_ch = parent.children.find(pref->folded_name);
    if (it_ch == parent.children.end()) {
        return Status::Error(ErrorCode::NotFound, "File not found");
    }
    const std::uint64_t target_id = it_ch->second.second;
    auto& target = vol->inodes.at(target_id);
    if (target.type == ApfsNodeType::Directory) {
        return Status::Error(ErrorCode::InvalidArgument, "Cannot unlink directory; use rmdir");
    }
    parent.children.erase(it_ch);
    const std::int64_t ts = now_ns();
    parent.mtime_ns = ts;
    parent.ctime_ns = ts;

    if (target.nlink <= 1) {
        impl_->release_inode_blocks(target);
        vol->inodes.erase(target_id);
    } else {
        --target.nlink;
        target.ctime_ns = ts;
    }
    return Status::Ok();
}

Status ApfsRwContainer::rmdir(std::string_view volume, std::string_view path) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto pref = impl_->resolve_parent(*vol, path);
    if (!pref) {
        return pref.status();
    }
    auto& parent = vol->inodes.at(pref->parent_id);
    auto it_ch = parent.children.find(pref->folded_name);
    if (it_ch == parent.children.end()) {
        return Status::Error(ErrorCode::NotFound, "Directory not found");
    }
    const std::uint64_t target_id = it_ch->second.second;
    auto& target = vol->inodes.at(target_id);
    if (target.type != ApfsNodeType::Directory) {
        return Status::Error(ErrorCode::InvalidArgument, "Not a directory");
    }
    if (!target.children.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "Directory is not empty");
    }
    parent.children.erase(it_ch);
    if (parent.nlink > 0) {
        --parent.nlink;
    }
    const std::int64_t ts = now_ns();
    parent.mtime_ns = ts;
    parent.ctime_ns = ts;
    vol->inodes.erase(target_id);
    return Status::Ok();
}

Status ApfsRwContainer::rename(std::string_view volume,
                               std::string_view old_path,
                               std::string_view new_path,
                               ApfsRenameFlags flags) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto src_pref = impl_->resolve_parent(*vol, old_path);
    if (!src_pref) {
        return src_pref.status();
    }
    auto dst_pref = impl_->resolve_parent(*vol, new_path);
    if (!dst_pref) {
        return dst_pref.status();
    }
    auto& src_parent = vol->inodes.at(src_pref->parent_id);
    auto& dst_parent = vol->inodes.at(dst_pref->parent_id);

    auto src_it = src_parent.children.find(src_pref->folded_name);
    if (src_it == src_parent.children.end()) {
        return Status::Error(ErrorCode::NotFound, "Source path not found");
    }
    auto dst_it = dst_parent.children.find(dst_pref->folded_name);

    if (has_flag(flags, ApfsRenameFlags::Swap)) {
        if (dst_it == dst_parent.children.end()) {
            return Status::Error(ErrorCode::NotFound, "RENAME_SWAP destination does not exist");
        }
        std::swap(src_it->second.second, dst_it->second.second);
        return Status::Ok();
    }

    if (has_flag(flags, ApfsRenameFlags::Excl) && dst_it != dst_parent.children.end()) {
        return Status::Error(ErrorCode::AlreadyExists, "RENAME_EXCL destination already exists");
    }

    const std::uint64_t moving_id = src_it->second.second;
    src_parent.children.erase(src_it);

    if (dst_it != dst_parent.children.end()) {
        const std::uint64_t old_dst_id = dst_it->second.second;
        if (old_dst_id != moving_id) {
            auto& old_dst = vol->inodes.at(old_dst_id);
            if (old_dst.nlink <= 1) {
                impl_->release_inode_blocks(old_dst);
                vol->inodes.erase(old_dst_id);
            } else {
                --old_dst.nlink;
            }
        }
        dst_it->second = std::make_pair(dst_pref->orig_name, moving_id);
    } else {
        dst_parent.children.emplace(dst_pref->folded_name, std::make_pair(dst_pref->orig_name, moving_id));
    }

    const std::int64_t ts = now_ns();
    src_parent.mtime_ns = ts;
    dst_parent.mtime_ns = ts;
    return Status::Ok();
}

Status ApfsRwContainer::symlink(std::string_view volume, std::string_view target, std::string_view link_path) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto pref = impl_->resolve_parent(*vol, link_path);
    if (!pref) {
        return pref.status();
    }
    auto& parent = vol->inodes.at(pref->parent_id);
    if (parent.children.contains(pref->folded_name)) {
        return Status::Error(ErrorCode::AlreadyExists, "Symlink path already exists");
    }
    Inode sym;
    sym.id = vol->next_inode_id++;
    sym.type = ApfsNodeType::Symlink;
    sym.mode = 0777;
    sym.nlink = 1;
    sym.symlink_target = std::string(target);
    sym.size = target.size();
    const std::int64_t ts = now_ns();
    sym.atime_ns = ts;
    sym.mtime_ns = ts;
    sym.ctime_ns = ts;
    const std::uint64_t id = sym.id;
    vol->inodes.emplace(id, std::move(sym));
    parent.children.emplace(pref->folded_name, std::make_pair(pref->orig_name, id));
    parent.mtime_ns = ts;
    return Status::Ok();
}

Result<std::string> ApfsRwContainer::readlink(std::string_view volume, std::string_view path) const {
    const Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto id_res = impl_->resolve_inode_id(*vol, path);
    if (!id_res) {
        return id_res.status();
    }
    const auto& ino = vol->inodes.at(*id_res);
    if (ino.type != ApfsNodeType::Symlink) {
        return Status::Error(ErrorCode::InvalidArgument, "Not a symlink");
    }
    return ino.symlink_target;
}

Status ApfsRwContainer::hardlink(std::string_view volume,
                                 std::string_view existing_path,
                                 std::string_view new_path) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto existing_id = impl_->resolve_inode_id(*vol, existing_path);
    if (!existing_id) {
        return existing_id.status();
    }
    auto& target = vol->inodes.at(*existing_id);
    if (target.type == ApfsNodeType::Directory) {
        return Status::Error(ErrorCode::InvalidArgument, "Cannot hardlink a directory");
    }
    auto pref = impl_->resolve_parent(*vol, new_path);
    if (!pref) {
        return pref.status();
    }
    auto& parent = vol->inodes.at(pref->parent_id);
    if (parent.children.contains(pref->folded_name)) {
        return Status::Error(ErrorCode::AlreadyExists, "Destination already exists");
    }
    parent.children.emplace(pref->folded_name, std::make_pair(pref->orig_name, *existing_id));
    ++target.nlink;
    const std::int64_t ts = now_ns();
    target.ctime_ns = ts;
    parent.mtime_ns = ts;
    return Status::Ok();
}

Status ApfsRwContainer::chmod(std::string_view volume, std::string_view path, std::uint32_t mode) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto id_res = impl_->resolve_inode_id(*vol, path);
    if (!id_res) {
        return id_res.status();
    }
    auto& ino = vol->inodes.at(*id_res);
    ino.mode = mode;
    ino.ctime_ns = now_ns();
    return Status::Ok();
}

Status ApfsRwContainer::chown(std::string_view volume, std::string_view path, std::uint32_t uid, std::uint32_t gid) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto id_res = impl_->resolve_inode_id(*vol, path);
    if (!id_res) {
        return id_res.status();
    }
    auto& ino = vol->inodes.at(*id_res);
    ino.uid = uid;
    ino.gid = gid;
    ino.ctime_ns = now_ns();
    return Status::Ok();
}

Status ApfsRwContainer::utimens(std::string_view volume,
                                std::string_view path,
                                std::int64_t atime_ns,
                                std::int64_t mtime_ns) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto id_res = impl_->resolve_inode_id(*vol, path);
    if (!id_res) {
        return id_res.status();
    }
    auto& ino = vol->inodes.at(*id_res);
    ino.atime_ns = atime_ns;
    ino.mtime_ns = mtime_ns;
    ino.ctime_ns = now_ns();
    return Status::Ok();
}

Result<ApfsStatInfo> ApfsRwContainer::stat(std::string_view volume, std::string_view path) const {
    const Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto id_res = impl_->resolve_inode_id(*vol, path);
    if (!id_res) {
        return id_res.status();
    }
    const auto& ino = vol->inodes.at(*id_res);
    ApfsStatInfo st;
    st.inode_id = ino.id;
    st.type = ino.type;
    st.mode = ino.mode;
    st.uid = ino.uid;
    st.gid = ino.gid;
    st.nlink = ino.nlink;
    st.size = ino.size;
    st.atime_ns = ino.atime_ns;
    st.mtime_ns = ino.mtime_ns;
    st.ctime_ns = ino.ctime_ns;
    st.block_count = ino.block_map.size();
    st.extent_count = ino.block_map.size();
    return st;
}

Result<std::vector<ApfsDirEntry>> ApfsRwContainer::readdir(std::string_view volume, std::string_view path) const {
    const Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto id_res = impl_->resolve_inode_id(*vol, path);
    if (!id_res) {
        return id_res.status();
    }
    const auto& ino = vol->inodes.at(*id_res);
    if (ino.type != ApfsNodeType::Directory) {
        return Status::Error(ErrorCode::InvalidArgument, "Not a directory");
    }
    std::vector<ApfsDirEntry> out;
    out.reserve(ino.children.size());
    for (const auto& [folded, pair] : ino.children) {
        (void)folded;
        const auto& child = vol->inodes.at(pair.second);
        out.push_back(ApfsDirEntry{pair.first, pair.second, child.type});
    }
    return out;
}

Status ApfsRwContainer::clonefile(std::string_view volume, std::string_view src_path, std::string_view dst_path) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto src_id = impl_->resolve_inode_id(*vol, src_path);
    if (!src_id) {
        return src_id.status();
    }
    auto pref = impl_->resolve_parent(*vol, dst_path);
    if (!pref) {
        return pref.status();
    }
    auto& parent = vol->inodes.at(pref->parent_id);
    if (parent.children.contains(pref->folded_name)) {
        return Status::Error(ErrorCode::AlreadyExists, "clonefile destination already exists");
    }

    const Inode& src = vol->inodes.at(*src_id);
    if (src.type != ApfsNodeType::File) {
        return Status::Error(ErrorCode::InvalidArgument, "clonefile supports regular files");
    }

    // O(1) CoW clone: share block_map and increment refcounts; zero data copied.
    Inode dst = src;
    dst.id = vol->next_inode_id++;
    dst.nlink = 1;
    const std::int64_t ts = now_ns();
    dst.ctime_ns = ts;
    for (const auto& [lbn, pbn] : dst.block_map) {
        (void)lbn;
        impl_->inc_ref(pbn);
    }

    const std::uint64_t dst_id = dst.id;
    vol->inodes.emplace(dst_id, std::move(dst));
    parent.children.emplace(pref->folded_name, std::make_pair(pref->orig_name, dst_id));
    parent.mtime_ns = ts;
    return Status::Ok();
}

Status ApfsRwContainer::create_snapshot(std::string_view volume, std::string_view snapshot_name) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    const std::string key(snapshot_name);
    if (vol->snapshots.contains(key)) {
        return Status::Error(ErrorCode::AlreadyExists, "Snapshot already exists");
    }

    Snapshot snap;
    snap.name = key;
    snap.created_ns = now_ns();
    snap.root_inode_id = vol->root_inode_id;
    snap.next_inode_id = vol->next_inode_id;
    snap.inodes = vol->inodes;
    for (const auto& [id, ino] : snap.inodes) {
        (void)id;
        impl_->inc_inode_blocks(ino);
    }
    vol->snapshots.emplace(key, std::move(snap));
    return Status::Ok();
}

Result<std::vector<std::string>> ApfsRwContainer::list_snapshots(std::string_view volume) const {
    const Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    std::vector<std::string> out;
    out.reserve(vol->snapshots.size());
    for (const auto& [name, snap] : vol->snapshots) {
        (void)snap;
        out.push_back(name);
    }
    return out;
}

Status ApfsRwContainer::revert_snapshot(std::string_view volume, std::string_view snapshot_name) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto it = vol->snapshots.find(std::string(snapshot_name));
    if (it == vol->snapshots.end()) {
        return Status::Error(ErrorCode::NotFound, "Snapshot not found");
    }

    // Release blocks referenced by current live volume state (TRIMs any unreferenced blocks).
    for (const auto& [id, ino] : vol->inodes) {
        (void)id;
        impl_->release_inode_blocks(ino);
    }

    // Restore snapshot state and pin its blocks for the live volume.
    vol->root_inode_id = it->second.root_inode_id;
    vol->next_inode_id = it->second.next_inode_id;
    vol->inodes = it->second.inodes;
    for (const auto& [id, ino] : vol->inodes) {
        (void)id;
        impl_->inc_inode_blocks(ino);
    }
    return Status::Ok();
}

Status ApfsRwContainer::delete_snapshot(std::string_view volume, std::string_view snapshot_name) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto it = vol->snapshots.find(std::string(snapshot_name));
    if (it == vol->snapshots.end()) {
        return Status::Error(ErrorCode::NotFound, "Snapshot not found");
    }
    for (const auto& [id, ino] : it->second.inodes) {
        (void)id;
        impl_->release_inode_blocks(ino);
    }
    vol->snapshots.erase(it);
    return Status::Ok();
}

Status ApfsRwContainer::setxattr(std::string_view volume,
                                 std::string_view path,
                                 std::string_view name,
                                 std::span<const std::uint8_t> value) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto id_res = impl_->resolve_inode_id(*vol, path);
    if (!id_res) {
        return id_res.status();
    }
    auto& ino = vol->inodes.at(*id_res);
    ino.xattrs[std::string(name)].assign(value.begin(), value.end());
    ino.ctime_ns = now_ns();
    return Status::Ok();
}

Result<std::vector<std::uint8_t>> ApfsRwContainer::getxattr(std::string_view volume,
                                                            std::string_view path,
                                                            std::string_view name) const {
    const Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto id_res = impl_->resolve_inode_id(*vol, path);
    if (!id_res) {
        return id_res.status();
    }
    const auto& ino = vol->inodes.at(*id_res);
    auto it = ino.xattrs.find(std::string(name));
    if (it == ino.xattrs.end()) {
        return Status::Error(ErrorCode::NotFound, "Extended attribute not found");
    }
    return it->second;
}

Result<std::vector<std::string>> ApfsRwContainer::listxattr(std::string_view volume, std::string_view path) const {
    const Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto id_res = impl_->resolve_inode_id(*vol, path);
    if (!id_res) {
        return id_res.status();
    }
    const auto& ino = vol->inodes.at(*id_res);
    std::vector<std::string> out;
    out.reserve(ino.xattrs.size());
    for (const auto& [k, v] : ino.xattrs) {
        (void)v;
        out.push_back(k);
    }
    return out;
}

Status ApfsRwContainer::removexattr(std::string_view volume, std::string_view path, std::string_view name) {
    Volume* vol = impl_->find_volume(volume);
    if (vol == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Volume not found");
    }
    auto id_res = impl_->resolve_inode_id(*vol, path);
    if (!id_res) {
        return id_res.status();
    }
    auto& ino = vol->inodes.at(*id_res);
    auto it = ino.xattrs.find(std::string(name));
    if (it == ino.xattrs.end()) {
        return Status::Error(ErrorCode::NotFound, "Extended attribute not found");
    }
    ino.xattrs.erase(it);
    ino.ctime_ns = now_ns();
    return Status::Ok();
}

} // namespace winxnu::fs

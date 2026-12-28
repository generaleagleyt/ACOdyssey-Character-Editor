#pragma once
// The forge reading and writing pieces of Character Editor's start-up maker (dlcforge.cpp), shared with the mod skins
// part (modforge.cpp). Files only: no game code is called.
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace dlcforge::io {

struct Fail {
    std::string why;
};

// ---- The forge layout ----
constexpr size_t kNameEntry = 0xC0;      // one name entry per file
constexpr size_t kNameKeyAt = 4;         // a name entry's +4..+0B: a key of the file's own (OwnKey for ours)
constexpr size_t kNameClassAt = 0x10;    // a name entry's +0x10: the file's class
constexpr size_t kNameAt = 0x2C, kNameEnd = 0xAC;  // a name entry's name field
constexpr uint64_t kMetaFile = 0x10;     // GlobalMetaFile
constexpr uint64_t kPrefetch = 0x91;     // PrefetchingFileInfos: what the game loads with each record
constexpr uint64_t kBlockMagic = 0x1004FA9957FBAA33ull;  // a stored data file's blocks start with it
constexpr size_t kReadPiece = 64u << 20;

uint32_t U32(const uint8_t* p);
uint64_t U64(const uint8_t* p);
void Put32(std::vector<uint8_t>& o, uint32_t v);
void Put64(std::vector<uint8_t>& o, uint64_t v);
void Set32(uint8_t* p, uint32_t v);
uint32_t Adler0(const uint8_t* p, size_t n);  // zlib.adler32(data, 0): the game's chunk checksums
std::string Narrow(const std::wstring& w);    // non-ASCII as '?'
std::string Lower(std::string s);
std::string Hex(uint64_t v);
std::string LastError(const char* what);
uint64_t OwnKey(uint64_t id);                 // the name entry key of a file of Character Editor's own

class File {
public:
    explicit File(const std::wstring& path) {
        h_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
        LARGE_INTEGER s{};
        if (h_ != INVALID_HANDLE_VALUE && GetFileSizeEx(h_, &s)) size_ = static_cast<uint64_t>(s.QuadPart);
    }
    ~File() {
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    bool Ok() const { return h_ != INVALID_HANDLE_VALUE; }
    uint64_t Size() const { return size_; }
    bool Read(uint64_t at, size_t n, uint8_t* out) const {
        if (at > size_ || n > size_ - at) return false;
        while (n) {
            const DWORD piece = static_cast<DWORD>(n < kReadPiece ? n : kReadPiece);
            OVERLAPPED o{};
            o.Offset = static_cast<DWORD>(at);
            o.OffsetHigh = static_cast<DWORD>(at >> 32);
            DWORD got = 0;
            if (!ReadFile(h_, out, piece, &got, &o) || got != piece) return false;
            at += piece;
            out += piece;
            n -= piece;
        }
        return true;
    }
    bool Read(uint64_t at, size_t n, std::vector<uint8_t>& out) const {
        out.resize(n);
        return Read(at, n, out.data());
    }
    template <class T>
    bool Get(uint64_t at, T& v) const {
        return Read(at, sizeof v, reinterpret_cast<uint8_t*>(&v));
    }

private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
    uint64_t size_ = 0;
};

// ---- The index (forge_index.read_index) ----
struct IndexRow {
    uint64_t id = 0;
    int64_t at = 0;
    uint32_t size = 0;
    uint64_t nameAt = 0;  // where its name entry is
};
bool ReadIndex(const File& f, std::vector<IndexRow>& rows);

// ---- Stored data files: blocks of chunks ----
struct Chunk {
    uint32_t raw = 0, packed = 0, check = 0;
    size_t at = 0;  // its stored bytes in the file's buffer
};
struct Block {
    size_t start = 0, end = 0;  // in the file's buffer
    uint8_t fields[7] = {};     // bytes 8..14; [2] = compression
    std::vector<Chunk> chunks;
};
// The blocks of a stored data file; the bytes after them (from the last one's end) are its tail. Throws Fail.
void ParseBlocks(const std::vector<uint8_t>& buf, std::vector<Block>& blocks);
// A chunk's raw bytes, appended to out (LZ4, LZO1X, or the game's Oodle from the game folder). Throws Fail.
void Unpack(const std::wstring& game, const std::vector<uint8_t>& buf, const Block& b, const Chunk& c, std::vector<uint8_t>& out,
            std::vector<uint8_t>& scratch);
// A stored data file's last block, decoded.
void LastBlock(const std::wstring& game, const std::vector<uint8_t>& buf, std::vector<uint8_t>& out);

// ---- The id rewrite ----
struct Mapping {
    std::unordered_map<uint64_t, uint64_t> to;
    uint64_t low = ~0ull, high = 0;
    void Add(uint64_t from, uint64_t into) {
        to[from] = into;
        low = from < low ? from : low;
        high = from > high ? from : high;
    }
};
// A change to a record's last block (decoded), in place: true = done, [at, at + len) = the bytes it may have changed.
using Edit = std::function<bool(std::vector<uint8_t>& last, size_t& at, size_t& len)>;
// The stored file with every 8-byte occurrence (at any offset) of each mapped id replaced, in one pass, and `edit` (if
// any) made to its last block; chunks that change are stored uncompressed, the rest copied, the tail kept. counts:
// occurrences per old id. head: block 0 as rewritten. Throws Fail.
void Reid(const std::wstring& game, const std::vector<uint8_t>& buf, const Mapping& map, std::vector<uint8_t>& out,
          std::unordered_map<uint64_t, uint32_t>& counts, std::vector<uint8_t>& head, const Edit* edit = nullptr);

// ---- The load table (PrefetchingFileInfos) ----
using Table = std::map<uint64_t, std::vector<uint8_t>>;  // file id -> its entry's bytes (sorted: the table's order)
void ReadTable(const std::vector<uint8_t>& buf, Table& out);
std::vector<uint8_t> WriteTable(const Table& table);
std::vector<uint8_t> Encode(const std::vector<uint64_t>& deps);  // a plain entry: the dependency ids

}  // namespace dlcforge::io

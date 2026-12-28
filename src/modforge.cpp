#include "modforge.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <new>
#include <set>
#include <unordered_map>

#include "forgeio.h"

namespace modforge {
using namespace dlcforge::io;

namespace {

// ---- What make_skins_forge.py knows ----
constexpr uint32_t kBuildTable = 0x22ECBE63;      // a look record's class (BuildTable)
constexpr uint32_t kShaderTemplate = 0xBCFB3C7A;  // MaterialTemplate: a skin's own shader template
constexpr uint32_t kShaderCompiled = 0x7AF98A66;  // CompiledMaterialTemplateContainer: its compiled shader
constexpr char kTemplateFile[] = "ShaderTemplate", kCompiledFile[] = "Shader";            // in the files' names
constexpr char kTemplateLabel[] = "shader template", kCompiledLabel[] = "compiled shader";  // on keep lines
constexpr uint64_t kPlaceholderLook = 0x14814974AB6ull;  // ACD_CHK_SHR_PLACEHOLDER_VisualLoader (DataPC_SharedGroup_00)
constexpr uint64_t kTemplateName = 0x4077569BF5ull;      // ACD_Tex1 (DataPC_SharedGroup_00): a template's name entry
constexpr uint64_t kCompiledName = 0x153D84CEF5Aull;     // ACD_CHS_Fabric (DataPC_ACD_Greece_DX11): a compiled one's
constexpr size_t kMaxChunk = 0x40000;              // a stored chunk's raw size, at most, in the game's files
constexpr uint64_t kPythonFresh = 0xACE0000000ull;   // make_skins_forge.py FRESH_BASE
constexpr uint64_t kPythonShader = 0xACE0100000ull;  // ... SHADER_BASE
constexpr uint64_t kIdLow = 1ull << 32, kIdHigh = 1ull << 44;  // an 8-byte value taken for a file id (linked_ids)
constexpr size_t kObjectRow = 14;                  // a header block's object row: u64 id, u32 size, u16
constexpr uint8_t kLink[2] = {0x01, 0x01};         // in a look object: 01 01 <file id>, a link to another record

// ---- Names ----
constexpr char kPythonPrefix[] = "HeroSwitch_";    // make_skins_forge.py's files' names
constexpr char kOwnPrefix[] = "CharacterEditor_Mod";
constexpr char kLookFile[] = "VisualLoader", kPartFile[] = "Part";
constexpr char kNoLetters[] = "Skin";              // a name with no ASCII letters, in the files' names
constexpr size_t kNameMax = kNameEnd - kNameAt - 1;  // a name entry's name, at most (then its end)
constexpr size_t kSuffixRoom = 20;                 // "ShaderTemplate" + a number, and the "_" before

// ---- The folder ----
constexpr wchar_t kForgeExt[] = L".forge";
constexpr const wchar_t* kArchives[] = {L".zip", L".rar", L".7z"};
constexpr int kMaxDepth = 8;                       // folders under a skin's folder looked into, at most
constexpr size_t kMaxForges = 64;                  // .forge files of one skin, at most
constexpr unsigned kFilterBits = 22;               // GameIds' quick filter: 2^22 bits

constexpr char kWhyArchive[] = "an archive: unpack it into a folder here first";
constexpr char kWhyEmpty[] = "no .forge file in it";
constexpr char kWhyOnlyArchive[] = "no .forge file in it, only an archive: unpack the archive into this folder first";
constexpr char kWhyMany[] = "more than 64 .forge files in it: put each skin in a folder of its own";
constexpr char kWhyOther[] = "not a .forge file or a folder: ignored";

const char* HeroName(uint64_t look) { return look == kAlexiosLook ? "Alexios" : look == kKassandraLook ? "Kassandra" : "?"; }

bool EndsWith(const std::wstring& s, const wchar_t* ext) {
    const size_t n = std::wcslen(ext);
    return s.size() > n && !_wcsicmp(s.c_str() + s.size() - n, ext);
}
bool IsArchive(const std::wstring& n) {
    for (const wchar_t* e : kArchives)
        if (EndsWith(n, e)) return true;
    return false;
}
uint64_t Size(const WIN32_FIND_DATAW& fd) { return (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow; }
uint64_t Time(const WIN32_FIND_DATAW& fd) {
    return (static_cast<uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
}
bool Less(const std::wstring& a, const std::wstring& b) {
    const int c = _wcsicmp(a.c_str(), b.c_str());
    return c != 0 ? c < 0 : a < b;
}

// A skin folder's .forge files (in folders under it too); `archive` = it holds an archive.
void Collect(const std::wstring& dir, const std::wstring& rel, int depth, std::vector<SourceForge>& out, bool& archive) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    std::vector<std::pair<std::wstring, std::wstring>> sub;
    do {
        const std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            // (a link to another folder is not followed: it could lead back here)
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && depth < kMaxDepth) sub.emplace_back(dir + L"\\" + n, rel + n + L"\\");
            continue;
        }
        if (EndsWith(n, kForgeExt)) out.push_back({dir + L"\\" + n, Utf8(rel + n), Size(fd), Time(fd)});
        else if (IsArchive(n)) archive = true;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    for (const auto& [d, r] : sub) Collect(d, r, depth + 1, out, archive);
}

// ---- Stored data files ----
void Decode(const std::wstring& game, const std::vector<uint8_t>& buf, const std::vector<Block>& blocks, size_t from, size_t to,
            std::vector<uint8_t>& out) {
    out.clear();
    std::vector<uint8_t> scratch;
    for (size_t b = from; b < to && b < blocks.size(); ++b)
        for (const Chunk& c : blocks[b].chunks) Unpack(game, buf, blocks[b], c, out, scratch);
}
// Every block from `from` on, decoded and joined (forge_read.decode_blocks(buf)[from:]).
std::vector<uint8_t> Plain(const std::wstring& game, const std::vector<uint8_t>& buf, size_t from) {
    std::vector<Block> blocks;
    ParseBlocks(buf, blocks);
    std::vector<uint8_t> out;
    Decode(game, buf, blocks, from, blocks.size(), out);
    return out;
}
uint16_t U16(const uint8_t* p) {
    uint16_t v;
    std::memcpy(&v, p, 2);
    return v;
}
void Put16(std::vector<uint8_t>& o, uint16_t v) { o.insert(o.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 2); }

// The object ids of a stored data file's header block (make_skins_forge.bundle_ids).
std::vector<uint64_t> BundleIds(const std::wstring& game, const std::vector<uint8_t>& buf) {
    std::vector<Block> blocks;
    ParseBlocks(buf, blocks);
    std::vector<uint8_t> hb;
    Decode(game, buf, blocks, 0, 1, hb);
    if (hb.size() < 2) throw Fail{"a header block without its object count"};
    const size_t n = U16(hb.data());
    if (2 + kObjectRow * n > hb.size()) throw Fail{"a header block shorter than its object count"};
    std::vector<uint64_t> ids;
    for (size_t i = 0; i < n; ++i) ids.push_back(U64(hb.data() + 2 + kObjectRow * i));
    return ids;
}

// A header block + data block file, read (make_skins_forge.objects).
struct Objects {
    struct Ent {
        uint64_t id = 0;
        uint32_t size = 0;
        uint16_t extra = 0;
    };
    std::vector<Block> blocks;
    std::vector<Ent> ents;
    std::vector<uint8_t> data, hextra;  // the data block; the header block's bytes after the object list
    std::vector<uint32_t> classes;
    std::vector<size_t> offs;           // each object's start in data
    size_t tail = 0;                    // where the bytes after the blocks start
};
Objects ReadObjects(const std::wstring& game, const std::vector<uint8_t>& buf) {
    Objects o;
    ParseBlocks(buf, o.blocks);
    if (o.blocks.size() != 2) throw Fail{"a file of " + std::to_string(o.blocks.size()) + " blocks, not 2: not a layout Character Editor knows"};
    std::vector<uint8_t> hb;
    Decode(game, buf, o.blocks, 0, 1, hb);
    if (hb.size() < 2) throw Fail{"a header block without its object count"};
    const size_t n = U16(hb.data());
    if (hb.size() < 2 + kObjectRow * n) throw Fail{"a header block shorter than its object list"};
    uint64_t sum = 0;
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* r = hb.data() + 2 + kObjectRow * i;
        o.ents.push_back({U64(r), U32(r + 8), U16(r + 12)});
        sum += o.ents.back().size;
    }
    o.hextra.assign(hb.begin() + static_cast<ptrdiff_t>(2 + kObjectRow * n), hb.end());
    Decode(game, buf, o.blocks, 1, 2, o.data);
    if (sum != o.data.size()) throw Fail{"its objects do not add up to its data"};
    size_t p = 0;
    for (const Objects::Ent& e : o.ents) {
        if (p + 4 > o.data.size()) throw Fail{"an object too short for its class"};
        o.offs.push_back(p);
        o.classes.push_back(U32(o.data.data() + p));
        p += e.size;
    }
    o.tail = o.blocks.back().end;
    return o;
}

struct StoreChunk {
    uint32_t raw = 0, packed = 0, check = 0;
    const uint8_t* data = nullptr;
};
StoreChunk RawChunk(const uint8_t* p, size_t n) {
    return {static_cast<uint32_t>(n), static_cast<uint32_t>(n), Adler0(p, n), p};
}
// make_skins_forge.raw_chunks: pieces of kMaxChunk (one empty chunk for no bytes).
void RawChunks(const uint8_t* p, size_t n, std::vector<StoreChunk>& out) {
    if (!n) out.push_back(RawChunk(p, 0));
    for (size_t i = 0; i < n; i += kMaxChunk) out.push_back(RawChunk(p + i, std::min(kMaxChunk, n - i)));
}
// make_skins_forge.store: one block.
void Store(std::vector<uint8_t>& out, const uint8_t fields[7], const std::vector<StoreChunk>& chunks) {
    Put64(out, kBlockMagic);
    out.insert(out.end(), fields, fields + 7);
    Put32(out, static_cast<uint32_t>(chunks.size()));
    for (const StoreChunk& c : chunks) {
        Put32(out, c.raw);
        Put32(out, c.packed);
    }
    for (const StoreChunk& c : chunks) {
        Put32(out, c.check);
        out.insert(out.end(), c.data, c.data + c.packed);
    }
}

// Which of `ids` occur (8 bytes, at any offset) in data.
std::unordered_set<uint64_t> Found(const std::vector<uint8_t>& data, const std::unordered_set<uint64_t>& ids) {
    std::unordered_set<uint64_t> out;
    if (ids.empty() || data.size() < 8) return out;
    uint64_t lo = ~0ull, hi = 0;
    for (uint64_t x : ids) {
        lo = std::min(lo, x);
        hi = std::max(hi, x);
    }
    for (size_t i = 0; i + 8 <= data.size(); ++i) {
        const uint64_t v = U64(data.data() + i);
        if (v >= lo && v <= hi && ids.count(v)) out.insert(v);
    }
    return out;
}
bool Contains(const std::vector<uint8_t>& data, uint64_t id) {
    for (size_t i = 0; i + 8 <= data.size(); ++i)
        if (U64(data.data() + i) == id) return true;
    return false;
}

// The game file ids (2^32 .. 2^44) data holds, but those in skip, sorted: what it links to (make_skins_forge.linked_ids).
std::vector<uint64_t> LinkedIds(const std::vector<uint8_t>& data, const GameIds& game, const std::unordered_set<uint64_t>& skip) {
    std::set<uint64_t> found;
    for (size_t i = 0; i + 8 <= data.size(); ++i) {
        const uint64_t v = U64(data.data() + i);
        if (v >= kIdLow && v < kIdHigh && game.Has(v) && !skip.count(v)) found.insert(v);
    }
    return {found.begin(), found.end()};
}
std::unordered_set<uint64_t> SkipOf(const std::vector<uint64_t>& bundle) {
    std::unordered_set<uint64_t> s(bundle.begin(), bundle.end());
    s.insert(kAlexiosLook);
    s.insert(kKassandraLook);
    return s;
}

// A name entry with another name.
std::vector<uint8_t> Renamed(const std::vector<uint8_t>& ne, const std::string& name, uint64_t id, bool ownKey) {
    if (ne.size() != kNameEntry) throw Fail{"no name entry to copy"};
    if (name.size() > kNameMax) throw Fail{"a name too long for a name entry: " + name};
    std::vector<uint8_t> out = ne;
    std::memset(out.data() + kNameAt, 0, kNameEnd - kNameAt);
    std::memcpy(out.data() + kNameAt, name.data(), name.size());
    if (ownKey) {
        const uint64_t key = OwnKey(id);
        std::memcpy(out.data() + kNameKeyAt, &key, 8);
    }
    return out;
}

// Fresh ids: from `next` up to `end`, never one the game or this forge uses (make_skins_forge.Ids).
class Ids {
public:
    Ids(Context& ctx, uint64_t& next, uint64_t end) : ctx_(ctx), next_(next), end_(end) {}
    uint64_t New() {
        while (next_ < end_ && (ctx_.taken.count(next_) || ctx_.gameIds.Has(next_))) ++next_;
        if (next_ >= end_) throw Fail{"it needs more new ids than one skin may have"};
        ctx_.taken.insert(next_);
        return next_++;
    }

private:
    Context& ctx_;
    uint64_t& next_;
    const uint64_t end_;
};

struct Piece {
    uint64_t id = 0, old = 0;
    uint32_t cls = 0;
    std::vector<uint8_t> stored;
};

// A skin file's shader pieces moved into files of their own with fresh ids (make_skins_forge.split_shaders): buf
// becomes the file without them. The data chunks before the first piece moved are copied as they are, the rest stored
// uncompressed.
void SplitShaders(Context& ctx, Ids& sids, std::vector<uint8_t>& buf, std::vector<Piece>& pieces, std::vector<std::string>& report) {
    pieces.clear();
    const Objects o = ReadObjects(ctx.game, buf);
    std::vector<size_t> pick;
    for (size_t i = 0; i < o.classes.size(); ++i)
        if (o.classes[i] == kShaderTemplate || o.classes[i] == kShaderCompiled) pick.push_back(i);
    if (pick.empty()) return;
    if (pick.front() == 0) throw Fail{"a shader as a file's first object: not a layout Character Editor knows"};
    Mapping map;
    std::vector<uint64_t> olds;
    for (size_t i : pick) {
        const uint64_t id = o.ents[i].id;
        if (map.to.count(id)) throw Fail{"two shader objects with one id"};
        map.Add(id, sids.New());
        olds.push_back(id);
    }
    std::vector<uint8_t> nb, head;
    std::unordered_map<uint64_t, uint32_t> counts;
    Reid(ctx.game, buf, map, nb, counts, head);
    const Objects r = ReadObjects(ctx.game, nb);
    const uint8_t* fh = r.blocks[0].fields;
    const uint8_t* fd = r.blocks[1].fields;
    for (size_t k = 0; k < pick.size(); ++k) {
        const size_t i = pick[k];
        const Objects::Ent& e = r.ents[i];
        std::vector<uint8_t> h;
        Put16(h, 1);
        Put64(h, e.id);
        Put32(h, e.size);
        Put16(h, e.extra);
        Piece p;
        p.id = e.id;
        p.old = olds[k];
        p.cls = r.classes[i];
        Store(p.stored, fh, {RawChunk(h.data(), h.size())});
        std::vector<StoreChunk> cs;
        RawChunks(r.data.data() + r.offs[i], e.size, cs);
        Store(p.stored, fd, cs);
        report.push_back("    its " + std::string(p.cls == kShaderTemplate ? kTemplateLabel : kCompiledLabel) + " " + Hex(p.old) + " (" +
                         std::to_string(e.size) + " bytes) -> a file of its own, " + Hex(p.id) + " (" + std::to_string(counts[p.old]) +
                         " occurrences)");
        pieces.push_back(std::move(p));
    }
    std::vector<size_t> keep;
    for (size_t i = 0; i < r.ents.size(); ++i)
        if (std::find(pick.begin(), pick.end(), i) == pick.end()) keep.push_back(i);
    std::vector<uint8_t> h, rest;
    Put16(h, static_cast<uint16_t>(keep.size()));
    for (size_t i : keep) {
        Put64(h, r.ents[i].id);
        Put32(h, r.ents[i].size);
        Put16(h, r.ents[i].extra);
        rest.insert(rest.end(), r.data.begin() + static_cast<ptrdiff_t>(r.offs[i]),
                    r.data.begin() + static_cast<ptrdiff_t>(r.offs[i] + r.ents[i].size));
    }
    h.insert(h.end(), r.hextra.begin(), r.hextra.end());
    const size_t first = r.offs[pick.front()];
    std::vector<StoreChunk> cs;
    size_t at = 0;
    for (const Chunk& c : r.blocks[1].chunks) {
        if (at + c.raw > first) break;
        cs.push_back({c.raw, c.packed, c.check, nb.data() + c.at});
        at += c.raw;
    }
    RawChunks(rest.data() + at, rest.size() - at, cs);
    std::vector<uint8_t> out;
    Store(out, fh, {RawChunk(h.data(), h.size())});
    Store(out, fd, cs);
    out.insert(out.end(), nb.begin() + static_cast<ptrdiff_t>(r.tail), nb.end());
    const Objects back = ReadObjects(ctx.game, out);
    size_t moved = 0;
    for (size_t i : pick) moved += r.ents[i].size;
    bool same = back.ents.size() == keep.size() && back.data == rest && rest.size() + moved == r.data.size();
    for (size_t k = 0; same && k < keep.size(); ++k) same = back.ents[k].id == r.ents[keep[k]].id;
    if (!same) throw Fail{"splitting its shaders off: the file does not read back as meant"};
    buf.swap(out);
}

// The shader files split off a file of the skin (make_skins_forge.add_shaders): into the skin's files, load entries
// (the owner lists its templates, a template its compiled shaders, each shader file the game files it links), and keep
// lines.
void AddShaders(Context& ctx, uint64_t owner, std::vector<Piece>& shaders, const std::string& base, Converted& out,
                std::vector<std::string>& report) {
    if (shaders.empty()) return;
    std::vector<uint64_t> temps, comps;
    std::unordered_map<uint64_t, const Piece*> byId;
    for (const Piece& p : shaders) {
        (p.cls == kShaderTemplate ? temps : comps).push_back(p.id);
        byId[p.id] = &p;
    }
    for (size_t k = 0; k < shaders.size(); ++k) {
        const Piece& p = shaders[k];
        const bool t = p.cls == kShaderTemplate;
        const std::vector<uint8_t>& ne = ctx.shaderName[t ? 0 : 1];
        if (ne.empty()) throw Fail{ctx.namesWhy.empty() ? std::string("no name entry for its shader files") : ctx.namesWhy};
        OutFile f;
        f.id = p.id;
        f.name = Renamed(ne, base + (t ? kTemplateFile : kCompiledFile) + std::to_string(k + 1), p.id, ctx.ownKeys);
        f.data = p.stored;
        out.files.push_back(std::move(f));
        out.keeps.push_back({p.id, p.cls, (t ? std::string(kTemplateLabel) : std::string(kCompiledLabel)) +
                                               (shaders.size() > 2 ? " " + std::to_string(k + 1) : std::string())});
    }
    std::unordered_set<uint64_t> via;
    for (uint64_t tid : temps) {
        const std::vector<uint8_t>& tbuf = byId[tid]->stored;
        const std::vector<uint8_t> tplain = Plain(ctx.game, tbuf, 1);
        std::vector<uint64_t> mine;
        for (uint64_t cid : comps)
            if (Contains(tplain, cid)) mine.push_back(cid);
        const std::vector<uint64_t> linked = LinkedIds(tplain, ctx.gameIds, SkipOf(BundleIds(ctx.game, tbuf)));
        if (!mine.empty() || !linked.empty()) {
            std::vector<uint64_t> d = mine;
            d.insert(d.end(), linked.begin(), linked.end());
            out.loads[tid] = d;
        }
        via.insert(mine.begin(), mine.end());
        report.push_back("    load entry of the shader template " + Hex(tid) + ": its " + std::to_string(mine.size()) + " compiled shader(s) + the " +
                         std::to_string(linked.size()) + " game files it links to");
    }
    for (uint64_t cid : comps) {
        const std::vector<uint8_t>& cbuf = byId[cid]->stored;
        const std::vector<uint64_t> linked = LinkedIds(Plain(ctx.game, cbuf, 1), ctx.gameIds, SkipOf(BundleIds(ctx.game, cbuf)));
        if (!linked.empty()) {
            out.loads[cid] = linked;
            report.push_back("    load entry of the compiled shader " + Hex(cid) + ": the " + std::to_string(linked.size()) + " game files it links to");
        }
    }
    std::vector<uint64_t> direct = temps;
    for (uint64_t cid : comps)
        if (!via.count(cid)) direct.push_back(cid);
    std::vector<uint64_t>& d = out.loads[owner];
    d.insert(d.end(), direct.begin(), direct.end());
    report.push_back("    load entry of " + Hex(owner) + ": + its " + std::to_string(direct.size()) + " shader file(s)");
}

// make_skins_forge.py's read-back checks of a file, and the links of a look.
void Check(const Context& ctx, const OutFile& f, bool isLook, const std::unordered_set<uint64_t>& own) {
    std::vector<Block> blocks;
    ParseBlocks(f.data, blocks);
    for (const Block& b : blocks)
        for (const Chunk& c : b.chunks)  // (mods made with AnvilToolkit store checksum 0: the game takes it)
            if (c.check && c.check != Adler0(f.data.data() + c.at, c.packed)) throw Fail{"a chunk of " + Hex(f.id) + " has a wrong checksum"};
    const std::vector<uint8_t> data = Plain(ctx.game, f.data, 1);
    if (isLook && !Contains(data, f.id)) throw Fail{"its look " + Hex(f.id) + " does not name itself"};
    for (uint64_t h : {kAlexiosLook, kKassandraLook})
        if (Contains(data, h)) throw Fail{Hex(f.id) + " still names " + HeroName(h) + "'s own look"};
    const std::vector<uint64_t> bundle = BundleIds(ctx.game, f.data);
    if (bundle.empty() || bundle[0] != f.id) throw Fail{Hex(f.id) + ": its first object is not its own id"};
    for (size_t k = 1; k < bundle.size(); ++k)
        if (ctx.gameIds.Has(bundle[k])) throw Fail{Hex(f.id) + ": its object " + Hex(bundle[k]) + " has a game object's id"};
    // A look's links (01 01 <file id> in its look object): to the game's files or the skin's own, else a file of the
    // mod is missing (only the look object: a mesh's or texture's data holds such bytes by chance).
    if (data.size() < 4 || U32(data.data()) != kBuildTable) return;
    std::vector<Block> b2;
    ParseBlocks(f.data, b2);
    std::vector<uint8_t> hb;
    Decode(ctx.game, f.data, b2, 0, 1, hb);
    const size_t first = hb.size() >= 2 + kObjectRow ? std::min<size_t>(U32(hb.data() + 2 + 8), data.size()) : data.size();
    for (size_t i = 0; i + 10 <= first; ++i) {
        if (data[i] != kLink[0] || data[i + 1] != kLink[1]) continue;
        const uint64_t v = U64(data.data() + i + 2);
        if (v >= kIdLow && v < kIdHigh && !ctx.gameIds.Has(v) && !own.count(v))
            throw Fail{"its look " + Hex(f.id) + " links " + Hex(v) + ", which is neither in the game nor in the skin's files (a file of the mod missing?)"};
    }
}

std::string FileBase(const Context& ctx, size_t index, const std::string& name) {
    if (ctx.pythonIds) return kPythonPrefix + name + "_";
    std::string a;
    for (unsigned char c : name) {
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-') a += static_cast<char>(c);
        else if ((c == ' ' || c == '_') && !a.empty() && a.back() != '_') a += '_';
    }
    while (!a.empty() && a.back() == '_') a.pop_back();
    if (a.empty()) a = kNoLetters;
    char b[40];
    std::snprintf(b, sizeof b, "%s%02zu_", kOwnPrefix, index + 1);
    const size_t room = kNameMax - std::strlen(b) - kSuffixRoom;
    if (a.size() > room) a.resize(room);
    return b + a + "_";
}

}  // namespace

// ---- Names ----
std::string Utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n > 0 ? n : 0, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
bool SameName(const std::string& a, const std::string& b) {
    const std::wstring x = Wide(a), y = Wide(b);
    return CompareStringOrdinal(x.c_str(), static_cast<int>(x.size()), y.c_str(), static_cast<int>(y.size()), TRUE) == CSTR_EQUAL;
}
std::string CleanName(const std::wstring& name, bool& signs) {
    signs = false;
    std::wstring w;
    for (wchar_t c : name) {
        if (c < 32 || c == 0x7F) continue;
        switch (c) {
            case L'=': c = L'-'; signs = true; break;
            case L';': c = L','; signs = true; break;
            case L'[': c = L'('; signs = true; break;
            case L']': c = L')'; signs = true; break;
            default: break;
        }
        w += c;
    }
    size_t a = 0;
    while (a < w.size() && (w[a] == L' ' || w[a] == L'#')) ++a;  // "#" in front: a heading in the skins list
    w.erase(0, a);
    size_t i = 0;
    for (size_t chars = 0; i < w.size() && chars < kMaxNameChars; ++chars)
        i += IS_HIGH_SURROGATE(w[i]) && i + 1 < w.size() && IS_LOW_SURROGATE(w[i + 1]) ? 2 : 1;
    w.resize(i);
    while (!w.empty() && (w.back() == L' ' || w.back() == L'*')) w.pop_back();  // (" *" after a name: a skin that can't wear gear)
    return Utf8(w);
}

// ---- The folder ----
namespace {
// The skin (or not) that an entry of the Mod skins folder is.
Source One(const std::wstring& folder, const WIN32_FIND_DATAW& fd) {
    const std::wstring n = fd.cFileName;
    Source s;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        s.name = n;
        s.folder = true;
        bool archive = false;
        Collect(folder + L"\\" + n, n + L"\\", 0, s.forges, archive);
        if (s.forges.empty()) s.why = archive ? kWhyOnlyArchive : kWhyEmpty;
        else if (s.forges.size() > kMaxForges) s.why = kWhyMany;
    } else if (EndsWith(n, kForgeExt)) {
        s.name = n.substr(0, n.size() - std::wcslen(kForgeExt));
        s.forges.push_back({folder + L"\\" + n, Utf8(n), Size(fd), Time(fd)});
    } else {
        s.name = n;
        if (IsArchive(n)) {
            s.why = kWhyArchive;
        } else {
            s.why = kWhyOther;
            s.ignore = true;
        }
    }
    std::sort(s.forges.begin(), s.forges.end(), [](const SourceForge& a, const SourceForge& b) { return Less(Wide(a.rel), Wide(b.rel)); });
    return s;
}
}  // namespace

std::vector<Source> Scan(const std::wstring& folder) {
    std::vector<Source> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((folder + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        const std::wstring n = fd.cFileName;
        if (n != L"." && n != L"..") out.push_back(One(folder, fd));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::stable_sort(out.begin(), out.end(), [](const Source& a, const Source& b) { return Less(a.name, b.name); });
    return out;
}

bool SourceAt(const std::wstring& path, Source& out) {
    std::wstring p = path;
    while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(p.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    FindClose(h);
    const size_t slash = p.find_last_of(L"\\/");
    out = One(slash == std::wstring::npos ? std::wstring(L".") : p.substr(0, slash), fd);
    return true;
}

bool HeroLooks(const Source& s, std::vector<uint64_t>& looks, std::string& why) {
    looks.clear();
    bool alexios = false, kassandra = false;
    for (const SourceForge& g : s.forges) {
        File f(g.path);
        std::vector<IndexRow> rows;
        if (!f.Ok()) {
            why = g.rel + " could not be opened";
            return false;
        }
        if (!ReadIndex(f, rows)) {
            why = g.rel + " is not readable as a forge (damaged, or not a forge)";
            return false;
        }
        for (const IndexRow& r : rows) {
            alexios = alexios || r.id == kAlexiosLook;
            kassandra = kassandra || r.id == kKassandraLook;
        }
    }
    if (alexios) looks.push_back(kAlexiosLook);
    if (kassandra) looks.push_back(kKassandraLook);
    return true;
}

// ---- The conversion ----
namespace {
uint64_t Bucket(uint64_t id) { return (id * 0x9E3779B97F4A7C15ull) >> (64 - kFilterBits); }
}  // namespace

void GameIds::Seal() {
    std::sort(ids_.begin(), ids_.end());
    ids_.erase(std::unique(ids_.begin(), ids_.end()), ids_.end());
    bits_.assign((size_t{1} << kFilterBits) / 64, 0);
    for (uint64_t id : ids_) {
        const uint64_t b = Bucket(id);
        bits_[b >> 6] |= 1ull << (b & 63);
    }
}
bool GameIds::Has(uint64_t id) const {
    if (bits_.empty()) return std::binary_search(ids_.begin(), ids_.end(), id);
    const uint64_t b = Bucket(id);
    return (bits_[b >> 6] >> (b & 63) & 1) && std::binary_search(ids_.begin(), ids_.end(), id);
}

void ReadNames(Context& ctx, const std::wstring& sharedGroup, const std::wstring& greece) {
    struct Want {
        const std::wstring* path;
        uint64_t id;
        std::vector<uint8_t>* into;
        const char* what;
    } wants[] = {{&sharedGroup, kPlaceholderLook, &ctx.lookName, "DataPC_SharedGroup_00.forge's ACD_CHK_SHR_PLACEHOLDER_VisualLoader"},
                 {&sharedGroup, kTemplateName, &ctx.shaderName[0], "DataPC_SharedGroup_00.forge's ACD_Tex1"},
                 {&greece, kCompiledName, &ctx.shaderName[1], "DataPC_ACD_Greece_DX11.forge's ACD_CHS_Fabric"}};
    ctx.namesWhy.clear();
    for (const Want& w : wants) {
        w.into->clear();
        File f(*w.path);
        std::vector<IndexRow> rows;
        if (!w.path->empty() && f.Ok() && ReadIndex(f, rows))
            for (const IndexRow& r : rows)
                if (r.id == w.id) {
                    if (!f.Read(r.nameAt, kNameEntry, *w.into)) w.into->clear();
                    break;
                }
        if (w.into->empty() && ctx.namesWhy.empty()) ctx.namesWhy = std::string("the game's ") + w.what + " (a name entry to copy) is not there";
    }
}

void Begin(Context& ctx) {
    ctx.next = kPythonFresh;
    ctx.shaderNext = kPythonShader;
}

bool Convert(const Source& s, uint64_t heroLook, size_t index, const std::string& name, Context& ctx, Converted& out, std::string& why) {
    out = Converted{};
    why.clear();
    const uint64_t other = heroLook == kAlexiosLook ? kKassandraLook : kAlexiosLook;
    std::vector<uint64_t> pendingSeen;
    try {
        if (!ctx.pythonIds && index >= kMaxSkins) throw Fail{"more than " + std::to_string(kMaxSkins) + " mod skins"};
        const std::string base = FileBase(ctx, index, name);

        // The records of its files (make_skins_forge.mod_records: all but GlobalMetaFile and the load table).
        struct Rec {
            uint64_t id;
            size_t forge;
            IndexRow row;
        };
        std::vector<std::unique_ptr<File>> open;
        std::vector<Rec> recs;
        std::unordered_map<uint64_t, size_t> at;
        for (size_t k = 0; k < s.forges.size(); ++k) {
            open.push_back(std::make_unique<File>(s.forges[k].path));
            std::vector<IndexRow> rows;
            if (!open.back()->Ok() || !ReadIndex(*open.back(), rows)) throw Fail{s.forges[k].rel + " is not readable as a forge (damaged, or not a forge)"};
            for (const IndexRow& r : rows) {
                if (r.id == kMetaFile || r.id == kPrefetch) continue;
                if (auto it = at.find(r.id); it != at.end()) {
                    if (r.id == heroLook)
                        throw Fail{std::string("two ") + HeroName(heroLook) + " looks in its files (" + s.forges[recs[it->second].forge].rel + ", " +
                                   s.forges[k].rel + "): put each version in a folder of its own"};
                    out.report.push_back("  " + Hex(r.id) + " is in " + s.forges[recs[it->second].forge].rel + " and " + s.forges[k].rel +
                                         ": the first is used");
                    continue;
                }
                at[r.id] = recs.size();
                recs.push_back({r.id, k, r});
            }
        }
        if (!at.count(heroLook)) throw Fail{std::string("no ") + HeroName(heroLook) + " look in its files"};
        auto read = [&](size_t i, std::vector<uint8_t>& buf) {
            const Rec& r = recs[i];
            if (r.row.at < 0 || !open[r.forge]->Read(static_cast<uint64_t>(r.row.at), r.row.size, buf))
                throw Fail{Hex(r.id) + " in " + s.forges[r.forge].rel + " could not be read (the file is damaged or cut short)"};
        };
        auto readName = [&](size_t i) {
            std::vector<uint8_t> ne;
            if (!open[recs[i].forge]->Read(recs[i].row.nameAt, kNameEntry, ne)) throw Fail{"the name entry of " + Hex(recs[i].id) + " could not be read"};
            return ne;
        };

        // Its ids: a block of its own (or make_skins_forge.py's counters).
        uint64_t fresh = kFirst + index * kBlock, shader = fresh + kShaderAt;
        Ids ids = ctx.pythonIds ? Ids(ctx, ctx.next, ~0ull) : Ids(ctx, fresh, kFirst + index * kBlock + kShaderAt);
        Ids sids = ctx.pythonIds ? Ids(ctx, ctx.shaderNext, ~0ull) : Ids(ctx, shader, kFirst + (index + 1) * kBlock);
        const uint64_t look = ids.New();
        ids.New();  // (make_skins_forge.py's holder character: none on demand)
        out.look = look;
        out.report.push_back("skin " + name + " (" + HeroName(heroLook) + "): new look " + Hex(look) + ", loaded on demand");

        // The look's closure: the records of its files it links (any 8 bytes), and theirs, breadth first.
        std::unordered_set<uint64_t> recIds;
        for (const Rec& r : recs)
            if (r.id != other) recIds.insert(r.id);
        std::vector<size_t> closure;
        std::unordered_set<size_t> in;
        std::unordered_map<size_t, std::vector<uint8_t>> bufs;
        std::deque<size_t> todo{at[heroLook]};
        while (!todo.empty()) {
            const size_t x = todo.front();
            todo.pop_front();
            if (in.count(x)) continue;
            closure.push_back(x);
            in.insert(x);
            read(x, bufs[x]);
            const std::unordered_set<uint64_t> found = Found(Plain(ctx.game, bufs[x], 0), recIds);
            for (size_t y = 0; y < recs.size(); ++y)
                if (!in.count(y) && found.count(recs[y].id)) todo.push_back(y);
        }

        std::unordered_set<uint64_t> own;  // every id of the skin's files (for the links check)
        if (closure.size() > 1) {
            // Every record and every object in them get fresh ids (the look gets `look`).
            std::vector<uint64_t> every;
            for (size_t x : closure) {
                const std::vector<uint64_t> b = BundleIds(ctx.game, bufs[x]);
                every.insert(every.end(), b.begin(), b.end());
            }
            ctx.taken.insert(every.begin(), every.end());
            Mapping map;
            map.Add(heroLook, look);
            for (size_t x : closure) {
                const uint64_t n = ids.New();  // (setdefault: an id for the look too, unused)
                if (!map.to.count(recs[x].id)) map.Add(recs[x].id, n);
            }
            for (uint64_t o : every)
                if (!map.to.count(o)) map.Add(o, ids.New());
            for (const auto& [from, to] : map.to) own.insert(to);
            out.report.push_back("  " + std::to_string(closure.size()) + " records of its own, " + std::to_string(std::unordered_set<uint64_t>(every.begin(), every.end()).size()) +
                                 " objects, all given fresh ids");
            std::vector<uint64_t> mine;
            for (size_t x : closure) mine.push_back(map.to.at(recs[x].id));
            for (size_t k = 0; k < closure.size(); ++k) {
                const size_t x = closure[k];
                OutFile f;
                std::vector<uint8_t> head;
                std::unordered_map<uint64_t, uint32_t> counts;
                Reid(ctx.game, bufs[x], map, f.data, counts, head);
                std::vector<uint8_t>().swap(bufs[x]);
                f.id = map.to.at(recs[x].id);
                f.name = Renamed(readName(x), base + (recs[x].id == heroLook ? std::string(kLookFile) : kPartFile + std::to_string(k)), f.id, ctx.ownKeys);
                const std::vector<uint8_t> plain = Plain(ctx.game, f.data, 1);
                std::vector<uint64_t> deps;
                for (uint64_t y : mine)
                    if (y != f.id && Contains(plain, y)) deps.push_back(y);
                const size_t links = deps.size();
                const std::vector<uint64_t> linked = LinkedIds(plain, ctx.gameIds, SkipOf(BundleIds(ctx.game, f.data)));
                deps.insert(deps.end(), linked.begin(), linked.end());
                size_t replaced = 0;
                for (const auto& [id, c] : counts) replaced += c;
                out.report.push_back("    " + Hex(recs[x].id) + " (" + s.forges[recs[x].forge].rel + ") -> " + Hex(f.id) + ": " + std::to_string(replaced) +
                                     " id(s) replaced, " + std::to_string(recs[x].row.size) + " -> " + std::to_string(f.data.size()) + " bytes; load entry: " +
                                     std::to_string(links) + " record(s) of the skin + " + std::to_string(linked.size()) + " game files");
                std::vector<Piece> shaders;
                SplitShaders(ctx, sids, f.data, shaders, out.report);
                const uint64_t id = f.id;
                out.files.push_back(std::move(f));
                out.loads[id] = deps;
                AddShaders(ctx, id, shaders, base, out, out.report);
            }
        } else {
            // A look-only mod (make_skins_forge.mod_look): its copies of game objects, and the objects an earlier skin has
            // too, get fresh ids; its own new objects keep theirs.
            if (ctx.lookName.empty()) throw Fail{ctx.namesWhy.empty() ? std::string("no name entry for its look") : ctx.namesWhy};
            std::vector<uint8_t>& mbuf = bufs[closure[0]];
            std::vector<uint64_t> bundle = BundleIds(ctx.game, mbuf);
            for (uint64_t& x : bundle)
                if (x == heroLook) x = look;  // (as after the look's own id is replaced)
            ctx.taken.insert(bundle.begin(), bundle.end());
            Mapping map;
            map.Add(heroLook, look);
            size_t copies = 0;
            for (uint64_t x : bundle)
                if (x != look && ctx.gameIds.Has(x)) {
                    const uint64_t n = ids.New();
                    if (!map.to.count(x)) map.Add(x, n);
                    ++copies;
                }
            std::set<uint64_t> objs, shared;
            for (uint64_t x : bundle) {
                const uint64_t y = map.to.count(x) ? map.to.at(x) : x;
                if (y != look) objs.insert(y);
            }
            for (uint64_t y : objs)
                if (ctx.seen.count(y)) shared.insert(y);
            for (uint64_t y : shared) {
                const uint64_t n = ids.New();
                map.Add(y, n);
                objs.erase(y);
                objs.insert(n);
            }
            pendingSeen.assign(objs.begin(), objs.end());
            OutFile f;
            std::vector<uint8_t> head;
            std::unordered_map<uint64_t, uint32_t> counts;
            Reid(ctx.game, mbuf, map, f.data, counts, head);
            out.report.push_back("  its look (" + s.forges[recs[closure[0]].forge].rel + "): " + std::to_string(counts[heroLook]) + " id(s) replaced, " +
                                 std::to_string(bundle.size()) + " object(s), " + std::to_string(copies) + " copies of game objects and " +
                                 std::to_string(shared.size()) + " object(s) an earlier skin has too given fresh ids, " + std::to_string(mbuf.size()) +
                                 " -> " + std::to_string(f.data.size()) + " bytes");
            std::vector<uint8_t>().swap(mbuf);
            std::vector<Piece> shaders;
            SplitShaders(ctx, sids, f.data, shaders, out.report);
            f.id = look;
            f.name = Renamed(ctx.lookName, base + kLookFile, look, ctx.ownKeys);
            const std::vector<uint64_t> deps = LinkedIds(Plain(ctx.game, f.data, 1), ctx.gameIds, SkipOf(BundleIds(ctx.game, f.data)));
            out.report.push_back("    load entry: the " + std::to_string(deps.size()) + " game files it links to");
            out.files.push_back(std::move(f));
            out.loads[look] = deps;
            AddShaders(ctx, look, shaders, base, out, out.report);
        }

        // Read back as make_skins_forge.py does, and the looks' links.
        for (const OutFile& f : out.files) {
            own.insert(f.id);
            for (uint64_t o : BundleIds(ctx.game, f.data)) own.insert(o);
        }
        for (const OutFile& f : out.files) Check(ctx, f, f.id == look, own);
        for (const Keep& k : out.keeps) out.report.push_back("    keep " + Hex(k.id) + " (" + k.label + ") loaded once worn");
    } catch (const Fail& e) {
        why = e.why;
    } catch (const std::bad_alloc&) {
        why = "out of memory";
    }
    if (!why.empty()) {
        out = Converted{};
        return false;
    }
    ctx.seen.insert(pendingSeen.begin(), pendingSeen.end());
    return true;
}

}  // namespace modforge

#include "persave.h"

#include <windows.h>

#include <cwchar>
#include <vector>

#include "log.h"
#include "saves.h"

namespace persave {
namespace {

struct Key {
    const wchar_t* section;
    const wchar_t* key;
    bool dropIfMissing = false;  // a loaded save's file without it: taken out of the ini too (not the current one kept)
};
// The settings that follow the save (plus every [Look: <skin>] section).
constexpr Key kKeys[] = {{L"Skins", L"Alexios"},   {L"Skins", L"AlexiosName"},   {L"Skins", L"AlexiosGear"},
                         {L"Skins", L"Kassandra"}, {L"Skins", L"KassandraName"}, {L"Skins", L"KassandraGear"}, {L"Skins", L"AlexiosCustom"}, {L"Skins", L"KassandraCustom"},
                         {L"Clothes", L"KassandraDress"}, {L"Clothes", L"KassandraDressVersion"},
                         {L"Clothes", L"AlexiosDress"},   {L"Clothes", L"AlexiosDressVersion"},
                         // The dresses' names (1.1.0): a save stored before them has numbers of 1.0.0's lists, which
                         // clothes::Sync reads as such only when the name is missing.
                         {L"Clothes", L"KassandraDressName", true}, {L"Clothes", L"AlexiosDressName", true},
                         {L"Clothes", L"KassandraJewellery"}, {L"Clothes", L"AlexiosJewellery"}};
constexpr wchar_t kLookPrefix[] = L"Look: ";
constexpr unsigned kMinSaveBytes = 65536;  // smaller reads and writes aren't saves (slot 1: the 8 KB profile file); as Survival
constexpr unsigned kLoadQuietMs = 1500;    // a read is a load only if no other save is read within this time (the main
                                           // menu reads every save at once for its list); as Survival
constexpr size_t kValueChars = 1024;
constexpr size_t kSectionChars = 32768;
constexpr size_t kNamesChars = 65536;
constexpr wchar_t kMissing[] = L"\x1";

std::wstring g_ini, g_folder;
bool g_watching = false, g_on = false;

std::wstring SlotFile(unsigned slot) { return g_folder + std::to_wstring(slot) + L".ini"; }

std::vector<std::wstring> LookSections(const std::wstring& file) {
    std::vector<wchar_t> names(kNamesChars);
    const DWORD n = GetPrivateProfileSectionNamesW(names.data(), static_cast<DWORD>(names.size()), file.c_str());
    std::vector<std::wstring> out;
    for (const wchar_t* p = names.data(); p < names.data() + n && *p; p += wcslen(p) + 1)
        if (!_wcsnicmp(p, kLookPrefix, wcslen(kLookPrefix))) out.push_back(p);
    return out;
}

// A section's lines as WritePrivateProfileSectionW takes them ("a=1\0b=2\0", the final \0 from c_str()).
std::wstring Lines(const std::wstring& file, const std::wstring& section) {
    std::vector<wchar_t> buf(kSectionChars);
    const DWORD n = GetPrivateProfileSectionW(section.c_str(), buf.data(), static_cast<DWORD>(buf.size()), file.c_str());
    return std::wstring(buf.data(), n);
}

std::wstring Value(const std::wstring& file, const Key& k) {
    wchar_t buf[kValueChars];
    GetPrivateProfileStringW(k.section, k.key, kMissing, buf, static_cast<DWORD>(kValueChars), file.c_str());
    return buf;
}

// An empty UTF-16 file (with its BOM), so Windows writes the ini in UTF-16: skin names outside ASCII survive.
bool NewIni(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    const unsigned short bom = 0xFEFF;
    WriteFile(f, &bom, 2, &n, nullptr);
    CloseHandle(f);
    return true;
}

// The game wrote a save: its choices into the save's file (written beside it, then put in its place).
void Store(unsigned slot) {
    CreateDirectoryW(g_folder.c_str(), nullptr);
    const std::wstring file = SlotFile(slot), temp = file + L".new";
    if (!NewIni(temp)) {
        LOG("per save: save %u written, but %ls could not be made: its choices aren't stored", slot, temp.c_str());
        return;
    }
    int keys = 0;
    for (const Key& k : kKeys) {
        const std::wstring v = Value(g_ini, k);
        if (v == kMissing) continue;
        WritePrivateProfileStringW(k.section, k.key, v.c_str(), temp.c_str());
        ++keys;
    }
    const std::vector<std::wstring> looks = LookSections(g_ini);
    for (const std::wstring& s : looks) WritePrivateProfileSectionW(s.c_str(), Lines(g_ini, s).c_str(), temp.c_str());
    WritePrivateProfileStringW(nullptr, nullptr, nullptr, temp.c_str());  // (Windows' ini cache: written out now)
    if (!MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        LOG("per save: save %u written, but its file could not be replaced (%lu): its choices aren't stored", slot, GetLastError());
        DeleteFileW(temp.c_str());
        return;
    }
    LOG("per save: save %u written: its choices stored (%d settings, %zu skins' looks)", slot, keys, looks.size());
}

// The game loaded a save: its file's choices into CharacterEditor.ini. False = it has none (the current ones stay).
bool Restore(unsigned slot) {
    const std::wstring file = SlotFile(slot);
    if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) {
        LOG("per save: save %u loaded: no choices stored for it yet: the ones in use stay (stored at its next save)", slot);
        return false;
    }
    for (const Key& k : kKeys) {
        const std::wstring v = Value(file, k);
        if (v != kMissing) WritePrivateProfileStringW(k.section, k.key, v.c_str(), g_ini.c_str());
        else if (k.dropIfMissing) WritePrivateProfileStringW(k.section, k.key, nullptr, g_ini.c_str());
    }
    for (const std::wstring& s : LookSections(g_ini)) WritePrivateProfileStringW(s.c_str(), nullptr, nullptr, g_ini.c_str());
    const std::vector<std::wstring> looks = LookSections(file);
    for (const std::wstring& s : looks) WritePrivateProfileSectionW(s.c_str(), Lines(file, s).c_str(), g_ini.c_str());
    LOG("per save: save %u loaded: its choices put back (%zu skins' looks)", slot, looks.size());
    return true;
}

}  // namespace

bool Install(const std::wstring& iniPath, const std::wstring& folder, bool on) {
    g_ini = iniPath;
    g_folder = folder;
    g_on = on;
    g_watching = saves::Install(kMinSaveBytes, kLoadQuietMs);
    LOG("per save: %s", !g_watching ? "the saves can't be watched: choices are shared by all saves"
                        : on        ? "each save keeps its own choices"
                                    : "off: choices are shared by all saves");
    return g_watching;
}

void SetOn(bool on) {
    if (on != g_on) LOG("per save: %s", on ? "on: each save keeps its own choices (stored at its next save)" : "off: choices are shared by all saves");
    g_on = on;
}

bool Frame() {
    if (!g_watching) return false;
    bool restored = false;
    for (const saves::Event& e : saves::Poll()) {
        if (!g_on) continue;
        if (e.kind == saves::Event::Saved) Store(e.slot);
        else restored = Restore(e.slot) || restored;
    }
    return restored;
}

}  // namespace persave

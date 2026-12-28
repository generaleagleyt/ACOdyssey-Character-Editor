#include "bodysettings.h"

#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <deque>

#include "log.h"

namespace {

// The default ini: the one place every default is written down.
// The body settings' defaults, added to CharacterEditor.ini (each section the file lacks, with its comments; then each
// key a section lacks): the one place they are written down.
constexpr wchar_t kDefaultIni[] =
    L"\r\n"
    L"; ---- Body: shape sliders, bounce and body presets (the Mod Menu's \"... body\" and \"Body presets\" pages) ----\r\n"
    L"[Body]\r\n"
    L"; The body preset chosen in the Mod Menu for each hero: its place in [BodyPresets] / [AlexiosBodyPresets], from 0.\r\n"
    L"Preset=0\r\n"
    L"AlexiosPreset=0\r\n"
    L"\r\n"
    L"[Shapes]\r\n"
    L"; Body shape sliders: Kassandra's shape, on her body and on everything she wears.\r\n"
    L"; 1 = as the game made her, 2 = twice as much, 0.5 = half (Breasts up to 5, the others up to 3).\r\n"
    L"; On=0 turns them all off (to compare).\r\n"
    L"; BreastShape: how the breasts grow (Alexios: his chest): 0 = pointy (stretched forward from the chest), 1 = round\r\n"
    L"; (pushed forward and filled out above, below and to the sides). Only matters when Breasts is not 1.\r\n"
    L"; EveryWoman=1: every woman gets the same shape (the game's women's body).\r\n"
    L"; SkirtsFollow: how much skirts and dresses grow with the butt, hips and thighs under them: 1 = as much as her skin,\r\n"
    L"; 0 = not at all (the game's cloth only), up to 3.\r\n"
    L"; FitArmour=1: armour, dresses and other gear move with the body shapes (fitted to the body when the game starts;\r\n"
    L"; a change takes effect at the next start). For both heroes and every woman.\r\n"
    L"On=1\r\n"
    L"Breasts=1\r\n"
    L"Butt=1\r\n"
    L"Arms=1\r\n"
    L"Thighs=1\r\n"
    L"Calves=1\r\n"
    L"Forearms=1\r\n"
    L"Shoulders=1\r\n"
    L"Stomach=1\r\n"
    L"Waist=1\r\n"
    L"Hips=1\r\n"
    L"BreastShape=0.75\r\n"
    L"EveryWoman=1\r\n"
    L"SkirtsFollow=1\r\n"
    L"FitArmour=1\r\n"
    L"\r\n"
    L"[Bounce]\r\n"
    L"; Breast, butt and tummy bounce: they lag behind as Kassandra runs, jumps and turns, and spring back.\r\n"
    L"; Breasts / Butt / Tummy: how much, 0 = off, 1 = normal. ...Firmness: 1 = normal, higher = quicker, smaller bounces.\r\n"
    L"; ...Settling: how fast a bounce dies down: 0.1 = keeps wobbling, 1 = no wobble.\r\n"
    L"; BreastUpDown / BreastSideways: the breasts' up-and-down and side-to-side bounce, 1 = as tuned, 0 = none.\r\n"
    L"; ButtCheeksOnly=1: the butt bounce moves the cheeks; 0 = the whole hip, the tops of the thighs too.\r\n"
    L"; ButtThighs: with ButtCheeksOnly=1, how much the thighs bounce along, compared with the cheeks (0.15 = 15%).\r\n"
    L"; SizeWeight: bigger = heavier: 1 = a part made bigger by its shape slider swings slower and further, 0 = no.\r\n"
    L"; BreastsInArmour: how much the breasts bounce while a chest armour covers them: 1 = as without, 0 = not at all.\r\n"
    L"; On=0 turns all the bounce off (to compare); the values stay as they are.\r\n"
    L"On=1\r\n"
    L"Breasts=1.5\r\n"
    L"BreastFirmness=1\r\n"
    L"BreastSettling=0.3\r\n"
    L"BreastUpDown=1\r\n"
    L"BreastSideways=1\r\n"
    L"Butt=1.3\r\n"
    L"ButtFirmness=0.5\r\n"
    L"ButtSettling=0.3\r\n"
    L"ButtCheeksOnly=1\r\n"
    L"ButtThighs=0.15\r\n"
    L"Tummy=1\r\n"
    L"TummyFirmness=1\r\n"
    L"TummySettling=0.3\r\n"
    L"SizeWeight=1\r\n"
    L"BreastsInArmour=0.3\r\n"
    L"\r\n"
    L"; Alexios: the same sliders and bounce as Kassandra's [Shapes] and [Bounce] (his \"Breasts\" are his chest), tuned\r\n"
    L"; firmer: his chest and butt bounce much less at the same values.\r\n"
    L"[AlexiosShapes]\r\n"
    L"On=1\r\n"
    L"Breasts=1\r\n"
    L"Butt=1\r\n"
    L"Arms=1\r\n"
    L"Thighs=1\r\n"
    L"Calves=1\r\n"
    L"Forearms=1\r\n"
    L"Shoulders=1\r\n"
    L"Stomach=1\r\n"
    L"Waist=1\r\n"
    L"Hips=1\r\n"
    L"BreastShape=0\r\n"
    L"\r\n"
    L"[AlexiosBounce]\r\n"
    L"On=1\r\n"
    L"Breasts=1\r\n"
    L"BreastFirmness=1\r\n"
    L"BreastSettling=0.4\r\n"
    L"BreastUpDown=1\r\n"
    L"BreastSideways=1\r\n"
    L"Butt=1\r\n"
    L"ButtFirmness=1\r\n"
    L"ButtSettling=0.4\r\n"
    L"ButtCheeksOnly=1\r\n"
    L"ButtThighs=0.1\r\n"
    L"Tummy=0\r\n"
    L"TummyFirmness=1\r\n"
    L"TummySettling=0.4\r\n"
    L"SizeWeight=1\r\n"
    L"BreastsInArmour=0.3\r\n"
    L"\r\n"
    L"; Body presets: the Mod Menu's \"Body presets\" page saves, loads and deletes them, per hero. One line each, in the order the\r\n"
    L"; menu lists them (the text after = is only a note). Each one's values are in [BodyPreset: <its name>] (Alexios's in\r\n"
    L"; [AlexiosBodyPreset: <its name>]): the shape and bounce values as Shapes.<key> and Bounce.<key>. A value a preset\r\n"
    L"; lacks is set to its default when the preset is loaded.\r\n"
    L"[BodyPresets]\r\n"
    L"Vanilla=made by Character Editor\r\n"
    L"\r\n"
    L"[BodyPreset: Vanilla]\r\n"
    L"Shapes.Breasts=1\r\n"
    L"Shapes.Butt=1\r\n"
    L"Shapes.Arms=1\r\n"
    L"Shapes.Thighs=1\r\n"
    L"Shapes.Calves=1\r\n"
    L"Shapes.Forearms=1\r\n"
    L"Shapes.Shoulders=1\r\n"
    L"Shapes.Stomach=1\r\n"
    L"Shapes.Waist=1\r\n"
    L"Shapes.Hips=1\r\n"
    L"Bounce.Breasts=0\r\n"
    L"Bounce.Butt=0\r\n"
    L"Bounce.Tummy=0\r\n"
    L"\r\n"
    L"[AlexiosBodyPresets]\r\n"
    L"Vanilla=made by Character Editor\r\n"
    L"\r\n"
    L"[AlexiosBodyPreset: Vanilla]\r\n"
    L"Shapes.Breasts=1\r\n"
    L"Shapes.Butt=1\r\n"
    L"Shapes.Arms=1\r\n"
    L"Shapes.Thighs=1\r\n"
    L"Shapes.Calves=1\r\n"
    L"Shapes.Forearms=1\r\n"
    L"Shapes.Shoulders=1\r\n"
    L"Shapes.Stomach=1\r\n"
    L"Shapes.Waist=1\r\n"
    L"Shapes.Hips=1\r\n"
    L"Bounce.Breasts=0\r\n"
    L"Bounce.Butt=0\r\n"
    L"Bounce.Tummy=0\r\n";

constexpr int kMaxPresetChoice = 9999;   // the same for the preset lists
constexpr double kShapeMin = 0.5, kShapeMax = 3.0;  // a shape slider's range
constexpr double kBreastMax = 5.0;                  // the breasts' slider goes further
constexpr double kBounceMax = 3.0;                  // a bounce strength's range: 0 to this
constexpr double kFirmnessMin = 0.3, kFirmnessMax = 3.0;
constexpr double kSettlingMin = 0.05, kSettlingMax = 1.0;
constexpr double kThighsMax = 1.0;                  // the thighs' share of the butt bounce: 0 to this
constexpr double kSkirtsMax = 3.0;                  // skirts following the body: 0 to this
constexpr double kAxisMax = 3.0;                    // the breasts' up-and-down / sideways: 0 to this
constexpr size_t kSectionBuffer = 32768; // characters read of a list section
constexpr size_t kMaxPresetChars = 60;   // a preset's name may be this long (the menu's box allows less)

// ---- Per hero: where each one's settings and presets live (index = heroes::Hero: 1 Alexios, 2 Kassandra) ----
constexpr wchar_t kBodySection[] = L"Body";  // the chosen presets and the new preset names
struct HeroPlaces {
    const wchar_t* shapes;        // the shape sliders' section
    const wchar_t* bounce;        // the bounce's section
    const wchar_t* presetList;    // one line per preset
    const wchar_t* presetPrefix;  // + the name = a preset's values' section
    const wchar_t* choiceKey;     // [Body]: the chosen preset's place
    const wchar_t* newNameKey;    // [Body]: the menu's text box for a new preset's name
};
constexpr HeroPlaces kHero[3] = {
    {},
    {L"AlexiosShapes", L"AlexiosBounce", L"AlexiosBodyPresets", L"AlexiosBodyPreset: ", L"AlexiosPreset", L"AlexiosNewPresetName"},
    {L"Shapes", L"Bounce", L"BodyPresets", L"BodyPreset: ", L"Preset", L"NewPresetName"},
};
// The section that tells whether the file has the body settings yet (kDefaultIni is added whole when it is missing).
constexpr wchar_t kFirstSection[] = L"Shapes";
constexpr int kHeroCount = 3;

// ---- Presets: the menu's answers (UTF-8; %s = the preset's name) ----
constexpr wchar_t kShapesPrefix[] = L"Shapes.", kBouncePrefix[] = L"Bounce.";  // a preset's keys
constexpr wchar_t kSavedNote[] = L"saved %04d-%02d-%02d %02d:%02d";  // the note after a preset's name
constexpr char kMsgLoaded[] = "Loaded \"%s\"";
constexpr char kMsgNoValues[] = "\"%s\" has no values in CharacterEditor.ini";
constexpr char kMsgNone[] = "There are no presets: save one first";
constexpr char kMsgSavedNew[] = "Saved as \"%s\"";
constexpr char kMsgSavedOver[] = "Overwrote \"%s\"";
constexpr char kMsgNoName[] = "Type the new preset's name in the box first";
constexpr char kMsgBadName[] = "A preset's name can't start with # (that makes a heading in the list)";
constexpr char kMsgLongName[] = "That name is too long";
constexpr char kMsgExists[] = "There is already a preset called \"%s\": choose it and use \"Overwrite\"";
constexpr char kMsgDeleted[] = "Deleted \"%s\"";
constexpr char kMsgNoHero[] = "No such hero";
constexpr char kMsgExported[] = "Exported as plugins\\CharacterEditor\\BodyPresets\\%s";
constexpr char kMsgExportFailed[] = "Couldn't write plugins\\CharacterEditor\\BodyPresets\\%s";

// ---- Preset files, for sharing (one preset a file): Export writes them, the game's start reads them ----
constexpr wchar_t kPresetFolder[] = L"CharacterEditor\\BodyPresets\\";  // in the ini's folder (plugins)
constexpr wchar_t kPresetFileExt[] = L".ini";
constexpr wchar_t kFileSection[] = L"Preset";                    // the file's one section
constexpr wchar_t kFileHeroKey[] = L"Hero", kFileNameKey[] = L"Name";
constexpr wchar_t kFileNamePrefixGap[] = L" - ";                 // an exported file: "<hero> - <preset>.ini"
constexpr wchar_t kImportedList[] = L"ImportedBodyPresets";      // CharacterEditor.ini: "<file name>=<its time>" per file read
constexpr wchar_t kImportedNote[] = L"from %ls";                 // the note after an added preset's name
constexpr int kMaxSameName = 99;                                 // "Name (2)" .. "Name (99)" when the name is taken
constexpr wchar_t kFileHeader[] =
    L"; A Character Editor body preset. To use it, put this file in plugins\\CharacterEditor\\BodyPresets\\ in the game folder:\r\n"
    L"; Character Editor adds it to the hero's preset list when the game starts. Hero = whose preset it is (Kassandra or\r\n"
    L"; Alexios); Name = its name in the list (else the file's name); the rest as in CharacterEditor.ini's\r\n"
    L"; [BodyPreset: <name>] (a value left out = its default).\r\n";
constexpr const wchar_t* kHeroWord[3] = {L"", L"Alexios", L"Kassandra"};

enum class Kind { Bool, Whole, Number };
// Where a value goes in Settings (index = the slider's or the bounce group's place).
enum class Field { Preset, EveryWoman, SkirtsFollow, FitArmour, ShapesOn, BounceOn, Shape, BreastRound, Bounce, Firmness, Settling, ButtCheeksOnly, ButtThighs, UpDown, Sideways, SizeWeight, InArmour };
struct Setting {
    const wchar_t* section;
    const wchar_t* key;
    Kind kind;
    double lo, hi;
    Field field;
    int index;
    int hero;       // whose (0 = both)
    bool inPreset;  // kept in the hero's body presets (as Shapes.<key> or Bounce.<key>)
};
// One hero's settings, in their own two sections (the defaults are in kDefaultIni, per hero).
struct HeroKey {
    bool inShapes;  // [Shapes] (else [Bounce]), or the hero's own
    const wchar_t* key;
    Kind kind;
    double lo, hi;
    Field field;
    int index;
    bool inPreset;
};
constexpr HeroKey kHeroKeys[] = {
    {true, L"On", Kind::Bool, 0, 1, Field::ShapesOn, 0, false},
    {true, L"Breasts", Kind::Number, kShapeMin, kBreastMax, Field::Shape, shapes::Breasts, true},
    {true, L"Butt", Kind::Number, kShapeMin, kShapeMax, Field::Shape, shapes::Butt, true},
    {true, L"Arms", Kind::Number, kShapeMin, kShapeMax, Field::Shape, shapes::Arms, true},
    {true, L"Thighs", Kind::Number, kShapeMin, kShapeMax, Field::Shape, shapes::Thighs, true},
    {true, L"Calves", Kind::Number, kShapeMin, kShapeMax, Field::Shape, shapes::Calves, true},
    {true, L"Forearms", Kind::Number, kShapeMin, kShapeMax, Field::Shape, shapes::Forearms, true},
    {true, L"Shoulders", Kind::Number, kShapeMin, kShapeMax, Field::Shape, shapes::Shoulders, true},
    {true, L"Stomach", Kind::Number, kShapeMin, kShapeMax, Field::Shape, shapes::Stomach, true},
    {true, L"Waist", Kind::Number, kShapeMin, kShapeMax, Field::Shape, shapes::Waist, true},
    {true, L"Hips", Kind::Number, kShapeMin, kShapeMax, Field::Shape, shapes::Hips, true},
    {true, L"BreastShape", Kind::Number, 0, 1, Field::BreastRound, 0, true},
    {false, L"On", Kind::Bool, 0, 1, Field::BounceOn, 0, false},
    {false, L"Breasts", Kind::Number, 0, kBounceMax, Field::Bounce, bounce::Breasts, true},
    {false, L"BreastFirmness", Kind::Number, kFirmnessMin, kFirmnessMax, Field::Firmness, bounce::Breasts, true},
    {false, L"BreastSettling", Kind::Number, kSettlingMin, kSettlingMax, Field::Settling, bounce::Breasts, true},
    {false, L"BreastUpDown", Kind::Number, 0, kAxisMax, Field::UpDown, 0, true},
    {false, L"BreastSideways", Kind::Number, 0, kAxisMax, Field::Sideways, 0, true},
    {false, L"Butt", Kind::Number, 0, kBounceMax, Field::Bounce, bounce::Butt, true},
    {false, L"ButtFirmness", Kind::Number, kFirmnessMin, kFirmnessMax, Field::Firmness, bounce::Butt, true},
    {false, L"ButtSettling", Kind::Number, kSettlingMin, kSettlingMax, Field::Settling, bounce::Butt, true},
    {false, L"ButtCheeksOnly", Kind::Bool, 0, 1, Field::ButtCheeksOnly, 0, true},
    {false, L"ButtThighs", Kind::Number, 0, kThighsMax, Field::ButtThighs, 0, true},
    {false, L"Tummy", Kind::Number, 0, kBounceMax, Field::Bounce, bounce::Tummy, true},
    {false, L"TummyFirmness", Kind::Number, kFirmnessMin, kFirmnessMax, Field::Firmness, bounce::Tummy, true},
    {false, L"TummySettling", Kind::Number, kSettlingMin, kSettlingMax, Field::Settling, bounce::Tummy, true},
    {false, L"SizeWeight", Kind::Number, 0, 1, Field::SizeWeight, 0, true},
    {false, L"BreastsInArmour", Kind::Number, 0, 1, Field::InArmour, 0, true},
};
// Every single-value setting: [Body]'s, [Shapes] EveryWoman and SkirtsFollow, then each hero's (Kassandra's first).
const std::vector<Setting>& AllSettings() {
    static const std::vector<Setting> list = [] {
        std::vector<Setting> out = {
            {kBodySection, kHero[2].choiceKey, Kind::Whole, 0, kMaxPresetChoice, Field::Preset, 0, 2, false},
            {kBodySection, kHero[1].choiceKey, Kind::Whole, 0, kMaxPresetChoice, Field::Preset, 0, 1, false},
            {L"Shapes", L"EveryWoman", Kind::Bool, 0, 1, Field::EveryWoman, 0, 0, false},
            {L"Shapes", L"SkirtsFollow", Kind::Number, 0, kSkirtsMax, Field::SkirtsFollow, 0, 0, false},
            {L"Shapes", L"FitArmour", Kind::Bool, 0, 1, Field::FitArmour, 0, 0, false},
        };
        for (int h : {2, 1})
            for (const HeroKey& k : kHeroKeys)
                out.push_back({k.inShapes ? kHero[h].shapes : kHero[h].bounce, k.key, k.kind, k.lo, k.hi, k.field, k.index, h, k.inPreset});
        return out;
    }();
    return list;
}
constexpr int kModMenuType[] = {MODMENU_BOOL, MODMENU_WHOLE, MODMENU_NUMBER};  // by Kind

std::wstring Trim(const std::wstring& s) {
    const size_t a = s.find_first_not_of(L" \t\r\n"), b = s.find_last_not_of(L" \t\r\n");
    return a == std::wstring::npos ? L"" : s.substr(a, b - a + 1);
}

std::string Utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string Format(const char* fmt, const std::wstring& a, const std::wstring& b = L"") {
    char buf[512];
    std::snprintf(buf, sizeof buf, fmt, Utf8(a).c_str(), Utf8(b).c_str());
    return buf;
}

// A section of the default ini: its "key=value" lines in order.
std::vector<std::pair<std::wstring, std::wstring>> DefaultSection(const wchar_t* section) {
    std::vector<std::pair<std::wstring, std::wstring>> out;
    const std::wstring text = kDefaultIni;
    bool in = false;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find(L'\n', at);
        if (end == std::wstring::npos) end = text.size();
        const std::wstring line = Trim(text.substr(at, end - at));
        at = end + 1;
        if (line.empty() || line[0] == L';') continue;
        if (line[0] == L'[') {
            in = _wcsicmp(line.substr(1, line.size() - 2).c_str(), section) == 0;
            continue;
        }
        const size_t eq = line.find(L'=');
        if (in && eq != std::wstring::npos) out.push_back({Trim(line.substr(0, eq)), Trim(line.substr(eq + 1))});
    }
    return out;
}

// A value of the default ini ("" = none).
std::wstring DefaultValue(const wchar_t* section, const wchar_t* key) {
    for (const auto& [k, v] : DefaultSection(section))
        if (!_wcsicmp(k.c_str(), key)) return v;
    return L"";
}

constexpr wchar_t kMissing[] = L"\x1";
std::wstring Raw(const std::wstring& path, const wchar_t* section, const wchar_t* key) {
    wchar_t buf[512];
    GetPrivateProfileStringW(section, key, kMissing, buf, 512, path.c_str());
    return Trim(buf);
}

// A number inside the setting's range, or false (not a number).
bool Parse(const std::wstring& raw, const Setting& s, double& out) {
    if (raw == kMissing) return false;
    wchar_t* end = nullptr;
    double d = std::wcstod(raw.c_str(), &end);
    if (end == raw.c_str()) return false;
    if (d < s.lo) d = s.lo;
    if (d > s.hi) d = s.hi;
    out = d;
    return true;
}

// One setting's value: the file's, else (missing or not valid) the default's.
double Value(const std::wstring& path, const Setting& s) {
    double d = 0;
    const std::wstring raw = Raw(path, s.section, s.key);
    if (Parse(raw, s, d)) return d;
    if (raw != kMissing) LOG("settings: [%ls] %ls=%ls is not valid; using the default", s.section, s.key, raw.c_str());
    return Parse(DefaultValue(s.section, s.key), s, d) ? d : 0;
}

std::wstring Number(double d) {
    wchar_t buf[32];
    std::swprintf(buf, 32, L"%.4g", d);
    return buf;
}

// A list section's names, as the Mod Menu reads them: "name=value" lines in file order, ";" comments and "#" headings
// left out. `values` gets the text after each "=".
std::vector<std::wstring> ReadNames(const std::wstring& path, const wchar_t* section, std::vector<std::wstring>* values = nullptr) {
    std::vector<wchar_t> buf(kSectionBuffer);
    const DWORD n = GetPrivateProfileSectionW(section, buf.data(), static_cast<DWORD>(buf.size()), path.c_str());
    std::vector<std::wstring> out;
    for (DWORD i = 0; i < n;) {
        const std::wstring line = Trim(buf.data() + i);
        i += static_cast<DWORD>(wcslen(buf.data() + i)) + 1;
        if (line.empty() || line[0] == L';' || line[0] == L'#') continue;
        const size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        out.push_back(Trim(line.substr(0, eq)));
        if (values) values->push_back(Trim(line.substr(eq + 1)));
    }
    return out;
}

bool SectionExists(const std::wstring& path, const wchar_t* section) {
    std::vector<wchar_t> buf(kSectionBuffer);
    const DWORD n = GetPrivateProfileSectionNamesW(buf.data(), static_cast<DWORD>(buf.size()), path.c_str());
    for (DWORD i = 0; i < n;) {
        if (!_wcsicmp(buf.data() + i, section)) return true;
        i += static_cast<DWORD>(wcslen(buf.data() + i)) + 1;
    }
    return false;
}

// Adds kDefaultIni at the end of the file, which must be UTF-16 with a BOM, as settings::Load writes it (the ini routines
// then read the new sections as the old ones). False = not added (another encoding, or the file can't be written).
bool AppendDefaults(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ | FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    unsigned short bom = 0;
    DWORD n = 0;
    bool ok = ReadFile(f, &bom, 2, &n, nullptr) && n == 2 && bom == 0xFEFF;
    if (ok) ok = WriteFile(f, kDefaultIni, static_cast<DWORD>(wcslen(kDefaultIni) * sizeof(wchar_t)), &n, nullptr) != 0;
    CloseHandle(f);
    return ok;
}

// An older preset line (a body by name; not used), left out of an export.
constexpr wchar_t kOldBodyKey[] = L"Body=";

std::wstring PresetSection(int hero, const std::wstring& name) { return kHero[hero].presetPrefix + name; }
std::wstring PresetKey(const Setting& s) {
    return std::wstring(!_wcsicmp(s.section, kHero[s.hero].shapes) ? kShapesPrefix : kBouncePrefix) + s.key;
}
const Setting* Find(Field field, int hero) {
    for (const Setting& s : AllSettings())
        if (s.field == field && s.hero == hero) return &s;
    return nullptr;
}

// The hero's chosen preset: its place and name, or false (no presets).
bool Chosen(const std::wstring& path, int hero, int& index, std::wstring& name, std::vector<std::wstring>& names) {
    names = ReadNames(path, kHero[hero].presetList);
    if (names.empty()) return false;
    index = static_cast<int>(Value(path, *Find(Field::Preset, hero)));
    if (index >= static_cast<int>(names.size())) index = static_cast<int>(names.size()) - 1;
    name = names[index];
    return true;
}

void WriteChoice(const std::wstring& path, int hero, int index) {
    WritePrivateProfileStringW(kBodySection, kHero[hero].choiceKey, std::to_wstring(index).c_str(), path.c_str());
}

std::wstring PresetFolder(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return (slash == std::wstring::npos ? L"" : path.substr(0, slash + 1)) + kPresetFolder;
}

// A file's last change, as text (an imported file is read again only once it changed).
std::wstring FileStamp(const WIN32_FILE_ATTRIBUTE_DATA& a) {
    wchar_t buf[32];
    std::swprintf(buf, 32, L"%08lX%08lX", a.ftLastWriteTime.dwHighDateTime, a.ftLastWriteTime.dwLowDateTime);
    return buf;
}

// A preset's name as a file name: no \ / : * ? " < > | or control characters, no dot or space at the end.
std::wstring FileNameOf(const std::wstring& name) {
    std::wstring out;
    for (wchar_t c : name) out += (c < 32 || wcschr(L"\\/:*?\"<>|", c)) ? L'_' : c;
    while (!out.empty() && (out.back() == L'.' || out.back() == L' ')) out.pop_back();
    return out.empty() ? L"Preset" : out;
}

// A name from a file as a preset's name: what the Mod Menu's text box allows (no = [ ] ; or control characters),
// trimmed, not a heading, not too long.
std::wstring CleanName(const std::wstring& name) {
    std::wstring out;
    for (wchar_t c : name)
        if (c >= 32 && !wcschr(L"=[];", c)) out += c;
    out = Trim(out);
    while (!out.empty() && out[0] == L'#') out = Trim(out.substr(1));
    if (out.size() > kMaxPresetChars) out = Trim(out.substr(0, kMaxPresetChars));
    return out;
}

bool HasName(const std::vector<std::wstring>& names, const std::wstring& name) {
    for (const std::wstring& n : names)
        if (!_wcsicmp(n.c_str(), name.c_str())) return true;
    return false;
}

bool ValidHero(int hero, std::string& message) {
    if (hero >= 1 && hero < kHeroCount) return true;
    message = kMsgNoHero;
    return false;
}

}  // namespace

namespace bodysettings {

BodySettings Load(const std::wstring& path) {
    if (!SectionExists(path, kFirstSection)) {  // a file from before the body settings: all of them, with their comments
        if (AppendDefaults(path)) LOG("settings: added the body settings to CharacterEditor.ini");
        else LOG("settings: couldn't add the body settings to CharacterEditor.ini whole (error %lu): adding them one by one", GetLastError());
    }
    for (const Setting& s : AllSettings())
        if (Raw(path, s.section, s.key) == kMissing) {
            WritePrivateProfileStringW(s.section, s.key, DefaultValue(s.section, s.key).c_str(), path.c_str());
            LOG("settings: added [%ls] %ls", s.section, s.key);
        }
    // A file from before a hero's presets: that hero's default presets, once (a list the player emptied stays empty).
    for (int h = 1; h < kHeroCount; ++h) {
        if (SectionExists(path, kHero[h].presetList)) continue;
        for (const auto& [name, note] : DefaultSection(kHero[h].presetList)) {
            WritePrivateProfileStringW(kHero[h].presetList, name.c_str(), note.c_str(), path.c_str());
            const std::wstring section = PresetSection(h, name);
            for (const auto& [k, v] : DefaultSection(section.c_str()))
                WritePrivateProfileStringW(section.c_str(), k.c_str(), v.c_str(), path.c_str());
            LOG("settings: added the body preset [%ls] \"%ls\"", kHero[h].presetList, name.c_str());
        }
    }
    BodySettings c;
    for (const Setting& s : AllSettings()) {
        const double v = Value(path, s);
        const float fv = static_cast<float>(v);
        HeroShape& hs = c.hero[s.hero];
        switch (s.field) {
            case Field::Preset: break;  // only the menu's buttons use it
            case Field::EveryWoman: c.everyWoman = v != 0; break;
            case Field::SkirtsFollow: c.skirtsFollow = fv; break;
            case Field::FitArmour: break;  // read at start by dlcskins (the forge is made then)
            case Field::ShapesOn: hs.shapesOn = v != 0; break;
            case Field::BounceOn: hs.bounce.on = v != 0; break;
            case Field::Shape: hs.shapes[s.index] = fv; break;
            case Field::BreastRound: hs.breastRound = fv; break;
            case Field::Bounce: hs.bounce.strength[s.index] = fv; break;
            case Field::Firmness: hs.bounce.firmness[s.index] = fv; break;
            case Field::Settling: hs.bounce.settling[s.index] = fv; break;
            case Field::ButtCheeksOnly: hs.bounce.buttCheeksOnly = v != 0; break;
            case Field::ButtThighs: hs.bounce.buttThighs = fv; break;
            case Field::UpDown: hs.bounce.upDown = fv; break;
            case Field::Sideways: hs.bounce.sideways = fv; break;
            case Field::SizeWeight: hs.bounce.sizeWeight = fv; break;
            case Field::InArmour: hs.bounce.inArmour = fv; break;
        }
    }
    for (int h = 1; h < kHeroCount; ++h) {  // each bounce group's size: its shape slider
        HeroShape& hs = c.hero[h];
        hs.bounce.size[bounce::Breasts] = hs.shapesOn ? hs.shapes[shapes::Breasts] : 1.0f;
        hs.bounce.size[bounce::Butt] = hs.shapesOn ? hs.shapes[shapes::Butt] : 1.0f;
        hs.bounce.size[bounce::Tummy] = hs.shapesOn ? hs.shapes[shapes::Stomach] : 1.0f;
    }
    return c;
}

const std::vector<ModMenuSetting>& Describe() {
    static std::deque<std::string> strings;  // the UTF-8 copies the list points into (a deque never moves them)
    static const std::vector<ModMenuSetting> list = [] {
        std::vector<ModMenuSetting> out;
        auto keep = [](const std::wstring& w) {
            strings.push_back(Utf8(w));
            return strings.back().c_str();
        };
        for (const Setting& s : AllSettings()) {
            ModMenuSetting m{};
            m.section = keep(s.section);
            m.key = keep(s.key);
            m.type = kModMenuType[static_cast<int>(s.kind)];
            m.min = s.lo;
            m.max = s.hi;
            m.defaultValue = keep(DefaultValue(s.section, s.key));
            out.push_back(m);
        }
        return out;
    }();
    return list;
}

bool LoadPreset(const std::wstring& path, int hero, std::string& message) {
    if (!ValidHero(hero, message)) return false;
    int index = 0;
    std::wstring name;
    std::vector<std::wstring> names;
    if (!Chosen(path, hero, index, name, names)) {
        message = kMsgNone;
        return false;
    }
    const std::wstring section = PresetSection(hero, name);
    if (!SectionExists(path, section.c_str())) {
        message = Format(kMsgNoValues, name);
        return false;
    }
    for (const Setting& s : AllSettings()) {
        if (!s.inPreset || s.hero != hero) continue;
        double d = 0;
        if (!Parse(Raw(path, section.c_str(), PresetKey(s).c_str()), s, d)) Parse(DefaultValue(s.section, s.key), s, d);
        WritePrivateProfileStringW(s.section, s.key, Number(d).c_str(), path.c_str());
    }
    message = Format(kMsgLoaded, name);
    LOG("settings: loaded the body preset [%ls] \"%ls\"", kHero[hero].presetList, name.c_str());
    return true;
}

bool SavePreset(const std::wstring& path, int hero, bool asNew, std::string& message) {
    if (!ValidHero(hero, message)) return false;
    int index = 0;
    std::wstring name;
    std::vector<std::wstring> names;
    const bool any = Chosen(path, hero, index, name, names);
    if (asNew) {
        name = Raw(path, kBodySection, kHero[hero].newNameKey);
        if (name == kMissing || name.empty()) {
            message = kMsgNoName;
            return false;
        }
        if (name[0] == L'#') {
            message = kMsgBadName;
            return false;
        }
        if (name.size() > kMaxPresetChars) {
            message = kMsgLongName;
            return false;
        }
        for (const std::wstring& n : names)
            if (!_wcsicmp(n.c_str(), name.c_str())) {
                message = Format(kMsgExists, n);
                return false;
            }
    } else if (!any) {
        message = kMsgNone;
        return false;
    }
    // The values, as the menu just saved them: "key=value\0...\0\0".
    std::wstring text;
    for (const Setting& s : AllSettings())
        if (s.inPreset && s.hero == hero) text += PresetKey(s) + L"=" + Number(Value(path, s)) + L'\0';
    text += L'\0';
    const std::wstring section = PresetSection(hero, name);
    WritePrivateProfileSectionW(section.c_str(), text.c_str(), path.c_str());
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t note[64];
    std::swprintf(note, 64, kSavedNote, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    WritePrivateProfileStringW(kHero[hero].presetList, name.c_str(), note, path.c_str());  // a new name goes last
    if (asNew) {
        WriteChoice(path, hero, static_cast<int>(names.size()));
        WritePrivateProfileStringW(kBodySection, kHero[hero].newNameKey, L"", path.c_str());
    }
    message = Format(asNew ? kMsgSavedNew : kMsgSavedOver, name);
    LOG("settings: saved the preset [%ls] \"%ls\"%s", kHero[hero].presetList, name.c_str(), asNew ? " (new)" : "");
    return true;
}

bool DeletePreset(const std::wstring& path, int hero, std::string& message) {
    if (!ValidHero(hero, message)) return false;
    int index = 0;
    std::wstring name;
    std::vector<std::wstring> names;
    if (!Chosen(path, hero, index, name, names)) {
        message = kMsgNone;
        return false;
    }
    WritePrivateProfileStringW(kHero[hero].presetList, name.c_str(), nullptr, path.c_str());
    WritePrivateProfileStringW(PresetSection(hero, name).c_str(), nullptr, nullptr, path.c_str());
    const int last = static_cast<int>(names.size()) - 2;  // the list's last place now
    WriteChoice(path, hero, index > last ? (last > 0 ? last : 0) : index);
    message = Format(kMsgDeleted, name);
    LOG("settings: deleted the preset [%ls] \"%ls\"", kHero[hero].presetList, name.c_str());
    return true;
}

int ImportPresets(const std::wstring& path) {
    const std::wstring folder = PresetFolder(path);
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW((folder + L"*" + kPresetFileExt).c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return 0;
    int added = 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const std::wstring fileName = fd.cFileName;
        const size_t ext = wcslen(kPresetFileExt);
        if (fileName.size() <= ext || _wcsicmp(fileName.c_str() + fileName.size() - ext, kPresetFileExt)) continue;  // "*.ini" also finds ".ini~"
        const std::wstring file = folder + fileName;
        WIN32_FILE_ATTRIBUTE_DATA attr;
        if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &attr)) continue;
        const std::wstring stamp = FileStamp(attr);
        const std::wstring seen = Raw(path, kImportedList, fileName.c_str());
        if (seen == stamp) continue;  // read before, unchanged
        const bool update = seen != kMissing;
        const std::wstring heroWord = Raw(file, kFileSection, kFileHeroKey);
        int hero = 0;
        for (int h = 1; h < kHeroCount; ++h)
            if (!_wcsicmp(heroWord.c_str(), kHeroWord[h])) hero = h;
        if (!hero) {
            LOG("settings: preset file %ls: no [Preset] Hero=Kassandra or Hero=Alexios; not added", fileName.c_str());
            continue;
        }
        std::wstring name = Raw(file, kFileSection, kFileNameKey);
        name = CleanName(name == kMissing ? fileName.substr(0, fileName.size() - ext) : name);
        if (name.empty()) {
            LOG("settings: preset file %ls: no usable name; not added", fileName.c_str());
            continue;
        }
        // A new file whose name is taken (by the player's own preset, say) gets "Name (2)"; a file read before that
        // changed (a new version of it) replaces its preset of the same name.
        const std::vector<std::wstring> names = ReadNames(path, kHero[hero].presetList);
        if (!update && HasName(names, name)) {
            const std::wstring base = name;
            for (int k = 2; k <= kMaxSameName && HasName(names, name); ++k) name = base + L" (" + std::to_wstring(k) + L")";
            if (HasName(names, name)) {
                LOG("settings: preset file %ls: \"%ls\" and its numbered names are all taken; not added", fileName.c_str(), base.c_str());
                continue;
            }
        }
        // Its values, each read as the settings are (a value out of range is brought into it; one left out stays out).
        std::wstring text;
        int values = 0;
        for (const Setting& st : AllSettings()) {
            if (!st.inPreset || st.hero != hero) continue;
            double d = 0;
            const std::wstring key = PresetKey(st);
            if (!Parse(Raw(file, kFileSection, key.c_str()), st, d)) continue;
            text += key + L"=" + Number(d) + L'\0';
            ++values;
        }
        text += L'\0';
        const std::wstring section = PresetSection(hero, name);
        WritePrivateProfileSectionW(section.c_str(), text.c_str(), path.c_str());
        wchar_t note[300];
        std::swprintf(note, 300, kImportedNote, fileName.c_str());
        WritePrivateProfileStringW(kHero[hero].presetList, name.c_str(), note, path.c_str());  // a new name goes last
        WritePrivateProfileStringW(kImportedList, fileName.c_str(), stamp.c_str(), path.c_str());
        LOG("settings: body preset file %ls: %ls \"%ls\" for %ls (%d values)", fileName.c_str(), update ? L"updated" : L"added", name.c_str(),
            kHeroWord[hero], values);
        ++added;
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return added;
}

bool ExportPreset(const std::wstring& path, int hero, std::string& message) {
    if (!ValidHero(hero, message)) return false;
    int index = 0;
    std::wstring name;
    std::vector<std::wstring> names;
    if (!Chosen(path, hero, index, name, names)) {
        message = kMsgNone;
        return false;
    }
    const std::wstring section = PresetSection(hero, name);
    std::vector<wchar_t> buf(kSectionBuffer);
    const DWORD n = GetPrivateProfileSectionW(section.c_str(), buf.data(), static_cast<DWORD>(buf.size()), path.c_str());
    if (!n) {
        message = Format(kMsgNoValues, name);
        return false;
    }
    std::wstring text = kFileHeader;
    text += std::wstring(L"[") + kFileSection + L"]\r\n";
    text += std::wstring(kFileHeroKey) + L"=" + kHeroWord[hero] + L"\r\n";
    text += std::wstring(kFileNameKey) + L"=" + name + L"\r\n";
    for (DWORD i = 0; i < n;) {
        const std::wstring line = Trim(buf.data() + i);
        i += static_cast<DWORD>(wcslen(buf.data() + i)) + 1;
        if (!line.empty() && line[0] != L';' && _wcsnicmp(line.c_str(), kOldBodyKey, wcslen(kOldBodyKey))) text += line + L"\r\n";
    }
    const std::wstring folder = PresetFolder(path);
    const std::wstring parent = folder.substr(0, folder.find_last_of(L'\\', folder.size() - 2));
    CreateDirectoryW(parent.c_str(), nullptr);  // plugins\CharacterEditor, then its BodyPresets (either may be there already)
    CreateDirectoryW(folder.c_str(), nullptr);
    // The hero's name first: both heroes may have a "Vanilla", and a player who downloads it sees whose it is.
    const std::wstring fileName = FileNameOf(std::wstring(kHeroWord[hero]) + kFileNamePrefixGap + name) + kPresetFileExt;
    const std::wstring file = folder + fileName;
    HANDLE f = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool ok = f != INVALID_HANDLE_VALUE;
    if (ok) {
        DWORD w = 0;
        const unsigned short bom = 0xFEFF;  // UTF-16 with a BOM, as CharacterEditor.ini (any name's letters survive)
        ok = WriteFile(f, &bom, 2, &w, nullptr) && WriteFile(f, text.c_str(), static_cast<DWORD>(text.size() * sizeof(wchar_t)), &w, nullptr);
        CloseHandle(f);
    }
    if (!ok) {
        message = Format(kMsgExportFailed, fileName);
        LOG("settings: couldn't write the preset file %ls (error %lu)", file.c_str(), GetLastError());
        return false;
    }
    // Ours already: the next start must not add it again as "Name (2)".
    WIN32_FILE_ATTRIBUTE_DATA attr;
    if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &attr))
        WritePrivateProfileStringW(kImportedList, fileName.c_str(), FileStamp(attr).c_str(), path.c_str());
    message = Format(kMsgExported, fileName);
    LOG("settings: exported the preset [%ls] \"%ls\" to %ls", kHero[hero].presetList, name.c_str(), file.c_str());
    return true;
}

}  // namespace bodysettings

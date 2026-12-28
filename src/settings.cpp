#include "settings.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <deque>

#include "log.h"
#include "inifile.h"

namespace {

// The default ini: the one place every default is written down.
// The colours' lines of [Clothes] (they go after the dresses' lines, kColourAfter): the cloth's while colours::kClothOffered, the rest while
// colours::kGearOffered.
constexpr wchar_t kClothIni[] =
    L"; The dress's colour: 0 = default (the heroes' own); n = the n-th name of the list Character Editor writes below\r\n"
    L"; ([ColourShirt]): the game's ready-made sets of colours, then single colours. ShirtColour colours the shirt-skirt\r\n"
    L"; worn without torso armour; a single colour also the dress of armours that can take it (Mercenary Breastplate).\r\n"
    L"; ShirtBrightness ([ColourBright]) only works with a single colour. Nothing in the game's files is changed.\r\n"
    L"ShirtColour=0\r\n"
    L"ShirtBrightness=0\r\n";
constexpr wchar_t kGearIni[] =
    L"; Gear colours: 0 = default (the game's); n = the n-th name of the list Character Editor writes below ([ColourLeather]...).\r\n"
    L"; LeatherColour, MetalColour, Wear: the common armours (Athenian, Spartan...) of every gear slot, at every rarity.\r\n"
    L"; Further parts of the cloth that some dresses have: a colour ([ColourPart]) and a brightness ([ColourBright]) each.\r\n"
    L"; The brightness and these parts do nothing while ShirtColour is one of the ready-made sets.\r\n"
    L"ClothPart2=0\r\n"
    L"ClothPart2Brightness=0\r\n"
    L"ClothPart3=0\r\n"
    L"ClothPart3Brightness=0\r\n"
    L"LeatherColour=0\r\n"
    L"; The brightness of a leather colour that isn't one of the ready-made sets ([ColourBright]).\r\n"
    L"LeatherBrightness=0\r\n"
    L"MetalColour=0\r\n"
    L"Wear=0\r\n";

constexpr wchar_t kColourAfter[] = L"AlexiosJewellery=0\r\n";  // the line of kDefaultIni the colours' lines follow
constexpr wchar_t kDefaultIni[] =
    L"; Character Editor for Assassin's Creed Odyssey (CharacterEditor.asi).\r\n"
    L"; Change these in the game with the ACO Mod Menu (End key), or here with the game closed.\r\n"
    L"\r\n"
    L"[General]\r\n"
    L"; The key that switches between Alexios and Kassandra. Your level, gear, abilities, resources, horse and ship\r\n"
    L"; go with you. NumMinus = the minus key on the number pad; None = no key (the Mod Menu's button still works).\r\n"
    L"; Not F5 or F9 (the game's quick save and quick load) and not End (the Mod Menu).\r\n"
    L"SwitchKey=NumMinus\r\n"
    L"; 1 = show a short message on screen after a switch, or why a switch can't happen right now.\r\n"
    L"ShowMessages=1\r\n"
    L"; How long a message stays on screen, in seconds.\r\n"
    L"MessageSeconds=3\r\n"
    L"; 1 = each save keeps its own skins, looks and dress (stored in plugins\\CharacterEditor\\Saves\\ when the game saves,\r\n"
    L"; put back when it loads that save; a save made before keeps the ones in use); 0 = all saves share them.\r\n"
    L"SavesKeepChoices=1\r\n"
    L"\r\n"
    L"[Skins]\r\n"
    L"; Which look each hero wears: 0 = their own; 1, 2... = that hero's skins, in the order of [AlexiosSkins] or\r\n"
    L"; [KassandraSkins] below (the ACO Mod Menu shows their names). The choice is remembered by name (AlexiosName,\r\n"
    L"; KassandraName), so it stays when skins are added or taken away. The lists are written by Character Editor at each start.\r\n"
    L"Alexios=0\r\n"
    L"Kassandra=0\r\n"
    L"; 1 = the hero's skin wears the gear the hero has equipped (the skin's face, hair and body with your armor);\r\n"
    L"; 0 = the skin's own clothes cover the gear. Skins that can't wear gear (mod skins, Fate of Atlantis skins,\r\n"
    L"; Medusa...) always cover it.\r\n"
    L"AlexiosGear=0\r\n"
    L"KassandraGear=0\r\n"
    L"; 1 = the hero's own look is a custom character, built on the Look page (face, hair, eyes, skin, body, height),\r\n"
    L"; still wearing the hero's gear; 0 = the hero's original look. Only while the hero wears their own look (0 above).\r\n"
    L"AlexiosCustom=0\r\n"
    L"KassandraCustom=0\r\n"
    L"\r\n"
    L"[Look]\r\n"
    L"; The Look page of the ACO Mod Menu: the face, hair, skin and body of the skin the hero in play wears. Written by\r\n"
    L"; Character Editor for that skin (0 = the skin's default; n = the n-th name of [LookHead]... below, which hold the\r\n"
    L"; options that skin can have); each skin's choices are kept in its own [Look: <skin name>] section, by tag name.\r\n"
    L"Head=0\r\n"
    L"HeadVariation=0\r\n"
    L"HairStyle=0\r\n"
    L"HairVariation=0\r\n"
    L"HairColour=0\r\n"
    L"EyeColour=0\r\n"
    L"EyeVariation=0\r\n"
    L"SkinColour=0\r\n"
    L"SkinMarks=0\r\n"
    L"BodyType=0\r\n"
    L"Eyebrows=0\r\n"
    L"Eyeshadow=0\r\n"
    L"Beard=0\r\n"
    L"BeardVariation=0\r\n"
    L"\r\n"
    L"[Clothes]\r\n"
    L"; What each hero wears on the hips and legs: 0 = default, the game's (the shirt-skirt without torso armour; each\r\n"
    L"; torso armour its own skirt); 1 = nothing without torso armour; 2 = nothing, and no skirt with any torso armour;\r\n"
    L"; 3 and on = the dresses of [KassandraDressList] / [AlexiosDressList] below (for Kassandra women's dresses, then torso\r\n"
    L"; armours' skirts and outfits and townsfolk's clothes), worn with every torso armour. The number is the place in that\r\n"
    L"; list (Default = 0); ...DressName is the choice's name, kept by Character Editor: it decides when the list changes.\r\n"
    L"; ShowNsfwDresses: 1 = the lists also have both heroes' two \"none\" choices and Kassandra's dresses that don't cover her\r\n"
    L"; fully or clip through her, marked (NSFW); 0 = they are left out (one that was worn goes back to Default). ...DressVersion: 0 = the\r\n"
    L"; dress's own version for that hero; 1 and on = the dress's versions ([KassandraDressVersions] / [AlexiosDressVersions]:\r\n"
    L"; those of the chosen dress). ...Jewellery: 0 = none\r\n"
    L"; (the game's); 1 and on = the pieces of [KassandraJewelleryList] / [AlexiosJewelleryList], worn under any helmet.\r\n"
    L"; The lists are written by Character Editor at each start. The hero in play wears their own choice; also on skins that\r\n"
    L"; wear gear. Nothing in the game's files is changed.\r\n"
    L"KassandraDress=0\r\n"
    L"KassandraDressVersion=0\r\n"
    L"AlexiosDress=0\r\n"
    L"AlexiosDressVersion=0\r\n"
    L"KassandraJewellery=0\r\n"
    L"AlexiosJewellery=0\r\n"
    L"ShowNsfwDresses=0\r\n"
    L"\r\n"
    L"[Extras]\r\n"
    L"; 1 = the eagle (Ikaros, Phobos) lands on the hero's hand when the hero stands still for a while, as in the game;\r\n"
    L"; 0 = it stays away (useful while customizing the hero or adjusting a camera).\r\n"
    L"EagleLands=1\r\n"
    L"; 1 = while the Mod Menu shows the Look page during play, the camera comes close to the hero's face (turn it round\r\n"
    L"; to see the face); it goes back when the menu closes or shows another page. 0 = the camera stays as it is.\r\n"
    L"LookCloseUp=1\r\n";

enum class Kind { Bool, Float, Key, Whole };
struct Setting {
    const wchar_t* section;
    const wchar_t* key;
    Kind kind;
    double lo, hi;
};
// Every setting (the defaults are in DefaultIni()).
constexpr Setting kSettings[] = {
    {L"General", L"SwitchKey", Kind::Key, 0, 0},
    {L"General", L"ShowMessages", Kind::Bool, 0, 1},
    {L"General", L"MessageSeconds", Kind::Float, 0.5, 15},
    {L"General", L"SavesKeepChoices", Kind::Bool, 0, 1},
    {L"Skins", L"Alexios", Kind::Whole, 0, 999},
    {L"Skins", L"Kassandra", Kind::Whole, 0, 999},
    {L"Skins", L"AlexiosGear", Kind::Bool, 0, 1},
    {L"Skins", L"KassandraGear", Kind::Bool, 0, 1},
    {L"Skins", L"AlexiosCustom", Kind::Bool, 0, 1},
    {L"Skins", L"KassandraCustom", Kind::Bool, 0, 1},
    {L"Look", L"Head", Kind::Whole, 0, 999},
    {L"Look", L"HeadVariation", Kind::Whole, 0, 999},
    {L"Look", L"HairStyle", Kind::Whole, 0, 999},
    {L"Look", L"HairVariation", Kind::Whole, 0, 999},
    {L"Look", L"HairColour", Kind::Whole, 0, 999},
    {L"Look", L"EyeColour", Kind::Whole, 0, 999},
    {L"Look", L"EyeVariation", Kind::Whole, 0, 999},
    {L"Look", L"SkinColour", Kind::Whole, 0, 999},
    {L"Look", L"SkinMarks", Kind::Whole, 0, 999},
    {L"Look", L"BodyType", Kind::Whole, 0, 999},
    {L"Look", L"Height", Kind::Whole, 0, 999},
    {L"Look", L"Eyebrows", Kind::Whole, 0, 999},
    {L"Look", L"Eyeshadow", Kind::Whole, 0, 999},
    {L"Look", L"Beard", Kind::Whole, 0, 999},
    {L"Look", L"BeardVariation", Kind::Whole, 0, 999},
    {L"Clothes", L"KassandraDress", Kind::Whole, 0, 999},
    {L"Clothes", L"KassandraDressVersion", Kind::Whole, 0, 999},
    {L"Clothes", L"AlexiosDress", Kind::Whole, 0, 999},
    {L"Clothes", L"AlexiosDressVersion", Kind::Whole, 0, 999},
    {L"Clothes", L"KassandraJewellery", Kind::Whole, 0, 999},
    {L"Clothes", L"AlexiosJewellery", Kind::Whole, 0, 999},
    {L"Clothes", L"ShowNsfwDresses", Kind::Bool, 0, 1},
    {L"Clothes", L"ShirtColour", Kind::Whole, 0, 999},
    {L"Clothes", L"ShirtBrightness", Kind::Whole, 0, 999},
    {L"Clothes", L"ClothPart2", Kind::Whole, 0, 999},
    {L"Clothes", L"ClothPart2Brightness", Kind::Whole, 0, 999},
    {L"Clothes", L"ClothPart3", Kind::Whole, 0, 999},
    {L"Clothes", L"ClothPart3Brightness", Kind::Whole, 0, 999},
    {L"Clothes", L"LeatherColour", Kind::Whole, 0, 999},
    {L"Clothes", L"LeatherBrightness", Kind::Whole, 0, 999},
    {L"Clothes", L"MetalColour", Kind::Whole, 0, 999},
    {L"Clothes", L"Wear", Kind::Whole, 0, 999},
    {L"Extras", L"EagleLands", Kind::Bool, 0, 1},
    {L"Extras", L"LookCloseUp", Kind::Bool, 0, 1},
};
constexpr wchar_t kSkinSection[] = L"Skins";
constexpr wchar_t kOldSkinListSection[] = L"SkinList";  // 0.2.0's list for both heroes: removed
constexpr const wchar_t* kSkinListSection[3] = {nullptr, L"AlexiosSkins", L"KassandraSkins"};
constexpr wchar_t kOwnLookName[] = L"Own look";
constexpr wchar_t kIniBackupSuffix[] = L".before-utf16";  // CharacterEditor.ini as it was before it was made UTF-16
constexpr wchar_t kIniTempSuffix[] = L".hstmp";
constexpr char kHeadingMark = '#';  // an entry of a hero's list starting with it is a heading (the Mod Menu 1.1.0's)
constexpr const wchar_t* kHeroKey[3] = {nullptr, L"Alexios", L"Kassandra"};
constexpr const wchar_t* kHeroNameKey[3] = {nullptr, L"AlexiosName", L"KassandraName"};
constexpr const wchar_t* kHeroGearKey[3] = {nullptr, L"AlexiosGear", L"KassandraGear"};
constexpr const wchar_t* kHeroCustomKey[3] = {nullptr, L"AlexiosCustom", L"KassandraCustom"};

struct NamedKey {
    const wchar_t* name;
    int vk;
};
// Besides letters, digits, F1-F24 and Num0-Num9 (the first name of a key is the one written back; the same names as
// the ACO Mod Menu's).
const NamedKey kNamedKeys[] = {
    {L"NumMinus", VK_SUBTRACT},   {L"NumPlus", VK_ADD},         {L"NumMultiply", VK_MULTIPLY}, {L"NumDivide", VK_DIVIDE},
    {L"NumDecimal", VK_DECIMAL},  {L"Num-", VK_SUBTRACT},       {L"Num+", VK_ADD},             {L"Num*", VK_MULTIPLY},
    {L"Num/", VK_DIVIDE},         {L"Num.", VK_DECIMAL},        {L"NumpadMinus", VK_SUBTRACT}, {L"NumpadPlus", VK_ADD},
    {L"Numpad-", VK_SUBTRACT},    {L"Numpad+", VK_ADD},         {L"Up", VK_UP},                {L"Down", VK_DOWN},
    {L"Left", VK_LEFT},           {L"Right", VK_RIGHT},         {L"Insert", VK_INSERT},        {L"Delete", VK_DELETE},
    {L"Home", VK_HOME},           {L"End", VK_END},             {L"PageUp", VK_PRIOR},         {L"PageDown", VK_NEXT},
    {L"Tab", VK_TAB},             {L"Enter", VK_RETURN},        {L"Backspace", VK_BACK},       {L"Space", VK_SPACE},
    {L"Shift", VK_SHIFT},         {L"Ctrl", VK_CONTROL},        {L"Alt", VK_MENU},             {L"Mouse4", VK_XBUTTON1},
    {L"Mouse5", VK_XBUTTON2},
};

std::wstring Trim(const std::wstring& s) {
    const size_t a = s.find_first_not_of(L" \t\r\n"), b = s.find_last_not_of(L" \t\r\n");
    return a == std::wstring::npos ? L"" : s.substr(a, b - a + 1);
}

std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// The default ini: kDefaultIni, with the colours' lines the page offers.
std::wstring DefaultIni() {
    std::wstring text = kDefaultIni;
    const std::wstring colourLines = std::wstring(colours::kClothOffered ? kClothIni : L"") + (colours::kGearOffered ? kGearIni : L"");
    text.insert(text.find(kColourAfter) + wcslen(kColourAfter), colourLines);
    return text;
}

// A value of the default ini ("" = none).
std::wstring DefaultValue(const wchar_t* section, const wchar_t* key) {
    const std::wstring text = DefaultIni();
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
        if (in && eq != std::wstring::npos && !_wcsicmp(Trim(line.substr(0, eq)).c_str(), key)) return Trim(line.substr(eq + 1));
    }
    return L"";
}

constexpr wchar_t kMissing[] = L"\x1";
std::wstring Raw(const std::wstring& path, const wchar_t* section, const wchar_t* key) {
    wchar_t buf[512];
    GetPrivateProfileStringW(section, key, kMissing, buf, 512, path.c_str());
    return Trim(buf);
}

int ParseKey(const std::wstring& raw) {
    std::wstring s;
    for (wchar_t c : raw)
        if (c != L' ') s += static_cast<wchar_t>(towupper(c));
    if (s.empty() || s == L"NONE") return 0;
    for (const NamedKey& k : kNamedKeys)
        if (_wcsicmp(s.c_str(), k.name) == 0) return k.vk;
    if (s.size() == 4 && s.rfind(L"NUM", 0) == 0 && iswdigit(s[3])) return VK_NUMPAD0 + (s[3] - L'0');
    if (s.size() == 1 && ((s[0] >= L'A' && s[0] <= L'Z') || (s[0] >= L'0' && s[0] <= L'9'))) return s[0];
    if (s.size() >= 2 && s[0] == L'F') {
        const int n = _wtoi(s.c_str() + 1);
        if (n >= 1 && n <= 24) return VK_F1 + n - 1;
    }
    if (s.rfind(L"0X", 0) == 0) {  // how an older Mod Menu writes a key it has no name for
        const int v = static_cast<int>(std::wcstol(s.c_str() + 2, nullptr, 16));
        if (v > 0 && v < 256) return v;
    }
    return -1;  // not a key name
}

// One setting's value: the file's, else (missing or not valid) the default's.
double Value(const std::wstring& path, const Setting& s) {
    for (int pass = 0; pass < 2; ++pass) {
        const std::wstring raw = pass == 0 ? Raw(path, s.section, s.key) : DefaultValue(s.section, s.key);
        if (raw == kMissing) continue;
        if (s.kind == Kind::Key) {
            const int vk = ParseKey(raw);
            if (vk >= 0) return vk;
        } else {
            wchar_t* end = nullptr;
            double d = std::wcstod(raw.c_str(), &end);
            if (end != raw.c_str()) {
                if (d < s.lo) d = s.lo;
                if (d > s.hi) d = s.hi;
                return d;
            }
        }
        if (pass == 0) LOG("settings: [%ls] %ls=%ls is not valid; using the default", s.section, s.key, raw.c_str());
    }
    return 0;
}

}  // namespace

namespace settings {

std::string KeyName(int vk) {
    if (!vk) return "None";
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, static_cast<char>(vk));
    if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return "Num" + std::to_string(vk - VK_NUMPAD0);
    for (const NamedKey& k : kNamedKeys)
        if (k.vk == vk) return Utf8(k.name);
    char hex[8];
    std::snprintf(hex, sizeof hex, "0x%02X", vk);
    return hex;
}

// Whether a setting is in use: the Clothes page's colours only while the page offers them (else neither added nor read).
bool InUse(const Setting& s) {
    if (_wcsicmp(s.section, L"Clothes") || wcsstr(s.key, L"Dress") || wcsstr(s.key, L"Jewellery")) return true;
    const bool cloth = !_wcsicmp(s.key, L"ShirtColour") || !_wcsicmp(s.key, L"ShirtBrightness");
    return cloth ? colours::kClothOffered : colours::kGearOffered;
}

// The ini as UTF-16 with a BOM, the form Windows' ini functions keep any name in (a skin's name in Greek, say): an ini
// saved in another form (UTF-8, the system's code page: a text editor's choice) is turned into it, every line as it
// was, the file before kept next to it. False = left as it is (logged).
static bool MakeUtf16(const std::wstring& path) {
    FILE* in = _wfopen(path.c_str(), L"rb");
    if (!in) return false;
    std::string bytes;
    char buf[1 << 14];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, in)) > 0;) bytes.append(buf, n);
    std::fclose(in);
    const auto* u = reinterpret_cast<const unsigned char*>(bytes.data());
    if (bytes.size() >= 2 && u[0] == 0xFF && u[1] == 0xFE) return true;  // UTF-16 already
    std::wstring text;
    const char* form = nullptr;
    if (bytes.size() >= 2 && u[0] == 0xFE && u[1] == 0xFF) {  // UTF-16, big-endian
        form = "UTF-16 big-endian";
        for (size_t i = 2; i + 1 < bytes.size(); i += 2) text += static_cast<wchar_t>(u[i] << 8 | u[i + 1]);
    } else {
        size_t from = 0;
        if (bytes.size() >= 3 && u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) from = 3;
        const char* p = bytes.data() + from;
        const int n = static_cast<int>(bytes.size() - from);
        int w = n ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, n, nullptr, 0) : 0;
        UINT cp = CP_UTF8;
        form = from ? "UTF-8 with a BOM" : "UTF-8";
        if (n && w <= 0) {  // not UTF-8: the system's code page
            cp = CP_ACP;
            form = "the system's code page";
            w = MultiByteToWideChar(cp, 0, p, n, nullptr, 0);
        }
        if (n && w <= 0) {
            LOG("settings: %ls could not be read as text to make it UTF-16: left as it is", path.c_str());
            return false;
        }
        text.resize(static_cast<size_t>(w));
        if (n) MultiByteToWideChar(cp, cp == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0, p, n, text.data(), w);
    }
    const std::wstring backup = path + kIniBackupSuffix, tmp = path + kIniTempSuffix;
    if (!CopyFileW(path.c_str(), backup.c_str(), FALSE)) {
        LOG("settings: %ls is %s, not UTF-16, but no copy of it could be kept (Windows error %lu): left as it is", path.c_str(), form, GetLastError());
        return false;
    }
    FILE* out = _wfopen(tmp.c_str(), L"wb");
    bool ok = out != nullptr;
    if (out) {
        const unsigned short bom = 0xFEFF;
        ok = std::fwrite(&bom, 2, 1, out) == 1 && (text.empty() || std::fwrite(text.data(), sizeof(wchar_t), text.size(), out) == text.size());
        ok = std::fclose(out) == 0 && ok;
    }
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        LOG("settings: %ls is %s, not UTF-16, and could not be made UTF-16 (Windows error %lu): left as it is", path.c_str(), form, GetLastError());
        return false;
    }
    LOG("settings: %ls was %s: made UTF-16, every line kept (the file before: %ls)", path.c_str(), form, backup.c_str());
    return true;
}

Settings Load(const std::wstring& path) {
    // First start: the default file, UTF-16 with a BOM (CREATE_NEW never replaces a file the player has).
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD n = 0;
        const unsigned short bom = 0xFEFF;
        WriteFile(f, &bom, 2, &n, nullptr);
        const std::wstring text = DefaultIni();
        WriteFile(f, text.c_str(), static_cast<DWORD>(text.size() * sizeof(wchar_t)), &n, nullptr);
        CloseHandle(f);
        LOG("settings: wrote a new CharacterEditor.ini with the defaults");
    } else {
        MakeUtf16(path);
        // A 0.5.0 test build's one Dress for both heroes (never released): becomes each hero's.
        const std::wstring old = Raw(path, L"Clothes", L"Dress");
        if (old != kMissing && Raw(path, L"Clothes", L"KassandraDress") == kMissing) {
            WritePrivateProfileStringW(L"Clothes", L"KassandraDress", old.c_str(), path.c_str());
            WritePrivateProfileStringW(L"Clothes", L"AlexiosDress", old.c_str(), path.c_str());
            WritePrivateProfileStringW(L"Clothes", L"Dress", nullptr, path.c_str());
            LOG("settings: [Clothes] Dress=%ls became KassandraDress and AlexiosDress", old.c_str());
        }
        // An older file: add the settings it lacks, with their defaults.
        for (const Setting& s : kSettings)
            if (InUse(s) && Raw(path, s.section, s.key) == kMissing) {
                WritePrivateProfileStringW(s.section, s.key, DefaultValue(s.section, s.key).c_str(), path.c_str());
                LOG("settings: added [%ls] %ls", s.section, s.key);
            }
    }
    Settings c;
    for (const Setting& s : kSettings) {
        if (!InUse(s)) continue;
        const double v = Value(path, s);
        if (!_wcsicmp(s.key, L"SwitchKey")) c.switchKey = static_cast<int>(v);
        else if (!_wcsicmp(s.key, L"ShowMessages")) c.showMessages = v != 0;
        else if (!_wcsicmp(s.key, L"SavesKeepChoices")) c.savesKeepChoices = v != 0;
        else if (!_wcsicmp(s.key, L"MessageSeconds")) c.messageSeconds = static_cast<float>(v);
        else if (!_wcsicmp(s.key, L"ShowNsfwDresses")) c.showNsfwDresses = v != 0;
        else if (!_wcsicmp(s.key, L"KassandraDress")) c.kassandraDress.dress = static_cast<int>(v);
        else if (!_wcsicmp(s.key, L"KassandraDressVersion")) c.kassandraDress.version = static_cast<int>(v);
        else if (!_wcsicmp(s.key, L"AlexiosDress")) c.alexiosDress.dress = static_cast<int>(v);
        else if (!_wcsicmp(s.key, L"AlexiosDressVersion")) c.alexiosDress.version = static_cast<int>(v);
        else if (!_wcsicmp(s.key, L"KassandraJewellery")) c.kassandraDress.jewel = static_cast<int>(v);
        else if (!_wcsicmp(s.key, L"AlexiosJewellery")) c.alexiosDress.jewel = static_cast<int>(v);
        else if (!_wcsicmp(s.section, L"Clothes") && !_wcsicmp(s.key, L"ShirtColour")) c.colours.shirt = static_cast<int>(v);
        else if (!_wcsicmp(s.key, L"ShirtBrightness")) c.colours.bright[0] = static_cast<int>(v);
        else if (!_wcsicmp(s.key, L"ClothPart2")) c.colours.part[1] = static_cast<int>(v);
        else if (!_wcsicmp(s.key, L"ClothPart2Brightness")) c.colours.bright[1] = static_cast<int>(v);
        else if (!_wcsicmp(s.key, L"ClothPart3")) c.colours.part[2] = static_cast<int>(v);
        else if (!_wcsicmp(s.key, L"ClothPart3Brightness")) c.colours.bright[2] = static_cast<int>(v);
        else if (!_wcsicmp(s.section, L"Clothes") && !_wcsicmp(s.key, L"LeatherColour")) c.colours.leather = static_cast<int>(v);
        else if (!_wcsicmp(s.key, L"LeatherBrightness")) c.colours.leatherBright = static_cast<int>(v);
        else if (!_wcsicmp(s.section, L"Clothes") && !_wcsicmp(s.key, L"MetalColour")) c.colours.metal = static_cast<int>(v);
        else if (!_wcsicmp(s.section, L"Clothes") && !_wcsicmp(s.key, L"Wear")) c.colours.wear = static_cast<int>(v);
        else if (!_wcsicmp(s.key, L"EagleLands")) c.eagleLands = v != 0;
        else if (!_wcsicmp(s.key, L"LookCloseUp")) c.lookCloseUp = v != 0;
        else if (!_wcsicmp(s.section, kSkinSection)) {
            for (int h = 1; h <= 2; ++h)
                if (!_wcsicmp(s.key, kHeroKey[h])) c.skin[h] = static_cast<int>(v);
                else if (!_wcsicmp(s.key, kHeroGearKey[h])) c.gear[h] = v != 0;
                else if (!_wcsicmp(s.key, kHeroCustomKey[h])) c.custom[h] = v != 0;
        }
    }
    return c;
}

void SyncSkins(const std::wstring& path, const std::vector<std::string> (&heroNames)[3], bool nameWins, Settings& c) {
    WritePrivateProfileStringW(kOldSkinListSection, nullptr, nullptr, path.c_str());
    for (int h = 1; h <= 2; ++h) {
        // [AlexiosSkins] / [KassandraSkins]: "Own look" first (choice 0), then the hero's skins; the value is only for
        // the reader.
        std::vector<std::string> names;  // the skins (choice n = names[n - 1]); headings are written, numbered by nothing
        std::wstring list = std::wstring(kOwnLookName) + L"=0";
        list.push_back(L'\0');
        for (const std::string& line : heroNames[h]) {
            if (!line.empty() && line[0] == kHeadingMark) {
                list += Wide(line);
            } else {
                names.push_back(line);
                list += Wide(line) + L"=" + std::to_wstring(names.size());
            }
            list.push_back(L'\0');
        }
        list.push_back(L'\0');
        WriteList(kSkinListSection[h], list.c_str(), path.c_str());
        const int count = static_cast<int>(names.size());
        const size_t markLen = std::strlen(kNoGearMark);
        for (std::string& n : names)  // the names to remember: without the mark
            if (n.size() > markLen && !n.compare(n.size() - markLen, markLen, kNoGearMark)) n.resize(n.size() - markLen);
        const std::wstring raw = Raw(path, kSkinSection, kHeroNameKey[h]);
        const std::string remembered = raw == kMissing ? std::string() : Utf8(raw);
        int choice = c.skin[h] >= 0 && c.skin[h] <= count ? c.skin[h] : 0;
        if (nameWins && raw != kMissing) {
            choice = 0;  // the own look, or the remembered skin if it is still installed
            for (int i = 0; i < count; ++i)
                if (!_stricmp(names[i].c_str(), remembered.c_str())) choice = i + 1;
            if (!remembered.empty() && !choice) LOG("settings: %ls's skin \"%s\" is not installed any more: the own look", kHeroKey[h], remembered.c_str());
        }
        const std::string name = choice ? names[choice - 1] : std::string();
        if (choice != c.skin[h] || raw == kMissing || name != remembered) {
            WritePrivateProfileStringW(kSkinSection, kHeroKey[h], std::to_wstring(choice).c_str(), path.c_str());
            WritePrivateProfileStringW(kSkinSection, kHeroNameKey[h], Wide(name).c_str(), path.c_str());
        }
        c.skin[h] = choice;
    }
}

void SetSkin(const std::wstring& path, int hero, int choice, const std::string& name) {
    if (hero < 1 || hero > 2) return;
    WritePrivateProfileStringW(kSkinSection, kHeroKey[hero], std::to_wstring(choice).c_str(), path.c_str());
    WritePrivateProfileStringW(kSkinSection, kHeroNameKey[hero], Wide(name).c_str(), path.c_str());
}

const std::vector<ModMenuSetting>& Describe() {
    static std::deque<std::string> strings;  // the UTF-8 copies the list points into (a deque never moves them)
    static const std::vector<ModMenuSetting> list = [] {
        std::vector<ModMenuSetting> out;
        auto keep = [](const std::wstring& w) {
            strings.push_back(Utf8(w));
            return strings.back().c_str();
        };
        for (const Setting& s : kSettings) {
            ModMenuSetting m{};
            m.section = keep(s.section);
            m.key = keep(s.key);
            m.type = s.kind == Kind::Bool ? MODMENU_BOOL : s.kind == Kind::Float ? MODMENU_NUMBER : s.kind == Kind::Whole ? MODMENU_WHOLE : MODMENU_KEY;
            m.min = s.lo;
            m.max = s.hi;
            m.defaultValue = keep(DefaultValue(s.section, s.key));
            out.push_back(m);
        }
        return out;
    }();
    return list;
}

}  // namespace settings

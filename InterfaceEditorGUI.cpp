// =============================================================================
//  InterfaceEditorGUI.cpp
//  Menu ImGui in-game untuk mengedit InterfaceEditor.ini tanpa relog/restart.
//
//  Cara kerja:
//    1. Baca InterfaceEditor.ini -> tampilkan sebagai slider / color picker.
//    2. Saat "Terapkan": tulis balik ke INI, lalu FreeLibrary + LoadLibrary
//       InterfaceEditor.asi supaya plugin aslinya membaca ulang INI.
//
//  Build : Visual Studio, target x86 (Win32), DLL, /MT. Ganti ekstensi hasil
//          build dari .dll ke .asi  (mis. InterfaceEditorGUI.asi).
//  Butuh : Dear ImGui (>= 1.84) + imgui_impl_dx9 + imgui_impl_win32.
//  Tombol: F9  buka/tutup menu (ubah TOGGLE_KEY di bawah).
// =============================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d9.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "imgui.h"
#include "imgui_impl_dx9.h"
#include "imgui_impl_win32.h"

#pragma comment(lib, "d3d9.lib")
#pragma warning(disable : 4996)

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

#define TOGGLE_KEY VK_F9
static const char* kOrigAsi = "InterfaceEditor.asi";
static const char* kIniName = "InterfaceEditor.ini";

// -----------------------------------------------------------------------------
//  Model INI
// -----------------------------------------------------------------------------
struct Entry { std::string section, key, value, disk; };

static std::vector<Entry>                       g_entries;
static std::unordered_map<std::string, size_t>  g_index;
static std::unordered_map<std::string, std::string> g_initial;   // nilai saat game start
static std::unordered_set<std::string>          g_known;         // key yang punya widget khusus
static std::string g_iniPath, g_asiPath, g_status;
static bool g_open = false, g_pendingApply = false, g_autoApply = false, g_changed = false;

static std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) ++a;
    while (b > a && isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}
static bool FileExists(const std::string& p) {
    DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static std::string DirOf(const std::string& p) {
    size_t i = p.find_last_of("\\/");
    return i == std::string::npos ? std::string() : p.substr(0, i + 1);
}
static bool ReadAll(const std::string& p, std::string& out) {
    FILE* f = fopen(p.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    out.resize(n > 0 ? (size_t)n : 0);
    if (n > 0) fread(&out[0], 1, (size_t)n, f);
    fclose(f);
    return true;
}
static void SetStatus(const std::string& msg) {
    SYSTEMTIME t; GetLocalTime(&t);
    char b[16]; snprintf(b, sizeof b, "[%02d:%02d:%02d] ", t.wHour, t.wMinute, t.wSecond);
    g_status = b + msg;
}

static Entry* Find(const std::string& k) {
    auto it = g_index.find(k);
    return it == g_index.end() ? nullptr : &g_entries[it->second];
}
static bool Has(const std::string& k) { return Find(k) != nullptr; }
static int GetI(const std::string& k, int d = 0) { Entry* e = Find(k); return e ? atoi(e->value.c_str()) : d; }
static void SetI(const std::string& k, int v) { if (Entry* e = Find(k)) e->value = std::to_string(v); }
static DWORD GetARGB(const std::string& k) {
    Entry* e = Find(k);
    if (!e || e->value.size() < 2) return 0xFFFFFFFFu;
    return (DWORD)strtoul(e->value.c_str() + 1, nullptr, 16);
}
static void SetARGB(const std::string& k, DWORD c) {
    if (Entry* e = Find(k)) { char b[16]; snprintf(b, sizeof b, "$%08X", c); e->value = b; }
}
static bool IsColorValue(const std::string& v) { return v.size() == 9 && v[0] == '$'; }
static bool IsIntValue(const std::string& v) {
    if (v.empty()) return false;
    size_t i = (v[0] == '-') ? 1 : 0;
    if (i >= v.size()) return false;
    for (; i < v.size(); ++i) if (!isdigit((unsigned char)v[i])) return false;
    return true;
}

static void ResolvePaths() {
    char buf[MAX_PATH];
    std::vector<std::string> dirs;
    if (HMODULE h = GetModuleHandleA(kOrigAsi)) { GetModuleFileNameA(h, buf, MAX_PATH); dirs.push_back(DirOf(buf)); }
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)&ResolvePaths, &self);
    GetModuleFileNameA(self, buf, MAX_PATH); dirs.push_back(DirOf(buf));
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string exe = DirOf(buf);
    dirs.push_back(exe); dirs.push_back(exe + "scripts\\");

    g_iniPath.clear(); g_asiPath.clear();
    for (auto& d : dirs) if (FileExists(d + kIniName)) { g_iniPath = d + kIniName; break; }
    for (auto& d : dirs) if (FileExists(d + kOrigAsi)) { g_asiPath = d + kOrigAsi; break; }
    if (g_iniPath.empty()) g_iniPath = dirs.front() + kIniName;
}

static bool LoadIni(bool first) {
    std::string txt;
    if (!ReadAll(g_iniPath, txt)) return false;
    g_entries.clear(); g_index.clear();
    std::string section;
    size_t pos = 0;
    while (pos < txt.size()) {
        size_t nl = txt.find('\n', pos);
        if (nl == std::string::npos) nl = txt.size();
        std::string line = Trim(txt.substr(pos, nl - pos));
        pos = nl + 1;
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[') { size_t e = line.find(']'); if (e != std::string::npos) section = line.substr(1, e - 1); continue; }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        Entry e;
        e.section = section; e.key = Trim(line.substr(0, eq)); e.value = Trim(line.substr(eq + 1)); e.disk = e.value;
        if (!g_index.count(e.key)) { g_index[e.key] = g_entries.size(); g_entries.push_back(e); }
    }
    if (first) for (auto& e : g_entries) g_initial[e.key] = e.value;
    return true;
}

// Tulis ulang INI, hanya mengganti nilai; format/komentar/CRLF tetap utuh.
static bool SaveIni() {
    std::string txt;
    if (!ReadAll(g_iniPath, txt)) return false;
    std::string bak = g_iniPath + ".bak";
    if (!FileExists(bak)) CopyFileA(g_iniPath.c_str(), bak.c_str(), TRUE);

    std::string out; out.reserve(txt.size() + 256);
    size_t pos = 0;
    while (pos < txt.size()) {
        size_t nl = txt.find('\n', pos);
        bool hasNl = nl != std::string::npos;
        if (!hasNl) nl = txt.size();
        std::string raw = txt.substr(pos, nl - pos);
        pos = hasNl ? nl + 1 : nl;
        bool cr = !raw.empty() && raw.back() == '\r';
        if (cr) raw.pop_back();
        std::string t = Trim(raw);
        if (!t.empty() && t[0] != ';' && t[0] != '[') {
            size_t eq = raw.find('=');
            if (eq != std::string::npos) {
                auto it = g_index.find(Trim(raw.substr(0, eq)));
                if (it != g_index.end()) raw = raw.substr(0, eq + 1) + g_entries[it->second].value;
            }
        }
        out += raw; if (cr) out += '\r'; if (hasNl) out += '\n';
    }
    std::string tmp = g_iniPath + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    fwrite(out.data(), 1, out.size(), f);
    fclose(f);
    if (!MoveFileExA(tmp.c_str(), g_iniPath.c_str(), MOVEFILE_REPLACE_EXISTING)) return false;
    for (auto& e : g_entries) e.disk = e.value;
    return true;
}
static bool IsDirty() { for (auto& e : g_entries) if (e.value != e.disk) return true; return false; }

// -----------------------------------------------------------------------------
//  Definisi tab
// -----------------------------------------------------------------------------
struct IntItem { const char* label; const char* key; int mn, mx; };
struct ColItem { const char* label; const char* key; };
struct FmtItem { const char* label; const char* key; int specs; int sa, sb; };

static const ColItem kColors[] = {
    {"Health bar", "HealthBar.Color"},        {"Uang", "Money.Color"},
    {"Bintang wanted", "WantedStars.Color"},  {"Font SA", "Fonts.SA.Color"},
    {"Font GTA3", "Fonts.GTA3.Color"},        {"Background menu", "Fonts.MenuBackGround.Color"},
};
static const IntItem kBars[] = {
    {"Health X", "HealthBar.X", -1000, 2000}, {"Health Y", "HealthBar.Y", -1000, 2000},
    {"Armour X", "ArmourBar.X", -1000, 2000}, {"Armour Y", "ArmourBar.Y", -1000, 2000},
    {"Breath X", "BreathBar.X", -1000, 2000}, {"Breath Y", "BreathBar.Y", -1000, 2000},
};
static const IntItem kMoneyClock[] = {
    {"Uang X", "Money.X", -1000, 2000}, {"Uang Y", "Money.Y", -1000, 2000},
    {"Jam X", "Clock.X", -1000, 2000},  {"Jam Y", "Clock.Y", -1000, 2000},
};
static const IntItem kWeapon[] = {
    {"Ikon senjata X", "Weapon.Icon.X", -1000, 2000},      {"Ikon senjata Y", "Weapon.Icon.Y", -1000, 2000},
    {"Teks amunisi X", "Weapon.Ammo.Text.X", -1000, 2000}, {"Teks amunisi Y", "Weapon.Ammo.Text.Y", -1000, 2000},
};
static const IntItem kStars[] = {
    {"Bintang X", "WantedStars.X", -1000, 2000},           {"Bintang Y (terisi)", "WantedStars.Y-Fill", -1000, 2000},
    {"Bintang Y (kosong)", "WantedStars.Y-Empty", -1000, 2000},
    {"Jarak antar bintang", "WantedStars.DistanceBetweenStars", 0, 200},
};
static const IntItem kTexts[] = {
    {"Nama mobil X", "CarName.X", -1000, 2000}, {"Nama mobil Y", "CarName.Y", -1000, 2000},
    {"Nama zona X", "ZoneName.X", -1000, 2000}, {"Nama zona Y", "ZoneName.Y", -1000, 2000},
};
static const FmtItem kFmts[] = {
    {"Uang (positif)", "Money.Format.Positive", 1, 12345, 0},
    {"Uang (negatif)", "Money.Format.Negative", 1, 1234, 0},
    {"Jam", "Clock.Format", 2, 9, 5},
    {"Amunisi (1 magazen)", "Weapon.Ammo.Text.Format.OneCartridge", 1, 30, 0},
    {"Amunisi (banyak magazen)", "Weapon.Ammo.Text.Format.ManyCartridges", 2, 30, 90},
};
static const char* kRadarParts[] = {"Radar.Main", "Radar.RingPlane", "Radar.Ring.Part1",
                                    "Radar.Ring.Part2", "Radar.Ring.Part3", "Radar.Ring.Part4"};
static const char* kRadarZ[]     = {"Radar.ZPosBar.Bar", "Radar.ZPosBar.BackTexture"};
static const char* kRadarSuffix[] = {".X", ".Y", ".X-Scale", ".Y-Scale"};
static const char* kRgbaPrefix[] = {"Radar.RingPlane.Color", "Radar.ZPosBar.Bar.Color", "Radar.ZPosBar.BackTexture.Color",
                                    "Radar.Ring.Part1.Color", "Radar.Ring.Part2.Color", "Radar.Ring.Part3.Color",
                                    "Radar.Ring.Part4.Color", "Clock.BackGround.Color"};
static const char* kRgbaSuffix[] = {".Red", ".Green", ".Blue", ".Alpha"};

template <class T, size_t N> static constexpr size_t Len(const T (&)[N]) { return N; }

static void BuildKnown() {
    for (auto& c : kColors) g_known.insert(c.key);
    for (auto& i : kBars) g_known.insert(i.key);
    for (auto& i : kMoneyClock) g_known.insert(i.key);
    for (auto& i : kWeapon) g_known.insert(i.key);
    for (auto& i : kStars) g_known.insert(i.key);
    for (auto& i : kTexts) g_known.insert(i.key);
    for (auto& f : kFmts) g_known.insert(f.key);
    for (auto p : kRadarParts) for (auto s : kRadarSuffix) g_known.insert(std::string(p) + s);
    for (auto p : kRadarZ) for (auto s : kRadarSuffix) g_known.insert(std::string(p) + s);
    for (auto p : kRgbaPrefix) for (auto s : kRgbaSuffix) g_known.insert(std::string(p) + s);
}

// Format printf harus persis N spesifier bertipe %d / %i -> cegah crash karena format salah.
static bool ValidFmt(const std::string& s, int expected) {
    int n = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '%') continue;
        if (++i >= s.size()) return false;
        if (s[i] == '%') continue;
        while (i < s.size() && strchr("-+ #0", s[i])) ++i;
        while (i < s.size() && isdigit((unsigned char)s[i])) ++i;
        if (i >= s.size() || (s[i] != 'd' && s[i] != 'i')) return false;
        ++n;
    }
    return n == expected;
}
static int CountFmtErrors() {
    int n = 0;
    for (auto& f : kFmts) if (Entry* e = Find(f.key)) if (!ValidFmt(e->value, f.specs)) ++n;
    return n;
}

// -----------------------------------------------------------------------------
//  Widget
// -----------------------------------------------------------------------------
static int C255(float v) { int i = (int)(v * 255.f + .5f); return i < 0 ? 0 : (i > 255 ? 255 : i); }

static void WInt(const char* label, const std::string& key, int mn, int mx) {
    if (!Has(key)) return;
    ImGui::PushID(key.c_str());
    int v = GetI(key);
    if (ImGui::DragInt(label, &v, 0.5f, mn, mx)) { SetI(key, v); g_changed = true; }
    ImGui::PopID();
}
static void WItems(const IntItem* it, size_t n) {
    for (size_t i = 0; i < n; ++i) WInt(it[i].label, it[i].key, it[i].mn, it[i].mx);
}
static void WColorARGB(const char* label, const std::string& key) {
    if (!Has(key)) return;
    ImGui::PushID(key.c_str());
    DWORD c = GetARGB(key);
    float f[4] = {((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, ((c >> 24) & 255) / 255.f};
    if (ImGui::ColorEdit4(label, f, ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_Uint8)) {
        SetARGB(key, ((DWORD)C255(f[3]) << 24) | ((DWORD)C255(f[0]) << 16) | ((DWORD)C255(f[1]) << 8) | (DWORD)C255(f[2]));
        g_changed = true;
    }
    ImGui::PopID();
}
// Warna dari key terpisah: prefix.Red/.Green/.Blue (+ .Alpha opsional). Alpha-saja -> slider.
static void WRGBA(const char* label, const std::string& prefix) {
    std::string kr = prefix + ".Red", kg = prefix + ".Green", kb = prefix + ".Blue", ka = prefix + ".Alpha";
    bool rgb = Has(kr) && Has(kg) && Has(kb), a = Has(ka);
    ImGui::PushID(prefix.c_str());
    if (rgb) {
        float f[4] = {GetI(kr) / 255.f, GetI(kg) / 255.f, GetI(kb) / 255.f, a ? GetI(ka) / 255.f : 1.f};
        ImGuiColorEditFlags fl = ImGuiColorEditFlags_Uint8 | (a ? ImGuiColorEditFlags_AlphaBar : ImGuiColorEditFlags_NoAlpha);
        if (ImGui::ColorEdit4(label, f, fl)) {
            SetI(kr, C255(f[0])); SetI(kg, C255(f[1])); SetI(kb, C255(f[2]));
            if (a) SetI(ka, C255(f[3]));
            g_changed = true;
        }
    } else if (a) {
        int v = GetI(ka);
        if (ImGui::SliderInt(label, &v, 0, 255)) { SetI(ka, v); g_changed = true; }
    }
    ImGui::PopID();
}
static void WFmt(const FmtItem& f) {
    Entry* e = Find(f.key);
    if (!e) return;
    ImGui::PushID(f.key);
    char buf[32]; strncpy(buf, e->value.c_str(), sizeof buf - 1); buf[sizeof buf - 1] = 0;
    if (ImGui::InputText(f.label, buf, sizeof buf)) { e->value = buf; g_changed = true; }
    if (!ValidFmt(e->value, f.specs)) {
        ImGui::TextColored(ImVec4(1, .35f, .35f, 1), "Tidak valid: harus tepat %d spesifier %%d (mis. %%02d)", f.specs);
    } else {
        char pv[96];
        snprintf(pv, sizeof pv, e->value.c_str(), f.sa, f.sb);
        ImGui::TextDisabled("Preview: %s", pv);
    }
    ImGui::PopID();
}

// Radar: semua bagian digerakkan bersamaan. Ring.Part3 dirotasi -> skala X/Y tertukar (sesuai INI asli).
static void SetAllRadar(int what, int v) {
    for (size_t i = 0; i < Len(kRadarParts); ++i) {
        std::string p = kRadarParts[i], k;
        bool rot = (i == 4);
        switch (what) {
            case 0: k = p + ".X"; break;
            case 1: k = p + ".Y"; break;
            case 2: k = p + (rot ? ".Y-Scale" : ".X-Scale"); break;
            default: k = p + (rot ? ".X-Scale" : ".Y-Scale"); break;
        }
        SetI(k, v);
    }
    if (what <= 1) for (auto z : kRadarZ) SetI(std::string(z) + (what == 0 ? ".X" : ".Y"), v);
}
static void TabRadar() {
    ImGui::TextDisabled("Geser semua bagian radar sekaligus:");
    int x = GetI("Radar.Main.X"), y = GetI("Radar.Main.Y"), w = GetI("Radar.Main.X-Scale"), h = GetI("Radar.Main.Y-Scale");
    if (ImGui::DragInt("Posisi X", &x, 0.5f, -1000, 2000)) { SetAllRadar(0, x); g_changed = true; }
    if (ImGui::DragInt("Posisi Y", &y, 0.5f, -1000, 2000)) { SetAllRadar(1, y); g_changed = true; }
    if (ImGui::DragInt("Lebar", &w, 0.5f, 1, 500))         { SetAllRadar(2, w); g_changed = true; }
    if (ImGui::DragInt("Tinggi", &h, 0.5f, 1, 500))        { SetAllRadar(3, h); g_changed = true; }

    ImGui::Separator();
    WRGBA("Ring plane", "Radar.RingPlane.Color");
    WRGBA("Z-pos bar", "Radar.ZPosBar.Bar.Color");
    WRGBA("Z-pos background", "Radar.ZPosBar.BackTexture.Color");
    for (int i = 1; i <= 4; ++i) {
        char lbl[32]; snprintf(lbl, sizeof lbl, "Ring part %d alpha", i);
        WRGBA(lbl, "Radar.Ring.Part" + std::to_string(i) + ".Color");
    }
    if (ImGui::CollapsingHeader("Per bagian (lanjutan)")) {
        auto draw = [](const char* p) {
            for (auto s : kRadarSuffix) {
                std::string k = std::string(p) + s;
                WInt(k.c_str(), k, -1000, 2000);
            }
        };
        for (auto p : kRadarParts) draw(p);
        for (auto p : kRadarZ) draw(p);
    }
}

static void DrawUI() {
    ImGui::SetNextWindowSize(ImVec2(540, 580), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Interface Editor", &g_open)) { ImGui::End(); return; }
    g_changed = false;
    ImGui::PushItemWidth(-190);
    ImGui::TextDisabled("%s", g_iniPath.c_str());

    if (g_entries.empty()) {
        ImGui::TextColored(ImVec4(1, .4f, .4f, 1), "InterfaceEditor.ini tidak ditemukan / kosong.");
        if (ImGui::Button("Coba muat ulang")) { ResolvePaths(); LoadIni(true); }
        ImGui::PopItemWidth(); ImGui::End(); return;
    }

    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("Warna")) {
            for (auto& c : kColors) WColorARGB(c.label, c.key);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("HUD")) {
            ImGui::TextDisabled("Bar");        WItems(kBars, Len(kBars));
            ImGui::TextDisabled("Uang & jam"); WItems(kMoneyClock, Len(kMoneyClock));
            WRGBA("Alpha background jam", "Clock.BackGround.Color");
            ImGui::TextDisabled("Senjata");    WItems(kWeapon, Len(kWeapon));
            ImGui::TextDisabled("Wanted");     WItems(kStars, Len(kStars));
            ImGui::TextDisabled("Teks");       WItems(kTexts, Len(kTexts));
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Radar")) { TabRadar(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Format teks")) {
            for (auto& f : kFmts) WFmt(f);
            ImGui::TextDisabled("Batas panjang 31 karakter.");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Lainnya")) {
            bool any = false;
            for (auto& e : g_entries) {
                if (g_known.count(e.key)) continue;
                any = true;
                if (IsColorValue(e.value))      WColorARGB(e.key.c_str(), e.key);
                else if (IsIntValue(e.value))   WInt(e.key.c_str(), e.key, -100000, 100000);
                else {
                    ImGui::PushID(e.key.c_str());
                    char buf[128]; strncpy(buf, e.value.c_str(), sizeof buf - 1); buf[sizeof buf - 1] = 0;
                    if (ImGui::InputText(e.key.c_str(), buf, sizeof buf)) { e.value = buf; g_changed = true; }
                    ImGui::PopID();
                }
            }
            if (!any) ImGui::TextDisabled("Tidak ada pengaturan lain.");
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    ImGui::Separator();
    bool dirty = IsDirty();
    int fe = CountFmtErrors();
    static double lastChange = 0;
    if (g_changed) lastChange = ImGui::GetTime();

    if (fe) ImGui::TextColored(ImVec4(1, .35f, .35f, 1), "%d format teks tidak valid - perbaiki dulu.", fe);
    else if (dirty) ImGui::TextColored(ImVec4(1, .8f, .3f, 1), "Ada perubahan yang belum diterapkan.");
    else ImGui::TextDisabled("Semua perubahan sudah diterapkan.");

    ImGui::BeginDisabled(fe > 0);
    if (ImGui::Button("Terapkan sekarang")) g_pendingApply = true;
    ImGui::SameLine();
    if (ImGui::Button("Simpan saja")) { SetStatus(SaveIni() ? "INI disimpan." : "Gagal menyimpan INI."); }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Muat ulang dari file")) { LoadIni(false); SetStatus("INI dimuat ulang."); }
    ImGui::SameLine();
    if (ImGui::Button("Reset ke awal sesi")) {
        for (auto& e : g_entries) { auto it = g_initial.find(e.key); if (it != g_initial.end()) e.value = it->second; }
        g_changed = true;
    }
    ImGui::Checkbox("Auto-apply (0,5 dtk setelah berhenti mengubah)", &g_autoApply);
    if (g_autoApply && dirty && fe == 0 && !g_pendingApply && !ImGui::IsAnyItemActive() &&
        ImGui::GetTime() - lastChange > 0.5)
        g_pendingApply = true;

    if (!g_status.empty()) ImGui::TextWrapped("%s", g_status.c_str());
    ImGui::PopItemWidth();
    ImGui::End();
}

// -----------------------------------------------------------------------------
//  Apply: simpan INI lalu reload plugin asli
// -----------------------------------------------------------------------------
static void ReloadOriginalAsi() {
    if (g_asiPath.empty()) { ResolvePaths(); }
    if (g_asiPath.empty()) { SetStatus("INI tersimpan, tapi InterfaceEditor.asi tidak ditemukan untuk di-reload."); return; }
    int guard = 0; HMODULE h;
    while ((h = GetModuleHandleA(kOrigAsi)) && guard++ < 16) FreeLibrary(h);
    if (GetModuleHandleA(kOrigAsi)) { SetStatus("INI tersimpan, tapi gagal meng-unload InterfaceEditor.asi."); return; }
    if (LoadLibraryA(g_asiPath.c_str())) SetStatus("Diterapkan (InterfaceEditor.asi di-reload).");
    else SetStatus("INI tersimpan, tapi LoadLibrary gagal (error " + std::to_string(GetLastError()) + ").");
}
static void DoApply() {
    if (!SaveIni()) { SetStatus("Gagal menyimpan INI: " + g_iniPath); return; }
    ReloadOriginalAsi();
}

// -----------------------------------------------------------------------------
//  Hook D3D9 (patch vtable) + WndProc
// -----------------------------------------------------------------------------
typedef HRESULT(WINAPI* EndScene_t)(LPDIRECT3DDEVICE9);
typedef HRESULT(WINAPI* Reset_t)(LPDIRECT3DDEVICE9, D3DPRESENT_PARAMETERS*);
static EndScene_t oEndScene; static Reset_t oReset; static WNDPROC oWndProc;
static HWND g_hwnd; static bool g_imInit;

static LRESULT CALLBACK hkWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if ((m == WM_KEYDOWN || m == WM_SYSKEYDOWN) && w == TOGGLE_KEY && !(l & (1 << 30))) { g_open = !g_open; return 0; }
    if (m == WM_SYSKEYUP && w == TOGGLE_KEY) return 0;
    if (g_open && g_imInit) {
        ImGui_ImplWin32_WndProcHandler(h, m, w, l);
        if (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST) return 0;
        if (ImGui::GetIO().WantTextInput && ((m >= WM_KEYFIRST && m <= WM_KEYLAST) || m == WM_CHAR)) return 0;
    }
    return CallWindowProcA(oWndProc, h, m, w, l);
}

static HRESULT WINAPI hkEndScene(LPDIRECT3DDEVICE9 dev) {
    if (!g_imInit) {
        D3DDEVICE_CREATION_PARAMETERS cp; dev->GetCreationParameters(&cp);
        g_hwnd = cp.hFocusWindow;
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.FontGlobalScale = 1.1f;
        ImGui::StyleColorsDark();
        ImGui_ImplWin32_Init(g_hwnd);
        ImGui_ImplDX9_Init(dev);
        oWndProc = (WNDPROC)SetWindowLongPtrA(g_hwnd, GWLP_WNDPROC, (LONG_PTR)hkWndProc);
        g_imInit = true;
    }
    if (g_pendingApply) { g_pendingApply = false; DoApply(); }
    ImGui::GetIO().MouseDrawCursor = g_open;
    if (g_open) {
        ImGui_ImplDX9_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        DrawUI();
        ImGui::EndFrame();
        ImGui::Render();
        ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
    }
    return oEndScene(dev);
}
static HRESULT WINAPI hkReset(LPDIRECT3DDEVICE9 dev, D3DPRESENT_PARAMETERS* pp) {
    if (g_imInit) ImGui_ImplDX9_InvalidateDeviceObjects();
    HRESULT hr = oReset(dev, pp);
    if (g_imInit && SUCCEEDED(hr)) ImGui_ImplDX9_CreateDeviceObjects();
    return hr;
}

static bool InstallHooks() {
    IDirect3D9* d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) return false;
    WNDCLASSEXA wc = {sizeof(wc)};
    wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(nullptr); wc.lpszClassName = "IEGUI_dummy";
    RegisterClassExA(&wc);
    HWND w = CreateWindowA(wc.lpszClassName, "", WS_OVERLAPPED, 0, 0, 8, 8, nullptr, nullptr, wc.hInstance, nullptr);
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.BackBufferFormat = D3DFMT_UNKNOWN; pp.hDeviceWindow = w;
    IDirect3DDevice9* dev = nullptr;
    HRESULT hr = d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_NULLREF, w,
                                   D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_DISABLE_DRIVER_MANAGEMENT, &pp, &dev);
    bool ok = false;
    if (SUCCEEDED(hr) && dev) {
        void** vt = *reinterpret_cast<void***>(dev);
        DWORD old;
        if (VirtualProtect(&vt[16], 27 * sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
            oReset = (Reset_t)vt[16]; oEndScene = (EndScene_t)vt[42];
            vt[16] = (void*)&hkReset; vt[42] = (void*)&hkEndScene;
            VirtualProtect(&vt[16], 27 * sizeof(void*), old, &old);
            ok = true;
        }
        dev->Release();
    }
    d3d->Release();
    DestroyWindow(w);
    UnregisterClassA(wc.lpszClassName, wc.hInstance);
    return ok;
}

static DWORD WINAPI InitThread(LPVOID) {
    Sleep(1000);                 // beri waktu ASI loader memuat plugin lain
    ResolvePaths();
    BuildKnown();
    LoadIni(true);
    InstallHooks();
    return 0;
}

BOOL APIENTRY DllMain(HMODULE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
    }
    return TRUE;
}

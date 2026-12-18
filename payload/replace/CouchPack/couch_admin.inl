// Couch Pack admin panel, drawn inside WiiCompiled's RetroRewind.exe (ImGui, mouse).
// Not part of WiiCompiled: Couch Pack's builder copies this file next to runtime/src/settings_overlay.cpp and
// patches that file to include it and call it (tools/installer/Recomp.cs PatchRuntime). F2 shows / hides it.
// It talks to the Couch Pack admin block in guest memory exactly like tools/admin_panel.py
// (layout: rr-pulsar/PulsarEngine/CouchPack/AdminPanel.cpp). Guest memory is big-endian.
#include "guest_flat_memory.h"
#include <aurora/imgui.h>

#include <cctype>
#include <cfloat>
#include <cstring>
#include <cstdlib>
#include <vector>

namespace couch_admin {
namespace {

constexpr char kMagic[16] = {'C','P','A','D','M','I','N','!','C','O','U','C','H','P','C','K'};
constexpr uint32_t OFF_SELF = 0x10, OFF_FRAME = 0x18, OFF_FLAGS = 0x1C, OFF_CMDSEQ = 0x20, OFF_DONESEQ = 0x24,
                   OFF_CMD = 0x28, OFF_ARG0 = 0x2C, OFF_ARG1 = 0x30, OFF_ARG2 = 0x34, OFF_RESULT = 0x38,
                   OFF_PCOUNT = 0x3C, OFF_PLAYERS = 0x40, OFF_LOGCOUNT = 0xA0, OFF_LOG = 0xA8;
constexpr uint32_t LOG_LINES = 64, LOG_LEN = 88;
constexpr uint32_t CMD_GIVE = 1, CMD_USE = 2, CMD_DROP = 3, CMD_SPIN = 4, CMD_CLEAR = 5, CMD_CLEAR_LOG = 6,
                   CMD_SHOCK = 7, CMD_COINS = 8;
constexpr uint32_t T_ME = 0, T_ONE_CPU = 3, T_ALL = 2, T_PLAYER = 100;
constexpr uint32_t LIGHTNING = 8, POW = 13, STAR = 9, BULLET = 15, MUSHROOM = 4, ITEM_NONE = 0x14;

const char* const kItems[] = {"Green Shell", "Red Shell", "Banana", "Fake Item Box", "Mushroom", "Triple Mushroom",
    "Bob-omb", "Blue Shell", "Lightning", "Star", "Golden Mushroom", "Mega Mushroom", "Blooper", "POW Block",
    "Thunder Cloud", "Bullet Bill", "Triple Green Shell", "Triple Red Shell", "Triple Banana"};
struct Special { const char* name; uint32_t hold; };
const Special kSpecials[] = {{"Nitro Mushroom", 1}, {"Boo Mushroom", 2}, {"Boo", 3}, {"Coin item", 4}, {"Warp Pipe", 5},
    {"Time Rewind", 6}, {"Coin Magnet", 7}, {"Super Horn", 8}, {"Banana Bomb", 9}, {"Kamek", 10}, {"Red Tires", 12},
    {"Snoutlet", 13}, {"Giant Blooper", 14}, {"Bowser Shell", 15}, {"Coin Bag", 16}, {"Rock Mushroom", 17},
    {"Feather", 18}, {"Triple Feather", 0x118}, {"Fake Mushroom", 19}, {"Honey Jar", 20}, {"1-Up", 21},
    {"Dash Pepper", 22}, {"Amp", 23}, {"Nabbit", 24}, {"Creepy Dice", 25}, {"Lakitu", 26}, {"Bowser's Fury", 27},
    {"Bob-omb Buddy", 28}, {"Thwomp", 29}, {"Cosmic Mario", 30}, {"Little Mouser", 31}, {"Mystery Box", 32},
    {"Tox Box", 33}, {"Volcanic Debris", 34}, {"Foo", 35}, {"Sling Star", 36}, {"Firebar", 37}, {"Launch Star", 38},
    {"Angry Sun", 39}, {"Cappy", 40}, {"Vine", 41}, {"Warp Paintings", 42}, {"Bomps", 43}};
constexpr int kSpecialCount = static_cast<int>(sizeof(kSpecials) / sizeof(kSpecials[0]));
constexpr int kItemCount = static_cast<int>(sizeof(kItems) / sizeof(kItems[0]));

// Item icons: admin_icons.bin next to RetroRewind.exe (tools/asset_scripts/admin_icons_bin.py, copied by Recomp.cs)
ImTextureID g_specialIcon[64] = {}, g_itemIcon[19] = {};
bool g_iconsLoaded = false;

void LoadIcons() {
    g_iconsLoaded = true;
#if defined(_WIN32)
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    std::wstring path(exe, n);
    path = path.substr(0, path.find_last_of(L"\\/") + 1) + L"admin_icons.bin";
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return;
    std::vector<unsigned char> data;
    unsigned char buf[65536];
    for (size_t got; (got = std::fread(buf, 1, sizeof(buf), f)) > 0;) data.insert(data.end(), buf, buf + got);
    std::fclose(f);
    if (data.size() < 12 || std::memcmp(data.data(), "CPIC", 4) != 0) return;
    uint32_t count, size;
    std::memcpy(&count, &data[4], 4);
    std::memcpy(&size, &data[8], 4);
    const size_t entry = 8 + size_t(size) * size * 4;
    if (size == 0 || size > 256 || data.size() < 12 + entry * count) return;
    for (uint32_t i = 0; i < count; ++i) {
        const unsigned char* e = &data[12 + entry * i];
        char key[9] = {};
        std::memcpy(key, e, 8);
        const int num = std::atoi(key + 1);
        ImTextureID tex = aurora_imgui_add_texture(size, size, e + 8);
        if (key[0] == 's' && num > 0 && num < 64) g_specialIcon[num] = tex;
        else if (key[0] == 'v' && num >= 0 && num < 19) g_itemIcon[num] = tex;
    }
#endif
}

// the icon of an entry in the item list (Couch items first, then the 19 Mario Kart items)
ImTextureID IconOf(int listIndex);

bool g_visible = false;
uint32_t g_block = 0;  // guest address of the admin block, 0 = not found
std::chrono::steady_clock::time_point g_nextScan{};
int g_target = 0, g_item = 0, g_box = 0;
uint32_t g_pendingSeq = 0;
std::chrono::steady_clock::time_point g_pendingUntil{};
std::string g_result;
std::string g_log;
uint32_t g_lastLog = 0;

uint8_t* At(uint32_t guest) { return GuestFlat::IsActive() ? GuestFlat::HostPointer(guest) : nullptr; }
uint32_t Rd(uint32_t off) {
    const uint8_t* p = At(g_block + off);
    return p ? (uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]) : 0;
}
void Wr(uint32_t off, uint32_t v) {
    if (uint8_t* p = At(g_block + off)) { p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v); }
}
bool BlockAt(uint32_t guest) {
    const uint8_t* p = At(guest);
    if (!p || std::memcmp(p, kMagic, 16) != 0) return false;
    const uint32_t keep = g_block;
    g_block = guest;
    const bool ok = Rd(OFF_SELF) == guest;  // the block stores its own guest address
    g_block = ok ? guest : keep;
    return ok;
}

// The block is in Couch Pack's static data (MEM1, Code.pul's module): scan MEM1 once a second until found.
void Find() {
    if (g_block != 0 && BlockAt(g_block)) return;
    g_block = 0;
    const auto now = std::chrono::steady_clock::now();
    if (now < g_nextScan) return;
    g_nextScan = now + std::chrono::seconds(1);
    constexpr uint32_t kChunk = 0x10000;
    for (uint32_t base = 0x80000000u; base < 0x81A00000u; base += kChunk) {
        const uint8_t* p = At(base);
        if (!p || !At(base + kChunk - 1)) continue;
        for (uint32_t i = 0; i + 16 <= kChunk; i += 4)
            if (p[i] == 'C' && BlockAt(base + i)) return;
    }
}

const char* ResultText(uint32_t r) {
    switch (r) {
        case 0: return "done";
        case 1: return "refused: admin only works offline or in a friend room";
        case 2: return "not in a race";
        case 3: return "bad command";
        case 4: return "nobody matched that target";
        case 5: return "locked: enter the password in Settings > Couch Pack > Admin";
        default: return "unknown result";
    }
}

void Run(uint32_t cmd, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0) {
    if (g_block == 0) { g_result = "Not connected to the game yet"; return; }
    const uint32_t seq = Rd(OFF_CMDSEQ) + 1;
    Wr(OFF_CMD, cmd); Wr(OFF_ARG0, a0); Wr(OFF_ARG1, a1); Wr(OFF_ARG2, a2);
    Wr(OFF_CMDSEQ, seq);  // last: the game acts when this changes
    g_pendingSeq = seq;
    g_pendingUntil = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    g_result = "...";
}

void CheckPending() {
    if (g_pendingSeq == 0 || g_block == 0) return;
    if (Rd(OFF_DONESEQ) == g_pendingSeq) { g_result = ResultText(Rd(OFF_RESULT)); g_pendingSeq = 0; }
    else if (std::chrono::steady_clock::now() > g_pendingUntil) { g_result = "no answer (game paused or loading?)"; g_pendingSeq = 0; }
}

uint32_t Target() { return g_target < 4 ? uint32_t(g_target) : T_PLAYER + uint32_t(g_target - 4); }

void Give(uint32_t target) {
    const uint32_t box2 = g_box == 1 ? 0x80 : 0;  // second item box (Double Items)
    if (g_item < kSpecialCount) {
        const Special& s = kSpecials[g_item];
        if (s.hold == 0x118) Run(CMD_GIVE, target, 0x43, 18 | box2);  // Triple Feather: 0x40 + count
        else Run(CMD_GIVE, target, MUSHROOM, s.hold | box2);
    } else {
        Run(CMD_GIVE, target, uint32_t(g_item - kSpecialCount), box2);
    }
}

void ReadLog() {
    const uint32_t total = Rd(OFF_LOGCOUNT);
    if (total < g_lastLog) g_lastLog = 0;
    for (uint32_t n = std::max(g_lastLog, total > LOG_LINES ? total - LOG_LINES : 0u); n < total; ++n) {
        const uint8_t* p = At(g_block + OFF_LOG + (n % LOG_LINES) * LOG_LEN);
        if (!p) break;
        size_t len = 0;
        while (len < LOG_LEN && p[len]) ++len;
        g_log.append(reinterpret_cast<const char*>(p), len).push_back('\n');
    }
    g_lastLog = total;
    if (g_log.size() > 64 * 1024) g_log.erase(0, g_log.size() - 48 * 1024);
}

ImTextureID IconOf(int i) {
    if (i >= kSpecialCount) return g_itemIcon[i - kSpecialCount];
    const uint32_t hold = kSpecials[i].hold == 0x118 ? 18 : kSpecials[i].hold;  // Triple Feather: the Feather's icon
    return hold < 64 ? g_specialIcon[hold] : ImTextureID{};
}

const char* ItemName(void*, int i) {
    return i < kSpecialCount ? kSpecials[i].name : kItems[i - kSpecialCount];
}
const char* TargetName(void*, int i) {
    static const char* const fixed[] = {"Me", "All CPUs", "Everyone", "One random CPU"};
    static char players[12][12];
    if (i < 4) return fixed[i];
    std::snprintf(players[i - 4], sizeof(players[0]), "Player %d", i - 4);
    return players[i - 4];
}

}  // namespace

bool Visible() noexcept { return g_visible; }

void HandleSdlEvent(const SDL_Event& e) noexcept {
    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.scancode == SDL_SCANCODE_F2) g_visible = !g_visible;
}

void Draw() noexcept {
    if (!g_iconsLoaded) LoadIcons();
    Find();
    CheckPending();
    if (g_block != 0) ReadLog();  // also while hidden, so nothing is missed
    if (!g_visible) return;

    // ---- Couch Pack look (only for this window) ----
    const ImVec4 bg(0.08f, 0.09f, 0.11f, 0.94f), card(0.13f, 0.14f, 0.18f, 1.0f), card2(0.18f, 0.19f, 0.25f, 1.0f);
    const ImVec4 accent(0.37f, 0.72f, 1.0f, 1.0f), accentDim(0.22f, 0.42f, 0.62f, 1.0f), text(0.91f, 0.91f, 0.94f, 1.0f);
    const ImVec4 dim(0.54f, 0.56f, 0.63f, 1.0f), good(0.62f, 0.88f, 0.54f, 1.0f), warn(1.0f, 0.72f, 0.3f, 1.0f), bad(1.0f, 0.42f, 0.42f, 1.0f);
    const int colors = 14, vars = 9;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, bg);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, card);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.25f, 0.27f, 0.34f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, text);
    ImGui::PushStyleColor(ImGuiCol_Button, card2);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, accentDim);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, accent);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, card2);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.24f, 0.26f, 0.34f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Header, accentDim);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.27f, 0.5f, 0.72f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Tab, card);
    ImGui::PushStyleColor(ImGuiCol_TabHovered, accentDim);
    ImGui::PushStyleColor(ImGuiCol_TabSelected, ImVec4(0.2f, 0.38f, 0.58f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_TabRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 14.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 7.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, 6.0f);

    const ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.60f, io.DisplaySize.y * 0.06f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x * 0.36f, io.DisplaySize.y * 0.84f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(520, 420), ImVec2(FLT_MAX, FLT_MAX));
    if (ImGui::Begin("##couchadmin", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse)) {
        // ---- header: title, connection badge, close ----
        ImGui::SetWindowFontScale(1.6f);
        ImGui::TextColored(accent, "COUCH PACK");
        ImGui::SetWindowFontScale(1.0f);
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(dim, " admin");
        const float closeW = ImGui::CalcTextSize("Hide  F2").x + 20.0f;
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - closeW);
        if (ImGui::Button("Hide  F2", ImVec2(closeW, 0))) g_visible = false;

        const uint32_t flags = g_block ? Rd(OFF_FLAGS) : 0;
        auto badge = [&](const char* label, const ImVec4& col) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(col.x * 0.25f, col.y * 0.25f, col.z * 0.25f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(col.x * 0.25f, col.y * 0.25f, col.z * 0.25f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(col.x * 0.25f, col.y * 0.25f, col.z * 0.25f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, col);
            ImGui::SmallButton(label);
            ImGui::PopStyleColor(4);
            ImGui::SameLine();
        };
        if (g_block == 0) {
            badge("searching for the game...", warn);
        } else {
            badge((flags & 1) ? "IN RACE" : "MENUS", (flags & 1) ? good : dim);
            badge((flags & 2) ? "OFFLINE" : (flags & 8) ? "FRIEND ROOM" : "PUBLIC ROOM", (flags & 2) || (flags & 8) ? accent : bad);
            badge((flags & 4) ? "UNLOCKED" : "LOCKED", (flags & 4) ? good : bad);
        }
        ImGui::NewLine();
        if (g_block != 0 && !(flags & 4))
            ImGui::TextColored(warn, "Enter the password in Settings > Couch Pack > Admin to use commands.");
        if (!g_result.empty())
            ImGui::TextColored(g_result == "done" ? good : warn, "> %s", g_result.c_str());
        ImGui::Spacing();

        // ---- target row (used by Items and Actions) ----
        ImGui::TextColored(dim, "TARGET");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(170.0f);
        ImGui::Combo("##target", &g_target, TargetName, nullptr, 16);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120.0f);
        const char* boxes[] = {"Item box 1", "Item box 2"};
        ImGui::Combo("##box", &g_box, boxes, 2);
        ImGui::Spacing();

        if (ImGui::BeginTabBar("tabs")) {
            if (ImGui::BeginTabItem("  Items  ")) {
                static char filter[32] = "";
                ImGui::SetNextItemWidth(-1);
                ImGui::InputTextWithHint("##filter", "Search items...", filter, sizeof(filter));
                const float footer = ImGui::GetFrameHeightWithSpacing() * 1.4f;
                ImGui::BeginChild("grid", ImVec2(0, -footer), ImGuiChildFlags_Borders);
                constexpr float kTileW = 118.0f, kTileH = 96.0f, kIcon = 52.0f;
                const int cols = std::max(2, int((ImGui::GetContentRegionAvail().x + 8.0f) / (kTileW + 8.0f)));
                auto section = [&](const char* title, int from, int to) {
                    ImGui::TextColored(dim, "%s", title);
                    int shown = 0;
                    for (int i = from; i < to; ++i) {
                        const char* name = ItemName(nullptr, i);
                        if (filter[0]) {  // case-insensitive contains
                            std::string a(name), b(filter);
                            for (char& c : a) c = char(std::tolower(static_cast<unsigned char>(c)));
                            for (char& c : b) c = char(std::tolower(static_cast<unsigned char>(c)));
                            if (a.find(b) == std::string::npos) continue;
                        }
                        if (shown % cols) ImGui::SameLine();
                        ++shown;
                        ImGui::PushID(i);
                        const ImVec2 at = ImGui::GetCursorScreenPos();
                        if (ImGui::Selectable("##tile", g_item == i, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(kTileW, kTileH))) {
                            g_item = i;
                            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) Give(Target());
                        }
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nclick: select   double-click: give", name);
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        if (ImTextureID tex = IconOf(i))
                            dl->AddImage(tex, ImVec2(at.x + (kTileW - kIcon) * 0.5f, at.y + 6.0f),
                                         ImVec2(at.x + (kTileW + kIcon) * 0.5f, at.y + 6.0f + kIcon));
                        const ImVec2 ts = ImGui::CalcTextSize(name, nullptr, false, kTileW - 6.0f);
                        dl->AddText(nullptr, 0.0f, ImVec2(at.x + (kTileW - ts.x) * 0.5f, at.y + kIcon + 12.0f),
                                    ImGui::GetColorU32(g_item == i ? ImGuiCol_Text : ImGuiCol_TextDisabled), name, nullptr, kTileW - 6.0f);
                        ImGui::PopID();
                    }
                    ImGui::Spacing();
                };
                section("COUCH PACK ITEMS", 0, kSpecialCount);
                section("MARIO KART ITEMS", kSpecialCount, kSpecialCount + kItemCount);
                ImGui::EndChild();
                const float third = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2) / 3.0f;
                ImGui::PushStyleColor(ImGuiCol_Button, accentDim);
                if (ImGui::Button("Give", ImVec2(third, 36))) Give(Target());
                ImGui::PopStyleColor();
                ImGui::SameLine();
                if (ImGui::Button("Use now", ImVec2(third, 36))) {
                    if (g_item < kSpecialCount) g_result = "Couch items can't be used directly - give one, then press the item button";
                    else Run(CMD_USE, Target(), uint32_t(g_item - kSpecialCount));
                }
                ImGui::SameLine();
                if (ImGui::Button("Give everyone", ImVec2(third, 36))) Give(T_ALL);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("  Actions  ")) {
                struct Quick { const char* text; uint32_t cmd, a0, a1; bool target; };
                auto group = [&](const char* title, const Quick* q, int n) {
                    ImGui::TextColored(dim, "%s", title);
                    const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
                    for (int i = 0; i < n; ++i) {
                        if (i % 2) ImGui::SameLine();
                        if (ImGui::Button(q[i].text, ImVec2(half, 34))) Run(q[i].cmd, q[i].target ? Target() : q[i].a0, q[i].a1);
                    }
                    ImGui::Spacing();
                };
                const Quick onTarget[] = {{"Spin out (keeps item)", CMD_SPIN, 0, 0, true}, {"Shock (drops item)", CMD_SHOCK, 0, 0, true},
                    {"Drop its item", CMD_DROP, 0, 0, true}, {"Clear its item", CMD_CLEAR, 0, 0, true},
                    {"+10 coins", CMD_COINS, 0, 10, true}, {"Lose all coins", CMD_COINS, 0, 0xF6, true}};
                const Quick everyone[] = {{"Shock everyone else", CMD_USE, T_ME, LIGHTNING, false}, {"Shock everyone incl. me", CMD_SHOCK, T_ALL, 0, false},
                    {"POW from me", CMD_USE, T_ME, POW, false}, {"POW from a CPU", CMD_USE, T_ONE_CPU, POW, false},
                    {"Lightning from a CPU", CMD_USE, T_ONE_CPU, LIGHTNING, false}};
                const Quick me[] = {{"Star", CMD_USE, T_ME, STAR, false}, {"Bullet Bill", CMD_USE, T_ME, BULLET, false}};
                group("ON THE TARGET", onTarget, 6);
                group("EVERYONE", everyone, 5);
                group("ME", me, 2);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("  Players  ")) {
                const uint32_t count = (flags & 1) ? std::min<uint32_t>(Rd(OFF_PCOUNT), 12) : 0;
                if (count == 0) ImGui::TextColored(dim, "Players show up during a race.");
                if (count > 0 && ImGui::BeginTable("players", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
                    ImGui::TableSetupColumn("PLAYER", ImGuiTableColumnFlags_None, 0.7f);
                    ImGui::TableSetupColumn("WHO", ImGuiTableColumnFlags_None, 0.8f);
                    ImGui::TableSetupColumn("ITEM", ImGuiTableColumnFlags_None, 2.2f);
                    ImGui::TableSetupColumn("x", ImGuiTableColumnFlags_None, 0.4f);
                    ImGui::TableSetupColumn("COINS", ImGuiTableColumnFlags_None, 0.7f);
                    ImGui::TableHeadersRow();
                    for (uint32_t i = 0; i < count; ++i) {
                        const uint8_t* p = At(g_block + OFF_PLAYERS + 8 * i);
                        if (!p) break;
                        const uint32_t item = p[0], cnt = p[1], hold = p[2], pf = p[3], coins = p[4];
                        const char* name = item == ITEM_NONE ? "-" : item < uint32_t(kItemCount) ? kItems[item] : "?";
                        if (item == MUSHROOM && hold)
                            for (const Special& s : kSpecials) if (s.hold == hold) name = s.name;
                        ImGui::TableNextRow(ImGuiTableRowFlags_None, 28.0f);
                        ImGui::TableNextColumn(); ImGui::Text("P%u", i);
                        ImGui::TableNextColumn(); ImGui::TextColored((pf & 1) ? accent : dim, "%s", (pf & 2) ? "online" : (pf & 1) ? "you" : "CPU");
                        ImGui::TableNextColumn();
                        ImTextureID tex = item == MUSHROOM && hold ? (hold < 64 ? g_specialIcon[hold] : ImTextureID{})
                                         : item < uint32_t(kItemCount) ? g_itemIcon[item] : ImTextureID{};
                        if (tex) { ImGui::Image(tex, ImVec2(24, 24)); ImGui::SameLine(); }
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextUnformatted(name);
                        ImGui::TableNextColumn(); if (item != ITEM_NONE) ImGui::Text("%u", cnt);
                        ImGui::TableNextColumn(); ImGui::Text("%u", coins);
                    }
                    ImGui::EndTable();
                }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("  Log  ")) {
                if (ImGui::Button("Clear log")) { g_log.clear(); g_lastLog = 0; Run(CMD_CLEAR_LOG); }
                ImGui::BeginChild("log", ImVec2(0, 0), ImGuiChildFlags_Borders);
                ImGui::TextUnformatted(g_log.c_str(), g_log.c_str() + g_log.size());
                if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f) ImGui::SetScrollHereY(1.0f);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(vars);
    ImGui::PopStyleColor(colors);
}

}  // namespace couch_admin

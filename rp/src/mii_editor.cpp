// The settings menu's Miis page (mii_editor.hpp). Runtime code: no std::format.
#include "mii_editor.hpp"

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "mii_db.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/path.hpp"

namespace rp {
namespace {
namespace fs = std::filesystem;
using mii::FieldId;

// RFL's own colours (RFL_Model.c, RFLi_Config.h), for the swatches.
struct Rgb {
    uint8_t r, g, b;
};
constexpr Rgb kFavourite[12] = {{184, 64, 48},  {240, 120, 40}, {248, 216, 32}, {128, 200, 40},  {0, 116, 40},  {32, 72, 152},
                                {64, 160, 216}, {232, 96, 120}, {112, 44, 168}, {72, 56, 24},    {224, 224, 224}, {24, 24, 20}};
constexpr const char* kFavouriteNames[12] = {"Red",        "Orange", "Yellow", "Light green", "Green", "Blue",
                                             "Light blue", "Pink",   "Purple", "Brown",       "White", "Black"};
constexpr Rgb kSkin[6] = {{240, 216, 196}, {255, 188, 128}, {216, 136, 80}, {255, 176, 144}, {152, 80, 48}, {82, 46, 28}};
constexpr Rgb kHair[8] = {{30, 26, 24}, {56, 32, 21}, {85, 38, 23}, {112, 64, 36}, {114, 114, 120}, {73, 54, 26}, {122, 89, 40}, {193, 159, 100}};
constexpr Rgb kEye[6] = {{0, 0, 0}, {124, 128, 128}, {112, 80, 64}, {112, 110, 64}, {88, 104, 184}, {72, 128, 104}};
constexpr Rgb kLips[3] = {{190, 78, 38}, {216, 48, 40}, {207, 68, 71}};
constexpr Rgb kGlasses[6] = {{16, 16, 16}, {96, 56, 16}, {152, 24, 16}, {32, 48, 96}, {144, 88, 0}, {96, 88, 80}};
constexpr const char* kMonths[13] = {"None", "January", "February", "March",     "April",   "May",      "June",
                                     "July", "August",  "September", "October", "November", "December"};

// The face's parts, grouped as the Mii Channel shows them.
struct Group {
    const char* title;
    std::vector<FieldId> fields;
};
const std::vector<Group>& groups() {
    static const std::vector<Group> g = {
        {"Face", {mii::kFaceType, mii::kFaceColor, mii::kFaceTex}},
        {"Hair", {mii::kHairType, mii::kHairColor, mii::kHairFlip}},
        {"Eyebrows", {mii::kEyebrowType, mii::kEyebrowColor, mii::kEyebrowScale, mii::kEyebrowRotate, mii::kEyebrowX, mii::kEyebrowY}},
        {"Eyes", {mii::kEyeType, mii::kEyeColor, mii::kEyeScale, mii::kEyeRotate, mii::kEyeX, mii::kEyeY}},
        {"Nose", {mii::kNoseType, mii::kNoseScale, mii::kNoseY}},
        {"Mouth", {mii::kMouthType, mii::kMouthColor, mii::kMouthScale, mii::kMouthY}},
        {"Glasses", {mii::kGlassType, mii::kGlassColor, mii::kGlassScale, mii::kGlassY}},
        {"Facial hair", {mii::kMustacheType, mii::kBeardType, mii::kBeardColor, mii::kBeardScale, mii::kBeardY}},
        {"Mole", {mii::kMoleType, mii::kMoleScale, mii::kMoleX, mii::kMoleY}},
    };
    return g;
}

// The swatch shown beside a colour field, or nullptr.
const Rgb* swatch(FieldId f, unsigned v) {
    switch (f) {
    case mii::kFaceColor: return v < 6 ? &kSkin[v] : nullptr;
    case mii::kHairColor:
    case mii::kEyebrowColor:
    case mii::kBeardColor: return v < 8 ? &kHair[v] : nullptr;
    case mii::kEyeColor: return v < 6 ? &kEye[v] : nullptr;
    case mii::kMouthColor: return v < 3 ? &kLips[v] : nullptr;
    case mii::kGlassColor: return v < 6 ? &kGlasses[v] : nullptr;
    case mii::kFavoriteColor: return v < 12 ? &kFavourite[v] : nullptr;
    default: return nullptr;
    }
}
ImVec4 colour(const Rgb& c) { return ImVec4(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, 1.0f); }

int64_t now_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

struct Editor {
    bool loaded = false, dirty = false;
    std::vector<uint8_t> db, original;
    int selected = -1;
    char name[64] = {}, creator[64] = {};
    std::string note;
    fs::path dir;
    std::mt19937 rng{std::random_device{}()};

    void load() {
        dir = mii::shared_folder();
        original = db = mii::load_shared(dir);
        loaded = true, dirty = false;
        selected = -1;
        for (unsigned i = 0; i < mii::kSlots && selected < 0; ++i)
            if (mii::slot_used(db, i)) select(int(i));
    }
    void select(int i) {
        selected = i;
        if (i < 0) return;
        const mii::Raw m = mii::slot(db, unsigned(i));
        std::snprintf(name, sizeof name, "%s", mii::to_utf8(mii::name(m)).c_str());
        std::snprintf(creator, sizeof creator, "%s", mii::to_utf8(mii::creator(m)).c_str());
    }
    void put(const mii::Raw& m) {
        mii::put_slot(db, unsigned(selected), m);
        dirty = true;
    }
    // A new Mii in the first free place (and selected).
    bool add(const mii::Raw& m) {
        const int at = mii::first_free_slot(db);
        if (at < 0) {
            note = "All 100 places are taken: delete a Mii first.";
            return false;
        }
        mii::put_slot(db, unsigned(at), m);
        dirty = true;
        select(at);
        return true;
    }
    bool save() {
        std::string error;
        if (!mii::save_shared_edits(dir, original, db, error)) {
            note = "Not saved: " + error;
            return false;
        }
        original = db;
        dirty = false;
        if (selected >= 0 && !mii::slot_used(db, unsigned(selected))) selected = -1;
        select(selected);
        note = "Saved. The games read their Miis when they start: a game that is running now shows the change the next "
               "time it starts.";
        return true;
    }
};
Editor g_editor;

// A line of text kept to RFL's ten characters (UTF-16), written back if it was cut.
bool text_field(const char* label, char (&buffer)[64], std::u16string& out) {
    if (!ImGui::InputText(label, buffer, sizeof buffer)) return false;
    out = mii::from_utf8(buffer);
    if (out.size() > mii::kNameLength) {
        out.resize(mii::kNameLength);
        std::snprintf(buffer, sizeof buffer, "%s", mii::to_utf8(out).c_str());
    }
    return true;
}

// A part's field: a slider over RFL's range, with a swatch for a colour.
bool part_field(mii::Raw& m, FieldId f) {
    const mii::Field& d = mii::field(f);
    int v = int(mii::get(m, f));
    bool changed = false;
    ImGui::PushID(int(f));
    if (const Rgb* c = swatch(f, unsigned(v))) {
        ImGui::ColorButton("##swatch", colour(*c), ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
        ImGui::SameLine();
    }
    if (d.width == 1 && d.min == 0 && d.max == 1) {
        bool b = v != 0;
        if (ImGui::Checkbox(d.label, &b)) v = b, changed = true;
    } else {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        changed = ImGui::SliderInt(d.label, &v, d.min, d.max, "%d", ImGuiSliderFlags_AlwaysClamp);
    }
    ImGui::PopID();
    if (changed) mii::set(m, f, unsigned(std::clamp(v, int(d.min), int(d.max))));
    return changed;
}

void personal(Editor& e, mii::Raw& m) {
    bool changed = false;
    std::u16string text;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
    if (text_field("Name", e.name, text)) mii::set_name(m, text), changed = true;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
    if (text_field("Creator", e.creator, text)) mii::set_creator(m, text), changed = true;
    int sex = int(mii::get(m, mii::kSex));
    bool picked = ImGui::RadioButton("Male", &sex, 0);
    ImGui::SameLine();
    picked = ImGui::RadioButton("Female", &sex, 1) || picked;
    if (picked) mii::set(m, mii::kSex, unsigned(sex)), changed = true;

    unsigned month = mii::get(m, mii::kBirthMonth), day = mii::get(m, mii::kBirthDay);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
    if (ImGui::BeginCombo("##month", kMonths[std::min(month, 12u)])) {
        for (unsigned i = 0; i <= 12; ++i)
            if (ImGui::Selectable(kMonths[i], i == month)) {
                month = i;
                day = i == 0 ? 0 : std::clamp(day, 1u, mii::days_in_month(i));
                mii::set(m, mii::kBirthMonth, month), mii::set(m, mii::kBirthDay, day), changed = true;
            }
        ImGui::EndCombo();
    }
    if (month != 0) {
        ImGui::SameLine();
        int d = int(day);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
        if (ImGui::SliderInt("##day", &d, 1, int(mii::days_in_month(month)), "%d", ImGuiSliderFlags_AlwaysClamp))
            mii::set(m, mii::kBirthDay, unsigned(d)), changed = true;
    }
    ImGui::SameLine();
    ImGui::TextUnformatted("Birthday");

    const unsigned fav = std::min(mii::get(m, mii::kFavoriteColor), 11u);
    ImGui::ColorButton("##fav", colour(kFavourite[fav]), ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
    if (ImGui::BeginCombo("Favourite colour", kFavouriteNames[fav])) {
        for (unsigned i = 0; i < 12; ++i) {
            ImGui::PushID(int(i));
            ImGui::ColorButton("##c", colour(kFavourite[i]), ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight()));
            ImGui::SameLine();
            if (ImGui::Selectable(kFavouriteNames[i], i == fav)) mii::set(m, mii::kFavoriteColor, i), changed = true;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    // The Mii Channel's bars go from 0 to 127 (RFL takes 128 too).
    for (const FieldId f : {mii::kHeight, mii::kBuild}) {
        int v = int(mii::get(m, f));
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        if (ImGui::SliderInt(mii::field(f).label, &v, 0, 127, "%d (64: middle)",
                             ImGuiSliderFlags_AlwaysClamp))
            mii::set(m, f, unsigned(v)), changed = true;
    }
    for (const FieldId f : {mii::kFavorite, mii::kLocalOnly}) changed = part_field(m, f) || changed;
    if (changed) e.put(m);
}

void list(Editor& e) {
    ImGui::BeginChild("list", ImVec2(ImGui::GetFontSize() * 12, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
    for (unsigned i = 0; i < mii::kSlots; ++i) {
        if (!mii::slot_used(e.db, i)) continue;
        const mii::Raw m = mii::slot(e.db, i);
        std::string label = mii::to_utf8(mii::name(m));
        if (label.empty()) label = "(no name)";
        if (!mii::rfl_accepts(m)) label += "  (not taken)";
        label += "##" + std::to_string(i);
        const unsigned fav = std::min(mii::get(m, mii::kFavoriteColor), 11u);
        ImGui::PushID(int(i));
        ImGui::ColorButton("##c", colour(kFavourite[fav]), ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight()));
        ImGui::PopID();
        ImGui::SameLine();
        if (ImGui::Selectable(label.c_str(), e.selected == int(i))) e.select(int(i));
    }
    ImGui::EndChild();
}

}  // namespace

void mii_page() {
    Editor& e = g_editor;
    if (!e.loaded) e.load();

    ImGui::TextWrapped("The Miis all three games share: %u of 100. Each game keeps a Mii's records (skill, medals, best "
                       "scores) by its place here and its create ID: editing a Mii keeps them; deleting one ends them.",
                       mii::count_miis(e.db));

    // The buttons over the list.
    if (ImGui::Button("New")) e.add(mii::random_mii(e.db, e.rng, now_seconds()));
    ImGui::SameLine();
    ImGui::BeginDisabled(e.selected < 0);
    if (ImGui::Button("Copy") && e.selected >= 0) {
        mii::Raw m = mii::slot(e.db, unsigned(e.selected));
        mii::set_create_id(m, mii::new_create_id(e.db, now_seconds()));
        mii::set(m, mii::kFavorite, 0);
        e.add(m);
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete")) ImGui::OpenPopup("delete");
    ImGui::SameLine();
    if (ImGui::Button("New face") && e.selected >= 0) {
        mii::Raw m = mii::slot(e.db, unsigned(e.selected));
        mii::randomise_face(m, e.rng, int(mii::get(m, mii::kSex)));
        e.put(m);
    }
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("delete")) {
        if (e.selected >= 0) {
            ImGui::Text("Delete %s? The games forget its records.", mii::to_utf8(mii::name(mii::slot(e.db, unsigned(e.selected)))).c_str());
            if (ImGui::Button("Delete")) {
                mii::clear_slot(e.db, unsigned(e.selected));
                e.dirty = true;
                e.select(-1);
                for (unsigned i = 0; i < mii::kSlots && e.selected < 0; ++i)
                    if (mii::slot_used(e.db, i)) e.select(int(i));
                if (mii::count_miis(e.db) == 0) e.note = "With no Miis left, the starter Miis come back the next time a game starts.";
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
        }
        if (ImGui::Button("Keep it")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!e.dirty);
    if (ImGui::Button("Save")) e.save();
    ImGui::SameLine();
    if (ImGui::Button("Undo changes")) e.load(), e.note.clear();
    ImGui::EndDisabled();
    if (e.dirty) {
        ImGui::SameLine();
        ImGui::TextDisabled("(not saved)");
    }

    // The list, and the selected Mii.
    const float bottom = ImGui::GetFrameHeightWithSpacing() * 3 + ImGui::GetTextLineHeightWithSpacing() * 2;
    // Flattened: the arrow keys and a pad's d-pad cross into the list and the Mii and out again.
    // A child window is otherwise entered with Enter and left only with Escape, which closes the menu
    // (with the keyboard, the buttons above and the other pages couldn't be reached again).
    ImGui::BeginChild("miis", ImVec2(0, -bottom), ImGuiChildFlags_NavFlattened);
    list(e);
    ImGui::SameLine();
    ImGui::BeginChild("mii", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
    if (e.selected >= 0 && mii::slot_used(e.db, unsigned(e.selected))) {
        mii::Raw m = mii::slot(e.db, unsigned(e.selected));
        std::string why;
        if (mii::rfl_accepts(m, &why))
            ImGui::TextColored(ImVec4(0.4f, 0.85f, 0.4f, 1), "The games take this Mii.");
        else
            ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "The games skip this Mii: %s.", why.c_str());
        const mii::CreateId id = mii::create_id(m);
        ImGui::SameLine();
        ImGui::TextDisabled("(create ID %02X%02X%02X%02X-%02X%02X%02X%02X)", id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7]);
        ImGui::SeparatorText("About");
        personal(e, m);
        m = mii::slot(e.db, unsigned(e.selected));
        ImGui::SeparatorText("Face");
        ImGui::TextDisabled("Parts by number, as the Mii Channel orders them.");
        for (const Group& g : groups()) {
            if (!ImGui::CollapsingHeader(g.title)) continue;
            ImGui::PushID(g.title);
            bool changed = false;
            for (const FieldId f : g.fields) changed = part_field(m, f) || changed;
            ImGui::PopID();
            if (changed) e.put(m);
        }
    } else {
        ImGui::TextDisabled("No Mii chosen.");
    }
    ImGui::EndChild();
    ImGui::EndChild();

    // Import and export.
    ImGui::SeparatorText("Bring Miis, or take them along");
    if (ImGui::Button("Import now")) {
        std::string said;
        const unsigned n = mii::import_drops(qilin::host::user_folder(), e.dir, [&](const std::string& line) { said += line + "\n"; });
        if (n) e.load();
        e.note = said.empty() ? "No RFL_DB.dat to import: put one (from a Wii's NAND backup, or Dolphin's Wii/shared2/menu/FaceLib) in " +
                                    qilin::utf8_path(e.dir) + ". It replaces these Miis (they stay in the save history)."
                              : said;
    }
    ImGui::SameLine();
    if (ImGui::Button("Export") && (!e.dirty || e.save())) {
        fs::path written;
        std::string error;
        e.note = mii::export_shared(e.dir, written, error)
                     ? "Written: " + qilin::utf8_path(written) + " (for a Wii or Dolphin: Wii/shared2/menu/FaceLib/RFL_DB.dat)."
                     : "Not exported: " + error;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Folder: %s", qilin::utf8_path(e.dir).c_str());
    if (!e.note.empty()) ImGui::TextWrapped("%s", e.note.c_str());
}

}  // namespace rp

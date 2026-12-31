// The settings menu's Miis page (mii_editor.hpp). Runtime code: no std::format.
#include "mii_editor.hpp"

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "menu_widgets.hpp"
#include "mii_db.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/path.hpp"

namespace rp {
namespace ImGui = qilin::widgets;  // (each text shown is said in the menu's language)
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

// The console's clock (mii_db.hpp): a Mii's create ID holds its creation time on it.
int64_t now_seconds() { return mii::console_seconds(); }

struct Editor {
    bool loaded = false, dirty = false;
    std::vector<uint8_t> db, original;
    int selected = -1;
    char name[64] = {}, creator[64] = {};
    std::string note;
    fs::path dir;
    std::mt19937 rng{std::random_device{}()};
    // The shared file as it was when loaded, and when that was last looked at (watch, below).
    fs::file_time_type stamp{};
    std::chrono::steady_clock::time_point looked{};
    // The database's earlier copies (the page's history part), read when it is opened.
    std::vector<mii::SharedCopy> history;
    bool history_loaded = false;

    fs::file_time_type written() const {
        std::error_code ec;
        const fs::file_time_type t = fs::last_write_time(mii::shared_file(dir), ec);
        return ec ? fs::file_time_type{} : t;
    }
    // `keep`: the Mii chosen stays chosen, if it is still there.
    void load(bool keep = false) {
        const int before = selected;
        dir = mii::shared_folder();
        original = db = mii::load_shared(dir);
        stamp = written();
        loaded = true, dirty = false;
        history_loaded = false;
        selected = -1;
        if (keep && before >= 0 && mii::slot_used(db, unsigned(before))) select(before);
        for (unsigned i = 0; i < mii::kSlots && selected < 0; ++i)
            if (mii::slot_used(db, i)) select(int(i));
    }
    // The shared database changed on the disk since it was loaded (a game's start importing a dropped
    // one, another game's settings menu saving, a game sharing its hidden Miis): loaded again, once a
    // second at most, while nothing here is unsaved. The page showed the Miis as they were when first
    // opened until the game was started again, and a save then could only be refused as a conflict.
    void watch() {
        const auto now = std::chrono::steady_clock::now();
        if (dirty || now - looked < std::chrono::seconds(1)) return;
        looked = now;
        if (written() != stamp) load(true);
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
        stamp = written();
        history_loaded = false;
        if (selected >= 0 && !mii::slot_used(db, unsigned(selected))) selected = -1;
        select(selected);
        note = "Saved. The games read their Miis when they start: a game that is running now shows the change the next "
               "time it starts.";
        return true;
    }
};
Editor g_editor;

// A line of text kept to RFL's ten characters (UTF-16), written back if it was cut.
// Cut inside the field as it is typed in (ImGui's callback): the field keeps its own copy of the text
// while it is being edited, so a cut written to the buffer after it wasn't shown, and the next key
// brought the rest back; the field showed more than the ten characters the Mii keeps.
int keep_name_length(ImGuiInputTextCallbackData* data) {
    const std::u16string text = mii::from_utf8(std::string(data->Buf, size_t(data->BufTextLen)));
    if (text.size() <= mii::kNameLength) return 0;
    const int keep = int(mii::to_utf8(text.substr(0, mii::kNameLength)).size());
    if (keep < data->BufTextLen) data->DeleteChars(keep, data->BufTextLen - keep);
    return 0;
}

bool text_field(const char* label, char (&buffer)[64], std::u16string& out) {
    if (!ImGui::InputText(label, buffer, sizeof buffer, ImGuiInputTextFlags_CallbackEdit, keep_name_length)) return false;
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
    ImGui::BeginChild("list", ImVec2(ImGui::GetFontSize() * 13, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
    for (unsigned i = 0; i < mii::kSlots; ++i) {
        if (!mii::slot_used(e.db, i)) continue;
        const mii::Raw m = mii::slot(e.db, i);
        std::string label = mii::to_utf8(mii::name(m));
        if (label.empty()) label = qilin::text::say("(no name)");
        if (!mii::rfl_accepts(m)) label += "\n" + qilin::text::say("(not taken)");
        label += "##" + std::to_string(i);
        const unsigned fav = std::min(mii::get(m, mii::kFavoriteColor), 11u);
        ImGui::PushID(int(i));
        ImGui::ColorButton("##c", colour(kFavourite[fav]), ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight()));
        ImGui::PopID();
        ImGui::SameLine();
        if (::ImGui::Selectable(label.c_str(), e.selected == int(i))) e.select(int(i));
    }
    ImGui::EndChild();
}

// The shared database's earlier copies, each kept before it was replaced: one can be put back. They
// were kept (an import's note said so), but nothing here could go back to one: by hand only, a file
// named by its time in microseconds, copied over the database with every game closed.
void history_part(Editor& e) {
    if (!ImGui::CollapsingHeader("Earlier copies of these Miis")) return;
    if (!e.history_loaded) e.history = mii::shared_history(e.dir), e.history_loaded = true;
    ImGui::TextWrapped("The last five and the last of each of the seven days before, each kept when the Miis were replaced: by an import, a save here, or a game sharing "
                       "the Miis it met. Going back keeps the Miis now as a copy too.");
    if (e.history.empty()) ImGui::TextDisabled("None yet.");
    ImGui::BeginDisabled(e.dirty);
    for (size_t i = 0; i < e.history.size(); ++i) {
        const mii::SharedCopy& c = e.history[i];
        ImGui::PushID(int(i));
        ImGui::BeginDisabled(!c.usable);
        const bool back = ImGui::SmallButton("Go back to this");
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (c.usable)
            ImGui::Text("%s: %u Mii%s", c.when.c_str(), c.miis, c.miis == 1 ? "" : "s");
        else
            ImGui::TextDisabled("%s: damaged, can't be used", c.when.c_str());
        ImGui::PopID();
        if (back) {
            std::string error;
            if (mii::restore_shared(e.dir, c.file, error)) {
                const std::string when = c.when;
                e.load();
                e.note = "The Miis are as they were at " + when + ". A game that is running now shows them the next time it starts.";
            } else {
                e.note = "Not put back: " + error;
            }
            break;  // (the list is read again)
        }
    }
    ImGui::EndDisabled();
    if (e.dirty) ImGui::TextDisabled("(save or undo your changes first)");
}

}  // namespace

void mii_page() {
    Editor& e = g_editor;
    if (!e.loaded) e.load();
    e.watch();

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
    if (ImGui::Button("Delete")) ImGui::OpenPopup("##delete");
    ImGui::SameLine();
    if (ImGui::Button("New face") && e.selected >= 0) {
        mii::Raw m = mii::slot(e.db, unsigned(e.selected));
        mii::randomise_face(m, e.rng, int(mii::get(m, mii::kSex)));
        e.put(m);
    }
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("##delete")) {
        // (The answer that loses nothing comes first and is highlighted, as in the menu's other questions.)
        ImGui::SetNavCursorVisible(true);
        if (e.selected >= 0)
            ImGui::Text("Delete %s? The games forget its records.", mii::to_utf8(mii::name(mii::slot(e.db, unsigned(e.selected)))).c_str());
        if (ImGui::Button("Keep it")) ImGui::CloseCurrentPopup();
        ImGui::SetItemDefaultFocus();
        if (e.selected >= 0) {
            ImGui::SameLine();
            if (ImGui::Button("Delete")) {
                mii::clear_slot(e.db, unsigned(e.selected));
                e.dirty = true;
                e.select(-1);
                for (unsigned i = 0; i < mii::kSlots && e.selected < 0; ++i)
                    if (mii::slot_used(e.db, i)) e.select(int(i));
                if (mii::count_miis(e.db) == 0) e.note = "With no Miis left, the starter Miis come back the next time a game starts.";
                ImGui::CloseCurrentPopup();
            }
        }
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
        if (mii::rfl_accepts(m, &why)) {
            ImGui::TextColored(ImVec4(0.4f, 0.85f, 0.4f, 1), "The games take this Mii.");
        } else {
            ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "The games skip this Mii: %s.", why.c_str());
            // (One brought from elsewhere, or made by a tool: a part out of range, no name, a temporary
            // create ID. The games showed it nowhere, or without its face, and there was no way to put
            // it right here but part by part, for the faults the sliders show.)
            ImGui::SameLine();
            if (ImGui::Button("Repair")) {
                std::string done;
                for (const std::string& fix : mii::repair(m, e.db, now_seconds())) done += (done.empty() ? "" : "; ") + fix;
                e.put(m);
                e.select(e.selected);
                e.note = "Repaired (save to keep it): " + done + ".";
            }
        }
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
    // (Unsaved changes here: the import replaces these Miis, and they were dropped without a word. The
    // button waits for them to be saved, or put back.)
    ImGui::BeginDisabled(e.dirty);
    const bool import_now = ImGui::Button("Import now");
    ImGui::EndDisabled();
    if (e.dirty) {
        ImGui::SameLine();
        ImGui::TextDisabled("(save or undo your changes first)");
    }
    if (import_now) {
        std::string said;
        const unsigned n = mii::import_drops(qilin::host::user_folder(), e.dir, [&](const std::string& line) { said += line + "\n"; });
        if (n) e.load();
        e.note = said.empty() ? "Nothing to import: put an RFL_DB.dat (from a Wii's NAND backup, or Dolphin's Wii/shared2/menu/FaceLib) in " +
                                    qilin::utf8_path(e.dir) + ": it replaces these Miis (a copy of them is kept in " +
                                    qilin::utf8_path(e.dir / "save-backups") + "). Single Miis (.mii, .miigx files) put there join them."
                              : said;
    }
    ImGui::SameLine();
    if (ImGui::Button("Export") && (!e.dirty || e.save())) {
        fs::path written;
        std::string error;
        e.note = mii::export_shared(e.dir, written, error)
                     ? "Written: " + qilin::utf8_path(written) + " (for a Wii or Dolphin: Wii/shared2/menu/FaceLib/RFL_DB.dat), and each Mii "
                           "on its own in " + qilin::utf8_path(written.parent_path() / "miis") + "."
                     : "Not exported: " + error;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Folder: %s", qilin::utf8_path(e.dir).c_str());
    history_part(e);
    if (!e.note.empty()) ImGui::TextWrapped("%s", e.note.c_str());
}

}  // namespace rp

// The author's skills: the texts, the folder they are in, the windows (with a form made up here,
// filled in as an author would) and what the assistant gets of them.

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

#include "Editor.h"
#include "SkillWindows.h"
#include "Skills.h"
#include "Tools.h"

namespace {

using namespace aiassist;
using nlohmann::json;
namespace fs = std::filesystem;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAIL: skills: " << message << '\n';
        std::exit(1);
    }
}

// Why the text is refused; "" when it is a skill.
std::string refusal(const std::string& text)
{
    try {
        static_cast<void>(parseSkill(text));
    } catch (const SkillError& error) {
        return error.what();
    }
    return {};
}

bool has(const std::string& text, const std::string& part)
{
    if (text.find(part) == std::string::npos) {
        std::cerr << "text: " << text << '\n';
        return false;
    }
    return true;
}

std::string skillNamed(const std::string& name, const std::string& instructions = "Look twice.")
{
    return "---\nname: " + name + "\ndescription: What " + name +
           " does\nlicense: CC0\nmetadata:\n  author: Ann\n---\n" + instructions + "\n";
}

void write(const fs::path& file, const std::string& text)
{
    std::ofstream(file, std::ios::binary) << text;
}

// ---- A form as the editor shows it ----------------------------------------------------------

struct Form {
    std::string title;
    std::vector<std::string> buttons;
    std::map<std::string, std::string> values;
    std::map<std::string, std::string> labels;
    bool consent = false;
    cdmdpi_form_changed_callback changed = nullptr;
    cdmdpi_form_closed_callback closed = nullptr;
    void* userData = nullptr;
};
std::optional<Form> g_form;
// The form that closes, whose values the plugin still reads.
std::optional<Form> g_closing;
std::map<std::string, std::string> g_settings;
std::string g_message;

int MSGPIAPI showLiveForm(uint32_t, const char* title, const char*, const char* const* buttons,
                          uint32_t buttonCount, const ColorizingDMDFormField* fields,
                          uint32_t count, cdmdpi_form_changed_callback changed,
                          cdmdpi_form_closed_callback closed, void* userData)
{
    if (g_form) {
        return 0;
    }
    Form form{title, {buttons, buttons + buttonCount}, {}, {}, false, changed, closed, userData};
    for (uint32_t index = 0; index < count; ++index) {
        const ColorizingDMDFormField& field = fields[index];
        const std::string key = field.key ? field.key : "";
        expect(field.label && *field.label, "every field has a label");
        form.labels[key] = field.label;
        form.consent = form.consent || field.kind == CDMDPI_FIELD_CONSENT;
        if (field.kind == CDMDPI_FIELD_NOTE || field.kind == CDMDPI_FIELD_CONSENT) {
            continue;
        }
        form.values[key] = field.defaultValue ? field.defaultValue : "";
        if (field.kind == CDMDPI_FIELD_CHOICE) {
            const std::string choices = field.choices;
            form.values[key] = choices.substr(0, choices.find('\n'));
        }
        if (field.kind != CDMDPI_FIELD_LONG_TEXT && g_settings.count(key)) {
            form.values[key] = g_settings[key];
        }
    }
    g_form = std::move(form);
    return 1;
}
uint32_t MSGPIAPI formValue(uint32_t, const char* key, char* value, uint32_t capacity)
{
    const std::optional<Form>& form = g_form ? g_form : g_closing;
    if (!form || !form->values.count(key)) {
        return 0;
    }
    const std::string& text = form->values.at(key);
    if (value && capacity > text.size()) {
        std::memcpy(value, text.c_str(), text.size() + 1);
    }
    return static_cast<uint32_t>(text.size() + 1);
}
int MSGPIAPI setFormField(uint32_t, const char* key, const ColorizingDMDFormFieldUpdate* update)
{
    if (!g_form || !g_form->labels.count(key)) {
        return 0;
    }
    if (update->changes & CDMDPI_FORM_SET_VALUE) {
        g_form->values[key] = update->value;
    }
    if (update->changes & CDMDPI_FORM_SET_LABEL) {
        g_form->labels[key] = update->label;
    }
    return 1;
}
void MSGPIAPI showMessage(uint32_t, const char*, const char* text)
{
    g_message = text;
}
void MSGPIAPI showStatus(uint32_t, const char*) {}

void enter(const std::string& key, const std::string& value)
{
    expect(g_form && g_form->values.count(key), "the form has " + key);
    g_form->values[key] = value;
    g_form->changed(g_form->userData, key.c_str());
}
void close(uint32_t result)
{
    expect(g_form.has_value(), "a form to close");
    g_closing = std::move(g_form);
    g_form.reset();
    if (result != CDMDPI_FORM_CANCELLED) {
        for (const auto& [key, value] : g_closing->values) {
            if (key != "skillText") {
                g_settings[key] = value;
            }
        }
    }
    g_closing->closed(g_closing->userData, result);
    g_closing.reset();
}
bool shows(const std::string& title)
{
    return g_form && g_form->title == title;
}

int MSGPIAPI projectInfo(ColorizingDMDProjectInfo* info)
{
    *info = {};
    info->hasProject = 1;
    return 1;
}
uint32_t MSGPIAPI noFrame()
{
    return CDMDPI_NONE;
}
uint32_t MSGPIAPI noFrames(uint32_t*, uint32_t)
{
    return 0;
}
int MSGPIAPI noSection(uint32_t, char*, uint32_t, uint32_t*)
{
    return 0;
}
uint32_t MSGPIAPI canSign()
{
    return CDMDPI_RELEASE_CAN_SIGN;
}

void testTexts()
{
    const Skill skill = parseSkill("\xef\xbb\xbf---\r\n# a comment\r\nname: score-screens\r\n"
                                   "description: >-\r\n  Colors scores.\r\n  Use it for: scores\r\n"
                                   "license: 'It''s free' \r\nmetadata:\r\n  version: 2\r\n"
                                   "  author: \"Ann \\\"A\\\"\"\r\n---\r\n\r\n# How\r\n---\r\nEnd\r\n");
    expect(skill.name == "score-screens" &&
               skill.description == "Colors scores. Use it for: scores" &&
               skill.license == "It's free" && skill.author == "Ann \"A\"" &&
               skill.instructions == "# How\n---\nEnd" && skill.active,
           "a text of another program, with its line ends");
    Skill made;
    made.name = "a-1";
    made.description = "Says \"yes\": # \\ always\nand on";
    made.author = "Ann: B";
    made.license = "CC BY 4.0";
    made.instructions = "\n Do it \xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x8e\xa8 "
                        "\xe2\x9d\xa4\xef\xb8\x8f\xe2\x80\x8d\xf0\x9f\x94\xa5\r\n";
    const Skill read = parseSkill(skillText(made));
    expect(read.name == made.name && read.description == "Says \"yes\": # \\ always and on" &&
               read.author == made.author && read.license == made.license &&
               read.instructions.rfind("Do it", 0) == 0,
           "a text made is read again, emoji of several characters too");

    expect(has(refusal("Hello"), "no skill") && has(refusal("---\nname: a\n"), "no skill"),
           "a text without a head");
    for (const char* name : {"", "Score", "../up", "a/b", "a b", "-a", "con", "lpt1"}) {
        expect(!refusal(skillNamed(name)).empty(), std::string("the name '") + name + "'");
    }
    expect(refusal(skillNamed("com10")).empty(), "but com10 is no device");
    expect(has(refusal("---\nname: a\n---\nText"), "description") &&
               has(refusal("---\nname: a\ndescription: b\n---\n \n"), "no instructions"),
           "no description, no instructions");
    expect(has(refusal(skillNamed("a", std::string(kMaxSkillBytes, 'x'))), "too long"),
           "too long");
    expect(has(refusal(skillNamed("a", "One\nTwo\xe2\x80\x8bhidden")), "in line 9") &&
               !refusal(skillNamed("a", "\xf3\xa0\x81\x81")).empty() &&
               !refusal(skillNamed("a", "\xe2\x80\xae" "abc")).empty() &&
               !refusal(skillNamed("a", "\xe2\x80\x8d\xe2\x80\x8d")).empty() &&
               !refusal(skillNamed("a", std::string("a\0b", 3))).empty(),
           "characters that do not show");
    expect(has(refusal(skillNamed("a", "\xff")), "UTF-8") &&
               has(refusal(skillNamed("a", "\xc0\xaf")), "UTF-8") &&
               has(refusal(skillNamed("a", "\xed\xa0\x80")), "UTF-8"),
           "no UTF-8");
}

void testStore(const fs::path& folder)
{
    SkillStore store(folder / "skills");
    expect(store.list().empty(), "no folder, no skills");
    store.save(skillNamed("score"));
    store.save(skillNamed("ball"));
    store.setActive("score", false);
    store.save(skillNamed("score", "Look three times."));
    std::vector<Skill> skills = store.list();
    expect(skills.size() == 2 && skills[0].name == "ball" && skills[0].active &&
               skills[1].instructions == "Look three times." && !skills[1].active,
           "saved, replaced and still off, by name");
    store.setActive("score", true);
    expect(store.find("score")->active && !store.find("other"), "on again");
    fs::create_directories(store.folder() / "broken");
    write(store.folder() / "broken" / "SKILL.md", "Hello");
    fs::create_directories(store.folder() / "other-name");
    write(store.folder() / "other-name" / "SKILL.md", skillNamed("ball"));
    std::vector<std::string> problems;
    expect(store.list(&problems).size() == 2 && problems.size() == 2, "others are named");
    fs::remove_all(store.folder() / "broken");
    fs::remove_all(store.folder() / "other-name");
    write(store.folder() / "ball" / "notes.txt", "mine");
    store.remove("ball");
    store.remove("score");
    expect(store.list().empty() && !fs::exists(store.folder() / "score") &&
               fs::exists(store.folder() / "ball" / "notes.txt"),
           "deleted; the author's other files stay");

    const fs::path file = folder / pathFromUtf8("sk\xc3\xaell.md");
    writeSkillFile(file, parseSkill(skillNamed("a")));
    writeSkillFile(file, parseSkill(skillNamed("b")));
    expect(readSkillFile(file).name == "b", "a file of a skill is replaced");
    write(folder / "letter.md", "Dear");
    bool refused = false;
    try {
        writeSkillFile(folder / "letter.md", parseSkill(skillNamed("a")));
    } catch (const SkillError&) {
        refused = true;
    }
    expect(refused, "another file is not");
}

void testWindows(const fs::path& folder)
{
    ColorizingDMDEditorAPI api{};
    api.version = 20;
    api.GetProjectInfo = &projectInfo;
    api.GetCurrentFrame = &noFrame;
    api.GetSelectedFrames = &noFrames;
    api.GetReleaseTerms = &canSign;
    api.GetSection = &noSection;
    api.ShowLiveForm = &showLiveForm;
    api.GetFormValue = &formValue;
    api.SetFormField = &setFormField;
    api.ShowMessage = &showMessage;
    api.ShowStatus = &showStatus;
    SkillStore store(folder / "windows");
    SkillWindows windows(&api, 1, store);
    useSkills(&store, &windows);
    const Editor editor(&api, 1, [](const std::function<void()>& work) { work(); });
    const auto text = [](const json& result) {
        return result["content"][0]["text"].get<std::string>();
    };
    const auto call = [&editor](const std::string& name, const json& arguments = json::object()) {
        return callTool(editor, name, arguments);
    };

    // The assistant proposes one.
    const json proposal{{"name", "score-screens"},
                        {"description", "Colors scores"},
                        {"instructions", "Look at <b>digits</b>."}};
    expect(has(text(call("list_skills")), "no skills"), "none yet");
    json bad = proposal;
    bad["name"] = "Score Screens";
    expect(call("save_skill", bad).value("isError", false) && !g_form,
           "a wrong name is told to the assistant");
    expect(!call("save_skill", proposal).value("isError", false) && shows("Save Skill") &&
               store.list().empty(),
           "the author is asked, nothing is saved yet");
    expect(call("save_skill", proposal).value("isError", false), "one window at a time");
    close(CDMDPI_FORM_CANCELLED);
    expect(store.list().empty() && !g_form, "discarded");
    call("save_skill", proposal);
    enter("skillAuthor", "Ann");
    enter("skillText", "Look at digits first.");
    enter("skillName", "No Name");
    close(CDMDPI_FORM_ACCEPTED);
    expect(has(g_message, "lower-case") && shows("Save Skill") &&
               g_form->values["skillText"] == "Look at digits first." &&
               g_form->values["skillAuthor"] == "Ann" && store.list().empty(),
           "a wrong name: asked again, with what the author wrote");
    enter("skillName", "score-screens");
    close(CDMDPI_FORM_ACCEPTED);
    expect(store.find("score-screens")->instructions == "Look at digits first." &&
               store.find("score-screens")->author == "Ann" &&
               store.find("score-screens")->license == "CC BY 4.0",
           "saved as the author left it");

    // What the assistant gets.
    expect(has(text(call("list_skills")), "Colors scores") &&
               has(text(call("project_summary")), "authorSkills") &&
               has(text(call("get_skill", {{"name", "score-screens"}})), "Look at digits first.") &&
               has(text(call("get_skill", {{"name", "score-screens"}})), "does not replace"),
           "named and read");
    expect(promptList().size() == 1 &&
               has(skillPrompt("score-screens", {{"task", "frame 7"}})["messages"][0]["content"]
                              ["text"],
                   "The author's task: frame 7"),
           "and started by name");

    // Off: only with OK.
    windows.showList();
    expect(shows("Skills") && g_form->values["skillActive"] == "1" &&
               g_form->values["skillText"] == store.find("score-screens")->text,
           "the list with its text");
    enter("skillActive", "0");
    close(CDMDPI_FORM_CANCELLED);
    expect(store.find("score-screens")->active, "Cancel keeps it on");
    windows.showList();
    enter("skillActive", "0");
    close(CDMDPI_FORM_ACCEPTED);
    expect(!store.find("score-screens")->active && promptList().empty() &&
               call("get_skill", {{"name", "score-screens"}}).value("isError", false) &&
               text(call("project_summary")).find("authorSkills") == std::string::npos,
           "turned off, the assistant gets nothing of it");

    // Import: what was shown is what is saved.
    const fs::path file = folder / "import.md";
    write(file, skillNamed("ball", "<i>Ball</i>"));
    windows.showList();
    close(CDMDPI_FORM_BUTTON);
    expect(shows("Import Skill") && g_form->consent, "with consent");
    enter("skillImport", pathToUtf8(folder / "nothing.md"));
    expect(has(g_form->labels["skillAbout"], "There is no file"), "no such file");
    close(CDMDPI_FORM_ACCEPTED);
    expect(has(g_message, "Nothing was imported") && shows("Skills") && store.list().size() == 1,
           "nothing to import");
    close(CDMDPI_FORM_BUTTON);
    expect(g_form->values["skillImport"].empty(), "not the file of the last time");
    enter("skillImport", pathToUtf8(file));
    expect(g_form->values["skillText"] == skillNamed("ball", "<i>Ball</i>") &&
               has(g_form->labels["skillAbout"], "Author: Ann"),
           "all of the text is shown");
    write(file, skillNamed("ball", "Changed meanwhile"));
    close(CDMDPI_FORM_ACCEPTED);
    expect(store.find("ball")->instructions == "<i>Ball</i>" && shows("Skills") &&
               g_form->values["skill"] == "ball",
           "saved as shown, and selected in the list");
    close(CDMDPI_FORM_BUTTON);
    enter("skillImport", pathToUtf8(file));
    expect(has(g_form->labels["skillAbout"], "replaces your skill"), "a known one replaces it");
    close(CDMDPI_FORM_CANCELLED);
    expect(store.find("ball")->instructions == "<i>Ball</i>", "not without Import");

    // Export, with what the author takes out for the others.
    enter("skill", "ball");
    close(CDMDPI_FORM_BUTTON + 1);
    expect(shows("Export Skill"), "the export");
    const std::string target = pathToUtf8(folder / "out.skill.md");
    enter("skillExport", target);
    enter("skillText", "---\nname: ball\ndescription: d\n---\nBall");
    close(CDMDPI_FORM_ACCEPTED);
    expect(has(g_message, "Name the author") && shows("Export Skill") &&
               g_form->values["skillExport"] == target && !fs::exists(folder / "out.skill.md"),
           "no author and no license: asked again");
    enter("skillText", skillNamed("ball", "Public"));
    close(CDMDPI_FORM_ACCEPTED);
    expect(readSkillFile(folder / "out.skill.md").instructions == "Public" &&
               store.find("ball")->instructions == "<i>Ball</i>" && shows("Skills"),
           "written, the author's own stays");

    // A changed skill of another author stays theirs.
    close(CDMDPI_FORM_CANCELLED);
    g_settings["skillAuthor"] = "Bob";
    call("save_skill", {{"name", "ball"}, {"description", "d"}, {"instructions", "New"}});
    expect(g_form->values["skillAuthor"] == "Ann" && g_form->values["skillLicense"] == "CC0",
           "its author and license");
    close(CDMDPI_FORM_CANCELLED);

    windows.showList();
    enter("skill", "ball");
    close(CDMDPI_FORM_BUTTON + 2);
    expect(shows("Delete Skill"), "asked before deleting");
    close(CDMDPI_FORM_CANCELLED);
    expect(store.find("ball").has_value() && shows("Skills"), "kept");
    enter("skill", "ball");
    close(CDMDPI_FORM_BUTTON + 2);
    close(CDMDPI_FORM_ACCEPTED);
    expect(!store.find("ball") && store.find("score-screens"), "deleted, that one only");
    close(CDMDPI_FORM_CANCELLED);

    api.version = 19;
    expect(has(text(call("save_skill", proposal)), "needs editor API version 20") && !g_form &&
               !call("list_skills").value("isError", false),
           "an older editor");
    useSkills(nullptr, nullptr);
}

}  // namespace

void runSkillsTests()
{
    const fs::path folder =
        fs::temp_directory_path() / ("aiassist-skills-" + std::to_string(std::random_device{}()));
    fs::create_directories(folder);
    testTexts();
    testStore(folder);
    testWindows(folder);
    fs::remove_all(folder);
    std::cout << "skills tests passed\n";
}

#include "SkillWindows.h"

#include <algorithm>
#include <utility>

namespace aiassist {

namespace {

constexpr const char* kFileFilters = "Skills (*.md)\nAll files (*)";
constexpr const char* kDefaultLicense = "CC BY 4.0";

ColorizingDMDFormField field(const char* key, const char* label, uint32_t kind,
                             const char* value = nullptr, const char* help = nullptr,
                             uint32_t flags = 0, const char* choices = nullptr)
{
    return ColorizingDMDFormField{key, label, kind, value, choices, help, flags, nullptr, 0};
}

std::string orNone(const std::string& text)
{
    return text.empty() ? "not named" : text;
}

// A note shows markup, and the text can come from elsewhere.
std::string plain(const std::string& text)
{
    std::string result;
    for (const char letter : text) {
        result += letter == '<' ? "\xe2\x80\xb9" : std::string(1, letter);
    }
    return result;
}

std::string about(const Skill& skill)
{
    return plain(skill.description + "\n\nAuthor: " + orNone(skill.author) +
                 "\nLicense: " + orNone(skill.license));
}

}  // namespace

SkillWindows::SkillWindows(const ColorizingDMDEditorAPI* api, uint32_t endpointId,
                           SkillStore& store)
    : m_api(api)
    , m_endpoint(endpointId)
    , m_store(store)
{
}

void SkillWindows::showList(const std::string& selected)
{
    std::vector<std::string> problems;
    m_skills = m_store.list(&problems);
    std::string note =
        m_skills.empty()
            ? "You have no skills yet. A skill tells the assistant how you work, for example how "
              "you colorize score screens. Ask it to save one (\"save how we did the score "
              "screens as a skill\"), or take one of another author."
            : "What you told the assistant about how you work. It uses a skill when it fits, or "
              "when you name it.";
    for (const std::string& problem : problems) {
        note += "\n\nNot read: " + plain(problem);
    }
    std::vector<ColorizingDMDFormField> fields{field(nullptr, note.c_str(), CDMDPI_FIELD_NOTE)};
    std::vector<const char*> buttons;
    const bool store = m_api->version >= kSkillStoreApi;
    if (store) {
        buttons.push_back("Store...");
    }
    buttons.push_back("Import...");
    std::string choices;
    if (!m_skills.empty()) {
        for (const Skill& skill : m_skills) {
            choices += skill.name + '\n';
        }
        fields.push_back(field("skill", "Skill", CDMDPI_FIELD_CHOICE, nullptr, nullptr, 0,
                               choices.c_str()));
        fields.push_back(field("skillActive", "The assistant may use it", CDMDPI_FIELD_CHECKBOX));
        fields.push_back(field("skillAbout", " ", CDMDPI_FIELD_NOTE));
        fields.push_back(field("skillText", "All the assistant is told", CDMDPI_FIELD_LONG_TEXT,
                               nullptr, nullptr, CDMDPI_FORM_DISABLED));
        buttons.push_back("Export...");
        if (store) {
            buttons.push_back("Publish...");
        }
        buttons.push_back("Delete...");
    }
    if (!open(Window::List, "Skills", "OK", buttons, fields) || m_skills.empty()) {
        return;
    }
    if (!selected.empty()) {
        setValue("skill", selected);
    }
    showSelected();
}

void SkillWindows::showSelected()
{
    const std::string name = value("skill");
    for (const Skill& skill : m_skills) {
        if (skill.name == name) {
            setValue("skillActive", skill.active ? "1" : "0");
            setLabel("skillAbout", about(skill));
            setValue("skillText", skill.text);
        }
    }
}

void SkillWindows::showImport()
{
    m_skill.reset();
    const std::vector<ColorizingDMDFormField> fields{
        field(nullptr,
              "A skill tells your assistant what to do. Read all of it before you import it, and "
              "import it only if you trust who wrote it.",
              CDMDPI_FIELD_NOTE),
        field("skillImport", "File", CDMDPI_FIELD_FILE, nullptr, nullptr, 0, kFileFilters),
        field("skillAbout", "Choose the file of a skill.", CDMDPI_FIELD_NOTE),
        field("skillText", "All the assistant is told", CDMDPI_FIELD_LONG_TEXT, nullptr, nullptr,
              CDMDPI_FORM_DISABLED),
        field("skillRead", "I have read it, and my assistant may follow it",
              CDMDPI_FIELD_CONSENT),
    };
    if (open(Window::Import, "Import Skill", "Import", {}, fields)) {
        // Not the file of the last time.
        setValue("skillImport", "");
    }
}

void SkillWindows::readImport()
{
    m_skill.reset();
    std::string text;
    std::string note = "Choose the file of a skill.";
    const std::string file = value("skillImport");
    if (!file.empty()) {
        try {
            m_skill = readSkillFile(pathFromUtf8(file));
            text = m_skill->text;
            note = plain(m_skill->name) + ": " + about(*m_skill);
            if (const std::optional<Skill> known = m_store.find(m_skill->name)) {
                note += known->text == m_skill->text
                            ? "\n\nYou have this skill already."
                            : "\n\nThis replaces your skill of the same name.";
            }
        } catch (const SkillError& error) {
            note = plain(error.what());
        }
    }
    setLabel("skillAbout", note);
    setValue("skillText", text);
}

void SkillWindows::showExport(const Skill& skill)
{
    m_skill = skill;
    const std::string file = pathToUtf8(homeFolder() / (skill.name + ".skill.md"));
    const std::vector<ColorizingDMDFormField> fields{
        field(nullptr,
              "The file is for other authors. Read the text first: it should say how you work, "
              "and nothing about a project or a person that is not meant for others. What you "
              "change here goes into the file only.",
              CDMDPI_FIELD_NOTE),
        field("skillText", "Text", CDMDPI_FIELD_LONG_TEXT, skill.text.c_str()),
        field("skillExport", "File", CDMDPI_FIELD_SAVE_FILE, nullptr, nullptr, 0, kFileFilters),
    };
    if (open(Window::Export, "Export Skill", "Export", {}, fields)) {
        setValue("skillExport", file);
    }
}

void SkillWindows::showDelete(const Skill& skill)
{
    m_skill = skill;
    const std::string note = "Delete the skill " + skill.name +
                             "? This cannot be undone. Export it first if you may need it again, "
                             "or only turn it off.";
    open(Window::Delete, "Delete Skill", "Delete", {},
         {field(nullptr, note.c_str(), CDMDPI_FIELD_NOTE)});
}

bool SkillWindows::propose(const Skill& skill)
{
    const std::optional<Skill> known = m_store.find(skill.name);
    const std::string note =
        std::string("The assistant wrote this skill. Read it and change what you like; it is "
                    "saved only when you press Save.") +
        (known ? "\n\nIt replaces your skill of the same name." : "");
    const std::vector<ColorizingDMDFormField> fields{
        field(nullptr, note.c_str(), CDMDPI_FIELD_NOTE),
        field("skillName", "Name", CDMDPI_FIELD_TEXT, nullptr,
              "Lower-case letters, digits and hyphens"),
        field("skillDescription", "Description", CDMDPI_FIELD_TEXT, nullptr,
              "What it does and when the assistant should use it"),
        field("skillText", "Instructions", CDMDPI_FIELD_LONG_TEXT, skill.instructions.c_str()),
        field("skillAuthor", "Author", CDMDPI_FIELD_TEXT, nullptr,
              "Your name, as other authors should see it if you pass the skill on"),
        field("skillLicense", "License", CDMDPI_FIELD_TEXT, kDefaultLicense,
              "What others may do with it if you pass it on"),
    };
    if (!open(Window::Proposal, "Save Skill", "Save", {}, fields)) {
        return false;
    }
    setValue("skillName", skill.name);
    setValue("skillDescription", skill.description);
    // A changed skill stays its author's; for a new one the fields have what was entered last.
    if (known && !known->author.empty()) {
        setValue("skillAuthor", known->author);
    }
    if (known && !known->license.empty()) {
        setValue("skillLicense", known->license);
    }
    return true;
}

void MSGPIAPI SkillWindows::onChanged(void* userData, const char* key)
{
    static_cast<SkillWindows*>(userData)->changed(key);
}

void MSGPIAPI SkillWindows::onClosed(void* userData, uint32_t result)
{
    static_cast<SkillWindows*>(userData)->closed(result);
}

void SkillWindows::changed(const std::string& key)
{
    if (m_window == Window::Import && key == "skillImport") {
        readImport();
    }
    if (m_window == Window::Store && key == "storeSkill") {
        showStoreSelected();
    }
    if (m_window == Window::List && key == "skill") {
        showSelected();
    }
    if (m_window == Window::List && key == "skillActive") {
        const std::string name = value("skill");
        for (Skill& skill : m_skills) {
            if (skill.name == name) {
                skill.active = value("skillActive") == "1";
            }
        }
    }
}

void SkillWindows::listClosed(uint32_t result)
{
    if (result == CDMDPI_FORM_CANCELLED) {
        return;
    }
    const std::string name = value("skill");
    for (const Skill& skill : m_skills) {
        const std::optional<Skill> kept = m_store.find(skill.name);
        if (kept && kept->active != skill.active) {
            m_store.setActive(skill.name, skill.active);
        }
    }
    const std::string button =
        result >= CDMDPI_FORM_BUTTON && result - CDMDPI_FORM_BUTTON < m_buttons.size()
            ? m_buttons[result - CDMDPI_FORM_BUTTON]
            : std::string();
    if (button == "Store...") {
        openStore();
        return;
    }
    if (button == "Import...") {
        showImport();
        return;
    }
    // As the window showed it.
    const auto selected = std::find_if(m_skills.begin(), m_skills.end(),
                                       [&name](const Skill& skill) { return skill.name == name; });
    if (selected == m_skills.end()) {
        return;
    }
    if (button == "Export...") {
        showExport(*selected);
    } else if (button == "Publish...") {
        showPublish(*selected);
    } else if (button == "Delete...") {
        showDelete(*selected);
    }
}

// ---- The skill store -------------------------------------------------------------------------

void SkillWindows::showPublish(const Skill& skill)
{
    m_skill = skill;
    const std::vector<ColorizingDMDFormField> fields{
        field(nullptr,
              "This sends the skill to the skill store, where the review group reads it. Once "
              "one of them approves it, every author invited to the store can install it. Take "
              "out what is not meant for others; your own skill stays as it is. If your skill is "
              "in the store already, this becomes its next version.",
              CDMDPI_FIELD_NOTE),
        field("skillText", "Text", CDMDPI_FIELD_LONG_TEXT, skill.text.c_str()),
        field("skillPublish",
              "Other authors may see and use it under this license, with my GitHub name",
              CDMDPI_FIELD_CONSENT),
    };
    open(Window::Publish, "Publish Skill", "Publish", {}, fields);
}

void SkillWindows::openStore()
{
    readStoreFile(Request::Catalog, kStoreIndex);
}

const CatalogEntry* SkillWindows::chosenEntry() const
{
    for (const CatalogEntry& entry : m_catalog) {
        if (entry.name == m_chosen) {
            return &entry;
        }
    }
    return nullptr;
}

void SkillWindows::showStore()
{
    const std::string note =
        m_catalog.empty() ? "There are no skills in the store yet. Publish the first one: choose "
                            "one of yours and press Publish..."
                          : "Skills other authors share. You see all of a skill's text before it "
                            "is installed.";
    std::vector<ColorizingDMDFormField> fields{field(nullptr, note.c_str(), CDMDPI_FIELD_NOTE)};
    std::string choices;
    if (m_catalog.empty()) {
        open(Window::Store, "Skill Store", "OK", {}, fields);
        return;
    }
    for (const CatalogEntry& entry : m_catalog) {
        choices += entry.name + '\n';
    }
    fields.push_back(field("storeSkill", "Skill", CDMDPI_FIELD_CHOICE, nullptr, nullptr, 0,
                           choices.c_str()));
    fields.push_back(field("storeAbout", " ", CDMDPI_FIELD_NOTE));
    if (!open(Window::Store, "Skill Store", "Install...", {"Withdraw..."}, fields)) {
        tell("Close the other window of AI Assist first.");
        return;
    }
    if (chosenEntry()) {
        setValue("storeSkill", m_chosen);
    }
    showStoreSelected();
}

void SkillWindows::showStoreSelected()
{
    m_chosen = value("storeSkill");
    const CatalogEntry* entry = chosenEntry();
    if (!entry) {
        return;
    }
    std::string note = entry->description + "\n\nAuthor: " + orNone(entry->author) +
                       "\nPublished by: " + entry->publisher + " (GitHub)" +
                       "\nLicense: " + orNone(entry->license) +
                       "\nVersion: " + std::to_string(entry->version) +
                       (entry->updated.empty() ? "" : ", " + entry->updated) + "\n\n";
    const std::optional<Skill> known = m_store.find(entry->name);
    if (!known) {
        note += "Not installed.";
    } else if (known->storeVersion == 0) {
        note += "You have a skill of this name that is your own or was changed.";
    } else if (known->storeVersion < entry->version) {
        note += "You have version " + std::to_string(known->storeVersion) +
                ": there is a newer one.";
    } else {
        note += "Installed.";
    }
    setLabel("storeAbout", plain(note));
}

void SkillWindows::storeClosed(uint32_t result)
{
    if (result == CDMDPI_FORM_CANCELLED || m_catalog.empty()) {
        showList();
    } else if (result == CDMDPI_FORM_ACCEPTED && chosenEntry()) {
        readStoreFile(Request::Text, catalogPath(m_chosen));
    } else if (result == CDMDPI_FORM_BUTTON && chosenEntry()) {
        showWithdraw();
    }
}

void SkillWindows::showInstall(const std::string& text)
{
    const CatalogEntry* entry = chosenEntry();
    m_skill = parseSkill(text);
    if (!entry || m_skill->name != entry->name) {
        throw SkillError("The skill store has another skill under this name.");
    }
    std::string note = "A skill tells your assistant what to do. Read all of it before you "
                       "install it.\n\n" +
                       plain(m_skill->name) + ": " + about(*m_skill) +
                       plain("\nPublished by: " + entry->publisher + " (GitHub)");
    if (const std::optional<Skill> known = m_store.find(m_skill->name)) {
        note += known->text == m_skill->text ? "\n\nYou have exactly this text already."
                : known->storeVersion > 0
                    ? "\n\nThis replaces the version you have."
                    : "\n\nThis replaces your own skill of the same name. Export it first if you "
                      "want to keep it.";
    }
    const std::vector<ColorizingDMDFormField> fields{
        field(nullptr, note.c_str(), CDMDPI_FIELD_NOTE),
        field("skillText", "All the assistant is told", CDMDPI_FIELD_LONG_TEXT,
              m_skill->text.c_str(), nullptr, CDMDPI_FORM_DISABLED),
        field("skillRead", "I have read it, and my assistant may follow it",
              CDMDPI_FIELD_CONSENT),
    };
    if (!open(Window::Install, "Install Skill", "Install", {}, fields)) {
        tell("Close the other window of AI Assist first.");
    }
}

void SkillWindows::showWithdraw()
{
    const std::string note =
        "Take the skill " + m_chosen +
        " out of the store? Only the author who published it and the review group can. Those who "
        "installed it keep it.";
    open(Window::Withdraw, "Withdraw Skill", "Withdraw", {},
         {field(nullptr, note.c_str(), CDMDPI_FIELD_NOTE)});
}

bool SkillWindows::startRequest(Request request)
{
    if (m_request != Request::None) {
        tell("The skill store has not answered the last request yet. Try again in a moment.");
        return false;
    }
    m_request = request;
    m_api->ShowStatus(m_endpoint, "Asking the skill store...");
    return true;
}

void SkillWindows::readStoreFile(Request request, const std::string& path)
{
    if (startRequest(request) && !m_api->ReadGitHubFile(m_endpoint, kStoreRepository,
                                                        path.c_str(), &onGitHub, this)) {
        m_request = Request::None;
    }
}

void SkillWindows::sendToStore(Request request, const StoreRequest& issue)
{
    if (!startRequest(request)) {
        // Kept for another try.
        if (request == Request::Publish) {
            showPublish(*m_skill);
        }
        return;
    }
    if (!m_api->OpenGitHubIssue(m_endpoint, kStoreRepository, issue.title.c_str(),
                                issue.body.c_str(), &onGitHub, this)) {
        m_request = Request::None;
    }
}

void MSGPIAPI SkillWindows::onGitHub(void* userData, uint32_t result, const char* data,
                                     uint32_t size)
{
    static_cast<SkillWindows*>(userData)->answered(result, std::string(data, size));
}

void SkillWindows::answered(uint32_t result, const std::string& data)
{
    const Request request = std::exchange(m_request, Request::None);
    m_api->ShowStatus(m_endpoint, "");
    try {
        if (result == CDMDPI_GITHUB_DECLINED) {
            throw SkillError("The skill store is on GitHub. It needs you to be signed in and to "
                             "allow AI Assist to use it.");
        }
        if (result == CDMDPI_GITHUB_NOT_FOUND) {
            throw SkillError(request == Request::Catalog
                                 ? "Your GitHub account cannot see the skill store. It is for "
                                   "invited authors: ask the PPUC team for an invitation, and "
                                   "accept the one GitHub sends you."
                                 : "This skill is no longer in the store.");
        }
        if (result != CDMDPI_GITHUB_OK) {
            throw SkillError("The skill store did not answer: " + data);
        }
        switch (request) {
        case Request::Catalog:
            m_catalog = parseCatalog(data);
            showStore();
            break;
        case Request::Text:
            showInstall(data);
            break;
        case Request::Publish:
            tell("The skill was sent to the review group. It is in the store once one of them "
                 "approves it; GitHub tells you about their answer.\n\n" +
                 data);
            break;
        case Request::Withdraw:
            tell("The store was asked to take the skill out. The answer is here in a "
                 "minute:\n\n" +
                 data);
            break;
        case Request::None:
            break;
        }
    } catch (const SkillError& error) {
        // What the author wrote for the store is not lost.
        if (request == Request::Publish) {
            showPublish(*m_skill);
        }
        tell(error.what());
    }
}

void SkillWindows::closed(uint32_t result)
{
    const Window window = std::exchange(m_window, Window::None);
    const bool accepted = result == CDMDPI_FORM_ACCEPTED;
    // The form's values are read before another form takes its place.
    const std::string text = value("skillText");
    try {
        switch (window) {
        case Window::List:
            listClosed(result);
            break;
        case Window::Import:
            if (accepted && !m_skill) {
                tell("Nothing was imported: no skill was chosen.");
            } else if (accepted) {
                m_store.save(m_skill->text);
            }
            showList(accepted && m_skill ? m_skill->name : std::string());
            break;
        case Window::Export:
            if (accepted) {
                const Skill skill = parseSkill(text);
                if (skill.author.empty() || skill.license.empty()) {
                    throw SkillError("Name the author and the license in the head of the text: a "
                                     "line \"author: ...\" and a line \"license: ...\".");
                }
                const std::string file = value("skillExport");
                if (file.empty()) {
                    throw SkillError("Choose a file.");
                }
                writeSkillFile(pathFromUtf8(file), skill);
                m_api->ShowStatus(m_endpoint, ("Skill exported to " + file).c_str());
            }
            showList();
            break;
        case Window::Delete:
            if (accepted) {
                m_store.remove(m_skill->name);
            }
            showList();
            break;
        case Window::Publish:
            if (accepted) {
                // Sent, and shown again when it could not be, as the author changed it.
                m_skill = parseSkill(text);
                sendToStore(Request::Publish, publishRequest(*m_skill));
            } else {
                showList();
            }
            break;
        case Window::Store:
            storeClosed(result);
            break;
        case Window::Install:
            if (accepted) {
                const CatalogEntry* entry = chosenEntry();
                const Skill saved = m_store.save(m_skill->text, entry ? entry->version : 0);
                m_api->ShowStatus(m_endpoint, ("Skill " + saved.name + " installed").c_str());
                showList(saved.name);
            } else {
                showStore();
            }
            break;
        case Window::Withdraw:
            if (accepted) {
                sendToStore(Request::Withdraw, withdrawRequest(m_chosen));
            } else {
                showStore();
            }
            break;
        case Window::Proposal:
            if (accepted) {
                Skill skill;
                skill.name = value("skillName");
                skill.description = value("skillDescription");
                skill.author = value("skillAuthor");
                skill.license = value("skillLicense");
                skill.instructions = text;
                m_skill = skill;
                const Skill saved = m_store.save(skillText(skill));
                m_api->ShowStatus(m_endpoint, ("Skill " + saved.name + " saved").c_str());
            }
            break;
        case Window::None:
            break;
        }
    } catch (const SkillError& error) {
        // Nothing the author wrote is lost.
        if (window == Window::Proposal) {
            const Skill again = *m_skill;
            if (propose(again)) {
                setValue("skillAuthor", again.author);
                setValue("skillLicense", again.license);
            }
        } else if (window == Window::Publish) {
            showPublish(*m_skill);
            setValue("skillText", text);
        } else if (window == Window::Export) {
            const std::string file = value("skillExport");
            showExport(*m_skill);
            setValue("skillText", text);
            setValue("skillExport", file);
        } else {
            showList();
        }
        tell(error.what());
    }
}

bool SkillWindows::open(Window window, const char* title, const char* accept,
                        const std::vector<const char*>& buttons,
                        const std::vector<ColorizingDMDFormField>& fields)
{
    if (m_api->version < kSkillWindowsApi) {
        tell("Skills need a newer version of the editor.");
        return false;
    }
    if (!m_api->ShowLiveForm(m_endpoint, title, accept, buttons.data(),
                             static_cast<uint32_t>(buttons.size()), fields.data(),
                             static_cast<uint32_t>(fields.size()), &onChanged, &onClosed, this)) {
        return false;
    }
    m_window = window;
    m_buttons.assign(buttons.begin(), buttons.end());
    return true;
}

std::string SkillWindows::value(const char* key) const
{
    std::string text(m_api->GetFormValue(m_endpoint, key, nullptr, 0), '\0');
    if (text.empty()) {
        return text;
    }
    m_api->GetFormValue(m_endpoint, key, text.data(), static_cast<uint32_t>(text.size()));
    text.pop_back();
    return text;
}

void SkillWindows::setValue(const char* key, const std::string& value) const
{
    ColorizingDMDFormFieldUpdate update{};
    update.changes = CDMDPI_FORM_SET_VALUE;
    update.value = value.c_str();
    m_api->SetFormField(m_endpoint, key, &update);
}

void SkillWindows::setLabel(const char* key, const std::string& label) const
{
    ColorizingDMDFormFieldUpdate update{};
    update.changes = CDMDPI_FORM_SET_LABEL;
    update.label = label.c_str();
    m_api->SetFormField(m_endpoint, key, &update);
}

void SkillWindows::tell(const std::string& text) const
{
    m_api->ShowMessage(m_endpoint, "AI Assist", plain(text).c_str());
}

}  // namespace aiassist

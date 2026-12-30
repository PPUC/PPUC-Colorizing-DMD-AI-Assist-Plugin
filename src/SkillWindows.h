#pragma once

// The author's side of the skills, as windows of the editor: the list of their skills, reading
// one from a file, writing one to a file, the skill store other authors share theirs in, and
// what the assistant wants to save. No skill gets to the author or away from them but through
// these windows, where they see all of its text.
//
// Everything here runs on the editor's main thread. The windows need editor API version 20, the
// skill store version 21.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ColorizingDMDPlugin.h"

#include "SkillCatalog.h"
#include "Skills.h"

namespace aiassist {

constexpr int kSkillWindowsApi = 20;
constexpr int kSkillStoreApi = 21;

class SkillWindows {
public:
    // store has to outlive the windows, and the windows the plugin's endpoint.
    SkillWindows(const ColorizingDMDEditorAPI* api, uint32_t endpointId, SkillStore& store);
    SkillWindows(const SkillWindows&) = delete;
    SkillWindows& operator=(const SkillWindows&) = delete;

    // The author's skills: turned on and off, imported, exported, deleted. selected: the one
    // shown first, "" for the one shown last.
    void showList(const std::string& selected = {});
    // A skill the assistant wrote, for the author to change, save or discard. Returns false when
    // another window of the plugin is open.
    bool propose(const Skill& skill);

private:
    enum class Window {
        None,
        List,
        Import,
        Export,
        Delete,
        Proposal,
        Publish,
        Store,
        Install,
        Withdraw,
    };
    // What the plugin waits for from GitHub; one request at a time.
    enum class Request { None, Catalog, Text, Publish, Withdraw };

    static void MSGPIAPI onChanged(void* userData, const char* key);
    static void MSGPIAPI onClosed(void* userData, uint32_t result);
    void changed(const std::string& key);
    void closed(uint32_t result);

    void showImport();
    void showExport(const Skill& skill);
    void showDelete(const Skill& skill);
    void listClosed(uint32_t result);
    void showPublish(const Skill& skill);
    // Reads the store's index and shows it.
    void openStore();
    void showStore();
    void showStoreSelected();
    void showInstall(const std::string& text);
    void showWithdraw();
    void storeClosed(uint32_t result);
    [[nodiscard]] const CatalogEntry* chosenEntry() const;

    static void MSGPIAPI onGitHub(void* userData, uint32_t result, const char* data,
                                  uint32_t size);
    void answered(uint32_t result, const std::string& data);
    // False, telling the author, while another request is not answered.
    bool startRequest(Request request);
    void readStoreFile(Request request, const std::string& path);
    void sendToStore(Request request, const StoreRequest& issue);
    void showSelected();
    void readImport();

    bool open(Window window, const char* title, const char* accept,
              const std::vector<const char*>& buttons,
              const std::vector<ColorizingDMDFormField>& fields);
    [[nodiscard]] std::string value(const char* key) const;
    void setValue(const char* key, const std::string& value) const;
    void setLabel(const char* key, const std::string& label) const;
    void tell(const std::string& text) const;

    const ColorizingDMDEditorAPI* m_api;
    uint32_t m_endpoint;
    SkillStore& m_store;
    Window m_window = Window::None;
    // List: the skills shown, active as the author sets it; kept when the window closes.
    std::vector<Skill> m_skills;
    // Import: the skill read, exactly what the window shows. Export, Delete: the one it is for.
    std::optional<Skill> m_skill;
    // The names of the open window's extra buttons.
    std::vector<std::string> m_buttons;
    // The store as last read, and the name of the skill chosen in it.
    std::vector<CatalogEntry> m_catalog;
    std::string m_chosen;
    Request m_request = Request::None;
};

}  // namespace aiassist

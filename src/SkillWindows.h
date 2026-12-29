#pragma once

// The author's side of the skills, as windows of the editor: the list of their skills, reading
// one from a file, writing one to a file, and what the assistant wants to save. No skill gets
// into the store or out of it but through these windows, where the author sees all of its text.
//
// Everything here runs on the editor's main thread. The windows need editor API version 20.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ColorizingDMDPlugin.h"

#include "Skills.h"

namespace aiassist {

constexpr int kSkillWindowsApi = 20;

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
    enum class Window { None, List, Import, Export, Delete, Proposal };

    static void MSGPIAPI onChanged(void* userData, const char* key);
    static void MSGPIAPI onClosed(void* userData, uint32_t result);
    void changed(const std::string& key);
    void closed(uint32_t result);

    void showImport();
    void showExport(const Skill& skill);
    void showDelete(const Skill& skill);
    void listClosed(uint32_t result);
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
};

}  // namespace aiassist

#pragma once

// The author's skills: methods written down for the assistant, such as how they colorize score
// screens. A skill is one text in the format of Claude's skills (SKILL.md: a head with name,
// description, license and metadata, then the instructions), kept as <folder>/<name>/SKILL.md in
// the author's user data. Nothing here needs the editor, and every function of the store can be
// called from any thread.

#include <cstddef>
#include <filesystem>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace aiassist {

// Why a text is no skill, or a file could not be read or written: told to the author.
struct SkillError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Skill {
    std::string name;         // lower-case letters, digits and hyphens
    std::string description;  // what it does and when to use it, one line
    std::string author;       // "" when the text names none
    std::string license;      // "" when the text names none
    std::string instructions;
    // The whole text, as stored and passed on.
    std::string text;
    // Whether the assistant is given it; set by the store.
    bool active = true;
    // The version of the skill store it was installed from, unchanged since; 0 for any other.
    int storeVersion = 0;
};

constexpr std::size_t kMaxSkillBytes = 64 * 1024;

// Whether a skill can have the name.
[[nodiscard]] bool isSkillName(const std::string& name);
// Reads a skill's text. Throws SkillError for a text that is no skill, is too long, or has
// characters that do not show: what the author reads before they accept a skill has to be all
// the assistant gets.
[[nodiscard]] Skill parseSkill(const std::string& text);
// The text of a skill with these parts (text and active are ignored), checked as parseSkill does.
[[nodiscard]] std::string skillText(const Skill& skill);

// Paths come from and go to the editor as UTF-8.
[[nodiscard]] std::filesystem::path pathFromUtf8(const std::string& path);
[[nodiscard]] std::string pathToUtf8(const std::filesystem::path& path);

// A skill as one file, to pass on. Writing replaces only a file that is a skill itself.
[[nodiscard]] Skill readSkillFile(const std::filesystem::path& file);
void writeSkillFile(const std::filesystem::path& file, const Skill& skill);

class SkillStore {
public:
    explicit SkillStore(std::filesystem::path folder);

    // The skills by name. problems, unless null, gets a line for each folder that holds none.
    [[nodiscard]] std::vector<Skill> list(std::vector<std::string>* problems = nullptr) const;
    [[nodiscard]] std::optional<Skill> find(const std::string& name) const;
    // Adds the skill of the text or replaces the one of its name, which stays on or off.
    // storeVersion: its version in the skill store, when it comes from there.
    Skill save(const std::string& text, int storeVersion = 0);
    void setActive(const std::string& name, bool active);
    // Removes the skill. Other files the author put into its folder stay.
    void remove(const std::string& name);
    [[nodiscard]] const std::filesystem::path& folder() const { return m_folder; }

private:
    [[nodiscard]] Skill read(const std::string& name) const;

    std::filesystem::path m_folder;
    mutable std::mutex m_mutex;
};

// The user's home folder, and the folder of the skills in their data; empty when the
// system does not say where.
[[nodiscard]] std::filesystem::path homeFolder();
[[nodiscard]] std::filesystem::path defaultSkillFolder();

}  // namespace aiassist

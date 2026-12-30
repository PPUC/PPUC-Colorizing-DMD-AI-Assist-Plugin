#include "SkillCatalog.h"

#include <algorithm>

#include "nlohmann/json.hpp"

namespace aiassist {

std::vector<CatalogEntry> parseCatalog(const std::string& index)
{
    const nlohmann::json json = nlohmann::json::parse(index, nullptr, false);
    if (!json.is_object() || !json.contains("skills") || !json["skills"].is_array()) {
        throw SkillError("The skill store could not be read.");
    }
    if (const auto format = json.find("format"); format == json.end() || *format != 1) {
        throw SkillError("The skill store needs a newer version of AI Assist.");
    }
    std::vector<CatalogEntry> entries;
    for (const nlohmann::json& item : json["skills"]) {
        try {
            CatalogEntry entry;
            entry.name = item.at("name").get<std::string>();
            entry.description = item.at("description").get<std::string>();
            entry.author = item.at("author").get<std::string>();
            entry.publisher = item.at("publisher").get<std::string>();
            entry.license = item.at("license").get<std::string>();
            entry.version = item.at("version").get<int>();
            entry.updated = item.value("updated", std::string());
            if (isSkillName(entry.name) && entry.version > 0) {
                entries.push_back(std::move(entry));
            }
        } catch (const nlohmann::json::exception&) {
            // Left out.
        }
    }
    std::sort(entries.begin(), entries.end(),
              [](const CatalogEntry& a, const CatalogEntry& b) { return a.name < b.name; });
    return entries;
}

std::string catalogPath(const std::string& name)
{
    return "skills/" + name + "/SKILL.md";
}

StoreRequest publishRequest(const Skill& skill)
{
    if (skill.author.empty() || skill.license.empty()) {
        throw SkillError("Name the author and the license in the head of the text: a line "
                         "\"author: ...\" and a line \"license: ...\".");
    }
    if (skill.text.size() > kMaxPublishedBytes) {
        throw SkillError("The text is too long for the store.");
    }
    // The fence is longer than any row of backticks in the text, so the text cannot end it.
    std::size_t longest = 3;
    std::size_t row = 0;
    for (const char letter : skill.text) {
        row = letter == '`' ? row + 1 : 0;
        longest = std::max(longest, row);
    }
    const std::string fence(longest + 1, '`');
    return {"Publish skill: " + skill.name,
            "Sent from AI Assist, to be published in the skill store.\n\n" + fence +
                "markdown\n" + skill.text + (skill.text.ends_with('\n') ? "" : "\n") + fence +
                "\n"};
}

StoreRequest withdrawRequest(const std::string& name)
{
    return {"Withdraw skill: " + name, "Sent from AI Assist."};
}

}  // namespace aiassist

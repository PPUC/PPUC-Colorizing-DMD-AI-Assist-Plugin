#pragma once

// The skill store: skills authors share, in a private GitHub repository. skills/index.json lists
// them, skills/<name>/SKILL.md is the text. Publishing is an issue in the author's name, which
// the review group approves (the repository's README). Only texts here; SkillWindows makes the
// requests through the editor.

#include <string>
#include <vector>

#include "Skills.h"

namespace aiassist {

constexpr const char* kStoreRepository = "PPUC/colorizing-skills";
constexpr const char* kStoreIndex = "skills/index.json";
// An issue holds 65536 characters.
constexpr std::size_t kMaxPublishedBytes = 60000;

struct CatalogEntry {
    std::string name;
    std::string description;
    std::string author;     // as the text names them
    std::string publisher;  // the GitHub account it came from
    std::string license;
    int version = 0;
    std::string updated;  // YYYY-MM-DD
};

// The entries of the index by name. Throws SkillError for a text that is no index, or one of a
// later format; an entry this version cannot use is left out.
[[nodiscard]] std::vector<CatalogEntry> parseCatalog(const std::string& index);
// The path of a skill's text in the repository.
[[nodiscard]] std::string catalogPath(const std::string& name);

struct StoreRequest {
    std::string title;
    std::string body;
};
// Throws SkillError for a skill without author or license, or one too long for an issue.
[[nodiscard]] StoreRequest publishRequest(const Skill& skill);
[[nodiscard]] StoreRequest withdrawRequest(const std::string& name);

}  // namespace aiassist

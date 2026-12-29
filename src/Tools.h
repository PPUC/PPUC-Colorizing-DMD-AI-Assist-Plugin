#pragma once

// The MCP tools: what the assistant can ask the editor. They run on the editor's main thread
// (McpServer takes care of that).

#include <string>

#include "nlohmann/json.hpp"

#include "Editor.h"
#include "Skills.h"
#include "SkillWindows.h"

namespace aiassist {

// The tools' definitions, for tools/list.
[[nodiscard]] nlohmann::json toolList();

// Runs a tool; the result is an MCP CallToolResult (content, isError).
[[nodiscard]] nlohmann::json callTool(const Editor& editor,
                                      const std::string& name,
                                      const nlohmann::json& arguments);

// Where the author's skills are and the windows that ask the author about them (both null: no
// skills). Set before the first tool runs; they have to outlive the last one.
void useSkills(SkillStore* store, SkillWindows* windows);
// The skills as MCP prompts, which the author can start by name: prompts/list and prompts/get.
// skillPrompt throws std::runtime_error for a skill that is not there or turned off.
[[nodiscard]] nlohmann::json promptList();
[[nodiscard]] nlohmann::json skillPrompt(const std::string& name, const nlohmann::json& arguments);

// What the assistant is told when it connects (the initialize result's instructions).
[[nodiscard]] std::string serverInstructions();

}  // namespace aiassist

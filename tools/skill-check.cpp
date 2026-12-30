// Checks a skill's text as the plugin does when it reads one, for the workflow of the skill
// store: the text on standard input, its parts as JSON on standard output. Fails, saying why on
// standard error, for a text the plugin would refuse, or one without an author or a license.

#include <iostream>
#include <iterator>
#include <string>

#include "nlohmann/json.hpp"

#include "Skills.h"

int main()
{
    const std::string text{std::istreambuf_iterator<char>(std::cin), {}};
    try {
        const aiassist::Skill skill = aiassist::parseSkill(text);
        if (skill.author.empty() || skill.license.empty()) {
            std::cerr << "The head of the text has to name the author and the license.\n";
            return 1;
        }
        std::cout << nlohmann::json{{"name", skill.name},
                                    {"description", skill.description},
                                    {"author", skill.author},
                                    {"license", skill.license},
                                    {"text", skill.text}}
                         .dump()
                  << '\n';
    } catch (const aiassist::SkillError& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}

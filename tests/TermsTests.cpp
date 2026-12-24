// What the tools need before they work: the author's signing key for all of them, and the
// project's fixed license and signature for those that change it. The editor's API is made up
// here and has no project open.

#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>

#include "nlohmann/json.hpp"

#include "Editor.h"
#include "Tools.h"

namespace {

using namespace aiassist;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAIL: terms: " << message << '\n';
        std::exit(1);
    }
}

uint32_t g_terms = 0;
int g_answer = CDMDPI_TERMS_REFUSED;
int g_requests = 0;

int MSGPIAPI noProject(ColorizingDMDProjectInfo*)
{
    return 0;
}
uint32_t MSGPIAPI terms()
{
    return g_terms;
}
int MSGPIAPI request(uint32_t, int askAgain)
{
    expect(askAgain == 0, "a tool never asks an author again who declined");
    ++g_requests;
    return g_answer;
}

}  // namespace

void runTermsTests()
{
    ColorizingDMDEditorAPI api{};
    api.version = 16;
    api.GetProjectInfo = &noProject;
    api.GetReleaseTerms = &terms;
    api.RequestReleaseTerms = &request;
    const Editor editor(&api, 1, [](const std::function<void()>& work) { work(); });
    const auto call = [&editor](const std::string& name,
                                const nlohmann::json& arguments = nlohmann::json::object()) {
        const nlohmann::json result = callTool(editor, name, arguments);
        expect(result.value("isError", false), name + " has no project to work on");
        return result["content"][0]["text"].get<std::string>();
    };
    const auto contains = [](const std::string& text, const std::string& part) {
        return text.find(part) != std::string::npos;
    };

    expect(contains(call("project_summary"), "Settings -> Signing"), "reading needs the key");
    api.version = 15;
    expect(contains(call("project_summary"), "API version 16"), "and a current editor");
    api.version = 16;

    g_terms = CDMDPI_RELEASE_CAN_SIGN;
    const std::string reached = call("project_summary");
    expect(!contains(reached, "Signing") && g_requests == 0,
           "with the key it reads, and asks nothing");
    call("try_identification_changes");
    call("colorize_from_reference");
    expect(g_requests == 0, "nor do changes that are taken back, or a preview");

    const std::vector<std::pair<std::string, nlohmann::json>> changing = {
        {"retheme_apply", nlohmann::json::object()},
        {"apply_identification_changes", nlohmann::json::object()},
        {"run_editor_actions", nlohmann::json::object()},
        {"propose_pictures", nlohmann::json::object()},
        {"colorize_from_reference", {{"review", true}}},
    };
    for (const auto& [name, arguments] : changing) {
        const int before = g_requests;
        g_answer = CDMDPI_TERMS_ASKING;
        expect(contains(call(name, arguments), "asking the author"), name + " waits");
        g_answer = CDMDPI_TERMS_DECLINED;
        expect(contains(call(name, arguments), "declined"), name + " accepts a no");
        g_answer = CDMDPI_TERMS_REFUSED;
        expect(contains(call(name, arguments), "cannot fix"), name + " says why not");
        expect(g_requests == before + 3, name + " asks the editor");
        g_answer = CDMDPI_TERMS_FIXED;
        expect(!contains(call(name, arguments), "Nothing was changed"),
               name + " goes on once the terms are fixed");
    }
    const int before = g_requests;
    g_terms |= CDMDPI_RELEASE_PPUC_DMD_ONLY | CDMDPI_RELEASE_FIXED;
    call("retheme_apply");
    expect(g_requests == before, "a project with fixed terms is not asked about");
    std::cout << "terms tests passed\n";
}

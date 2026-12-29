// The frames' tags (editor API 19): read, used to name frames and changed, on a project made up
// here that an edit batch changes and takes back.

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

#include "Editor.h"
#include "Tools.h"

namespace {

using namespace aiassist;
using nlohmann::json;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAIL: tags: " << message << '\n';
        std::exit(1);
    }
}

constexpr uint32_t kPixels = 128 * 32;
constexpr uint32_t kFrames = 8;
// The section "Car" starts here.
constexpr uint32_t kCar = 5;

using Tags = std::set<std::string>;
struct Project {
    std::vector<Tags> tags = std::vector<Tags>(kFrames);
    std::vector<uint32_t> backgrounds = std::vector<uint32_t>(kFrames, CDMDPI_NONE);
    bool operator==(const Project&) const = default;
};
Project g_project;
Project g_beforeBatch;
int g_recorded = 0;

int MSGPIAPI projectInfo(ColorizingDMDProjectInfo* info)
{
    *info = {};
    info->hasProject = 1;
    info->frameCount = kFrames;
    info->colorCount = 4;
    info->originalWidth = info->sdWidth = 128;
    info->originalHeight = info->sdHeight = 32;
    info->backgroundCount = 1;
    info->sectionCount = 1;
    return 1;
}
int MSGPIAPI frameInfo(uint32_t frame, ColorizingDMDFrameInfo* info)
{
    *info = {};
    info->comparisonMask = CDMDPI_NONE;
    info->triggerId = CDMDPI_NONE;
    info->background = g_project.backgrounds[frame];
    info->section = frame >= kCar ? 0 : CDMDPI_NONE;
    return 1;
}
uint32_t MSGPIAPI originalFrame(uint32_t frame, uint8_t* pixels, uint32_t capacity,
                                uint32_t* width, uint32_t* height)
{
    if (width) {
        *width = 128;
    }
    if (height) {
        *height = 32;
    }
    if (pixels && capacity >= kPixels) {
        std::fill(pixels, pixels + kPixels, uint8_t{0});
        pixels[frame] = 3;
    }
    return kPixels;
}
int MSGPIAPI section(uint32_t index, char* name, uint32_t capacity, uint32_t* first)
{
    if (index != 0 || capacity < 4) {
        return 0;
    }
    std::copy_n("Car", 4, name);
    *first = kCar;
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
uint32_t MSGPIAPI terms()
{
    return CDMDPI_RELEASE_CAN_SIGN | CDMDPI_RELEASE_PPUC_DMD_ONLY | CDMDPI_RELEASE_FIXED;
}
int MSGPIAPI beginEdit(uint32_t, const char*)
{
    g_beforeBatch = g_project;
    return 1;
}
int MSGPIAPI endEdit(uint32_t, int apply)
{
    if (apply) {
        ++g_recorded;
    } else {
        g_project = g_beforeBatch;
    }
    return 1;
}
int MSGPIAPI setFrameBackground(uint32_t, uint32_t frame, uint32_t background)
{
    g_project.backgrounds[frame] = background;
    return 1;
}
uint32_t MSGPIAPI frameTags(uint32_t frame, char* tags, uint32_t capacity)
{
    std::string text;
    for (const std::string& tag : g_project.tags[frame]) {
        text += (text.empty() ? "" : ", ") + tag;
    }
    if (tags && capacity > text.size()) {
        std::memcpy(tags, text.c_str(), text.size() + 1);
    }
    return static_cast<uint32_t>(text.size() + 1);
}
Tags parsed(const char* text)
{
    Tags tags;
    std::istringstream list(text);
    std::string tag;
    while (std::getline(list, tag, ',')) {
        tags.insert(tag.substr(tag.find_first_not_of(' ')));
    }
    return tags;
}
int MSGPIAPI changeFrameTags(uint32_t, const uint32_t* frames, uint32_t count, const char* add,
                             const char* remove)
{
    for (uint32_t index = 0; index < count; ++index) {
        Tags& tags = g_project.tags[frames[index]];
        for (const std::string& tag : parsed(remove)) {
            tags.erase(tag);
        }
        tags.merge(parsed(add));
    }
    return 1;
}

}  // namespace

void runTagsTests()
{
    ColorizingDMDEditorAPI api{};
    api.version = 19;
    api.GetProjectInfo = &projectInfo;
    api.GetFrameInfo = &frameInfo;
    api.GetOriginalFrame = &originalFrame;
    api.GetSection = &section;
    api.GetCurrentFrame = &noFrame;
    api.GetSelectedFrames = &noFrames;
    api.GetReleaseTerms = &terms;
    api.BeginEdit = &beginEdit;
    api.EndEdit = &endEdit;
    api.SetFrameBackground = &setFrameBackground;
    api.GetFrameTags = &frameTags;
    api.ChangeFrameTags = &changeFrameTags;
    const Editor editor(&api, 1, [](const std::function<void()>& work) { work(); });
    const auto text = [](const json& result) {
        return result["content"][0]["text"].get<std::string>();
    };
    const auto has = [&text](const json& result, const std::string& part) {
        const bool found = text(result).find(part) != std::string::npos;
        if (!found) {
            std::cerr << "answer: " << text(result) << '\n';
        }
        return found;
    };
    const auto apply = [&editor](const json& changes) {
        return callTool(editor, "apply_identification_changes", {{"changes", changes}});
    };
    const auto refused = [&](const json& change, const std::string& reason) {
        const Project before = g_project;
        const int recorded = g_recorded;
        // Behind a change that is made: it has to be taken back with it.
        const json result = apply(json::array(
            {{{"op", "set_frame_background"}, {"frame", 0}, {"background", 0}}, change}));
        return result.value("isError", false) && g_project == before && g_recorded == recorded &&
               has(result, reason);
    };
    g_project.tags[1] = {"Bonus", "Multiball"};
    g_project.tags[4] = {"Multiball"};
    g_project.tags[6] = {"Multiball"};

    // Reading.
    const json summary = json::parse(text(callTool(editor, "project_summary", json::object())));
    expect(summary["tags"] == json{{"Bonus", 1}, {"Multiball", 3}},
           "the summary counts the frames of each tag");
    json result = callTool(editor, "list_frames", json::object());
    expect(has(result, "\n1 | ") && has(result, "| - | Bonus, Multiball\n") &&
               has(result, "| Car | Multiball\n") && has(result, "| Car | -\n"),
           "every frame with its tags");
    result = callTool(editor, "list_frames", {{"tag", "Multiball"}, {"count", 2}});
    expect(has(result, "\n1 | ") && has(result, "\n4 | ") && has(result, "(1 more frames from 6)") &&
               text(result).find("\n6 | ") == std::string::npos &&
               text(result).find("\n2 | ") == std::string::npos,
           "the frames of a tag, in pages");
    result = callTool(editor, "list_frames", {{"tag", "Multiball"}, {"start", 6}});
    expect(has(result, "\n6 | ") && text(result).find("\n4 | ") == std::string::npos,
           "and the next page");
    result = callTool(editor, "list_frames", {{"tag", "Wizard"}});
    expect(result.value("isError", false) && has(result, "The project's tags: Bonus, Multiball."),
           "a tag no frame has: the tags there are");
    result = callTool(editor, "get_contact_sheet", {{"tag", "Multiball"}});
    expect(has(result, "tagged 'Multiball'") && has(result, ": 1 4 6 (Car)."),
           "its frames pictured");
    result = callTool(editor, "get_contact_sheet", {{"tag", "Multiball"}, {"section", "Car"}});
    expect(has(result, "row 1: 6 (Car)."), "those of a section");
    result = callTool(editor, "varying_regions", {{"tag", "Multiball"}});
    expect(has(result, "of 3 frames differ"), "an analysis of a tag's frames");

    // Naming frames by a tag, and by the tag an earlier change of the call gave.
    result = apply(json::array(
        {{{"op", "change_tags"}, {"frames", {0, 6}}, {"add_tags", {"review required"}}},
         {{"op", "set_frame_background"}, {"tag", "review required"}, {"background", 0}}}));
    expect(!result.value("isError", false) && g_recorded == 1 &&
               g_project.tags[0] == Tags{"review required"} &&
               g_project.tags[6] == Tags{"Multiball", "review required"} &&
               g_project.backgrounds[0] == 0 && g_project.backgrounds[6] == 0 &&
               g_project.backgrounds[1] == CDMDPI_NONE &&
               has(result, "2 frames: tagged 'review required'"),
           "frames tagged and named by the tag, one step");
    result = apply(json::array({{{"op", "change_tags"},
                                 {"tag", "Multiball"},
                                 {"section", "Car"},
                                 {"add_tags", {"done"}},
                                 {"remove_tags", {"review required", "Multiball"}}}}));
    expect(!result.value("isError", false) && g_project.tags[6] == Tags{"done"} &&
               g_project.tags[4] == Tags{"Multiball"} && g_project.tags[7].empty(),
           "the frames of a section with the tag, one tag for others");

    expect(refused({{"op", "change_tags"}, {"frame", 0}}, "needs add_tags or remove_tags"),
           "no tag named");
    expect(refused({{"op", "change_tags"}, {"frame", 0}, {"add_tags", {"a, b"}}},
                   "without commas"),
           "a tag with a comma");
    expect(refused({{"op", "change_tags"}, {"frame", 0}, {"add_tags", {" "}}}, "A tag is"),
           "an empty tag");
    expect(refused({{"op", "change_tags"}, {"add_tags", {"a"}}}, "names no frame"),
           "no frame named");
    expect(refused({{"op", "change_tags"}, {"tag", "Wizard"}, {"add_tags", {"a"}}},
                   "No frame has the tag 'Wizard'"),
           "a tag no frame has");
    expect(refused({{"op", "change_tags"}, {"frame", 0}, {"tag", "done"}, {"add_tags", {"a"}}},
                   "by frame alone"),
           "a frame and a tag");

    // An older editor.
    api.version = 18;
    api.GetFrameTags = nullptr;
    expect(refused({{"op", "change_tags"}, {"frame", 0}, {"add_tags", {"a"}}},
                   "needs editor API version 19"),
           "an editor of version 18 is named as too old");
    result = callTool(editor, "list_frames", {{"tag", "Multiball"}});
    expect(result.value("isError", false) && has(result, "editor API version 19"),
           "also when reading");
    expect(!callTool(editor, "list_frames", json::object()).value("isError", false) &&
               !json::parse(text(callTool(editor, "project_summary", json::object())))
                    .contains("tags"),
           "the rest works there without tags");
    std::cout << "tags tests passed\n";
}

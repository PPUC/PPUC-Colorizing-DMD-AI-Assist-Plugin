// The changes add_background, set_frame_background and set_background_mask: what they ask of the
// editor, made up here as a project of a few frames that an edit batch changes and takes back.

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <iostream>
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
        std::cerr << "FAIL: backgrounds: " << message << '\n';
        std::exit(1);
    }
}

constexpr uint32_t kSd = 128 * 32;
constexpr uint32_t kHd = 256 * 64;
constexpr uint32_t kFrames = 50;
// The frame that has HD.
constexpr uint32_t kHdFrame = 3;

struct Background {
    std::vector<uint16_t> sd;
    std::vector<uint16_t> hd;
    bool operator==(const Background&) const = default;
};
struct Project {
    std::vector<Background> backgrounds{Background{std::vector<uint16_t>(kSd, 1), {}}};
    std::vector<uint32_t> frameBackgrounds = std::vector<uint32_t>(kFrames, CDMDPI_NONE);
    std::vector<std::vector<uint8_t>> sdMasks = std::vector<std::vector<uint8_t>>(kFrames);
    std::vector<std::vector<uint8_t>> hdMasks = std::vector<std::vector<uint8_t>>(kFrames);
    bool operator==(const Project&) const = default;
};
Project g_project;
Project g_beforeBatch;
// The project while libserum ran on it.
Project g_run;
int g_recorded = 0;

int MSGPIAPI projectInfo(ColorizingDMDProjectInfo* info)
{
    *info = {};
    info->hasProject = 1;
    info->frameCount = kFrames;
    info->colorCount = 4;
    info->originalWidth = info->sdWidth = 128;
    info->originalHeight = info->sdHeight = 32;
    info->hdWidth = 256;
    info->hdHeight = 64;
    info->backgroundCount = static_cast<uint32_t>(g_project.backgrounds.size());
    info->sectionCount = 1;
    return 1;
}
int MSGPIAPI frameInfo(uint32_t frame, ColorizingDMDFrameInfo* info)
{
    *info = {};
    info->comparisonMask = CDMDPI_NONE;
    info->background = g_project.frameBackgrounds[frame];
    info->hasHd = frame == kHdFrame ? 1 : 0;
    info->section = frame >= 45 ? 0 : CDMDPI_NONE;
    return 1;
}
uint32_t MSGPIAPI originalFrame(uint32_t, uint8_t* pixels, uint32_t capacity, uint32_t* width,
                                uint32_t* height)
{
    if (width) {
        *width = 128;
    }
    if (height) {
        *height = 32;
    }
    if (pixels && capacity >= kSd) {
        std::fill(pixels, pixels + kSd, uint8_t{0});
    }
    return kSd;
}
uint32_t MSGPIAPI colorizedFrame(uint32_t frame, int hd, uint16_t* pixels, uint32_t capacity,
                                 uint32_t* width, uint32_t* height)
{
    const uint32_t count = hd ? kHd : kSd;
    if (hd && frame != kHdFrame) {
        return 0;
    }
    if (width) {
        *width = hd ? 256 : 128;
    }
    if (height) {
        *height = hd ? 64 : 32;
    }
    for (uint32_t index = 0; pixels && capacity >= count && index < count; ++index) {
        pixels[index] = static_cast<uint16_t>(frame * 1000 + index % 500 + (hd ? 7 : 0));
    }
    return count;
}
int MSGPIAPI section(uint32_t index, char* name, uint32_t capacity, uint32_t* first)
{
    if (index != 0 || capacity < 4) {
        return 0;
    }
    std::copy_n("Car", 4, name);
    *first = 45;
    return 1;
}
uint32_t MSGPIAPI terms()
{
    return CDMDPI_RELEASE_CAN_SIGN | CDMDPI_RELEASE_PPUC_DMD_ONLY | CDMDPI_RELEASE_FIXED;
}
int MSGPIAPI request(uint32_t, int)
{
    return CDMDPI_TERMS_FIXED;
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
    if (background != CDMDPI_NONE && background >= g_project.backgrounds.size()) {
        return 0;
    }
    g_project.frameBackgrounds[frame] = background;
    return 1;
}
uint32_t MSGPIAPI addBackground(uint32_t, const uint16_t* sd, uint32_t sdCount, const uint16_t* hd,
                                uint32_t hdCount)
{
    if (!sd || sdCount != kSd || (hd ? hdCount != kHd : hdCount != 0)) {
        return CDMDPI_NONE;
    }
    Background background;
    background.sd.assign(sd, sd + sdCount);
    if (hd) {
        background.hd.assign(hd, hd + hdCount);
    }
    g_project.backgrounds.push_back(std::move(background));
    return static_cast<uint32_t>(g_project.backgrounds.size()) - 1;
}
int MSGPIAPI setBackgroundMask(uint32_t, uint32_t frame, int hd, const uint8_t* pixels,
                               uint32_t count)
{
    if (count != (hd ? kHd : kSd)) {
        return 0;
    }
    (hd ? g_project.hdMasks : g_project.sdMasks)[frame].assign(pixels, pixels + count);
    return 1;
}
int MSGPIAPI runOriginals(const uint8_t*, uint32_t count, int, ColorizingDMDRuntimeResult* results,
                          uint16_t*)
{
    g_run = g_project;
    std::fill(results, results + count, ColorizingDMDRuntimeResult{});
    return 1;
}

// Rows that let the background show but in one column.
json rowsWithout(uint32_t column, uint32_t width = 128, uint32_t height = 32)
{
    std::string row(width, '#');
    row[column] = '.';
    return json(std::vector<std::string>(height, row));
}

}  // namespace

void runBackgroundsTests()
{
    ColorizingDMDEditorAPI api{};
    api.version = 18;
    api.GetProjectInfo = &projectInfo;
    api.GetFrameInfo = &frameInfo;
    api.GetOriginalFrame = &originalFrame;
    api.GetColorizedFrame = &colorizedFrame;
    api.GetSection = &section;
    api.GetReleaseTerms = &terms;
    api.RequestReleaseTerms = &request;
    api.BeginEdit = &beginEdit;
    api.EndEdit = &endEdit;
    api.SetFrameBackground = &setFrameBackground;
    api.AddBackground = &addBackground;
    api.SetBackgroundMask = &setBackgroundMask;
    api.RunOriginals = &runOriginals;
    const Editor editor(&api, 1, [](const std::function<void()>& work) { work(); });
    const auto text = [](const json& result) {
        return result["content"][0]["text"].get<std::string>();
    };
    const auto apply = [&editor](const json& changes) {
        return callTool(editor, "apply_identification_changes", {{"changes", changes}});
    };
    const auto refused = [&](const json& change, const std::string& reason) {
        const Project before = g_project;
        const int recorded = g_recorded;
        // Behind a change that is made: it has to be taken back with it.
        const json result = apply(json::array(
            {{{"op", "set_frame_background"}, {"frame", 9}, {"background", 0}}, change}));
        const bool ok = result.value("isError", false) && g_project == before &&
                        g_recorded == recorded &&
                        text(result).find(reason) != std::string::npos;
        if (!ok) {
            std::cerr << "answer: " << text(result) << '\n';
        }
        return ok;
    };

    // One call: a background from a frame, given to 45 frames, each with a mask of its own.
    std::vector<uint32_t> frames;
    for (uint32_t frame = 0; frame < 45; ++frame) {
        frames.push_back(frame);
    }
    json changes = json::array({{{"op", "add_background"}, {"like_frame", kHdFrame}, {"hd", true}},
                                {{"op", "set_frame_background"},
                                 {"frames", frames},
                                 {"background", 1}}});
    for (uint32_t frame : frames) {
        changes.push_back(
            {{"op", "set_background_mask"}, {"frame", frame}, {"rows", rowsWithout(frame)}});
    }
    changes.push_back({{"op", "set_background_mask"},
                       {"frames", {kHdFrame}},
                       {"plane", "hd"},
                       {"areas", {{{"x", 10}, {"y", 5}, {"width", 2}, {"height", 1}}}}});
    const Project untouched = g_project;
    const auto isMade = [&](const Project& project) {
        std::vector<uint16_t> sd(kSd);
        std::vector<uint16_t> hd(kHd);
        colorizedFrame(kHdFrame, 0, sd.data(), kSd, nullptr, nullptr);
        colorizedFrame(kHdFrame, 1, hd.data(), kHd, nullptr, nullptr);
        bool made = project.backgrounds.size() == 2 && project.backgrounds[1].sd == sd &&
                    project.backgrounds[1].hd == hd;
        for (uint32_t frame : frames) {
            made = made && project.frameBackgrounds[frame] == 1 &&
                   project.sdMasks[frame].size() == kSd;
            for (uint32_t index = 0; made && index < kSd; ++index) {
                made = project.sdMasks[frame][index] == (index % 128 == frame ? 0 : 1);
            }
        }
        // The area in original pixels is twice as large on the HD plane.
        made = made && project.hdMasks[kHdFrame].size() == kHd;
        for (uint32_t index = 0; made && index < kHd; ++index) {
            const uint32_t x = index % 256;
            const uint32_t y = index / 256;
            made = project.hdMasks[kHdFrame][index] ==
                   (x >= 20 && x < 24 && y >= 10 && y < 12 ? 1 : 0);
        }
        return made && project.frameBackgrounds[45] == CDMDPI_NONE;
    };
    json result = callTool(editor, "try_identification_changes",
                           {{"changes", changes}, {"sequence", {0}}, {"pictures", false}});
    expect(!result.value("isError", false) && isMade(g_run), "tried, libserum runs on them");
    expect(g_project == untouched && g_recorded == 0, "and they are taken back");
    result = apply(changes);
    expect(!result.value("isError", false) && isMade(g_project) && g_recorded == 1,
           "applied as one step");
    expect(text(result).find("new background 1") != std::string::npos &&
               text(result).find("45 frames: background 1") != std::string::npos,
           "and told");

    // A black one for a section, and none again.
    result = apply(json::array({{{"op", "add_background"}},
                                {{"op", "set_frame_background"},
                                 {"section", "Car"},
                                 {"background", 2}},
                                {{"op", "set_frame_background"},
                                 {"frame", 0},
                                 {"background", nullptr}}}));
    expect(!result.value("isError", false) &&
               g_project.backgrounds[2] == Background{std::vector<uint16_t>(kSd, 0), {}} &&
               g_project.frameBackgrounds[45] == 2 && g_project.frameBackgrounds[49] == 2 &&
               g_project.frameBackgrounds[44] == 1 &&
               g_project.frameBackgrounds[0] == CDMDPI_NONE,
           "a black background without HD, by section, and a frame without one");

    expect(refused({{"op", "add_background"}, {"like_frame", 0}, {"hd", true}}, "no HD picture"),
           "HD like a frame without HD is refused");
    expect(refused({{"op", "add_background"}, {"like_frame", 99}}, "does not exist"),
           "a frame that does not exist");
    expect(refused({{"op", "set_frame_background"}, {"frame", 0}, {"background", 3}},
                   "Background 3 does not exist"),
           "a background that does not exist");
    expect(refused({{"op", "set_frame_background"}, {"frame", 0}}, "background"),
           "no background named");
    expect(refused({{"op", "set_frame_background"}, {"background", 0}}, "names no frame"),
           "no frame named");
    expect(refused({{"op", "set_background_mask"},
                    {"frame", 0},
                    {"plane", "hd"},
                    {"rows", rowsWithout(0, 256, 64)}},
                   "has no HD"),
           "an HD mask for a frame without HD");
    expect(refused({{"op", "set_background_mask"}, {"frame", 0}, {"rows", {"##"}}}, "32 rows"),
           "too few rows");
    expect(refused({{"op", "set_background_mask"},
                    {"frame", 0},
                    {"rows", rowsWithout(0, 127)}},
                   "128 characters"),
           "rows too short");
    expect(refused({{"op", "set_background_mask"}, {"frame", 0}}, "either rows or areas"),
           "a mask without pixels");

    // An older editor.
    api.version = 17;
    expect(refused({{"op", "add_background"}}, "needs editor API version 18") &&
               refused({{"op", "set_background_mask"}, {"frame", 0}, {"rows", rowsWithout(0)}},
                       "needs editor API version 18"),
           "an editor of version 17 is named as too old");
    std::cout << "backgrounds tests passed\n";
}

// The change apply_dump_proposal with a proposal by scenes (version 2): what it asks of the
// editor, made up here as a project of six frames of 4x2 pixels.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

#include "Editor.h"
#include "Proposal.h"
#include "Tools.h"

namespace {

using namespace aiassist;
using nlohmann::json;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAIL: apply proposal: " << message << '\n';
        std::exit(1);
    }
}

struct Frame {
    std::vector<uint8_t> original;
    std::vector<uint16_t> colorized;
    std::vector<uint8_t> zones = std::vector<uint8_t>(8, 255);
    std::map<uint32_t, std::vector<uint16_t>> colors;
    uint32_t mask = CDMDPI_NONE;
    bool shape = false;
    bool operator==(const Frame&) const = default;
};
struct Project {
    std::vector<Frame> frames;
    std::vector<std::vector<uint8_t>> masks;
    bool operator==(const Project&) const = default;
};
const std::vector<uint16_t> kPlain{0, 100, 200, 300};
Project g_project;
Project g_beforeBatch;

Frame plainFrame(std::vector<uint8_t> original)
{
    Frame frame;
    for (uint8_t shade : original) {
        frame.colorized.push_back(kPlain[shade]);
    }
    frame.original = std::move(original);
    return frame;
}

// What is known, copied into a buffer that may be too small.
template <typename T>
uint32_t given(const std::vector<T>& values, T* out, uint32_t capacity, uint32_t* width,
               uint32_t* height)
{
    if (width) {
        *width = 4;
    }
    if (height) {
        *height = 2;
    }
    if (out && capacity >= values.size()) {
        std::copy(values.begin(), values.end(), out);
    }
    return static_cast<uint32_t>(values.size());
}

int MSGPIAPI projectInfo(ColorizingDMDProjectInfo* info)
{
    *info = {};
    info->hasProject = 1;
    info->frameCount = static_cast<uint32_t>(g_project.frames.size());
    info->colorCount = 4;
    info->originalWidth = info->sdWidth = 4;
    info->originalHeight = info->sdHeight = 2;
    info->comparisonMaskCount = static_cast<uint32_t>(g_project.masks.size());
    return 1;
}
int MSGPIAPI frameInfo(uint32_t frame, ColorizingDMDFrameInfo* info)
{
    *info = {};
    info->comparisonMask = g_project.frames[frame].mask;
    info->shapeMode = g_project.frames[frame].shape ? 1 : 0;
    info->background = CDMDPI_NONE;
    info->section = CDMDPI_NONE;
    return 1;
}
uint32_t MSGPIAPI originalFrame(uint32_t frame, uint8_t* out, uint32_t capacity, uint32_t* width,
                                uint32_t* height)
{
    return given(g_project.frames[frame].original, out, capacity, width, height);
}
uint32_t MSGPIAPI colorizedFrame(uint32_t frame, int hd, uint16_t* out, uint32_t capacity,
                                 uint32_t* width, uint32_t* height)
{
    return hd ? 0 : given(g_project.frames[frame].colorized, out, capacity, width, height);
}
uint32_t MSGPIAPI dynamicMask(uint32_t frame, uint8_t* out, uint32_t capacity, uint32_t* width,
                              uint32_t* height)
{
    return given(g_project.frames[frame].zones, out, capacity, width, height);
}
uint32_t MSGPIAPI comparisonMask(uint32_t mask, uint8_t* out, uint32_t capacity, uint32_t* width,
                                 uint32_t* height)
{
    return given(g_project.masks[mask], out, capacity, width, height);
}
uint32_t MSGPIAPI plainColors(uint16_t* out, uint32_t capacity)
{
    return given(kPlain, out, capacity, nullptr, nullptr);
}
int MSGPIAPI section(uint32_t, char*, uint32_t, uint32_t*)
{
    return 0;
}
int MSGPIAPI setDynamicZones(uint32_t, uint32_t frame, const uint8_t* zones, uint32_t count)
{
    g_project.frames[frame].zones.assign(zones, zones + count);
    return 1;
}
int MSGPIAPI setDynamicColors(uint32_t, uint32_t frame, uint32_t set, const uint16_t* colors,
                              uint32_t count)
{
    g_project.frames[frame].colors[set].assign(colors, colors + count);
    return 1;
}
int MSGPIAPI addComparisonMask(uint32_t, const uint8_t* ignored, uint32_t count,
                               const uint32_t* frames, uint32_t frameCount)
{
    g_project.masks.emplace_back(ignored, ignored + count);
    for (uint32_t index = 0; index < frameCount; ++index) {
        g_project.frames[frames[index]].mask = static_cast<uint32_t>(g_project.masks.size()) - 1;
    }
    return 1;
}
int MSGPIAPI setFrameComparison(uint32_t, uint32_t frame, uint32_t mask, uint32_t shape)
{
    if (mask != CDMDPI_NONE && mask >= g_project.masks.size()) {
        return 0;
    }
    g_project.frames[frame].mask = mask;
    g_project.frames[frame].shape = shape != 0;
    return 1;
}
int MSGPIAPI beginEdit(uint32_t, const char*)
{
    g_beforeBatch = g_project;
    return 1;
}
int MSGPIAPI endEdit(uint32_t, int apply)
{
    if (!apply) {
        g_project = g_beforeBatch;
    }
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
int MSGPIAPI runOriginals(const uint8_t*, uint32_t count, int, ColorizingDMDRuntimeResult* results,
                          uint16_t*)
{
    std::fill(results, results + count, ColorizingDMDRuntimeResult{});
    return 1;
}

json proposed(const std::vector<uint8_t>& original, const json& mask, bool shape,
              const std::vector<uint32_t>& areas)
{
    char hash[17];
    std::snprintf(hash, sizeof hash, "%016llx",
                  static_cast<unsigned long long>(originalHash({4, 2, original})));
    json zones = json::array();
    for (uint32_t area : areas) {
        zones.push_back({{"cause", area == 0 ? "number" : "picture"}, {"area", area}});
    }
    return {{"original", hash}, {"mask", mask}, {"shape", shape}, {"effect", 1}, {"frames", 3},
            {"zones", zones}};
}

}  // namespace

void runApplyProposalTests()
{
    const std::vector<uint8_t> score{3, 1, 0, 0, 0, 0, 2, 2};
    const std::vector<uint8_t> painted{3, 3, 0, 0, 0, 0, 2, 2};
    const std::vector<uint8_t> whole{1, 1, 1, 0, 0, 0, 2, 2};
    const std::vector<uint8_t> shades{2, 2, 2, 0, 0, 0, 1, 1};
    const std::vector<uint8_t> masked{0, 1, 0, 0, 0, 0, 2, 2};
    Project start;
    start.masks = {{0, 0, 0, 1, 0, 0, 0, 0}};
    start.frames = {plainFrame(score), plainFrame(painted), plainFrame(whole), plainFrame(shades),
                    plainFrame(masked), plainFrame({3, 3, 3, 3, 3, 3, 3, 3})};
    // Shade 2 in two colors: the author has begun. A mask of the author's.
    start.frames[1].colorized[7] = 777;
    start.frames[4].mask = 0;
    // Already in a zone of the author's: stays in it.
    start.frames[2].zones[0] = 0;
    start.frames[2].colors[0] = {0, 999, 0, 0};
    g_project = start;

    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "aiassist-proposal-test.json";
    std::ofstream(path) << json{
        {"version", 2}, {"game", "test"}, {"width", 4}, {"height", 2},
        {"masks", json::array({json::array({"####", "##.."})})},
        {"areas", json::array({json::array({"##..", "...."}), json::array({"..##", "####"})})},
        {"frames", {proposed(score, 0, true, {0, 1}), proposed(painted, 0, true, {0, 1}),
                    proposed(whole, nullptr, true, {0, 1}), proposed(shades, nullptr, false, {1}),
                    proposed(masked, 0, true, {0, 1})}},
        {"scenes", json::array()}};

    ColorizingDMDEditorAPI api{};
    api.version = 18;
    api.GetProjectInfo = &projectInfo;
    api.GetFrameInfo = &frameInfo;
    api.GetOriginalFrame = &originalFrame;
    api.GetColorizedFrame = &colorizedFrame;
    api.GetDynamicMask = &dynamicMask;
    api.GetComparisonMask = &comparisonMask;
    api.GetPlainColors = &plainColors;
    api.GetSection = &section;
    api.GetReleaseTerms = &terms;
    api.RequestReleaseTerms = &request;
    api.BeginEdit = &beginEdit;
    api.EndEdit = &endEdit;
    api.SetDynamicZones = &setDynamicZones;
    api.SetDynamicColors = &setDynamicColors;
    api.AddComparisonMask = &addComparisonMask;
    api.SetFrameComparison = &setFrameComparison;
    api.RunOriginals = &runOriginals;
    const Editor editor(&api, 1, [](const std::function<void()>& work) { work(); });
    const auto apply = [&](json change) {
        change["op"] = "apply_dump_proposal";
        change["path"] = path.string();
        const json result = callTool(editor, "apply_identification_changes",
                                     {{"changes", json::array({change})}});
        const std::string text = result["content"][0]["text"].get<std::string>();
        expect(!result.value("isError", false), "refused: " + text);
        return text;
    };

    const std::string text = apply(json::object());
    const std::vector<Frame>& frames = g_project.frames;
    expect(g_project.masks.size() == 2 && frames[0].mask == 1 && frames[0].shape,
           "the mask and shape mode");
    expect(frames[0].zones == std::vector<uint8_t>{0, 0, 1, 1, 1, 1, 1, 1},
           "the zones cover the whole frame");
    expect(frames[0].colors.at(1) == kPlain, "in the colors the frame has");
    expect(frames[1] == start.frames[1] && text.find("left as they are") != std::string::npos,
           "a painted frame stays: " + text);
    expect(frames[2].mask == CDMDPI_NONE && frames[2].shape, "shape mode without a mask");
    expect(frames[2].zones == std::vector<uint8_t>{0, 1, 2, 2, 2, 2, 2, 2} &&
               frames[2].colors.at(0)[1] == 999,
           "the author's zone stays");
    expect(!frames[3].shape && frames[3].zones[2] != 255, "compared by shades, but with zones");
    expect(frames[4] == start.frames[4] && frames[5] == start.frames[5],
           "the author's mask and other frames stay");

    g_project = start;
    apply({{"painted", true}});
    expect(g_project.frames[1].mask == 1 && g_project.frames[1].zones[7] != 255,
           "painted frames too when asked for");
    g_project = start;
    apply({{"masks", {0}}});
    expect(g_project.frames[0].shape && g_project.frames[2] == start.frames[2],
           "only the frames of the chosen masks");
    std::filesystem::remove(path);
    std::cout << "apply proposal tests passed\n";
}

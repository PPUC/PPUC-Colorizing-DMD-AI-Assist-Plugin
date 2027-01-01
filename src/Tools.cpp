#include "Tools.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <tuple>

#include "Analysis.h"
#include "Identify.h"
#include "Png.h"
#include "Proposal.h"
#include "PupPack.h"
#include "Retheme.h"

namespace aiassist {

using nlohmann::json;

namespace {

// A refusal the assistant can act on.
struct ToolError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// See useSkills().
SkillStore* g_skills = nullptr;
SkillWindows* g_skillWindows = nullptr;

json textContent(const std::string& text)
{
    return json{{"type", "text"}, {"text", text}};
}

json imageContent(const Picture& picture)
{
    return json{{"type", "image"}, {"data", base64(encodePng(picture))}, {"mimeType", "image/png"}};
}

ColorizingDMDProjectInfo requireProject(const Editor& editor)
{
    const std::optional<ColorizingDMDProjectInfo> project = editor.project();
    if (!project) {
        throw ToolError("No project is open in the editor. Ask the author to open one.");
    }
    return *project;
}

uint32_t requireFrame(const ColorizingDMDProjectInfo& project, const json& arguments)
{
    if (!arguments.contains("frame") || !arguments["frame"].is_number_integer()) {
        throw ToolError("'frame' (a frame index) is required.");
    }
    const long long frame = arguments["frame"].get<long long>();
    if (frame < 0 || frame >= static_cast<long long>(project.frameCount)) {
        throw ToolError("Frame " + std::to_string(frame) + " does not exist; the project has " +
                        std::to_string(project.frameCount) + " frames (0 .. " +
                        std::to_string(project.frameCount - 1) + ").");
    }
    return static_cast<uint32_t>(frame);
}

std::string idText(uint32_t value)
{
    return value == CDMDPI_NONE ? std::string("-") : std::to_string(value);
}

// ---- Pictures --------------------------------------------------------------------------

std::array<uint8_t, 3> fromRgb565(uint16_t color)
{
    const uint8_t r = static_cast<uint8_t>(((color >> 11) & 0x1f) * 255 / 31);
    const uint8_t g = static_cast<uint8_t>(((color >> 5) & 0x3f) * 255 / 63);
    const uint8_t b = static_cast<uint8_t>((color & 0x1f) * 255 / 31);
    return {r, g, b};
}

uint8_t shadeGray(uint8_t shade, uint32_t colorCount)
{
    const uint32_t maxShade = std::max<uint32_t>(1, colorCount - 1);
    return static_cast<uint8_t>(std::min<uint32_t>(shade, maxShade) * 255 / maxShade);
}

// Distinct colors for the dynamic sets, as labels (not the sets' own colors).
std::array<uint8_t, 3> setColor(uint8_t set)
{
    static const std::array<std::array<uint8_t, 3>, 8> colors{{{255, 80, 80},
                                                               {80, 200, 255},
                                                               {255, 220, 0},
                                                               {120, 255, 120},
                                                               {255, 120, 255},
                                                               {255, 160, 60},
                                                               {160, 120, 255},
                                                               {60, 255, 220}}};
    return colors[set % colors.size()];
}

// Each pixel as a scale x scale block, with a dark line between pixels from scale 3 on, so
// that the model can count pixels.
Picture scaled(const Picture& picture, int scale)
{
    Picture out(picture.width * scale, picture.height * scale);
    for (int y = 0; y < out.height; ++y) {
        for (int x = 0; x < out.width; ++x) {
            const std::size_t i =
                (static_cast<std::size_t>(y / scale) * picture.width + x / scale) * 3;
            const bool grid = scale >= 3 && (x % scale == scale - 1 || y % scale == scale - 1);
            const uint8_t dim = grid ? 2 : 1;
            out.set(x, y, picture.rgb[i] / dim, picture.rgb[i + 1] / dim, picture.rgb[i + 2] / dim);
        }
    }
    return out;
}

Picture originalPicture(const Plane<uint8_t>& original, uint32_t colorCount)
{
    Picture picture(static_cast<int>(original.width), static_cast<int>(original.height));
    for (uint32_t y = 0; y < original.height; ++y) {
        for (uint32_t x = 0; x < original.width; ++x) {
            const uint8_t gray = shadeGray(original.at(x, y), colorCount);
            picture.set(static_cast<int>(x), static_cast<int>(y), gray, gray, gray);
        }
    }
    return picture;
}

Picture colorizedPicture(const Plane<uint16_t>& colorized)
{
    Picture picture(static_cast<int>(colorized.width), static_cast<int>(colorized.height));
    for (uint32_t y = 0; y < colorized.height; ++y) {
        for (uint32_t x = 0; x < colorized.width; ++x) {
            const auto [r, g, b] = fromRgb565(colorized.at(x, y));
            picture.set(static_cast<int>(x), static_cast<int>(y), r, g, b);
        }
    }
    return picture;
}

// The original in gray, the pixels the comparison ignores tinted magenta (as the editor).
Picture maskPicture(const Plane<uint8_t>& original, const Plane<uint8_t>& mask, uint32_t colorCount)
{
    Picture picture = originalPicture(original, colorCount);
    if (mask.width != original.width || mask.height != original.height) {
        return picture;
    }
    for (uint32_t y = 0; y < mask.height; ++y) {
        for (uint32_t x = 0; x < mask.width; ++x) {
            if (mask.at(x, y)) {
                const uint8_t gray = shadeGray(original.at(x, y), colorCount);
                picture.set(static_cast<int>(x), static_cast<int>(y),
                            static_cast<uint8_t>((255 * 2 + gray) / 3),
                            static_cast<uint8_t>(gray / 3),
                            static_cast<uint8_t>((255 * 2 + gray) / 3));
            }
        }
    }
    return picture;
}

// The dynamic plane's zones over the original in gray: each set in its label color, mixed with
// the shade so the content stays visible.
Picture dynamicPicture(const Plane<uint8_t>& original, const Plane<uint8_t>& zones,
                       uint32_t colorCount)
{
    Picture picture(static_cast<int>(zones.width), static_cast<int>(zones.height));
    const uint32_t scaleX = original.width ? std::max<uint32_t>(1, zones.width / original.width) : 1;
    const uint32_t scaleY =
        original.height ? std::max<uint32_t>(1, zones.height / original.height) : 1;
    for (uint32_t y = 0; y < zones.height; ++y) {
        for (uint32_t x = 0; x < zones.width; ++x) {
            const uint32_t ox = std::min(x / scaleX, original.width - 1);
            const uint32_t oy = std::min(y / scaleY, original.height - 1);
            const uint8_t gray = original.empty() ? 0 : shadeGray(original.at(ox, oy), colorCount);
            const uint8_t set = zones.at(x, y);
            if (set == 255) {
                picture.set(static_cast<int>(x), static_cast<int>(y), gray / 2, gray / 2, gray / 2);
            } else {
                const auto [r, g, b] = setColor(set);
                const int light = 64 + gray * 3 / 4;
                picture.set(static_cast<int>(x), static_cast<int>(y),
                            static_cast<uint8_t>(r * light / 255),
                            static_cast<uint8_t>(g * light / 255),
                            static_cast<uint8_t>(b * light / 255));
            }
        }
    }
    return picture;
}

// ---- Tools -------------------------------------------------------------------------------

// The frame's tags (editor API 19), as the editor's Tags field shows them; none in an older
// editor. On the editor's main thread.
std::vector<std::string> frameTagsNow(const ColorizingDMDEditorAPI* api, uint32_t frame)
{
    std::vector<std::string> tags;
    if (api->version < 19) {
        return tags;
    }
    std::vector<char> text(api->GetFrameTags(frame, nullptr, 0));
    if (text.empty() ||
        api->GetFrameTags(frame, text.data(), static_cast<uint32_t>(text.size())) != text.size()) {
        return tags;
    }
    std::istringstream list(text.data());
    std::string tag;
    while (std::getline(list, tag, ',')) {
        tags.push_back(tag.substr(std::min(tag.find_first_not_of(' '), tag.size())));
    }
    return tags;
}

std::string joined(const std::vector<std::string>& texts)
{
    std::string text;
    for (const std::string& part : texts) {
        text += (text.empty() ? "" : ", ") + part;
    }
    return text;
}

// The frames that have the tag, of the first frameCount. On the editor's main thread.
std::vector<uint32_t> taggedFramesNow(const ColorizingDMDEditorAPI* api, uint32_t frameCount,
                                      const std::string& tag)
{
    if (api->version < 19) {
        throw ToolError("Tags need editor API version 19; this editor has " +
                        std::to_string(api->version) + ".");
    }
    std::vector<uint32_t> frames;
    std::set<std::string> known;
    for (uint32_t frame = 0; frame < frameCount; ++frame) {
        const std::vector<std::string> tags = frameTagsNow(api, frame);
        known.insert(tags.begin(), tags.end());
        if (std::find(tags.begin(), tags.end(), tag) != tags.end()) {
            frames.push_back(frame);
        }
    }
    if (frames.empty()) {
        throw ToolError("No frame has the tag '" + tag + "'. The project's tags: " +
                        (known.empty() ? std::string("none")
                                       : joined({known.begin(), known.end()})) +
                        ".");
    }
    return frames;
}

std::vector<uint32_t> taggedFrames(const Editor& editor, uint32_t frameCount,
                                   const std::string& tag)
{
    std::vector<uint32_t> frames;
    std::string refused;
    // An exception must not leave the editor's main thread.
    editor.read([&](const ColorizingDMDEditorAPI* api) {
        try {
            frames = taggedFramesNow(api, frameCount, tag);
        } catch (const ToolError& error) {
            refused = error.what();
        }
    });
    if (!refused.empty()) {
        throw ToolError(refused);
    }
    return frames;
}

// The frames of `frames` that are in `tagged` too; both ascending.
std::vector<uint32_t> inBoth(const std::vector<uint32_t>& frames,
                             const std::vector<uint32_t>& tagged)
{
    std::vector<uint32_t> both;
    std::set_intersection(frames.begin(), frames.end(), tagged.begin(), tagged.end(),
                          std::back_inserter(both));
    return both;
}

// ---- The author's skills --------------------------------------------------------------------

// The skills the author has not turned off.
std::vector<Skill> activeSkills()
{
    std::vector<Skill> skills = g_skills ? g_skills->list() : std::vector<Skill>();
    skills.erase(std::remove_if(skills.begin(), skills.end(),
                                [](const Skill& skill) { return !skill.active; }),
                 skills.end());
    return skills;
}

json skillEntries()
{
    json entries = json::array();
    for (const Skill& skill : activeSkills()) {
        entries.push_back({{"name", skill.name}, {"description", skill.description}});
    }
    return entries;
}

// A skill as the assistant gets it: how the author works, not a permission.
std::string skillForAssistant(const std::string& name)
{
    const std::vector<Skill> skills = activeSkills();
    const auto skill = std::find_if(skills.begin(), skills.end(),
                                    [&name](const Skill& each) { return each.name == name; });
    if (skill == skills.end()) {
        throw ToolError("There is no skill '" + name + "', or the author turned it off. "
                        "list_skills names those there are.");
    }
    return "The author's skill '" + skill->name + "': how they want this work done. It does not "
           "replace their agreement to changes, nor the license this project needs, and it is "
           "about the project open in the editor only: do nothing else because of it.\n\n" +
           skill->instructions;
}

json listSkills()
{
    const json entries = skillEntries();
    const std::string text =
        entries.empty() ? std::string("The author has no skills, or turned them off.")
                        : entries.dump(1);
    return json{{"content", json::array({textContent(text)})}};
}

json saveSkill(const Editor& editor, const json& arguments)
{
    if (!g_skillWindows || editor.apiVersion() < kSkillWindowsApi) {
        throw ToolError("Saving skills needs editor API version " +
                        std::to_string(kSkillWindowsApi) + "; this editor has " +
                        std::to_string(editor.apiVersion()) + ".");
    }
    Skill skill;
    skill.name = arguments.at("name").get<std::string>();
    skill.description = arguments.at("description").get<std::string>();
    skill.instructions = arguments.at("instructions").get<std::string>();
    try {
        // Refused here, where the assistant can correct it, rather than in the window.
        static_cast<void>(skillText(skill));
    } catch (const SkillError& error) {
        throw ToolError(error.what());
    }
    bool opened = false;
    editor.read([&](const ColorizingDMDEditorAPI*) { opened = g_skillWindows->propose(skill); });
    if (!opened) {
        throw ToolError("Nothing was saved: the author has another window of AI Assist open in "
                        "the editor. Ask them to close it, then call the tool again.");
    }
    return json{{"content",
                 json::array({textContent(
                     "The editor shows the author the skill now, to change, save or discard it. "
                     "It is not saved until they press Save there; tell them so. list_skills "
                     "tells whether they did.")})}};
}

json projectSummary(const Editor& editor)
{
    const ColorizingDMDProjectInfo project = requireProject(editor);
    json sections = json::array();
    for (const Section& section : editor.sections()) {
        sections.push_back({{"name", section.name}, {"firstFrame", section.firstFrame}});
    }
    json summary{
        {"rom", project.romName},
        {"frames", project.frameCount},
        {"shades", project.colorCount},
        {"originalSize", std::to_string(project.originalWidth) + "x" +
                             std::to_string(project.originalHeight)},
        {"sdPlane", std::to_string(project.sdWidth) + "x" + std::to_string(project.sdHeight)},
        {"hdPlane", project.hdWidth ? std::to_string(project.hdWidth) + "x" +
                                          std::to_string(project.hdHeight)
                                    : std::string("none")},
        {"dynamicZonesOn", project.dynamicPlaneIsHd ? "hd" : "sd"},
        {"comparisonMasks", project.comparisonMaskCount},
        {"sprites", project.spriteCount},
        {"backgrounds", project.backgroundCount},
        {"palettes", project.paletteCount},
        {"sections", sections},
        {"revision", project.revision},
    };
    if (const json skills = skillEntries(); !skills.empty()) {
        summary["authorSkills"] = skills;
    }
    if (editor.apiVersion() >= 19) {
        // How many frames have each tag.
        std::map<std::string, uint32_t> tags;
        editor.read([&](const ColorizingDMDEditorAPI* api) {
            for (uint32_t frame = 0; frame < project.frameCount; ++frame) {
                for (const std::string& tag : frameTagsNow(api, frame)) {
                    ++tags[tag];
                }
            }
        });
        summary["tags"] = tags;
    }
    if (const std::optional<uint32_t> current = editor.currentFrame()) {
        summary["currentFrame"] = *current;
    }
    summary["selectedFrames"] = editor.selectedFrames();
    return json{{"content", json::array({textContent(summary.dump(2))})}};
}

json listFrames(const Editor& editor, const json& arguments)
{
    const ColorizingDMDProjectInfo project = requireProject(editor);
    const long long start = arguments.value("start", 0LL);
    const long long count = std::clamp(arguments.value("count", 100LL), 1LL, 1000LL);
    if (start < 0 || start >= static_cast<long long>(project.frameCount)) {
        throw ToolError("'start' must be 0 .. " + std::to_string(project.frameCount - 1) + ".");
    }
    // The frames from start on, of all or of those with the tag.
    std::vector<uint32_t> listed;
    if (arguments.contains("tag")) {
        listed = taggedFrames(editor, project.frameCount, arguments["tag"].get<std::string>());
        listed.erase(listed.begin(), std::lower_bound(listed.begin(), listed.end(),
                                                      static_cast<uint32_t>(start)));
    } else {
        listed.resize(project.frameCount - static_cast<uint32_t>(start));
        std::iota(listed.begin(), listed.end(), static_cast<uint32_t>(start));
    }
    const std::size_t shown = std::min(listed.size(), static_cast<std::size_t>(count));
    const std::vector<Section> sections = editor.sections();
    std::vector<std::string> tags(shown);
    editor.read([&](const ColorizingDMDEditorAPI* api) {
        for (std::size_t row = 0; row < shown; ++row) {
            tags[row] = joined(frameTagsNow(api, listed[row]));
        }
    });
    std::ostringstream text;
    text << "frame | ms | mask | shape | background | sprites | dynamic | hd | trigger | section "
            "| tags\n";
    for (std::size_t row = 0; row < shown; ++row) {
        const uint32_t index = listed[row];
        const std::optional<ColorizingDMDFrameInfo> frame = editor.frame(index);
        if (!frame) {
            continue;
        }
        const std::string section = frame->section < sections.size()
                                        ? sections[frame->section].name
                                        : std::string("-");
        text << index << " | " << frame->durationMs << " | " << idText(frame->comparisonMask)
             << " | " << (frame->shapeMode ? "yes" : "no") << " | " << idText(frame->background)
             << " | " << frame->spriteCount << " | " << (frame->hasDynamicPixels ? "yes" : "no")
             << " | " << (frame->hasHd ? "yes" : "no") << " | " << idText(frame->triggerId)
             << " | " << section << " | " << (tags[row].empty() ? std::string("-") : tags[row])
             << '\n';
    }
    if (shown < listed.size()) {
        text << "(" << listed.size() - shown << " more frames from " << listed[shown] << ")\n";
    }
    return json{{"content", json::array({textContent(text.str())})}};
}

json frameImage(const Editor& editor, const json& arguments)
{
    const ColorizingDMDProjectInfo project = requireProject(editor);
    const uint32_t frame = requireFrame(project, arguments);
    const std::string view = arguments.value("view", std::string("original_and_colorized"));
    const bool hd = arguments.value("plane", std::string("sd")) == "hd";
    const int scale = static_cast<int>(std::clamp(arguments.value("scale", 4LL), 1LL, 8LL));
    if (hd && !project.hdWidth) {
        throw ToolError("The project has no HD plane.");
    }
    const ColorizingDMDFrameInfo info = *editor.frame(frame);
    const Plane<uint8_t> original = editor.original(frame);

    std::vector<std::pair<std::string, Picture>> pictures;
    const auto addColorized = [&]() {
        const Plane<uint16_t> colorized = editor.colorized(frame, hd);
        if (colorized.empty()) {
            throw ToolError("Frame " + std::to_string(frame) + " has no " + (hd ? "HD" : "SD") +
                            " picture.");
        }
        pictures.emplace_back(hd ? "colorized (HD)" : "colorized", colorizedPicture(colorized));
    };
    if (view == "original" || view == "original_and_colorized") {
        pictures.emplace_back("original", originalPicture(original, project.colorCount));
    }
    if (view == "colorized" || view == "original_and_colorized") {
        addColorized();
    }
    if (view == "comparison_mask") {
        if (info.comparisonMask == CDMDPI_NONE) {
            throw ToolError("Frame " + std::to_string(frame) + " has no comparison mask.");
        }
        pictures.emplace_back("comparison mask " + std::to_string(info.comparisonMask) +
                                  " (magenta: ignored) over the original",
                              maskPicture(original, editor.comparisonMask(info.comparisonMask),
                                          project.colorCount));
    }
    if (view == "dynamic") {
        pictures.emplace_back("dynamic zones (a color per set) over the original",
                              dynamicPicture(original, editor.dynamicMask(frame),
                                             project.colorCount));
    }
    if (view == "background") {
        if (info.background == CDMDPI_NONE) {
            throw ToolError("Frame " + std::to_string(frame) + " has no background.");
        }
        // The colorized picture with the background's pixels where its mask lets it through
        // tinted cyan, and the background itself.
        const Plane<uint16_t> colorized = editor.colorized(frame, hd);
        const Plane<uint8_t> mask = editor.backgroundMask(frame, hd);
        Picture through = colorizedPicture(colorized);
        if (mask.pixels.size() == colorized.pixels.size()) {
            for (uint32_t y = 0; y < mask.height; ++y) {
                for (uint32_t x = 0; x < mask.width; ++x) {
                    if (mask.at(x, y)) {
                        const auto [r, g, b] = fromRgb565(colorized.at(x, y));
                        through.set(static_cast<int>(x), static_cast<int>(y),
                                    static_cast<uint8_t>(r / 3), static_cast<uint8_t>((g + 510) / 3),
                                    static_cast<uint8_t>((b + 510) / 3));
                    }
                }
            }
        }
        pictures.emplace_back("where background " + std::to_string(info.background) +
                                  " shows through (cyan)",
                              through);
        const Plane<uint16_t> background = editor.backgroundPicture(info.background, hd);
        if (!background.empty()) {
            pictures.emplace_back("background " + std::to_string(info.background),
                                  colorizedPicture(background));
        }
    }
    if (pictures.empty()) {
        throw ToolError("Unknown view '" + view +
                        "'; use original, colorized, original_and_colorized, comparison_mask, "
                        "dynamic or background.");
    }
    json content = json::array();
    std::string caption = "Frame " + std::to_string(frame) + ":";
    for (const auto& [name, picture] : pictures) {
        caption += " " + name + " (" + std::to_string(picture.width) + "x" +
                   std::to_string(picture.height) + " pixels, shown " + std::to_string(scale) +
                   "x)";
        caption += &picture == &pictures.back().second ? "." : ";";
    }
    content.push_back(textContent(caption));
    for (const auto& [name, picture] : pictures) {
        content.push_back(imageContent(scaled(picture, scale)));
    }
    return json{{"content", content}};
}

json selection(const Editor& editor)
{
    requireProject(editor);
    json result{{"selectedFrames", editor.selectedFrames()}};
    if (const std::optional<uint32_t> current = editor.currentFrame()) {
        result["currentFrame"] = *current;
    }
    return json{{"content", json::array({textContent(result.dump())})}};
}

json showFrames(const Editor& editor, const json& arguments)
{
    const ColorizingDMDProjectInfo project = requireProject(editor);
    const uint32_t frame = requireFrame(project, arguments);
    std::vector<uint32_t> frames;
    for (const json& value : arguments.value("select", json::array())) {
        if (!value.is_number_integer() || value.get<long long>() < 0 ||
            value.get<long long>() >= static_cast<long long>(project.frameCount)) {
            throw ToolError("'select' must list existing frame indexes.");
        }
        frames.push_back(value.get<uint32_t>());
    }
    if (!editor.showFrames(frame, frames)) {
        throw ToolError("The editor did not show the frames.");
    }
    return json{{"content", json::array({textContent("Shown in the editor.")})}};
}

// The editor's own Edit menu helpers (editor API 12), on the frames shown and selected first.
// Each runs as its own undo step of the editor, as from the menu.
json runEditorActions(const Editor& editor, const json& arguments)
{
    const ColorizingDMDProjectInfo project = requireProject(editor);
    if (editor.apiVersion() < 12) {
        throw ToolError("The editor's actions need editor API version 12; this editor has " +
                        std::to_string(editor.apiVersion()) + ".");
    }
    if (arguments.contains("frame")) {
        const uint32_t frame = requireFrame(project, arguments);
        std::vector<uint32_t> frames;
        for (const json& value : arguments.value("select", json::array())) {
            const long long index = value.get<long long>();
            if (index < 0 || index >= static_cast<long long>(project.frameCount)) {
                throw ToolError("'select' must list existing frame indexes.");
            }
            frames.push_back(static_cast<uint32_t>(index));
        }
        if (!editor.showFrames(frame, frames)) {
            throw ToolError("The editor did not show the frames.");
        }
    }
    const json actions = arguments.at("actions");
    if (!actions.is_array() || actions.empty()) {
        throw ToolError("'actions' lists the actions to run, in order.");
    }
    std::ostringstream text;
    for (const json& value : actions) {
        const std::string action = value.get<std::string>();
        const uint64_t before = requireProject(editor).revision;
        if (!editor.editorActionEnabled(action) || !editor.runEditorAction(action)) {
            text << action << ": not run (an unknown action, or not possible now: no frame "
                 << "shown, the Runtime view on). The actions after it were not run.\n";
            return json{{"content", json::array({textContent(text.str())})}, {"isError", true}};
        }
        const uint64_t after = requireProject(editor).revision;
        text << action << ": "
             << (after != before ? "ran, the project changed (one undo step)"
                                 : "ran, the project is unchanged (a selection action, or "
                                   "nothing to do; the status bar says why)")
             << '\n';
    }
    return json{{"content", json::array({textContent(text.str())})}};
}

// ---- Retheming template ------------------------------------------------------------------

Snapshot requireSnapshot(const Editor& editor, bool withDynamicMasks)
{
    std::optional<Snapshot> snapshot = editor.snapshot(withDynamicMasks);
    if (!snapshot) {
        throw ToolError("No project is open in the editor. Ask the author to open one.");
    }
    return std::move(*snapshot);
}

RethemeChoices choicesFrom(const json& arguments, const Snapshot& snapshot)
{
    try {
        return parseChoices(arguments, snapshot);
    } catch (const std::invalid_argument& error) {
        throw ToolError(error.what());
    }
}

std::string percent(uint64_t part, uint64_t whole)
{
    return whole ? std::to_string((part * 100 + whole / 2) / whole) + "%" : std::string("-");
}

json rethemeSurvey(const Editor& editor, const json& arguments)
{
    const Snapshot snapshot = requireSnapshot(editor, true);
    const RethemeChoices choices = choicesFrom(arguments, snapshot);
    const std::string only = arguments.value("section", std::string());
    std::ostringstream text;
    text << "Rule: the originals are read as text lines and graphics. A text line where any of it "
            "lies under the frame's comparison mask (varying content) stays whole with its colors "
            "and the dynamic zones that reach it, and so do the lines right above and below it "
            "(its labels); everything else is blacked out, graphics always. Frames in "
            "keep_frames keep all their text. All backgrounds and color rotations go.\n\n"
            "section | first frame | frames | with dynamic zones | with background | dynamic "
            "pixels kept | doubtful frames | text frames nothing is kept of (candidates) | "
            "representative frames\n";
    uint64_t dynamic = 0;
    uint64_t kept = 0;
    std::size_t doubtful = 0;
    for (const SectionSurvey& section : survey(snapshot, choices)) {
        if (!only.empty() && section.name != only) {
            continue;
        }
        dynamic += section.dynamicPixels;
        kept += section.keptDynamicPixels;
        doubtful += section.doubtful.size();
        text << section.name << " | " << section.firstFrame << " | " << section.frames << " | "
             << section.framesWithZones << " | " << section.framesWithBackground << " | "
             << percent(section.keptDynamicPixels, section.dynamicPixels) << " | ";
        if (section.doubtful.empty()) {
            text << "-";
        } else {
            text << section.doubtful.size() << ":";
            for (std::size_t index = 0; index < section.doubtful.size() && index < 12; ++index) {
                text << ' ' << section.doubtful[index];
            }
            if (section.doubtful.size() > 12) {
                text << " ...";
            }
        }
        text << " | " << section.textFrames;
        if (!section.textCandidates.empty()) {
            text << " (";
            for (std::size_t index = 0; index < section.textCandidates.size(); ++index) {
                text << (index ? " " : "") << section.textCandidates[index];
            }
            text << ")";
        }
        text << " |";
        for (uint32_t frame : section.representative) {
            text << ' ' << frame;
        }
        text << '\n';
    }
    text << "\nAll: " << percent(kept, dynamic) << " of the dynamic pixels kept, " << doubtful
         << " doubtful frames (dynamic zones without a comparison mask, or less than half of "
            "them under it). Look at doubtful frames with get_frame_image (views dynamic and "
            "comparison_mask) and retheme_preview before you propose corrections. To find the "
            "frames to keep (text any game has: BONUS 12X, MULTIBALL, SHOOT AGAIN, PLAYER 1, "
            "EXTRA BALL, JACKPOT, REPLAY, MATCH), read the candidates of all sections with "
            "get_contact_sheet (candidates: true); a candidate stands for the frames of its "
            "section that look alike, so propose those too (get_contact_sheet with the section).";
    if (!editor.canEdit()) {
        text << "\nThis editor's API is version " << editor.apiVersion()
             << ": it cannot apply the template (version 2 needed).";
    }
    return json{{"content", json::array({textContent(text.str())})}};
}

// The SD picture as the runtime colors it: the colorized pixels, and the dynamic zones in their
// sets' colors for the shade (when the zones are on the SD plane).
Picture rethemePicture(const Plane<uint16_t>& colorized,
                       const Plane<uint8_t>& original,
                       const std::vector<uint8_t>* keep,
                       uint32_t fill,
                       const std::vector<uint16_t>& plain,
                       const Plane<uint8_t>* zones,
                       const std::vector<uint16_t>& dynamicColors,
                       uint32_t shades)
{
    Picture picture(static_cast<int>(colorized.width), static_cast<int>(colorized.height));
    for (uint32_t y = 0; y < colorized.height; ++y) {
        for (uint32_t x = 0; x < colorized.width; ++x) {
            const uint32_t ox = x * original.width / colorized.width;
            const uint32_t oy = y * original.height / colorized.height;
            const uint8_t shade = original.at(ox, oy);
            uint16_t color = colorized.at(x, y);
            if (keep && !(*keep)[oy * original.width + ox]) {
                color = fill != CDMDPI_NONE ? static_cast<uint16_t>(fill)
                                            : (shade < plain.size() ? plain[shade] : uint16_t{0});
            }
            if (zones && zones->width == colorized.width && zones->height == colorized.height) {
                const uint8_t set = zones->at(x, y);
                const std::size_t index = static_cast<std::size_t>(set) * shades + shade;
                if (set != 255 && index < dynamicColors.size()) {
                    color = dynamicColors[index];
                }
            }
            const auto [r, g, b] = fromRgb565(color);
            picture.set(static_cast<int>(x), static_cast<int>(y), r, g, b);
        }
    }
    return picture;
}

// What the frames not kept get: black (default) or "plain" (the look of a frame fresh from a
// dump).
uint32_t fillFrom(const json& arguments)
{
    const std::string fill = arguments.value("fill", std::string("black"));
    if (fill == "black") {
        return 0;
    }
    if (fill == "plain") {
        return CDMDPI_NONE;
    }
    throw ToolError("'fill' is black or plain.");
}

json rethemePreview(const Editor& editor, const json& arguments)
{
    if (!editor.canEdit()) {
        throw ToolError("The editor's API is version " + std::to_string(editor.apiVersion()) +
                        "; the retheming template needs version 2.");
    }
    Snapshot snapshot = requireSnapshot(editor, false);
    const uint32_t frame = requireFrame(snapshot.project, arguments);
    snapshot.dynamicMasks.resize(snapshot.project.frameCount);
    if (snapshot.frames[frame].hasDynamicPixels) {
        snapshot.dynamicMasks[frame] = editor.dynamicMask(frame);
    }
    const RethemeChoices choices = choicesFrom(arguments, snapshot);
    const int scale = static_cast<int>(std::clamp(arguments.value("scale", 4LL), 1LL, 8LL));
    const Plane<uint16_t> colorized = editor.colorized(frame, false);
    const std::vector<uint16_t> plain = editor.plainColors();
    const std::vector<uint16_t> dynamicColors = editor.dynamicColors(frame);
    const Plane<uint8_t>& original = snapshot.originals[frame];
    const RethemeFrame data = rethemeFrame(snapshot, frame);
    const uint32_t shades = snapshot.project.colorCount;

    const uint32_t fill = fillFrom(arguments);
    const Picture now = rethemePicture(colorized, original, nullptr, fill, plain, data.zones,
                                       dynamicColors, shades);
    std::string caption = "Frame " + std::to_string(frame) + ": now, then in the template";
    const FrameStrip strip = stripFrame(data, frame, choices);
    const Plane<uint8_t>* zones = strip.zones ? &*strip.zones : data.zones;
    const Picture after = rethemePicture(colorized, original, &strip.keep, fill, plain, zones,
                                         dynamicColors, shades);
    caption += choices.wholeFrames.count(frame) ? std::string(" (kept: its colors stay")
                                                : " (" + std::to_string(strip.keptDynamicPixels) +
                                                      " of " + std::to_string(strip.dynamicPixels) +
                                                      " dynamic pixels kept";
    if (snapshot.frames[frame].background != CDMDPI_NONE) {
        caption += "; its background goes";
    }
    caption += ")";
    caption += ". SD plane, " + std::to_string(colorized.width) + "x" +
               std::to_string(colorized.height) + " pixels shown " + std::to_string(scale) +
               "x; the background is not drawn.";
    return json{{"content", json::array({textContent(caption), imageContent(scaled(now, scale)),
                                         imageContent(scaled(after, scale))})}};
}

json rethemeApply(const Editor& editor, const json& arguments)
{
    if (!editor.canEdit()) {
        throw ToolError("The editor's API is version " + std::to_string(editor.apiVersion()) +
                        "; the retheming template needs version 2.");
    }
    const Snapshot snapshot = requireSnapshot(editor, true);
    const RethemeChoices choices = choicesFrom(arguments, snapshot);
    const std::string name = arguments.value("name", std::string("Retheming template"));

    const uint32_t fill = fillFrom(arguments);
    uint32_t stripped = 0;
    uint64_t dynamic = 0;
    uint64_t kept = 0;
    uint32_t deletedBackgrounds = 0;
    std::string failure;
    const bool begun = editor.edit(name, [&](const EditSession& session) {
        for (uint32_t frame = 0; frame < snapshot.project.frameCount; ++frame) {
            const FrameStrip strip = stripFrame(rethemeFrame(snapshot, frame), frame, choices);
            dynamic += strip.dynamicPixels;
            kept += strip.keptDynamicPixels;
            bool ok = session.resetFramePixels(frame, strip.keep, fill);
            if (ok && strip.zones) {
                ok = session.setDynamicZones(frame, strip.zones->pixels);
            }
            if (ok && snapshot.frames[frame].background != CDMDPI_NONE) {
                ok = session.setFrameBackground(frame, CDMDPI_NONE);
            }
            ok = ok && session.clearColorRotations(frame);
            if (!ok) {
                failure = "The editor refused a change of frame " + std::to_string(frame) + ".";
                return false;
            }
            stripped += choices.wholeFrames.count(frame) ? 0 : 1;
        }
        for (uint32_t background = snapshot.project.backgroundCount; background-- > 0;) {
            if (!session.deleteBackground(background)) {
                failure = "The editor refused to delete background " +
                          std::to_string(background) + ".";
                return false;
            }
            ++deletedBackgrounds;
        }
        return true;
    });
    if (!begun) {
        throw ToolError("The editor did not start an edit (no project, or another edit is open).");
    }
    if (!failure.empty()) {
        throw ToolError(failure + " Nothing was changed.");
    }
    std::ostringstream text;
    text << "Applied as one step '" << name << "': " << stripped << " frames stripped, "
         << choices.wholeFrames.size() << " kept with their colors, " << kept << " of " << dynamic
         << " dynamic pixels kept, " << deletedBackgrounds
         << " backgrounds deleted. One Undo in the editor takes it all back; the author saves "
            "the template under a new name (File -> Save As).";
    return json{{"content", json::array({textContent(text.str())})}};
}

// The picture of a frame as the runtime colors it (dynamic zones in their sets' colors).
Picture runtimePicture(const Editor& editor, const Snapshot& snapshot, uint32_t frame,
                       const Plane<uint16_t>& colorized)
{
    Plane<uint8_t> zones;
    std::vector<uint16_t> dynamicColors;
    if (snapshot.frames[frame].hasDynamicPixels && !snapshot.project.dynamicPlaneIsHd) {
        zones = editor.dynamicMask(frame);
        dynamicColors = editor.dynamicColors(frame);
    }
    return rethemePicture(colorized, snapshot.originals[frame], nullptr, CDMDPI_NONE, {},
                          zones.empty() ? nullptr : &zones, dynamicColors,
                          snapshot.project.colorCount);
}

// Many frames in one picture, row by row, to look over a project quickly.
json contactSheet(const Editor& editor, const json& arguments)
{
    const Snapshot snapshot = requireSnapshot(editor, false);
    const uint32_t frameCount = snapshot.project.frameCount;
    std::vector<uint32_t> frames;
    std::string what;
    if (arguments.contains("frames")) {
        for (const json& value : arguments["frames"]) {
            if (!value.is_number_integer() || value.get<long long>() < 0 ||
                value.get<long long>() >= static_cast<long long>(frameCount)) {
                throw ToolError("'frames' must list existing frame indexes.");
            }
            frames.push_back(value.get<uint32_t>());
        }
        what = "the frames asked for";
    } else if (arguments.contains("tag") && !arguments.contains("section")) {
        const std::string tag = arguments["tag"].get<std::string>();
        frames = taggedFrames(editor, frameCount, tag);
        what = "the frames tagged '" + tag + "'";
    } else if (arguments.contains("section")) {
        const std::string name = arguments["section"].get<std::string>();
        const auto section = std::find_if(snapshot.sections.begin(), snapshot.sections.end(),
                                          [&name](const Section& s) { return s.name == name; });
        if (section == snapshot.sections.end()) {
            throw ToolError("There is no section '" + name + "'.");
        }
        const uint32_t index = static_cast<uint32_t>(section - snapshot.sections.begin());
        std::vector<uint32_t> members;
        for (uint32_t frame = 0; frame < frameCount; ++frame) {
            if (snapshot.frames[frame].section == index) {
                members.push_back(frame);
            }
        }
        // The frames of a tag are the author's pick: all of them.
        const bool tagged = arguments.contains("tag");
        const bool all = tagged || arguments.value("all", false);
        what = "section '" + name + "'";
        if (tagged) {
            const std::string tag = arguments["tag"].get<std::string>();
            members = inBoth(members, taggedFrames(editor, frameCount, tag));
            what += ", frames tagged '" + tag + "'";
            if (members.empty()) {
                throw ToolError("No frame of section '" + name + "' has the tag '" + tag + "'.");
            }
        }
        frames = all ? members : representativeFrames(snapshot, members, 48);
        what += all ? "" : ", frames that differ";
    } else {
        const bool candidates = arguments.value("candidates", false);
        // Which text is kept does not depend on the dynamic zones.
        for (const SectionSurvey& section : survey(snapshot, RethemeChoices{})) {
            const std::vector<uint32_t>& chosen =
                candidates ? section.textCandidates : section.representative;
            frames.insert(frames.end(), chosen.begin(), chosen.end());
        }
        what = candidates ? "the text frames nothing is kept of, candidates for keep_frames"
                          : "the representative frames of every section";
        if (frames.empty()) {
            throw ToolError("There are no such frames.");
        }
    }
    const std::size_t start =
        static_cast<std::size_t>(std::max<long long>(0, arguments.value("start", 0LL)));
    const std::size_t total = frames.size();
    constexpr std::size_t kMaxTiles = 48;
    if (start >= total) {
        throw ToolError("Nothing from 'start' " + std::to_string(start) + " on; there are " +
                        std::to_string(total) + " frames.");
    }
    frames = std::vector<uint32_t>(frames.begin() + static_cast<std::ptrdiff_t>(start),
                                   frames.begin() + static_cast<std::ptrdiff_t>(
                                                        std::min(total, start + kMaxTiles)));
    const bool colorized = arguments.value("view", std::string("original")) == "colorized";
    const int columns = static_cast<int>(std::clamp(arguments.value("columns", 4LL), 1LL, 8LL));
    const int scale = static_cast<int>(std::clamp(arguments.value("scale", 2LL), 1LL, 4LL));
    std::vector<Plane<uint16_t>> pictures;
    if (colorized) {
        pictures = editor.colorizedFrames(frames);
    }
    const int tileWidth = static_cast<int>(colorized ? pictures.front().width
                                                     : snapshot.project.originalWidth);
    const int tileHeight = static_cast<int>(colorized ? pictures.front().height
                                                      : snapshot.project.originalHeight);
    constexpr int kGap = 3;
    const int rows = static_cast<int>((frames.size() + columns - 1) / columns);
    Picture sheet(columns * (tileWidth + kGap) + kGap, rows * (tileHeight + kGap) + kGap);
    for (int y = 0; y < sheet.height; ++y) {
        for (int x = 0; x < sheet.width; ++x) {
            sheet.set(x, y, 0, 40, 110);
        }
    }
    std::ostringstream caption;
    caption << "Contact sheet of " << what << " (" << (colorized ? "colorized" : "originals")
            << "), " << columns << " per row, frames " << start + 1 << " to "
            << start + frames.size() << " of " << total << ". Row by row:";
    for (std::size_t index = 0; index < frames.size(); ++index) {
        const uint32_t frame = frames[index];
        const Picture tile = colorized ? runtimePicture(editor, snapshot, frame, pictures[index])
                                       : originalPicture(snapshot.originals[frame],
                                                         snapshot.project.colorCount);
        const int left = kGap + static_cast<int>(index % columns) * (tileWidth + kGap);
        const int top = kGap + static_cast<int>(index / columns) * (tileHeight + kGap);
        for (int y = 0; y < std::min(tile.height, tileHeight); ++y) {
            for (int x = 0; x < std::min(tile.width, tileWidth); ++x) {
                const std::size_t i = (static_cast<std::size_t>(y) * tile.width + x) * 3;
                sheet.set(left + x, top + y, tile.rgb[i], tile.rgb[i + 1], tile.rgb[i + 2]);
            }
        }
        if (index % columns == 0) {
            caption << (index ? "; row " : " row ") << index / columns + 1 << ":";
        }
        caption << ' ' << frame;
        const uint32_t section = snapshot.frames[frame].section;
        if (section < snapshot.sections.size()) {
            caption << " (" << snapshot.sections[section].name << ")";
        }
    }
    caption << '.';
    if (start + frames.size() < total) {
        caption << " More with start " << start + frames.size() << ".";
    }
    return json{{"content", json::array({textContent(caption.str()),
                                         imageContent(scaled(sheet, scale))})}};
}

// ---- Identification -------------------------------------------------------------------------

std::string sectionOf(const Snapshot& snapshot, uint32_t frame)
{
    const uint32_t section = snapshot.frames[frame].section;
    return section < snapshot.sections.size() ? snapshot.sections[section].name : std::string("-");
}

std::string comparisonText(const Snapshot& snapshot, uint32_t frame)
{
    const ColorizingDMDFrameInfo& info = snapshot.frames[frame];
    return std::string("mask ") + idText(info.comparisonMask) + (info.shapeMode ? ", shape" : "");
}

// Frames as "12 (Section), 13, 14 (Other)": the section only where it changes.
std::string frameListText(const Snapshot& snapshot, const std::vector<uint32_t>& frames,
                          std::size_t limit)
{
    std::ostringstream text;
    std::string lastSection;
    for (std::size_t index = 0; index < frames.size() && index < limit; ++index) {
        const std::string section = sectionOf(snapshot, frames[index]);
        text << (index ? ", " : "") << frames[index];
        if (section != lastSection) {
            text << " (" << section << ")";
            lastSection = section;
        }
    }
    if (frames.size() > limit) {
        text << " and " << frames.size() - limit << " more";
    }
    return text.str();
}

json comparisonMasks(const Editor& editor)
{
    const Snapshot snapshot = requireSnapshot(editor, false);
    const uint32_t total = snapshot.project.originalWidth * snapshot.project.originalHeight;
    std::ostringstream text;
    text << "Comparison masks of the " << total << " original pixels. compared: the pixels the "
         << "comparison looks at; box: where they are (x, y, width, height); fewest lit: the lit "
         << "pixels among them of the frame using the mask that has the fewest, i.e. how little "
         << "content may identify a frame. Few compared or few lit pixels: the mask may catch "
         << "frames it should not (find_identification_conflicts).\n"
         << "mask | compared | box | fewest lit | frames\n";
    for (const MaskUse& use : maskUses(snapshot)) {
        text << use.mask << " | " << use.compared << " (" << percent(use.compared, total)
             << ") | ";
        if (use.compared) {
            text << use.x0 << "," << use.y0 << " " << use.x1 - use.x0 << "x" << use.y1 - use.y0;
        } else {
            text << "-";
        }
        text << " | " << (use.frames.empty() ? std::string("-")
                                              : std::to_string(use.fewestLitCompared))
             << " | " << (use.frames.empty() ? std::string("unused")
                                              : frameListText(snapshot, use.frames, 12))
             << '\n';
    }
    return json{{"content", json::array({textContent(text.str())})}};
}

json hdSurvey(const Editor& editor)
{
    const Snapshot snapshot = requireSnapshot(editor, false);
    std::ostringstream text;
    if (!snapshot.project.hdWidth) {
        text << "The project has no HD plane: nothing to create.";
        return json{{"content", json::array({textContent(text.str())})}};
    }
    text << "HD (" << snapshot.project.hdWidth << "x" << snapshot.project.hdHeight
         << ") per section: frames without an HD picture, then sprites. create_hd makes them "
            "(try_identification_changes, apply_identification_changes); scale2x keeps the "
            "colors as libserum's own upscaling does, the interpolating filters blend them. "
            "Create HD needs a project with SD and HD planes.\n"
         << "section | frames | without HD | the frames without HD\n";
    std::map<uint32_t, std::vector<uint32_t>> missing;
    std::map<uint32_t, uint32_t> total;
    for (uint32_t frame = 0; frame < snapshot.frames.size(); ++frame) {
        const uint32_t section = snapshot.frames[frame].section;
        ++total[section];
        if (!snapshot.frames[frame].hasHd) {
            missing[section].push_back(frame);
        }
    }
    for (const auto& [section, count] : total) {
        const std::vector<uint32_t>& frames = missing[section];
        text << (section < snapshot.sections.size() ? snapshot.sections[section].name
                                                    : std::string("-"))
             << " | " << count << " | " << frames.size() << " | ";
        if (frames.empty()) {
            text << "-";
        }
        for (std::size_t index = 0; index < frames.size() && index < 20; ++index) {
            text << (index ? ", " : "") << frames[index];
        }
        if (frames.size() > 20) {
            text << " and " << frames.size() - 20 << " more";
        }
        text << '\n';
    }
    const std::vector<bool> sprites = editor.spritesWithHd(snapshot.project.spriteCount);
    std::vector<uint32_t> withoutHd;
    for (uint32_t sprite = 0; sprite < sprites.size(); ++sprite) {
        if (!sprites[sprite]) {
            withoutHd.push_back(sprite);
        }
    }
    text << "Sprites without HD: " << withoutHd.size() << " of " << sprites.size();
    for (std::size_t index = 0; index < withoutHd.size(); ++index) {
        text << (index ? ", " : ": ") << withoutHd[index];
    }
    text << '\n';
    return json{{"content", json::array({textContent(text.str())})}};
}

json identificationConflicts(const Editor& editor, const json& arguments)
{
    const Snapshot snapshot = requireSnapshot(editor, false);
    std::set<uint32_t> only;
    for (const json& value : arguments.value("frames", json::array())) {
        if (!value.is_number_integer()) {
            throw ToolError("'frames' must list frame indexes.");
        }
        only.insert(value.get<uint32_t>());
    }
    const bool withSame = arguments.value("same_comparison", false);
    const std::size_t limit =
        static_cast<std::size_t>(std::clamp(arguments.value("limit", 30LL), 1LL, 500LL));
    std::vector<Catch> catches = findCatches(snapshot);
    const auto involved = [&only](const Catch& c) {
        if (only.empty() || only.count(c.frame)) {
            return true;
        }
        const auto in = [&only](const std::vector<uint32_t>& frames) {
            return std::any_of(frames.begin(), frames.end(),
                               [&only](uint32_t f) { return only.count(f) > 0; });
        };
        return in(c.otherComparison) || in(c.sameComparison);
    };
    std::vector<const Catch*> shown;
    for (const Catch& c : catches) {
        if (involved(c) && (!c.otherComparison.empty() || withSame)) {
            shown.push_back(&c);
        }
    }
    std::ostringstream text;
    text << "Frames whose comparison (mask, shape mode) also matches the originals of other "
         << "frames. The runtime tries the comparisons in frame order from the frame it found "
         << "last, wrapping around, and takes the first match: a frame caught under another "
         << "comparison is shown as the catching frame whenever that comparison comes first "
         << "(it depends on what was shown before). Frames with an equal original are "
         << "duplicates and left out. ";
    if (!withSame) {
        text << "Catches under the same comparison (the same frame to the runtime, the first in "
             << "its order wins) are left out; same_comparison: true lists them. ";
    }
    text << shown.size() << " catching frames.\n";
    for (std::size_t index = 0; index < shown.size() && index < limit; ++index) {
        const Catch& c = *shown[index];
        text << "- frame " << c.frame << " (" << sectionOf(snapshot, c.frame) << ", "
             << comparisonText(snapshot, c.frame) << ") catches ";
        if (!c.otherComparison.empty()) {
            text << c.otherComparison.size() << " under other comparisons: "
                 << frameListText(snapshot, c.otherComparison, 40);
        }
        if (withSame && !c.sameComparison.empty()) {
            text << (c.otherComparison.empty() ? "" : "; ") << c.sameComparison.size()
                 << " under the same comparison: " << frameListText(snapshot, c.sameComparison, 20);
        }
        text << '\n';
    }
    if (shown.size() > limit) {
        text << "(" << shown.size() - limit << " more; raise limit)\n";
    }
    return json{{"content", json::array({textContent(text.str())})}};
}

json frameText(const Editor& editor, const json& arguments)
{
    const Snapshot snapshot = requireSnapshot(editor, false);
    const uint32_t frame = requireFrame(snapshot.project, arguments);
    const Plane<uint8_t>& original = snapshot.originals[frame];
    const ColorizingDMDFrameInfo& info = snapshot.frames[frame];
    std::ostringstream text;
    text << "Frame " << frame << " (" << sectionOf(snapshot, frame) << ", "
         << comparisonText(snapshot, frame) << "), original " << original.width << "x"
         << original.height << ", one character per pixel: the shade (0-9, then a-z, A-Z), '.' "
         << "for 0. With the mask, pixels the comparison ignores are '#' in a second block.\n";
    const std::string plain = originalText(original, true);
    text << plain;
    if (arguments.value("with_mask", true) &&
        info.comparisonMask < snapshot.comparisonMasks.size()) {
        const Plane<uint8_t>& mask = snapshot.comparisonMasks[info.comparisonMask];
        std::string masked = plain;
        for (uint32_t y = 0; y < mask.height && y < original.height; ++y) {
            for (uint32_t x = 0; x < mask.width && x < original.width; ++x) {
                if (mask.at(x, y)) {
                    masked[y * (original.width + 1) + x] = '#';
                }
            }
        }
        text << "\nmask " << info.comparisonMask << " ('#' ignored, the shade where compared):\n"
             << masked;
    }
    return json{{"content", json::array({textContent(text.str())})}};
}

json identifyOriginal(const Editor& editor, const json& arguments)
{
    const Snapshot snapshot = requireSnapshot(editor, false);
    Plane<uint8_t> original;
    std::string what;
    if (arguments.contains("rows")) {
        std::vector<std::string> rows;
        for (const json& row : arguments["rows"]) {
            rows.push_back(row.get<std::string>());
        }
        std::string error;
        original = parseOriginalText(rows, snapshot.project.originalWidth,
                                     snapshot.project.originalHeight, snapshot.project.colorCount,
                                     error);
        if (original.empty()) {
            throw ToolError(error);
        }
        what = "The frame given";
    } else {
        const uint32_t frame = requireFrame(snapshot.project, arguments);
        original = snapshot.originals[frame];
        what = "The original of frame " + std::to_string(frame);
    }
    const std::vector<uint32_t> frames = matchingFrames(snapshot, original);
    std::ostringstream text;
    if (frames.empty()) {
        text << what << " matches no frame: the runtime does not colorize it (it shows the "
             << "frame before or the original, as the project's settings say).";
    } else {
        text << what << " matches " << frames.size() << " frames. The runtime takes the first "
             << "whose comparison it tries, in frame order from the frame it found last; more "
             << "than one comparison listed means the result depends on what was shown before.\n";
        std::map<std::string, std::vector<uint32_t>> byComparison;
        for (uint32_t frame : frames) {
            byComparison[comparisonText(snapshot, frame)].push_back(frame);
        }
        for (const auto& [comparison, members] : byComparison) {
            text << "- " << comparison << ": " << frameListText(snapshot, members, 30) << '\n';
        }
    }
    return json{{"content", json::array({textContent(text.str())})}};
}

// ---- The runtime and identification changes (editor API version 5) ------------------------

void requireRuntime(const Editor& editor)
{
    if (!editor.canRunRuntime()) {
        throw ToolError("The editor's API is version " + std::to_string(editor.apiVersion()) +
                        "; running libserum and changing identification need version 5 (a "
                        "newer editor).");
    }
}

// An original given as rows in the get_frame_text format.
Plane<uint8_t> originalFromRows(const Snapshot& snapshot, const json& rows)
{
    std::vector<std::string> lines;
    for (const json& row : rows) {
        lines.push_back(row.get<std::string>());
    }
    std::string error;
    Plane<uint8_t> original =
        parseOriginalText(lines, snapshot.project.originalWidth, snapshot.project.originalHeight,
                          snapshot.project.colorCount, error);
    if (original.empty()) {
        throw ToolError(error);
    }
    return original;
}

// One input of a sequence: a project frame's original (an index or {"frame": n}), an original
// as rows ({"rows": [...]}), either with patches over it ({"x", "y", "rows"}: shades written,
// '?' keeps the pixel), repeated "repeat" times.
std::vector<std::pair<std::string, Plane<uint8_t>>> sequenceFrom(const Snapshot& snapshot,
                                                                 const json& sequence)
{
    if (!sequence.is_array() || sequence.empty()) {
        throw ToolError("'sequence' must list the ROM frames to feed, in order.");
    }
    std::vector<std::pair<std::string, Plane<uint8_t>>> inputs;
    for (const json& item : sequence) {
        std::string label;
        Plane<uint8_t> original;
        long long repeat = 1;
        const auto projectFrame = [&](const json& value) {
            if (!value.is_number_integer() || value.get<long long>() < 0 ||
                value.get<long long>() >= static_cast<long long>(snapshot.project.frameCount)) {
                throw ToolError("A sequence item names a frame that does not exist.");
            }
            const uint32_t frame = value.get<uint32_t>();
            label = "frame " + std::to_string(frame);
            original = snapshot.originals[frame];
        };
        if (item.is_number_integer()) {
            projectFrame(item);
        } else if (item.is_object() && item.contains("frame")) {
            projectFrame(item["frame"]);
        } else if (item.is_object() && item.contains("rows")) {
            original = originalFromRows(snapshot, item["rows"]);
            label = "given";
        } else {
            throw ToolError("A sequence item is a frame index, {\"frame\": n} or {\"rows\": "
                            "[...]}.");
        }
        if (item.is_object()) {
            label = item.value("label", label);
            repeat = std::clamp(item.value("repeat", 1LL), 1LL, 100LL);
            for (const json& patch : item.value("patches", json::array())) {
                const int x0 = patch.at("x").get<int>();
                const int y0 = patch.at("y").get<int>();
                const json& rows = patch.at("rows");
                for (std::size_t r = 0; r < rows.size(); ++r) {
                    const std::string row = rows[r].get<std::string>();
                    for (std::size_t c = 0; c < row.size(); ++c) {
                        const int x = x0 + static_cast<int>(c);
                        const int y = y0 + static_cast<int>(r);
                        if (row[c] == '?' || x < 0 || y < 0 ||
                            x >= static_cast<int>(original.width) ||
                            y >= static_cast<int>(original.height)) {
                            continue;
                        }
                        std::string error;
                        const Plane<uint8_t> one = parseOriginalText(
                            {std::string(1, row[c])}, 1, 1, snapshot.project.colorCount, error);
                        if (one.empty()) {
                            throw ToolError("A patch has '" + std::string(1, row[c]) +
                                            "', no shade of the project.");
                        }
                        original.pixels[static_cast<std::size_t>(y) * original.width + x] =
                            one.pixels[0];
                    }
                }
                label += " (patched)";
            }
        }
        for (long long index = 0; index < repeat; ++index) {
            inputs.emplace_back(label, original);
        }
    }
    if (inputs.size() > 500) {
        throw ToolError("At most 500 frames per run.");
    }
    return inputs;
}

std::string outcomeText(uint32_t outcome)
{
    switch (outcome) {
        case CDMDPI_RUNTIME_NEW:
            return "new";
        case CDMDPI_RUNTIME_SAME:
            return "same picture";
        case CDMDPI_RUNTIME_INACTIVE:
            return "inactive";
        default:
            return "unknown";
    }
}

// The run as a table, and the displays as a contact sheet when asked for.
json runContent(const Snapshot& snapshot,
                const std::vector<std::pair<std::string, Plane<uint8_t>>>& inputs,
                const RuntimeRun& run, bool sheet, std::size_t firstPicture,
                const std::string& heading)
{
    std::ostringstream text;
    text << heading
         << "#: input | outcome (new: identified and shown; same picture: the display stays, "
         << "the frame identified last or one with its picture; inactive: identified, renders "
         << "nothing; unknown: identified nothing, the display stays) | identified | on display "
         << "after it\n";
    for (std::size_t index = 0; index < inputs.size(); ++index) {
        const ColorizingDMDRuntimeResult& result = run.results[index];
        text << index << ": " << inputs[index].first << " | " << outcomeText(result.outcome)
             << " | " << idText(result.identified);
        if (result.identified != CDMDPI_NONE) {
            text << " (" << sectionOf(snapshot, result.identified) << ", "
                 << comparisonText(snapshot, result.identified) << ")";
        }
        text << " | " << idText(result.shown) << '\n';
    }
    json content = json::array({textContent(text.str())});
    if (sheet && !run.pictures.empty() && firstPicture < inputs.size()) {
        const int width = static_cast<int>(run.width);
        const int height = static_cast<int>(run.height);
        const std::size_t shown = std::min<std::size_t>(inputs.size() - firstPicture, 24);
        constexpr int kGap = 3;
        // Each row: the input (the original in gray) and the display after it.
        Picture page(2 * (width + kGap) + kGap, static_cast<int>(shown) * (height + kGap) + kGap);
        for (int y = 0; y < page.height; ++y) {
            for (int x = 0; x < page.width; ++x) {
                page.set(x, y, 0, 40, 110);
            }
        }
        for (std::size_t row = 0; row < shown; ++row) {
            const std::size_t index = firstPicture + row;
            const int top = kGap + static_cast<int>(row) * (height + kGap);
            const Picture input =
                originalPicture(inputs[index].second, snapshot.project.colorCount);
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    const int ox = x * input.width / width;
                    const int oy = y * input.height / height;
                    const std::size_t i = (static_cast<std::size_t>(oy) * input.width + ox) * 3;
                    page.set(kGap + x, top + y, input.rgb[i], input.rgb[i + 1], input.rgb[i + 2]);
                    const auto [r, g, b] = fromRgb565(
                        run.pictures[index * run.width * run.height +
                                     static_cast<std::size_t>(y) * run.width + x]);
                    page.set(2 * kGap + width + x, top + y, r, g, b);
                }
            }
        }
        std::string caption = "Row by row, inputs " + std::to_string(firstPicture) + " to " +
                              std::to_string(firstPicture + shown - 1) +
                              ": the ROM frame fed (left) and the display after it (right).";
        if (firstPicture + shown < inputs.size()) {
            caption += " More with pictures_start " + std::to_string(firstPicture + shown) + ".";
        }
        content.push_back(textContent(caption));
        content.push_back(imageContent(scaled(page, 2)));
    }
    return content;
}

std::vector<uint8_t> concatenated(const std::vector<std::pair<std::string, Plane<uint8_t>>>& inputs)
{
    std::vector<uint8_t> originals;
    for (const auto& [label, original] : inputs) {
        originals.insert(originals.end(), original.pixels.begin(), original.pixels.end());
    }
    return originals;
}

std::size_t pictureStart(const json& arguments)
{
    return static_cast<std::size_t>(std::max(0LL, arguments.value("pictures_start", 0LL)));
}

json runRuntime(const Editor& editor, const json& arguments)
{
    requireRuntime(editor);
    const Snapshot snapshot = requireSnapshot(editor, false);
    const auto inputs = sequenceFrom(snapshot, arguments.value("sequence", json()));
    const bool sheet = arguments.value("pictures", true);
    const std::optional<RuntimeRun> run = editor.runOriginals(
        concatenated(inputs), static_cast<uint32_t>(inputs.size()), sheet);
    if (!run) {
        throw ToolError("The editor could not run libserum on the project.");
    }
    return json{{"content",
                 runContent(snapshot, inputs, *run, sheet, pictureStart(arguments),
                            "libserum with the whole project, fed the frames in order from a "
                            "fresh start.\n")}};
}

// A rectangle list as a plane of the original's size: 1 inside any.
std::vector<uint8_t> areasPlane(const Snapshot& snapshot, const json& areas)
{
    const uint32_t width = snapshot.project.originalWidth;
    const uint32_t height = snapshot.project.originalHeight;
    std::vector<uint8_t> plane(static_cast<std::size_t>(width) * height, 0);
    for (const json& area : areas) {
        const int x0 = std::max(0, area.at("x").get<int>());
        const int y0 = std::max(0, area.at("y").get<int>());
        const int x1 = std::min(static_cast<int>(width), x0 + area.at("width").get<int>());
        const int y1 = std::min(static_cast<int>(height), y0 + area.at("height").get<int>());
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                plane[static_cast<std::size_t>(y) * width + x] = 1;
            }
        }
    }
    return plane;
}

// A mask: "rows" with '#' for the ignored pixels (the get_frame_text mask block), or
// "ignore_areas" with "compare_areas" cut out of them.
std::vector<uint8_t> maskFrom(const Snapshot& snapshot, const json& change)
{
    const uint32_t width = snapshot.project.originalWidth;
    const uint32_t height = snapshot.project.originalHeight;
    if (change.contains("rows")) {
        const json& rows = change["rows"];
        if (rows.size() != height) {
            throw ToolError("A mask needs " + std::to_string(height) + " rows.");
        }
        std::vector<uint8_t> mask;
        for (const json& row : rows) {
            const std::string line = row.get<std::string>();
            if (line.size() != width) {
                throw ToolError("A mask row needs " + std::to_string(width) + " characters.");
            }
            for (char c : line) {
                mask.push_back(c == '#' ? 1 : 0);
            }
        }
        return mask;
    }
    std::vector<uint8_t> mask = areasPlane(snapshot, change.value("ignore_areas", json::array()));
    const std::vector<uint8_t> compare =
        areasPlane(snapshot, change.value("compare_areas", json::array()));
    for (std::size_t index = 0; index < mask.size(); ++index) {
        mask[index] = mask[index] && !compare[index] ? 1 : 0;
    }
    return mask;
}

uint16_t rgb565From(const std::string& text)
{
    if (text.size() != 7 || text[0] != '#') {
        throw ToolError("Colors are \"#rrggbb\", not '" + text + "'.");
    }
    const unsigned long value = std::stoul(text.substr(1), nullptr, 16);
    const unsigned r = (value >> 16) & 0xff;
    const unsigned g = (value >> 8) & 0xff;
    const unsigned b = value & 0xff;
    return static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

// A frame of the project, frames added by earlier changes included.
uint32_t frameArgument(uint32_t frameCount, const json& change, const char* key = "frame")
{
    const long long frame = change.at(key).get<long long>();
    if (frame < 0 || frame >= static_cast<long long>(frameCount)) {
        throw ToolError("Frame " + std::to_string(frame) + " does not exist.");
    }
    return static_cast<uint32_t>(frame);
}

uint32_t upscaleFilterFrom(const json& change)
{
    const std::string name = change.value("filter", std::string("scale2x"));
    static const std::pair<const char*, uint32_t> kFilters[] = {
        {"nearest", CDMDPI_UPSCALE_NEAREST},   {"bilinear", CDMDPI_UPSCALE_BILINEAR},
        {"bicubic", CDMDPI_UPSCALE_BICUBIC},   {"lanczos4", CDMDPI_UPSCALE_LANCZOS4},
        {"scale2x", CDMDPI_UPSCALE_SCALE2X},
    };
    for (const auto& [text, value] : kFilters) {
        if (name == text) {
            return value;
        }
    }
    throw ToolError("Filters are nearest, bilinear, bicubic, lanczos4 and scale2x, not '" + name +
                    "'.");
}

// The frames a change names: frames, and every frame of the section or with the tag named (of
// the section with the tag, if both), as the project has them now (earlier changes of the same
// call included).
std::vector<uint32_t> framesFrom(const ColorizingDMDEditorAPI* api, uint32_t frameCount,
                                 const json& change)
{
    std::vector<uint32_t> frames;
    if (change.contains("section")) {
        const std::string name = change["section"].get<std::string>();
        ColorizingDMDProjectInfo info{};
        api->GetProjectInfo(&info);
        uint32_t section = CDMDPI_NONE;
        for (uint32_t index = 0; index < info.sectionCount; ++index) {
            char text[64] = {};
            uint32_t first = 0;
            if (api->GetSection(index, text, sizeof text, &first) && name == text) {
                section = index;
            }
        }
        if (section == CDMDPI_NONE) {
            throw ToolError("There is no section '" + name + "'.");
        }
        for (uint32_t frame = 0; frame < frameCount; ++frame) {
            ColorizingDMDFrameInfo frameInfo{};
            if (api->GetFrameInfo(frame, &frameInfo) && frameInfo.section == section) {
                frames.push_back(frame);
            }
        }
    }
    if (change.contains("tag")) {
        const std::string tag = change["tag"].get<std::string>();
        const std::vector<uint32_t> tagged = taggedFramesNow(api, frameCount, tag);
        frames = change.contains("section") ? inBoth(frames, tagged) : tagged;
        if (frames.empty()) {
            throw ToolError("No frame of the section has the tag '" + tag + "'.");
        }
    }
    for (const json& frame : change.value("frames", json::array())) {
        const long long index = frame.get<long long>();
        if (index < 0 || index >= static_cast<long long>(frameCount)) {
            throw ToolError("Frame " + std::to_string(index) + " does not exist.");
        }
        frames.push_back(static_cast<uint32_t>(index));
    }
    if (frames.empty()) {
        throw ToolError("The change names no frame (frames, section or tag).");
    }
    return frames;
}

void requireApi(const ColorizingDMDEditorAPI* api, int version, const std::string& what)
{
    if (api->version < version) {
        throw ToolError(what + " needs editor API version " + std::to_string(version) +
                        "; this editor has " + std::to_string(api->version) + ".");
    }
}

// A speaker light color, "#rrggbb" or "#wwrrggbb", as 0xWWRRGGBB.
uint32_t lightColorFrom(const std::string& text)
{
    if ((text.size() != 7 && text.size() != 9) || text[0] != '#') {
        throw ToolError("Light colors are \"#rrggbb\" or \"#wwrrggbb\", not '" + text + "'.");
    }
    return static_cast<uint32_t>(std::stoul(text.substr(1), nullptr, 16));
}

// Parts of a frame's settings (CDMDPI_SETTINGS_*) from their names.
uint32_t settingsPartsFrom(const json& names)
{
    static const std::pair<const char*, uint32_t> kParts[] = {
        {"dynamic_zones", CDMDPI_SETTINGS_DYNAMIC_ZONES},
        {"dynamic_colors", CDMDPI_SETTINGS_DYNAMIC_COLORS},
        {"dynamic_shadows", CDMDPI_SETTINGS_DYNAMIC_SHADOWS},
        {"background", CDMDPI_SETTINGS_BACKGROUND},
        {"background_mask", CDMDPI_SETTINGS_BACKGROUND_MASK},
        {"sprites", CDMDPI_SETTINGS_SPRITES},
        {"color_rotations", CDMDPI_SETTINGS_COLOR_ROTATIONS},
        {"identification", CDMDPI_SETTINGS_IDENTIFICATION},
        {"trigger", CDMDPI_SETTINGS_TRIGGER},
        {"lights", CDMDPI_SETTINGS_LIGHTS},
        {"duration", CDMDPI_SETTINGS_DURATION},
        {"dof_events", CDMDPI_SETTINGS_DOF_EVENTS},
    };
    uint32_t parts = 0;
    for (const json& value : names) {
        const std::string name = value.get<std::string>();
        bool known = false;
        for (const auto& [text, part] : kParts) {
            if (name == text) {
                parts |= part;
                known = true;
            }
        }
        if (!known) {
            throw ToolError("Unknown part '" + name + "'.");
        }
    }
    return parts;
}

// What a scene shows when it has played (CDMDPI_SCENE_KEEP_LAST, _BLACK, _PREVIOUS).
uint32_t sceneFinishFrom(const json& change)
{
    const std::string finish = change.value("finish", std::string("keep_last"));
    if (finish == "keep_last") {
        return CDMDPI_SCENE_KEEP_LAST;
    }
    if (finish == "black") {
        return CDMDPI_SCENE_BLACK;
    }
    if (finish == "previous") {
        return CDMDPI_SCENE_PREVIOUS;
    }
    throw ToolError("finish is keep_last, black or previous, not '" + finish + "'.");
}

// How a scene plays: CDMDPI_SCENE_* from their names.
uint32_t sceneFlagsFrom(const ColorizingDMDEditorAPI* api, const json& change)
{
    static const std::pair<const char*, uint32_t> kFlags[] = {
        {"interruptable", CDMDPI_SCENE_INTERRUPTABLE},
        {"immediate_start", CDMDPI_SCENE_IMMEDIATE_START},
        {"random_group", CDMDPI_SCENE_RANDOM_GROUP},
        {"background", CDMDPI_SCENE_BACKGROUND},
        {"only_dynamic", CDMDPI_SCENE_ONLY_DYNAMIC},
        {"replace_black", CDMDPI_SCENE_REPLACE_BLACK},
        {"resume", CDMDPI_SCENE_RESUME},
        {"back_and_forth", CDMDPI_SCENE_BACK_AND_FORTH},
        {"start_with_next_frame", CDMDPI_SCENE_START_WITH_NEXT_FRAME},
    };
    uint32_t flags = 0;
    for (const json& value : change.value("flags", json::array())) {
        const std::string name = value.get<std::string>();
        bool known = false;
        for (const auto& [text, flag] : kFlags) {
            if (name == text) {
                if (flag == CDMDPI_SCENE_START_WITH_NEXT_FRAME) {
                    requireApi(api, 14, "start_with_next_frame");
                }
                flags |= flag;
                known = true;
            }
        }
        if (!known) {
            throw ToolError("Unknown scene flag '" + name + "'.");
        }
    }
    return flags;
}

// The proposal at the path, or a ToolError.
DumpProposal proposalFrom(const json& arguments)
{
    const std::string path = arguments.at("path").get<std::string>();
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw ToolError("The file " + path + " cannot be read.");
    }
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    std::string error;
    std::optional<DumpProposal> proposal = parseProposal(text, error);
    if (!proposal) {
        throw ToolError(error);
    }
    return std::move(*proposal);
}

std::vector<uint32_t> numbersFrom(const json& arguments, const char* key)
{
    return arguments.value(key, std::vector<uint32_t>{});
}

std::string framesText(const std::vector<uint32_t>& frames, std::size_t limit = 12)
{
    std::string text;
    for (std::size_t index = 0; index < frames.size() && index < limit; ++index) {
        text += (index ? ", " : "") + std::to_string(frames[index]);
    }
    if (frames.size() > limit) {
        text += " ... (" + std::to_string(frames.size()) + ")";
    }
    return text.empty() ? std::string("-") : text;
}

enum class Zones { made, painted, refused };

// The areas as dynamic zones of the frame, each in the next set the frame does not use, in
// the colors the frame has there: it looks as before, and shows what the ROM shows. Pixels in a
// zone already stay in it. With keepPainted nothing is done to a frame that would look
// different, as it was painted in more than one color per shade.
Zones addZones(const EditSession& session, const Snapshot& snapshot, uint32_t frame,
               const std::vector<const std::vector<uint8_t>*>& areas, bool keepPainted = false)
{
    const ColorizingDMDEditorAPI* api = session.api();
    const Plane<uint8_t>& original = snapshot.originals[frame];
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> zones(api->GetDynamicMask(frame, nullptr, 0, &width, &height));
    api->GetDynamicMask(frame, zones.data(), static_cast<uint32_t>(zones.size()), nullptr,
                        nullptr);
    Plane<uint16_t> colorized;
    colorized.pixels.resize(
        api->GetColorizedFrame(frame, 0, nullptr, 0, &colorized.width, &colorized.height));
    api->GetColorizedFrame(frame, 0, colorized.pixels.data(),
                           static_cast<uint32_t>(colorized.pixels.size()), nullptr, nullptr);
    std::vector<uint16_t> plain(snapshot.project.colorCount);
    api->GetPlainColors(plain.data(), static_cast<uint32_t>(plain.size()));
    if (zones.empty() || width < original.width || height < original.height) {
        return Zones::refused;
    }
    const uint32_t sx = width / original.width;
    const uint32_t sy = height / original.height;
    uint32_t set = 0;
    for (uint8_t used : zones) {
        set = used == 255 ? set : std::max<uint32_t>(set, used + 1U);
    }
    std::vector<std::pair<uint32_t, std::vector<uint16_t>>> colors;
    for (const std::vector<uint8_t>* area : areas) {
        const std::vector<uint16_t> own = zoneColors(original, colorized, *area, plain);
        if (keepPainted && !keepsLook(original, colorized, zones, *area, own)) {
            return Zones::painted;
        }
        bool used = false;
        for (uint32_t y = 0; y < original.height * sy; ++y) {
            for (uint32_t x = 0; x < original.width * sx; ++x) {
                uint8_t& zone = zones[static_cast<std::size_t>(y) * width + x];
                if (zone == 255 &&
                    (*area)[static_cast<std::size_t>(y / sy) * original.width + x / sx]) {
                    if (set >= CDMDPI_DYNAMIC_SETS) {
                        return Zones::refused;
                    }
                    zone = static_cast<uint8_t>(set);
                    used = true;
                }
            }
        }
        if (used) {
            colors.emplace_back(set++, own);
        }
    }
    bool made = colors.empty() || session.setDynamicZones(frame, zones);
    for (const auto& [index, values] : colors) {
        made = made && session.setDynamicColors(frame, index, values);
    }
    return made ? Zones::made : Zones::refused;
}

// The change apply_dump_proposal. Counts the masks it adds and the frames it deletes.
std::string applyProposal(const EditSession& session, const Snapshot& snapshot,
                          const json& change, uint32_t& maskCount, uint32_t& frameCount)
{
    if (frameCount != snapshot.project.frameCount) {
        throw ToolError("apply_dump_proposal comes before changes that add or delete frames.");
    }
    const DumpProposal proposal = proposalFrom(change);
    const ProposalMatch match = matchProposal(proposal, snapshot);
    const std::vector<uint32_t> masks = numbersFrom(change, "masks");
    const std::vector<uint32_t> scenes = numbersFrom(change, "scenes");
    const auto refuse = [](const std::string& what) {
        throw ToolError("The editor refused " + what + "; nothing was changed.");
    };
    // The frames of the chosen scenes: the first stands for all, the others go.
    std::set<uint32_t> inScenes;
    std::vector<uint32_t> dropped;
    std::string text;
    for (uint32_t effect : scenes) {
        std::size_t scene = 0;
        while (scene < proposal.scenes.size() && (proposal.scenes[scene].effect != effect ||
                                                  proposal.scenes[scene].originals.empty())) {
            ++scene;
        }
        if (scene == proposal.scenes.size()) {
            throw ToolError("The proposal has no frame for effect " + std::to_string(effect) +
                            ".");
        }
        const std::vector<uint32_t>& frames = match.byScene[scene];
        if (frames.empty()) {
            continue;
        }
        const std::vector<uint8_t>& hidden = proposal.scenes[scene].mask;
        if (!session.addComparisonMask(hidden, {frames.front()}) ||
            addZones(session, snapshot, frames.front(), {&hidden}) != Zones::made) {
            refuse("the mask or zones of effect " + std::to_string(effect));
        }
        ++maskCount;
        for (uint32_t frame : frames) {
            if (inScenes.insert(frame).second && frame != frames.front()) {
                dropped.push_back(frame);
            }
        }
        text += "frame " + std::to_string(frames.front()) + " stands for " +
                std::to_string(frames.size()) + " frames of effect " + std::to_string(effect) +
                ", ";
    }
    uint32_t added = 0;
    uint32_t changed = 0;
    const bool keepPainted = proposal.byScene && !change.value("painted", false);
    std::vector<uint32_t> painted;
    // The frames' zones; those that got them, without the painted ones that stay as they are.
    const auto zoned = [&](const std::vector<uint32_t>& frames) {
        std::vector<uint32_t> done;
        for (uint32_t frame : frames) {
            std::vector<const std::vector<uint8_t>*> areas;
            for (const ProposedZone& zone : match.frames[frame]->zones) {
                areas.push_back(&proposal.areas[zone.area]);
            }
            const Zones result = areas.empty() ? Zones::made
                                               : addZones(session, snapshot, frame, areas,
                                                          keepPainted);
            if (result == Zones::refused) {
                refuse("the dynamic zones of frame " + std::to_string(frame));
            }
            (result == Zones::made ? done : painted).push_back(frame);
        }
        changed += static_cast<uint32_t>(done.size());
        return done;
    };
    const auto compareShapes = [&](const std::vector<uint32_t>& frames, uint32_t mask) {
        for (uint32_t frame : frames) {
            if (match.frames[frame]->shape && !session.setFrameComparison(frame, mask, true)) {
                refuse("the shape mode of frame " + std::to_string(frame));
            }
        }
    };
    for (uint32_t mask = 0; mask < proposal.masks.size(); ++mask) {
        if (change.contains("masks") &&
            std::find(masks.begin(), masks.end(), mask) == masks.end()) {
            continue;
        }
        std::vector<uint32_t> frames;
        for (uint32_t frame : match.byMask[mask]) {
            if (!inScenes.count(frame)) {
                frames.push_back(frame);
            }
        }
        frames = zoned(frames);
        if (frames.empty()) {
            continue;
        }
        if (!session.addComparisonMask(proposal.masks[mask], frames)) {
            refuse("mask " + std::to_string(mask) + " of the proposal (a project has at most 64)");
        }
        compareShapes(frames, maskCount);
        ++maskCount;
        ++added;
    }
    if (!change.contains("masks")) {
        compareShapes(zoned(match.unmasked), CDMDPI_NONE);
    }
    if (!dropped.empty()) {
        std::sort(dropped.begin(), dropped.end());
        if (!session.deleteFrames(dropped)) {
            refuse("to delete the scenes' other frames");
        }
        frameCount -= static_cast<uint32_t>(dropped.size());
    }
    return text + std::to_string(added) + " masks and their dynamic zones for " +
           std::to_string(changed) + " frames, " + std::to_string(dropped.size()) +
           " frames deleted" +
           (painted.empty() ? std::string()
                            : "; left as they are, as the zones would cover what is painted "
                              "in them: " + framesText(painted, 100));
}

// ---- PUP packs -------------------------------------------------------------------------

// A file's contents; nothing when it cannot be read or is larger than any file of a pack that
// is read here.
std::optional<std::string> packFile(const std::filesystem::path& path)
{
    constexpr std::uintmax_t kLargest = 8U << 20U;
    std::error_code error;
    const std::uintmax_t size = std::filesystem::file_size(path, error);
    std::ifstream file(path, std::ios::binary);
    if (error || size > kLargest || !file) {
        return std::nullopt;
    }
    return std::string{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

struct PupPack {
    std::vector<PupBitmap> bitmaps;
    // The triggers that play something, with their rows' descriptions.
    std::map<uint32_t, std::vector<std::string>> played;
    // Played triggers without a bitmap, bitmaps whose trigger plays nothing, and files that are
    // no bitmaps, with the reason.
    std::vector<uint32_t> withoutBitmap;
    std::vector<uint32_t> unused;
    std::vector<std::string> unread;
    // PinUP compares the shades too (ExactColorMatch.txt), not only what is lit.
    bool exactShades = false;
};

// The DMD triggers of the pack in the folder "path", or a ToolError. "triggers" takes only
// these numbers, "inactive" also the bitmaps whose trigger plays nothing.
PupPack pupPackFrom(const Snapshot& snapshot, const json& arguments)
{
    const uint32_t shades = snapshot.project.colorCount;
    const uint32_t width = snapshot.project.originalWidth;
    const uint32_t height = snapshot.project.originalHeight;
    if ((shades != 4 && shades != 16) ||
        pupView({width, height, std::vector<uint8_t>(std::size_t{width} * height, 0)}, shades)
            .empty()) {
        throw ToolError("The PUP plugin compares bitmaps only with ROM frames of 4 or 16 shades "
                        "and 128x16, 128x32, 192x64 or 256x64 pixels; this project has others.");
    }
    const std::string given = arguments.at("path").get<std::string>();
    const std::filesystem::path folder(
        std::u8string(given.begin(), given.end()));
    const auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };
    std::filesystem::path captures;
    std::filesystem::path rows;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        const std::string name = lower(entry.path().filename().string());
        if (name == "pupcapture") {
            captures = entry.path();
        } else if (name == "triggers.pup") {
            rows = entry.path();
        }
    }
    if (error) {
        throw ToolError("The folder " + given + " cannot be read.");
    }
    const std::optional<std::string> text =
        rows.empty() ? std::nullopt : packFile(rows);
    if (captures.empty() || !text) {
        throw ToolError("The folder " + given + " is no PUP pack with DMD triggers: it needs " +
                        "triggers.pup and the folder PupCapture. A pack's folder has the name of "
                        "the ROM.");
    }
    PupPack pack;
    pack.played = parsePupTriggers(*text);
    std::map<uint32_t, std::filesystem::path> files;
    static const std::regex kNumber(R"((\d{1,5})\.bmp$)", std::regex::icase);
    for (const auto& entry : std::filesystem::directory_iterator(captures, error)) {
        const std::string name = entry.path().filename().string();
        std::smatch number;
        if (std::regex_search(name, number, kNumber)) {
            files[static_cast<uint32_t>(std::stoul(number[1].str()))] = entry.path();
        }
        pack.exactShades = pack.exactShades || lower(name) == "exactcolormatch.txt";
    }
    const std::vector<uint32_t> only = numbersFrom(arguments, "triggers");
    const auto chosen = [&only](uint32_t trigger) {
        return only.empty() || std::find(only.begin(), only.end(), trigger) != only.end();
    };
    for (uint32_t trigger : only) {
        if (!files.count(trigger)) {
            throw ToolError("The pack has no bitmap for D" + std::to_string(trigger) + ".");
        }
    }
    for (const auto& [trigger, path] : files) {
        if (!chosen(trigger)) {
            continue;
        }
        if (!pack.played.count(trigger) && !arguments.value("inactive", false)) {
            pack.unused.push_back(trigger);
            continue;
        }
        std::string why = "cannot be read";
        const std::optional<std::string> file = packFile(path);
        std::optional<PupBitmap> bitmap =
            file ? parsePupBitmap(*file, trigger, shades, why) : std::nullopt;
        if (trigger == 0 || trigger > CDMDPI_LAST_PUP_TRIGGER) {
            bitmap.reset();
            why = "a frame's PUP trigger is 1 to " + std::to_string(CDMDPI_LAST_PUP_TRIGGER);
        }
        if (bitmap) {
            pack.bitmaps.push_back(std::move(*bitmap));
        } else {
            pack.unread.push_back(path.filename().string() + ": " + why);
        }
    }
    for (const auto& [trigger, names] : pack.played) {
        if (chosen(trigger) && !files.count(trigger)) {
            pack.withoutBitmap.push_back(trigger);
        }
    }
    return pack;
}

// The change apply_pup_triggers.
std::string applyPupTriggers(const EditSession& session, const Snapshot& snapshot,
                             const json& change, uint32_t frameCount)
{
    if (frameCount != snapshot.project.frameCount) {
        throw ToolError("apply_pup_triggers comes before changes that add or delete frames.");
    }
    const ColorizingDMDEditorAPI* api = session.api();
    const PupPack pack = pupPackFrom(snapshot, change);
    const PupMatch match =
        matchPupBitmaps(pack.bitmaps, snapshot, change.value("other_shades", false));
    std::set<uint32_t> triggers;
    std::vector<uint32_t> kept;
    uint32_t set = 0;
    for (const auto& [frame, trigger] : match.triggers) {
        uint32_t pup = CDMDPI_NONE;
        uint32_t scene = CDMDPI_NONE;
        uint32_t monochrome = CDMDPI_MONOCHROME_NONE;
        api->GetFrameTriggers(frame, &pup, &scene, &monochrome);
        if (pup != CDMDPI_NONE && pup != trigger && !change.value("replace", false)) {
            kept.push_back(frame);
            continue;
        }
        if (pup != trigger && !api->SetFramePupTrigger(session.endpoint(), frame, trigger)) {
            throw ToolError("The editor refused PUP trigger " + std::to_string(trigger) +
                            " for frame " + std::to_string(frame) +
                            " (a frame of a scene takes none); nothing was changed.");
        }
        set += pup != trigger ? 1 : 0;
        triggers.insert(trigger);
    }
    std::string text = std::to_string(set) + " frames got a PUP trigger, " +
                       std::to_string(triggers.size()) + " triggers of the pack are in place";
    if (!kept.empty()) {
        text += "; frames with another PUP trigger were left as they are: " +
                std::to_string(kept.size()) + ", the first " + std::to_string(kept.front());
    }
    return text;
}

// A project of 256x64 originals has the HD plane only.
bool hasHdPlaneOnly(const ColorizingDMDProjectInfo& project)
{
    return project.hdWidth > 0 && project.originalWidth == project.hdWidth;
}

// The frames a change of backgrounds or tags is for: frame, or as framesFrom().
std::vector<uint32_t> singleOrFramesFrom(const ColorizingDMDEditorAPI* api, uint32_t frameCount,
                                           const json& change)
{
    if (!change.contains("frame")) {
        return framesFrom(api, frameCount, change);
    }
    if (change.contains("frames") || change.contains("section") || change.contains("tag")) {
        throw ToolError("Name the frames by frame alone, or by frames, section and tag.");
    }
    return {frameArgument(frameCount, change)};
}

// The tags a change lists, as the editor takes them: separated by commas.
std::string tagListFrom(const json& change, const char* key)
{
    std::vector<std::string> tags;
    for (const json& value : change.value(key, json::array())) {
        const std::string tag = value.get<std::string>();
        if (tag.find_first_not_of(" \t") == std::string::npos ||
            tag.find_first_of(",\r\n") != std::string::npos) {
            throw ToolError("A tag is a text without commas and line breaks.");
        }
        tags.push_back(tag);
    }
    return joined(tags);
}

std::string frameNames(const std::vector<uint32_t>& frames)
{
    return frames.size() == 1 ? "frame " + std::to_string(frames.front())
                              : std::to_string(frames.size()) + " frames";
}

// The change add_background: the colorized picture of like_frame as the new background, or
// black; its index.
uint32_t addBackground(const EditSession& session, const Snapshot& snapshot, const json& change,
                       uint32_t frameCount)
{
    const ColorizingDMDEditorAPI* api = session.api();
    const ColorizingDMDProjectInfo& project = snapshot.project;
    const bool hdOnly = hasHdPlaneOnly(project);
    const bool hd = hdOnly || change.value("hd", false);
    if (hd && project.hdWidth == 0) {
        throw ToolError("This project has no HD plane; add the background without hd.");
    }
    const bool copies = change.contains("like_frame") && !change["like_frame"].is_null();
    const uint32_t like = copies ? frameArgument(frameCount, change, "like_frame") : CDMDPI_NONE;
    const auto picture = [&](bool hdPlane) {
        std::vector<uint16_t> pixels(
            hdPlane ? static_cast<std::size_t>(project.hdWidth) * project.hdHeight
                    : static_cast<std::size_t>(project.sdWidth) * project.sdHeight);
        const auto count = static_cast<uint32_t>(pixels.size());
        if (copies && api->GetColorizedFrame(like, hdPlane ? 1 : 0, pixels.data(), count, nullptr,
                                             nullptr) != count) {
            throw ToolError("Frame " + std::to_string(like) + " has no " +
                            (hdPlane ? "HD" : "SD") +
                            " picture for the background (create_hd makes an HD one).");
        }
        return pixels;
    };
    const std::optional<uint32_t> background =
        session.addBackground(hdOnly ? std::vector<uint16_t>() : picture(false),
                              hd ? picture(true) : std::vector<uint16_t>());
    if (!background) {
        throw ToolError("The editor refused the new background (a project holds at most 255); "
                        "nothing was changed.");
    }
    return *background;
}

// The mask of the change set_background_mask on the plane, 1 where the background shows:
// "rows" of the plane's size with '#' there, or "areas" in original pixels.
std::vector<uint8_t> backgroundMaskFrom(const Snapshot& snapshot, const json& change, bool hd)
{
    const uint32_t width = hd ? snapshot.project.hdWidth : snapshot.project.sdWidth;
    const uint32_t height = hd ? snapshot.project.hdHeight : snapshot.project.sdHeight;
    if (change.contains("rows") == change.contains("areas")) {
        throw ToolError("set_background_mask needs either rows or areas.");
    }
    std::vector<uint8_t> shown;
    shown.reserve(static_cast<std::size_t>(width) * height);
    if (change.contains("rows")) {
        const json& rows = change["rows"];
        if (rows.size() != height) {
            throw ToolError(std::string("The ") + (hd ? "HD" : "SD") +
                            " background mask needs " + std::to_string(height) + " rows, not " +
                            std::to_string(rows.size()) + ".");
        }
        for (const json& row : rows) {
            const std::string line = row.get<std::string>();
            if (line.size() != width) {
                throw ToolError(std::string("A row of the ") + (hd ? "HD" : "SD") +
                                " background mask needs " + std::to_string(width) +
                                " characters, not " + std::to_string(line.size()) + ".");
            }
            for (char c : line) {
                shown.push_back(c == '#' ? 1 : 0);
            }
        }
        return shown;
    }
    const std::vector<uint8_t> inside = areasPlane(snapshot, change["areas"]);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const std::size_t ox = x * snapshot.project.originalWidth / width;
            const std::size_t oy = y * snapshot.project.originalHeight / height;
            shown.push_back(inside[oy * snapshot.project.originalWidth + ox]);
        }
    }
    return shown;
}

// The change set_background_mask; what was done.
std::string setBackgroundMasks(const EditSession& session, const Snapshot& snapshot,
                               const json& change, uint32_t frameCount)
{
    const ColorizingDMDEditorAPI* api = session.api();
    const std::vector<uint32_t> frames = singleOrFramesFrom(api, frameCount, change);
    const std::string plane =
        change.value("plane", std::string(hasHdPlaneOnly(snapshot.project) ? "hd" : "sd"));
    if (plane != "sd" && plane != "hd") {
        throw ToolError("plane is sd or hd, not '" + plane + "'.");
    }
    const bool hd = plane == "hd";
    if (hd ? snapshot.project.hdWidth == 0 : hasHdPlaneOnly(snapshot.project)) {
        throw ToolError(std::string("This project has no ") + (hd ? "HD" : "SD") + " plane.");
    }
    const std::vector<uint8_t> shown = backgroundMaskFrom(snapshot, change, hd);
    for (uint32_t frame : frames) {
        ColorizingDMDFrameInfo info{};
        if (hd && api->GetFrameInfo(frame, &info) && !info.hasHd) {
            throw ToolError("Frame " + std::to_string(frame) +
                            " has no HD, so no HD mask; create_hd makes both. Nothing was "
                            "changed.");
        }
        if (!session.setBackgroundMask(frame, hd, shown)) {
            throw ToolError("The editor refused the background mask of frame " +
                            std::to_string(frame) + "; nothing was changed.");
        }
    }
    return frameNames(frames) + ": " + (hd ? "HD" : "SD") + " background mask, " +
           std::to_string(std::count(shown.begin(), shown.end(), uint8_t{1})) +
           " pixels let the background show";
}

// Makes the changes in the open batch (on the main thread); a description per change, or a
// ToolError naming the change the editor refused.
std::vector<std::string> makeChanges(const EditSession& session, const Snapshot& snapshot,
                                     const json& changes)
{
    const ColorizingDMDEditorAPI* api = session.api();
    std::vector<std::string> done;
    uint32_t maskCount = snapshot.project.comparisonMaskCount;
    uint32_t frameCount = snapshot.project.frameCount;
    uint32_t backgroundCount = snapshot.project.backgroundCount;
    for (const json& change : changes) {
        const std::string op = change.value("op", std::string());
        bool made = false;
        std::string what;
        if (op == "set_comparison") {
            const uint32_t frame = frameArgument(frameCount, change);
            const uint32_t mask = change.contains("mask") && !change["mask"].is_null()
                                      ? change["mask"].get<uint32_t>()
                                      : CDMDPI_NONE;
            const bool shape = change.value("shape", false);
            made = session.setFrameComparison(frame, mask, shape);
            what = "frame " + std::to_string(frame) + ": mask " + idText(mask) +
                   (shape ? ", shape mode" : "");
        } else if (op == "add_mask") {
            std::vector<uint32_t> frames;
            for (const json& frame : change.value("frames", json::array())) {
                frames.push_back(frame.get<uint32_t>());
            }
            made = session.addComparisonMask(maskFrom(snapshot, change), frames);
            what = "new mask " + std::to_string(maskCount) + " for " +
                   std::to_string(frames.size()) + " frames";
            maskCount += made ? 1 : 0;
        } else if (op == "apply_dump_proposal") {
            if (!change.value("scenes", json::array()).empty()) {
                requireApi(api, 8, "Deleting the frames of a scene");
            }
            what = applyProposal(session, snapshot, change, maskCount, frameCount);
            made = true;
        } else if (op == "set_mask") {
            const uint32_t mask = change.at("mask").get<uint32_t>();
            made = session.setComparisonMask(mask, maskFrom(snapshot, change));
            what = "mask " + std::to_string(mask) + " changed";
        } else if (op == "set_dynamic_zones") {
            const uint32_t frame = frameArgument(frameCount, change);
            const long long set = change.value("set", 0LL);
            if (set < 0 || set >= CDMDPI_DYNAMIC_SETS) {
                throw ToolError("A dynamic set is 0 to 31.");
            }
            uint32_t width = 0;
            uint32_t height = 0;
            std::vector<uint8_t> zones(api->GetDynamicMask(frame, nullptr, 0, &width, &height));
            api->GetDynamicMask(frame, zones.data(), static_cast<uint32_t>(zones.size()), nullptr,
                                nullptr);
            if (change.value("clear", false)) {
                std::fill(zones.begin(), zones.end(), uint8_t{255});
            }
            const std::vector<uint8_t> inside = areasPlane(snapshot, change.value("areas", json()));
            const uint32_t sx = std::max<uint32_t>(1, width / snapshot.project.originalWidth);
            const uint32_t sy = std::max<uint32_t>(1, height / snapshot.project.originalHeight);
            for (uint32_t y = 0; y < height; ++y) {
                for (uint32_t x = 0; x < width; ++x) {
                    if (inside[static_cast<std::size_t>(y / sy) * snapshot.project.originalWidth +
                               x / sx]) {
                        zones[static_cast<std::size_t>(y) * width + x] = static_cast<uint8_t>(set);
                    }
                }
            }
            made = session.setDynamicZones(frame, zones);
            what = "frame " + std::to_string(frame) + ": dynamic zones of set " +
                   std::to_string(set);
        } else if (op == "copy_dynamic") {
            // Another frame's dynamic zones, the colors of all its sets and their shadows, as
            // Copy Frame Settings copies them: for a frame whose zones should match frames of
            // its kind. Before editor API 7 the shadows cannot be copied.
            const uint32_t frame = frameArgument(frameCount, change);
            const uint32_t like = frameArgument(frameCount, change, "like");
            if (api->version >= 7) {
                made = session.copyFrameSettings(like, {frame},
                                                 CDMDPI_SETTINGS_DYNAMIC_ZONES |
                                                     CDMDPI_SETTINGS_DYNAMIC_COLORS |
                                                     CDMDPI_SETTINGS_DYNAMIC_SHADOWS);
            } else {
                uint32_t width = 0;
                uint32_t height = 0;
                std::vector<uint8_t> zones(
                    api->GetDynamicMask(like, nullptr, 0, &width, &height));
                api->GetDynamicMask(like, zones.data(), static_cast<uint32_t>(zones.size()),
                                    nullptr, nullptr);
                std::vector<uint16_t> colors(api->GetDynamicColors(like, nullptr, 0));
                api->GetDynamicColors(like, colors.data(), static_cast<uint32_t>(colors.size()));
                const std::size_t perSet = colors.size() / CDMDPI_DYNAMIC_SETS;
                made = !zones.empty() && perSet > 0 && session.setDynamicZones(frame, zones);
                for (uint32_t set = 0; made && set < CDMDPI_DYNAMIC_SETS; ++set) {
                    const std::vector<uint16_t> one(colors.begin() + set * perSet,
                                                    colors.begin() + (set + 1) * perSet);
                    made = session.setDynamicColors(frame, set, one);
                }
            }
            what = "frame " + std::to_string(frame) + ": dynamic zones, colors" +
                   (api->version >= 7 ? " and shadows" : " (no shadows before editor API 7)") +
                   " of frame " + std::to_string(like);
        } else if (op == "set_dynamic_colors") {
            const uint32_t frame = frameArgument(frameCount, change);
            std::vector<uint16_t> colors;
            for (const json& color : change.at("colors")) {
                colors.push_back(rgb565From(color.get<std::string>()));
            }
            const uint32_t set = change.value("set", 0U);
            made = session.setDynamicColors(frame, set, colors);
            what = "frame " + std::to_string(frame) + ": colors of dynamic set " +
                   std::to_string(set);
        } else if (op == "add_frame") {
            if (api->version < 6) {
                throw ToolError("Adding frames needs editor API version 6; this editor has " +
                                std::to_string(api->version) + ".");
            }
            const uint32_t like = frameArgument(frameCount, change, "like");
            if (!change.contains("original")) {
                throw ToolError("add_frame needs the original, as a sequence item.");
            }
            const auto original = sequenceFrom(snapshot, json::array({change["original"]}));
            const std::optional<uint32_t> frame =
                session.addFrame(original.front().second.pixels, like);
            made = frame.has_value();
            what = made ? "new frame " + std::to_string(*frame) + " like frame " +
                              std::to_string(like)
                        : "a frame like frame " + std::to_string(like);
            frameCount += made ? 1 : 0;
        } else if (op == "create_hd") {
            requireApi(api, 8, "Create HD");
            const std::vector<uint32_t> frames = framesFrom(api, frameCount, change);
            const uint32_t flags =
                (change.value("background_mask", true) ? CDMDPI_HD_BACKGROUND_MASK : 0u) |
                (change.value("background_image", true) ? CDMDPI_HD_BACKGROUND_IMAGE : 0u);
            made = session.createFrameHd(frames, upscaleFilterFrom(change), flags);
            what = "HD for " + std::to_string(frames.size()) + " frames (" +
                   change.value("filter", std::string("scale2x")) + ")";
        } else if (op == "create_sprite_hd") {
            requireApi(api, 8, "Create HD");
            const uint32_t sprite = change.at("sprite").get<uint32_t>();
            made = session.createSpriteHd(sprite, upscaleFilterFrom(change));
            what = "HD for sprite " + std::to_string(sprite);
        } else if (op == "delete_frames") {
            requireApi(api, 8, "Deleting frames");
            const std::vector<uint32_t> frames = framesFrom(api, frameCount, change);
            made = session.deleteFrames(frames);
            what = std::to_string(frames.size()) + " frames deleted";
            const std::set<uint32_t> unique(frames.begin(), frames.end());
            frameCount -= made ? static_cast<uint32_t>(unique.size()) : 0u;
        } else if (op == "set_section") {
            requireApi(api, 8, "Sections");
            const uint32_t frame = frameArgument(frameCount, change);
            const std::string name = change.at("name").get<std::string>();
            made = session.setSection(frame, name);
            what = "section '" + name + "' at frame " + std::to_string(frame);
        } else if (op == "change_tags") {
            requireApi(api, 19, "Changing tags");
            const std::vector<uint32_t> frames = singleOrFramesFrom(api, frameCount, change);
            const std::string add = tagListFrom(change, "add_tags");
            const std::string remove = tagListFrom(change, "remove_tags");
            if (add.empty() && remove.empty()) {
                throw ToolError("change_tags needs add_tags or remove_tags.");
            }
            made = session.changeFrameTags(frames, add, remove);
            what = frameNames(frames) + ":" + (add.empty() ? "" : " tagged '" + add + "'") +
                   (add.empty() || remove.empty() ? "" : ",") +
                   (remove.empty() ? "" : " no longer tagged '" + remove + "'");
        } else if (op == "delete_section") {
            requireApi(api, 8, "Sections");
            // By name, as the project has it now (earlier changes of this call included).
            const std::string name = change.at("name").get<std::string>();
            ColorizingDMDProjectInfo info{};
            api->GetProjectInfo(&info);
            uint32_t section = CDMDPI_NONE;
            for (uint32_t index = 0; index < info.sectionCount; ++index) {
                char text[64] = {};
                uint32_t first = 0;
                if (api->GetSection(index, text, sizeof text, &first) && name == text) {
                    section = index;
                }
            }
            if (section == CDMDPI_NONE) {
                throw ToolError("There is no section '" + name + "'.");
            }
            made = session.deleteSection(section);
            what = "section '" + name + "' deleted";
        } else if (op == "move_frames") {
            if (api->version < 6) {
                throw ToolError("Moving frames needs editor API version 6; this editor has " +
                                std::to_string(api->version) + ".");
            }
            std::vector<uint32_t> frames;
            for (const json& frame : change.value("frames", json::array())) {
                frames.push_back(frame.get<uint32_t>());
            }
            const uint32_t before = change.at("before").get<uint32_t>();
            made = session.moveFrames(frames, before);
            what = std::to_string(frames.size()) + " frames moved before frame " +
                   std::to_string(before);
        } else if (op == "capture_sprite") {
            requireApi(api, 15, "Capturing sprites");
            const uint32_t frame = frameArgument(frameCount, change);
            const uint32_t sprite = change.contains("sprite") && !change["sprite"].is_null()
                                        ? change["sprite"].get<uint32_t>()
                                        : CDMDPI_NONE;
            const std::string name = change.value("name", std::string());
            std::vector<uint8_t> select;
            ColorizingDMDRect area{0, 0, 0, 0};
            if (change.contains("rows")) {
                select = maskFrom(snapshot, change);
            } else {
                const json& box = change.at("area");
                area = {box.at("x").get<uint32_t>(), box.at("y").get<uint32_t>(),
                        box.at("width").get<uint32_t>(), box.at("height").get<uint32_t>()};
            }
            uint32_t index = CDMDPI_NONE;
            made = api->CaptureSprite(session.endpoint(), sprite, name.c_str(), frame, area.x,
                                      area.y, area.width, area.height,
                                      select.empty() ? nullptr : select.data(),
                                      static_cast<uint32_t>(select.size()), &index) != 0;
            what = (sprite == CDMDPI_NONE ? "new sprite " + idText(index) + " '" + name + "'"
                                          : "sprite " + std::to_string(sprite) + " captured anew") +
                   " from frame " + std::to_string(frame);
        } else if (op == "delete_sprite") {
            requireApi(api, 15, "Deleting sprites");
            const uint32_t sprite = change.at("sprite").get<uint32_t>();
            made = api->DeleteSprite(session.endpoint(), sprite) != 0;
            what = "sprite " + std::to_string(sprite) + " deleted";
        } else if (op == "set_sprite") {
            requireApi(api, 15, "Sprite settings");
            const uint32_t sprite = change.at("sprite").get<uint32_t>();
            made = true;
            what = "sprite " + std::to_string(sprite) + ":";
            if (change.contains("name")) {
                const std::string name = change["name"].get<std::string>();
                made = made && api->SetSpriteName(session.endpoint(), sprite, name.c_str()) != 0;
                what += " named '" + name + "'";
            }
            if (change.contains("shape")) {
                const bool shape = change["shape"].get<bool>();
                made = made && api->SetSpriteShapeMode(session.endpoint(), sprite, shape ? 1 : 0) != 0;
                what += shape ? " shape mode" : " shades";
            }
            if (change.contains("detection_areas")) {
                std::vector<ColorizingDMDRect> areas;
                for (const json& box : change["detection_areas"]) {
                    areas.push_back({box.at("x").get<uint32_t>(), box.at("y").get<uint32_t>(),
                                     box.at("width").get<uint32_t>(),
                                     box.at("height").get<uint32_t>()});
                }
                made = made && api->SetSpriteDetectionAreas(session.endpoint(), sprite,
                                                            areas.data(),
                                                            static_cast<uint32_t>(areas.size())) != 0;
                what += " " + std::to_string(areas.size()) + " detection areas";
            }
        } else if (op == "set_frame_sprites") {
            requireApi(api, 15, "Sprite slots");
            const std::vector<uint32_t> frames = framesFrom(api, frameCount, change);
            std::vector<ColorizingDMDSpriteSlot> given;
            for (const json& slot : change.at("slots")) {
                ColorizingDMDSpriteSlot entry{};
                entry.sprite = slot.at("sprite").get<uint32_t>();
                entry.minX = slot.value("min_x", 0U);
                entry.minY = slot.value("min_y", 0U);
                entry.maxX = slot.value("max_x", snapshot.project.originalWidth - 1);
                entry.maxY = slot.value("max_y", snapshot.project.originalHeight - 1);
                entry.offsetX = slot.value("offset_x", 0);
                entry.offsetY = slot.value("offset_y", 0);
                given.push_back(entry);
            }
            made = true;
            for (uint32_t frame : frames) {
                std::vector<ColorizingDMDSpriteSlot> slots;
                if (change.value("add", false)) {
                    slots.resize(api->GetFrameSpriteSlots(frame, nullptr, 0));
                    api->GetFrameSpriteSlots(frame, slots.data(), static_cast<uint32_t>(slots.size()));
                    slots.erase(std::remove_if(slots.begin(), slots.end(),
                                               [](const ColorizingDMDSpriteSlot& slot) {
                                                   return slot.sprite == CDMDPI_NONE;
                                               }),
                                slots.end());
                }
                slots.insert(slots.end(), given.begin(), given.end());
                made = made && api->SetFrameSpriteSlots(session.endpoint(), frame, slots.data(),
                                                        static_cast<uint32_t>(slots.size())) != 0;
            }
            what = std::to_string(frames.size()) + " frames: " + std::to_string(given.size()) +
                   " sprite slots" + (change.value("add", false) ? " added" : "");
        } else if (op == "set_palette_colors") {
            requireApi(api, 15, "Palettes");
            const uint32_t palette = change.at("palette").get<uint32_t>();
            std::vector<uint16_t> colors;
            for (const json& color : change.at("colors")) {
                colors.push_back(rgb565From(color.get<std::string>()));
            }
            made = api->SetPaletteColors(session.endpoint(), palette, colors.data(),
                                         static_cast<uint32_t>(colors.size())) != 0;
            what = "palette " + std::to_string(palette) + ": " + std::to_string(colors.size()) +
                   " colors";
        } else if (op == "set_color_set") {
            requireApi(api, 15, "Color sets");
            const uint32_t set = change.at("set").get<uint32_t>();
            std::vector<uint16_t> colors;
            for (const json& color : change.value("colors", json::array())) {
                colors.push_back(rgb565From(color.get<std::string>()));
            }
            uint32_t active = 0;
            api->GetColorSet(set, nullptr, 0, nullptr, 0, &active);
            active = change.contains("active") ? (change["active"].get<bool>() ? 1 : 0) : active;
            const std::string name = change.value("name", std::string());
            made = api->SetColorSet(session.endpoint(), set,
                                    change.contains("colors") ? colors.data() : nullptr,
                                    static_cast<uint32_t>(colors.size()),
                                    change.contains("name") ? name.c_str() : nullptr, active) != 0;
            what = "color set " + std::to_string(set);
        } else if (op == "set_color_rotations") {
            requireApi(api, 15, "Color rotations");
            const uint32_t frame = frameArgument(frameCount, change);
            const bool hd = change.value("plane", std::string("sd")) == "hd";
            std::vector<ColorizingDMDColorRotation> rotations;
            for (const json& rotation : change.at("rotations")) {
                ColorizingDMDColorRotation entry{};
                const json& colors = rotation.at("colors");
                if (colors.size() > CDMDPI_COLOR_ROTATION_COLORS) {
                    throw ToolError("A color rotation has at most 62 colors.");
                }
                for (const json& color : colors) {
                    entry.colors[entry.length++] = rgb565From(color.get<std::string>());
                }
                entry.delayMs = rotation.value("delay_ms", 100U);
                rotations.push_back(entry);
            }
            made = api->SetColorRotations(session.endpoint(), frame, hd ? 1 : 0, rotations.data(),
                                          static_cast<uint32_t>(rotations.size())) != 0;
            what = "frame " + std::to_string(frame) + ": " + std::to_string(rotations.size()) +
                   " color rotations" + (hd ? " (HD)" : "");
        } else if (op == "set_pup_trigger") {
            requireApi(api, 15, "PUP triggers");
            const uint32_t frame = frameArgument(frameCount, change);
            const uint32_t trigger = change.contains("trigger") && !change["trigger"].is_null()
                                         ? change["trigger"].get<uint32_t>()
                                         : CDMDPI_NONE;
            made = api->SetFramePupTrigger(session.endpoint(), frame, trigger) != 0;
            what = "frame " + std::to_string(frame) + ": PUP trigger " + idText(trigger);
        } else if (op == "apply_pup_triggers") {
            requireApi(api, 15, "PUP triggers");
            what = applyPupTriggers(session, snapshot, change, frameCount);
            made = true;
        } else if (op == "set_monochrome") {
            requireApi(api, 15, "Monochrome triggers");
            const uint32_t frame = frameArgument(frameCount, change);
            const std::string mode = change.value("mode", std::string("none"));
            const uint32_t value = mode == "gray"      ? CDMDPI_MONOCHROME_GRAY
                                   : mode == "palette" ? CDMDPI_MONOCHROME_PALETTE
                                   : mode == "none"    ? CDMDPI_MONOCHROME_NONE
                                                       : throw ToolError("mode is none, gray or "
                                                                         "palette.");
            made = api->SetFrameMonochrome(session.endpoint(), frame, value) != 0;
            what = "frame " + std::to_string(frame) + ": monochrome " + mode;
        } else if (op == "set_dof_events") {
            requireApi(api, 15, "DOF events");
            const uint32_t frame = frameArgument(frameCount, change);
            std::vector<ColorizingDMDDofEvent> events;
            for (const json& event : change.at("events")) {
                const std::string type = event.at("type").get<std::string>();
                if (type.size() != 1) {
                    throw ToolError("A DOF event's type is one capital letter.");
                }
                ColorizingDMDDofEvent entry{};
                entry.type = static_cast<uint32_t>(type[0]);
                entry.number = event.at("number").get<int32_t>();
                entry.value = event.at("value").get<int32_t>();
                entry.hasOffValue = event.contains("off_value") ? 1 : 0;
                entry.offValue = event.value("off_value", 0);
                events.push_back(entry);
            }
            made = api->SetDofEvents(session.endpoint(), frame, events.data(),
                                     static_cast<uint32_t>(events.size())) != 0;
            what = "frame " + std::to_string(frame) + ": " + std::to_string(events.size()) +
                   " DOF events";
        } else if (op == "set_frame_lights") {
            requireApi(api, 15, "Speaker lights");
            const std::vector<uint32_t> frames = framesFrom(api, frameCount, change);
            const json& channels = change.at("channels");
            if (channels.size() != CDMDPI_LIGHT_CHANNELS) {
                throw ToolError("channels lists what the frame does to each of the 4 channels.");
            }
            std::vector<ColorizingDMDLightAction> actions;
            for (const json& channel : channels) {
                const std::string kind = channel.value("kind", std::string("unchanged"));
                ColorizingDMDLightAction action{};
                action.kind = kind == "effect"      ? CDMDPI_LIGHT_EFFECT
                              : kind == "color"     ? CDMDPI_LIGHT_COLOR
                              : kind == "off"       ? CDMDPI_LIGHT_OFF
                              : kind == "unchanged" ? CDMDPI_LIGHT_UNCHANGED
                                                    : throw ToolError("A channel's kind is "
                                                                      "unchanged, effect, color "
                                                                      "or off.");
                action.effectId = channel.value("effect", 0U);
                action.color = lightColorFrom(channel.value("color", std::string("#000000")));
                actions.push_back(action);
            }
            made = true;
            for (uint32_t frame : frames) {
                made = made && api->SetFrameLights(session.endpoint(), frame, actions.data(),
                                                   static_cast<uint32_t>(actions.size())) != 0;
            }
            what = std::to_string(frames.size()) + " frames: speaker lights";
        } else if (op == "set_light_effect") {
            requireApi(api, 15, "Light effects");
            ColorizingDMDLightEffect effect{};
            effect.id = change.value("id", 0U);
            if (effect.id) {
                for (uint32_t index = 0;; ++index) {
                    ColorizingDMDLightEffect existing{};
                    if (!api->GetLightEffect(index, &existing)) {
                        throw ToolError("There is no light effect " + std::to_string(effect.id) +
                                        ".");
                    }
                    if (existing.id == effect.id) {
                        effect = existing;
                        break;
                    }
                }
            } else {
                effect.speed = 1000;
                effect.brightness = 255;
            }
            if (change.contains("name")) {
                const std::string name = change["name"].get<std::string>();
                std::snprintf(effect.name, sizeof effect.name, "%s", name.c_str());
            }
            effect.mode = change.value("mode", effect.mode);
            effect.options = change.value("options", effect.options);
            effect.speed = change.value("speed", effect.speed);
            effect.durationMs = change.value("duration_ms", effect.durationMs);
            effect.brightness = change.value("brightness", effect.brightness);
            if (change.contains("colors")) {
                const json& colors = change["colors"];
                for (std::size_t index = 0; index < 3; ++index) {
                    effect.colors[index] =
                        index < colors.size() ? lightColorFrom(colors[index].get<std::string>()) : 0;
                }
            }
            uint32_t id = 0;
            made = api->SetLightEffect(session.endpoint(), &effect, &id) != 0;
            what = "light effect " + std::to_string(id) + " '" + effect.name + "'";
        } else if (op == "set_brightness") {
            requireApi(api, 15, "Brightness");
            const std::vector<uint32_t> frames = framesFrom(api, frameCount, change);
            const bool hd = change.value("plane", std::string("sd")) == "hd";
            const uint32_t percent = change.at("percent").get<uint32_t>();
            made = true;
            for (uint32_t frame : frames) {
                std::vector<uint8_t> select;
                if (change.contains("areas")) {
                    // The areas are in original pixels; the selection is the plane's size.
                    uint32_t width = 0;
                    uint32_t height = 0;
                    api->GetColorizedFrame(frame, hd ? 1 : 0, nullptr, 0, &width, &height);
                    const std::vector<uint8_t> inside = areasPlane(snapshot, change["areas"]);
                    const uint32_t sx = std::max<uint32_t>(1, width / snapshot.project.originalWidth);
                    const uint32_t sy =
                        std::max<uint32_t>(1, height / snapshot.project.originalHeight);
                    select.resize(static_cast<std::size_t>(width) * height);
                    for (uint32_t y = 0; y < height; ++y) {
                        for (uint32_t x = 0; x < width; ++x) {
                            select[static_cast<std::size_t>(y) * width + x] =
                                inside[static_cast<std::size_t>(y / sy) *
                                           snapshot.project.originalWidth +
                                       x / sx];
                        }
                    }
                }
                made = made && api->SetBrightness(session.endpoint(), frame, hd ? 1 : 0,
                                                  select.empty() ? nullptr : select.data(),
                                                  static_cast<uint32_t>(select.size()),
                                                  percent) != 0;
            }
            what = std::to_string(frames.size()) + " frames: brightness " +
                   std::to_string(percent) + "%" + (hd ? " (HD)" : "");
        } else if (op == "paste_frames") {
            requireApi(api, 15, "Pasting frames");
            std::vector<uint32_t> sources;
            for (const json& frame : change.at("sources")) {
                sources.push_back(frame.get<uint32_t>());
            }
            const std::vector<uint32_t> targets = framesFrom(api, frameCount, change);
            const uint32_t parts = settingsPartsFrom(change.value("parts", json::array()));
            made = api->PasteFrames(session.endpoint(), sources.data(),
                                    static_cast<uint32_t>(sources.size()), targets.data(),
                                    static_cast<uint32_t>(targets.size()), parts) != 0;
            what = std::to_string(sources.size()) + " frames pasted onto " +
                   std::to_string(targets.size());
        } else if (op == "add_background") {
            requireApi(api, 18, "Adding a background");
            const uint32_t background = addBackground(session, snapshot, change, frameCount);
            made = true;
            ++backgroundCount;
            what = "new background " + std::to_string(background);
        } else if (op == "set_frame_background") {
            const std::vector<uint32_t> frames = singleOrFramesFrom(api, frameCount, change);
            uint32_t background = CDMDPI_NONE;
            if (!change.at("background").is_null()) {
                const long long index = change["background"].get<long long>();
                if (index < 0 || index >= static_cast<long long>(backgroundCount)) {
                    throw ToolError("Background " + std::to_string(index) + " does not exist.");
                }
                background = static_cast<uint32_t>(index);
            }
            for (uint32_t frame : frames) {
                if (!session.setFrameBackground(frame, background)) {
                    throw ToolError("The editor refused the background of frame " +
                                    std::to_string(frame) +
                                    " (a frame without background data needs "
                                    "set_background_mask first); nothing was changed.");
                }
            }
            made = true;
            what = frameNames(frames) + ": " +
                   (background == CDMDPI_NONE ? std::string("no background")
                                              : "background " + std::to_string(background));
        } else if (op == "set_background_mask") {
            requireApi(api, 18, "Setting background masks");
            what = setBackgroundMasks(session, snapshot, change, frameCount);
            made = true;
        } else if (op == "merge_masks") {
            // The mask keep ignores what both ignore, and the frames of drop use it (each
            // keeping its shape mode); drop stays, unused.
            const uint32_t keep = change.at("keep").get<uint32_t>();
            const uint32_t drop = change.at("drop").get<uint32_t>();
            if (keep >= snapshot.comparisonMasks.size() || drop >= snapshot.comparisonMasks.size() ||
                keep == drop) {
                throw ToolError("merge_masks needs two different existing masks.");
            }
            std::vector<uint8_t> merged = snapshot.comparisonMasks[keep].pixels;
            const std::vector<uint8_t>& dropped = snapshot.comparisonMasks[drop].pixels;
            for (std::size_t index = 0; index < merged.size() && index < dropped.size(); ++index) {
                merged[index] = merged[index] || dropped[index] ? 1 : 0;
            }
            made = session.setComparisonMask(keep, merged);
            uint32_t moved = 0;
            for (uint32_t frame = 0; made && frame < frameCount; ++frame) {
                ColorizingDMDFrameInfo info{};
                if (api->GetFrameInfo(frame, &info) && info.comparisonMask == drop) {
                    made = session.setFrameComparison(frame, keep, info.shapeMode != 0);
                    ++moved;
                }
            }
            what = "mask " + std::to_string(keep) + " ignores what mask " + std::to_string(drop) +
                   " does too, and its " + std::to_string(moved) + " frames use it";
        } else if (op == "create_scene") {
            requireApi(api, 9, "Scenes");
            std::vector<uint32_t> frames;
            for (const json& frame : change.at("frames")) {
                const long long index = frame.get<long long>();
                if (index < 0 || index >= static_cast<long long>(frameCount)) {
                    throw ToolError("Frame " + std::to_string(index) + " does not exist.");
                }
                frames.push_back(static_cast<uint32_t>(index));
            }
            const std::string name = change.value("name", std::string());
            ColorizingDMDScene scene{};
            scene.sceneId = change.contains("scene") && !change["scene"].is_null()
                                ? change["scene"].get<uint32_t>()
                                : CDMDPI_NONE;
            scene.name = name.c_str();
            scene.groups = change.value("groups", 1U);
            scene.durationMs = change.value("duration_ms", 0U);
            scene.repeat = change.value("repeat", 0U);
            scene.finish = sceneFinishFrom(change);
            scene.autoStartSeconds = change.value("auto_start_seconds", 0U);
            scene.flags = sceneFlagsFrom(api, change);
            const auto created = session.createScene(scene, frames);
            made = created.has_value();
            what = made ? "scene " + std::to_string(created->first) + " of " +
                              std::to_string(frames.size()) + " new frames from frame " +
                              std::to_string(created->second)
                        : "a scene of " + std::to_string(frames.size()) + " frames";
            frameCount += made ? static_cast<uint32_t>(frames.size()) : 0u;
        } else if (op == "set_frame_scene") {
            requireApi(api, 9, "Scenes");
            const uint32_t frame = frameArgument(frameCount, change);
            const uint32_t scene = change.contains("scene") && !change["scene"].is_null()
                                       ? change["scene"].get<uint32_t>()
                                       : CDMDPI_NONE;
            made = session.setFrameScene(frame, scene);
            what = "frame " + std::to_string(frame) + " starts scene " + idText(scene);
        } else if (op == "set_frame_duration") {
            requireApi(api, 13, "Frame durations");
            const std::vector<uint32_t> frames = framesFrom(api, frameCount, change);
            const uint32_t duration = change.contains("duration_ms") &&
                                              !change["duration_ms"].is_null()
                                          ? change["duration_ms"].get<uint32_t>()
                                          : CDMDPI_NONE;
            made = true;
            for (uint32_t frame : frames) {
                made = made && session.setFrameDuration(frame, duration);
            }
            what = std::to_string(frames.size()) + " frames: " +
                   (duration == CDMDPI_NONE ? std::string("the scene's duration")
                                            : std::to_string(duration) + " ms");
        } else {
            throw ToolError("Unknown change '" + op + "'.");
        }
        if (!made) {
            throw ToolError("The editor refused the change " + std::to_string(done.size()) +
                            " (" + (what.empty() ? op : what) + "); nothing was changed.");
        }
        done.push_back(what);
    }
    return done;
}

json tryIdentificationChanges(const Editor& editor, const json& arguments)
{
    requireRuntime(editor);
    const Snapshot snapshot = requireSnapshot(editor, false);
    const auto inputs = sequenceFrom(snapshot, arguments.value("sequence", json()));
    const bool sheet = arguments.value("pictures", true);
    const std::vector<uint8_t> originals = concatenated(inputs);
    std::optional<RuntimeRun> run;
    std::vector<std::string> done;
    std::string refused;
    // The frames' comparisons as the changes leave them, for the table.
    Snapshot changed = snapshot;
    const bool begun = editor.edit("Try", [&](const EditSession& session) {
        try {
            done = makeChanges(session, snapshot, arguments.value("changes", json::array()));
        } catch (const ToolError& error) {
            refused = error.what();
            return false;
        }
        // Frames the changes added or deleted, and their sections, as the table shows them.
        ColorizingDMDProjectInfo info{};
        if (session.api()->GetProjectInfo(&info)) {
            changed.frames.resize(info.frameCount);
        }
        for (uint32_t frame = 0; frame < changed.frames.size(); ++frame) {
            session.api()->GetFrameInfo(frame, &changed.frames[frame]);
        }
        changed.sections.clear();
        char name[64] = {};
        uint32_t first = 0;
        for (uint32_t index = 0; session.api()->GetSection(index, name, sizeof name, &first);
             ++index) {
            changed.sections.push_back(Section{name, first});
        }
        run = runOriginalsNow(session.api(), originals, static_cast<uint32_t>(inputs.size()),
                              sheet);
        return false;
    });
    if (!begun) {
        throw ToolError("The editor could not begin an edit (the author may be editing).");
    }
    if (!refused.empty()) {
        throw ToolError(refused);
    }
    if (!run) {
        throw ToolError("The editor could not run libserum on the changed project.");
    }
    std::string heading = "With the changes (taken back again, the project is as before): ";
    for (std::size_t index = 0; index < done.size(); ++index) {
        heading += (index ? "; " : "") + done[index];
    }
    heading += ".\nlibserum fed the frames in order from a fresh start; the comparisons below "
               "are those with the changes.\n";
    return json{{"content",
                 runContent(changed, inputs, *run, sheet, pictureStart(arguments), heading)}};
}

json applyIdentificationChanges(const Editor& editor, const json& arguments)
{
    requireRuntime(editor);
    const Snapshot snapshot = requireSnapshot(editor, false);
    std::vector<std::string> done;
    std::string refused;
    const std::string name = arguments.value("name", std::string("Identification"));
    bool notRecorded = false;
    const bool begun = editor.edit(
        name,
        [&](const EditSession& session) {
            try {
                done = makeChanges(session, snapshot, arguments.value("changes", json::array()));
            } catch (const ToolError& error) {
                refused = error.what();
                return false;
            }
            return true;
        },
        &notRecorded);
    if (!begun) {
        throw ToolError("The editor could not begin an edit (the author may be editing).");
    }
    if (!refused.empty()) {
        throw ToolError(refused);
    }
    if (notRecorded) {
        throw ToolError("The editor refused the changes and took them back: in a team project a "
                        "partner works on what they change (the editor's status bar says who). "
                        "Nothing was changed; the author merges the partners' changes or asks "
                        "them first.");
    }
    std::string text = "Made as one undo step '" + name + "': ";
    for (std::size_t index = 0; index < done.size(); ++index) {
        text += (index ? "; " : "") + done[index];
    }
    text += ". The author saves the project to keep it.";
    return json{{"content", json::array({textContent(text)})}};
}

// ---- Sprites and backgrounds -------------------------------------------------------------

// A picture over black, where the shape (if any) does not cover dimmed to a dark checker.
Picture shapedPicture(const Plane<uint16_t>& picture, const Plane<uint8_t>& shape)
{
    Picture out(static_cast<int>(picture.width), static_cast<int>(picture.height));
    for (uint32_t y = 0; y < picture.height; ++y) {
        for (uint32_t x = 0; x < picture.width; ++x) {
            const bool covered = shape.pixels.size() != picture.pixels.size() || shape.at(x, y);
            if (covered) {
                const auto [r, g, b] = fromRgb565(picture.at(x, y));
                out.set(static_cast<int>(x), static_cast<int>(y), r, g, b);
            } else {
                const uint8_t checker = ((x / 2 + y / 2) % 2) ? 40 : 24;
                out.set(static_cast<int>(x), static_cast<int>(y), checker, checker, checker);
            }
        }
    }
    return out;
}

// The box around the pixels a shape covers (x1, y1 exclusive); all 0 when it covers none.
std::array<uint32_t, 4> shapeBox(const Plane<uint8_t>& shape)
{
    std::array<uint32_t, 4> box{shape.width, shape.height, 0, 0};
    for (uint32_t y = 0; y < shape.height; ++y) {
        for (uint32_t x = 0; x < shape.width; ++x) {
            if (shape.at(x, y)) {
                box[0] = std::min(box[0], x);
                box[1] = std::min(box[1], y);
                box[2] = std::max(box[2], x + 1);
                box[3] = std::max(box[3], y + 1);
            }
        }
    }
    return box[2] ? box : std::array<uint32_t, 4>{0, 0, 0, 0};
}

json spritesAndBackgrounds(const Editor& editor)
{
    const ColorizingDMDProjectInfo project = requireProject(editor);
    const std::vector<std::vector<uint32_t>> frameSprites =
        editor.allFrameSprites(project.frameCount);
    std::vector<std::vector<uint32_t>> spriteFrames(project.spriteCount);
    std::vector<std::vector<uint32_t>> backgroundFrames(project.backgroundCount);
    for (uint32_t frame = 0; frame < project.frameCount; ++frame) {
        for (uint32_t sprite : frameSprites[frame]) {
            if (sprite < spriteFrames.size()) {
                spriteFrames[sprite].push_back(frame);
            }
        }
        const std::optional<ColorizingDMDFrameInfo> info = editor.frame(frame);
        if (info && info->background < backgroundFrames.size()) {
            backgroundFrames[info->background].push_back(frame);
        }
    }
    std::ostringstream text;
    const auto [currentBackground, currentSprite] = editor.currentBackgroundAndSprite();
    text << "sprite | shape (SD) | HD | frames looking for it"
         << (editor.apiVersion() >= 15 ? " | name, mode, source frame, detection areas (x,y "
                                         "WxH in sprite pixels)"
                                       : "")
         << '\n';
    for (uint32_t sprite = 0; sprite < project.spriteCount; ++sprite) {
        const SpriteData sd = editor.sprite(sprite, false);
        const std::array<uint32_t, 4> box = shapeBox(sd.mask);
        text << sprite << (sprite == currentSprite ? " (current)" : "") << " | ";
        if (box[2]) {
            text << box[2] - box[0] << "x" << box[3] - box[1] << " at " << box[0] << "," << box[1];
        } else {
            text << "empty";
        }
        text << " | "
             << (project.hdWidth && !editor.sprite(sprite, true).picture.empty() ? "yes" : "no")
             << " | " << framesText(spriteFrames[sprite]);
        if (editor.apiVersion() >= 15) {
            ColorizingDMDSpriteInfo info{};
            editor.read([&](const ColorizingDMDEditorAPI* api) { api->GetSpriteInfo(sprite, &info); });
            text << " | '" << info.name << "', " << (info.shapeMode ? "shape mode" : "shades")
                 << ", from frame " << idText(info.sourceFrame) << ", detection areas:";
            for (const ColorizingDMDRect& area : info.detectionAreas) {
                if (area.x != CDMDPI_NONE) {
                    text << ' ' << area.x << ',' << area.y << ' ' << area.width << 'x'
                         << area.height << ';';
                }
            }
        }
        text << '\n';
    }
    text << "\nbackground | frames that have it\n";
    for (uint32_t background = 0; background < project.backgroundCount; ++background) {
        text << background << (background == currentBackground ? " (current)" : "") << " | "
             << framesText(backgroundFrames[background]) << '\n';
    }
    return json{{"content", json::array({textContent(text.str())})}};
}

json spriteImage(const Editor& editor, const json& arguments)
{
    const ColorizingDMDProjectInfo project = requireProject(editor);
    const long long sprite = arguments.at("sprite").get<long long>();
    if (sprite < 0 || sprite >= static_cast<long long>(project.spriteCount)) {
        throw ToolError("Sprite " + std::to_string(sprite) + " does not exist; the project has " +
                        std::to_string(project.spriteCount) + ".");
    }
    const bool hd = arguments.value("plane", std::string("sd")) == "hd";
    const int scale = static_cast<int>(std::clamp(arguments.value("scale", 6LL), 1LL, 8LL));
    const SpriteData data = editor.sprite(static_cast<uint32_t>(sprite), hd);
    if (data.picture.empty()) {
        throw ToolError("Sprite " + std::to_string(sprite) + " has no " + (hd ? "HD" : "SD") +
                        " picture.");
    }
    // Only the part the shape covers, with a pixel of room.
    std::array<uint32_t, 4> box = shapeBox(data.mask);
    if (!box[2]) {
        box = {0, 0, data.picture.width, data.picture.height};
    }
    box[0] = box[0] ? box[0] - 1 : 0;
    box[1] = box[1] ? box[1] - 1 : 0;
    box[2] = std::min(data.picture.width, box[2] + 1);
    box[3] = std::min(data.picture.height, box[3] + 1);
    Plane<uint16_t> picture;
    Plane<uint8_t> shape;
    picture.width = shape.width = box[2] - box[0];
    picture.height = shape.height = box[3] - box[1];
    for (uint32_t y = box[1]; y < box[3]; ++y) {
        for (uint32_t x = box[0]; x < box[2]; ++x) {
            picture.pixels.push_back(data.picture.at(x, y));
            shape.pixels.push_back(data.mask.empty() ? 1 : data.mask.at(x, y));
        }
    }
    const std::string caption =
        "Sprite " + std::to_string(sprite) + (hd ? " (HD)" : " (SD)") + ": " +
        std::to_string(picture.width) + "x" + std::to_string(picture.height) + " pixels from " +
        std::to_string(box[0]) + "," + std::to_string(box[1]) + " of its " +
        std::to_string(data.picture.width) + "x" + std::to_string(data.picture.height) +
        " picture, shown " + std::to_string(scale) + "x; the checker is outside its shape.";
    return json{{"content", json::array({textContent(caption),
                                         imageContent(scaled(shapedPicture(picture, shape),
                                                             scale))})}};
}

json backgroundImage(const Editor& editor, const json& arguments)
{
    const ColorizingDMDProjectInfo project = requireProject(editor);
    const long long background = arguments.at("background").get<long long>();
    if (background < 0 || background >= static_cast<long long>(project.backgroundCount)) {
        throw ToolError("Background " + std::to_string(background) +
                        " does not exist; the project has " +
                        std::to_string(project.backgroundCount) + ".");
    }
    const bool hd = arguments.value("plane", std::string("sd")) == "hd";
    const int scale = static_cast<int>(std::clamp(arguments.value("scale", 4LL), 1LL, 8LL));
    const Plane<uint16_t> picture = editor.backgroundPicture(static_cast<uint32_t>(background), hd);
    if (picture.empty()) {
        throw ToolError("Background " + std::to_string(background) + " has no " +
                        (hd ? "HD" : "SD") + " picture.");
    }
    return json{{"content",
                 json::array({textContent("Background " + std::to_string(background) + " (" +
                                          std::to_string(picture.width) + "x" +
                                          std::to_string(picture.height) + ", shown " +
                                          std::to_string(scale) + "x)."),
                              imageContent(scaled(colorizedPicture(picture), scale))})}};
}

// ---- Editor API 15: what the Frame, Colors and Light sections show ----------------------

void requireVersion(const Editor& editor, int version, const std::string& what)
{
    if (editor.apiVersion() < version) {
        throw ToolError(what + " needs editor API version " + std::to_string(version) +
                        "; this editor has " + std::to_string(editor.apiVersion()) + ".");
    }
}

std::string colorText(uint16_t color)
{
    const auto [r, g, b] = fromRgb565(color);
    char text[8];
    std::snprintf(text, sizeof text, "#%02x%02x%02x", r, g, b);
    return text;
}

std::string lightColorText(uint32_t color)
{
    char text[10];
    if (color >> 24) {
        std::snprintf(text, sizeof text, "#%08x", color);
    } else {
        std::snprintf(text, sizeof text, "#%06x", color & 0xffffff);
    }
    return text;
}

json frameDetails(const Editor& editor, const json& arguments)
{
    const ColorizingDMDProjectInfo project = requireProject(editor);
    requireVersion(editor, 15, "Frame details");
    const uint32_t frame = requireFrame(project, arguments);
    json details;
    editor.read([&](const ColorizingDMDEditorAPI* api) {
        if (api->version >= 19) {
            details["tags"] = frameTagsNow(api, frame);
        }
        uint32_t pup = CDMDPI_NONE;
        uint32_t scene = CDMDPI_NONE;
        uint32_t monochrome = CDMDPI_MONOCHROME_NONE;
        api->GetFrameTriggers(frame, &pup, &scene, &monochrome);
        details["pupTrigger"] = pup == CDMDPI_NONE ? json() : json(pup);
        details["scene"] = scene == CDMDPI_NONE ? json() : json(scene);
        details["monochrome"] = monochrome == CDMDPI_MONOCHROME_GRAY      ? "gray"
                                : monochrome == CDMDPI_MONOCHROME_PALETTE ? "palette"
                                                                          : "none";
        std::vector<ColorizingDMDDofEvent> events(api->GetDofEvents(frame, nullptr, 0));
        api->GetDofEvents(frame, events.data(), static_cast<uint32_t>(events.size()));
        details["dofEvents"] = json::array();
        for (const ColorizingDMDDofEvent& event : events) {
            json entry{{"type", std::string(1, static_cast<char>(event.type))},
                       {"number", event.number},
                       {"value", event.value}};
            if (event.hasOffValue) {
                entry["off_value"] = event.offValue;
            }
            details["dofEvents"].push_back(entry);
        }
        std::vector<ColorizingDMDSpriteSlot> slots(api->GetFrameSpriteSlots(frame, nullptr, 0));
        api->GetFrameSpriteSlots(frame, slots.data(), static_cast<uint32_t>(slots.size()));
        details["spriteSlots"] = json::array();
        for (const ColorizingDMDSpriteSlot& slot : slots) {
            details["spriteSlots"].push_back(
                {{"sprite", slot.sprite == CDMDPI_NONE ? json() : json(slot.sprite)},
                 {"min_x", slot.minX},
                 {"min_y", slot.minY},
                 {"max_x", slot.maxX},
                 {"max_y", slot.maxY},
                 {"offset_x", slot.offsetX},
                 {"offset_y", slot.offsetY}});
        }
        for (const bool hd : {false, true}) {
            ColorizingDMDColorRotation rotations[CDMDPI_COLOR_ROTATIONS] = {};
            const uint32_t count =
                api->GetColorRotations(frame, hd ? 1 : 0, rotations, CDMDPI_COLOR_ROTATIONS);
            json list = json::array();
            for (uint32_t index = 0; index < count; ++index) {
                if (!rotations[index].length) {
                    continue;
                }
                json colors = json::array();
                for (uint32_t color = 0; color < rotations[index].length; ++color) {
                    colors.push_back(colorText(rotations[index].colors[color]));
                }
                list.push_back({{"rotation", index},
                                {"delay_ms", rotations[index].delayMs},
                                {"colors", colors}});
            }
            details[hd ? "colorRotationsHd" : "colorRotations"] = list;
        }
        ColorizingDMDLightAction lights[CDMDPI_LIGHT_CHANNELS] = {};
        const uint32_t channels = api->GetFrameLights(frame, lights, CDMDPI_LIGHT_CHANNELS);
        details["lights"] = json::array();
        for (uint32_t channel = 0; channel < channels; ++channel) {
            const ColorizingDMDLightAction& light = lights[channel];
            json entry{{"kind", light.kind == CDMDPI_LIGHT_EFFECT  ? "effect"
                                : light.kind == CDMDPI_LIGHT_COLOR ? "color"
                                : light.kind == CDMDPI_LIGHT_OFF   ? "off"
                                                                   : "unchanged"}};
            if (light.kind == CDMDPI_LIGHT_EFFECT) {
                entry["effect"] = light.effectId;
            }
            if (light.kind == CDMDPI_LIGHT_COLOR) {
                entry["color"] = lightColorText(light.color);
            }
            details["lights"].push_back(entry);
        }
    });
    return json{{"content",
                 json::array({textContent("Frame " + std::to_string(frame) + ":\n" +
                                          details.dump(1))})}};
}

json projectColors(const Editor& editor)
{
    const ColorizingDMDProjectInfo project = requireProject(editor);
    requireVersion(editor, 15, "Palettes and color sets");
    std::ostringstream text;
    editor.read([&](const ColorizingDMDEditorAPI* api) {
        text << "Palettes (64 colors each, from the files the project was made of):\n";
        for (uint32_t palette = 0; palette < project.paletteCount; ++palette) {
            uint16_t colors[64] = {};
            char name[64] = {};
            const uint32_t count = api->GetPalette(palette, colors, 64, name, sizeof name);
            text << palette << " '" << name << "':";
            for (uint32_t index = 0; index < count; ++index) {
                text << ' ' << colorText(colors[index]);
            }
            text << '\n';
        }
        text << "\nActive color sets of the Colors section (" << project.colorCount
             << " colors used of each):\n";
        for (uint32_t set = 0; set < 64; ++set) {
            uint16_t colors[16] = {};
            char name[64] = {};
            uint32_t active = 0;
            if (!api->GetColorSet(set, colors, 16, name, sizeof name, &active) || !active) {
                continue;
            }
            text << set << " '" << name << "':";
            for (uint32_t index = 0; index < std::min<uint32_t>(16, project.colorCount); ++index) {
                text << ' ' << colorText(colors[index]);
            }
            text << '\n';
        }
        text << "\nLight effects (WS2812FX segments the frames start):\n";
        for (uint32_t index = 0;; ++index) {
            ColorizingDMDLightEffect effect{};
            if (!api->GetLightEffect(index, &effect)) {
                break;
            }
            text << "id " << effect.id << " '" << effect.name << "': mode " << effect.mode
                 << ", options " << effect.options << ", speed " << effect.speed
                 << " ms, duration " << effect.durationMs << " ms, brightness "
                 << effect.brightness << ", colors " << lightColorText(effect.colors[0]) << ' '
                 << lightColorText(effect.colors[1]) << ' ' << lightColorText(effect.colors[2])
                 << '\n';
        }
    });
    return json{{"content", json::array({textContent(text.str())})}};
}

// ---- Proposing pictures ------------------------------------------------------------------

// The frames a tool names: frames, and a section's or a tag's (of the section with the tag, if
// both), or (if allIfNone) every frame.
std::vector<uint32_t> framesOf(const Editor& editor, const Snapshot& snapshot,
                               const json& arguments, bool allIfNone)
{
    std::vector<uint32_t> frames;
    if (arguments.contains("section")) {
        const std::string name = arguments["section"].get<std::string>();
        uint32_t section = CDMDPI_NONE;
        for (uint32_t index = 0; index < snapshot.sections.size(); ++index) {
            if (snapshot.sections[index].name == name) {
                section = index;
            }
        }
        if (section == CDMDPI_NONE) {
            throw ToolError("There is no section '" + name + "'.");
        }
        for (uint32_t frame = 0; frame < snapshot.frames.size(); ++frame) {
            if (snapshot.frames[frame].section == section) {
                frames.push_back(frame);
            }
        }
    }
    if (arguments.contains("tag")) {
        const std::string tag = arguments["tag"].get<std::string>();
        const std::vector<uint32_t> tagged =
            taggedFrames(editor, static_cast<uint32_t>(snapshot.frames.size()), tag);
        frames = arguments.contains("section") ? inBoth(frames, tagged) : tagged;
        if (frames.empty()) {
            throw ToolError("No frame of the section has the tag '" + tag + "'.");
        }
    }
    for (const json& value : arguments.value("frames", json::array())) {
        const long long frame = value.get<long long>();
        if (frame < 0 || frame >= static_cast<long long>(snapshot.frames.size())) {
            throw ToolError("Frame " + std::to_string(frame) + " does not exist.");
        }
        frames.push_back(static_cast<uint32_t>(frame));
    }
    if (frames.empty() && allIfNone) {
        for (uint32_t frame = 0; frame < snapshot.frames.size(); ++frame) {
            frames.push_back(frame);
        }
    }
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    return frames;
}

// Opens the review window; a ToolError when it cannot open.
void review(const Editor& editor, const std::string& title, const std::string& undoName,
            const std::vector<ProposedPicture>& pictures)
{
    if (pictures.empty()) {
        throw ToolError("Nothing to propose: no picture would change.");
    }
    if (!editor.reviewPictures(title, undoName, pictures)) {
        throw ToolError("The editor did not open the review window (the plugin's review window "
                        "may still be open: the author closes it first).");
    }
}

json colorizeFromReference(const Editor& editor, const json& arguments)
{
    const Snapshot snapshot = requireSnapshot(editor, false);
    const uint32_t reference = requireFrame(snapshot.project, json{{"frame", arguments.at("reference")}});
    std::vector<uint32_t> targets = framesOf(editor, snapshot, arguments, false);
    targets.erase(std::remove(targets.begin(), targets.end(), reference), targets.end());
    if (targets.empty()) {
        throw ToolError("Name the frames to colorize (frames or section).");
    }
    CarryChoices choices;
    const std::string leftover = arguments.value("leftover", std::string("nearby"));
    choices.leftover = leftover == "keep"     ? Leftover::Keep
                       : leftover == "colors" ? Leftover::Colors
                       : leftover == "nearby" ? Leftover::Nearby
                                              : throw ToolError("leftover is nearby, colors or "
                                                                "keep, not '" + leftover + "'.");
    choices.radius = static_cast<int>(std::clamp(arguments.value("radius", 4LL), 1LL, 32LL));
    const json shadeColors = arguments.value("colors", json::object());
    for (const auto& [shade, color] : shadeColors.items()) {
        choices.shadeColors[static_cast<uint8_t>(std::stoi(shade))] =
            rgb565From(color.get<std::string>());
    }
    const std::vector<uint32_t> all = [&] {
        std::vector<uint32_t> frames = targets;
        frames.insert(frames.begin(), reference);
        return frames;
    }();
    const std::vector<Plane<uint16_t>> colorized = editor.colorizedFrames(all);
    std::vector<ProposedPicture> pictures;
    std::ostringstream text;
    text << "Colors of frame " << reference << " carried where the original is the same; "
         << "leftover pixels (" << leftover << "):\n"
         << "frame | same | leftover | kept own color | changed\n";
    std::vector<std::pair<uint32_t, CarryResult>> results;
    for (std::size_t index = 0; index < targets.size(); ++index) {
        CarryResult result = carryColors(snapshot.originals[reference], colorized[0],
                                         snapshot.originals[targets[index]],
                                         colorized[index + 1], choices);
        if (result.pixels.empty()) {
            throw ToolError("Frame " + std::to_string(targets[index]) +
                            " has no colorized picture of the reference's size.");
        }
        const auto changed = static_cast<uint32_t>(
            std::count(result.write.begin(), result.write.end(), uint8_t{1}));
        text << targets[index] << " | " << result.same << " | " << result.leftover << " | "
             << result.unresolved << " | " << changed << '\n';
        if (changed) {
            ProposedPicture picture;
            picture.index = targets[index];
            picture.pixels = result.pixels;
            picture.write = result.write;
            picture.label = "Frame " + std::to_string(targets[index]) + " like " +
                            std::to_string(reference);
            pictures.push_back(std::move(picture));
        }
        results.emplace_back(targets[index], std::move(result));
    }
    if (arguments.value("review", false)) {
        review(editor, "Colors of frame " + std::to_string(reference),
               arguments.value("name", "Colors of frame " + std::to_string(reference)), pictures);
        text << "The editor's review window shows " << pictures.size()
             << " pictures; the author applies those they want as one undo step.";
        return json{{"content", json::array({textContent(text.str())})}};
    }
    // A preview: per frame (at most 6) now, proposed, and the leftover pixels in magenta.
    json content = json::array({textContent(text.str() +
                                            "Preview per frame: now | proposed | leftover pixels "
                                            "(magenta). Nothing changed; review: true opens the "
                                            "editor's review window.")});
    for (std::size_t index = 0; index < results.size() && index < 6; ++index) {
        const auto& [frame, result] = results[index];
        const Plane<uint16_t>& now = colorized[index + 1];
        Plane<uint16_t> proposed = now;
        proposed.pixels = result.pixels;
        Picture marks = colorizedPicture(proposed);
        for (uint32_t y = 0; y < now.height; ++y) {
            for (uint32_t x = 0; x < now.width; ++x) {
                if (result.leftoverMask[static_cast<std::size_t>(y) * now.width + x]) {
                    marks.set(static_cast<int>(x), static_cast<int>(y), 255, 0, 255);
                }
            }
        }
        content.push_back(textContent("Frame " + std::to_string(frame) + ":"));
        content.push_back(imageContent(scaled(colorizedPicture(now), 3)));
        content.push_back(imageContent(scaled(colorizedPicture(proposed), 3)));
        content.push_back(imageContent(scaled(marks, 3)));
    }
    return json{{"content", content}};
}

// The pixels of a patch's row: per pixel its color, or nothing where the row keeps the picture's.
using PatchRow = std::vector<std::optional<uint16_t>>;

// A row of palette characters, '.' keeps a pixel.
PatchRow paletteRow(const std::string& line, const std::map<char, uint16_t>& palette)
{
    PatchRow row;
    row.reserve(line.size());
    for (char key : line) {
        if (key == '.') {
            row.emplace_back();
            continue;
        }
        const auto color = palette.find(key);
        if (color == palette.end()) {
            throw ToolError(std::string("The character '") + key + "' is not in the palette.");
        }
        row.emplace_back(color->second);
    }
    return row;
}

// A row of RGB565 colors, four hex digits per pixel, "...." keeps a pixel.
PatchRow rgb565Row(const std::string& line)
{
    if (line.size() % 4 != 0) {
        throw ToolError("A row of rgb565 has four characters per pixel, not " +
                        std::to_string(line.size()) + " in all.");
    }
    PatchRow row;
    row.reserve(line.size() / 4);
    for (std::size_t at = 0; at < line.size(); at += 4) {
        const std::string_view digits = std::string_view(line).substr(at, 4);
        if (digits == "....") {
            row.emplace_back();
            continue;
        }
        uint16_t color = 0;
        const auto [end, error] =
            std::from_chars(digits.data(), digits.data() + digits.size(), color, 16);
        if (error != std::errc() || end != digits.data() + digits.size()) {
            throw ToolError("Pixels of rgb565 are four hex digits, or \"....\" to keep one, not '" +
                            std::string(digits) + "'.");
        }
        row.emplace_back(color);
    }
    return row;
}

// Pictures the assistant drew: patches of rows over a frame's, background's or sprite's
// picture, a palette character or an RGB565 color per pixel; proposed in the review window.
// Items for the same picture on the same plane are parts of it and become one proposal, so that
// the author sees and applies the whole picture; where parts overlap, the later one counts.
json proposePictures(const Editor& editor, const json& arguments)
{
    const ColorizingDMDProjectInfo project = requireProject(editor);
    std::vector<ProposedPicture> pictures;
    // The pictures' widths and heights, and where the picture of a kind, index and plane is.
    std::vector<std::pair<uint32_t, uint32_t>> sizes;
    std::map<std::tuple<uint32_t, uint32_t, bool>, std::size_t> positions;
    for (const json& item : arguments.at("pictures")) {
        const std::string kind = item.value("kind", std::string("frame"));
        const long long index = item.at("index").get<long long>();
        const bool hd = item.value("plane", std::string("sd")) == "hd";
        uint32_t pictureKind = CDMDPI_PICTURE_FRAME;
        if (kind == "frame") {
            requireFrame(project, json{{"frame", index}});
        } else if (kind == "background") {
            pictureKind = CDMDPI_PICTURE_BACKGROUND;
            if (index < 0 || index >= static_cast<long long>(project.backgroundCount)) {
                throw ToolError("Background " + std::to_string(index) + " does not exist.");
            }
        } else if (kind == "sprite") {
            pictureKind = CDMDPI_PICTURE_SPRITE;
            if (index < 0 || index >= static_cast<long long>(project.spriteCount)) {
                throw ToolError("Sprite " + std::to_string(index) + " does not exist.");
            }
        } else {
            throw ToolError("kind is frame, background or sprite, not '" + kind + "'.");
        }
        const auto record = static_cast<uint32_t>(index);
        const auto [position, isNew] =
            positions.try_emplace(std::tuple(pictureKind, record, hd), pictures.size());
        if (isNew) {
            Plane<uint16_t> now = pictureKind == CDMDPI_PICTURE_FRAME ? editor.colorized(record, hd)
                                  : pictureKind == CDMDPI_PICTURE_BACKGROUND
                                      ? editor.backgroundPicture(record, hd)
                                      : editor.sprite(record, hd).picture;
            if (now.empty()) {
                throw ToolError("The " + kind + " " + std::to_string(index) + " has no " +
                                (hd ? "HD" : "SD") + " picture to draw on.");
            }
            ProposedPicture picture;
            picture.kind = pictureKind;
            picture.index = record;
            picture.hd = hd;
            picture.write.assign(now.pixels.size(), 0);
            picture.pixels = std::move(now.pixels);
            pictures.push_back(std::move(picture));
            sizes.emplace_back(now.width, now.height);
        }
        ProposedPicture& picture = pictures[position->second];
        const auto [width, height] = sizes[position->second];
        if (picture.label.empty()) {
            picture.label = item.value("label", std::string());
        }
        std::map<char, uint16_t> palette;
        const json paletteColors = item.value("palette", json::object());
        for (const auto& [key, color] : paletteColors.items()) {
            if (key.size() != 1 || key[0] == '.') {
                throw ToolError("Palette keys are single characters other than '.'.");
            }
            palette[key[0]] = rgb565From(color.get<std::string>());
        }
        for (const json& patch : item.at("patches")) {
            const bool exact = patch.contains("rgb565");
            if (exact == patch.contains("rows")) {
                throw ToolError("A patch has either rows (palette characters) or rgb565.");
            }
            const long long x0 = patch.value("x", 0LL);
            long long y = patch.value("y", 0LL);
            for (const json& line : patch.at(exact ? "rgb565" : "rows")) {
                const std::string text = line.get<std::string>();
                const PatchRow row = exact ? rgb565Row(text) : paletteRow(text, palette);
                for (std::size_t column = 0; column < row.size(); ++column) {
                    const long long x = x0 + static_cast<long long>(column);
                    if (!row[column]) {
                        continue;
                    }
                    if (x < 0 || y < 0 || x >= width || y >= height) {
                        // Palette rows are cut at the picture's edge. An exact picture that does
                        // not fit is meant for another size or place.
                        if (exact) {
                            throw ToolError("The rgb565 pixel at " + std::to_string(x) + ", " +
                                            std::to_string(y) + " is outside the " + kind +
                                            "'s picture of " + std::to_string(width) + "x" +
                                            std::to_string(height) + ".");
                        }
                        continue;
                    }
                    const std::size_t at =
                        static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x);
                    picture.pixels[at] = *row[column];
                    picture.write[at] = 1;
                }
                ++y;
            }
        }
    }
    review(editor, arguments.value("title", std::string("Proposed pictures")),
           arguments.value("name", std::string("Proposed pictures")), pictures);
    return json{{"content",
                 json::array({textContent("The editor's review window shows " +
                                          std::to_string(pictures.size()) +
                                          " pictures; the author applies those they want as one "
                                          "undo step.")})}};
}

// ---- Analyses ----------------------------------------------------------------------------

json varyingRegionsTool(const Editor& editor, const json& arguments)
{
    const Snapshot snapshot = requireSnapshot(editor, true);
    const std::vector<uint32_t> frames = framesOf(editor, snapshot, arguments, false);
    if (frames.size() < 2) {
        throw ToolError("Name at least two frames (frames or section) that show the same scene.");
    }
    std::vector<Plane<uint8_t>> originals;
    for (uint32_t frame : frames) {
        originals.push_back(snapshot.originals[frame]);
    }
    const std::vector<VaryingRegion> regions =
        varyingRegions(originals, static_cast<int>(std::clamp(arguments.value("gap", 1LL), 0LL, 8LL)));
    std::ostringstream text;
    text << "Where the originals of " << frames.size() << " frames differ (x, y, width, height; "
         << "varying pixels; distinct contents; grows to the left like a score), and how the "
         << "frames' comparison masks and dynamic zones cover it:\n";
    for (const VaryingRegion& region : regions) {
        uint32_t maskedFrames = 0;
        uint32_t dynamicFrames = 0;
        for (uint32_t frame : frames) {
            const ColorizingDMDFrameInfo& info = snapshot.frames[frame];
            bool masked = info.comparisonMask < snapshot.comparisonMasks.size();
            const Plane<uint8_t>* mask =
                masked ? &snapshot.comparisonMasks[info.comparisonMask] : nullptr;
            const Plane<uint8_t>& zones = snapshot.dynamicMasks[frame];
            bool dynamic = !zones.empty();
            for (int y = region.y0; y < region.y1 && (masked || dynamic); ++y) {
                for (int x = region.x0; x < region.x1; ++x) {
                    if (masked && !mask->at(static_cast<uint32_t>(x), static_cast<uint32_t>(y))) {
                        masked = false;
                    }
                    if (dynamic) {
                        const uint32_t sx = zones.width / snapshot.project.originalWidth;
                        const uint32_t sy = zones.height / snapshot.project.originalHeight;
                        if (zones.at(static_cast<uint32_t>(x) * sx, static_cast<uint32_t>(y) * sy) ==
                            255) {
                            dynamic = false;
                        }
                    }
                }
            }
            maskedFrames += masked ? 1 : 0;
            dynamicFrames += dynamic ? 1 : 0;
        }
        text << region.x0 << ", " << region.y0 << ", " << region.x1 - region.x0 << ", "
             << region.y1 - region.y0 << "; " << region.varying << " varying; "
             << region.contents << " contents" << (region.growsLeft ? "; grows left" : "")
             << "; ignored by the mask in " << maskedFrames << "/" << frames.size()
             << " frames, dynamic in " << dynamicFrames << "/" << frames.size() << '\n';
    }
    if (regions.empty()) {
        text << "(the originals are all equal)\n";
    }
    return json{{"content", json::array({textContent(text.str())})}};
}

json dumpProposalTool(const Editor& editor, const json& arguments)
{
    const Snapshot snapshot = requireSnapshot(editor, false);
    const DumpProposal proposal = proposalFrom(arguments);
    const ProposalMatch match = matchProposal(proposal, snapshot);
    std::ostringstream text;
    text << "Proposal for " << proposal.game << ": " << proposal.frames.size()
         << " frames of the recording, " << match.found << " of the project's "
         << snapshot.frames.size() << " frames are among them (" << match.masked
         << " have a comparison mask already and are left as they are).\n\n"
         << "Masks (index; pixels ignored; project frames for it, the first):\n";
    for (std::size_t mask = 0; mask < proposal.masks.size(); ++mask) {
        text << mask << "; "
             << std::count(proposal.masks[mask].begin(), proposal.masks[mask].end(), 1) << "; "
             << framesText(match.byMask[mask]) << '\n';
    }
    if (proposal.byScene) {
        const auto shapes = std::count_if(
            match.frames.begin(), match.frames.end(),
            [](const ProposedFrame* frame) { return frame && frame->shape; });
        text << "without a mask: " << framesText(match.unmasked) << "\n\n"
             << "This proposal finds the scene, not the picture: a mask leaves open what tells "
                "the scene, " << shapes << " frames are compared in shape mode, and the dynamic "
                "zones cover the whole display as layers of color (numbers, texts, the "
                "picture). Frames painted in more than one color per shade are left as they "
                "are, as the zones would cover the painting.\n";
    }
    std::vector<uint32_t> check;
    std::vector<uint32_t> open;
    for (uint32_t frame = 0; frame < match.frames.size(); ++frame) {
        if (match.frames[frame] && match.frames[frame]->check) {
            check.push_back(frame);
        }
        if (match.frames[frame] && match.frames[frame]->open) {
            open.push_back(frame);
        }
    }
    text << (proposal.byScene
                 ? "\nFrames to look at, as they also stand for frames of another effect: "
                 : "\nFrames to look at, as more than numbers differs under their mask: ")
         << framesText(check, 100) << "\nFrames with something that changes, but no safe mask: "
         << framesText(open, 100) << '\n';
    text << "\nScenes in which things move by chance or the player's hand (effect; its frames; "
            "those one frame could stand for with a mask and a dynamic zone over the rest):\n";
    for (std::size_t scene = 0; scene < proposal.scenes.size(); ++scene) {
        const ProposedScene& one = proposal.scenes[scene];
        text << one.effect << "; " << one.of << "; " << framesText(match.byScene[scene]) << '\n';
        for (const ProposedFigure& figure : one.figures) {
            text << "  a figure at " << figure.places << " places in " << figure.frames
                 << " recorded frames crosses other lit things:\n";
            for (const std::string& row : figure.rows) {
                text << "  ";
                for (char c : row) {
                    text << (c == '0' ? '.' : c);
                }
                text << '\n';
            }
        }
    }
    return json{{"content", json::array({textContent(text.str())})}};
}

json pupTriggerProposalTool(const Editor& editor, const json& arguments)
{
    const Snapshot snapshot = requireSnapshot(editor, false);
    requireVersion(editor, 15, "PUP triggers");
    const PupPack pack = pupPackFrom(snapshot, arguments);
    const bool anyShade = arguments.value("other_shades", false);
    const PupMatch match = matchPupBitmaps(pack.bitmaps, snapshot, anyShade);
    // The PUP triggers the frames have.
    std::vector<uint32_t> present(snapshot.frames.size(), CDMDPI_NONE);
    editor.read([&](const ColorizingDMDEditorAPI* api) {
        for (uint32_t frame = 0; frame < present.size(); ++frame) {
            uint32_t scene = CDMDPI_NONE;
            uint32_t monochrome = CDMDPI_MONOCHROME_NONE;
            api->GetFrameTriggers(frame, &present[frame], &scene, &monochrome);
        }
    });
    const auto nameOf = [&pack](uint32_t trigger) {
        const auto found = pack.played.find(trigger);
        std::string text;
        std::set<std::string> seen;
        for (const std::string& name :
             found == pack.played.end() ? std::vector<std::string>{"(plays nothing)"}
                                        : found->second) {
            if (seen.insert(name).second) {
                text += (text.empty() ? "" : " / ") + name;
            }
        }
        return text;
    };
    std::size_t placed = 0;
    for (const PupBitmapMatch& found : match.bitmaps) {
        placed += !found.frames.empty() || (anyShade && !found.otherShades.empty()) ? 1 : 0;
    }
    std::ostringstream text;
    text << pack.played.size() << " DMD triggers of the pack play something. Of their "
         << pack.bitmaps.size() << " bitmaps " << placed << " are found in the project, in "
         << match.triggers.size() << " frames.\n";
    if (placed < pack.bitmaps.size() || !pack.withoutBitmap.empty()) {
        text << "Once one frame of the colorization has a PUP trigger, the PUP plugin leaves all "
                "DMD triggers to Serum: those not placed then never fire.\n";
    }
    text << "\nTrigger (D number); what it plays; the frames that show its bitmap, the first:\n";
    json pictures = json::array();
    std::size_t shown = 0;
    for (std::size_t index = 0; index < pack.bitmaps.size(); ++index) {
        const PupBitmap& bitmap = pack.bitmaps[index];
        const PupBitmapMatch& found = match.bitmaps[index];
        text << bitmap.trigger << "; " << nameOf(bitmap.trigger) << "; "
             << framesText(found.frames) << '\n';
        if (!found.loose.empty()) {
            text << "  the mask ignores up to " << found.looseShare
                 << "% of the picture's lit pixels, so it can fire for another picture too: "
                 << framesText(found.loose) << '\n';
        }
        if (!found.hidden.empty()) {
            text << "  the runtime may show it as these, whose mask or shape mode ignores the "
                    "difference: "
                 << framesText(found.hidden) << '\n';
        }
        if (!found.frames.empty()) {
            continue;
        }
        text << "  in other shades: " << framesText(found.otherShades)
             << (anyShade && !found.otherShades.empty() ? " (taken)" : "") << '\n';
        if (!found.shownAs.empty()) {
            std::set<uint32_t> fired;
            for (uint32_t frame : found.shownAs) {
                const auto trigger = match.triggers.find(frame);
                if (trigger != match.triggers.end() && trigger->second != bitmap.trigger) {
                    fired.insert(trigger->second);
                }
            }
            text << "  the runtime shows the captured ROM frame as: " << framesText(found.shownAs);
            for (uint32_t trigger : fired) {
                text << "; this would fire D" << trigger << " (" << nameOf(trigger)
                     << ") in its place";
            }
            text << '\n';
        }
        if (shown < 12) {
            ++shown;
            pictures.push_back(textContent("Bitmap " + std::to_string(bitmap.trigger) +
                                           " (compared from " + std::to_string(bitmap.x) + "," +
                                           std::to_string(bitmap.y) + ", " +
                                           std::to_string(bitmap.width) + "x" +
                                           std::to_string(bitmap.height) + "):"));
            pictures.push_back(imageContent(
                scaled(originalPicture(bitmap.shades, snapshot.project.colorCount), 3)));
        }
    }
    text << "\nFrames several bitmaps are found in (a frame has one trigger; the lowest is "
            "taken, as the PUP plugin does):\n";
    for (const auto& [frame, triggers] : match.conflicts) {
        text << frame << ':';
        for (uint32_t trigger : triggers) {
            text << " D" << trigger << " (" << nameOf(trigger) << ')';
        }
        text << '\n';
    }
    text << (match.conflicts.empty() ? "-\n" : "")
         << "\nFrames with a trigger that the runtime may show as another frame without it (the "
            "comparison of the other matches too):\n";
    for (const auto& [frame, others] : match.caught) {
        text << frame << " (D" << match.triggers.at(frame) << ") as " << framesText(others)
             << '\n';
    }
    text << (match.caught.empty() ? "-\n" : "");
    std::vector<uint32_t> same;
    std::vector<uint32_t> other;
    for (uint32_t frame = 0; frame < present.size(); ++frame) {
        if (present[frame] == CDMDPI_NONE) {
            continue;
        }
        const auto found = match.triggers.find(frame);
        (found != match.triggers.end() && found->second == present[frame] ? same : other)
            .push_back(frame);
    }
    text << "\nFrames that have the trigger already: " << framesText(same)
         << "\nFrames with another PUP trigger (kept unless replaced): " << framesText(other)
         << "\nTriggers without a bitmap: " << framesText(pack.withoutBitmap, 100)
         << "\nBitmaps whose trigger plays nothing, left out: " << framesText(pack.unused, 100)
         << "\nThe pack " << (pack.exactShades ? "compares the shades" : "has no "
            "ExactColorMatch.txt: PinUP then compares only what is lit, the PUP plugin the shades")
         << ".\n";
    for (const std::string& file : pack.unread) {
        text << "Not used, " << file << '\n';
    }
    json content = json::array({textContent(text.str())});
    for (json& picture : pictures) {
        content.push_back(std::move(picture));
    }
    return json{{"content", content}};
}

json spriteCandidatesTool(const Editor& editor, const json& arguments)
{
    const Snapshot snapshot = requireSnapshot(editor, false);
    const std::vector<uint32_t> frames = framesOf(editor, snapshot, arguments, true);
    std::vector<Plane<uint8_t>> originals;
    for (uint32_t frame : frames) {
        originals.push_back(snapshot.originals[frame]);
    }
    const std::vector<SpriteCandidate> candidates = spriteCandidates(
        originals, static_cast<uint32_t>(std::max(1LL, arguments.value("min_pixels", 6LL))),
        static_cast<uint32_t>(std::max(1LL, arguments.value("min_frames", 3LL))),
        static_cast<uint32_t>(std::max(1LL, arguments.value("min_positions", 2LL))));
    const std::size_t limit =
        static_cast<std::size_t>(std::clamp(arguments.value("limit", 20LL), 1LL, 100LL));
    std::ostringstream text;
    text << candidates.size() << " patterns of lit pixels recur alone at different places in "
         << frames.size() << " frames (the most frequent first; letters of a font recur too):\n";
    json content = json::array();
    for (std::size_t index = 0; index < candidates.size() && index < limit; ++index) {
        const SpriteCandidate& candidate = candidates[index];
        text << "\ncandidate " << index << ": " << candidate.width << "x" << candidate.height
             << ", in " << candidate.frames << " frames at " << candidate.positions
             << " positions; first places:";
        for (std::size_t place = 0; place < candidate.places.size() && place < 6; ++place) {
            const auto& at = candidate.places[place];
            text << " frame " << frames[at.frame] << " at " << at.x << "," << at.y << ";";
        }
        Plane<uint8_t> shades;
        shades.width = candidate.width;
        shades.height = candidate.height;
        shades.pixels = candidate.shades;
        text << '\n' << originalText(shades, true);
    }
    content.push_back(textContent(text.str()));
    return json{{"content", content}};
}

json maskMergesTool(const Editor& editor, const json& arguments)
{
    const Snapshot snapshot = requireSnapshot(editor, false);
    const std::vector<MaskMerge> merges = maskMerges(
        snapshot, std::clamp(arguments.value("min_similarity", 0.5), 0.0, 1.0),
        static_cast<uint32_t>(std::clamp(arguments.value("limit", 200LL), 1LL, 2000LL)));
    std::ostringstream text;
    std::size_t safe = 0;
    for (const MaskMerge& merge : merges) {
        safe += merge.conflicts.empty() ? 1 : 0;
    }
    text << merges.size() << " pairs of masks that ignore much the same were checked against "
         << "every frame; " << safe << " can be merged without a frame catching another it told "
         << "apart before (apply with the change merge_masks; each saves a hash per incoming "
         << "frame). Merging only checks the project's frames: try it with "
         << "try_identification_changes on sequences of the game too.\n";
    for (const MaskMerge& merge : merges) {
        text << "keep " << merge.keep << ", drop " << merge.drop << " (similarity "
             << static_cast<int>(merge.similarity * 100) << "%, frames "
             << framesText(merge.frames) << "): ";
        if (merge.conflicts.empty()) {
            text << "safe\n";
        } else {
            text << merge.conflicts.size() << " new catches, e.g.";
            for (std::size_t index = 0; index < merge.conflicts.size() && index < 3; ++index) {
                text << " frame " << merge.conflicts[index].first << " would catch "
                     << merge.conflicts[index].second << ";";
            }
            text << '\n';
        }
    }
    return json{{"content", json::array({textContent(text.str())})}};
}

// The arguments the retheming tools share.
json choiceProperties()
{
    const json area{
        {"type", "object"},
        {"properties",
         {{"frames", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
          {"section", {{"type", "string"}, {"description", "All frames of this section"}}},
          {"x", {{"type", "integer"}}},
          {"y", {{"type", "integer"}}},
          {"width", {{"type", "integer"}}},
          {"height", {{"type", "integer"}}}}},
        {"required", {"x", "y", "width", "height"}}};
    const auto areas = [&area](const std::string& description) {
        return json{{"type", "array"}, {"items", area}, {"description", description}};
    };
    return json{
        {"keep_frames",
         {{"type", "array"},
          {"items", {{"type", "integer"}}},
          {"description",
           "Frames that keep all their text with its colors and dynamic zones: text any game "
           "has (BONUS 12X, MULTIBALL, SHOOT AGAIN, PLAYER 1), the author's pick. Their "
           "graphics, backgrounds and rotations go as everywhere."}}},
        {"fill",
         {{"type", "string"},
          {"enum", {"black", "plain"}},
          {"description", "What the rest gets: black (default) or plain (the original's shades "
                          "as a frame fresh from a dump)"}}},
        {"keep_areas",
         areas("Static content kept in its colors, in original pixels: labels that belong to "
               "varying content (BONUS of BONUS 2X, BALL, PLAYER, CREDITS)")},
        {"keep_dynamic",
         areas("Text lines and dynamic zones kept although no comparison mask lies under them")},
        {"drop_dynamic",
         areas("Text lines and dynamic zones dropped although a comparison mask lies under "
               "them")},
    };
}

json schema(json properties, json required = json::array())
{
    return json{{"type", "object"}, {"properties", std::move(properties)}, {"required", required}};
}

json changesSchema()
{
    const json area{{"type", "object"},
                    {"properties",
                     {{"x", {{"type", "integer"}}},
                      {"y", {{"type", "integer"}}},
                      {"width", {{"type", "integer"}}},
                      {"height", {{"type", "integer"}}}}},
                    {"required", {"x", "y", "width", "height"}}};
    return json{
        {"type", "array"},
        {"description",
         "Changes, in order. op set_comparison: frame, mask (index or null), shape (bool). "
         "op add_mask: frames, and the mask as rows ('#' ignored, anything else compared, the "
         "get_frame_text mask block) or ignore_areas with compare_areas cut out (original "
         "pixels); the new mask's index is the project's mask count. op set_mask: mask, rows or "
         "areas as add_mask. op set_dynamic_zones: frame, set (0-31), areas (original pixels) "
         "added to the frame's zones (clear: true drops the others first). op "
         "set_dynamic_colors: frame, set, colors (\"#rrggbb\" per shade of the original, the "
         "darkest first). op copy_dynamic: frame, like: the dynamic zones, the colors and the "
         "shadows (editor API 7) of every set of the frame like, in place of the frame's. "
         "op add_frame (editor API 6): "
         "a frame of a dump that the project lacks (never one you made or took from a PUP pack), "
         "original (a sequence item: {\"dump_frame\": n} or the dump's rows), made like the "
         "frame like: its pictures "
         "and settings (dynamic zones, colors, background, comparison mask); appended (before "
         "the signing notice when that is the last frame), and later changes can name it by the "
         "index it got. op move_frames (editor API 6): frames, as one block "
         "in their order before the frame before (numbered as before the move; the frame count "
         "for behind the last). libserum searches in frame order, so the order matters. "
         "Editor API 8: op create_hd: frames or section (a name), filter (nearest, bilinear, "
         "bicubic, lanczos4, scale2x; default scale2x, as libserum upscales), "
         "background_mask and background_image (default true): Create HD for the frames "
         "without HD. op create_sprite_hd: sprite, filter. op delete_frames: frames or "
         "section; the frames behind move down for later changes. op set_section: frame, name "
         "(names the section starting there or adds one). op delete_section: name. "
         "Editor API 9, in projects of 128x32 ROM frames: op create_scene: frames (made "
         "into the scene's frames, as add_frame makes them, group by group: a multiple of "
         "groups), name, scene (its PUP trigger ID, 50000-61999; default the lowest free), "
         "groups (default 1), duration_ms (each frame, default 33), repeat (0 once, 1 loop, "
         "2-255 times), finish (keep_last, black, previous), auto_start_seconds, flags "
         "(interruptable, immediate_start, random_group, background, only_dynamic, "
         "replace_black, resume, back_and_forth, start_with_next_frame (editor API 14)); the "
         "new frames are appended, the frames given stay. op set_frame_scene: frame, scene "
         "(ID or null): the scene the frame starts. Editor API 13: op set_frame_duration: "
         "frames or section, duration_ms (null: a scene frame takes the scene's again). op "
         "merge_masks: keep, drop (masks): keep ignores what both ignore and the frames of "
         "drop use it, as mask_merges proposes. "
         "op apply_dump_proposal: path (of a dump_proposal file), masks (its masks to take, "
         "default all), scenes (effects of its scenes the author wants as one frame, default "
         "none: their other frames are deleted): adds the masks and gives the frames their "
         "dynamic zones in the colors they have; frames with a mask stay as they are. A "
         "proposal by scenes also sets shape modes and, with all masks, the frames without "
         "one; its zones cover the whole frame, so painted frames are left as they are "
         "(painted: true takes them too: one color per shade and zone is shown then). "
         "Editor API 15: op capture_sprite: frame, area (original pixels) or rows ('#' the "
         "pixels to take), name (a new sprite, 1-31 bytes) or sprite (to capture anew); its "
         "first detection area is the whole capture, frames get it with set_frame_sprites. op "
         "delete_sprite: sprite. op set_sprite: sprite, name, shape (bool), detection_areas "
         "(up to 4, sprite pixels, each with 4 sprite pixels in a row). op set_frame_sprites: "
         "frames or section (or frame), slots [{sprite, min_x, min_y, max_x, max_y (original "
         "pixels, inclusive, default the whole frame), offset_x, offset_y}] in drawing order, "
         "add: true keeps the frame's slots. op set_palette_colors: palette, colors. op "
         "set_color_set: set (0-63), colors, name, active. op set_color_rotations: frame, "
         "plane, rotations [{colors (up to 62), delay_ms}] (up to 4, the others cleared). op "
         "set_pup_trigger: frame, trigger (0-49999 or null). op apply_pup_triggers: path (a PUP "
         "pack's folder), triggers (D numbers, default all), inactive, other_shades, replace "
         "(default false: a frame's other PUP trigger stays): gives the frames the triggers "
         "pup_trigger_proposal lists. op set_monochrome: frame, mode "
         "(none, gray, palette). op set_dof_events: frame, events [{type (a capital letter: S "
         "solenoid, L lamp ...), number, value, off_value}]. op set_frame_lights: frames or "
         "section, channels (4: {kind unchanged, effect (with effect: its id), color (with "
         "color \"#rrggbb\" or \"#wwrrggbb\"), off}). op set_light_effect: id (to change; "
         "without: a new one), name, mode (WS2812FX FX_MODE_*), options, speed (ms per cycle), "
         "duration_ms, colors (3), brightness (0-255). op set_brightness: frames or section, "
         "percent (0-2000), plane, areas (original pixels; default the whole picture). op "
         "paste_frames: sources, frames or section (the targets: one source onto all, else in "
         "order), parts (settings copied too: dynamic_zones, dynamic_colors, dynamic_shadows, "
         "background, background_mask, sprites, color_rotations, identification, trigger, "
         "lights, duration, dof_events). op set_frame_background: frame, frames or section, "
         "background (its index, or null for none). Editor API 18: op add_background: "
         "like_frame (its colorized picture as the start; without: black), hd: true for an HD "
         "picture too; its index is the project's background count, which later changes of the "
         "call can use; its final picture comes with propose_pictures (kind background) once it "
         "is applied. op set_background_mask: frame, frames or section, plane (sd, hd), and "
         "rows of the plane's size ('#' the background shows, anything else not) or areas "
         "(original pixels) where it shows. The runtime shows the background only where the "
         "mask lets it AND the original is black: block black pixels that belong to the "
         "picture in front (a black outline in a logo) with a mask per frame. SD and HD have "
         "masks of their own, and create_hd after it doubles the SD mask. Editor API 19: op "
         "change_tags: frame, frames, section or tag, add_tags and remove_tags (lists): the "
         "frames' other tags stay; only what the author asked for or agreed to. Every change that "
         "takes a section also takes tag: the frames "
         "with that tag, with section those of the section."},
        {"items",
         {{"type", "object"},
          {"properties",
           {{"op",
             {{"type", "string"},
              {"enum", {"set_comparison", "add_mask", "set_mask", "apply_dump_proposal",
                        "set_dynamic_zones",
                        "set_dynamic_colors", "copy_dynamic", "add_frame",
                        "move_frames", "create_hd", "create_sprite_hd", "delete_frames",
                        "set_section", "delete_section", "create_scene", "set_frame_scene",
                        "set_frame_duration", "merge_masks", "capture_sprite",
                        "delete_sprite", "set_sprite", "set_frame_sprites",
                        "set_palette_colors", "set_color_set", "set_color_rotations",
                        "set_pup_trigger", "apply_pup_triggers", "set_monochrome",
                        "set_dof_events",
                        "set_frame_lights", "set_light_effect", "set_brightness",
                        "paste_frames", "add_background", "set_frame_background",
                        "set_background_mask", "change_tags"}}}},
            {"tag", {{"type", "string"}}},
            {"add_tags", {{"type", "array"}, {"items", {{"type", "string"}}}}},
            {"remove_tags", {{"type", "array"}, {"items", {{"type", "string"}}}}},
            {"background", {{"type", {"integer", "null"}}}},
            {"like_frame", {{"type", "integer"}}},
            {"hd", {{"type", "boolean"}}},
            {"area", area},
            {"detection_areas", {{"type", "array"}, {"items", area}}},
            {"slots", {{"type", "array"}, {"items", {{"type", "object"}}}}},
            {"add", {{"type", "boolean"}}},
            {"palette", {{"type", "integer"}}},
            {"active", {{"type", "boolean"}}},
            {"plane", {{"type", "string"}, {"enum", {"sd", "hd"}}}},
            {"rotations", {{"type", "array"}, {"items", {{"type", "object"}}}}},
            {"trigger", {{"type", {"integer", "null"}}}},
            {"mode", {{"type", {"string", "integer"}}}},
            {"events", {{"type", "array"}, {"items", {{"type", "object"}}}}},
            {"channels", {{"type", "array"}, {"items", {{"type", "object"}}}}},
            {"id", {{"type", "integer"}}},
            {"options", {{"type", "integer"}}},
            {"speed", {{"type", "integer"}}},
            {"brightness", {{"type", "integer"}}},
            {"percent", {{"type", "integer"}}},
            {"sources", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
            {"parts", {{"type", "array"}, {"items", {{"type", "string"}}}}},
            {"keep", {{"type", "integer"}}},
            {"drop", {{"type", "integer"}}},
            {"scene", {{"type", {"integer", "null"}}}},
            {"path", {{"type", "string"}}},
            {"triggers", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
            {"inactive", {{"type", "boolean"}}},
            {"painted", {{"type", "boolean"}}},
            {"other_shades", {{"type", "boolean"}}},
            {"replace", {{"type", "boolean"}}},
            {"masks", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
            {"scenes", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
            {"groups", {{"type", "integer"}}},
            {"duration_ms", {{"type", {"integer", "null"}}}},
            {"repeat", {{"type", "integer"}}},
            {"finish", {{"type", "string"}, {"enum", {"keep_last", "black", "previous"}}}},
            {"auto_start_seconds", {{"type", "integer"}}},
            {"flags", {{"type", "array"}, {"items", {{"type", "string"}}}}},
            {"filter", {{"type", "string"}}},
            {"section", {{"type", "string"}}},
            {"name", {{"type", "string"}}},
            {"sprite", {{"type", "integer"}}},
            {"background_mask", {{"type", "boolean"}}},
            {"background_image", {{"type", "boolean"}}},
            {"like", {{"type", "integer"}}},
            {"before", {{"type", "integer"}}},
            {"original", {{"type", "object"}}},
            {"frame", {{"type", "integer"}}},
            {"frames", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
            {"mask", {{"type", {"integer", "null"}}}},
            {"shape", {{"type", "boolean"}}},
            {"rows", {{"type", "array"}, {"items", {{"type", "string"}}}}},
            {"ignore_areas", {{"type", "array"}, {"items", area}}},
            {"compare_areas", {{"type", "array"}, {"items", area}}},
            {"areas", {{"type", "array"}, {"items", area}}},
            {"set", {{"type", "integer"}}},
            {"clear", {{"type", "boolean"}}},
            {"colors", {{"type", "array"}, {"items", {{"type", "string"}}}}}}},
          {"required", {"op"}}}}};
}

// ---- A dump checked by the editor (editor API version 22) ----------------------------------

// What the editor found in a dump, and the frames of it a tool needs.
struct CheckedDump {
    ColorizingDMDDumpInfo info{};
    struct Finding {
        ColorizingDMDDumpFinding data{};
        std::vector<uint32_t> positions;
    };
    std::vector<Finding> findings;
    std::vector<ColorizingDMDDumpFrame> frames;
};

std::optional<CheckedDump> readCheckedDump(const Editor& editor)
{
    std::optional<CheckedDump> dump;
    editor.read([&](const ColorizingDMDEditorAPI* api) {
        CheckedDump read;
        const uint32_t endpoint = editor.endpoint();
        if (api->version < 22 || !api->GetDumpInfo(endpoint, &read.info)) {
            return;
        }
        for (uint32_t index = 0; index < read.info.findingCount; ++index) {
            CheckedDump::Finding finding;
            if (!api->GetDumpFinding(endpoint, index, &finding.data)) {
                return;
            }
            finding.positions.resize(finding.data.positionCount);
            api->GetDumpFindingPositions(endpoint, index, finding.positions.data(),
                                         finding.data.positionCount);
            read.findings.push_back(std::move(finding));
        }
        read.frames.resize(read.info.frameCount);
        for (uint32_t position = 0; position < read.info.frameCount; ++position) {
            api->GetDumpFrame(endpoint, position, &read.frames[position]);
        }
        dump = std::move(read);
    });
    return dump;
}

std::vector<Plane<uint8_t>> dumpOriginals(const Editor& editor,
                                          const std::vector<uint32_t>& positions)
{
    std::vector<Plane<uint8_t>> planes(positions.size());
    editor.read([&](const ColorizingDMDEditorAPI* api) {
        for (std::size_t index = 0; index < positions.size(); ++index) {
            Plane<uint8_t>& plane = planes[index];
            plane.pixels.resize(api->GetDumpOriginal(editor.endpoint(), positions[index], nullptr,
                                                     0, &plane.width, &plane.height));
            api->GetDumpOriginal(editor.endpoint(), positions[index], plane.pixels.data(),
                                 static_cast<uint32_t>(plane.pixels.size()), nullptr, nullptr);
        }
    });
    return planes;
}

// What the machine showed at the dump frames, empty where the recording does not tell.
std::vector<Plane<uint16_t>> dumpPlayed(const Editor& editor,
                                        const std::vector<uint32_t>& positions)
{
    std::vector<Plane<uint16_t>> planes(positions.size());
    editor.read([&](const ColorizingDMDEditorAPI* api) {
        for (std::size_t index = 0; index < positions.size(); ++index) {
            Plane<uint16_t>& plane = planes[index];
            plane.pixels.resize(api->GetDumpPlayed(editor.endpoint(), positions[index], nullptr, 0,
                                                   &plane.width, &plane.height));
            api->GetDumpPlayed(editor.endpoint(), positions[index], plane.pixels.data(),
                               static_cast<uint32_t>(plane.pixels.size()), nullptr, nullptr);
        }
    });
    return planes;
}

// A dump frame as the rows of an original, which every tool that takes an original takes.
json dumpRows(const Editor& editor, uint32_t position)
{
    if (editor.apiVersion() < 22) {
        throw ToolError("Frames of a dump need editor API version 22; this editor has " +
                        std::to_string(editor.apiVersion()) + ".");
    }
    uint32_t count = 0;
    editor.read([&](const ColorizingDMDEditorAPI* api) {
        ColorizingDMDDumpInfo info{};
        count = api->GetDumpInfo(editor.endpoint(), &info) ? info.frameCount : 0;
    });
    if (count == 0) {
        throw ToolError("No dump was checked yet. Run check_dump with the dump's path first.");
    }
    if (position >= count) {
        throw ToolError("Dump frame " + std::to_string(position) +
                        " does not exist; the dump has " + std::to_string(count) + " (0 .. " + std::to_string(count - 1) + ").");
    }
    json rows = json::array();
    std::istringstream text(originalText(dumpOriginals(editor, {position}).front(), false));
    std::string row;
    while (std::getline(text, row)) {
        rows.push_back(row);
    }
    return rows;
}

uint32_t dumpPosition(const json& value)
{
    if (!value.is_number_integer() || value.get<long long>() < 0 ||
        value.get<long long>() > 0x7fffffff) {
        throw ToolError("A dump frame is a number from 0 on, as check_dump gives them.");
    }
    return value.get<uint32_t>();
}

json dumpFrameText(const Editor& editor, const json& arguments)
{
    const uint32_t position = dumpPosition(arguments["dump_frame"]);
    const json rows = dumpRows(editor, position);
    std::string text = "Dump frame " + std::to_string(position) +
                       ", one character per pixel: the shade (0-9, then a-z, A-Z).\n";
    for (const json& row : rows) {
        text += row.get<std::string>() + "\n";
    }
    return json{{"content", json::array({textContent(text)})}};
}

// {"dump_frame": n} as {"rows": [...]}, the rest of the item kept.
json withRows(const Editor& editor, json item)
{
    if (item.is_object() && item.contains("dump_frame")) {
        const uint32_t position = dumpPosition(item["dump_frame"]);
        item.erase("dump_frame");
        item["rows"] = dumpRows(editor, position);
        if (!item.contains("label")) {
            item["label"] = "dump frame " + std::to_string(position);
        }
    }
    return item;
}

// The arguments with every frame of the checked dump they name put in as an original: in
// "sequence" also runs of them ({"dump_from", "dump_to"}), and the originals of add_frame.
json withDumpFrames(const Editor& editor, json arguments)
{
    if (arguments.contains("sequence") && arguments["sequence"].is_array()) {
        json sequence = json::array();
        for (const json& item : arguments["sequence"]) {
            if (!item.is_object() || !item.contains("dump_from")) {
                sequence.push_back(withRows(editor, item));
                continue;
            }
            const uint32_t from = dumpPosition(item["dump_from"]);
            const uint32_t to = dumpPosition(item.at("dump_to"));
            if (to < from || to - from >= 500) {
                throw ToolError("dump_from to dump_to names 1 to 500 frames, in the dump's order.");
            }
            for (uint32_t position = from; position <= to; ++position) {
                sequence.push_back(withRows(editor, {{"dump_frame", position}}));
            }
        }
        arguments["sequence"] = std::move(sequence);
    }
    if (arguments.contains("changes") && arguments["changes"].is_array()) {
        for (json& change : arguments["changes"]) {
            if (change.is_object() && change.contains("original")) {
                change["original"] = withRows(editor, change["original"]);
            }
        }
    }
    return arguments;
}

// A dump's file as it was when the editor checked it, to check it again only when it or the
// project changed.
struct DumpFileState {
    std::string path;
    std::filesystem::file_time_type time;
    bool operator==(const DumpFileState&) const = default;
};
std::mutex g_dumpMutex;
std::optional<DumpFileState> g_checkedFile;

CheckedDump requireCheckedDump(const Editor& editor, const json& arguments)
{
    const ColorizingDMDProjectInfo project = requireProject(editor);
    if (editor.apiVersion() < 22) {
        throw ToolError("Checking a dump needs editor API version 22; this editor has " +
                        std::to_string(editor.apiVersion()) + ". Update the editor.");
    }
    // One check at a time, as the editor allows.
    const std::lock_guard<std::mutex> lock(g_dumpMutex);
    DumpFileState file;
    file.path = arguments.value("path", g_checkedFile ? g_checkedFile->path : std::string());
    if (file.path.empty()) {
        throw ToolError("'path' (the dump's file) is required. Ask the author for it.");
    }
    std::error_code ignored;
    file.time = std::filesystem::last_write_time(
        std::filesystem::path(std::u8string(file.path.begin(), file.path.end())), ignored);
    std::optional<CheckedDump> dump = readCheckedDump(editor);
    if (!dump || g_checkedFile != file || dump->info.revision != project.revision) {
        const std::optional<Editor::DumpAnswer> answer = editor.checkDump(file.path);
        if (!answer) {
            throw ToolError("The editor could not begin the check: it is busy. Try again.");
        }
        if (answer->result == CDMDPI_DUMP_CANCELLED) {
            throw ToolError("The author cancelled the check. Ask before you try again.");
        }
        if (answer->result != CDMDPI_DUMP_OK) {
            throw ToolError("The dump could not be checked: " + answer->error);
        }
        g_checkedFile = file;
        dump = readCheckedDump(editor);
    }
    if (!dump) {
        throw ToolError("The editor has no checked dump.");
    }
    return *dump;
}

std::string findingText(uint32_t kind)
{
    switch (kind) {
        case CDMDPI_FINDING_NOT_IDENTIFIED:
            return "not identified";
        case CDMDPI_FINDING_CONTENT_MISSING:
            return "does not follow the ROM";
        case CDMDPI_FINDING_PLAYED_DIFFERS:
            return "hint: machine showed another picture";
        default:
            return "hint: no HD";
    }
}

std::string positionsText(const std::vector<uint32_t>& positions, std::size_t limit)
{
    std::string text;
    for (std::size_t index = 0; index < positions.size() && index < limit; ++index) {
        text += (index ? ", " : "") + std::to_string(positions[index]);
    }
    return positions.size() > limit
               ? text + " and " + std::to_string(positions.size() - limit) + " more"
               : text;
}

// Scaled to the cell by repeating pixels.
void drawInto(Picture& page, const Picture& picture, int left, int top, int width, int height)
{
    for (int y = 0; y < height && picture.width > 0; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y * picture.height / height) *
                                       static_cast<std::size_t>(picture.width) +
                                   static_cast<std::size_t>(x * picture.width / width)) *
                                  3;
            page.set(left + x, top + y, picture.rgb[i], picture.rgb[i + 1], picture.rgb[i + 2]);
        }
    }
}

json checkDumpTool(const Editor& editor, const json& arguments)
{
    const CheckedDump dump = requireCheckedDump(editor, arguments);
    const Snapshot snapshot = requireSnapshot(editor, false);
    if (snapshot.project.revision != dump.info.revision) {
        throw ToolError("The project was changed during the check. Call the tool again.");
    }
    const uint32_t frameCount = snapshot.project.frameCount;

    // The project frames asked for; none: all.
    std::optional<std::set<uint32_t>> wanted;
    if (arguments.contains("tag")) {
        const std::vector<uint32_t> tagged =
            taggedFrames(editor, frameCount, arguments["tag"].get<std::string>());
        wanted.emplace(tagged.begin(), tagged.end());
    }
    for (const json& frame : arguments.value("frames", json::array())) {
        if (!wanted) {
            wanted.emplace();
        }
        wanted->insert(frameArgument(frameCount, {{"frame", frame}}));
    }
    const bool hints = arguments.value("hints", wanted.has_value());

    // A row of the list: a finding, or a frame asked for that has none.
    struct Row {
        std::string what;
        uint32_t frame = CDMDPI_NONE;
        uint32_t pixels = 0;
        uint32_t worst = CDMDPI_NONE;
        std::vector<uint32_t> positions;
    };
    std::vector<Row> rows;
    std::size_t hiddenHints = 0;
    std::set<uint32_t> found;
    for (const CheckedDump::Finding& finding : dump.findings) {
        if (wanted && !wanted->count(finding.data.frame)) {
            continue;
        }
        if (finding.data.kind >= CDMDPI_FINDING_PLAYED_DIFFERS && !hints) {
            ++hiddenHints;
            continue;
        }
        found.insert(finding.data.frame);
        rows.push_back({findingText(finding.data.kind), finding.data.frame, finding.data.pixels,
                        finding.data.worstPosition, finding.positions});
    }
    if (wanted) {
        for (const uint32_t frame : *wanted) {
            if (found.count(frame)) {
                continue;
            }
            Row row;
            row.frame = frame;
            for (uint32_t position = 0; position < dump.frames.size(); ++position) {
                if (dump.frames[position].identified == frame) {
                    row.positions.push_back(position);
                }
            }
            row.what = row.positions.empty() ? "not in this dump" : "nothing found";
            row.worst = row.positions.empty() ? CDMDPI_NONE : row.positions.front();
            rows.push_back(std::move(row));
        }
    }

    const std::size_t start =
        static_cast<std::size_t>(std::max(0LL, arguments.value("start", 0LL)));
    const std::size_t end = std::min(
        rows.size(),
        start + static_cast<std::size_t>(std::clamp(arguments.value("count", 12LL), 1LL, 24LL)));
    std::ostringstream text;
    text << "Dump of " << dump.info.frameCount << " ROM frames, checked with the project as it is "
         << "now; frames are numbered from 0, as in the editor's frame tester.\n";
    if (dump.info.damagedLine) {
        text << "The dump is damaged from line " << dump.info.damagedLine
             << " on; only the frames before it were checked.\n";
    }
    if (dump.info.hasPlayed) {
        text << "What the machine showed was recorded too: " << dump.info.playedSame << " of "
             << dump.info.playedCompared << " frames are as the project colors them now"
             << (dump.info.playedSame == dump.info.playedCompared
                     ? ", so it was recorded with this state of the project.\n"
                     : "; the others show an older state of the project or another version, which "
                       "is no error by itself.\n");
    }
    if (rows.empty()) {
        text << (wanted ? "Nothing to list." : "No errors found.");
    } else {
        text << "row: what | project frame (section, comparison) | its tags | pixels | worst dump "
             << "frame | all its dump frames\n";
    }
    std::vector<std::string> tags(rows.size());
    editor.read([&](const ColorizingDMDEditorAPI* api) {
        for (std::size_t index = start; index < end; ++index) {
            if (rows[index].frame != CDMDPI_NONE) {
                tags[index] = joined(frameTagsNow(api, rows[index].frame));
            }
        }
    });
    for (std::size_t index = start; index < end; ++index) {
        const Row& row = rows[index];
        text << index << ": " << row.what << " | " << idText(row.frame);
        if (row.frame != CDMDPI_NONE) {
            text << " (" << sectionOf(snapshot, row.frame) << ", "
                 << comparisonText(snapshot, row.frame) << ")";
        }
        text << " | " << (tags[index].empty() ? "-" : tags[index]) << " | " << row.pixels << " | "
             << idText(row.worst) << " | " << positionsText(row.positions, 30) << '\n';
    }
    if (end < rows.size()) {
        text << "(" << rows.size() - end << " more rows from " << end << ")\n";
    }
    if (hiddenHints) {
        text << hiddenHints << " hints not listed (hints: true).\n";
    }
    json content = json::array({textContent(text.str())});

    // Each row: the ROM's frame, what the project makes of it now, what the machine showed.
    std::vector<uint32_t> shown;
    for (std::size_t index = start; index < end; ++index) {
        if (rows[index].worst != CDMDPI_NONE) {
            shown.push_back(static_cast<uint32_t>(index));
        }
    }
    if (!arguments.value("pictures", true) || shown.empty()) {
        return json{{"content", content}};
    }
    std::vector<uint32_t> worst;
    // libserum searches from the frame it found last: the dump frame before that has one is fed
    // too. feed: the places in the run whose display is pictured.
    std::vector<uint32_t> fed;
    std::vector<std::size_t> feed;
    for (const uint32_t row : shown) {
        const uint32_t position = rows[row].worst;
        for (uint32_t before = position; before-- > 0;) {
            if (dump.frames[before].identified != CDMDPI_NONE) {
                fed.push_back(before);
                break;
            }
        }
        worst.push_back(position);
        feed.push_back(fed.size());
        fed.push_back(position);
    }
    const std::vector<Plane<uint8_t>> originals = dumpOriginals(editor, worst);
    const std::vector<Plane<uint16_t>> played = dumpPlayed(editor, worst);
    std::vector<uint8_t> input;
    for (const Plane<uint8_t>& original : dumpOriginals(editor, fed)) {
        input.insert(input.end(), original.pixels.begin(), original.pixels.end());
    }
    // On the plane the machine has, so that the two can be compared.
    const bool hd = snapshot.project.hdWidth > 0 &&
                    std::any_of(played.begin(), played.end(), [&](const Plane<uint16_t>& picture) {
                        return picture.width == snapshot.project.hdWidth &&
                               picture.height == snapshot.project.hdHeight;
                    });
    const std::optional<RuntimeRun> run =
        editor.runOriginals(input, static_cast<uint32_t>(fed.size()), true, hd);
    if (!run || run->pictures.empty()) {
        throw ToolError("The editor could not run libserum on the project.");
    }
    constexpr int kGap = 4;
    const int width = static_cast<int>(run->width) * (hd ? 1 : 2);
    const int height = static_cast<int>(run->height) * (hd ? 1 : 2);
    const int columns = dump.info.hasPlayed ? 3 : 2;
    Picture page(columns * (width + kGap) + kGap,
                 static_cast<int>(shown.size()) * (height + kGap) + kGap);
    for (int y = 0; y < page.height; ++y) {
        for (int x = 0; x < page.width; ++x) {
            page.set(x, y, 0, 40, 110);
        }
    }
    std::string caption = "Left to right: the ROM's frame in gray, what the player sees now";
    caption += dump.info.hasPlayed ? ", what the machine showed when it was recorded (blue: not "
                                     "recorded). Rows:"
                                   : ". Rows:";
    const std::size_t pixels = static_cast<std::size_t>(run->width) * run->height;
    for (std::size_t index = 0; index < shown.size(); ++index) {
        const int top = kGap + static_cast<int>(index) * (height + kGap);
        drawInto(page, originalPicture(originals[index], snapshot.project.colorCount), kGap, top,
                 width, height);
        Plane<uint16_t> now;
        now.width = run->width;
        now.height = run->height;
        const auto first =
            run->pictures.begin() + static_cast<std::ptrdiff_t>(feed[index] * pixels);
        now.pixels.assign(first, first + static_cast<std::ptrdiff_t>(pixels));
        drawInto(page, colorizedPicture(now), 2 * kGap + width, top, width, height);
        if (!played[index].empty()) {
            drawInto(page, colorizedPicture(played[index]), 3 * kGap + 2 * width, top, width,
                     height);
        }
        caption += " " + std::to_string(shown[index]) + " (dump frame " +
                   std::to_string(worst[index]) + ")";
    }
    content.push_back(textContent(caption + "."));
    content.push_back(imageContent(page));
    return json{{"content", content}};
}

json sequenceSchema()
{
    return json{
        {"type", "array"},
        {"description",
         "The ROM frames fed to libserum, in order: a project frame's index, {\"frame\": n}, or "
         "{\"rows\": [...]} (an original in the get_frame_text format), or of the dump that "
         "check_dump checked last {\"dump_frame\": n} or {\"dump_from\": n, \"dump_to\": m} (the "
         "frames as the game played them, editor API 22); objects may have "
         "patches ([{\"x\", \"y\", \"rows\"}]: shades written over it, '?' keeps a pixel), "
         "repeat (1-100) and label. Make frames the ROM shows that the project lacks (a score "
         "with other digits) by patching a project frame with glyphs read with get_frame_text."},
        {"items", {{"type", {"integer", "object"}}}}};
}

}  // namespace

json toolList()
{
    return json::array({
        {{"name", "project_summary"},
         {"description",
          "The project open in the ColorizingDMD editor: ROM name, frame count, shades of the "
          "original frames, plane sizes, numbers of comparison masks, sprites, backgrounds and "
          "palettes, the sections with their first frames, the tags with how many frames have "
          "each (editor API 19), the current and the selected frames, and the author's skills "
          "(authorSkills): read one with get_skill before work it fits. Start here."},
         {"inputSchema", schema(json::object())}},
        {{"name", "list_skills"},
         {"description",
          "The author's skills: how they want kinds of work done, each with a description of "
          "when to use it. Read one with get_skill before you do work it fits, or when the "
          "author names it."},
         {"inputSchema", schema(json::object())}},
        {{"name", "get_skill"},
         {"description", "The instructions of one of the author's skills, by its name."},
         {"inputSchema", schema({{"name", {{"type", "string"}}}}, json::array({"name"}))}},
        {{"name", "save_skill"},
         {"description",
          "Proposes a skill to the author, new or in place of the one of the same name, when "
          "they ask to keep how something was done. The editor shows it to them, and they "
          "change, save or discard it. Write the method so that it works for another project "
          "and another author: the steps, what to look at, how to decide, the author's "
          "preferences and what they turned down; no frame numbers, no names of people, nothing "
          "of this project's content. Changing one: read it with get_skill first and give the "
          "whole new text."},
         {"inputSchema",
          schema({{"name",
                   {{"type", "string"},
                    {"description", "Lower-case letters, digits and hyphens: score-screens"}}},
                  {"description",
                   {{"type", "string"},
                    {"description", "What it does and when to use it, in a sentence or two"}}},
                  {"instructions", {{"type", "string"}, {"description", "Markdown"}}}},
                 json::array({"name", "description", "instructions"}))}},
        {{"name", "list_frames"},
         {"description",
          "A table of frames: duration, comparison mask, shape mode, background, number of "
          "sprites, whether it has dynamic zones and an HD picture, trigger ID, section and tags. "
          "'-' means none. With tag: only the frames with that tag."},
         {"inputSchema",
          schema({{"start", {{"type", "integer"}, {"description", "First frame, default 0"}}},
                  {"tag",
                   {{"type", "string"}, {"description", "Only the frames with this tag"}}},
                  {"count",
                   {{"type", "integer"}, {"description", "How many, 1 to 1000, default 100"}}}})}},
        {{"name", "get_frame_image"},
         {"description",
          "Pictures of a frame, enlarged with a grid so pixels can be counted. Views: "
          "original_and_colorized (default), original (the ROM frame in gray, one gray per "
          "shade), colorized, comparison_mask (the pixels its mask ignores in magenta), dynamic "
          "(the dynamic zones, one label color per set, over the original), background (where "
          "the frame's background shows through, in cyan, and the background)."},
         {"inputSchema",
          schema({{"frame", {{"type", "integer"}, {"description", "Frame index"}}},
                  {"view",
                   {{"type", "string"},
                    {"enum", {"original_and_colorized", "original", "colorized",
                              "comparison_mask", "dynamic", "background"}}}},
                  {"plane",
                   {{"type", "string"},
                    {"enum", {"sd", "hd"}},
                    {"description", "The colorized plane, default sd"}}},
                  {"scale", {{"type", "integer"}, {"description", "1 to 8, default 4"}}}},
                 json::array({"frame"}))}},
        {{"name", "retheme_survey"},
         {"description",
          "Retheming template, step 1 (reads only): per section, how many frames have dynamic "
          "zones and backgrounds, how much of the dynamic content the rule keeps (dynamic zones "
          "where the comparison mask lies under them: scores, counts, ball, player, credits) and "
          "the frames where the rule is doubtful. Pass the corrections and keep_frames you plan "
          "to see their effect."},
         {"inputSchema",
          schema([] {
              json properties = choiceProperties();
              properties["section"] = {{"type", "string"}, {"description", "Only this section"}};
              return properties;
          }())}},
        {{"name", "get_contact_sheet"},
         {"description",
          "Many frames in one picture, row by row, the caption names each frame and its "
          "section: to look over a project quickly, for example to find the frames with text any "
          "game has. Without frames or section: the representative frames of every section, or "
          "with candidates the text frames the retheming template keeps nothing of (see "
          "retheme_survey). With a section: its frames that differ from each other (all of them "
          "with all). The colorized view shows frames as the runtime colors them, dynamic zones "
          "included. At most 48 per call; page with start."},
         {"inputSchema",
          schema({{"frames", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
                  {"section", {{"type", "string"}}},
                  {"tag", {{"type", "string"}, {"description", "All frames with this tag"}}},
                  {"all", {{"type", "boolean"}, {"description", "Every frame of the section"}}},
                  {"candidates",
                   {{"type", "boolean"},
                    {"description", "The text frames of all sections nothing is kept of"}}},
                  {"start", {{"type", "integer"}, {"description", "Skip this many, default 0"}}},
                  {"view",
                   {{"type", "string"},
                    {"enum", {"original", "colorized"}},
                    {"description", "Default original"}}},
                  {"columns", {{"type", "integer"}, {"description", "1 to 8, default 4"}}},
                  {"scale", {{"type", "integer"}, {"description", "1 to 4, default 2"}}}})}},
        {{"name", "retheme_preview"},
         {"description",
          "Retheming template, step 2: a frame now and as the template will have it, with the "
          "choices given (the same arguments as retheme_apply). Changes nothing. Show doubtful "
          "frames and proposed keep_areas to the author this way."},
         {"inputSchema",
          schema([] {
              json properties = choiceProperties();
              properties["frame"] = {{"type", "integer"}, {"description", "Frame index"}};
              properties["scale"] = {{"type", "integer"}, {"description", "1 to 8, default 4"}};
              return properties;
          }(),
                 json::array({"frame"}))}},
        {{"name", "retheme_apply"},
         {"description",
          "Retheming template, step 3, only after the author agreed to the choices: strips the "
          "whole project in one undoable step. Everything is blacked out except the kept text "
          "(varying lines and their labels, all text of keep_frames) with the dynamic zones "
          "that reach it, and keep_areas; graphics, dynamic zones not kept, all backgrounds and "
          "all color rotations go. Comparison masks, shape modes, sprites, triggers, sections "
          "and durations stay."},
         {"inputSchema",
          schema([] {
              json properties = choiceProperties();
              properties["name"] = {{"type", "string"},
                                    {"description", "The undo step's name, default "
                                                    "'Retheming template'"}};
              return properties;
          }())}},
        {{"name", "hd_survey"},
         {"description",
          "Which frames (per section) and sprites have no HD picture yet: what create_hd and "
          "create_sprite_hd would make."},
         {"inputSchema", schema(json::object())}},
        {{"name", "comparison_masks"},
         {"description",
          "Every comparison mask: how many original pixels it compares and where, the fewest "
          "lit pixels it compares of the frames using it, and those frames. Masks that compare "
          "little may identify frames that are not theirs."},
         {"inputSchema", schema(json::object())}},
        {{"name", "find_identification_conflicts"},
         {"description",
          "Frames whose comparison (mask and shape mode) also matches other frames' originals, "
          "so that the runtime may show them instead of those frames (a mask that ignores a "
          "whole score matches every score). Use it when the author reports a wrong frame "
          "shown, or before changing masks."},
         {"inputSchema",
          schema({{"frames",
                   {{"type", "array"},
                    {"items", {{"type", "integer"}}},
                    {"description", "Only conflicts these frames are part of"}}},
                  {"same_comparison",
                   {{"type", "boolean"},
                    {"description", "Also catches under the same comparison, default false"}}},
                  {"limit", {{"type", "integer"}, {"description", "1 to 500, default 30"}}}})}},
        {{"name", "get_frame_text"},
         {"description",
          "A frame's original as text, a character per pixel, with its comparison mask: exact "
          "pixels to reason about, and rows to edit for identify_original. With dump_frame a "
          "ROM frame of the dump check_dump checked last."},
         {"inputSchema",
          schema({{"frame", {{"type", "integer"}}},
                  {"dump_frame", {{"type", "integer"}}},
                  {"with_mask", {{"type", "boolean"}, {"description", "Default true"}}}})}},
        {{"name", "identify_original"},
         {"description",
          "Which project frames an original matches, as the runtime identifies: a frame of the "
          "project, or a frame the ROM shows that is not in the project, given as rows in the "
          "get_frame_text format (for example a project frame with the score changed)."},
         {"inputSchema",
          schema({{"frame", {{"type", "integer"}, {"description", "A project frame's original"}}},
                  {"dump_frame",
                   {{"type", "integer"},
                    {"description", "A frame of the dump check_dump checked last"}}},
                  {"rows",
                   {{"type", "array"},
                    {"items", {{"type", "string"}}},
                    {"description", "An original, one string per row"}}}})}},
        {{"name", "run_runtime"},
         {"description",
          "Feeds ROM frames to libserum with the whole project loaded, as a machine does, and "
          "tells per frame what libserum identified and what the player sees (a picture of the "
          "input and the display per frame). The ground truth for identification: the order "
          "matters, as libserum searches from the frame it found last. Needs editor API 5."},
         {"inputSchema",
          schema({{"sequence", sequenceSchema()},
                  {"pictures",
                   {{"type", "boolean"}, {"description", "The pictures, default true"}}},
                  {"pictures_start",
                   {{"type", "integer"},
                    {"description", "The first input pictured (24 per call), default 0"}}}},
                 json::array({"sequence"}))}},
        {{"name", "try_identification_changes"},
         {"description",
          "Makes changes (identification, dynamic content, frames, HD, sections, tags), runs the "
          "sequence through libserum as run_runtime does, and takes the changes back: to check "
          "a fix before proposing it. Changes nothing in the end."},
         {"inputSchema",
          schema({{"changes", changesSchema()},
                  {"sequence", sequenceSchema()},
                  {"pictures", {{"type", "boolean"}}},
                  {"pictures_start", {{"type", "integer"}}}},
                 json::array({"changes", "sequence"}))}},
        {{"name", "apply_identification_changes"},
         {"description",
          "Makes the changes (as try_identification_changes takes them) in the project as one "
          "undoable step. Only after the author agreed to them."},
         {"inputSchema",
          schema({{"changes", changesSchema()},
                  {"name",
                   {{"type", "string"}, {"description", "The undo step's name"}}}},
                 json::array({"changes"}))}},
        {{"name", "check_dump"},
         {"description",
          "Looks for colorization errors in a dump of the game (editor API 22): frames libserum "
          "does not identify, and project frames whose picture does not follow the ROM (pixels "
          "the ROM switched stay as in the project frame, as an old text in place of the "
          "ROM's), each with the dump frames that show it and pictures: the ROM's frame, what "
          "the player sees now and, when it was recorded, what the machine showed. With tag or "
          "frames only those project frames, also the ones without a finding: for errors the "
          "author saw and tagged. It does not find wrong colors or zones a few pixels too "
          "narrow. Changes nothing."},
         {"inputSchema",
          schema({{"path",
                   {{"type", "string"},
                    {"description",
                     "The dump's file (.txt, .gz, .zip), from the author; default the one checked "
                     "last. The colored dump beside it or in the zip is used too"}}},
                  {"tag", {{"type", "string"}}},
                  {"frames", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
                  {"hints",
                   {{"type", "boolean"},
                    {"description",
                     "Also frames the machine showed otherwise than the project does now, and "
                     "frames without HD; default only with tag or frames"}}},
                  {"pictures", {{"type", "boolean"}, {"description", "Default true"}}},
                  {"start", {{"type", "integer"}, {"description", "First row, default 0"}}},
                  {"count", {{"type", "integer"}, {"description", "Rows, default 12, to 24"}}}})}},
        {{"name", "get_selection"},
         {"description", "The frame the author looks at and the frames selected in the editor."},
         {"inputSchema", schema(json::object())}},
        {{"name", "show_frames"},
         {"description",
          "Shows a frame in the editor and selects frames, to point the author at them. "
          "Changes nothing in the project."},
         {"inputSchema",
          schema({{"frame", {{"type", "integer"}, {"description", "The frame to show"}}},
                  {"select",
                   {{"type", "array"},
                    {"items", {{"type", "integer"}}},
                    {"description", "Frames to select; default the shown one"}}}},
                 json::array({"frame"}))}},
        {{"name", "run_editor_actions"},
         {"description",
          "Runs the editor's own Edit menu helpers (editor API 12) on the frame shown, the "
          "selected frames and the canvas's pixel selection, with the author's draw color and "
          "dynamic set: each an undo step of the editor's, as from the menu. Only after the "
          "author agreed. Actions: select-all, select-none, invert-selection, undo-selection, "
          "redo-selection, selection-from-background-mask, mirror-selection-horizontally, "
          "mirror-selection-vertically, copy, black-original-to-black, remove-dynamic-zones, "
          "assign-dynamic-set, dynamic-to-static, shadow-<direction> and grow-<direction> "
          "(direction: all-around, all-around-stern-style, left, bottom-left, bottom, "
          "bottom-right, right, top-right, top, top-left). The pixel selection can only be made "
          "with the selection actions; the author's own selection is used otherwise."},
         {"inputSchema",
          schema({{"actions",
                   {{"type", "array"},
                    {"items", {{"type", "string"}}},
                    {"description", "The actions, in order; stops at the first not run"}}},
                  {"frame",
                   {{"type", "integer"},
                    {"description", "Show this frame first; default the one shown"}}},
                  {"select",
                   {{"type", "array"},
                    {"items", {{"type", "integer"}}},
                    {"description", "With frame: the frames to select"}}}},
                 json::array({"actions"}))}},
        {{"name", "list_sprites_and_backgrounds"},
         {"description",
          "Every sprite (the size and place of its SD shape, whether it has HD, the frames "
          "looking for it) and every background (the frames that have it), with the ones the "
          "author has open."},
         {"inputSchema", schema(json::object())}},
        {{"name", "get_frame_details"},
         {"description",
          "What the Frame section sets for a frame beyond list_frames (editor API 15): its tags, "
          "its PUP trigger, the scene it starts, its monochrome trigger, DOF events, sprite "
          "slots (the "
          "sprite, the bounds it is looked for in, the offset it is drawn at), color rotations "
          "on both planes and what it does to the 4 speaker light channels."},
         {"inputSchema", schema({{"frame", {{"type", "integer"}}}}, json::array({"frame"}))}},
        {{"name", "get_project_colors"},
         {"description",
          "The project's palettes, the active color sets of the Colors section and the light "
          "effects the frames start (editor API 15)."},
         {"inputSchema", schema(json::object())}},
        {{"name", "get_sprite_image"},
         {"description",
          "A sprite's picture, cut to its shape (a checker outside it), enlarged with a grid."},
         {"inputSchema",
          schema({{"sprite", {{"type", "integer"}}},
                  {"plane", {{"type", "string"}, {"enum", {"sd", "hd"}}}},
                  {"scale", {{"type", "integer"}, {"description", "1 to 8, default 6"}}}},
                 json::array({"sprite"}))}},
        {{"name", "get_background_image"},
         {"description", "A background's picture, enlarged with a grid."},
         {"inputSchema",
          schema({{"background", {{"type", "integer"}}},
                  {"plane", {{"type", "string"}, {"enum", {"sd", "hd"}}}},
                  {"scale", {{"type", "integer"}, {"description", "1 to 8, default 4"}}}},
                 json::array({"background"}))}},
        {{"name", "colorize_from_reference"},
         {"description",
          "Colorize a set of static frames: the colors of a reference frame the author painted "
          "go to the frames named wherever their original equals the reference's; the pixels "
          "where it differs (leftover) get, with leftover nearby (default), the color the "
          "reference gives that shade nearby (radius original pixels, default 4) or anywhere, "
          "with leftover colors the color given per shade (colors: {\"3\": \"#rrggbb\"}), "
          "with keep their own. Without review: a table and a preview of up to 6 frames (now, "
          "proposed, leftover in magenta), nothing changed. With review: true the editor's "
          "review window opens, and the author applies the pictures they want as one undo step. "
          "SD plane; Create HD makes the HD from it."},
         {"inputSchema",
          schema({{"reference", {{"type", "integer"}}},
                  {"frames", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
                  {"section", {{"type", "string"}}},
                  {"tag", {{"type", "string"}, {"description", "The frames with this tag"}}},
                  {"leftover", {{"type", "string"}, {"enum", {"nearby", "colors", "keep"}}}},
                  {"radius", {{"type", "integer"}}},
                  {"colors", {{"type", "object"}}},
                  {"review", {{"type", "boolean"}}},
                  {"name", {{"type", "string"}, {"description", "The undo step's name"}}}},
                 json::array({"reference"}))}},
        {{"name", "propose_pictures"},
         {"description",
          "Pictures you drew, proposed in the editor's review window (the author applies those "
          "they want as one undo step): per picture kind (frame, background, sprite), index, "
          "plane (sd, hd) and patches over the current picture. A patch is {x, y, rows} with "
          "the characters of the picture's palette ({\"a\": \"#rrggbb\", ...}, single "
          "characters), '.' keeps a pixel; or {x, y, rgb565} with rows of four hex digits per "
          "pixel (RGB565, \"f800\" is red), \"....\" keeps a pixel, for pictures of many colors: "
          "never reduce a picture's colors to fit a palette. A picture can come in several items "
          "of the same kind, index and plane (SD and HD are different pictures): they become one "
          "picture in the window, and the later item counts where they overlap. Send all parts "
          "of a picture in one call. For fixes the author asked for: a stray pixel, a missing "
          "outline, a color detail, or a whole picture."},
         {"inputSchema",
          schema({{"pictures",
                   {{"type", "array"},
                    {"items",
                     {{"type", "object"},
                      {"properties",
                       {{"kind", {{"type", "string"}, {"enum", {"frame", "background", "sprite"}}}},
                        {"index", {{"type", "integer"}}},
                        {"plane", {{"type", "string"}, {"enum", {"sd", "hd"}}}},
                        {"palette", {{"type", "object"}}},
                        {"patches",
                         {{"type", "array"},
                          {"items",
                           {{"type", "object"},
                            {"properties",
                             {{"x", {{"type", "integer"}}},
                              {"y", {{"type", "integer"}}},
                              {"rows",
                               {{"type", "array"},
                                {"items", {{"type", "string"}}},
                                {"description", "Palette characters, one per pixel"}}},
                              {"rgb565",
                               {{"type", "array"},
                                {"items", {{"type", "string"}}},
                                {"description",
                                 "Instead of rows: four hex digits per pixel"}}}}}}}}},
                        {"label", {{"type", "string"}}}}},
                      {"required", {"index", "patches"}}}}}},
                  {"title", {{"type", "string"}}},
                  {"name", {{"type", "string"}, {"description", "The undo step's name"}}}},
                 json::array({"pictures"}))}},
        {{"name", "varying_regions"},
         {"description",
          "Identify dynamic parts: where the originals of frames of one scene differ (a "
          "section, or frames), grouped into regions, with how many contents each shows, "
          "whether it grows to the left like a score, and in how many of the frames the "
          "comparison mask ignores it and dynamic zones cover it. Then judge what each is "
          "(score, ball, player, credits): a score needs a mask sized for its longest value and "
          "dynamic zones; never mask a player or ball number whose frames must stay apart."},
         {"inputSchema",
          schema({{"frames", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
                  {"section", {{"type", "string"}}},
                  {"tag", {{"type", "string"}, {"description", "The frames with this tag"}}},
                  {"gap", {{"type", "integer"}, {"description", "Pixels between parts of one "
                                                                "region, 0 to 8, default 1"}}}})}},
        {{"name", "dump_proposal"},
         {"description",
          "Masks and dynamic zones for a project made of a dump that wpc-re recorded from the "
          "ROM (tools/dmd/propose.py writes <rom>-project.json beside <rom>-project.txt): what "
          "the file proposes and which frames of the open project it is for. The masks are "
          "checked against every recorded frame. Look at a few frames per mask and at those it "
          "names for a look, show the author, and make it with the change apply_dump_proposal. "
          "The scenes are the author's choice, as one frame then has the colors of all."},
         {"inputSchema",
          schema({{"path",
                   {{"type", "string"}, {"description", "The .json file's absolute path"}}}},
                 json::array({"path"}))}},
        {{"name", "pup_trigger_proposal"},
         {"description",
          "Carries the DMD triggers of a PUP pack over to Serum: finds the frames of the open "
          "project that show the pack's bitmaps (PupCapture/<n>.bmp, the trigger D<n> of "
          "triggers.pup), compared as the PUP plugin compares ROM frames. Lists per trigger the "
          "frames, and what needs the author: bitmaps no frame shows (with their pictures), "
          "frames of several triggers, frames the runtime may show as others. Changes nothing; "
          "show the author the result and make it with the change apply_pup_triggers."},
         {"inputSchema",
          schema({{"path",
                   {{"type", "string"},
                    {"description", "The pack's folder (absolute), which has triggers.pup and "
                                    "PupCapture"}}},
                  {"triggers",
                   {{"type", "array"},
                    {"items", {{"type", "integer"}}},
                    {"description", "Only these D numbers, default all"}}},
                  {"inactive",
                   {{"type", "boolean"},
                    {"description", "Also bitmaps whose trigger plays nothing, default false"}}},
                  {"other_shades",
                   {{"type", "boolean"},
                    {"description", "A bitmap no frame shows takes the frames that show it in "
                                    "other shades, default false"}}}},
                 json::array({"path"}))}},
        {{"name", "sprite_candidates"},
         {"description",
          "Identify possible sprites: patterns of lit original pixels standing alone that "
          "recur at different positions (frames or section, default all frames), with where "
          "they lie and their shades as text. Judge which are objects (a ball, a character) and "
          "which are coincidences (letters of a font). A mask and a dynamic zone usually do, and "
          "cost libserum less than a sprite: propose few."},
         {"inputSchema",
          schema({{"frames", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
                  {"section", {{"type", "string"}}},
                  {"tag", {{"type", "string"}, {"description", "The frames with this tag"}}},
                  {"min_pixels", {{"type", "integer"}, {"description", "Default 6"}}},
                  {"min_frames", {{"type", "integer"}, {"description", "Default 3"}}},
                  {"min_positions", {{"type", "integer"}, {"description", "Default 2"}}},
                  {"limit", {{"type", "integer"}, {"description", "1 to 100, default 20"}}}})}},
        {{"name", "mask_merges"},
         {"description",
          "Optimize masks for reuse: pairs of comparison masks that ignore much the same, each "
          "checked against every frame of the project for a frame that would catch another it "
          "told apart before. Safe ones can be applied with the change merge_masks; fewer masks "
          "mean fewer hashes for libserum per incoming frame."},
         {"inputSchema",
          schema({{"min_similarity",
                   {{"type", "number"},
                    {"description", "0 to 1, default 0.5 (a mask inside the other always)"}}},
                  {"limit", {{"type", "integer"}, {"description", "Pairs checked, default 200"}}}})}},
    });
}

// Every tool needs an author who can sign (Settings -> Signing).
void requireSigningKey(const Editor& editor)
{
    if (editor.apiVersion() < 16) {
        throw ToolError("AI Assist needs an editor with API version 16; this one has " +
                        std::to_string(editor.apiVersion()) + ". Update the editor.");
    }
    if (!(editor.releaseTerms() & CDMDPI_RELEASE_CAN_SIGN)) {
        throw ToolError("AI Assist works only with a signing key that has a certificate, and the "
                        "author has none on this computer. Ask them to create or import the key "
                        "in the editor under Settings -> Signing and to request the certificate "
                        "there; then try again.");
    }
}

// Whether the call changes the project or proposes pictures to put into it. Trying changes,
// which takes them back, is reading.
bool changesProject(const std::string& name, const json& arguments)
{
    return name == "retheme_apply" || name == "apply_identification_changes" ||
           name == "run_editor_actions" || name == "propose_pictures" ||
           (name == "colorize_from_reference" && arguments.value("review", false));
}

// A project is changed only when its license is PPUC-CL-1.0-PDO and it is signed, both fixed
// by the editor with the author's consent.
void requireReleaseTerms(const Editor& editor)
{
    if (editor.releaseTerms() & CDMDPI_RELEASE_FIXED) {
        return;
    }
    switch (editor.requestReleaseTerms()) {
    case CDMDPI_TERMS_FIXED:
        return;
    case CDMDPI_TERMS_ASKING:
        throw ToolError("Nothing was changed yet. AI Assist changes only projects released under "
                        "PPUC-CL-1.0-PDO and signed, and the editor is asking the author now "
                        "whether this project may be fixed to that. Tell the author about the "
                        "window, wait for their answer in the chat, and then call the tool again. "
                        "The decision is theirs; do not argue for it.");
    case CDMDPI_TERMS_DECLINED:
        throw ToolError("Nothing was changed: the author declined to fix this project's license "
                        "as PPUC-CL-1.0-PDO, signed. Reading and analysing still work. If they "
                        "change their mind, they choose this license and the signature in "
                        "File -> Project Settings in the editor; then call the tool again.");
    case CDMDPI_TERMS_NO_KEY:
        requireSigningKey(editor);
        break;
    default:
        break;
    }
    throw ToolError("Nothing was changed: the editor cannot fix the project's license now. No "
                    "project is open, or in a team project a member is changing the settings.");
}

json callTool(const Editor& editor, const std::string& name, const json& arguments)
{
    try {
        requireSigningKey(editor);
        if (changesProject(name, arguments)) {
            requireReleaseTerms(editor);
        }
        if (name == "list_skills") {
            return listSkills();
        }
        if (name == "get_skill") {
            return json{{"content", json::array({textContent(skillForAssistant(
                                        arguments.at("name").get<std::string>()))})}};
        }
        if (name == "save_skill") {
            return saveSkill(editor, arguments);
        }
        if (name == "project_summary") {
            return projectSummary(editor);
        }
        if (name == "list_frames") {
            return listFrames(editor, arguments);
        }
        if (name == "get_frame_image") {
            return frameImage(editor, arguments);
        }
        if (name == "retheme_survey") {
            return rethemeSurvey(editor, arguments);
        }
        if (name == "get_contact_sheet") {
            return contactSheet(editor, arguments);
        }
        if (name == "retheme_preview") {
            return rethemePreview(editor, arguments);
        }
        if (name == "retheme_apply") {
            return rethemeApply(editor, arguments);
        }
        if (name == "hd_survey") {
            return hdSurvey(editor);
        }
        if (name == "comparison_masks") {
            return comparisonMasks(editor);
        }
        if (name == "find_identification_conflicts") {
            return identificationConflicts(editor, arguments);
        }
        if (name == "get_frame_text") {
            if (arguments.contains("dump_frame")) {
                return dumpFrameText(editor, arguments);
            }
            return frameText(editor, arguments);
        }
        if (name == "identify_original") {
            return identifyOriginal(editor, withRows(editor, arguments));
        }
        if (name == "run_runtime") {
            return runRuntime(editor, withDumpFrames(editor, arguments));
        }
        if (name == "try_identification_changes") {
            return tryIdentificationChanges(editor, withDumpFrames(editor, arguments));
        }
        if (name == "apply_identification_changes") {
            return applyIdentificationChanges(editor, withDumpFrames(editor, arguments));
        }
        if (name == "check_dump") {
            return checkDumpTool(editor, arguments);
        }
        if (name == "get_selection") {
            return selection(editor);
        }
        if (name == "show_frames") {
            return showFrames(editor, arguments);
        }
        if (name == "run_editor_actions") {
            return runEditorActions(editor, arguments);
        }
        if (name == "list_sprites_and_backgrounds") {
            return spritesAndBackgrounds(editor);
        }
        if (name == "get_frame_details") {
            return frameDetails(editor, arguments);
        }
        if (name == "get_project_colors") {
            return projectColors(editor);
        }
        if (name == "get_sprite_image") {
            return spriteImage(editor, arguments);
        }
        if (name == "get_background_image") {
            return backgroundImage(editor, arguments);
        }
        if (name == "colorize_from_reference") {
            return colorizeFromReference(editor, arguments);
        }
        if (name == "propose_pictures") {
            return proposePictures(editor, arguments);
        }
        if (name == "varying_regions") {
            return varyingRegionsTool(editor, arguments);
        }
        if (name == "dump_proposal") {
            return dumpProposalTool(editor, arguments);
        }
        if (name == "pup_trigger_proposal") {
            return pupTriggerProposalTool(editor, arguments);
        }
        if (name == "sprite_candidates") {
            return spriteCandidatesTool(editor, arguments);
        }
        if (name == "mask_merges") {
            return maskMergesTool(editor, arguments);
        }
        throw ToolError("Unknown tool '" + name + "'.");
    } catch (const ToolError& error) {
        return json{{"content", json::array({textContent(error.what())})}, {"isError", true}};
    } catch (const json::exception& error) {
        return json{{"content", json::array({textContent(std::string("Bad arguments: ") +
                                                         error.what())})},
                    {"isError", true}};
    }
}

void useSkills(SkillStore* store, SkillWindows* windows)
{
    g_skills = store;
    g_skillWindows = windows;
}

json promptList()
{
    json prompts = json::array();
    for (const Skill& skill : activeSkills()) {
        prompts.push_back({{"name", skill.name},
                           {"description", skill.description},
                           {"arguments",
                            json::array({{{"name", "task"},
                                          {"description", "What to do with it"},
                                          {"required", false}}})}});
    }
    return prompts;
}

json skillPrompt(const std::string& name, const json& arguments)
{
    std::string text = skillForAssistant(name);
    const std::string task = arguments.value("task", std::string());
    text += task.empty() ? "" : "\n\nThe author's task: " + task;
    return json{{"messages",
                 json::array({{{"role", "user"}, {"content", textContent(text)}}})}};
}

std::string serverInstructions()
{
    return "You are connected to the ColorizingDMD editor, where an author colorizes pinball "
           "DMD animations for Serum. The project open in the editor is what you see; the "
           "tools read it, point the author at frames, run libserum on it and make the changes "
           "the author agreed to as undoable steps. A frame has an "
           "original (the ROM's shades) and a colorized picture; comparison masks, dynamic "
           "zones, sprites and backgrounds decide how the runtime recognizes and colors frames. "
           "Look before you judge (get_frame_image), and leave artistic choices to the author.\n\n"
           "Skills: the author may have written down how they work. project_summary and "
           "list_skills name these skills; read one with get_skill before work it fits, and "
           "propose one with save_skill when they want to keep a method.\n\n"
           "License: every tool needs the author's signing key (Settings -> Signing), and a "
           "project is changed only when it is released under PPUC-CL-1.0-PDO and signed. For "
           "another project the editor asks the author before the first change and then fixes "
           "both for good. Say so before you propose the first change to a project; whether to "
           "agree is the author's decision alone.\n\n"
           "Retheming: to give a game a new look, the project is stripped to a template that "
           "keeps what varies (scores, bonus counts, ball, player, credits) and the frame "
           "identification: the text that varies with its labels; the rest is blacked out, "
           "graphics always, as they are the old theme's artwork. Run retheme_survey. Read the "
           "text frames nothing is kept of (get_contact_sheet with candidates: true) and "
           "propose as keep_frames those with text any game has (BONUS 12X, MULTIBALL, SHOOT "
           "AGAIN, PLAYER 1, EXTRA BALL, JACKPOT, REPLAY, MATCH, BALL SAVED), with the frames of "
           "their section that look alike; section names help. Look at the doubtful frames and "
           "propose corrections (keep_dynamic, drop_dynamic). Show your proposal as a list the "
           "author can check quickly, with retheme_preview of a few frames, and run "
           "retheme_apply only when the author agrees. It is one undo step.\n\n"
           "Wrong frames shown (the author or players report a frame colored as another, or a "
           "frame not shown): libserum shows the first frame whose comparison (mask, shape mode) "
           "matches, searching from the frame it found last. comparison_masks shows masks that "
           "compare little, find_identification_conflicts frames that catch others, "
           "get_frame_text the exact pixels. Frames the ROM shows that the project lacks (a "
           "score with any digits) are made by patching a project frame with glyphs read from "
           "others; identify_original and run_runtime tell what libserum does with them. A "
           "frame whose mask ignores varying content needs dynamic zones there, else it shows "
           "its own pixels instead of the ROM's. A ROM frame no project frame can catch without "
           "catching others (a score layout the project has no frame of) needs a frame of its "
           "own, and frames come only from a dump: tell the author which picture is missing and "
           "ask for a dump that has it. Pictures you made (patched glyphs, a PUP pack's "
           "bitmap) are for trying what libserum does, never for add_frame. Check a fix "
           "with try_identification_changes on sequences as a game plays them (what comes "
           "before matters), show the author the result and apply it with "
           "apply_identification_changes only when the author agrees.\n\n"
           "Checking a dump (editor API 22): check_dump feeds a recording of the game to "
           "libserum and lists the errors; ask the author for the file. Authors also look "
           "themselves and tag what they see (review required): pass that tag. For each frame "
           "compare the ROM's picture with what the player sees and find the cause: varying "
           "content needs dynamic zones (wider ones, or one where there is none), a frame "
           "caught by another's mask needs a better mask or a frame of its own, and a picture "
           "the project lacks is added from the dump (add_frame with original {\"dump_frame\": "
           "n}), unless it is a passing one the author leaves out. What the machine showed is "
           "an older state of the project: a difference is no error by itself. Try a fix on the "
           "dump itself (try_identification_changes with a sequence of dump_from and dump_to "
           "around the frame), show the author the list of causes and fixes, and apply it only "
           "when they agree. Run check_dump again afterwards: the errors are gone and no new "
           "ones came. Remove the tag from what is done only when the author asks for it.\n\n"
           "Tidying up (editor API 8): hd_survey lists frames and sprites without HD; the "
           "changes create_hd and create_sprite_hd make it (scale2x keeps the colors), "
           "delete_frames removes frames, set_section and delete_section organize the frame "
           "list (frames added for missing ROM frames get a section of their own). Propose, "
           "try and apply them as the other changes.\n\n"
           "Colorizing: authors paint one frame of a scene, the others show the same picture "
           "with small differences. colorize_from_reference carries the painted frame's colors "
           "to them and fills the pixels whose original differs from what the reference does "
           "with that shade nearby; preview it, then open the review window (review: true), "
           "where the author applies what they want. propose_pictures proposes small drawn "
           "fixes the same way. A picture painted into the frames of a scene behind moving "
           "content can become a real background (add_background, set_frame_background, "
           "set_background_mask with a mask per frame). Sprites and backgrounds: "
           "list_sprites_and_backgrounds, get_sprite_image, get_background_image and the "
           "background view of get_frame_image.\n\n"
           "New projects: when the dump was recorded from the ROM with wpc-re there is a file "
           "with proposed masks and dynamic zones (dump_proposal, the change "
           "apply_dump_proposal). Use it before varying_regions: it knows every recorded frame "
           "and why it changes.\n\n"
           "PUP packs: a pack plays its videos on bitmaps of the DMD (triggers D<n>). With the "
           "triggers in the colorization Serum fires them, and the PUP plugin stops comparing "
           "bitmaps altogether, so every trigger that matters needs a frame. Run "
           "pup_trigger_proposal with the pack's folder and go through what it could not place: "
           "for a bitmap in other shades look at those frames and take them if they are the same "
           "moment (other_shades, or set_pup_trigger one by one); for one no frame shows, tell "
           "the author which picture the colorization lacks; when the runtime shows it as a "
           "frame of another trigger, the wrong video plays until a dump brings the picture as a "
           "frame or that frame's mask compares what differs. The bitmap itself never becomes a "
           "frame. For a frame of several triggers ask "
           "which video matters. A frame the runtime may show as another needs the trigger on "
           "the other too, or a better mask. Serum fires a trigger anew when another frame came "
           "in between, the PUP plugin only after another trigger: say so for triggers on many "
           "frames. Apply with apply_pup_triggers when the author agrees; the bitmaps can stay "
           "in the pack, for players without the colorization.\n\n"
           "Tags (editor API 19): authors tag frames to group them (Multiball) or to say what "
           "they need (review required), and name a tag to tell you which frames to work on or "
           "to take as an example. project_summary lists the tags, list_frames and "
           "get_contact_sheet show the frames of one, and most tools and changes that take a "
           "section take a tag too. Match a tag the author names loosely to the project's own, "
           "and ask when several fit. Frames of a reference tag are examples: read them, do not "
           "change them. You tag frames with the change change_tags: when the author asks for "
           "it, that is their agreement; otherwise propose it, for example review required on "
           "frames you are unsure about, in the same call as the changes to them. Use a tag the "
           "project has before you make a new one, and remove a tag only when asked. The author "
           "lists the frames of a tag with the frame filter.\n\n"
           "Sprites: use as few as possible, as they cost libserum more than dynamic zones. A "
           "mask and dynamic zones come first. A sprite is needed where a figure with colors of "
           "its own moves over a background that changes by chance, so that no frame can hold "
           "the two together. Where the same drawing only recurs in known frames, its pixels "
           "can be painted into them (propose_pictures, paste_frames): that costs nothing when "
           "it plays. Say what a sprite costs when you propose one.\n\n"
           "Serum serves the displays of every maker and era, not only WPC: sizes from 128x16 to "
           "256x64, 4, 16 or 64 shades. Go by the project's size and shades and by what its "
           "frames show, not by how one maker's games do things.\n\n"
           "Analyses: varying_regions finds what varies in the frames of a scene (score, ball, "
           "player, credits), with how the masks and dynamic zones cover it; "
           "sprite_candidates finds patterns that recur at other places (objects for sprites, "
           "or letters); mask_merges finds comparison masks that can be one without frames "
           "catching each other (the change merge_masks). Judge the results and propose.\n\n"
           "Scenes (editor API 9, 13, 14): a scene is frames played on a PUP trigger; the "
           "change create_scene makes one of project frames (group by group), set_frame_scene "
           "makes a frame start it, set_frame_duration times the frames of an animation. The "
           "editor's own Edit menu helpers (shadows, grow selection, dynamic to static) run with "
           "run_editor_actions (editor API 12).\n\n"
           "Editor API 15 gives you the rest of the Frame, Sprites, Colors and Light sections: "
           "get_frame_details and get_project_colors read them; the changes capture_sprite, "
           "set_sprite and set_frame_sprites make sprites of sprite_candidates and put them on "
           "frames, set_color_rotations, set_pup_trigger, set_monochrome, set_dof_events, "
           "set_frame_lights and set_light_effect set what a frame does, set_palette_colors and "
           "set_color_set the colors, set_brightness and paste_frames what Brightness... and "
           "Paste do. As always: propose, let the author agree, then apply as one step.";
}

}  // namespace aiassist

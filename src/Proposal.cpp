#include "Proposal.h"

#include <algorithm>
#include <stdexcept>

#include "nlohmann/json.hpp"

namespace aiassist {

namespace {

using nlohmann::json;

uint64_t hashFrom(const std::string& text)
{
    std::size_t end = 0;
    const uint64_t value = std::stoull(text, &end, 16);
    if (end != text.size()) {
        throw std::invalid_argument("a frame's hash");
    }
    return value;
}

// '#' is in the plane.
std::vector<uint8_t> planeFrom(const json& rows, uint32_t width, uint32_t height)
{
    if (rows.size() != height) {
        throw std::invalid_argument("a mask's height");
    }
    std::vector<uint8_t> plane;
    plane.reserve(static_cast<std::size_t>(width) * height);
    for (const json& value : rows) {
        const std::string& row = value.get_ref<const std::string&>();
        if (row.size() != width) {
            throw std::invalid_argument("a mask's width");
        }
        for (char c : row) {
            plane.push_back(c == '#' ? 1 : 0);
        }
    }
    return plane;
}

ProposedFrame frameFrom(const json& value, const DumpProposal& proposal)
{
    ProposedFrame frame;
    if (!value.at("mask").is_null()) {
        frame.mask = value["mask"].get<uint32_t>();
        if (*frame.mask >= proposal.masks.size()) {
            throw std::invalid_argument("a frame's mask");
        }
    }
    for (const json& zone : value.at("zones")) {
        ProposedZone one{zone.at("cause").get<std::string>(), zone.at("area").get<uint32_t>()};
        if (one.area >= proposal.areas.size() || frame.zones.size() >= CDMDPI_DYNAMIC_SETS) {
            throw std::invalid_argument("a frame's zones");
        }
        frame.zones.push_back(std::move(one));
    }
    if (!value.at("effect").is_null()) {
        frame.effect = value["effect"].get<uint32_t>();
    }
    frame.recorded = value.at("frames").get<uint32_t>();
    frame.check = value.value("check", false);
    frame.open = value.value("open", false);
    frame.shape = proposal.byScene && value.at("shape").get<bool>();
    return frame;
}

ProposedScene sceneFrom(const json& value, const DumpProposal& proposal)
{
    ProposedScene scene;
    scene.effect = value.at("effect").get<uint32_t>();
    scene.of = value.at("of").get<uint32_t>();
    if (value.contains("mask")) {
        scene.mask = planeFrom(value["mask"], proposal.width, proposal.height);
        for (const json& original : value.at("originals")) {
            scene.originals.push_back(hashFrom(original.get<std::string>()));
        }
    }
    for (const json& figure : value.at("figures")) {
        scene.figures.push_back({figure.at("rows").get<std::vector<std::string>>(),
                                 figure.at("places").get<uint32_t>(),
                                 figure.at("frames").get<uint32_t>()});
    }
    return scene;
}

}  // namespace

uint64_t originalHash(const Plane<uint8_t>& original)
{
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (uint8_t shade : original.pixels) {
        hash = (hash ^ shade) * 0x100000001b3ULL;
    }
    return hash;
}

std::optional<DumpProposal> parseProposal(const std::string& text, std::string& error)
{
    try {
        const json file = json::parse(text);
        const int version = file.at("version").get<int>();
        if (version != 1 && version != 2) {
            error = "The proposal is of a version this plugin does not read.";
            return std::nullopt;
        }
        DumpProposal proposal;
        proposal.byScene = version == 2;
        proposal.game = file.at("game").get<std::string>();
        proposal.width = file.at("width").get<uint32_t>();
        proposal.height = file.at("height").get<uint32_t>();
        if (proposal.width == 0 || proposal.width > 256 || proposal.height == 0 ||
            proposal.height > 64) {
            throw std::invalid_argument("the frames' size");
        }
        for (const json& rows : file.at("masks")) {
            proposal.masks.push_back(planeFrom(rows, proposal.width, proposal.height));
        }
        for (const json& rows : file.at("areas")) {
            proposal.areas.push_back(planeFrom(rows, proposal.width, proposal.height));
        }
        for (const json& frame : file.at("frames")) {
            proposal.frames.emplace(hashFrom(frame.at("original").get<std::string>()),
                                    frameFrom(frame, proposal));
        }
        for (const json& scene : file.at("scenes")) {
            proposal.scenes.push_back(sceneFrom(scene, proposal));
        }
        return proposal;
    } catch (const std::exception& exception) {
        error = std::string("The file is no proposal of propose.py: ") + exception.what();
        return std::nullopt;
    }
}

ProposalMatch matchProposal(const DumpProposal& proposal, const Snapshot& snapshot)
{
    ProposalMatch match;
    match.frames.resize(snapshot.frames.size());
    match.byMask.resize(proposal.masks.size());
    match.byScene.resize(proposal.scenes.size());
    std::map<uint64_t, std::vector<std::size_t>> scenes;
    for (std::size_t scene = 0; scene < proposal.scenes.size(); ++scene) {
        for (uint64_t original : proposal.scenes[scene].originals) {
            scenes[original].push_back(scene);
        }
    }
    for (uint32_t frame = 0; frame < snapshot.frames.size(); ++frame) {
        const Plane<uint8_t>& original = snapshot.originals[frame];
        if (original.width != proposal.width || original.height != proposal.height) {
            continue;
        }
        const uint64_t hash = originalHash(original);
        const auto found = proposal.frames.find(hash);
        if (found == proposal.frames.end()) {
            continue;
        }
        ++match.found;
        match.frames[frame] = &found->second;
        if (snapshot.frames[frame].comparisonMask < snapshot.comparisonMasks.size()) {
            ++match.masked;
            continue;
        }
        if (found->second.mask) {
            match.byMask[*found->second.mask].push_back(frame);
        } else if (proposal.byScene) {
            match.unmasked.push_back(frame);
        }
        const auto inScenes = scenes.find(hash);
        if (inScenes != scenes.end()) {
            for (std::size_t scene : inScenes->second) {
                match.byScene[scene].push_back(frame);
            }
        }
    }
    return match;
}

std::vector<uint16_t> zoneColors(const Plane<uint8_t>& original,
                                 const Plane<uint16_t>& colorized,
                                 const std::vector<uint8_t>& area,
                                 const std::vector<uint16_t>& fallback)
{
    std::vector<uint16_t> colors = fallback;
    if (original.empty() || colorized.width < original.width ||
        colorized.height < original.height || area.size() != original.pixels.size()) {
        return colors;
    }
    const uint32_t scaleX = colorized.width / original.width;
    const uint32_t scaleY = colorized.height / original.height;
    std::vector<std::map<uint16_t, uint32_t>> inside(colors.size());
    std::vector<std::map<uint16_t, uint32_t>> whole(colors.size());
    for (uint32_t y = 0; y < original.height; ++y) {
        for (uint32_t x = 0; x < original.width; ++x) {
            const uint8_t shade = original.at(x, y);
            if (shade >= colors.size()) {
                continue;
            }
            const uint16_t color = colorized.at(x * scaleX, y * scaleY);
            ++whole[shade][color];
            if (area[static_cast<std::size_t>(y) * original.width + x]) {
                ++inside[shade][color];
            }
        }
    }
    const auto most = [](const std::map<uint16_t, uint32_t>& counts) {
        return std::max_element(counts.begin(), counts.end(),
                                [](const auto& a, const auto& b) { return a.second < b.second; })
            ->first;
    };
    for (std::size_t shade = 0; shade < colors.size(); ++shade) {
        if (!inside[shade].empty()) {
            colors[shade] = most(inside[shade]);
        } else if (!whole[shade].empty()) {
            colors[shade] = most(whole[shade]);
        }
    }
    return colors;
}

bool keepsLook(const Plane<uint8_t>& original, const Plane<uint16_t>& colorized,
               const std::vector<uint8_t>& zones, const std::vector<uint8_t>& area,
               const std::vector<uint16_t>& colors)
{
    if (original.empty() || colorized.width < original.width ||
        colorized.height < original.height || area.size() != original.pixels.size() ||
        zones.size() != colorized.pixels.size()) {
        return false;
    }
    const uint32_t scaleX = colorized.width / original.width;
    const uint32_t scaleY = colorized.height / original.height;
    for (uint32_t y = 0; y < original.height * scaleY; ++y) {
        for (uint32_t x = 0; x < original.width * scaleX; ++x) {
            const std::size_t pixel = static_cast<std::size_t>(y) * colorized.width + x;
            const std::size_t dot =
                static_cast<std::size_t>(y / scaleY) * original.width + x / scaleX;
            const uint8_t shade = original.pixels[dot];
            if (zones[pixel] == 255 && area[dot] &&
                (shade >= colors.size() || colorized.pixels[pixel] != colors[shade])) {
                return false;
            }
        }
    }
    return true;
}

}  // namespace aiassist

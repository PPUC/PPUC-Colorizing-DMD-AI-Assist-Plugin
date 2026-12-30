#include "Skills.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <system_error>
#include <utility>

namespace aiassist {

namespace fs = std::filesystem;

namespace {

constexpr const char* kFileName = "SKILL.md";
// Beside SKILL.md while the author has turned the skill off.
constexpr const char* kOffName = ".off";
// Holds the version of the skill store the skill was installed from.
constexpr const char* kStoreName = ".store";

std::string trimmed(const std::string& text)
{
    const std::size_t first = text.find_first_not_of(" \t\n");
    if (first == std::string::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(" \t\n") - first + 1);
}

// Characters that show nothing, with which a text could say more than the author sees.
bool isInvisible(uint32_t character)
{
    return (character < 0x20 && character != '\n' && character != '\t') ||
           (character >= 0x7f && character < 0xa0) || character == 0xad || character == 0x34f ||
           character == 0x61c || (character >= 0x115f && character <= 0x1160) ||
           (character >= 0x17b4 && character <= 0x17b5) ||
           (character >= 0x180b && character <= 0x180f) || character == 0x200b ||
           character == 0x200c || character == 0x200e || character == 0x200f ||
           (character >= 0x2028 && character <= 0x202e) ||
           (character >= 0x2060 && character <= 0x206f) || character == 0x3164 ||
           character == 0xfeff || character == 0xffa0 ||
           (character >= 0xfff0 && character <= 0xfffb) ||
           (character >= 0xe0000 && character <= 0xe0fff);
}

// Checks that the text is UTF-8 of visible characters. Emoji may use the joiner (U+200D) and
// variation selectors: one of them, or a selector and then the joiner.
void checkCharacters(const std::string& text)
{
    constexpr uint32_t kJoiner = 0x200d;
    const auto joins = [](uint32_t character) {
        return character == kJoiner || (character >= 0xfe00 && character <= 0xfe0f);
    };
    uint32_t before = 0;
    for (std::size_t index = 0; index < text.size();) {
        const auto lead = static_cast<unsigned char>(text[index]);
        const std::size_t length = lead < 0x80   ? 1
                                   : lead < 0xc2 ? 0
                                   : lead < 0xe0 ? 2
                                   : lead < 0xf0 ? 3
                                   : lead < 0xf5 ? 4
                                                 : 0;
        if (length == 0 || index + length > text.size()) {
            throw SkillError("The file is not a text in UTF-8.");
        }
        uint32_t character = length == 1 ? lead : lead & (0xffu >> (length + 1));
        for (std::size_t next = 1; next < length; ++next) {
            const auto byte = static_cast<unsigned char>(text[index + next]);
            if ((byte & 0xc0) != 0x80) {
                throw SkillError("The file is not a text in UTF-8.");
            }
            character = character << 6 | (byte & 0x3f);
        }
        if ((length == 3 && character < 0x800) || (length == 4 && character < 0x10000) ||
            (character >= 0xd800 && character < 0xe000) || character > 0x10ffff) {
            throw SkillError("The file is not a text in UTF-8.");
        }
        const bool pair = joins(character) && joins(before) &&
                          !(character == kJoiner && before != kJoiner);
        if (isInvisible(character) || pair) {
            const std::size_t line =
                static_cast<std::size_t>(std::count(text.begin(),
                                                    text.begin() +
                                                        static_cast<std::ptrdiff_t>(index),
                                                    '\n')) +
                1;
            throw SkillError("The text has characters that do not show, in line " +
                             std::to_string(line) + ". It could say more than you see.");
        }
        before = character;
        index += length;
    }
}

void checkName(const std::string& name)
{
    const bool letters = std::all_of(name.begin(), name.end(), [](char letter) {
        return (letter >= 'a' && letter <= 'z') || (letter >= '0' && letter <= '9') ||
               letter == '-';
    });
    if (name.empty() || name.size() > 64 || !letters || name.front() == '-' ||
        name.back() == '-') {
        throw SkillError("A skill's name has 1 to 64 lower-case letters, digits and hyphens, such "
                         "as score-screens.");
    }
    // The name is a folder's, and Windows has devices of these names.
    const std::string stem = name.substr(0, 3);
    if (name == "con" || name == "prn" || name == "aux" || name == "nul" ||
        ((stem == "com" || stem == "lpt") && name.size() == 4 && name[3] >= '0' &&
         name[3] <= '9')) {
        throw SkillError("Windows does not allow the name " + name + ". Choose another one.");
    }
}

// The text with line ends \n and without a byte order mark.
std::string normalized(std::string text)
{
    if (text.rfind("\xef\xbb\xbf", 0) == 0) {
        text.erase(0, 3);
    }
    std::string result;
    for (std::size_t index = 0; index < text.size(); ++index) {
        if (text[index] == '\r') {
            result += '\n';
            index += index + 1 < text.size() && text[index + 1] == '\n' ? 1 : 0;
        } else {
            result += text[index];
        }
    }
    return result;
}

// A value of the head: quoted either way, or plain up to a comment.
std::string headValue(const std::string& given)
{
    const std::string value = trimmed(given);
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
        std::string result;
        for (std::size_t index = 1; index + 1 < value.size(); ++index) {
            if (value[index] == '\\' && index + 2 < value.size()) {
                ++index;
                result += value[index] == 'n' || value[index] == 't' ? ' ' : value[index];
            } else {
                result += value[index];
            }
        }
        return trimmed(result);
    }
    if (value.size() >= 2 && value.front() == '\'' && value.back() == '\'') {
        std::string result;
        for (std::size_t index = 1; index + 1 < value.size(); ++index) {
            result += value[index];
            index += value[index] == '\'' && index + 2 < value.size() && value[index + 1] == '\''
                         ? 1
                         : 0;
        }
        return trimmed(result);
    }
    const std::size_t comment = value.rfind("#", 0) == 0 ? 0 : value.find(" #");
    return trimmed(value.substr(0, comment));
}

// The head's entries, those of metadata as "metadata.<key>". The part of YAML skills use: a
// value on the line, folded over indented lines, or as a block (| and >). Others are not read.
std::map<std::string, std::string> headEntries(const std::vector<std::string>& lines)
{
    std::map<std::string, std::string> entries;
    for (std::size_t index = 0; index < lines.size();) {
        const std::string& line = lines[index++];
        const std::size_t colon = line.find(':');
        if (line.empty() || line.front() == ' ' || line.front() == '\t' || line.front() == '#' ||
            colon == std::string::npos) {
            continue;
        }
        const std::string key = trimmed(line.substr(0, colon));
        std::string value = trimmed(line.substr(colon + 1));
        const bool block = !value.empty() && (value.front() == '|' || value.front() == '>');
        if (block) {
            value.clear();
        }
        while (index < lines.size() &&
               (lines[index].empty() || lines[index].front() == ' ' ||
                lines[index].front() == '\t')) {
            const std::string more = trimmed(lines[index++]);
            const std::size_t inner = more.find(':');
            if (key == "metadata" && inner != std::string::npos) {
                entries["metadata." + trimmed(more.substr(0, inner))] =
                    headValue(more.substr(inner + 1));
            } else if (!more.empty()) {
                value += (value.empty() ? "" : " ") + more;
            }
        }
        entries[key] = block ? value : headValue(value);
    }
    return entries;
}

std::string quoted(const std::string& text)
{
    std::string result = "\"";
    for (const char letter : text) {
        if (letter == '"' || letter == '\\') {
            result += '\\';
        }
        result += letter == '\n' || letter == '\t' ? ' ' : letter;
    }
    return result + '"';
}

std::string readText(const fs::path& file)
{
    std::error_code error;
    if (!fs::is_regular_file(file, error)) {
        throw SkillError("There is no file " + pathToUtf8(file) + ".");
    }
    const std::uintmax_t size = fs::file_size(file, error);
    if (!error && size > kMaxSkillBytes) {
        throw SkillError("The file is too long for a skill (more than 64 KB).");
    }
    std::ifstream stream(file, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    if (!stream && !stream.eof()) {
        throw SkillError("The file " + pathToUtf8(file) + " could not be read.");
    }
    return text;
}

// Written beside the file and then put in its place, so that no half file is ever left.
void writeText(const fs::path& file, const std::string& text)
{
    fs::path part = file;
    part += ".part";
    {
        std::ofstream stream(part, std::ios::binary | std::ios::trunc);
        stream << text;
        stream.close();
        if (!stream) {
            std::error_code ignored;
            fs::remove(part, ignored);
            throw SkillError("The file " + pathToUtf8(file) + " could not be written.");
        }
    }
    std::error_code error;
    fs::rename(part, file, error);
    if (error) {
        std::error_code ignored;
        fs::remove(part, ignored);
        throw SkillError("The file " + pathToUtf8(file) + " could not be written.");
    }
}

// An environment variable that names a folder.
fs::path folderFrom(const char* variable)
{
#ifdef _WIN32
    const std::wstring wide(variable, variable + std::char_traits<char>::length(variable));
    const wchar_t* value = _wgetenv(wide.c_str());
#else
    const char* value = std::getenv(variable);
#endif
    return value ? fs::path(value) : fs::path();
}

}  // namespace

bool isSkillName(const std::string& name)
{
    try {
        checkName(name);
        return true;
    } catch (const SkillError&) {
        return false;
    }
}

Skill parseSkill(const std::string& given)
{
    if (given.size() > kMaxSkillBytes) {
        throw SkillError("The text is too long for a skill (more than 64 KB).");
    }
    const std::string text = normalized(given);
    checkCharacters(text);
    std::vector<std::string> head;
    std::istringstream lines(text);
    std::string line;
    bool closed = false;
    if (std::getline(lines, line) && trimmed(line) == "---") {
        while (!closed && std::getline(lines, line)) {
            closed = line.rfind("---", 0) == 0 && trimmed(line) == "---";
            if (!closed) {
                head.push_back(line);
            }
        }
    }
    if (!closed) {
        throw SkillError("This is no skill: it has to begin with a head between two lines of "
                         "---, with name and description.");
    }
    std::map<std::string, std::string> entries = headEntries(head);
    Skill skill;
    skill.name = entries["name"];
    skill.description = entries["description"];
    skill.license = entries["license"];
    skill.author = entries["metadata.author"].empty() ? entries["author"]
                                                      : entries["metadata.author"];
    skill.instructions = trimmed(std::string(std::istreambuf_iterator<char>(lines), {}));
    skill.text = text;
    checkName(skill.name);
    if (skill.description.empty() || skill.description.size() > 1024) {
        throw SkillError("A skill needs a description of at most 1024 characters: what it does "
                         "and when to use it.");
    }
    if (skill.instructions.empty()) {
        throw SkillError("The skill has no instructions.");
    }
    return skill;
}

std::string skillText(const Skill& skill)
{
    // The name first: a wrong one would be told as a missing one.
    checkName(skill.name);
    std::string text = "---\nname: " + skill.name + "\ndescription: " +
                       quoted(trimmed(skill.description)) + '\n';
    if (!trimmed(skill.license).empty()) {
        text += "license: " + quoted(trimmed(skill.license)) + '\n';
    }
    if (!trimmed(skill.author).empty()) {
        text += "metadata:\n  author: " + quoted(trimmed(skill.author)) + '\n';
    }
    return parseSkill(text + "---\n\n" + trimmed(normalized(skill.instructions)) + '\n').text;
}

fs::path pathFromUtf8(const std::string& path)
{
    return fs::path(std::u8string(path.begin(), path.end()));
}

std::string pathToUtf8(const fs::path& path)
{
    const std::u8string text = path.u8string();
    return {text.begin(), text.end()};
}

Skill readSkillFile(const fs::path& file)
{
    return parseSkill(readText(file));
}

void writeSkillFile(const fs::path& file, const Skill& skill)
{
    std::error_code error;
    if (fs::exists(file, error)) {
        try {
            static_cast<void>(readSkillFile(file));
        } catch (const SkillError&) {
            throw SkillError("There is another file named " + pathToUtf8(file) +
                             " that is no skill. Choose another name.");
        }
    }
    writeText(file, skill.text);
}

SkillStore::SkillStore(fs::path folder)
    : m_folder(std::move(folder))
{
}

Skill SkillStore::read(const std::string& name) const
{
    Skill skill = readSkillFile(m_folder / name / kFileName);
    if (skill.name != name) {
        throw SkillError("The skill names itself " + skill.name + ".");
    }
    std::error_code error;
    skill.active = !fs::exists(m_folder / name / kOffName, error);
    std::ifstream(m_folder / name / kStoreName) >> skill.storeVersion;
    return skill;
}

std::vector<Skill> SkillStore::list(std::vector<std::string>* problems) const
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<Skill> skills;
    std::error_code error;
    if (m_folder.empty() || !fs::is_directory(m_folder, error)) {
        return skills;
    }
    for (auto entry = fs::directory_iterator(m_folder, error);
         !error && entry != fs::directory_iterator(); entry.increment(error)) {
        std::error_code ignored;
        if (!entry->is_directory(ignored)) {
            continue;
        }
        const std::string name = pathToUtf8(entry->path().filename());
        try {
            skills.push_back(read(name));
        } catch (const SkillError& refused) {
            if (problems) {
                problems->push_back(name + ": " + refused.what());
            }
        }
    }
    std::sort(skills.begin(), skills.end(),
              [](const Skill& a, const Skill& b) { return a.name < b.name; });
    return skills;
}

std::optional<Skill> SkillStore::find(const std::string& name) const
{
    for (Skill& skill : list()) {
        if (skill.name == name) {
            return std::move(skill);
        }
    }
    return std::nullopt;
}

Skill SkillStore::save(const std::string& text, int storeVersion)
{
    Skill skill = parseSkill(text);
    const std::lock_guard<std::mutex> lock(m_mutex);
    if (m_folder.empty()) {
        throw SkillError("There is no folder for skills on this computer.");
    }
    std::error_code error;
    fs::create_directories(m_folder / skill.name, error);
    if (error) {
        throw SkillError("The folder " + pathToUtf8(m_folder / skill.name) +
                         " could not be created.");
    }
    // The version goes first and comes last: a text never has the version of another.
    const fs::path version = m_folder / skill.name / kStoreName;
    fs::remove(version, error);
    writeText(m_folder / skill.name / kFileName, skill.text);
    if (storeVersion > 0) {
        writeText(version, std::to_string(storeVersion));
    }
    return read(skill.name);
}

void SkillStore::setActive(const std::string& name, bool active)
{
    checkName(name);
    const std::lock_guard<std::mutex> lock(m_mutex);
    const fs::path mark = m_folder / name / kOffName;
    if (active) {
        std::error_code error;
        fs::remove(mark, error);
        if (error) {
            throw SkillError("The skill " + name + " could not be turned on.");
        }
    } else {
        writeText(mark, "");
    }
}

void SkillStore::remove(const std::string& name)
{
    checkName(name);
    const std::lock_guard<std::mutex> lock(m_mutex);
    std::error_code error;
    fs::remove(m_folder / name / kFileName, error);
    if (error) {
        throw SkillError("The skill " + name + " could not be deleted.");
    }
    fs::remove(m_folder / name / kOffName, error);
    fs::remove(m_folder / name / kStoreName, error);
    // Only an empty folder goes.
    fs::remove(m_folder / name, error);
}

fs::path homeFolder()
{
#ifdef _WIN32
    return folderFrom("USERPROFILE");
#else
    return folderFrom("HOME");
#endif
}

fs::path defaultSkillFolder()
{
    // Where the editor keeps its data (Qt's AppDataLocation), beside the plugins the author
    // installed: an update of the plugin replaces its folder, not this one.
#ifdef _WIN32
    fs::path data = folderFrom("APPDATA");
#elif defined(__APPLE__)
    fs::path data = homeFolder();
    if (!data.empty()) {
        data = data / "Library" / "Application Support";
    }
#else
    fs::path data = folderFrom("XDG_DATA_HOME");
    if (!data.is_absolute()) {
        data = homeFolder();
        if (!data.empty()) {
            data = data / ".local" / "share";
        }
    }
#endif
    return data.empty() ? data : data / "ppuc.org" / "PPUC Colorizing DMD" / "skills";
}

}  // namespace aiassist

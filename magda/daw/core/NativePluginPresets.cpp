// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "NativePluginPresets.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string_view>

#include "DeviceInfo.hpp"

namespace magda::native_presets {

namespace {

using Entry = PluginPresetScanner::Entry;

// What a file says about itself comes before its sound data in both text formats.
constexpr int kHeadBytes = 8 * 1024;

// An .fxp with an opaque chunk: 'CcnK', size, 'FPCh', version, plugin id, its version,
// the parameter count, a 28-byte name, then the chunk's size and the chunk.
constexpr size_t kFxpChunkSizeOffset = 56;
constexpr size_t kFxpChunkOffset = 60;

// A DX7 bulk dump: F0 43 0n 09 20 00, 32 packed voices of 128 bytes, a checksum, F7.
constexpr int kDx7Voices = 32;
constexpr size_t kDx7VoiceBytes = 128;
constexpr size_t kDx7HeaderBytes = 6;
constexpr size_t kDx7DumpBytes = kDx7HeaderBytes + kDx7Voices * kDx7VoiceBytes + 2;
constexpr size_t kDx7NameOffset = 118;
constexpr size_t kDx7NameBytes = 10;
constexpr size_t kDx7UnpackedBytes = 155;

juce::String headOf(const juce::File& file) {
    juce::FileInputStream in(file);
    if (!in.openedOk())
        return {};
    juce::MemoryBlock head;
    in.readIntoMemoryBlock(head, kHeadBytes);
    // Surge's chunk is binary up to its XML, and a string would end at the first zero.
    auto* bytes = static_cast<char*>(head.getData());
    std::replace(bytes, bytes + head.getSize(), '\0', ' ');
    return juce::String::fromUTF8(bytes, static_cast<int>(head.getSize()));
}

juce::String unescapedXml(const juce::String& text) {
    return text.replace("&lt;", "<")
        .replace("&gt;", ">")
        .replace("&quot;", "\"")
        .replace("&apos;", "'")
        .replace("&amp;", "&");
}

juce::String xmlAttribute(const juce::String& element, const juce::String& name) {
    return unescapedXml(element.fromFirstOccurrenceOf(" " + name + "=\"", false, false)
                            .upToFirstOccurrenceOf("\"", false, false))
        .trim();
}

/// `"key":"value"` out of JSON text that may be cut short.
juce::String jsonString(const juce::String& text, const juce::String& key) {
    const auto at = text.indexOf("\"" + key + "\"");
    if (at < 0)
        return {};
    const auto rest = text.substring(at + key.length() + 2).trimStart();
    if (!rest.startsWithChar(':'))
        return {};
    const auto value = rest.substring(1).trimStart();
    if (!value.startsWithChar('"'))
        return {};
    auto end = 1;
    while (end < value.length() && value[end] != '"')
        end += value[end] == '\\' ? 2 : 1;
    return juce::JSON::fromString(value.substring(0, end + 1)).toString().trim();
}

void describeSurge(Entry& entry) {
    const auto head = headOf(entry.file);
    // A comment may hold a '>'; a '<' in an attribute is always escaped.
    const auto meta =
        head.fromFirstOccurrenceOf("<meta", false, false).upToFirstOccurrenceOf("<", false, false);
    entry.author = xmlAttribute(meta, "author");
    // Its category is the folder's name, as it was when the patch was saved.
    auto tags = head.fromFirstOccurrenceOf("<tags>", false, false)
                    .upToFirstOccurrenceOf("</tags>", false, false);
    while (tags.contains("<tag ")) {
        tags = tags.fromFirstOccurrenceOf("<tag ", false, false);
        const auto tag = xmlAttribute(" " + tags, "tag");
        if (tag.isNotEmpty())
            entry.tags.addIfNotAlreadyThere(tag);
    }
}

void describeVital(Entry& entry) {
    // Keys are written in alphabetical order, so "settings" starts the sound.
    const auto head = headOf(entry.file).upToFirstOccurrenceOf("\"settings\"", false, false);
    entry.author = jsonString(head, "author");
    const auto style = jsonString(head, "preset_style");
    if (style.isNotEmpty())
        entry.tags.add(style);
}

bool readDx7Bank(const juce::File& file, juce::MemoryBlock& dump) {
    // Banks are 4104 bytes; anything much larger is not one.
    if (file.getSize() < static_cast<juce::int64>(kDx7DumpBytes) || file.getSize() > 64 * 1024 ||
        !file.loadFileAsData(dump))
        return false;
    const auto* bytes = static_cast<const std::uint8_t*>(dump.getData());
    if (bytes[0] != 0xF0 || bytes[1] != 0x43 || bytes[3] != 0x09)
        return false;
    dump.setSize(kDx7DumpBytes);
    return true;
}

juce::String dx7VoiceName(const std::uint8_t* voice) {
    juce::String name;
    for (size_t i = 0; i < kDx7NameBytes; ++i) {
        const auto c = static_cast<char>(voice[kDx7NameOffset + i] & 0x7F);
        name += juce::String::charToString(c < 32 || c == 127 ? ' ' : c);
    }
    return name.trim();
}

/// One .syx as a folder of its voices.
std::optional<Entry> dx7Bank(const juce::File& file) {
    juce::MemoryBlock dump;
    if (!readDx7Bank(file, dump))
        return std::nullopt;

    Entry bank;
    bank.name = file.getFileNameWithoutExtension();
    bank.isFolder = true;
    const auto* bytes = static_cast<const std::uint8_t*>(dump.getData());
    for (int i = 0; i < kDx7Voices; ++i) {
        Entry voice;
        voice.name =
            dx7VoiceName(bytes + kDx7HeaderBytes + static_cast<size_t>(i) * kDx7VoiceBytes);
        if (voice.name.isEmpty())
            voice.name = "Voice " + juce::String(i + 1);
        voice.file = file;
        voice.item = i;
        bank.children.push_back(std::move(voice));
    }
    return bank;
}

juce::String patternOf(Library library) {
    switch (library) {
        case Library::Surge:
            return "*.fxp";
        case Library::Vital:
            return "*.vital";
        case Library::Dexed:
            return "*.syx";
        case Library::None:
            break;
    }
    return {};
}

std::vector<Entry> scanFolder(Library library, const juce::File& folder) {
    std::vector<Entry> entries;
    for (const auto& sub : folder.findChildFiles(juce::File::findDirectories, false)) {
        auto children = scanFolder(library, sub);
        if (children.empty())
            continue;
        // Vital's packs are <pack>/Presets/<style>: the middle name says nothing.
        if (library == Library::Vital && sub.getFileName().equalsIgnoreCase("Presets")) {
            std::ranges::move(children, std::back_inserter(entries));
            continue;
        }
        Entry node;
        node.name = sub.getFileName();
        node.isFolder = true;
        node.children = std::move(children);
        entries.push_back(std::move(node));
    }

    for (const auto& file :
         folder.findChildFiles(juce::File::findFiles, false, patternOf(library))) {
        if (library == Library::Dexed) {
            if (auto bank = dx7Bank(file))
                entries.push_back(std::move(*bank));
            continue;
        }
        Entry leaf;
        leaf.name = file.getFileNameWithoutExtension();
        leaf.file = file;
        leaf.item = 0;
        if (library == Library::Surge)
            describeSurge(leaf);
        else
            describeVital(leaf);
        entries.push_back(std::move(leaf));
    }
    return entries;
}

std::optional<juce::MemoryBlock> surgeState(const juce::File& file) {
    juce::MemoryBlock data;
    if (!file.loadFileAsData(data) || data.getSize() <= kFxpChunkOffset)
        return std::nullopt;
    const auto* bytes = static_cast<const char*>(data.getData());
    if (std::memcmp(bytes, "CcnK", 4) != 0 || std::memcmp(bytes + 8, "FPCh", 4) != 0 ||
        std::memcmp(bytes + 16, "cjs3", 4) != 0)
        return std::nullopt;
    const auto size =
        static_cast<size_t>(juce::ByteOrder::bigEndianInt(bytes + kFxpChunkSizeOffset));
    if (size == 0 || size > data.getSize() - kFxpChunkOffset)
        return std::nullopt;
    return juce::MemoryBlock(bytes + kFxpChunkOffset, size);
}

std::optional<juce::MemoryBlock> vitalState(const juce::File& file) {
    juce::MemoryBlock data;
    if (!file.loadFileAsData(data) || data.getSize() == 0 ||
        static_cast<const char*>(data.getData())[0] != '{')
        return std::nullopt;
    return data;
}

/// A packed DX7 voice as the 155 separate values a synth edits.
std::array<std::uint8_t, kDx7UnpackedBytes> unpackedDx7Voice(const std::uint8_t* packed) {
    std::array<std::uint8_t, kDx7UnpackedBytes> voice{};
    const auto level = [](std::uint8_t value) {
        return static_cast<std::uint8_t>(std::min<int>(value & 0x7F, 99));
    };
    for (size_t op = 0; op < 6; ++op) {
        const auto* in = packed + op * 17;
        auto* out = voice.data() + op * 21;
        for (size_t i = 0; i < 11; ++i)
            out[i] = level(in[i]);
        out[11] = in[11] & 3;
        out[12] = (in[11] >> 2) & 3;
        out[13] = in[12] & 7;
        out[14] = in[13] & 3;
        out[15] = (in[13] >> 2) & 7;
        out[16] = level(in[14]);
        out[17] = in[15] & 1;
        out[18] = (in[15] >> 1) & 0x1F;
        out[19] = level(in[16]);
        out[20] = static_cast<std::uint8_t>(std::min((in[12] >> 3) & 0x0F, 14));
    }
    for (size_t i = 0; i < 8; ++i)
        voice[126 + i] = level(packed[102 + i]);
    voice[134] = packed[110] & 0x1F;
    voice[135] = packed[111] & 7;
    voice[136] = (packed[111] >> 3) & 1;
    for (size_t i = 0; i < 4; ++i)
        voice[137 + i] = level(packed[112 + i]);
    voice[141] = packed[116] & 1;
    voice[142] = static_cast<std::uint8_t>(std::min((packed[116] >> 1) & 7, 5));
    voice[143] = (packed[116] >> 4) & 7;
    voice[144] = static_cast<std::uint8_t>(std::min(packed[117] & 0x7F, 48));
    for (size_t i = 0; i < kDx7NameBytes; ++i)
        voice[145 + i] = packed[kDx7NameOffset + i] & 0x7F;
    return voice;
}

/// The XML element named @p tag inside binary @p data, wherever a wrapper put it.
std::unique_ptr<juce::XmlElement> xmlInside(const juce::MemoryBlock& data,
                                            const juce::String& tag) {
    const std::string_view text(static_cast<const char*>(data.getData()), data.getSize());
    const auto open = "<" + tag.toStdString();
    const auto close = "</" + tag.toStdString() + ">";
    const auto first = text.find(open);
    const auto last = text.rfind(close);
    if (first == std::string_view::npos || last == std::string_view::npos || last < first)
        return nullptr;
    return juce::parseXML(
        juce::String::fromUTF8(text.data() + first, static_cast<int>(last + close.size() - first)));
}

/// The wrapping of juce::AudioProcessor::copyXmlToBinary(), which Dexed reads its state from.
juce::MemoryBlock binaryXml(const juce::XmlElement& xml) {
    const auto text = xml.toString(juce::XmlElement::TextFormat().singleLine());
    juce::MemoryOutputStream out;
    out.writeInt(0x21324356);
    out.writeInt(static_cast<int>(text.getNumBytesAsUTF8()));
    out.writeString(text);
    return out.getMemoryBlock();
}

/// Where Dexed 1.1 keeps each value of a voice: a parameter's name, the value's place
/// and what it shows for a stored 0. Operator blocks run from 6 down to 1.
struct DexedValue {
    juce::String id;
    size_t place;
    int shownFrom;
};

std::vector<DexedValue> dexedValues() {
    std::vector<DexedValue> values;
    constexpr std::array kOperator = {
        "breakpoint",      "lScaleDepth",   "rScaleDepth", "lKeyScale",   "rKeyScale",
        "rateScaling",     "ampModeSens",   "keyVelocity", "outputLevel", "mode",
        "frequencyCoarse", "frequencyFine", "detune"};
    constexpr std::array kGlobal = {"feedback",   "oscKeySync",  "lfoRate",
                                    "lfoDelay",   "lfoPmDepth",  "lfoAmpDepth",
                                    "lfoKeySync", "lfoWaveform", "pitchModSens"};
    for (int op = 0; op < 6; ++op) {
        const auto name = "op" + juce::String(op + 1);
        const auto block = static_cast<size_t>(5 - op) * 21;
        for (size_t i = 0; i < 4; ++i) {
            values.push_back({name + "egRate" + juce::String(i + 1), block + i, 0});
            values.push_back({name + "egLevel" + juce::String(i + 1), block + 4 + i, 0});
        }
        for (size_t i = 0; i < kOperator.size(); ++i)
            values.push_back(
                {name + kOperator[i], block + 8 + i, i + 1 == kOperator.size() ? -7 : 0});
    }
    for (size_t i = 0; i < 4; ++i) {
        values.push_back({"pitchEgRate" + juce::String(i + 1), 126 + i, 0});
        values.push_back({"pitchEgLevel" + juce::String(i + 1), 130 + i, 0});
    }
    values.push_back({"algorithm", 134, 1});
    for (size_t i = 0; i < kGlobal.size(); ++i)
        values.push_back({kGlobal[i], 135 + i, 0});
    values.push_back({"transpose", 144, -24});
    return values;
}

/// Dexed 1.1: a voice is parameters by name, beside the bank it came from.
std::optional<juce::MemoryBlock> dexed11State(juce::XmlElement& state, const juce::File& file,
                                              int item, const juce::MemoryBlock& dump) {
    auto* parameters = state.getChildByName("parameters");
    auto* cartridge = state.getChildByName("cartridge");
    if (parameters == nullptr || cartridge == nullptr)
        return std::nullopt;

    const auto* packed = static_cast<const std::uint8_t*>(dump.getData()) + kDx7HeaderBytes +
                         static_cast<size_t>(item) * kDx7VoiceBytes;
    const auto voice = unpackedDx7Voice(packed);
    std::map<juce::String, double> wanted;
    for (const auto& value : dexedValues())
        wanted[value.id] = voice[value.place] + value.shownFrom;
    for (int op = 1; op <= 6; ++op)
        wanted["op" + juce::String(op) + "on"] = 1.0;
    size_t written = 0;
    for (auto* parameter : parameters->getChildIterator())
        if (const auto found = wanted.find(parameter->getStringAttribute("id"));
            found != wanted.end()) {
            parameter->setAttribute("value", found->second);
            ++written;
        }
    // Other names are another version's: half a voice is worse than none.
    if (written != wanted.size())
        return std::nullopt;

    cartridge->setAttribute("program", item);
    cartridge->setAttribute("voiceName", dx7VoiceName(packed));
    cartridge->setAttribute("path", file.getFullPathName());
    cartridge->setAttribute("sysex", juce::Base64::toBase64(dump.getData(), dump.getSize()));
    return binaryXml(state);
}

std::optional<juce::MemoryBlock> dexedState(const juce::File& file, int item,
                                            const juce::MemoryBlock& current) {
    juce::MemoryBlock dump;
    if (item < 0 || item >= kDx7Voices || !readDx7Bank(file, dump))
        return std::nullopt;

    if (const auto state = xmlInside(current, "root"))
        return dexed11State(*state, file, item, dump);

    const auto state = xmlInside(current, "dexedState");
    auto* blob = state != nullptr ? state->getChildByName("dexedBlob") : nullptr;
    if (blob == nullptr)
        return std::nullopt;

    // Past the voice itself Dexed keeps which operators are on.
    juce::NamedValueSet values;
    values.setFromXmlAttributes(*blob);
    const auto* held = values["program"].getBinaryData();
    if (held == nullptr || held->getSize() < kDx7UnpackedBytes)
        return std::nullopt;

    juce::MemoryBlock program(*held);
    const auto voice =
        unpackedDx7Voice(static_cast<const std::uint8_t*>(dump.getData()) + kDx7HeaderBytes +
                         static_cast<size_t>(item) * kDx7VoiceBytes);
    program.copyFrom(voice.data(), 0, voice.size());
    values.set("sysex", juce::var(dump));
    values.set("program", juce::var(program));

    blob->removeAllAttributes();
    values.copyToXmlAttributes(*blob);
    state->setAttribute("currentProgram", item);

    return binaryXml(*state);
}

/// Where Vital was told to keep its library; its own default otherwise.
juce::File vitalFolder() {
    const auto config = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
#if JUCE_MAC
                            .getChildFile("Application Support")
#endif
                            .getChildFile("vital")
                            .getChildFile("Vital.config");
    const auto chosen = juce::JSON::parse(config)["data_directory"].toString();
    if (chosen.isNotEmpty() && juce::File::isAbsolutePath(chosen))
        return juce::File(chosen);
#if JUCE_MAC
    return juce::File::getSpecialLocation(juce::File::userMusicDirectory).getChildFile("Vital");
#elif JUCE_LINUX
    return juce::File::getSpecialLocation(juce::File::userHomeDirectory)
        .getChildFile(".local/share/vital");
#else
    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("Vital");
#endif
}

juce::File surgeFactoryFolder() {
#if JUCE_LINUX
    for (const auto* path : {"/usr/share/surge-xt", "/usr/local/share/surge-xt"})
        if (const juce::File folder(path); folder.isDirectory())
            return folder;
    return {};
#else
    return juce::File::getSpecialLocation(juce::File::commonApplicationDataDirectory)
    #if JUCE_MAC
        .getChildFile("Application Support")
    #endif
        .getChildFile("Surge XT");
#endif
}

}  // namespace

Library libraryOf(const DeviceInfo& device) {
    // The state goes through the VST3 preset call, so another format has no way in.
    if (device.format != PluginFormat::VST3)
        return Library::None;
    if (device.name.equalsIgnoreCase("Surge XT"))
        return Library::Surge;
    if (device.name.equalsIgnoreCase("Vital"))
        return Library::Vital;
    if (device.name.equalsIgnoreCase("Dexed"))
        return Library::Dexed;
    return Library::None;
}

std::vector<Root> rootsOf(Library library) {
    const auto documents = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
    switch (library) {
        case Library::Surge: {
            const auto factory = surgeFactoryFolder();
            return {{factory.getChildFile("patches_factory"), "Factory"},
                    {factory.getChildFile("patches_3rdparty"), "Third party"},
                    {documents.getChildFile("Surge XT").getChildFile("Patches"), "User"}};
        }
        case Library::Vital:
            return {{vitalFolder(), {}}};
        case Library::Dexed:
            return {{juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
#if JUCE_MAC
                         .getChildFile("Application Support")
#endif
                         .getChildFile("DigitalSuburban/Dexed/Cartridges"),
                     {}}};
        case Library::None:
            break;
    }
    return {};
}

std::vector<Entry> scan(Library library, const std::vector<Root>& roots) {
    std::vector<Entry> entries;
    if (library == Library::None)
        return entries;
    for (const auto& root : roots) {
        if (root.folder == juce::File() || !root.folder.isDirectory())
            continue;
        auto found = scanFolder(library, root.folder);
        if (root.title.isEmpty()) {
            std::ranges::move(found, std::back_inserter(entries));
        } else if (!found.empty()) {
            Entry node;
            node.name = root.title;
            node.isFolder = true;
            node.children = std::move(found);
            entries.push_back(std::move(node));
        }
    }
    return entries;
}

bool isNativeFile(const juce::File& file) {
    return file.hasFileExtension(".fxp;.vital;.syx");
}

std::optional<juce::MemoryBlock> componentState(const juce::File& file, int item,
                                                const juce::MemoryBlock& current) {
    if (file.hasFileExtension(".fxp"))
        return surgeState(file);
    if (file.hasFileExtension(".vital"))
        return vitalState(file);
    if (file.hasFileExtension(".syx"))
        return dexedState(file, item, current);
    return std::nullopt;
}

std::map<int, juce::String> macroNames(const DeviceInfo& device) {
    std::map<int, juce::String> names;
    if (libraryOf(device) != Library::Vital || device.pluginState.isEmpty())
        return names;

    // The saved chunk is JUCE's XML around the component's state, itself the JSON.
    juce::MemoryBlock chunk;
    if (!chunk.fromBase64Encoding(device.pluginState))
        return names;
    const auto component = xmlInside(chunk, "IComponent");
    juce::MemoryBlock state;
    if (component == nullptr || !state.fromBase64Encoding(component->getAllSubText()))
        return names;

    // The JSON follows a binary header, whose zeros would end the text.
    const std::string_view bytes(static_cast<const char*>(state.getData()), state.getSize());
    const auto json = bytes.find("{\"");
    if (json == std::string_view::npos)
        return names;
    const auto head = juce::String::fromUTF8(
        bytes.data() + json,
        static_cast<int>(std::min(bytes.size() - json, static_cast<size_t>(kHeadBytes))));
    for (int macro = 1; macro <= 4; ++macro) {
        const auto name = jsonString(head, "macro" + juce::String(macro));
        // "MACRO 1" is what a patch calls one it does not use.
        if (name.isNotEmpty() && !name.equalsIgnoreCase("Macro " + juce::String(macro)))
            names[macro] = name;
    }
    return names;
}

}  // namespace magda::native_presets

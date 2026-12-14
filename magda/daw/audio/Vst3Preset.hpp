// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <cstring>
#include <optional>

namespace magda::vst3 {

// A Steinberg ".vstpreset" blob begins with a fixed header:
//   offset 0  : 'VST3'           (4-byte ASCII magic)
//   offset 4  : version          (int32)
//   offset 8  : classID          (32 ASCII hex chars - the VST3 component FUID)
//   offset 40 : chunk-list offset (int64)
// The 32-char classID is exactly the identifier other hosts (e.g. Bitwig) use as
// the DAWproject <Vst3Plugin deviceID="...">. JUCE's PluginDescription only keeps
// a 32-bit hash of it, so the preset header is the one place the full id survives.
inline constexpr int kVst3PresetClassIdOffset = 8;
inline constexpr int kVst3PresetClassIdLength = 32;

// Extract the 32-char VST3 class id from a .vstpreset blob (as produced by
// AudioPluginExtensions::VST3Client::getPreset()). Returns an empty string if
// the blob is too small, lacks the 'VST3' magic, or the id isn't valid hex.
inline juce::String classIdFromPreset(const juce::MemoryBlock& preset) {
    if (preset.getSize() < static_cast<size_t>(kVst3PresetClassIdOffset) + kVst3PresetClassIdLength)
        return {};

    const auto* bytes = static_cast<const char*>(preset.getData());
    if (std::memcmp(bytes, "VST3", 4) != 0)
        return {};

    juce::String id(bytes + kVst3PresetClassIdOffset,
                    static_cast<size_t>(kVst3PresetClassIdLength));
    return id.containsOnly("0123456789ABCDEFabcdef") ? id : juce::String();
}

// The chunk list: 'List', count (int32), then per chunk its 4-byte id, offset and size (int64).
inline constexpr int kVst3PresetListOffset = 40;
inline constexpr int kVst3PresetHeaderSize = 48;

// The component's state ('Comp') out of a .vstpreset blob, or nothing when it has none.
inline std::optional<juce::MemoryBlock> componentStateFromPreset(const juce::MemoryBlock& preset) {
    if (classIdFromPreset(preset).isEmpty())
        return std::nullopt;
    juce::MemoryInputStream in(preset, false);
    const auto total = in.getTotalLength();
    in.setPosition(kVst3PresetListOffset);
    const auto list = in.readInt64();
    if (list < kVst3PresetHeaderSize || list > total - 8)
        return std::nullopt;
    in.setPosition(list);
    char id[4] = {};
    in.read(id, 4);
    if (std::memcmp(id, "List", 4) != 0)
        return std::nullopt;
    const auto count = in.readInt();
    for (int i = 0; i < count && !in.isExhausted(); ++i) {
        in.read(id, 4);
        const auto offset = in.readInt64();
        const auto size = in.readInt64();
        if (std::memcmp(id, "Comp", 4) != 0)
            continue;
        if (offset < 0 || size < 0 || offset > total || size > total - offset)
            return std::nullopt;
        return juce::MemoryBlock(static_cast<const char*>(preset.getData()) + offset,
                                 static_cast<size_t>(size));
    }
    return std::nullopt;
}

// A .vstpreset blob for the class `classId` holding nothing but the component's state. A
// loader hands that state to the controller too, so the controller's own chunk may be absent.
inline juce::MemoryBlock presetWithComponentState(const juce::String& classId,
                                                  const juce::MemoryBlock& state) {
    juce::MemoryOutputStream out;
    out.write("VST3", 4);
    out.writeInt(1);
    out.write(classId.toRawUTF8(), static_cast<size_t>(kVst3PresetClassIdLength));
    out.writeInt64(kVst3PresetHeaderSize + static_cast<juce::int64>(state.getSize()));
    out.write(state.getData(), state.getSize());
    out.write("List", 4);
    out.writeInt(1);
    out.write("Comp", 4);
    out.writeInt64(kVst3PresetHeaderSize);
    out.writeInt64(static_cast<juce::int64>(state.getSize()));
    return out.getMemoryBlock();
}

}  // namespace magda::vst3

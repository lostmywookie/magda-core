// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/audio/Vst3Preset.hpp"
#include "magda/daw/core/DeviceInfo.hpp"
#include "magda/daw/core/NativePluginPresets.hpp"

using namespace magda;
using native_presets::Library;

namespace {

struct TempFolder {
    juce::File folder = juce::File::createTempFile("native-presets").getNonexistentSibling(false);
    TempFolder() {
        folder.createDirectory();
    }
    ~TempFolder() {
        folder.deleteRecursively();
    }
    juce::File write(const juce::String& path, const juce::MemoryBlock& data) const {
        const auto file = folder.getChildFile(path);
        file.getParentDirectory().createDirectory();
        file.replaceWithData(data.getData(), data.getSize());
        return file;
    }
};

juce::MemoryBlock bytesOf(const juce::String& text) {
    return {text.toRawUTF8(), text.getNumBytesAsUTF8()};
}

juce::MemoryBlock surgeChunk(const juce::String& meta) {
    juce::MemoryOutputStream out;
    out.write("sub3", 4);
    out.writeRepeatedByte(0, 28);
    out << "<?xml version=\"1.0\"?><patch revision=\"20\">" << meta << "</patch>";
    return out.getMemoryBlock();
}

juce::MemoryBlock fxp(const juce::MemoryBlock& chunk, const char* pluginId = "cjs3") {
    juce::MemoryOutputStream out;
    out.write("CcnK", 4);
    out.writeInt(0);
    out.write("FPCh", 4);
    out.writeIntBigEndian(1);
    out.write(pluginId, 4);
    out.writeIntBigEndian(1);
    out.writeIntBigEndian(1);
    out.writeRepeatedByte(0, 28);
    out.writeIntBigEndian(static_cast<int>(chunk.getSize()));
    out.write(chunk.getData(), chunk.getSize());
    return out.getMemoryBlock();
}

/// A bank whose voice 3 is told apart by its name, its algorithm and one level.
juce::MemoryBlock dx7Bank() {
    juce::MemoryBlock dump(4104, true);
    auto* bytes = static_cast<juce::uint8*>(dump.getData());
    const juce::uint8 header[] = {0xF0, 0x43, 0x00, 0x09, 0x20, 0x00};
    std::memcpy(bytes, header, sizeof(header));
    bytes[4103] = 0xF7;
    for (int voice = 0; voice < 32; ++voice)
        std::memcpy(bytes + 6 + voice * 128 + 118, "INIT VOICE", 10);
    auto* third = bytes + 6 + 3 * 128;
    std::memcpy(third + 118, "E.PIANO 1 ", 10);
    third[110] = 4;
    third[14] = 87;
    return dump;
}

DeviceInfo hosted(const juce::String& name, PluginFormat format = PluginFormat::VST3) {
    DeviceInfo device;
    device.name = name;
    device.format = format;
    return device;
}

}  // namespace

TEST_CASE("A VST3 preset blob gives up and takes a component state", "[devices][native-presets]") {
    const juce::String classId = "ABCDEF019182FAEB786C6E4178414432";
    const auto state = bytesOf("the whole patch");
    const auto preset = vst3::presetWithComponentState(classId, state);
    CHECK(vst3::classIdFromPreset(preset) == classId);
    REQUIRE(vst3::componentStateFromPreset(preset).has_value());
    CHECK(*vst3::componentStateFromPreset(preset) == state);

    auto cut = preset;
    cut.setSize(preset.getSize() - 24);
    CHECK_FALSE(vst3::componentStateFromPreset(cut).has_value());
    CHECK_FALSE(vst3::componentStateFromPreset(bytesOf("VST3")).has_value());
}

TEST_CASE("Only a VST3 whose library is known has one", "[devices][native-presets]") {
    CHECK(native_presets::libraryOf(hosted("Surge XT")) == Library::Surge);
    CHECK(native_presets::libraryOf(hosted("Vital")) == Library::Vital);
    CHECK(native_presets::libraryOf(hosted("Dexed")) == Library::Dexed);
    CHECK(native_presets::libraryOf(hosted("Surge XT Effects")) == Library::None);
    CHECK(native_presets::libraryOf(hosted("Vital", PluginFormat::AU)) == Library::None);
}

TEST_CASE("A Surge library lists its folders, authors and tags", "[devices][native-presets]") {
    const TempFolder temp;
    const auto chunk = surgeChunk(
        "<meta name=\"Old name\" category=\"Pads\" comment=\"a > b\" author=\"Tom &amp; Co\">"
        "<tags><tag tag=\"MPE\" /><tag tag=\"warm\" /></tags></meta>");
    const auto file = temp.write("factory/Pads/Warm Pad.fxp", fxp(chunk));
    temp.write("factory/Pads/readme.txt", bytesOf("no preset"));

    const auto tree =
        native_presets::scan(Library::Surge, {{temp.folder.getChildFile("factory"), "Factory"},
                                              {temp.folder.getChildFile("missing"), "User"}});
    REQUIRE(tree.size() == 1);
    CHECK(tree[0].name == "Factory");
    REQUIRE(tree[0].children.size() == 1);
    CHECK(tree[0].children[0].name == "Pads");
    REQUIRE(tree[0].children[0].children.size() == 1);
    const auto& preset = tree[0].children[0].children[0];
    CHECK(preset.name == "Warm Pad");
    CHECK(preset.author == "Tom & Co");
    CHECK(preset.tags == juce::StringArray{"MPE", "warm"});

    const auto state = native_presets::componentState(file, 0, {});
    REQUIRE(state.has_value());
    CHECK(*state == chunk);
    CHECK_FALSE(native_presets::componentState(temp.write("other.fxp", fxp(chunk, "Othr")), 0, {})
                    .has_value());
    auto cut = fxp(chunk);
    cut.setSize(cut.getSize() - 10);
    CHECK_FALSE(native_presets::componentState(temp.write("cut.fxp", cut), 0, {}).has_value());
}

TEST_CASE("A Vital library takes its packs apart", "[devices][native-presets]") {
    const TempFolder temp;
    const auto json = bytesOf(R"({"author":"Ann \"A\"","comments":"","macro1":"WOBBLE",)"
                              R"("preset_style":"Bass","settings":{"author":"not this"}})");
    const auto file = temp.write("Factory/Presets/Growl.vital", json);

    const auto tree = native_presets::scan(Library::Vital, {{temp.folder, {}}});
    REQUIRE(tree.size() == 1);
    CHECK(tree[0].name == "Factory");
    REQUIRE(tree[0].children.size() == 1);
    CHECK(tree[0].children[0].name == "Growl");
    CHECK(tree[0].children[0].author == "Ann \"A\"");
    CHECK(tree[0].children[0].tags == juce::StringArray{"Bass"});
    CHECK(*native_presets::componentState(file, 0, {}) == json);
}

TEST_CASE("A DX7 bank is a folder of voices, each loading into Dexed's state",
          "[devices][native-presets]") {
    const TempFolder temp;
    const auto file = temp.write("Rom1A.syx", dx7Bank());
    temp.write("not a bank.syx", bytesOf("F0"));

    const auto tree = native_presets::scan(Library::Dexed, {{temp.folder, {}}});
    REQUIRE(tree.size() == 1);
    CHECK(tree[0].name == "Rom1A");
    REQUIRE(tree[0].children.size() == 32);
    CHECK(tree[0].children[3].name == "E.PIANO 1");
    CHECK(tree[0].children[3].item == 3);

    // What Dexed holds: its filter, and a program whose tail is the operator switches.
    juce::MemoryBlock program(161, true);
    static_cast<char*>(program.getData())[160] = 1;
    juce::XmlElement held("dexedState");
    held.setAttribute("cutoff", 0.25);
    juce::NamedValueSet blob;
    blob.set("sysex", juce::var(juce::MemoryBlock(4104, true)));
    blob.set("program", juce::var(program));
    blob.copyToXmlAttributes(*held.createNewChildElement("dexedBlob"));
    const auto current =
        bytesOf("\x01\x02" + held.toString(juce::XmlElement::TextFormat().singleLine()) + "tail");

    const auto state = native_presets::componentState(file, 3, current);
    REQUIRE(state.has_value());
    const auto* bytes = static_cast<const char*>(state->getData());
    CHECK(juce::ByteOrder::littleEndianInt(bytes) == 0x21324356);
    const auto xml = juce::parseXML(juce::String::fromUTF8(bytes + 8));
    REQUIRE(xml != nullptr);
    CHECK(xml->getIntAttribute("currentProgram") == 3);
    CHECK(xml->getDoubleAttribute("cutoff") == 0.25);
    juce::NamedValueSet loaded;
    loaded.setFromXmlAttributes(*xml->getChildByName("dexedBlob"));
    REQUIRE(loaded["program"].getBinaryData() != nullptr);
    const auto& voice = *loaded["program"].getBinaryData();
    REQUIRE(voice.getSize() == 161);
    CHECK(voice[16] == 87);
    CHECK(voice[134] == 4);
    CHECK(voice[145] == 'E');
    CHECK(voice[160] == 1);
    CHECK(*loaded["sysex"].getBinaryData() == dx7Bank());

    CHECK_FALSE(native_presets::componentState(file, 32, current).has_value());
    CHECK_FALSE(native_presets::componentState(file, 3, {}).has_value());
}

TEST_CASE("A Vital patch names its macros, behind the header of the saved chunk",
          "[devices][native-presets]") {
    auto device = hosted("Vital");
    CHECK(native_presets::macroNames(device).empty());

    juce::MemoryOutputStream component;
    component.writeInt(0);
    component << R"({"author":"","macro1":"WOBBLE","macro2":"MACRO 2","macro3":"Air"})";
    juce::XmlElement chunk("VST3PluginState");
    chunk.createNewChildElement("IComponent")
        ->addTextElement(component.getMemoryBlock().toBase64Encoding());
    device.pluginState =
        bytesOf("head" + chunk.toString(juce::XmlElement::TextFormat().singleLine()))
            .toBase64Encoding();

    CHECK(native_presets::macroNames(device) ==
          std::map<int, juce::String>{{1, "WOBBLE"}, {3, "Air"}});
}

TEST_CASE("A DX7 voice becomes the parameters of Dexed 1.1", "[devices][presets]") {
    TempFolder temp;
    const auto file = temp.write("Rom1A.syx", dx7Bank());

    juce::XmlElement held("root");
    auto* parameters = held.createNewChildElement("parameters");
    const auto parameter = [parameters](const juce::String& id, double value) {
        auto* made = parameters->createNewChildElement("PARAM");
        made->setAttribute("id", id);
        made->setAttribute("value", value);
    };
    parameter("cutoff", 0.25);
    for (int op = 1; op <= 6; ++op) {
        for (int i = 1; i <= 4; ++i) {
            parameter("op" + juce::String(op) + "egRate" + juce::String(i), 1);
            parameter("op" + juce::String(op) + "egLevel" + juce::String(i), 1);
        }
        for (const auto* name :
             {"breakpoint", "lScaleDepth", "rScaleDepth", "lKeyScale", "rKeyScale", "rateScaling",
              "ampModeSens", "keyVelocity", "outputLevel", "mode", "frequencyCoarse",
              "frequencyFine", "detune", "on"})
            parameter("op" + juce::String(op) + name, 0);
    }
    for (int i = 1; i <= 4; ++i) {
        parameter("pitchEgRate" + juce::String(i), 1);
        parameter("pitchEgLevel" + juce::String(i), 1);
    }
    for (const auto* name :
         {"algorithm", "feedback", "oscKeySync", "lfoRate", "lfoDelay", "lfoPmDepth", "lfoAmpDepth",
          "lfoKeySync", "lfoWaveform", "pitchModSens", "transpose"})
        parameter(name, 1);
    held.createNewChildElement("cartridge")->setAttribute("program", 9);
    const auto blob = [&held] {
        return bytesOf("\x01\x02" + held.toString(juce::XmlElement::TextFormat().singleLine()) +
                       "tail");
    };

    const auto state = native_presets::componentState(file, 3, blob());
    REQUIRE(state.has_value());
    const auto xml =
        juce::parseXML(juce::String::fromUTF8(static_cast<const char*>(state->getData()) + 8));
    REQUIRE(xml != nullptr);
    const auto value = [&xml](const char* id) {
        return xml->getChildByName("parameters")
            ->getChildByAttribute("id", id)
            ->getDoubleAttribute("value");
    };
    CHECK(value("cutoff") == 0.25);
    // Stored operator 6 first, and shown from 1, around 0 or as they are.
    CHECK(value("op6outputLevel") == 87);
    CHECK(value("op1outputLevel") == 0);
    CHECK(value("algorithm") == 5);
    CHECK(value("op6detune") == -7);
    CHECK(value("transpose") == -24);
    CHECK(value("op6on") == 1);
    const auto* cartridge = xml->getChildByName("cartridge");
    CHECK(cartridge->getIntAttribute("program") == 3);
    CHECK(cartridge->getStringAttribute("voiceName") == "E.PIANO 1");
    juce::MemoryOutputStream bank;
    REQUIRE(juce::Base64::convertFromBase64(bank, cartridge->getStringAttribute("sysex")));
    CHECK(bank.getMemoryBlock() == dx7Bank());

    // Not the names this knows: no half a voice.
    parameters->removeChildElement(parameters->getChildByAttribute("id", "algorithm"), true);
    CHECK_FALSE(native_presets::componentState(file, 3, blob()).has_value());
}

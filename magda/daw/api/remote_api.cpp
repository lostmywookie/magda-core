// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_api.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "../core/PluginParameterConfigStore.hpp"
#include "remote_handlers.hpp"

namespace magda::remote {
namespace {

constexpr int kDefaultMaxStringLength = 16 * 1024;
constexpr int kDefaultMaxArrayItems = 4096;

bool schemaDeclaresType(const juce::var& schema, const char* expected) {
    auto* object = schema.getDynamicObject();
    if (object == nullptr)
        return false;
    const auto type = object->getProperty("type");
    if (type.isString())
        return type.toString() == expected;
    if (auto* types = type.getArray()) {
        const auto namesExpected = [&expected](const juce::var& candidate) {
            return candidate.toString() == expected;
        };
        return std::ranges::any_of(*types, namesExpected);
    }
    return false;
}

// Every integer field is bounded to the C++ int range so an int64 value can
// never truncate on decode; ids additionally get a non-negative floor so a
// negative int64 cannot alias a valid id through modular wrap. Explicit
// bounds are honoured (the -1 index sentinels declare minimum -1), and const
// and enum schemas already pin their values (the master track sentinel -2
// uses an explicit const/anyOf form), so those are left untouched.
void applyIntegerBounds(juce::var schema, const juce::String& propertyName = {}) {
    auto* object = schema.getDynamicObject();
    if (object == nullptr)
        return;

    if (schemaDeclaresType(schema, "integer") && !object->hasProperty("const") &&
        !object->hasProperty("enum")) {
        const bool isId =
            propertyName == "id" || propertyName.endsWith("Id") || propertyName.endsWith("Ids");
        if (!object->hasProperty("minimum"))
            object->setProperty("minimum", isId ? 0 : std::numeric_limits<int>::min());
        if (!object->hasProperty("maximum"))
            object->setProperty("maximum", std::numeric_limits<int>::max());
    }

    if (auto* properties = object->getProperty("properties").getDynamicObject())
        for (const auto& property : properties->getProperties())
            applyIntegerBounds(property.value, property.name.toString());

    const auto items = object->getProperty("items");
    if (!items.isVoid())
        applyIntegerBounds(items, propertyName);

    for (const char* keyword : {"anyOf", "oneOf"})
        if (auto* alternatives = object->getProperty(keyword).getArray())
            for (auto& alternative : *alternatives)
                applyIntegerBounds(alternative, propertyName);
}

// Blanket DoS caps for request payloads. Response schemas must stay valid for
// anything the model can hold (a dense MIDI clip easily exceeds 4096 notes),
// so these defaults are applied to operation input schemas only; output
// collections carry explicit caps where a real limit exists.
void applyRequestLimits(juce::var schema) {
    auto* object = schema.getDynamicObject();
    if (object == nullptr)
        return;

    if (schemaDeclaresType(schema, "string") && !object->hasProperty("maxLength"))
        object->setProperty("maxLength", kDefaultMaxStringLength);
    if (schemaDeclaresType(schema, "array") && !object->hasProperty("maxItems"))
        object->setProperty("maxItems", kDefaultMaxArrayItems);

    if (auto* properties = object->getProperty("properties").getDynamicObject())
        for (const auto& property : properties->getProperties())
            applyRequestLimits(property.value);

    const auto items = object->getProperty("items");
    if (!items.isVoid())
        applyRequestLimits(items);

    for (const char* keyword : {"anyOf", "oneOf"})
        if (auto* alternatives = object->getProperty(keyword).getArray())
            for (auto& alternative : *alternatives)
                applyRequestLimits(alternative);
}

juce::var parseSchema(const char* json) {
    auto schema = juce::JSON::parse(juce::String::fromUTF8(json));
    applyIntegerBounds(schema);
    return schema;
}

juce::var emptyObjectSchema() {
    return parseSchema(R"json({
        "type":"object","properties":{},"additionalProperties":false
    })json");
}

juce::var arraySchema(const juce::var& itemSchema) {
    auto* schema = new juce::DynamicObject();
    schema->setProperty("type", "array");
    schema->setProperty("items", itemSchema);
    return schema;
}

const juce::var& midiNoteSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "note":{"type":"integer","minimum":0,"maximum":127},
            "velocity":{"type":"integer","minimum":0,"maximum":127},
            "startBeat":{"type":"number","minimum":0},
            "lengthBeats":{"type":"number","exclusiveMinimum":0}
        },
        "required":["note","velocity","startBeat","lengthBeats"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& midiEventSchema() {
    static const auto value = parseSchema(R"json({"oneOf":[
        {"type":"object","properties":{
            "id":{"type":"integer","minimum":1},
            "type":{"type":"string","const":"note"},
            "note":{"type":"integer","minimum":0,"maximum":127},
            "velocity":{"type":"integer","minimum":1,"maximum":127},
            "beat":{"type":"number","minimum":0},
            "lengthBeats":{"type":"number","exclusiveMinimum":0},
            "keyswitch":{"type":"boolean"}},
         "required":["id","type","note","velocity","beat","lengthBeats","keyswitch"],
         "additionalProperties":false},
        {"type":"object","properties":{
            "id":{"type":"integer","minimum":1},
            "type":{"type":"string","const":"controlChange"},
            "controller":{"type":"integer","minimum":0,"maximum":127},
            "value":{"type":"integer","minimum":0,"maximum":127},
            "beat":{"type":"number","minimum":0}},
         "required":["id","type","controller","value","beat"],
         "additionalProperties":false},
        {"type":"object","properties":{
            "id":{"type":"integer","minimum":1},
            "type":{"type":"string","const":"pitchBend"},
            "value":{"type":"integer","minimum":0,"maximum":16383},
            "beat":{"type":"number","minimum":0}},
         "required":["id","type","value","beat"],"additionalProperties":false},
        {"type":"object","properties":{
            "id":{"type":"integer","minimum":1},
            "type":{"type":"string","const":"channelPressure"},
            "value":{"type":"integer","minimum":0,"maximum":127},
            "beat":{"type":"number","minimum":0}},
         "required":["id","type","value","beat"],"additionalProperties":false},
        {"type":"object","properties":{
            "id":{"type":"integer","minimum":1},
            "type":{"type":"string","const":"polyAftertouch"},
            "note":{"type":"integer","minimum":0,"maximum":127},
            "value":{"type":"integer","minimum":0,"maximum":127},
            "beat":{"type":"number","minimum":0}},
         "required":["id","type","note","value","beat"],"additionalProperties":false}
    ]})json");
    return value;
}

const juce::var& midiEventCreateSchema() {
    static const auto value = parseSchema(R"json({"oneOf":[
        {"type":"object","properties":{
            "type":{"type":"string","const":"note"},
            "note":{"type":"integer","minimum":0,"maximum":127},
            "velocity":{"type":"integer","minimum":1,"maximum":127},
            "beat":{"type":"number","minimum":0},
            "lengthBeats":{"type":"number","exclusiveMinimum":0},
            "keyswitch":{"type":"boolean"}},
         "required":["type","note","velocity","beat","lengthBeats"],
         "additionalProperties":false},
        {"type":"object","properties":{
            "type":{"type":"string","const":"controlChange"},
            "controller":{"type":"integer","minimum":0,"maximum":127},
            "value":{"type":"integer","minimum":0,"maximum":127},
            "beat":{"type":"number","minimum":0}},
         "required":["type","controller","value","beat"],
         "additionalProperties":false},
        {"type":"object","properties":{
            "type":{"type":"string","const":"pitchBend"},
            "value":{"type":"integer","minimum":0,"maximum":16383},
            "beat":{"type":"number","minimum":0}},
         "required":["type","value","beat"],"additionalProperties":false},
        {"type":"object","properties":{
            "type":{"type":"string","const":"channelPressure"},
            "value":{"type":"integer","minimum":0,"maximum":127},
            "beat":{"type":"number","minimum":0}},
         "required":["type","value","beat"],"additionalProperties":false},
        {"type":"object","properties":{
            "type":{"type":"string","const":"polyAftertouch"},
            "note":{"type":"integer","minimum":0,"maximum":127},
            "value":{"type":"integer","minimum":0,"maximum":127},
            "beat":{"type":"number","minimum":0}},
         "required":["type","note","value","beat"],"additionalProperties":false}
    ]})json");
    return value;
}

juce::var midiEventMutationInputSchema(const juce::var& eventSchema, bool allowEmpty) {
    auto schema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "clipId":{"type":"integer","minimum":0},
            "events":{"type":"array","maxItems":4096,"items":{}}
        },
        "required":["clipId","events"],"additionalProperties":false
    })json");
    auto* events = schema["properties"]["events"].getDynamicObject();
    events->setProperty("items", eventSchema);
    if (!allowEmpty)
        events->setProperty("minItems", 1);
    return schema;
}

const juce::var& projectSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "open":{"type":"boolean"},
            "path":{"type":["string","null"]},
            "name":{"type":"string"},
            "tempo":{"type":"number","minimum":20,"maximum":400},
            "timeSignatureNumerator":{"type":"integer","minimum":1,"maximum":32},
            "timeSignatureDenominator":{"type":"integer","enum":[1,2,4,8,16,32]},
            "sampleRate":{"type":"number","exclusiveMinimum":0},
            "timelineLengthBars":{"type":"integer","minimum":1},
            "keyRoot":{"type":"integer","minimum":-1,"maximum":11},
            "keyQuality":{"type":"string","enum":["major","minor"]},
            "loopEnabled":{"type":"boolean"},
            "loopStartBeats":{"type":"number","minimum":0},
            "loopEndBeats":{"type":"number","minimum":0},
            "dirty":{"type":"boolean"},
            "hasSaveTarget":{"type":"boolean"}
        },
        "required":["open","path","name","tempo","timeSignatureNumerator","timeSignatureDenominator",
                    "sampleRate","timelineLengthBars","keyRoot","keyQuality","loopEnabled",
                    "loopStartBeats","loopEndBeats","dirty","hasSaveTarget"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& trackSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "id":{"anyOf":[{"type":"integer","const":-2},
                           {"type":"integer","minimum":0}]},
            "type":{"type":"string","enum":["audio","group","aux","master","multi_out","chord","pad","separator"]},
            "name":{"type":"string"},
            "colourArgb":{"type":"integer","minimum":0,"maximum":4294967295},
            "parentId":{"type":["integer","null"]},
            "childIds":{"type":"array","items":{"type":"integer","minimum":0}},
            "volume":{"type":"number","minimum":0},
            "pan":{"type":"number","minimum":-1,"maximum":1},
            "muted":{"type":"boolean"},
            "soloed":{"type":"boolean"},
            "recordArmed":{"type":"boolean"},
            "recordTarget":{"type":"boolean"},
            "inputMonitor":{"type":"string","enum":["off","in","auto"]},
            "monitoring":{"type":"boolean"},
            "frozen":{"type":"boolean"},
            "audioInputDevice":{"type":"string"},
            "midiInputDevice":{"type":"string"},
            "audioOutputDevice":{"type":"string"},
            "midiOutputDevice":{"type":"string"}
        },
        "required":["id","type","name","colourArgb","parentId","childIds","volume","pan",
                    "muted","soloed","recordArmed","recordTarget","inputMonitor","monitoring",
                    "frozen","audioInputDevice",
                    "midiInputDevice","audioOutputDevice","midiOutputDevice"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& routingEndpointSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "id":{"type":"string"},
            "name":{"type":"string"},
            "media":{"type":"string","enum":["audio","midi"]},
            "direction":{"type":"string","enum":["input","output"]},
            "kind":{"type":"string","enum":["none","hardware","track","master","all_midi_inputs"]},
            "available":{"type":"boolean"},
            "channelCount":{"type":"integer","minimum":0},
            "trackId":{"type":["integer","null"],"minimum":0}
        },
        "required":["id","name","media","direction","kind","available","channelCount","trackId"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& trackRoutingSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "trackId":{"type":"integer","minimum":0},
            "audioInputEndpointId":{"type":"string"},
            "midiInputEndpointId":{"type":"string"},
            "audioOutputEndpointId":{"type":"string"},
            "midiOutputEndpointId":{"type":"string"},
            "midiInputChannel":{"type":"integer","minimum":0,"maximum":16},
            "midiOutputChannel":{"type":"integer","minimum":0,"maximum":16},
            "recordArmed":{"type":"boolean"},
            "inputMonitor":{"type":"string","enum":["off","in","auto"]}
        },
        "required":["trackId","audioInputEndpointId","midiInputEndpointId",
                    "audioOutputEndpointId","midiOutputEndpointId","midiInputChannel",
                    "midiOutputChannel","recordArmed","inputMonitor"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& droppedRoutingConnectionSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "trackId":{"type":"integer","minimum":0},
            "field":{"type":"string","enum":["audioInputEndpointId","midiInputEndpointId",
                                                   "audioOutputEndpointId","midiOutputEndpointId"]},
            "endpointId":{"type":"string","minLength":1},
            "reason":{"type":"string","enum":["replaced_by_requested_route"]}
        },
        "required":["trackId","field","endpointId","reason"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& trackSendSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "id":{"type":"string","minLength":1},
            "sourceTrackId":{"type":"integer","minimum":0},
            "destinationEndpointId":{"type":"string","minLength":1},
            "level":{"type":"number","minimum":0,"maximum":1},
            "enabled":{"type":"boolean"},
            "position":{"type":"string","enum":["pre_fader","post_fader"]}
        },
        "required":["id","sourceTrackId","destinationEndpointId","level","enabled","position"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& invalidatedSendConnectionSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "sendId":{"type":"string","minLength":1},
            "destinationEndpointId":{"type":"string","minLength":1},
            "reason":{"type":"string","enum":["destination_replaced","send_removed"]}
        },
        "required":["sendId","destinationEndpointId","reason"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& chordEntrySchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "clipId":{"type":"integer","minimum":0},
            "clipBeat":{"type":"number","minimum":0},
            "startBeat":{"type":"number","minimum":0},
            "lengthBeats":{"type":"number","exclusiveMinimum":0},
            "name":{"type":"string"}
        },
        "required":["clipId","clipBeat","startBeat","lengthBeats","name"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& chordTrackSchema() {
    static const auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "track":{"anyOf":[{}, {"type":"null"}]},
                "chords":{"type":"array","items":{}}
            },
            "required":["track","chords"],
            "additionalProperties":false
        })json");
        schema["properties"]["track"]["anyOf"].getArray()->set(0, trackSchema());
        schema["properties"]["chords"].getDynamicObject()->setProperty("items", chordEntrySchema());
        return schema;
    }();
    return value;
}

const juce::var& detectedChordSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "startBeat":{"type":"number","minimum":0},
            "lengthBeats":{"type":"number","exclusiveMinimum":0},
            "root":{"type":"string","enum":["C","C#","D","D#","E","F","F#","G","G#","A","A#","B"]},
            "quality":{"type":"string","minLength":1,"maxLength":32},
            "name":{"type":"string","minLength":1},
            "confidence":{"type":"number","minimum":0,"maximum":1},
            "warnings":{"type":"array","items":{"type":"string","enum":[
                "partial_match","missing_chord_tones","extra_pitch_classes"]}}
        },
        "required":["startBeat","lengthBeats","root","quality","name","confidence","warnings"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& chordDetectionResultSchema() {
    static const auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "sourceClipId":{"type":"integer","minimum":0},
                "startBeat":{"type":"number","minimum":0},
                "endBeat":{"type":"number","exclusiveMinimum":0},
                "chords":{"type":"array","maxItems":256,"items":{}},
                "warnings":{"type":"array","items":{"type":"string","enum":["no_supported_chords"]}}
            },
            "required":["sourceClipId","startBeat","endBeat","chords","warnings"],
            "additionalProperties":false
        })json");
        schema["properties"]["chords"].getDynamicObject()->setProperty("items",
                                                                       detectedChordSchema());
        return schema;
    }();
    return value;
}

const juce::var& trackPresetSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "id":{"type":"string"},
            "name":{"type":"string"},
            "category":{"type":"string"}
        },
        "required":["id","name","category"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& clipSchema() {
    static auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "id":{"type":"integer","minimum":0},
                "trackId":{"type":"integer","minimum":0},
                "type":{"type":"string","enum":["audio","midi"]},
                "view":{"type":"string","enum":["arrangement","session"]},
                "name":{"type":"string"},
                "colourArgb":{"type":"integer","minimum":0,"maximum":4294967295},
                "startBeat":{"type":"number","minimum":0},
                "lengthBeats":{"type":"number","minimum":0},
                "enabled":{"type":"boolean"},
                "sceneIndex":{"type":["integer","null"],"minimum":0},
                "launchMode":{"type":"string","enum":["trigger","toggle"]},
                "launchQuantize":{"type":"string","enum":["none","8_bars","4_bars","2_bars",
                    "1_bar","1/2","1/4","1/8","1/16"]},
                "followAction":{"type":"string","enum":["none","next","previous","random","stop","again"]},
                "followActionDelayBeats":{"type":"number","minimum":0,"maximum":1000000},
                "followActionLoopCount":{"type":"integer","minimum":1,"maximum":100000},
                "notes":{"type":"array","maxItems":100000},
                "midiEvents":{"type":"array","maxItems":100000},
                "audio":{
                    "type":["object","null"],
                    "properties":{
                        "playback":{"type":"string","enum":["free","beat"]},
                        "looping":{"type":"boolean"},
                        "tempo":{"type":"number","minimum":0},
                        "tempoFrom":{"type":"string",
                            "enum":["none","fileMetadata","analysis","user","project"]},
                        "speedRatio":{"type":"number","minimum":0},
                        "volumeDb":{"type":"number","minimum":-100,"maximum":0},
                        "gainDb":{"type":"number","minimum":0,"maximum":24},
                        "source":{
                            "type":["object","null"],
                            "properties":{
                                "path":{"type":"string"},
                                "sampleRate":{"type":"number","minimum":0},
                                "lengthSeconds":{"type":"number","minimum":0}
                            },
                            "required":["path","sampleRate","lengthSeconds"],
                            "additionalProperties":false
                        },
                        "sourceStartSeconds":{"type":"number","minimum":0},
                        "sourceLengthSeconds":{"type":"number","minimum":0},
                        "fadeInSeconds":{"type":"number","minimum":0},
                        "fadeOutSeconds":{"type":"number","minimum":0},
                        "fadeInCurve":{"type":"string","enum":["linear","convex","concave","s_curve"]},
                        "fadeOutCurve":{"type":"string","enum":["linear","convex","concave","s_curve"]},
                        "autoCrossfade":{"type":"boolean"},
                        "gainEnvelope":{"type":"array","items":{
                            "type":"object",
                            "properties":{
                                "sourceSeconds":{"type":"number","minimum":0},
                                "gainDb":{"type":"number","minimum":-60,"maximum":6},
                                "curve":{"type":"string","enum":["linear","bezier","step","hard_corner"]}
                            },
                            "required":["sourceSeconds","gainDb","curve"],
                            "additionalProperties":false
                        }}
                    },
                    "required":["playback","looping","tempo","tempoFrom","speedRatio","volumeDb",
                                "gainDb","source","sourceStartSeconds","sourceLengthSeconds",
                                "fadeInSeconds","fadeOutSeconds","fadeInCurve","fadeOutCurve",
                                "autoCrossfade","gainEnvelope"],
                    "additionalProperties":false
                }
            },
            "required":["id","trackId","type","view","name","colourArgb","startBeat","lengthBeats",
                        "enabled","sceneIndex","launchMode","launchQuantize","followAction",
                        "followActionDelayBeats","followActionLoopCount","notes","midiEvents",
                        "audio"],
            "additionalProperties":false
        })json");
        schema.getDynamicObject()
            ->getProperty("properties")
            .getDynamicObject()
            ->getProperty("notes")
            .getDynamicObject()
            ->setProperty("items", midiNoteSchema());
        schema.getDynamicObject()
            ->getProperty("properties")
            .getDynamicObject()
            ->getProperty("midiEvents")
            .getDynamicObject()
            ->setProperty("items", midiEventSchema());
        return schema;
    }();
    return value;
}

const juce::var& remoteJobSchema();

/// A clip written at once, or the job that writes it after a render (#3345).
const juce::var& clipOrJobSchema() {
    static const auto value = [] {
        auto* object = new juce::DynamicObject();
        object->setProperty("type", "object");
        object->setProperty("oneOf", juce::Array<juce::var>{clipSchema(), remoteJobSchema()});
        return juce::var(object);
    }();
    return value;
}

const juce::var& clipDestinationSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "oneOf":[
            {
                "type":"object",
                "properties":{
                    "view":{"type":"string","const":"arrangement"},
                    "trackId":{"type":"integer","minimum":0},
                    "startBeat":{"type":"number","minimum":0}
                },
                "required":["view","trackId","startBeat"],
                "additionalProperties":false
            },
            {
                "type":"object",
                "properties":{
                    "view":{"type":"string","const":"session"},
                    "trackId":{"type":"integer","minimum":0},
                    "sceneId":{"type":"integer","minimum":0},
                    "occupiedPolicy":{"type":"string","enum":["fail","swap","replace"]}
                },
                "required":["view","trackId","sceneId","occupiedPolicy"],
                "additionalProperties":false
            }
        ]
    })json");
    return value;
}

// The oneOf admits one scope per path: track level, a top-level device, or a stepped route (#3509).
const juce::var& devicePathSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "trackId":{"anyOf":[{"type":"integer","const":-2},
                                {"type":"integer","minimum":0}]},
            "section":{"type":"string","enum":["fx","post_fx","mixer_analysis"]},
            "trackLevel":{"type":"boolean"},
            "topLevelDeviceId":{"type":["integer","null"],"minimum":0},
            "steps":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "type":{"type":"string","enum":["rack","chain","device","pad_rack","pad_chain"]},
                    "id":{"type":"integer","minimum":0}
                },
                "required":["type","id"],
                "additionalProperties":false
            }}
        },
        "required":["trackId","section","trackLevel","topLevelDeviceId","steps"],
        "oneOf":[
            {"properties":{"trackLevel":{"const":true},"section":{"const":"fx"},
                           "topLevelDeviceId":{"type":"null"},"steps":{"maxItems":0}}},
            {"properties":{"trackLevel":{"const":false},"section":{"const":"fx"},
                           "topLevelDeviceId":{"type":"integer"},"steps":{"maxItems":0}}},
            {"properties":{"trackLevel":{"const":false},"topLevelDeviceId":{"type":"null"}}}
        ],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& sidechainViewSchema() {
    static auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "ownerPath":{},
                "ownerType":{"type":"string","enum":["device","rack"]},
                "supportedTypes":{"type":"array","items":{"type":"string","enum":["audio","midi"]}},
                "audioChannels":{"type":"integer","minimum":0},
                "supportedTapPoints":{"type":"array","items":{"type":"string","enum":["preFx","postFx","postFader"]}},
                "supportsGain":{"type":"boolean"},
                "gainDbMin":{"type":"number"},
                "gainDbMax":{"type":"number"},
                "supportsListen":{"type":"boolean"},
                "supportsKeyFilter":{"type":"boolean"},
                "supportsNoteRange":{"type":"boolean"},
                "supportedChannelMappings":{"type":"array","items":{"type":"string","enum":["automatic"]}},
                "sourceEndpointId":{"type":["string","null"]},
                "type":{"type":"string","enum":["none","audio","midi"]},
                "tapPoint":{"type":"string","enum":["preFx","postFx","postFader"]},
                "gainDb":{"type":"number"},
                "enabled":{"type":"boolean"},
                "listen":{"type":"boolean"},
                "highPassEnabled":{"type":"boolean"},
                "highPassHz":{"type":"number"},
                "lowPassEnabled":{"type":"boolean"},
                "lowPassHz":{"type":"number"},
                "noteLow":{"type":"integer","minimum":0,"maximum":127},
                "noteHigh":{"type":"integer","minimum":0,"maximum":127},
                "channelMapping":{"type":"string","enum":["automatic"]}
            },
            "required":["ownerPath","ownerType","supportedTypes","audioChannels",
                        "supportedTapPoints","supportsGain","gainDbMin","gainDbMax",
                        "supportsListen","supportsKeyFilter","supportsNoteRange",
                        "supportedChannelMappings","sourceEndpointId","type",
                        "tapPoint","gainDb","enabled","listen","highPassEnabled","highPassHz",
                        "lowPassEnabled","lowPassHz","noteLow","noteHigh","channelMapping"],
            "additionalProperties":false
        })json");
        schema["properties"].getDynamicObject()->setProperty("ownerPath", devicePathSchema());
        return schema;
    }();
    return value;
}

const juce::var& referenceAddressSchema() {
    static const auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "kind":{"type":"string","enum":["track","device","parameter","automation_lane",
                    "macro","macro_link","modulator","modulator_link","controller_binding",
                    "sidechain","routing"]},
                "trackId":{"type":["integer","null"],"minimum":-2},
                "devicePath":{"anyOf":[{}, {"type":"null"}]},
                "automationLaneId":{"type":["integer","null"],"minimum":0},
                "macroId":{"type":["integer","null"],"minimum":0},
                "modId":{"type":["integer","null"],"minimum":0},
                "linkIndex":{"type":["integer","null"],"minimum":0},
                "parameterIndex":{"type":["integer","null"],"minimum":0},
                "parameterStableId":{"type":"string"},
                "bindingId":{"type":"string"},
                "route":{"anyOf":[
                    {"type":"string","enum":["audio_input","midi_input","send","multi_output",
                        "track_volume","track_pan","tempo"]},
                    {"type":"null"}]},
                "routeIndex":{"type":["integer","null"],"minimum":0}
            },
            "required":["kind","trackId","devicePath","automationLaneId","macroId","modId",
                "linkIndex","parameterIndex","parameterStableId","bindingId","route","routeIndex"],
            "additionalProperties":false
        })json");
        auto* alternatives = schema["properties"]["devicePath"]["anyOf"].getArray();
        alternatives->set(0, devicePathSchema());
        return schema;
    }();
    return value;
}

const juce::var& referenceImpactEntrySchema() {
    static const auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "referenceKind":{"type":"string","enum":["automation","macro_link",
                    "modulator_link","controller_binding","sidechain","routing"]},
                "source":{},"target":{},
                "reason":{"type":"string","enum":["policy_preserve","stable_identity_match",
                    "policy_drop","policy_reject","no_proven_remap","missing_stable_identity",
                    "stable_identity_mismatch"]}
            },
            "required":["referenceKind","source","target","reason"],
            "additionalProperties":false
        })json");
        auto* properties = schema["properties"].getDynamicObject();
        properties->setProperty("source", referenceAddressSchema());
        properties->setProperty("target", referenceAddressSchema());
        return schema;
    }();
    return value;
}

const juce::var& remappedReferenceSchema() {
    static const auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "referenceKind":{"type":"string","enum":["automation","macro_link",
                    "modulator_link","controller_binding","sidechain","routing"]},
                "source":{},"target":{},"newTarget":{},
                "reason":{"type":"string","const":"stable_identity_match"}
            },
            "required":["referenceKind","source","target","newTarget","reason"],
            "additionalProperties":false
        })json");
        auto* properties = schema["properties"].getDynamicObject();
        properties->setProperty("source", referenceAddressSchema());
        properties->setProperty("target", referenceAddressSchema());
        properties->setProperty("newTarget", referenceAddressSchema());
        return schema;
    }();
    return value;
}

const juce::var& referenceImpactResultSchemaValue() {
    static const auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "preservedReferences":{"type":"array"},
                "remappedReferences":{"type":"array"},
                "droppedReferences":{"type":"array"},
                "rejectedReferences":{"type":"array"}
            },
            "required":["preservedReferences","remappedReferences","droppedReferences",
                "rejectedReferences"],
            "additionalProperties":false
        })json");
        auto* properties = schema["properties"].getDynamicObject();
        properties->getProperty("preservedReferences")
            .getDynamicObject()
            ->setProperty("items", referenceImpactEntrySchema());
        properties->getProperty("remappedReferences")
            .getDynamicObject()
            ->setProperty("items", remappedReferenceSchema());
        properties->getProperty("droppedReferences")
            .getDynamicObject()
            ->setProperty("items", referenceImpactEntrySchema());
        properties->getProperty("rejectedReferences")
            .getDynamicObject()
            ->setProperty("items", referenceImpactEntrySchema());
        return schema;
    }();
    return value;
}

const juce::var& deviceSchema() {
    static auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "id":{"type":"integer","minimum":0},
                "trackId":{"type":"integer","minimum":0},
                "rackId":{"type":["integer","null"]},
                "chainId":{"type":["integer","null"]},
                "devicePath":{},
                "name":{"type":"string"},
                "type":{"type":"string","enum":["instrument","effect","midi","analysis"]},
                "format":{"type":"string","enum":["vst3","au","lv2","internal"]},
                "instrument":{"type":"boolean"},
                "bypassed":{"type":"boolean"},
                "gainDb":{"type":"number"},
                "presetName":{"type":"string"},
                "sidechain":{
                    "type":"object",
                    "properties":{
                        "port":{"type":"string","enum":["none","audio","midi"]},
                        "portChannels":{"type":"integer","minimum":0},
                        "type":{"type":"string","enum":["none","audio","midi"]},
                        "sourceTrackId":{"type":["integer","null"]},
                        "tapPoint":{"type":"string","enum":["preFx","postFx","postFader"]},
                        "gainDb":{"type":"number"},
                        "listen":{"type":"boolean"}
                    },
                    "required":["port","portChannels","type","sourceTrackId","tapPoint","gainDb",
                                "listen"],
                    "additionalProperties":false
                }
            },
            "required":["id","trackId","rackId","chainId","devicePath","name","type","format",
                        "instrument","bypassed","gainDb","presetName","sidechain"],
            "additionalProperties":false
        })json");
        schema["properties"].getDynamicObject()->setProperty("devicePath", devicePathSchema());
        return schema;
    }();
    return value;
}

/// A chain's zones (#1808): every field, as chains report them.
const char* const kZoneSchema = R"json({
    "type":"object",
    "properties":{
        "keyLow":{"type":"integer","minimum":0,"maximum":127},
        "keyHigh":{"type":"integer","minimum":0,"maximum":127},
        "keyFadeLow":{"type":"integer","minimum":0,"maximum":127},
        "keyFadeHigh":{"type":"integer","minimum":0,"maximum":127},
        "velocityLow":{"type":"integer","minimum":1,"maximum":127},
        "velocityHigh":{"type":"integer","minimum":1,"maximum":127},
        "velocityFadeLow":{"type":"integer","minimum":0,"maximum":127},
        "velocityFadeHigh":{"type":"integer","minimum":0,"maximum":127},
        "selectorLow":{"type":"integer","minimum":0,"maximum":127},
        "selectorHigh":{"type":"integer","minimum":0,"maximum":127},
        "selectorFadeLow":{"type":"integer","minimum":0,"maximum":127},
        "selectorFadeHigh":{"type":"integer","minimum":0,"maximum":127},
        "roundRobin":{"type":"boolean"}
    },
    "additionalProperties":false
})json";

const juce::var& chainZonesSchema() {
    static const auto value = [] {
        auto schema = parseSchema(kZoneSchema);
        juce::Array<juce::var> required;
        for (const auto& property : schema["properties"].getDynamicObject()->getProperties())
            required.add(property.name.toString());
        schema.getDynamicObject()->setProperty("required", required);
        return schema;
    }();
    return value;
}

const juce::var& chainZonesPatchSchema() {
    static const auto value = parseSchema(kZoneSchema);
    return value;
}

const juce::var& chainSchema() {
    static const auto value = [] {
        auto schema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "id":{"type":"integer","minimum":0},
            "rackId":{"type":"integer","minimum":0},
            "nodePath":{},
            "name":{"type":"string"},
            "outputIndex":{"type":"integer","minimum":0},
            "muted":{"type":"boolean"},
            "solo":{"type":"boolean"},
            "bypassed":{"type":"boolean"},
            "volumeDb":{"type":"number"},
            "pan":{"type":"number","minimum":-1,"maximum":1},
            "zones":{},
            "deviceIds":{"type":"array","items":{"type":"integer","minimum":0}},
            "nestedRackIds":{"type":"array","items":{"type":"integer","minimum":0}}
        },
        "required":["id","rackId","nodePath","name","outputIndex","muted","solo","bypassed","volumeDb",
                    "pan","zones","deviceIds","nestedRackIds"],
        "additionalProperties":false
    })json");
        schema["properties"].getDynamicObject()->setProperty("nodePath", devicePathSchema());
        schema["properties"].getDynamicObject()->setProperty("zones", chainZonesSchema());
        return schema;
    }();
    return value;
}

const juce::var& rackSchema() {
    static const auto value = [] {
        auto schema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "id":{"type":"integer","minimum":0},
            "trackId":{"type":"integer","minimum":0},
            "parentRackId":{"type":["integer","null"]},
            "parentChainId":{"type":["integer","null"]},
            "nodePath":{},
            "name":{"type":"string"},
            "bypassed":{"type":"boolean"},
            "volumeDb":{"type":"number"},
            "pan":{"type":"number","minimum":-1,"maximum":1},
            "chainSelector":{"type":"number","minimum":0,"maximum":127},
            "chainIds":{"type":"array","items":{"type":"integer","minimum":0}}
        },
        "required":["id","trackId","parentRackId","parentChainId","nodePath","name","bypassed",
                    "volumeDb","pan","chainSelector","chainIds"],
        "additionalProperties":false
    })json");
        schema["properties"].getDynamicObject()->setProperty("nodePath", devicePathSchema());
        return schema;
    }();
    return value;
}

const juce::var& padSchema();

const juce::var& deviceGraphSchema() {
    static auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "devices":{"type":"array"},
                "racks":{"type":"array"},
                "chains":{"type":"array"},
                "pads":{"type":"array"}
            },
            "required":["devices","racks","chains","pads"],
            "additionalProperties":false
        })json");
        auto* properties = schema["properties"].getDynamicObject();
        properties->getProperty("devices").getDynamicObject()->setProperty("items", deviceSchema());
        properties->getProperty("racks").getDynamicObject()->setProperty("items", rackSchema());
        properties->getProperty("chains").getDynamicObject()->setProperty("items", chainSchema());
        properties->getProperty("pads").getDynamicObject()->setProperty("items", padSchema());
        return schema;
    }();
    return value;
}

const juce::var& padSchema() {
    static auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "gridPath":{},
                "index":{"type":"integer","minimum":0,"maximum":63},
                "midiNote":{"type":"integer","minimum":0,"maximum":127},
                "populated":{"type":"boolean"},
                "chainId":{"type":["integer","null"],"minimum":0},
                "chainPath":{"type":["object","null"]},
                "lowNote":{"type":"integer","minimum":0,"maximum":127},
                "highNote":{"type":"integer","minimum":0,"maximum":127},
                "rootNote":{"type":"integer","minimum":0,"maximum":127},
                "name":{"type":"string"},
                "levelDb":{"type":"number"},
                "pan":{"type":"number","minimum":-1,"maximum":1},
                "muted":{"type":"boolean"},
                "solo":{"type":"boolean"},
                "bypassed":{"type":"boolean"},
                "channelTrackId":{"type":["integer","null"]},
                "devicePaths":{"type":"array"}
            },
            "required":["gridPath","index","midiNote","populated","chainId","chainPath","lowNote",
                        "highNote","rootNote","name","levelDb","pan","muted","solo",
                        "bypassed","channelTrackId","devicePaths"],
            "additionalProperties":false
        })json");
        auto* properties = schema["properties"].getDynamicObject();
        properties->setProperty("gridPath", devicePathSchema());
        properties->getProperty("devicePaths")
            .getDynamicObject()
            ->setProperty("items", devicePathSchema());
        return schema;
    }();
    return value;
}

const juce::var& deviceParameterSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "index":{"type":"integer","minimum":0},
            "stableId":{"type":"string"},
            "name":{"type":"string"},
            "unit":{"type":"string"},
            "minValue":{"type":"number"},
            "maxValue":{"type":"number"},
            "defaultValue":{"type":"number"},
            "currentValue":{"type":"number"},
            "normalizedValue":{"type":"number","minimum":0,"maximum":1},
            "scale":{"type":"string",
                     "enum":["linear","logarithmic","exponential","discrete","boolean","fader_db"]},
            "choices":{"type":"array","items":{"type":"string"}},
            "visible":{"type":"boolean"},
            "miniMixer":{"type":"boolean"},
            "aiAgentEnabled":{"type":"boolean"}
        },
        "required":["index","stableId","name","unit","minValue","maxValue","defaultValue",
                    "currentValue","normalizedValue","scale","choices","visible","miniMixer",
                    "aiAgentEnabled"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& deviceModSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "modId":{"type":"integer","minimum":0},
            "name":{"type":"string"},
            "type":{"type":"string","enum":["lfo","envelope","random","follower"]},
            "waveform":{"type":"string","enum":["sine","triangle","square","saw","reverse_saw","custom"]},
            "enabled":{"type":"boolean"},
            "rate":{"type":"number"},
            "tempoSync":{"type":"boolean"},
            "syncDivision":{"type":"integer"},
            "oneShot":{"type":"boolean"},
            "triggerMode":{"type":"string","enum":["free","transport","midi","audio"]},
            "attackMs":{"type":"number"},
            "decayMs":{"type":"number"},
            "sustain":{"type":"number"},
            "releaseMs":{"type":"number"},
            "links":{"type":"array","items":{
                "type":"object",
                "properties":{"target":{},"amount":{"type":"number"},
                              "bipolar":{"type":"boolean"},"enabled":{"type":"boolean"}},
                "required":["target","amount","bipolar","enabled"],"additionalProperties":false
            }}
        },
        "required":["modId","name","type","waveform","enabled","rate","tempoSync",
                    "syncDivision","oneShot","triggerMode","attackMs","decayMs","sustain",
                    "releaseMs","links"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& deviceMacroSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "macroIndex":{"type":"integer","minimum":0},
            "name":{"type":"string"},
            "value":{"type":"number","minimum":0,"maximum":1},
            "links":{"type":"array","items":{
                "type":"object",
                "properties":{"target":{},"amount":{"type":"number"},
                              "bipolar":{"type":"boolean"}},
                "required":["target","amount","bipolar"],"additionalProperties":false
            }}
        },
        "required":["macroIndex","name","value","links"],"additionalProperties":false
    })json");
    return value;
}

const juce::var& deviceCatalogEntrySchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "catalogId":{"type":"string"},
            "name":{"type":"string"},
            "manufacturer":{"type":"string"},
            "category":{"type":"string"},
            "description":{"type":"string"},
            "format":{"type":"string","enum":["vst3","au","lv2","internal"]},
            "type":{"type":"string","enum":["instrument","effect","midi","analysis"]},
            "instrument":{"type":"boolean"}
        },
        "required":["catalogId","name","manufacturer","category","description","format","type",
                    "instrument"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& devicePresetSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "id":{"type":"string","minLength":1},
            "name":{"type":"string"},
            "category":{"type":"string"},
            "source":{"type":"string","enum":["magda","plugin"]},
            "tags":{"type":"array","items":{"type":"string"}},
            "author":{"type":"string"}
        },
        "required":["id","name","category","source","tags","author"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& selectionSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "trackId":{"anyOf":[{"type":"null"},{"type":"integer","const":-2},
                                {"type":"integer","minimum":0}]},
            "clipId":{"type":["integer","null"],"minimum":0},
            "clipIds":{"type":"array","items":{"type":"integer","minimum":0}},
            "automationLaneId":{"type":["integer","null"],"minimum":0},
            "automationClipId":{"type":["integer","null"],"minimum":0},
            "noteClipId":{"type":["integer","null"],"minimum":0},
            "noteIndices":{"type":"array","items":{"type":"integer","minimum":0}}
        },
        "required":["trackId","clipId","clipIds","automationLaneId","automationClipId",
                    "noteClipId","noteIndices"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& transportSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "playing":{"type":"boolean"},
            "recording":{"type":"boolean"},
            "loopEnabled":{"type":"boolean"},
            "positionBeats":{"type":"number","minimum":0}
        },
        "required":["playing","recording","loopEnabled","positionBeats"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& sessionSceneSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "id":{"type":"integer","minimum":0},
            "sceneIndex":{"type":"integer","minimum":0},
            "displayIndex":{"type":"integer","minimum":1},
            "name":{"type":"string"},
            "colourArgb":{"type":"integer","minimum":0,"maximum":4294967295}
        },
        "required":["id","sceneIndex","displayIndex","name","colourArgb"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& sessionTrackSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "trackId":{"type":"integer","minimum":0},
            "activeClipId":{"type":["integer","null"],"minimum":0},
            "playbackMode":{"type":"string","enum":["arrangement","session"]}
        },
        "required":["trackId","activeClipId","playbackMode"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& sessionClipLaunchSettingsSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "launchMode":{"type":"string","enum":["trigger","toggle"]},
            "launchQuantize":{"type":"string","enum":["none","8_bars","4_bars","2_bars",
                "1_bar","1/2","1/4","1/8","1/16"]},
            "followAction":{"type":"string","enum":["none","next","previous","random","stop","again"]},
            "followActionDelayBeats":{"type":"number","minimum":0,"maximum":1000000},
            "followActionLoopCount":{"type":"integer","minimum":1,"maximum":100000}
        },
        "required":["launchMode","launchQuantize","followAction","followActionDelayBeats",
                    "followActionLoopCount"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& sessionSlotSchema() {
    static const auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "sceneId":{"type":"integer","minimum":0},
                "sceneIndex":{"type":"integer","minimum":0},
                "clipId":{"type":["integer","null"],"minimum":0},
                "state":{"type":"string","enum":["empty","stopped","queued","playing"]},
                "recordArmed":{"type":"boolean"},
                "recording":{"type":"boolean"},
                "launchSettings":{"anyOf":[{"type":"null"},{}]}
            },
            "required":["trackId","sceneId","sceneIndex","clipId","state","recordArmed",
                        "recording","launchSettings"],
            "additionalProperties":false
        })json");
        schema["properties"]["launchSettings"]["anyOf"].getArray()->set(
            1, sessionClipLaunchSettingsSchema());
        return schema;
    }();
    return value;
}

const juce::var& sessionSchema() {
    static auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "scenes":{"type":"array"},
                "tracks":{"type":"array"},
                "slots":{"type":"array"}
            },
            "required":["scenes","tracks","slots"],
            "additionalProperties":false
        })json");
        schema["properties"]["scenes"].getDynamicObject()->setProperty("items",
                                                                       sessionSceneSchema());
        schema["properties"]["tracks"].getDynamicObject()->setProperty("items",
                                                                       sessionTrackSchema());
        schema["properties"]["slots"].getDynamicObject()->setProperty("items", sessionSlotSchema());
        return schema;
    }();
    return value;
}

const juce::var& sessionRecordingCapabilitiesSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "slotRecording":{"type":"boolean"},
            "performanceCapture":{"type":"boolean"},
            "slotCancellation":{"type":"boolean"},
            "performanceCaptureCancellation":{"type":"boolean"},
            "slotStopStopsTransport":{"type":"boolean"},
            "occupiedSlotPolicies":{"type":"array","items":{"type":"string","enum":["fail"]}}
        },
        "required":["slotRecording","performanceCapture","slotCancellation",
                    "performanceCaptureCancellation","slotStopStopsTransport",
                    "occupiedSlotPolicies"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& automationTargetSchema() {
    static auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "kind":{"type":"string","enum":["plugin_param","device_macro","mod_param",
                    "track_volume","track_pan","send_level","tempo"]},
                "devicePath":{},
                "parameterIndex":{"type":"integer","minimum":-1},
                "modId":{"type":"integer","minimum":-1},
                "modParameterIndex":{"type":"integer","minimum":-1},
                "sendBusIndex":{"type":"integer","minimum":-1}
            },
            "required":["kind","devicePath","parameterIndex","modId","modParameterIndex",
                        "sendBusIndex"],
            "additionalProperties":false
        })json");
        // Edit-scoped targets (tempo) carry no path, so null is permitted.
        auto* nullable = new juce::DynamicObject();
        juce::Array<juce::var> alternatives;
        alternatives.add(parseSchema(R"json({"type":"null"})json"));
        alternatives.add(devicePathSchema());
        nullable->setProperty("anyOf", juce::var(alternatives));
        schema["properties"].getDynamicObject()->setProperty("devicePath", juce::var(nullable));
        return schema;
    }();
    return value;
}

const juce::var& automationPointSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "id":{"type":"integer","minimum":0},
            "beatPosition":{"type":"number","minimum":0},
            "value":{"type":"number","minimum":0,"maximum":1},
            "curve":{"type":"string","enum":["linear","bezier","step","hard_corner"]},
            "realValue":{"type":"number"}
        },
        "required":["id","beatPosition","value","curve","realValue"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& automationPointInputSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "beatPosition":{"type":"number","minimum":0},
            "value":{"type":"number","minimum":0,"maximum":1},
            "realValue":{"type":"number"},
            "curve":{"type":"string","enum":["linear","bezier","step","hard_corner"]}
        },
        "required":["beatPosition","curve"],
        "additionalProperties":false
    })json");
    return value;
}

const juce::var& automationLaneSchema() {
    static auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "id":{"type":"integer","minimum":0},
                "type":{"type":"string","enum":["absolute","clip_based"]},
                "name":{"type":"string"},
                "target":{},
                "points":{"type":"array","maxItems":100000},
                "clipIds":{"type":"array","items":{"type":"integer","minimum":0}},
                "unit":{"type":"string"},
                "minValue":{"type":"number"},
                "maxValue":{"type":"number"},
                "scale":{"type":"string","enum":["linear","logarithmic","exponential","discrete","boolean","fader_db"]}
            },
            "required":["id","type","name","target","points","clipIds","unit","minValue",
                        "maxValue","scale"],
            "additionalProperties":false
        })json");
        auto* properties = schema["properties"].getDynamicObject();
        properties->setProperty("target", automationTargetSchema());
        properties->getProperty("points").getDynamicObject()->setProperty("items",
                                                                          automationPointSchema());
        return schema;
    }();
    return value;
}

const juce::var& automationClipSchema() {
    static auto value = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{
                "id":{"type":"integer","minimum":0},
                "laneId":{"type":"integer","minimum":0},
                "name":{"type":"string"},
                "colourArgb":{"type":"integer","minimum":0,"maximum":4294967295},
                "startBeat":{"type":"number","minimum":0},
                "lengthBeats":{"type":"number","minimum":0.1},
                "looping":{"type":"boolean"},
                "loopLengthBeats":{"type":"number","minimum":0.1},
                "points":{"type":"array","maxItems":100000}
            },
            "required":["id","laneId","name","colourArgb","startBeat","lengthBeats",
                        "looping","loopLengthBeats","points"],
            "additionalProperties":false
        })json");
        schema["properties"]["points"].getDynamicObject()->setProperty("items",
                                                                       automationPointSchema());
        return schema;
    }();
    return value;
}

const juce::var& remoteJobSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "id":{"type":"string","minLength":1},
            "kind":{"type":"string","minLength":1},
            "state":{"type":"string","enum":["accepted","running","completed","cancelled",
                                                   "failed","unsupported"]},
            "progress":{"type":"number","minimum":0,"maximum":1},
            "stage":{"type":"string"},
            "cancellable":{"type":"boolean"},
            "cancelRequested":{"type":"boolean"},
            "projectBound":{"type":"boolean"},
            "revisionPolicy":{"type":"string","enum":["stable_until_completion",
                                                            "check_at_start_only"]},
            "acceptedRevision":{"type":"integer","minimum":0},
            "completionRevision":{"type":["integer","null"],"minimum":0},
            "createdAtMs":{"type":"number","minimum":0},
            "startedAtMs":{"type":["number","null"],"minimum":0},
            "finishedAtMs":{"type":["number","null"],"minimum":0},
            "result":{"type":["object","null"]},
            "error":{"type":["object","null"]},
            "artifacts":{"type":"array","maxItems":64,"items":{
                "type":"object","properties":{
                    "id":{"type":"string","minLength":1},
                    "kind":{"type":"string","minLength":1},
                    "mediaType":{"type":"string"}
                },"required":["id","kind","mediaType"],"additionalProperties":false
            }}
        },
        "required":["id","kind","state","progress","stage","cancellable","cancelRequested",
                    "projectBound","revisionPolicy","acceptedRevision","completionRevision",
                    "createdAtMs","startedAtMs","finishedAtMs","result","error","artifacts"],
        "additionalProperties":false
    })json");
    return value;
}

// ---------------------------------------------------------------------------
// Subscription schemas (#1857)
// ---------------------------------------------------------------------------

/// The topic names, spelled once. Kept in step with `magda::remote::Topic` by
/// the round-trip test over `parseTopic`, which fails the moment the two drift.
const char* kTopicEnumJson =
    R"json({"type":"array","minItems":1,"maxItems":11,
            "items":{"type":"string","enum":["project","tracks","clips","devices","selection",
                                             "transport","session","automation","jobs","meters",
                                             "playhead"]}})json";

juce::var topicListSchema() {
    return parseSchema(kTopicEnumJson);
}

/// `{"topics":[…]}` with topics optional — absent means every subscribed topic.
juce::var topicSelectionSchema() {
    auto schema = parseSchema(R"json({
        "type":"object","properties":{"topics":{}},"additionalProperties":false
    })json");
    schema["properties"].getDynamicObject()->setProperty("topics", topicListSchema());
    return schema;
}

/**
 * @brief `{"topics":[…], "snapshot": true}`.
 *
 * No revision to resume from. A project revision counts committed mutations,
 * and subscription events are also published for motion that commits nothing,
 * so naming a revision cannot establish that a client saw every event up to it.
 * `snapshot:false` is the deliberate opt-out — the client asserting it has state
 * and will resync itself — rather than the server guessing on its behalf.
 */
juce::var subscribeInputSchema() {
    auto schema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "topics":{},
            "snapshot":{"type":"boolean"}
        },
        "required":["topics"],"additionalProperties":false
    })json");
    schema["properties"].getDynamicObject()->setProperty("topics", topicListSchema());
    return schema;
}

/**
 * @brief The pushed envelope, published so a client can generate against it.
 *
 * `payload` is deliberately unconstrained: for a snapshot it is the matching
 * read operation's output, for a delta it is `{added,updated,removed}` or that
 * same output, and for a sample it is a meter or playhead reading. Declaring one
 * shape here would be declaring a false one.
 */
const juce::var& subscriptionEventSchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "topic":{"type":"string"},
            "type":{"type":"string","enum":["snapshot","delta","sample"]},
            "revision":{"type":"integer","minimum":0},
            "payload":{}
        },
        "required":["topic","type","revision","payload"],
        "additionalProperties":false
    })json");
    return value;
}

/// `withSnapshots` distinguishes the two methods that hand back initial state
/// in their reply from the two that only report what is subscribed.
juce::var subscriptionResultSchema(bool withSnapshots) {
    auto schema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "topics":{"type":"array","items":{"type":"string"}},
            "revision":{"type":"integer","minimum":0}
        },
        "required":["topics","revision"],
        "additionalProperties":false
    })json");
    if (!withSnapshots)
        return schema;

    auto* properties = schema["properties"].getDynamicObject();
    properties->setProperty("snapshots", arraySchema(subscriptionEventSchema()));
    schema.getDynamicObject()->setProperty(
        "required", juce::var(juce::Array<juce::var>{juce::var("topics"), juce::var("revision"),
                                                     juce::var("snapshots")}));
    return schema;
}

bool matchesType(const juce::var& value, const juce::String& type) {
    if (type == "object")
        return value.getDynamicObject() != nullptr;
    if (type == "array")
        return value.isArray();
    if (type == "string")
        return value.isString();
    if (type == "boolean")
        return value.isBool();
    if (type == "integer")
        return value.isInt() || value.isInt64();
    if (type == "number")
        return value.isInt() || value.isInt64() || value.isDouble();
    if (type == "null")
        return value.isVoid();
    return true;
}

bool typeMatches(const juce::var& value, const juce::var& declaredType) {
    if (declaredType.isString())
        return matchesType(value, declaredType.toString());
    if (auto* types = declaredType.getArray()) {
        const auto matchesOneType = [&value](const juce::var& type) {
            return matchesType(value, type.toString());
        };
        return std::ranges::any_of(*types, matchesOneType);
    }
    return true;
}

juce::String typeDescription(const juce::var& declaredType) {
    if (declaredType.isString())
        return declaredType.toString();
    juce::StringArray types;
    if (auto* array = declaredType.getArray())
        for (const auto& type : *array)
            types.add(type.toString());
    return types.joinIntoString("|");
}

void addIssue(std::vector<ValidationIssue>& issues, const juce::String& path,
              const juce::String& code, const juce::String& message) {
    issues.push_back({path, code, message});
}

void validateValue(const juce::var& value, const juce::var& schema, const juce::String& path,
                   std::vector<ValidationIssue>& issues) {
    auto* schemaObject = schema.getDynamicObject();
    if (schemaObject == nullptr)
        return;

    if (auto* alternatives = schemaObject->getProperty("anyOf").getArray()) {
        std::vector<ValidationIssue> branchIssues;
        bool matched = false;
        for (int index = 0; index < alternatives->size(); ++index) {
            std::vector<ValidationIssue> candidateIssues;
            validateValue(value, (*alternatives)[index],
                          path + "<anyOf:" + juce::String(index) + ">", candidateIssues);
            if (candidateIssues.empty()) {
                matched = true;
            } else {
                branchIssues.insert(branchIssues.end(), candidateIssues.begin(),
                                    candidateIssues.end());
            }
        }
        // Composition keywords do not replace their sibling constraints. A
        // successful branch still has to satisfy this schema's properties,
        // bounds, and additionalProperties policy.
        if (!matched) {
            addIssue(issues, path, "any_of", "Value does not match any allowed schema");
            issues.insert(issues.end(), branchIssues.begin(), branchIssues.end());
            return;
        }
    }

    // Exactly one branch, where anyOf wants at least one. Implemented rather
    // than ignored: an unknown keyword is silently dropped here, so a schema
    // that declared oneOf would advertise a constraint nothing enforced, and
    // both "neither field" and "both fields" would reach the handler.
    if (auto* alternatives = schemaObject->getProperty("oneOf").getArray()) {
        int matches = 0;
        std::vector<ValidationIssue> branchIssues;

        for (int index = 0; index < alternatives->size(); ++index) {
            std::vector<ValidationIssue> candidateIssues;
            validateValue(value, (*alternatives)[index],
                          path + "<oneOf:" + juce::String(index) + ">", candidateIssues);
            if (candidateIssues.empty())
                ++matches;
            else
                branchIssues.insert(branchIssues.end(), candidateIssues.begin(),
                                    candidateIssues.end());
        }

        // Only a failure ends validation here. Unlike anyOf, whose branches
        // stand for the whole schema, oneOf sits beside properties, required
        // and additionalProperties on the same object -- returning on success
        // would skip every one of them, so the exclusivity would be enforced
        // and the field bounds silently would not.
        if (matches != 1) {
            if (matches == 0) {
                addIssue(issues, path, "one_of", "Value does not match any allowed schema");
                issues.insert(issues.end(), branchIssues.begin(), branchIssues.end());
            } else {
                addIssue(issues, path, "one_of",
                         "Value matches " + juce::String(matches) +
                             " allowed schemas, but must match exactly one");
            }
            return;
        }
    }

    const auto declaredType = schemaObject->getProperty("type");
    if (!declaredType.isVoid() && !typeMatches(value, declaredType)) {
        addIssue(issues, path, "type",
                 "Expected " + typeDescription(declaredType) + ", got a different JSON type");
        return;
    }

    const auto requiredValue = schemaObject->getProperty("const");
    if (!requiredValue.isVoid() && requiredValue != value)
        addIssue(issues, path, "const", "Value does not match the required constant");

    if (auto* allowed = schemaObject->getProperty("enum").getArray()) {
        if (!std::ranges::contains(*allowed, value))
            addIssue(issues, path, "enum", "Value is not one of the allowed values");
    }

    if (value.isInt() || value.isInt64() || value.isDouble()) {
        const auto number = static_cast<double>(value);
        if (!std::isfinite(number)) {
            addIssue(issues, path, "finite", "Number must be finite");
            return;
        }
        const auto minimum = schemaObject->getProperty("minimum");
        if (!minimum.isVoid() && number < static_cast<double>(minimum))
            addIssue(issues, path, "minimum", "Number is below the allowed minimum");
        const auto exclusiveMinimum = schemaObject->getProperty("exclusiveMinimum");
        if (!exclusiveMinimum.isVoid() && number <= static_cast<double>(exclusiveMinimum))
            addIssue(issues, path, "exclusive_minimum",
                     "Number must be greater than the allowed minimum");
        const auto maximum = schemaObject->getProperty("maximum");
        if (!maximum.isVoid() && number > static_cast<double>(maximum))
            addIssue(issues, path, "maximum", "Number is above the allowed maximum");
    }

    if (value.isString()) {
        const auto minLength = schemaObject->getProperty("minLength");
        if (!minLength.isVoid() && value.toString().length() < static_cast<int>(minLength))
            addIssue(issues, path, "min_length", "String is shorter than the allowed length");
        const auto maxLength = schemaObject->getProperty("maxLength");
        if (!maxLength.isVoid() && value.toString().length() > static_cast<int>(maxLength))
            addIssue(issues, path, "max_length", "String exceeds the allowed length");
    }

    if (auto* array = value.getArray()) {
        const auto maxItems = schemaObject->getProperty("maxItems");
        if (!maxItems.isVoid() && array->size() > static_cast<int>(maxItems))
            addIssue(issues, path, "max_items", "Array exceeds the allowed item count");
        const auto minItems = schemaObject->getProperty("minItems");
        if (!minItems.isVoid() && array->size() < static_cast<int>(minItems))
            addIssue(issues, path, "min_items", "Array has fewer items than allowed");
        const auto itemSchema = schemaObject->getProperty("items");
        if (!itemSchema.isVoid()) {
            for (int index = 0; index < array->size(); ++index)
                validateValue((*array)[index], itemSchema, path + "[" + juce::String(index) + "]",
                              issues);
        }
    }

    auto* object = value.getDynamicObject();
    if (object == nullptr)
        return;

    const auto propertiesVar = schemaObject->getProperty("properties");
    auto* properties = propertiesVar.getDynamicObject();
    if (auto* required = schemaObject->getProperty("required").getArray()) {
        for (const auto& field : *required) {
            const juce::Identifier name(field.toString());
            if (!object->hasProperty(name))
                addIssue(issues, path + "." + field.toString(), "required",
                         "Required field is missing");
        }
    }

    for (const auto& property : object->getProperties()) {
        const auto name = property.name.toString();
        if (properties != nullptr && properties->hasProperty(property.name)) {
            validateValue(property.value, properties->getProperty(property.name), path + "." + name,
                          issues);
        } else if (schemaObject->getProperty("additionalProperties").isBool() &&
                   !static_cast<bool>(schemaObject->getProperty("additionalProperties"))) {
            addIssue(issues, path + "." + name, "unknown_field", "Unknown field");
        }
    }
}

juce::var nullableId(const std::optional<int>& id) {
    return id ? juce::var(*id) : juce::var();
}

// validateJson bounds every integer field to its C++ range before any decode
// runs; this clamp is a second line of defence so an out-of-range int64 can
// never wrap into a different valid value if a schema misses a bound.
template <typename Integer> Integer decodeBoundedInt(const juce::var& value) {
    constexpr auto lowest = static_cast<juce::int64>(std::numeric_limits<Integer>::lowest());
    constexpr auto highest = static_cast<juce::int64>(std::numeric_limits<Integer>::max());
    const auto wide = static_cast<juce::int64>(value);
    jassert(wide >= lowest && wide <= highest);
    return static_cast<Integer>(std::clamp(wide, lowest, highest));
}

int readInt(const juce::var& object, const char* property) {
    return decodeBoundedInt<int>(object[property]);
}

template <typename Id>
std::optional<Id> readNullableId(const juce::var& object, const char* property) {
    const auto& value = object[property];
    if (value.isVoid())
        return std::nullopt;
    return decodeBoundedInt<Id>(value);
}

template <typename Integer>
juce::Array<juce::var> integerArray(const std::vector<Integer>& values) {
    juce::Array<juce::var> result;
    result.ensureStorageAllocated(static_cast<int>(values.size()));
    for (const auto value : values)
        result.add(static_cast<juce::int64>(value));
    return result;
}

template <typename Integer> std::vector<Integer> readIntegerArray(const juce::var& value) {
    std::vector<Integer> result;
    if (auto* array = value.getArray()) {
        result.reserve(static_cast<size_t>(array->size()));
        for (const auto& item : *array)
            result.push_back(decodeBoundedInt<Integer>(item));
    }
    return result;
}

bool prepareDecode(const juce::var& json, const juce::var& schema, Error& error) {
    auto issues = validateJson(json, schema);
    if (issues.empty())
        return true;
    error = {ErrorCode::ValidationFailed, "DTO validation failed", std::move(issues)};
    return false;
}

juce::var operationInputSchema(const char* json) {
    return parseSchema(json);
}

}  // namespace

const juce::var& referenceImpactResultSchema() {
    return referenceImpactResultSchemaValue();
}

std::optional<ReplyShape> replyShapeFromJson(const juce::var& value) {
    if (value.isString() && value.toString() == "full")
        return ReplyShape::Full;
    if (value.isString() && value.toString() == "summary")
        return ReplyShape::Summary;
    return std::nullopt;
}

juce::var summaryReply(const juce::var& result, Revision revision) {
    auto summary = summaryIds(result);
    summary.getDynamicObject()->setProperty("revision", static_cast<juce::int64>(revision));
    return summary;
}

juce::var summaryIds(const juce::var& result) {
    auto* summary = new juce::DynamicObject();
    if (const auto& id = result["id"]; id.isInt() || id.isInt64() || id.isString())
        summary->setProperty("id", id);
    if (const auto* items = result.getArray()) {
        juce::Array<juce::var> ids;
        for (const auto& item : *items)
            if (const auto& id = item["id"]; id.isInt() || id.isInt64() || id.isString())
                ids.add(id);
        summary->setProperty("ids", ids);
    }
    return summary;
}

const juce::var& summaryReplySchema() {
    static const auto value = parseSchema(R"json({
        "type":"object",
        "properties":{
            "revision":{"type":"integer","minimum":0},
            "id":{"anyOf":[{"type":"integer"},{"type":"string"}]},
            "ids":{"type":"array","items":{"anyOf":[{"type":"integer"},{"type":"string"}]}}
        },
        "required":["revision"],"additionalProperties":false
    })json");
    return value;
}

// Shared by device listings, automation targets, and operation handlers: all
// three address a device the same way, and must not drift apart. Defined
// outside the anonymous namespace above so handlers in another translation
// unit reuse this decoder rather than growing a second one — the helpers it
// calls stay internal, which is why it lives here rather than with them.
DevicePathDto devicePathFromJson(const juce::var& json) {
    DevicePathDto dto;
    dto.trackId = readInt(json, "trackId");
    dto.section = json["section"].toString();
    dto.trackLevel = static_cast<bool>(json["trackLevel"]);
    dto.topLevelDeviceId = readNullableId<DeviceId>(json, "topLevelDeviceId");
    if (auto* steps = json["steps"].getArray()) {
        dto.steps.reserve(static_cast<size_t>(steps->size()));
        for (const auto& item : *steps)
            dto.steps.push_back({item["type"].toString(), readInt(item, "id")});
    }
    return dto;
}

juce::String toString(ErrorCode code) {
    switch (code) {
        case ErrorCode::InvalidRequest:
            return "invalid_request";
        case ErrorCode::UnknownOperation:
            return "unknown_operation";
        case ErrorCode::PermissionDenied:
            return "permission_denied";
        case ErrorCode::ValidationFailed:
            return "validation_failed";
        case ErrorCode::NotFound:
            return "not_found";
        case ErrorCode::Conflict:
            return "conflict";
        case ErrorCode::Timeout:
            return "timeout";
        case ErrorCode::Cancelled:
            return "cancelled";
        case ErrorCode::InternalError:
            return "internal_error";
    }
    return "internal_error";
}

juce::var toJson(const Error& error) {
    auto* object = new juce::DynamicObject();
    object->setProperty("code", toString(error.code));
    object->setProperty("message", error.message);
    juce::Array<juce::var> issues;
    for (const auto& issue : error.issues) {
        auto* issueObject = new juce::DynamicObject();
        issueObject->setProperty("path", issue.path);
        issueObject->setProperty("code", issue.code);
        issueObject->setProperty("message", issue.message);
        issues.add(issueObject);
    }
    object->setProperty("issues", issues);
    if (!error.details.isVoid())
        object->setProperty("details", error.details);
    return object;
}

juce::var successEnvelope(const juce::var& result) {
    auto* object = new juce::DynamicObject();
    object->setProperty("ok", true);
    object->setProperty("apiVersion", juce::String(API_VERSION.data(), API_VERSION.size()));
    object->setProperty("result", result);
    return object;
}

juce::var errorEnvelope(const Error& error) {
    auto* object = new juce::DynamicObject();
    object->setProperty("ok", false);
    object->setProperty("apiVersion", juce::String(API_VERSION.data(), API_VERSION.size()));
    object->setProperty("error", toJson(error));
    return object;
}

std::vector<ValidationIssue> validateJson(const juce::var& value, const juce::var& schema,
                                          const juce::String& path) {
    std::vector<ValidationIssue> issues;
    validateValue(value, schema, path, issues);
    return issues;
}

std::optional<juce::int64> jsonInteger(const juce::var& value, juce::int64 lowest,
                                       juce::int64 highest) {
    juce::int64 result = 0;

    if (value.isInt() || value.isInt64()) {
        result = static_cast<juce::int64>(value);
    } else if (value.isDouble()) {
        const auto number = static_cast<double>(value);
        if (!std::isfinite(number) || number != std::floor(number))
            return std::nullopt;

        // Establish that the value fits an int64 at all before converting, and
        // do it against 2^63 exclusive rather than (double)INT64_MAX. That cast
        // rounds *up* to exactly 2^63, so comparing against it lets 2^63 itself
        // through as "not greater" and straight into the conversion it was meant
        // to prevent. The negative bound needs no such care: -2^63 is exactly
        // representable and is a valid int64.
        constexpr double twoPow63 = 9223372036854775808.0;
        if (number >= twoPow63 || number < -twoPow63)
            return std::nullopt;

        result = static_cast<juce::int64>(number);
    } else {
        return std::nullopt;
    }

    if (result < lowest || result > highest)
        return std::nullopt;
    return result;
}

std::optional<Error> validateOperationInput(const OperationDescriptor& operation,
                                            const juce::var& input) {
    auto issues = validateJson(input, operation.inputSchema);
    if (issues.empty())
        return std::nullopt;
    return Error{ErrorCode::ValidationFailed, "Operation input validation failed",
                 std::move(issues)};
}

juce::var toJson(const MidiNoteDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("note", dto.note);
    object->setProperty("velocity", dto.velocity);
    object->setProperty("startBeat", dto.startBeat);
    object->setProperty("lengthBeats", dto.lengthBeats);
    return object;
}

juce::var toJson(const MidiEventDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("type", dto.type);
    if (dto.type == "note") {
        object->setProperty("note", dto.note);
        object->setProperty("velocity", dto.velocity);
        object->setProperty("beat", dto.beat);
        object->setProperty("lengthBeats", dto.lengthBeats);
        object->setProperty("keyswitch", dto.keyswitch);
    } else if (dto.type == "controlChange") {
        object->setProperty("controller", dto.controller);
        object->setProperty("value", dto.value);
        object->setProperty("beat", dto.beat);
    } else if (dto.type == "polyAftertouch") {
        object->setProperty("note", dto.note);
        object->setProperty("value", dto.value);
        object->setProperty("beat", dto.beat);
    } else {
        object->setProperty("value", dto.value);
        object->setProperty("beat", dto.beat);
    }
    return object;
}

juce::var toJson(const ProjectDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("open", dto.open);
    object->setProperty("path", dto.path ? juce::var(*dto.path) : juce::var());
    object->setProperty("name", dto.name);
    object->setProperty("tempo", dto.tempo);
    object->setProperty("timeSignatureNumerator", dto.timeSignatureNumerator);
    object->setProperty("timeSignatureDenominator", dto.timeSignatureDenominator);
    object->setProperty("sampleRate", dto.sampleRate);
    object->setProperty("timelineLengthBars", dto.timelineLengthBars);
    object->setProperty("keyRoot", dto.keyRoot);
    object->setProperty("keyQuality", dto.keyQuality);
    object->setProperty("loopEnabled", dto.loopEnabled);
    object->setProperty("loopStartBeats", dto.loopStartBeats);
    object->setProperty("loopEndBeats", dto.loopEndBeats);
    object->setProperty("dirty", dto.dirty);
    object->setProperty("hasSaveTarget", dto.hasSaveTarget);
    return object;
}

juce::var toJson(const TrackDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("type", dto.type);
    object->setProperty("name", dto.name);
    object->setProperty("colourArgb", static_cast<juce::int64>(dto.colourArgb));
    object->setProperty("parentId", nullableId(dto.parentId));
    object->setProperty("childIds", integerArray(dto.childIds));
    object->setProperty("volume", dto.volume);
    object->setProperty("pan", dto.pan);
    object->setProperty("muted", dto.muted);
    object->setProperty("soloed", dto.soloed);
    object->setProperty("recordArmed", dto.recordArmed);
    object->setProperty("recordTarget", dto.recordTarget);
    object->setProperty("inputMonitor", dto.inputMonitor);
    object->setProperty("monitoring", dto.monitoring);
    object->setProperty("frozen", dto.frozen);
    object->setProperty("audioInputDevice", dto.audioInputDevice);
    object->setProperty("midiInputDevice", dto.midiInputDevice);
    object->setProperty("audioOutputDevice", dto.audioOutputDevice);
    object->setProperty("midiOutputDevice", dto.midiOutputDevice);
    return object;
}

juce::var toJson(const RoutingEndpointDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("name", dto.name);
    object->setProperty("media", dto.media);
    object->setProperty("direction", dto.direction);
    object->setProperty("kind", dto.kind);
    object->setProperty("available", dto.available);
    object->setProperty("channelCount", dto.channelCount);
    object->setProperty("trackId", nullableId(dto.trackId));
    return object;
}

juce::var toJson(const TrackRoutingDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("trackId", dto.trackId);
    object->setProperty("audioInputEndpointId", dto.audioInputEndpointId);
    object->setProperty("midiInputEndpointId", dto.midiInputEndpointId);
    object->setProperty("audioOutputEndpointId", dto.audioOutputEndpointId);
    object->setProperty("midiOutputEndpointId", dto.midiOutputEndpointId);
    object->setProperty("midiInputChannel", dto.midiInputChannel);
    object->setProperty("midiOutputChannel", dto.midiOutputChannel);
    object->setProperty("recordArmed", dto.recordArmed);
    object->setProperty("inputMonitor", dto.inputMonitor);
    return object;
}

juce::var toJson(const DroppedRoutingConnectionDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("trackId", dto.trackId);
    object->setProperty("field", dto.field);
    object->setProperty("endpointId", dto.endpointId);
    object->setProperty("reason", dto.reason);
    return object;
}

juce::var toJson(const TrackSendDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("sourceTrackId", dto.sourceTrackId);
    object->setProperty("destinationEndpointId", dto.destinationEndpointId);
    object->setProperty("level", dto.level);
    object->setProperty("enabled", dto.enabled);
    object->setProperty("position", dto.position);
    return object;
}

juce::var toJson(const InvalidatedSendConnectionDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("sendId", dto.sendId);
    object->setProperty("destinationEndpointId", dto.destinationEndpointId);
    object->setProperty("reason", dto.reason);
    return object;
}

juce::var toJson(const ChordEntryDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("clipId", dto.clipId);
    object->setProperty("clipBeat", dto.clipBeat);
    object->setProperty("startBeat", dto.startBeat);
    object->setProperty("lengthBeats", dto.lengthBeats);
    object->setProperty("name", dto.name);
    return object;
}

juce::var toJson(const ChordTrackDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("track", dto.track ? toJson(*dto.track) : juce::var());
    juce::Array<juce::var> chords;
    for (const auto& chord : dto.chords)
        chords.add(toJson(chord));
    object->setProperty("chords", chords);
    return object;
}

juce::var toJson(const ClipDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("trackId", dto.trackId);
    object->setProperty("type", dto.type);
    object->setProperty("view", dto.view);
    object->setProperty("name", dto.name);
    object->setProperty("colourArgb", static_cast<juce::int64>(dto.colourArgb));
    object->setProperty("startBeat", dto.startBeat);
    object->setProperty("lengthBeats", dto.lengthBeats);
    object->setProperty("enabled", dto.enabled);
    object->setProperty("sceneIndex", nullableId(dto.sceneIndex));
    object->setProperty("launchMode", dto.launchMode);
    object->setProperty("launchQuantize", dto.launchQuantize);
    object->setProperty("followAction", dto.followAction);
    object->setProperty("followActionDelayBeats", dto.followActionDelayBeats);
    object->setProperty("followActionLoopCount", dto.followActionLoopCount);
    juce::Array<juce::var> notes;
    for (const auto& note : dto.notes)
        notes.add(toJson(note));
    object->setProperty("notes", notes);
    juce::Array<juce::var> midiEvents;
    for (const auto& event : dto.midiEvents)
        midiEvents.add(toJson(event));
    object->setProperty("midiEvents", midiEvents);
    if (dto.audio) {
        auto* audio = new juce::DynamicObject();
        audio->setProperty("playback", dto.audio->playback);
        audio->setProperty("looping", dto.audio->looping);
        audio->setProperty("tempo", dto.audio->tempo);
        audio->setProperty("tempoFrom", dto.audio->tempoFrom);
        audio->setProperty("speedRatio", dto.audio->speedRatio);
        audio->setProperty("volumeDb", dto.audio->volumeDb);
        audio->setProperty("gainDb", dto.audio->gainDb);
        if (const auto& source = dto.audio->source) {
            auto* file = new juce::DynamicObject();
            file->setProperty("path", source->path);
            file->setProperty("sampleRate", source->sampleRate);
            file->setProperty("lengthSeconds", source->lengthSeconds);
            audio->setProperty("source", juce::var(file));
        } else {
            audio->setProperty("source", juce::var());
        }
        audio->setProperty("sourceStartSeconds", dto.audio->sourceStartSeconds);
        audio->setProperty("sourceLengthSeconds", dto.audio->sourceLengthSeconds);
        audio->setProperty("fadeInSeconds", dto.audio->fadeInSeconds);
        audio->setProperty("fadeOutSeconds", dto.audio->fadeOutSeconds);
        audio->setProperty("fadeInCurve", dto.audio->fadeInCurve);
        audio->setProperty("fadeOutCurve", dto.audio->fadeOutCurve);
        audio->setProperty("autoCrossfade", dto.audio->autoCrossfade);
        juce::Array<juce::var> gainPoints;
        for (const auto& point : dto.audio->gainEnvelope) {
            auto* entry = new juce::DynamicObject();
            entry->setProperty("sourceSeconds", point.sourceSeconds);
            entry->setProperty("gainDb", point.gainDb);
            entry->setProperty("curve", point.curve);
            gainPoints.add(juce::var(entry));
        }
        audio->setProperty("gainEnvelope", gainPoints);
        object->setProperty("audio", juce::var(audio));
    } else {
        object->setProperty("audio", juce::var());
    }
    return object;
}

juce::var toJson(const DeviceSidechainDto& dto) {
    auto object = new juce::DynamicObject();
    object->setProperty("port", dto.port);
    object->setProperty("portChannels", dto.portChannels);
    object->setProperty("type", dto.type);
    object->setProperty("sourceTrackId", nullableId(dto.sourceTrackId));
    object->setProperty("tapPoint", dto.tapPoint);
    object->setProperty("gainDb", dto.gainDb);
    object->setProperty("listen", dto.listen);
    return object;
}

juce::var toJson(const DeviceDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("trackId", dto.trackId);
    object->setProperty("rackId", nullableId(dto.rackId));
    object->setProperty("chainId", nullableId(dto.chainId));
    object->setProperty("devicePath", toJson(dto.devicePath));
    object->setProperty("name", dto.name);
    object->setProperty("type", dto.type);
    object->setProperty("format", dto.format);
    object->setProperty("instrument", dto.instrument);
    object->setProperty("bypassed", dto.bypassed);
    object->setProperty("gainDb", dto.gainDb);
    object->setProperty("presetName", dto.presetName);
    object->setProperty("sidechain", toJson(dto.sidechain));
    return object;
}

juce::var toJson(const ChainZones& zones) {
    auto* object = new juce::DynamicObject();
    object->setProperty("keyLow", zones.keyLow);
    object->setProperty("keyHigh", zones.keyHigh);
    object->setProperty("keyFadeLow", zones.keyFadeLow);
    object->setProperty("keyFadeHigh", zones.keyFadeHigh);
    object->setProperty("velocityLow", zones.velocityLow);
    object->setProperty("velocityHigh", zones.velocityHigh);
    object->setProperty("velocityFadeLow", zones.velocityFadeLow);
    object->setProperty("velocityFadeHigh", zones.velocityFadeHigh);
    object->setProperty("selectorLow", zones.selectorLow);
    object->setProperty("selectorHigh", zones.selectorHigh);
    object->setProperty("selectorFadeLow", zones.selectorFadeLow);
    object->setProperty("selectorFadeHigh", zones.selectorFadeHigh);
    object->setProperty("roundRobin", zones.roundRobin);
    return object;
}

ChainZones zonesFromJson(const juce::var& json, ChainZones zones) {
    const auto read = [&json](const char* name, int& field) {
        if (json.hasProperty(name))
            field = static_cast<int>(json[name]);
    };
    read("keyLow", zones.keyLow);
    read("keyHigh", zones.keyHigh);
    read("keyFadeLow", zones.keyFadeLow);
    read("keyFadeHigh", zones.keyFadeHigh);
    read("velocityLow", zones.velocityLow);
    read("velocityHigh", zones.velocityHigh);
    read("velocityFadeLow", zones.velocityFadeLow);
    read("velocityFadeHigh", zones.velocityFadeHigh);
    read("selectorLow", zones.selectorLow);
    read("selectorHigh", zones.selectorHigh);
    read("selectorFadeLow", zones.selectorFadeLow);
    read("selectorFadeHigh", zones.selectorFadeHigh);
    if (json.hasProperty("roundRobin"))
        zones.roundRobin = static_cast<bool>(json["roundRobin"]);
    return zones;
}

juce::var toJson(const ChainDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("rackId", dto.rackId);
    object->setProperty("nodePath", toJson(dto.nodePath));
    object->setProperty("name", dto.name);
    object->setProperty("outputIndex", dto.outputIndex);
    object->setProperty("muted", dto.muted);
    object->setProperty("solo", dto.solo);
    object->setProperty("bypassed", dto.bypassed);
    object->setProperty("volumeDb", dto.volumeDb);
    object->setProperty("pan", dto.pan);
    object->setProperty("zones", toJson(dto.zones));
    object->setProperty("deviceIds", integerArray(dto.deviceIds));
    object->setProperty("nestedRackIds", integerArray(dto.nestedRackIds));
    return object;
}

juce::var toJson(const RackDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("trackId", dto.trackId);
    object->setProperty("parentRackId", nullableId(dto.parentRackId));
    object->setProperty("parentChainId", nullableId(dto.parentChainId));
    object->setProperty("nodePath", toJson(dto.nodePath));
    object->setProperty("name", dto.name);
    object->setProperty("bypassed", dto.bypassed);
    object->setProperty("volumeDb", dto.volumeDb);
    object->setProperty("pan", dto.pan);
    object->setProperty("chainSelector", dto.chainSelector);
    object->setProperty("chainIds", integerArray(dto.chainIds));
    return object;
}

juce::var toJson(const DeviceGraphDto& dto) {
    auto* object = new juce::DynamicObject();
    juce::Array<juce::var> devices;
    juce::Array<juce::var> racks;
    juce::Array<juce::var> chains;
    juce::Array<juce::var> pads;
    for (const auto& device : dto.devices)
        devices.add(toJson(device));
    for (const auto& rack : dto.racks)
        racks.add(toJson(rack));
    for (const auto& chain : dto.chains)
        chains.add(toJson(chain));
    for (const auto& pad : dto.pads)
        pads.add(toJson(pad));
    object->setProperty("devices", devices);
    object->setProperty("racks", racks);
    object->setProperty("chains", chains);
    object->setProperty("pads", pads);
    return object;
}

juce::var toJson(const PadDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("gridPath", toJson(dto.gridPath));
    object->setProperty("index", dto.index);
    object->setProperty("midiNote", dto.midiNote);
    object->setProperty("populated", dto.populated);
    object->setProperty("chainId", nullableId(dto.chainId));
    object->setProperty("chainPath", dto.chainPath ? toJson(*dto.chainPath) : juce::var());
    object->setProperty("lowNote", dto.lowNote);
    object->setProperty("highNote", dto.highNote);
    object->setProperty("rootNote", dto.rootNote);
    object->setProperty("name", dto.name);
    object->setProperty("levelDb", dto.levelDb);
    object->setProperty("pan", dto.pan);
    object->setProperty("muted", dto.muted);
    object->setProperty("solo", dto.solo);
    object->setProperty("bypassed", dto.bypassed);
    object->setProperty("channelTrackId", nullableId(dto.channelTrackId));
    juce::Array<juce::var> paths;
    for (const auto& path : dto.devicePaths)
        paths.add(toJson(path));
    object->setProperty("devicePaths", paths);
    return object;
}

juce::var toJson(const DeviceCatalogEntryDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("catalogId", dto.catalogId);
    object->setProperty("name", dto.name);
    object->setProperty("manufacturer", dto.manufacturer);
    object->setProperty("category", dto.category);
    object->setProperty("description", dto.description);
    object->setProperty("format", dto.format);
    object->setProperty("type", dto.type);
    object->setProperty("instrument", dto.instrument);
    return object;
}

juce::var toJson(const DevicePresetDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("name", dto.name);
    object->setProperty("category", dto.category);
    object->setProperty("source", dto.source);
    juce::Array<juce::var> tags;
    for (const auto& tag : dto.tags)
        tags.add(tag);
    object->setProperty("tags", tags);
    object->setProperty("author", dto.author);
    return object;
}

juce::var toJson(const DeviceParameterDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("index", dto.index);
    object->setProperty("stableId", dto.stableId);
    object->setProperty("name", dto.name);
    object->setProperty("unit", dto.unit);
    object->setProperty("minValue", dto.minValue);
    object->setProperty("maxValue", dto.maxValue);
    object->setProperty("defaultValue", dto.defaultValue);
    object->setProperty("currentValue", dto.currentValue);
    object->setProperty("normalizedValue", dto.normalizedValue);
    object->setProperty("scale", PluginParameterConfigStore::scaleToString(dto.scale));
    juce::Array<juce::var> choices;
    for (const auto& choice : dto.choices)
        choices.add(choice);
    object->setProperty("choices", choices);
    object->setProperty("visible", dto.visible);
    object->setProperty("miniMixer", dto.miniMixer);
    object->setProperty("aiAgentEnabled", dto.aiAgentEnabled);
    return object;
}

juce::var toJson(const SelectionDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("trackId", nullableId(dto.trackId));
    object->setProperty("clipId", nullableId(dto.clipId));
    object->setProperty("clipIds", integerArray(dto.clipIds));
    object->setProperty("automationLaneId", nullableId(dto.automationLaneId));
    object->setProperty("automationClipId", nullableId(dto.automationClipId));
    object->setProperty("noteClipId", nullableId(dto.noteClipId));
    object->setProperty("noteIndices", integerArray(dto.noteIndices));
    return object;
}

juce::var toJson(const TransportDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("playing", dto.playing);
    object->setProperty("recording", dto.recording);
    object->setProperty("loopEnabled", dto.loopEnabled);
    object->setProperty("positionBeats", dto.positionBeats);
    return object;
}

juce::var toJson(const SessionSceneDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("sceneIndex", dto.sceneIndex);
    object->setProperty("displayIndex", dto.displayIndex);
    object->setProperty("name", dto.name);
    object->setProperty("colourArgb", static_cast<juce::int64>(dto.colourArgb));
    return object;
}

juce::var toJson(const SessionTrackDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("trackId", dto.trackId);
    object->setProperty("activeClipId", nullableId(dto.activeClipId));
    object->setProperty("playbackMode", dto.playbackMode);
    return object;
}

juce::var toJson(const SessionClipLaunchSettingsDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("launchMode", dto.launchMode);
    object->setProperty("launchQuantize", dto.launchQuantize);
    object->setProperty("followAction", dto.followAction);
    object->setProperty("followActionDelayBeats", dto.followActionDelayBeats);
    object->setProperty("followActionLoopCount", dto.followActionLoopCount);
    return object;
}

juce::var toJson(const SessionSlotDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("trackId", dto.trackId);
    object->setProperty("sceneId", dto.sceneId);
    object->setProperty("sceneIndex", dto.sceneIndex);
    object->setProperty("clipId", nullableId(dto.clipId));
    object->setProperty("state", dto.state);
    object->setProperty("recordArmed", dto.recordArmed);
    object->setProperty("recording", dto.recording);
    object->setProperty("launchSettings",
                        dto.launchSettings ? toJson(*dto.launchSettings) : juce::var());
    return object;
}

juce::var toJson(const SessionDto& dto) {
    auto* object = new juce::DynamicObject();
    juce::Array<juce::var> scenes;
    for (const auto& scene : dto.scenes)
        scenes.add(toJson(scene));
    object->setProperty("scenes", scenes);
    juce::Array<juce::var> tracks;
    for (const auto& track : dto.tracks)
        tracks.add(toJson(track));
    object->setProperty("tracks", tracks);
    juce::Array<juce::var> slots;
    for (const auto& slot : dto.slots)
        slots.add(toJson(slot));
    object->setProperty("slots", slots);
    return object;
}

juce::var toJson(const AutomationPointDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("beatPosition", dto.beatPosition);
    object->setProperty("value", dto.value);
    object->setProperty("curve", dto.curve);
    object->setProperty("realValue", dto.realValue);
    return object;
}

juce::var toJson(const DevicePathDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("trackId", dto.trackId);
    object->setProperty("section", dto.section);
    object->setProperty("trackLevel", dto.trackLevel);
    object->setProperty("topLevelDeviceId", nullableId(dto.topLevelDeviceId));

    juce::Array<juce::var> steps;
    for (const auto& step : dto.steps) {
        auto* stepObject = new juce::DynamicObject();
        stepObject->setProperty("type", step.type);
        stepObject->setProperty("id", step.id);
        steps.add(juce::var(stepObject));
    }
    object->setProperty("steps", juce::var(steps));
    return object;
}

juce::var toJson(const AutomationTargetDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("kind", dto.kind);
    object->setProperty("devicePath",
                        dto.devicePath.has_value() ? toJson(*dto.devicePath) : juce::var());
    object->setProperty("parameterIndex", dto.parameterIndex);
    object->setProperty("modId", dto.modId);
    object->setProperty("modParameterIndex", dto.modParameterIndex);
    object->setProperty("sendBusIndex", dto.sendBusIndex);
    return object;
}

juce::var toJson(const AutomationLaneDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("type", dto.type);
    object->setProperty("name", dto.name);
    object->setProperty("target", toJson(dto.target));
    juce::Array<juce::var> points;
    for (const auto& point : dto.points)
        points.add(toJson(point));
    object->setProperty("points", points);
    object->setProperty("clipIds", integerArray(dto.clipIds));
    object->setProperty("unit", dto.unit);
    object->setProperty("minValue", dto.minValue);
    object->setProperty("maxValue", dto.maxValue);
    object->setProperty("scale", PluginParameterConfigStore::scaleToString(dto.scale));
    return object;
}

juce::var toJson(const AutomationClipDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("laneId", dto.laneId);
    object->setProperty("name", dto.name);
    object->setProperty("colourArgb", static_cast<juce::int64>(dto.colourArgb));
    object->setProperty("startBeat", dto.startBeat);
    object->setProperty("lengthBeats", dto.lengthBeats);
    object->setProperty("looping", dto.looping);
    object->setProperty("loopLengthBeats", dto.loopLengthBeats);
    juce::Array<juce::var> points;
    for (const auto& point : dto.points)
        points.add(toJson(point));
    object->setProperty("points", points);
    return object;
}

juce::var toJson(const ReferenceAddressDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("kind", dto.kind);
    object->setProperty("trackId", nullableId(dto.trackId));
    object->setProperty("devicePath", dto.devicePath ? toJson(*dto.devicePath) : juce::var());
    object->setProperty("automationLaneId", nullableId(dto.automationLaneId));
    object->setProperty("macroId", nullableId(dto.macroId));
    object->setProperty("modId", nullableId(dto.modId));
    object->setProperty("linkIndex", nullableId(dto.linkIndex));
    object->setProperty("parameterIndex", nullableId(dto.parameterIndex));
    object->setProperty("parameterStableId", dto.parameterStableId);
    object->setProperty("bindingId", dto.bindingId);
    object->setProperty("route", dto.route ? juce::var(*dto.route) : juce::var());
    object->setProperty("routeIndex", nullableId(dto.routeIndex));
    return object;
}

juce::var toJson(const ReferenceImpactEntryDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("referenceKind", dto.referenceKind);
    object->setProperty("source", toJson(dto.source));
    object->setProperty("target", toJson(dto.target));
    object->setProperty("reason", dto.reason);
    return object;
}

juce::var toJson(const RemappedReferenceDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("referenceKind", dto.referenceKind);
    object->setProperty("source", toJson(dto.source));
    object->setProperty("target", toJson(dto.target));
    object->setProperty("newTarget", toJson(dto.newTarget));
    object->setProperty("reason", dto.reason);
    return object;
}

juce::var toJson(const ReferenceImpactResultDto& dto) {
    auto* object = new juce::DynamicObject();
    const auto entries = [](const auto& values) {
        juce::Array<juce::var> result;
        for (const auto& value : values)
            result.add(toJson(value));
        return result;
    };
    object->setProperty("preservedReferences", entries(dto.preservedReferences));
    object->setProperty("remappedReferences", entries(dto.remappedReferences));
    object->setProperty("droppedReferences", entries(dto.droppedReferences));
    object->setProperty("rejectedReferences", entries(dto.rejectedReferences));
    return object;
}

std::optional<MidiNoteDto> midiNoteFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, midiNoteSchema(), error))
        return std::nullopt;
    return MidiNoteDto{readInt(json, "note"), readInt(json, "velocity"),
                       static_cast<double>(json["startBeat"]),
                       static_cast<double>(json["lengthBeats"])};
}

std::optional<MidiEventDto> midiEventFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, midiEventSchema(), error))
        return std::nullopt;
    MidiEventDto dto;
    dto.id = readInt(json, "id");
    dto.type = json["type"].toString();
    if (dto.type == "note") {
        dto.note = readInt(json, "note");
        dto.velocity = readInt(json, "velocity");
        dto.beat = static_cast<double>(json["beat"]);
        dto.lengthBeats = static_cast<double>(json["lengthBeats"]);
        dto.keyswitch = static_cast<bool>(json["keyswitch"]);
    } else if (dto.type == "controlChange") {
        dto.controller = readInt(json, "controller");
        dto.value = readInt(json, "value");
        dto.beat = static_cast<double>(json["beat"]);
    } else if (dto.type == "polyAftertouch") {
        dto.note = readInt(json, "note");
        dto.value = readInt(json, "value");
        dto.beat = static_cast<double>(json["beat"]);
    } else {
        dto.value = readInt(json, "value");
        dto.beat = static_cast<double>(json["beat"]);
    }
    return dto;
}

std::optional<ProjectDto> projectFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, projectSchema(), error))
        return std::nullopt;
    ProjectDto dto;
    dto.open = static_cast<bool>(json["open"]);
    if (!json["path"].isVoid())
        dto.path = json["path"].toString();
    dto.name = json["name"].toString();
    dto.tempo = static_cast<double>(json["tempo"]);
    dto.timeSignatureNumerator = readInt(json, "timeSignatureNumerator");
    dto.timeSignatureDenominator = readInt(json, "timeSignatureDenominator");
    dto.sampleRate = static_cast<double>(json["sampleRate"]);
    dto.timelineLengthBars = readInt(json, "timelineLengthBars");
    dto.keyRoot = readInt(json, "keyRoot");
    dto.keyQuality = json["keyQuality"].toString();
    dto.loopEnabled = static_cast<bool>(json["loopEnabled"]);
    dto.loopStartBeats = static_cast<double>(json["loopStartBeats"]);
    dto.loopEndBeats = static_cast<double>(json["loopEndBeats"]);
    dto.dirty = static_cast<bool>(json["dirty"]);
    dto.hasSaveTarget = static_cast<bool>(json["hasSaveTarget"]);
    return dto;
}

std::optional<TrackDto> trackFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, trackSchema(), error))
        return std::nullopt;
    TrackDto dto;
    dto.id = readInt(json, "id");
    dto.type = json["type"].toString();
    dto.name = json["name"].toString();
    dto.colourArgb = decodeBoundedInt<std::uint32_t>(json["colourArgb"]);
    dto.parentId = readNullableId<TrackId>(json, "parentId");
    dto.childIds = readIntegerArray<TrackId>(json["childIds"]);
    dto.volume = static_cast<double>(json["volume"]);
    dto.pan = static_cast<double>(json["pan"]);
    dto.muted = static_cast<bool>(json["muted"]);
    dto.soloed = static_cast<bool>(json["soloed"]);
    dto.recordArmed = static_cast<bool>(json["recordArmed"]);
    dto.recordTarget = static_cast<bool>(json["recordTarget"]);
    dto.inputMonitor = json["inputMonitor"].toString();
    dto.monitoring = static_cast<bool>(json["monitoring"]);
    dto.frozen = static_cast<bool>(json["frozen"]);
    dto.audioInputDevice = json["audioInputDevice"].toString();
    dto.midiInputDevice = json["midiInputDevice"].toString();
    dto.audioOutputDevice = json["audioOutputDevice"].toString();
    dto.midiOutputDevice = json["midiOutputDevice"].toString();
    return dto;
}

std::optional<RoutingEndpointDto> routingEndpointFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, routingEndpointSchema(), error))
        return std::nullopt;
    RoutingEndpointDto dto;
    dto.id = json["id"].toString();
    dto.name = json["name"].toString();
    dto.media = json["media"].toString();
    dto.direction = json["direction"].toString();
    dto.kind = json["kind"].toString();
    dto.available = static_cast<bool>(json["available"]);
    dto.channelCount = readInt(json, "channelCount");
    dto.trackId = readNullableId<TrackId>(json, "trackId");
    return dto;
}

std::optional<TrackRoutingDto> trackRoutingFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, trackRoutingSchema(), error))
        return std::nullopt;
    TrackRoutingDto dto;
    dto.trackId = readInt(json, "trackId");
    dto.audioInputEndpointId = json["audioInputEndpointId"].toString();
    dto.midiInputEndpointId = json["midiInputEndpointId"].toString();
    dto.audioOutputEndpointId = json["audioOutputEndpointId"].toString();
    dto.midiOutputEndpointId = json["midiOutputEndpointId"].toString();
    dto.midiInputChannel = readInt(json, "midiInputChannel");
    dto.midiOutputChannel = readInt(json, "midiOutputChannel");
    dto.recordArmed = static_cast<bool>(json["recordArmed"]);
    dto.inputMonitor = json["inputMonitor"].toString();
    return dto;
}

std::optional<TrackSendDto> trackSendFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, trackSendSchema(), error))
        return std::nullopt;
    TrackSendDto dto;
    dto.id = json["id"].toString();
    dto.sourceTrackId = readInt(json, "sourceTrackId");
    dto.destinationEndpointId = json["destinationEndpointId"].toString();
    dto.level = static_cast<double>(json["level"]);
    dto.enabled = static_cast<bool>(json["enabled"]);
    dto.position = json["position"].toString();
    return dto;
}

std::optional<ClipDto> clipFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, clipSchema(), error))
        return std::nullopt;
    ClipDto dto;
    dto.id = readInt(json, "id");
    dto.trackId = readInt(json, "trackId");
    dto.type = json["type"].toString();
    dto.view = json["view"].toString();
    dto.name = json["name"].toString();
    dto.colourArgb = decodeBoundedInt<std::uint32_t>(json["colourArgb"]);
    dto.startBeat = static_cast<double>(json["startBeat"]);
    dto.lengthBeats = static_cast<double>(json["lengthBeats"]);
    dto.enabled = static_cast<bool>(json["enabled"]);
    dto.sceneIndex = readNullableId<int>(json, "sceneIndex");
    dto.launchMode = json["launchMode"].toString();
    dto.launchQuantize = json["launchQuantize"].toString();
    dto.followAction = json["followAction"].toString();
    dto.followActionDelayBeats = static_cast<double>(json["followActionDelayBeats"]);
    dto.followActionLoopCount = readInt(json, "followActionLoopCount");
    if (auto* notes = json["notes"].getArray()) {
        for (const auto& note : *notes) {
            auto decoded = midiNoteFromJson(note, error);
            if (!decoded)
                return std::nullopt;
            dto.notes.push_back(*decoded);
        }
    }
    if (auto* events = json["midiEvents"].getArray()) {
        for (const auto& event : *events) {
            auto decoded = midiEventFromJson(event, error);
            if (!decoded)
                return std::nullopt;
            dto.midiEvents.push_back(*decoded);
        }
    }
    if (const auto& audio = json["audio"]; audio.isObject()) {
        ClipAudioDto decoded;
        decoded.playback = audio["playback"].toString();
        decoded.looping = static_cast<bool>(audio["looping"]);
        decoded.tempo = static_cast<double>(audio["tempo"]);
        decoded.tempoFrom = audio["tempoFrom"].toString();
        decoded.speedRatio = static_cast<double>(audio["speedRatio"]);
        decoded.volumeDb = static_cast<double>(audio["volumeDb"]);
        decoded.gainDb = static_cast<double>(audio["gainDb"]);
        if (const auto& source = audio["source"]; source.isObject())
            decoded.source =
                ClipSourceDto{source["path"].toString(), static_cast<double>(source["sampleRate"]),
                              static_cast<double>(source["lengthSeconds"])};
        decoded.sourceStartSeconds = static_cast<double>(audio["sourceStartSeconds"]);
        decoded.sourceLengthSeconds = static_cast<double>(audio["sourceLengthSeconds"]);
        decoded.fadeInSeconds = static_cast<double>(audio["fadeInSeconds"]);
        decoded.fadeOutSeconds = static_cast<double>(audio["fadeOutSeconds"]);
        decoded.fadeInCurve = audio["fadeInCurve"].toString();
        decoded.fadeOutCurve = audio["fadeOutCurve"].toString();
        decoded.autoCrossfade = static_cast<bool>(audio["autoCrossfade"]);
        if (const auto* points = audio["gainEnvelope"].getArray())
            for (const auto& point : *points)
                decoded.gainEnvelope.push_back({static_cast<double>(point["sourceSeconds"]),
                                                static_cast<double>(point["gainDb"]),
                                                point["curve"].toString()});
        dto.audio = std::move(decoded);
    }
    return dto;
}

std::optional<DeviceDto> deviceFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, deviceSchema(), error))
        return std::nullopt;
    DeviceDto dto;
    dto.id = readInt(json, "id");
    dto.trackId = readInt(json, "trackId");
    dto.rackId = readNullableId<RackId>(json, "rackId");
    dto.chainId = readNullableId<ChainId>(json, "chainId");
    dto.devicePath = devicePathFromJson(json["devicePath"]);
    dto.name = json["name"].toString();
    dto.type = json["type"].toString();
    dto.format = json["format"].toString();
    dto.instrument = static_cast<bool>(json["instrument"]);
    dto.bypassed = static_cast<bool>(json["bypassed"]);
    dto.gainDb = static_cast<double>(json["gainDb"]);
    dto.presetName = json["presetName"].toString();

    const auto& sidechain = json["sidechain"];
    dto.sidechain.port = sidechain["port"].toString();
    dto.sidechain.portChannels = readInt(sidechain, "portChannels");
    dto.sidechain.type = sidechain["type"].toString();
    dto.sidechain.sourceTrackId = readNullableId<TrackId>(sidechain, "sourceTrackId");
    dto.sidechain.tapPoint = sidechain["tapPoint"].toString();
    dto.sidechain.gainDb = static_cast<double>(sidechain["gainDb"]);
    dto.sidechain.listen = static_cast<bool>(sidechain["listen"]);
    return dto;
}

std::optional<ChainDto> chainFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, chainSchema(), error))
        return std::nullopt;
    ChainDto dto;
    dto.id = readInt(json, "id");
    dto.rackId = readInt(json, "rackId");
    dto.nodePath = devicePathFromJson(json["nodePath"]);
    dto.name = json["name"].toString();
    dto.outputIndex = readInt(json, "outputIndex");
    dto.muted = static_cast<bool>(json["muted"]);
    dto.solo = static_cast<bool>(json["solo"]);
    dto.bypassed = static_cast<bool>(json["bypassed"]);
    dto.volumeDb = static_cast<double>(json["volumeDb"]);
    dto.pan = static_cast<double>(json["pan"]);
    dto.zones = zonesFromJson(json["zones"]);
    dto.deviceIds = readIntegerArray<DeviceId>(json["deviceIds"]);
    dto.nestedRackIds = readIntegerArray<RackId>(json["nestedRackIds"]);
    return dto;
}

std::optional<RackDto> rackFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, rackSchema(), error))
        return std::nullopt;
    RackDto dto;
    dto.id = readInt(json, "id");
    dto.trackId = readInt(json, "trackId");
    dto.parentRackId = readNullableId<RackId>(json, "parentRackId");
    dto.parentChainId = readNullableId<ChainId>(json, "parentChainId");
    dto.nodePath = devicePathFromJson(json["nodePath"]);
    dto.name = json["name"].toString();
    dto.bypassed = static_cast<bool>(json["bypassed"]);
    dto.volumeDb = static_cast<double>(json["volumeDb"]);
    dto.pan = static_cast<double>(json["pan"]);
    dto.chainSelector = static_cast<double>(json["chainSelector"]);
    dto.chainIds = readIntegerArray<ChainId>(json["chainIds"]);
    return dto;
}

std::optional<PadDto> padFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, padSchema(), error))
        return std::nullopt;
    PadDto dto;
    dto.gridPath = devicePathFromJson(json["gridPath"]);
    dto.index = readInt(json, "index");
    dto.midiNote = readInt(json, "midiNote");
    dto.populated = static_cast<bool>(json["populated"]);
    dto.chainId = readNullableId<ChainId>(json, "chainId");
    if (json["chainPath"].isObject())
        dto.chainPath = devicePathFromJson(json["chainPath"]);
    dto.lowNote = readInt(json, "lowNote");
    dto.highNote = readInt(json, "highNote");
    dto.rootNote = readInt(json, "rootNote");
    dto.name = json["name"].toString();
    dto.levelDb = static_cast<double>(json["levelDb"]);
    dto.pan = static_cast<double>(json["pan"]);
    dto.muted = static_cast<bool>(json["muted"]);
    dto.solo = static_cast<bool>(json["solo"]);
    dto.bypassed = static_cast<bool>(json["bypassed"]);
    dto.channelTrackId = readNullableId<TrackId>(json, "channelTrackId");
    for (const auto& path : *json["devicePaths"].getArray())
        dto.devicePaths.push_back(devicePathFromJson(path));
    return dto;
}

std::optional<DeviceGraphDto> deviceGraphFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, deviceGraphSchema(), error))
        return std::nullopt;
    DeviceGraphDto dto;
    for (const auto& item : *json["devices"].getArray()) {
        auto decoded = deviceFromJson(item, error);
        if (!decoded)
            return std::nullopt;
        dto.devices.push_back(*decoded);
    }
    for (const auto& item : *json["racks"].getArray()) {
        auto decoded = rackFromJson(item, error);
        if (!decoded)
            return std::nullopt;
        dto.racks.push_back(*decoded);
    }
    for (const auto& item : *json["chains"].getArray()) {
        auto decoded = chainFromJson(item, error);
        if (!decoded)
            return std::nullopt;
        dto.chains.push_back(*decoded);
    }
    for (const auto& item : *json["pads"].getArray()) {
        auto decoded = padFromJson(item, error);
        if (!decoded)
            return std::nullopt;
        dto.pads.push_back(*decoded);
    }
    return dto;
}

std::optional<DeviceCatalogEntryDto> deviceCatalogEntryFromJson(const juce::var& json,
                                                                Error& error) {
    if (!prepareDecode(json, deviceCatalogEntrySchema(), error))
        return std::nullopt;
    DeviceCatalogEntryDto dto;
    dto.catalogId = json["catalogId"].toString();
    dto.name = json["name"].toString();
    dto.manufacturer = json["manufacturer"].toString();
    dto.category = json["category"].toString();
    dto.description = json["description"].toString();
    dto.format = json["format"].toString();
    dto.type = json["type"].toString();
    dto.instrument = static_cast<bool>(json["instrument"]);
    return dto;
}

std::optional<DevicePresetDto> devicePresetFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, devicePresetSchema(), error))
        return std::nullopt;
    DevicePresetDto dto;
    dto.id = json["id"].toString();
    dto.name = json["name"].toString();
    dto.category = json["category"].toString();
    dto.source = json["source"].toString();
    if (const auto* tags = json["tags"].getArray())
        for (const auto& tag : *tags)
            dto.tags.push_back(tag.toString());
    dto.author = json["author"].toString();
    return dto;
}

std::optional<DeviceParameterDto> deviceParameterFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, deviceParameterSchema(), error))
        return std::nullopt;
    DeviceParameterDto dto;
    dto.index = readInt(json, "index");
    dto.stableId = json["stableId"].toString();
    dto.name = json["name"].toString();
    dto.unit = json["unit"].toString();
    dto.minValue = static_cast<double>(json["minValue"]);
    dto.maxValue = static_cast<double>(json["maxValue"]);
    dto.defaultValue = static_cast<double>(json["defaultValue"]);
    dto.currentValue = static_cast<double>(json["currentValue"]);
    dto.normalizedValue = static_cast<double>(json["normalizedValue"]);
    dto.scale = PluginParameterConfigStore::scaleFromString(json["scale"].toString());
    if (const auto* choices = json["choices"].getArray()) {
        for (const auto& choice : *choices)
            dto.choices.push_back(choice.toString());
    }
    dto.visible = static_cast<bool>(json["visible"]);
    dto.miniMixer = static_cast<bool>(json["miniMixer"]);
    dto.aiAgentEnabled = static_cast<bool>(json["aiAgentEnabled"]);
    return dto;
}

std::optional<SelectionDto> selectionFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, selectionSchema(), error))
        return std::nullopt;
    SelectionDto dto;
    dto.trackId = readNullableId<TrackId>(json, "trackId");
    dto.clipId = readNullableId<ClipId>(json, "clipId");
    dto.clipIds = readIntegerArray<ClipId>(json["clipIds"]);
    dto.automationLaneId = readNullableId<AutomationLaneId>(json, "automationLaneId");
    dto.automationClipId = readNullableId<AutomationClipId>(json, "automationClipId");
    dto.noteClipId = readNullableId<ClipId>(json, "noteClipId");
    dto.noteIndices = readIntegerArray<std::int64_t>(json["noteIndices"]);
    return dto;
}

std::optional<TransportDto> transportFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, transportSchema(), error))
        return std::nullopt;
    return TransportDto{static_cast<bool>(json["playing"]), static_cast<bool>(json["recording"]),
                        static_cast<bool>(json["loopEnabled"]),
                        static_cast<double>(json["positionBeats"])};
}

std::optional<SessionDto> sessionFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, sessionSchema(), error))
        return std::nullopt;
    SessionDto dto;
    for (const auto& item : *json["scenes"].getArray()) {
        SessionSceneDto scene;
        scene.id = readInt(item, "id");
        scene.sceneIndex = readInt(item, "sceneIndex");
        scene.displayIndex = readInt(item, "displayIndex");
        scene.name = item["name"].toString();
        scene.colourArgb = decodeBoundedInt<std::uint32_t>(item["colourArgb"]);
        dto.scenes.push_back(std::move(scene));
    }
    for (const auto& item : *json["tracks"].getArray()) {
        SessionTrackDto track;
        track.trackId = readInt(item, "trackId");
        track.activeClipId = readNullableId<ClipId>(item, "activeClipId");
        track.playbackMode = item["playbackMode"].toString();
        dto.tracks.push_back(std::move(track));
    }
    for (const auto& item : *json["slots"].getArray()) {
        SessionSlotDto slot;
        slot.trackId = readInt(item, "trackId");
        slot.sceneId = readInt(item, "sceneId");
        slot.sceneIndex = readInt(item, "sceneIndex");
        slot.clipId = readNullableId<ClipId>(item, "clipId");
        slot.state = item["state"].toString();
        slot.recordArmed = static_cast<bool>(item["recordArmed"]);
        slot.recording = static_cast<bool>(item["recording"]);
        if (!item["launchSettings"].isVoid()) {
            const auto& settings = item["launchSettings"];
            slot.launchSettings = SessionClipLaunchSettingsDto{
                settings["launchMode"].toString(), settings["launchQuantize"].toString(),
                settings["followAction"].toString(),
                static_cast<double>(settings["followActionDelayBeats"]),
                readInt(settings, "followActionLoopCount")};
        }
        dto.slots.push_back(std::move(slot));
    }
    return dto;
}

std::optional<AutomationLaneDto> automationLaneFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, automationLaneSchema(), error))
        return std::nullopt;
    AutomationLaneDto dto;
    dto.id = readInt(json, "id");
    dto.type = json["type"].toString();
    dto.name = json["name"].toString();
    const auto& target = json["target"];
    dto.target.kind = target["kind"].toString();
    if (const auto& path = target["devicePath"]; path.isObject())
        dto.target.devicePath = devicePathFromJson(path);
    dto.target.parameterIndex = readInt(target, "parameterIndex");
    dto.target.modId = readInt(target, "modId");
    dto.target.modParameterIndex = readInt(target, "modParameterIndex");
    dto.target.sendBusIndex = readInt(target, "sendBusIndex");
    for (const auto& item : *json["points"].getArray()) {
        AutomationPointDto point;
        point.id = readInt(item, "id");
        point.beatPosition = static_cast<double>(item["beatPosition"]);
        point.value = static_cast<double>(item["value"]);
        point.curve = item["curve"].toString();
        point.realValue = static_cast<double>(item["realValue"]);
        dto.points.push_back(std::move(point));
    }
    dto.clipIds = readIntegerArray<AutomationClipId>(json["clipIds"]);
    dto.unit = json["unit"].toString();
    dto.minValue = static_cast<double>(json["minValue"]);
    dto.maxValue = static_cast<double>(json["maxValue"]);
    dto.scale = PluginParameterConfigStore::scaleFromString(json["scale"].toString());
    return dto;
}

std::optional<AutomationClipDto> automationClipFromJson(const juce::var& json, Error& error) {
    if (!prepareDecode(json, automationClipSchema(), error))
        return std::nullopt;
    AutomationClipDto dto;
    dto.id = readInt(json, "id");
    dto.laneId = readInt(json, "laneId");
    dto.name = json["name"].toString();
    dto.colourArgb = decodeBoundedInt<std::uint32_t>(json["colourArgb"]);
    dto.startBeat = static_cast<double>(json["startBeat"]);
    dto.lengthBeats = static_cast<double>(json["lengthBeats"]);
    dto.looping = static_cast<bool>(json["looping"]);
    dto.loopLengthBeats = static_cast<double>(json["loopLengthBeats"]);
    for (const auto& item : *json["points"].getArray()) {
        dto.points.push_back({readInt(item, "id"), static_cast<double>(item["beatPosition"]),
                              static_cast<double>(item["value"]), item["curve"].toString(),
                              static_cast<double>(item["realValue"])});
    }
    return dto;
}

namespace {

ReferenceAddressDto referenceAddressFromJson(const juce::var& json) {
    ReferenceAddressDto dto;
    dto.kind = json["kind"].toString();
    dto.trackId = readNullableId<TrackId>(json, "trackId");
    if (json["devicePath"].isObject())
        dto.devicePath = devicePathFromJson(json["devicePath"]);
    dto.automationLaneId = readNullableId<AutomationLaneId>(json, "automationLaneId");
    dto.macroId = readNullableId<MacroId>(json, "macroId");
    dto.modId = readNullableId<ModId>(json, "modId");
    dto.linkIndex = readNullableId<int>(json, "linkIndex");
    dto.parameterIndex = readNullableId<int>(json, "parameterIndex");
    dto.parameterStableId = json["parameterStableId"].toString();
    dto.bindingId = json["bindingId"].toString();
    if (const auto& route = json["route"]; route.isString())
        dto.route = route.toString();
    dto.routeIndex = readNullableId<int>(json, "routeIndex");
    return dto;
}

ReferenceImpactEntryDto referenceImpactEntryFromJson(const juce::var& json) {
    return {json["referenceKind"].toString(), referenceAddressFromJson(json["source"]),
            referenceAddressFromJson(json["target"]), json["reason"].toString()};
}

RemappedReferenceDto remappedReferenceFromJson(const juce::var& json) {
    return {json["referenceKind"].toString(), referenceAddressFromJson(json["source"]),
            referenceAddressFromJson(json["target"]), referenceAddressFromJson(json["newTarget"]),
            json["reason"].toString()};
}

}  // namespace

std::optional<ReferenceImpactResultDto> referenceImpactResultFromJson(const juce::var& json,
                                                                      Error& error) {
    if (!prepareDecode(json, referenceImpactResultSchema(), error))
        return std::nullopt;

    ReferenceImpactResultDto dto;
    const auto readEntries = [](const juce::var& value, auto& destination, auto decode) {
        for (const auto& item : *value.getArray())
            destination.push_back(decode(item));
    };
    readEntries(json["preservedReferences"], dto.preservedReferences, referenceImpactEntryFromJson);
    readEntries(json["remappedReferences"], dto.remappedReferences, remappedReferenceFromJson);
    readEntries(json["droppedReferences"], dto.droppedReferences, referenceImpactEntryFromJson);
    readEntries(json["rejectedReferences"], dto.rejectedReferences, referenceImpactEntryFromJson);
    return dto;
}

OperationRegistry::OperationRegistry() {
    const auto idResult = operationInputSchema(R"json({
        "type":"object","properties":{"id":{"type":"integer","minimum":0}},
        "required":["id"],"additionalProperties":false
    })json");
    const auto okResult = operationInputSchema(R"json({
        "type":"object","properties":{"accepted":{"type":"boolean"}},
        "required":["accepted"],"additionalProperties":false
    })json");

    auto add = [this](const char* name, const char* summary, OperationAccess access,
                      OperationHandler handler, juce::var input, juce::var output) {
        // DTO schemas are shared between input and output roles, so cap a deep
        // copy: the request-only DoS limits must never leak into a response
        // schema, which has to stay valid for anything the model can hold.
        input = input.clone();
        applyRequestLimits(input);
        // `requiredScope` is deliberately left at its `read` default here and
        // set from the policy table below, not passed in. See the comment there.
        operations_.push_back({juce::String(name), juce::String(summary), access, Scope::Read,
                               std::move(input), std::move(output), handler});
    };

    add("system.describe", "List the API version and every available operation",
        OperationAccess::Read, &handlers::systemDescribe, emptyObjectSchema(), parseSchema(R"json({
            "type":"object",
            "properties":{
                "apiVersion":{"type":"string"},
                "operations":{"type":"array"}
            },
            "required":["apiVersion","operations"],
            "additionalProperties":false
        })json"));

    add("engine.health", "Read engine binding, callback load, xruns, and recent problems",
        OperationAccess::Read, &handlers::engineHealth, emptyObjectSchema(), parseSchema(R"json({
            "type":"object","properties":{
                "engine":{"type":"string"},
                "observedAtMs":{"type":"number","minimum":0},
                "sinceMs":{"type":["number","null"],"minimum":0},
                "projectBound":{"type":["boolean","null"]},
                "audioDeviceOpen":{"type":["boolean","null"]},
                "xrunCount":{"type":["integer","null"],"minimum":0},
                "dropoutCount":{"type":["integer","null"],"minimum":0},
                "callbackLoad":{"type":["number","null"],"minimum":0},
                "renderAheadMisses":{"type":["integer","null"],"minimum":0},
                "renderAheadDiscards":{"type":["integer","null"],"minimum":0},
                "problemCoverage":{"type":"string","enum":["audioIoObservations","unavailable"]},
                "problems":{"type":"array","maxItems":32,"items":{
                    "type":"object","properties":{
                        "code":{"type":"string","enum":["audio_xrun","xrun_counter_reset",
                                                        "audio_device_unavailable"]},
                        "atMs":{"type":"number","minimum":0},
                        "count":{"type":"integer","minimum":1},
                        "likelyCause":{"type":"string",
                                       "enum":["overran","writerWait","outsideRender"]},
                        "sinceStart":{"type":["integer","null"],"minimum":0},
                        "sinceJump":{"type":["integer","null"],"minimum":0},
                        "sincePublish":{"type":["integer","null"],"minimum":0},
                        "callbacks":{"type":"array","maxItems":8,"items":{
                            "type":"object","properties":{
                                "atMs":{"type":"number","minimum":0},
                                "renderMs":{"type":"number","minimum":0},
                                "lengthMs":{"type":"number","minimum":0},
                                "sincePreviousMs":{"type":"number","minimum":0},
                                "writerWaitMs":{"type":"number","minimum":0},
                                "blocks":{"type":"integer","minimum":0},
                                "wholeBlocks":{"type":"integer","minimum":0},
                                "missedBlocks":{"type":"integer","minimum":0},
                                "started":{"type":"boolean"},
                                "jumped":{"type":"boolean"},
                                "published":{"type":"boolean"}
                            },"required":["atMs","renderMs","lengthMs","sincePreviousMs",
                                          "writerWaitMs","blocks","wholeBlocks",
                                          "missedBlocks","started","jumped","published"],
                            "additionalProperties":false
                        }}
                    },"required":["code","atMs","count"],"additionalProperties":false
                }},
                "discardedProblemCount":{"type":"integer","minimum":0}
            },
            "required":["engine","observedAtMs","sinceMs","projectBound",
                        "audioDeviceOpen","xrunCount","dropoutCount","callbackLoad",
                        "renderAheadMisses","renderAheadDiscards",
                        "problemCoverage","problems","discardedProblemCount"],
            "additionalProperties":false
        })json"));

    add("meters.read", "Read one bounded track and master peak snapshot", OperationAccess::Read,
        &handlers::metersRead, emptyObjectSchema(), parseSchema(R"json({
            "type":"object","properties":{
                "observedAtMs":{"type":"number","minimum":0},
                "tracks":{"type":"array","maxItems":128,"items":{
                    "type":"object","properties":{
                        "trackId":{"type":"integer","minimum":0},
                        "available":{"type":"boolean"},
                        "peakL":{"type":["number","null"],"minimum":0},
                        "peakR":{"type":["number","null"],"minimum":0},
                        "clipped":{"type":["boolean","null"]}
                    },"required":["trackId","available","peakL","peakR","clipped"],
                    "additionalProperties":false
                }},
                "truncatedTrackCount":{"type":"integer","minimum":0},
                "master":{"type":"object","properties":{
                    "available":{"type":"boolean"},
                    "peakL":{"type":["number","null"],"minimum":0},
                    "peakR":{"type":["number","null"],"minimum":0},
                    "clipped":{"type":["boolean","null"]}
                },"required":["available","peakL","peakR","clipped"],
                "additionalProperties":false}
            },"required":["observedAtMs","tracks","truncatedTrackCount","master"],
            "additionalProperties":false
        })json"));

    const auto jobIdInput = operationInputSchema(R"json({
        "type":"object","properties":{"jobId":{"type":"string","minLength":1,"maxLength":128}},
        "required":["jobId"],"additionalProperties":false
    })json");
    add("jobs.list", "List asynchronous jobs owned by this connection", OperationAccess::Read,
        &handlers::jobsList, emptyObjectSchema(), arraySchema(remoteJobSchema()));
    add("jobs.get", "Inspect one asynchronous job owned by this connection", OperationAccess::Read,
        &handlers::jobsGet, jobIdInput, remoteJobSchema());
    add("jobs.cancel", "Cancel one owned asynchronous job", OperationAccess::Control,
        &handlers::jobsCancel, jobIdInput, remoteJobSchema());

    add("engine.renderRange",
        "Render an explicit project range to an absolute path; with stemTrackId, that track's "
        "output alone (what feeds it included, the master's devices left out)",
        OperationAccess::Control, &handlers::engineRenderRange, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "path":{"type":"string","minLength":1,"maxLength":4096},
                "range":{"type":"object","properties":{
                    "unit":{"type":"string","enum":["beats","seconds"]},
                    "start":{"type":"number","minimum":0,"maximum":1000000},
                    "end":{"type":"number","exclusiveMinimum":0,"maximum":1000000}
                },"required":["unit","start","end"],"additionalProperties":false},
                "format":{"type":"string","enum":["wav","flac","opus","mp3"]},
                "bitrateKbps":{"type":"integer",
                               "enum":[32,40,48,56,64,80,96,112,128,160,192,224,256,320,510]},
                "vbrQuality":{"type":"integer","minimum":0,"maximum":9},
                "sampleRate":{"type":"integer","enum":[44100,48000,88200,96000,176400,192000]},
                "bitDepth":{"type":"integer","enum":[16,24,32]},
                "dither":{"type":"string","enum":["none","tpdf","shaped"]},
                "normalise":{"type":"boolean"},
                "normaliseToDb":{"type":"number","minimum":-60,"maximum":0},
                "includeMasterEffects":{"type":"boolean"},
                "includeTrackEffects":{"type":"boolean"},
                "realTime":{"type":"boolean"},
                "tailSeconds":{"type":"number","minimum":0,"maximum":60},
                "stemTrackId":{"type":"integer","minimum":0},
                "overwritePolicy":{"type":"string","enum":["fail","replace"]}
            },
            "required":["path","range","format","sampleRate","bitDepth","dither",
                        "normalise","normaliseToDb","includeMasterEffects","includeTrackEffects",
                        "realTime","tailSeconds","overwritePolicy"],
            "additionalProperties":false
        })json"),
        remoteJobSchema());
    const auto trackIdInput = operationInputSchema(R"json({
        "type":"object","properties":{"trackId":{"type":"integer","minimum":0}},
        "required":["trackId"],"additionalProperties":false
    })json");
    add("tracks.freeze", "Freeze a track: render it offline and play the render in its place",
        OperationAccess::Control, &handlers::tracksFreeze, trackIdInput, remoteJobSchema());
    add("tracks.unfreeze", "Unfreeze a track so its devices play live again",
        OperationAccess::Write, &handlers::tracksUnfreeze, trackIdInput, trackSchema());
    const auto masterCaptureInput = operationInputSchema(R"json({
        "type":"object","properties":{
            "path":{"type":"string","minLength":1,"maxLength":4096},
            "format":{"type":"string","enum":["wav","flac"]},
            "bitDepth":{"type":"integer","enum":[16,24,32]},
            "overwritePolicy":{"type":"string","enum":["fail","replace"]}
        },
        "required":["path","format","bitDepth","overwritePolicy"],
        "additionalProperties":false
    })json");
    add("engine.masterCapture.start", "Capture the true master callback output",
        OperationAccess::Control, &handlers::engineMasterCaptureStart, masterCaptureInput,
        remoteJobSchema());
    add("engine.masterCapture.stop", "Stop and finalise one owned master capture",
        OperationAccess::Control, &handlers::engineMasterCaptureStop, jobIdInput,
        remoteJobSchema());
    add("capture.recentMaster",
        "KEEP: what was just played, as notes on the track that heard them when a MIDI device "
        "was played, else as master audio on a new track. A transport pass lands where it was "
        "heard, a phrase played while stopped at the playhead; at most bars bars (default: the "
        "Capture Length setting). Fails when the capture buffer is off",
        OperationAccess::Write, &handlers::captureRecentMaster, operationInputSchema(R"json({
            "type":"object",
            "properties":{"bars":{"type":"integer","minimum":1,"maximum":64}},
            "additionalProperties":false
        })json"),
        parseSchema(R"json({
            "type":"object","properties":{
                "trackId":{"type":"integer"},
                "clipId":{"type":"integer"},
                "startBeat":{"type":"number"},
                "lengthBeats":{"type":"number"},
                "filePath":{"type":"string"},
                "midiTrackId":{"type":"integer"},
                "midiClipId":{"type":"integer"}
            },"required":["trackId","clipId","startBeat","lengthBeats","filePath"],
            "additionalProperties":false
        })json"));
    add("engine.masterCapture.status", "Read master-capture capability and activity",
        OperationAccess::Read, &handlers::engineMasterCaptureStatus, emptyObjectSchema(),
        parseSchema(R"json({
            "type":"object","properties":{
                "supported":{"type":"boolean"},
                "active":{"type":"boolean"},
                "failed":{"type":"boolean"},
                "jobId":{"type":["string","null"]}
            },"required":["supported","active","failed","jobId"],
            "additionalProperties":false
        })json"));

    add("project.get", "Get safe project metadata", OperationAccess::Read, &handlers::projectGet,
        emptyObjectSchema(), projectSchema());
    const auto projectTransitionInput = operationInputSchema(R"json({
        "type":"object",
        "properties":{"discardUnsavedChanges":{"type":"boolean"}},
        "additionalProperties":false
    })json");
    add("project.new", "Create an untitled project", OperationAccess::Write, &handlers::projectNew,
        projectTransitionInput, projectSchema());
    add("project.close", "Close the current project", OperationAccess::Write,
        &handlers::projectClose, projectTransitionInput, projectSchema());
    add("project.open", "Open a project from an absolute path", OperationAccess::Control,
        &handlers::projectOpen, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "path":{"type":"string","minLength":1,"maxLength":4096},
                "dirtyPolicy":{"type":"string","enum":["fail","discard"]},
                "autosavePolicy":{"type":"string","enum":["fail","recover","ignore"]},
                "missingMediaPolicy":{"type":"string","enum":["fail","allow"]},
                "unavailableDevicePolicy":{"type":"string","enum":["fail","allow"]}
            },
            "required":["path","dirtyPolicy","autosavePolicy","missingMediaPolicy",
                        "unavailableDevicePolicy"],
            "additionalProperties":false
        })json"),
        remoteJobSchema());
    add("project.save", "Save the project to its existing target", OperationAccess::Write,
        &handlers::projectSave, emptyObjectSchema(), projectSchema());
    add("project.saveAs", "Save to an absolute path", OperationAccess::Control,
        &handlers::projectSaveAs, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "path":{"type":"string","minLength":1,"maxLength":4096},
                "overwritePolicy":{"type":"string","enum":["fail","replace"]},
                "mediaPolicy":{"type":"string","enum":["copy","move"]}
            },
            "required":["path","overwritePolicy","mediaPolicy"],
            "additionalProperties":false
        })json"),
        remoteJobSchema());
    add("project.setTempo", "Set the project tempo", OperationAccess::Write,
        &handlers::projectSetTempo, operationInputSchema(R"json({
            "type":"object","properties":{"tempo":{"type":"number","minimum":20,"maximum":400}},
            "required":["tempo"],"additionalProperties":false
        })json"),
        projectSchema());
    add("project.setTimeSignature", "Set the project time signature", OperationAccess::Write,
        &handlers::projectSetTimeSignature, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "numerator":{"type":"integer","minimum":1,"maximum":32},
                "denominator":{"type":"integer","enum":[1,2,4,8,16,32]}
            },
            "required":["numerator","denominator"],"additionalProperties":false
        })json"),
        projectSchema());
    add("project.setLoopRange", "Set the project loop range in beats", OperationAccess::Write,
        &handlers::projectSetLoopRange, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "startBeat":{"type":"number","minimum":0},
                "endBeat":{"type":"number","exclusiveMinimum":0}
            },
            "required":["startBeat","endBeat"],"additionalProperties":false
        })json"),
        projectSchema());

    add("trackPresets.list", "List saved track-chain presets by opaque id", OperationAccess::Read,
        &handlers::trackPresetsList, emptyObjectSchema(), arraySchema(trackPresetSchema()));

    add("chordTrack.get", "Get the singleton chord track and ordered progression",
        OperationAccess::Read, &handlers::chordTrackGet, emptyObjectSchema(), chordTrackSchema());
    add("chordTrack.ensure", "Create the singleton chord track when absent", OperationAccess::Write,
        &handlers::chordTrackEnsure, emptyObjectSchema(), chordTrackSchema());
    add("chordTrack.replaceProgression", "Replace the chord track's structured progression",
        OperationAccess::Write, &handlers::chordTrackReplaceProgression,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "chords":{"type":"array","maxItems":256,"items":{
                    "type":"object","properties":{
                        "startBeat":{"type":"number","minimum":0,"maximum":1000000},
                        "lengthBeats":{"type":"number","exclusiveMinimum":0,"maximum":1000000},
                        "root":{"type":"string","enum":["C","C#","D","D#","E","F","F#","G","G#","A","A#","B"]},
                        "quality":{"type":"string","minLength":1,"maxLength":32}
                    },"required":["startBeat","lengthBeats","root","quality"],
                    "additionalProperties":false
                }},
                "voicing":{"type":"string","const":"root"},
                "inversion":{"type":"integer","const":0},
                "octave":{"type":"integer","minimum":0,"maximum":6}
            },"required":["chords"],"additionalProperties":false
        })json"),
        chordTrackSchema());
    add("chordTrack.detect", "Detect a structured progression in a MIDI clip range",
        OperationAccess::Read, &handlers::chordTrackDetect, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "sourceClipId":{"type":"integer","minimum":0},
                "startBeat":{"type":"number","minimum":0,"maximum":1000000},
                "endBeat":{"type":"number","exclusiveMinimum":0,"maximum":1000000},
                "windowBeats":{"type":"number","exclusiveMinimum":0,"maximum":64}
            },
            "required":["sourceClipId","startBeat","endBeat","windowBeats"],
            "additionalProperties":false
        })json"),
        chordDetectionResultSchema());
    auto extractOutput = parseSchema(R"json({
        "type":"object",
        "properties":{
            "detection":{},
            "createdClipId":{"type":["integer","null"],"minimum":0},
            "chordTrack":{}
        },
        "required":["detection","createdClipId","chordTrack"],
        "additionalProperties":false
    })json");
    extractOutput["properties"].getDynamicObject()->setProperty("detection",
                                                                chordDetectionResultSchema());
    extractOutput["properties"].getDynamicObject()->setProperty("chordTrack", chordTrackSchema());
    add("chordTrack.extract", "Detect and atomically materialise a chord-track progression",
        OperationAccess::Write, &handlers::chordTrackExtract, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "sourceClipId":{"type":"integer","minimum":0},
                "startBeat":{"type":"number","minimum":0,"maximum":1000000},
                "endBeat":{"type":"number","exclusiveMinimum":0,"maximum":1000000},
                "windowBeats":{"type":"number","exclusiveMinimum":0,"maximum":64},
                "destinationStartBeat":{"type":"number","minimum":0,"maximum":1000000},
                "populatedPolicy":{"type":"string","enum":["fail","replace","merge"]},
                "voicing":{"type":"string","const":"root"},
                "octave":{"type":"integer","minimum":0,"maximum":6}
            },
            "required":["sourceClipId","startBeat","endBeat","windowBeats",
                        "destinationStartBeat","populatedPolicy","voicing","octave"],
            "additionalProperties":false
        })json"),
        extractOutput);
    add("chordTrack.sendToTrack", "Bake an addressed progression to a normal MIDI track",
        OperationAccess::Write, &handlers::chordTrackSendToTrack, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "sourceClipId":{"type":"integer","minimum":0},
                "targetTrackId":{"type":"integer","minimum":0},
                "startBeat":{"type":"number","minimum":0,"maximum":1000000},
                "occupiedPolicy":{"type":"string","enum":["fail","replace"]},
                "voicing":{"type":"string","const":"source"},
                "instrumentPolicy":{"type":"string","enum":["preserve_target","require_existing"]}
            },
            "required":["sourceClipId","targetTrackId","startBeat","occupiedPolicy",
                        "voicing","instrumentPolicy"],
            "additionalProperties":false
        })json"),
        clipSchema());

    add("tracks.list", "List tracks", OperationAccess::Read, &handlers::tracksList,
        emptyObjectSchema(), arraySchema(trackSchema()));
    add("tracks.get", "Get one track", OperationAccess::Read, &handlers::tracksGet,
        operationInputSchema(R"json({
            "type":"object","properties":{"trackId":{"anyOf":[
                {"type":"integer","const":-2},{"type":"integer","minimum":0}]}},
            "required":["trackId"],"additionalProperties":false
        })json"),
        trackSchema());
    add("tracks.create", "Create a track", OperationAccess::Write, &handlers::tracksCreate,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "name":{"type":"string"},
                "type":{"type":"string","enum":["audio","group","aux","chord"]}
            },
            "required":["name","type"],"additionalProperties":false
        })json"),
        idResult);
    add("tracks.createFromPreset", "Create a track from a saved track-chain preset",
        OperationAccess::Write, &handlers::tracksCreateFromPreset, operationInputSchema(R"json({
            "type":"object",
            "properties":{"presetId":{"type":"string","minLength":1}},
            "required":["presetId"],"additionalProperties":false
        })json"),
        parseSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "deviceGraph":{}
            },
            "required":["trackId","deviceGraph"],"additionalProperties":false
        })json"));
    operations_.back().outputSchema["properties"].getDynamicObject()->setProperty(
        "deviceGraph", deviceGraphSchema());
    add("tracks.applyPreset", "Apply an opaque chain preset to an existing track",
        OperationAccess::Write, &handlers::tracksApplyPreset, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "presetId":{"type":"string","minLength":1}
            },
            "required":["trackId","presetId"],"additionalProperties":false
        })json"),
        parseSchema(R"json({
            "type":"object",
            "properties":{"trackId":{"type":"integer","minimum":0},
                          "deviceGraph":{},"referenceImpact":{}},
            "required":["trackId","deviceGraph","referenceImpact"],
            "additionalProperties":false
        })json"));
    operations_.back().outputSchema["properties"].getDynamicObject()->setProperty(
        "deviceGraph", deviceGraphSchema());
    operations_.back().outputSchema["properties"].getDynamicObject()->setProperty(
        "referenceImpact", referenceImpactResultSchema());
    add("tracks.update", "Update track mixer, display, or input state", OperationAccess::Write,
        &handlers::tracksUpdate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "name":{"type":"string"},
                "volume":{"type":"number","minimum":0},
                "pan":{"type":"number","minimum":-1,"maximum":1},
                "muted":{"type":"boolean"},
                "soloed":{"type":"boolean"},
                "colourArgb":{"type":"integer","minimum":0,"maximum":4294967295},
                "recordArmed":{"type":"boolean"},
                "inputMonitor":{"type":"string","enum":["off","in","auto"]}
            },
            "required":["trackId"],"additionalProperties":false
        })json"),
        trackSchema());
    add("tracks.delete", "Delete a track", OperationAccess::Write, &handlers::tracksDelete,
        operationInputSchema(R"json({
            "type":"object","properties":{"trackId":{"type":"integer","minimum":0}},
            "required":["trackId"],"additionalProperties":false
        })json"),
        okResult);
    add("tracks.group", "Group tracks under a new group track", OperationAccess::Write,
        &handlers::tracksGroup, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackIds":{"type":"array","minItems":1,
                            "items":{"type":"integer","minimum":0}},
                "name":{"type":"string"}
            },
            "required":["trackIds","name"],"additionalProperties":false
        })json"),
        idResult);
    add("tracks.move", "Move a track to a one-based position in the track list",
        OperationAccess::Write, &handlers::tracksMove, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "position":{"type":"integer","minimum":1}
            },
            "required":["trackId","position"],"additionalProperties":false
        })json"),
        okResult);

    add("routing.endpoints.list", "List safe audio and MIDI routing endpoints",
        OperationAccess::Read, &handlers::routingListEndpoints, emptyObjectSchema(),
        arraySchema(routingEndpointSchema()));
    add("routing.get", "Get one track's audio and MIDI routing", OperationAccess::Read,
        &handlers::routingGet, operationInputSchema(R"json({
            "type":"object","properties":{"trackId":{"type":"integer","minimum":0}},
            "required":["trackId"],"additionalProperties":false
        })json"),
        trackRoutingSchema());
    add("routing.set",
        "Atomically set track audio and MIDI routes and MIDI channels. Any number of tracks "
        "may send their MIDI Out to one track; a channel of 0 is any in, as it is out",
        OperationAccess::Write, &handlers::routingSet, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "audioInputEndpointId":{"type":"string","minLength":1},
                "midiInputEndpointId":{"type":"string","minLength":1},
                "audioOutputEndpointId":{"type":"string","minLength":1},
                "midiOutputEndpointId":{"type":"string","minLength":1},
                "midiInputChannel":{"type":"integer","minimum":0,"maximum":16},
                "midiOutputChannel":{"type":"integer","minimum":0,"maximum":16}
            },
            "required":["trackId"],"additionalProperties":false
        })json"),
        parseSchema(R"json({
            "type":"object",
            "properties":{"routing":{},"droppedConnections":{"type":"array"}},
            "required":["routing","droppedConnections"],"additionalProperties":false
        })json"));
    operations_.back().outputSchema["properties"].getDynamicObject()->setProperty(
        "routing", trackRoutingSchema());
    operations_.back()
        .outputSchema["properties"]["droppedConnections"]
        .getDynamicObject()
        ->setProperty("items", droppedRoutingConnectionSchema());

    add("sends.list", "List one track's sends", OperationAccess::Read, &handlers::sendsList,
        operationInputSchema(R"json({
            "type":"object","properties":{"trackId":{"type":"integer","minimum":0}},
            "required":["trackId"],"additionalProperties":false
        })json"),
        arraySchema(trackSendSchema()));
    const auto sendMutationOutput = [] {
        auto schema = parseSchema(R"json({
            "type":"object",
            "properties":{"send":{},"invalidatedConnections":{"type":"array"}},
            "required":["send","invalidatedConnections"],"additionalProperties":false
        })json");
        schema["properties"].getDynamicObject()->setProperty("send", trackSendSchema());
        schema["properties"]["invalidatedConnections"].getDynamicObject()->setProperty(
            "items", invalidatedSendConnectionSchema());
        return schema;
    }();
    add("sends.create", "Create an atomic track send", OperationAccess::Write,
        &handlers::sendsCreate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "destinationEndpointId":{"type":"string","minLength":1},
                "level":{"type":"number","minimum":0,"maximum":1},
                "enabled":{"type":"boolean"},
                "position":{"type":"string","enum":["pre_fader","post_fader"]}
            },
            "required":["trackId","destinationEndpointId"],"additionalProperties":false
        })json"),
        sendMutationOutput);
    add("sends.update", "Update an atomic track send", OperationAccess::Write,
        &handlers::sendsUpdate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "sendId":{"type":"string","minLength":1},
                "destinationEndpointId":{"type":"string","minLength":1},
                "level":{"type":"number","minimum":0,"maximum":1},
                "enabled":{"type":"boolean"},
                "position":{"type":"string","enum":["pre_fader","post_fader"]}
            },
            "required":["sendId"],"additionalProperties":false
        })json"),
        sendMutationOutput);
    auto sendRemoveOutput = parseSchema(R"json({
        "type":"object",
        "properties":{
            "removedSendId":{"type":"string","minLength":1},
            "invalidatedConnections":{"type":"array"}
        },
        "required":["removedSendId","invalidatedConnections"],"additionalProperties":false
    })json");
    sendRemoveOutput["properties"]["invalidatedConnections"].getDynamicObject()->setProperty(
        "items", invalidatedSendConnectionSchema());
    add("sends.remove", "Remove an atomic track send", OperationAccess::Write,
        &handlers::sendsRemove, operationInputSchema(R"json({
            "type":"object","properties":{"sendId":{"type":"string","minLength":1}},
            "required":["sendId"],"additionalProperties":false
        })json"),
        sendRemoveOutput);
    add("sidechains.list", "List device and rack sidechains and their capabilities",
        OperationAccess::Read, &handlers::sidechainsList, operationInputSchema(R"json({
            "type":"object","properties":{"trackId":{"anyOf":[
                {"type":"integer","const":-2},{"type":"integer","minimum":0}]}},
            "additionalProperties":false
        })json"),
        arraySchema(sidechainViewSchema()));
    add("sidechains.get", "Inspect one device or rack sidechain and its capabilities",
        OperationAccess::Read, &handlers::sidechainsGet, operationInputSchema(R"json({
            "type":"object","properties":{"ownerPath":{}},
            "required":["ownerPath"],"additionalProperties":false
        })json"),
        sidechainViewSchema());
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "ownerPath", devicePathSchema());
    add("sidechains.set", "Atomically configure or clear one device or rack sidechain",
        OperationAccess::Write, &handlers::sidechainsSet, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "ownerPath":{},
                "sourceEndpointId":{"anyOf":[{"type":"string","minLength":1},{"type":"null"}]},
                "type":{"type":"string","enum":["audio","midi"]},
                "tapPoint":{"type":"string","enum":["preFx","postFx","postFader"]},
                "gainDb":{"type":"number","minimum":-60,"maximum":24},
                "enabled":{"type":"boolean"},
                "listen":{"type":"boolean"},
                "highPassEnabled":{"type":"boolean"},
                "highPassHz":{"type":"number","minimum":20,"maximum":20000},
                "lowPassEnabled":{"type":"boolean"},
                "lowPassHz":{"type":"number","minimum":20,"maximum":20000},
                "noteLow":{"type":"integer","minimum":0,"maximum":127},
                "noteHigh":{"type":"integer","minimum":0,"maximum":127},
                "channelMapping":{"type":"string","enum":["automatic"]}
            },
            "required":["ownerPath"],"additionalProperties":false
        })json"),
        parseSchema(R"json({
            "type":"object",
            "properties":{"sidechain":{},"referenceImpact":{}},
            "required":["sidechain","referenceImpact"],"additionalProperties":false
        })json"));
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "ownerPath", devicePathSchema());
    operations_.back().outputSchema["properties"].getDynamicObject()->setProperty(
        "sidechain", sidechainViewSchema());
    operations_.back().outputSchema["properties"].getDynamicObject()->setProperty(
        "referenceImpact", referenceImpactResultSchema());

    add("clips.list", "List clips with optional track and view filters", OperationAccess::Read,
        &handlers::clipsList, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "view":{"type":"string","enum":["arrangement","session"]}
            },
            "additionalProperties":false
        })json"),
        arraySchema(clipSchema()));
    add("clips.get", "Get one clip", OperationAccess::Read, &handlers::clipsGet,
        operationInputSchema(R"json({
            "type":"object","properties":{"clipId":{"type":"integer","minimum":0}},
            "required":["clipId"],"additionalProperties":false
        })json"),
        clipSchema());
    add("clips.createMidi", "Create a MIDI clip", OperationAccess::Write,
        &handlers::clipsCreateMidi, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "lengthBeats":{"type":"number","exclusiveMinimum":0},
                "placement":{}
            },
            "required":["lengthBeats","placement"],
            "additionalProperties":false
        })json"),
        idResult);
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "placement", clipDestinationSchema());
    add("clips.loadSample", "Load an audio file as a clip, as a drop onto a track does",
        OperationAccess::Write, &handlers::clipsLoadSample, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "samplePath":{"type":"string","minLength":1,"maxLength":4096},
                "placement":{}
            },
            "required":["samplePath","placement"],
            "additionalProperties":false
        })json"),
        idResult);
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "placement", clipDestinationSchema());
    add("clips.addMidiNote", "Add a note to a MIDI clip", OperationAccess::Write,
        &handlers::clipsAddMidiNote, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "note":{"type":"integer","minimum":0,"maximum":127},
                "velocity":{"type":"integer","minimum":0,"maximum":127},
                "startBeat":{"type":"number","minimum":0},
                "lengthBeats":{"type":"number","exclusiveMinimum":0}
            },
            "required":["clipId","note","velocity","startBeat","lengthBeats"],
            "additionalProperties":false
        })json"),
        clipSchema());
    add("clips.listMidiEvents", "List every expressive MIDI event in a clip", OperationAccess::Read,
        &handlers::clipsListMidiEvents, operationInputSchema(R"json({
            "type":"object","properties":{"clipId":{"type":"integer","minimum":0}},
            "required":["clipId"],"additionalProperties":false
        })json"),
        arraySchema(midiEventSchema()));
    add("clips.addMidiEvents", "Atomically add MIDI events", OperationAccess::Write,
        &handlers::clipsAddMidiEvents, midiEventMutationInputSchema(midiEventCreateSchema(), false),
        clipSchema());
    add("clips.updateMidiEvents", "Atomically update MIDI events by id", OperationAccess::Write,
        &handlers::clipsUpdateMidiEvents, midiEventMutationInputSchema(midiEventSchema(), false),
        clipSchema());
    add("clips.replaceMidiEvents", "Atomically replace every MIDI event in a clip",
        OperationAccess::Write, &handlers::clipsReplaceMidiEvents,
        midiEventMutationInputSchema(midiEventCreateSchema(), true), clipSchema());
    add("clips.deleteMidiEvents", "Atomically delete MIDI events by id", OperationAccess::Write,
        &handlers::clipsDeleteMidiEvents, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "eventIds":{"type":"array","minItems":1,"maxItems":4096,
                            "items":{"type":"integer","minimum":1}}
            },
            "required":["clipId","eventIds"],"additionalProperties":false
        })json"),
        clipSchema());
    add("clips.delete", "Delete a clip", OperationAccess::Write, &handlers::clipsDelete,
        operationInputSchema(R"json({
            "type":"object","properties":{"clipId":{"type":"integer","minimum":0}},
            "required":["clipId"],"additionalProperties":false
        })json"),
        okResult);
    add("clips.move", "Move a clip to an arrangement position or session slot",
        OperationAccess::Write, &handlers::clipsMove, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "destination":{}
            },
            "required":["clipId","destination"],"additionalProperties":false
        })json"),
        clipSchema());
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "destination", clipDestinationSchema());
    add("clips.resize", "Resize a clip from its start or end edge", OperationAccess::Write,
        &handlers::clipsResize, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "lengthBeats":{"type":"number","exclusiveMinimum":0},
                "edge":{"type":"string","enum":["start","end"]}
            },
            "required":["clipId","lengthBeats","edge"],"additionalProperties":false
        })json"),
        clipSchema());
    add("clips.split",
        "Split an arrangement clip at one or more beats inside it; returns the pieces in "
        "timeline order",
        OperationAccess::Write, &handlers::clipsSplit, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "beats":{"type":"array","minItems":1,"items":{"type":"number","minimum":0}}
            },
            "required":["clipId","beats"],"additionalProperties":false
        })json"),
        arraySchema(clipSchema()));
    add("clips.join",
        "Join arrangement clips on one track, each starting where the one before ends, into the "
        "first",
        OperationAccess::Write, &handlers::clipsJoin, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipIds":{"type":"array","minItems":2,"items":{"type":"integer","minimum":0}}
            },
            "required":["clipIds"],"additionalProperties":false
        })json"),
        clipOrJobSchema());
    add("clips.analyzeSpeech",
        "Find the phrases, breaths and silences of a vocal audio clip, in timeline beats, with "
        "each phrase's loudness and, with transcribe, its words; runs as a job",
        OperationAccess::Read, &handlers::clipsAnalyzeSpeech, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "startBeat":{"type":"number","minimum":0},
                "endBeat":{"type":"number","minimum":0},
                "targetLoudness":{"type":"number","minimum":-70,"maximum":0},
                "minSilenceSeconds":{"type":"number","minimum":0.02,"maximum":10},
                "breathMinSeconds":{"type":"number","minimum":0.02,"maximum":5},
                "breathMaxSeconds":{"type":"number","minimum":0.02,"maximum":5},
                "paddingSeconds":{"type":"number","minimum":0,"maximum":1},
                "thresholdDb":{"type":"number","minimum":-120,"maximum":0},
                "transcribe":{"type":"boolean"}
            },
            "required":["clipId"],"additionalProperties":false
        })json"),
        remoteJobSchema());
    add("clips.duplicate", "Duplicate a clip to an arrangement position or session slot",
        OperationAccess::Write, &handlers::clipsDuplicate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "destination":{}
            },
            "required":["clipId","destination"],"additionalProperties":false
        })json"),
        clipSchema());
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "destination", clipDestinationSchema());
    add("clips.update", "Update clip name, enabled state, or groove (played as a time bend)",
        OperationAccess::Write, &handlers::clipsUpdate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "name":{"type":"string"},
                "enabled":{"type":"boolean"},
                "grooveTemplate":{"type":"string"}
            },
            "required":["clipId"],"additionalProperties":false
        })json"),
        clipSchema());
    add("clips.updateAudio",
        "Update an audio clip's playback mode, looping, source tempo, stretch, reverse, fades, "
        "volume, gain, auto crossfade, and gain envelope",
        OperationAccess::Write, &handlers::clipsUpdateAudio, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "playback":{"type":"string","enum":["free","beat"]},
                "looping":{"type":"boolean"},
                "sourceBpm":{"type":"number","minimum":20,"maximum":999},
                "stretch":{"type":"string","enum":["off","signalsmith","soundtouch","soundtouch_hq"]},
                "reversed":{"type":"boolean"},
                "fadeInSeconds":{"type":"number","minimum":0,"maximum":600},
                "fadeOutSeconds":{"type":"number","minimum":0,"maximum":600},
                "fadeInCurve":{"type":"string","enum":["linear","convex","concave","s_curve"]},
                "fadeOutCurve":{"type":"string","enum":["linear","convex","concave","s_curve"]},
                "volumeDb":{"type":"number"},
                "gainDb":{"type":"number"},
                "autoCrossfade":{"type":"boolean"},
                "gainEnvelope":{"type":"array","items":{
                    "type":"object",
                    "properties":{
                        "sourceSeconds":{"type":"number","minimum":0},
                        "gainDb":{"type":"number"},
                        "curve":{"type":"string","enum":["linear","bezier","step","hard_corner"]}
                    },
                    "required":["sourceSeconds","gainDb"],
                    "additionalProperties":false
                }}
            },
            "required":["clipId"],"additionalProperties":false
        })json"),
        clipSchema());
    add("clips.setCrossfade",
        "Set the crossfade between two audio clips that meet on a track, as the overlap from "
        "startBeat to endBeat; equal beats remove it",
        OperationAccess::Write, &handlers::clipsSetCrossfade, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "leftClipId":{"type":"integer","minimum":0},
                "rightClipId":{"type":"integer","minimum":0},
                "startBeat":{"type":"number","minimum":0},
                "endBeat":{"type":"number","minimum":0}
            },
            "required":["leftClipId","rightClipId","startBeat","endBeat"],
            "additionalProperties":false
        })json"),
        arraySchema(clipSchema()));
    add("clips.transpose", "Transpose every note in a MIDI clip by semitones",
        OperationAccess::Write, &handlers::clipsTranspose, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "semitones":{"type":"integer","minimum":-127,"maximum":127}
            },
            "required":["clipId","semitones"],"additionalProperties":false
        })json"),
        clipSchema());
    add("clips.quantize",
        "Quantize a MIDI clip's notes to a beat grid; all notes when noteIndices is absent",
        OperationAccess::Write, &handlers::clipsQuantize, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "gridResolution":{"type":"number","exclusiveMinimum":0,"maximum":16},
                "noteIndices":{"type":"array","items":{"type":"integer","minimum":0}},
                "mode":{"type":"string","enum":["start","length","start_and_length"]}
            },
            "required":["clipId","gridResolution"],"additionalProperties":false
        })json"),
        clipSchema());
    add("clips.sliceNotes",
        "Slice a MIDI clip's notes into equal subdivisions; all notes when noteIndices is absent",
        OperationAccess::Write, &handlers::clipsSliceNotes, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "subdivisions":{"type":"integer","minimum":2,"maximum":64},
                "noteIndices":{"type":"array","items":{"type":"integer","minimum":0}}
            },
            "required":["clipId","subdivisions"],"additionalProperties":false
        })json"),
        clipSchema());

    add("devices.list", "List safe device and rack graph metadata", OperationAccess::Read,
        &handlers::devicesList, operationInputSchema(R"json({
            "type":"object","properties":{"trackId":{"type":"integer","minimum":0}},
            "additionalProperties":false
        })json"),
        deviceGraphSchema());
    auto addPadOperation = [&](const char* name, const char* summary, OperationAccess access,
                               OperationHandler handler, const char* inputJson, juce::var output) {
        add(name, summary, access, handler, operationInputSchema(inputJson), output);
        operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
            "gridPath", devicePathSchema());
    };
    addPadOperation("pads.list", "List all 64 slots of a Drum Grid", OperationAccess::Read,
                    &handlers::padsList, R"json({
        "type":"object","properties":{"gridPath":{}},
        "required":["gridPath"],"additionalProperties":false
    })json",
                    arraySchema(padSchema()));
    addPadOperation("pads.create", "Create an empty pad chain", OperationAccess::Write,
                    &handlers::padsCreate, R"json({
        "type":"object","properties":{"gridPath":{},"padIndex":{"type":"integer","minimum":0,"maximum":63}},
        "required":["gridPath","padIndex"],"additionalProperties":false
    })json",
                    padSchema());
    addPadOperation("pads.setDevice", "Replace a pad voice with a catalogue device",
                    OperationAccess::Write, &handlers::padsSetDevice, R"json({
        "type":"object","properties":{"gridPath":{},"padIndex":{"type":"integer","minimum":0,"maximum":63},
        "catalogId":{"type":"string","minLength":1}},
        "required":["gridPath","padIndex","catalogId"],"additionalProperties":false
    })json",
                    padSchema());
    addPadOperation("pads.setSample",
                    "Replace a pad voice with a sampler using a host-local audio file",
                    OperationAccess::Write, &handlers::padsSetSample, R"json({
        "type":"object","properties":{"gridPath":{},"padIndex":{"type":"integer","minimum":0,"maximum":63},
        "samplePath":{"type":"string","minLength":1}},
        "required":["gridPath","padIndex","samplePath"],"additionalProperties":false
    })json",
                    padSchema());
    addPadOperation("pads.clear", "Clear one pad", OperationAccess::Write, &handlers::padsClear,
                    R"json({
        "type":"object","properties":{"gridPath":{},"padIndex":{"type":"integer","minimum":0,"maximum":63}},
        "required":["gridPath","padIndex"],"additionalProperties":false
    })json",
                    okResult);
    addPadOperation("pads.swap", "Swap two single-note pads", OperationAccess::Write,
                    &handlers::padsSwap, R"json({
        "type":"object","properties":{"gridPath":{},"padA":{"type":"integer","minimum":0,"maximum":63},
        "padB":{"type":"integer","minimum":0,"maximum":63}},
        "required":["gridPath","padA","padB"],"additionalProperties":false
    })json",
                    okResult);
    addPadOperation("pads.update", "Edit pad notes, level, pan, and switches",
                    OperationAccess::Write, &handlers::padsUpdate, R"json({
        "type":"object","properties":{"gridPath":{},"padIndex":{"type":"integer","minimum":0,"maximum":63},
        "lowNote":{"type":"integer","minimum":24,"maximum":87},
        "highNote":{"type":"integer","minimum":24,"maximum":87},
        "rootNote":{"type":"integer","minimum":0,"maximum":127},
        "levelDb":{"type":"number","minimum":-60,"maximum":6},
        "pan":{"type":"number","minimum":-1,"maximum":1},
        "muted":{"type":"boolean"},"solo":{"type":"boolean"},
        "bypassed":{"type":"boolean"}},
        "required":["gridPath","padIndex"],"additionalProperties":false
    })json",
                    padSchema());
    // The kinds a client may add, as opposed to devices.list's instances. Read
    // rather than write, and answered from the same catalogue `addDevice` takes
    // its `catalogId` from — so what this lists is exactly what can be asked for.
    add("devices.catalog",
        "List devices that can be added, by catalogue id; filter by name, first letter, "
        "manufacturer, category, format, type, and instrument, and page with offset and limit",
        OperationAccess::Read, &handlers::devicesCatalog, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "query":{"type":"string"},
                "startsWith":{"type":"string","minLength":1},
                "manufacturer":{"type":"string"},
                "category":{"type":"string"},
                "format":{"type":"string","enum":["vst3","au","lv2","internal"]},
                "type":{"type":"string","enum":["instrument","effect","midi","analysis"]},
                "instrument":{"type":"boolean"},
                "offset":{"type":"integer","minimum":0},
                "limit":{"type":"integer","minimum":1}
            },
            "additionalProperties":false
        })json"),
        arraySchema(deviceCatalogEntrySchema()));
    add("devicePresets.list",
        "List presets for a device by opaque id: saved in MAGDA, the plugin's own files and its "
        "programs, with the tags and author a file names. Page with offset and limit; refresh "
        "looks at the plugin's folders again",
        OperationAccess::Read, &handlers::devicePresetsList, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "devicePath":{},
                "offset":{"type":"integer","minimum":0},
                "limit":{"type":"integer","minimum":1},
                "refresh":{"type":"boolean"}
            },
            "required":["devicePath"],"additionalProperties":false
        })json"),
        arraySchema(devicePresetSchema()));
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    add("devices.applyPreset", "Apply an opaque preset to an existing device",
        OperationAccess::Write, &handlers::devicesApplyPreset, operationInputSchema(R"json({
            "type":"object",
            "properties":{"devicePath":{},"presetId":{"type":"string","minLength":1}},
            "required":["devicePath","presetId"],"additionalProperties":false
        })json"),
        parseSchema(R"json({
            "type":"object",
            "properties":{"deviceGraph":{},"referenceImpact":{}},
            "required":["deviceGraph","referenceImpact"],"additionalProperties":false
        })json"));
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    operations_.back().outputSchema["properties"].getDynamicObject()->setProperty(
        "deviceGraph", deviceGraphSchema());
    operations_.back().outputSchema["properties"].getDynamicObject()->setProperty(
        "referenceImpact", referenceImpactResultSchema());
    add("devices.replace", "Atomically replace a device while preserving its chain slot",
        OperationAccess::Write, &handlers::devicesReplace, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "devicePath":{},
                "catalogId":{"type":"string","minLength":1},
                "presetId":{"type":"string","minLength":1}
            },
            "required":["devicePath","catalogId"],"additionalProperties":false
        })json"),
        parseSchema(R"json({
            "type":"object",
            "properties":{"devicePath":{},"deviceGraph":{},"referenceImpact":{}},
            "required":["devicePath","deviceGraph","referenceImpact"],
            "additionalProperties":false
        })json"));
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    operations_.back().outputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    operations_.back().outputSchema["properties"].getDynamicObject()->setProperty(
        "deviceGraph", deviceGraphSchema());
    operations_.back().outputSchema["properties"].getDynamicObject()->setProperty(
        "referenceImpact", referenceImpactResultSchema());
    add("devices.add", "Add a device from the catalogue to a track's FX chain or a rack chain",
        OperationAccess::Write, &handlers::devicesAdd, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "parentPath":{},
                "catalogId":{"type":"string","minLength":1},
                "index":{"type":"integer","minimum":-1}
            },
            "required":["catalogId"],"additionalProperties":false
        })json"),
        parseSchema(R"json({
            "type":"object",
            "properties":{"id":{"type":"integer","minimum":0},"devicePath":{}},
            "required":["id","devicePath"],"additionalProperties":false
        })json"));
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "parentPath", devicePathSchema());
    operations_.back().outputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    add("devices.remove", "Remove a device", OperationAccess::Write, &handlers::devicesRemove,
        operationInputSchema(R"json({
            "type":"object","properties":{"devicePath":{}},
            "required":["devicePath"],"additionalProperties":false
        })json"),
        okResult);
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    add("devices.setBypassed", "Set a device's bypass state", OperationAccess::Write,
        &handlers::devicesSetBypassed, operationInputSchema(R"json({
            "type":"object",
            "properties":{"devicePath":{},"bypassed":{"type":"boolean"}},
            "required":["devicePath","bypassed"],"additionalProperties":false
        })json"),
        okResult);
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    add("devices.setInsert", "Route an External Insert and set its MIDI CC knobs",
        OperationAccess::Write, &handlers::devicesSetInsert, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "devicePath":{},
                "sendDevice":{"type":"string"},
                "returnDevice":{"type":"string"},
                "midiChannel":{"type":"integer","minimum":1,"maximum":16},
                "ccDevice":{"type":"string"},
                "manualAdjustMs":{"type":"number"},
                "ccKnobs":{"type":"array","maxItems":32,
                           "items":{"type":"integer","minimum":0,"maximum":127}}
            },
            "required":["devicePath"],"additionalProperties":false
        })json"),
        okResult);
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    add("devices.move", "Move a device within its chain", OperationAccess::Write,
        &handlers::devicesMove, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "devicePath":{},
                "toIndex":{"type":"integer","minimum":0}
            },
            "required":["devicePath","toIndex"],"additionalProperties":false
        })json"),
        okResult);
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    // Parameter discovery and direct control (#2274). Values are real units on
    // both sides — discovery reports what a knob shows and setParameter takes
    // the same number back — with `normalizedValue` alongside so a client can
    // compose with automation.addPoint's 0..1 domain.
    add("devices.listParameters",
        "List a device's parameters, in real units, with customization flags; filter by name "
        "and page with offset and limit",
        OperationAccess::Read, &handlers::devicesListParameters, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "devicePath":{},
                "query":{"type":"string"},
                "offset":{"type":"integer","minimum":0},
                "limit":{"type":"integer","minimum":1}
            },
            "required":["devicePath"],"additionalProperties":false
        })json"),
        arraySchema(deviceParameterSchema()));
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    add("devices.quickControls",
        "List the parameters worth having at hand: the ones the user made visible, or up to eight "
        "picked by name: the plugin's macros as the patch calls them, then its main controls",
        OperationAccess::Read, &handlers::devicesQuickControls, operationInputSchema(R"json({
            "type":"object","properties":{"devicePath":{}},
            "required":["devicePath"],"additionalProperties":false
        })json"),
        arraySchema(parseSchema(R"json({
            "type":"object",
            "properties":{
                "label":{"type":"string"},
                "origin":{"type":"string","enum":["chosen","macro","recognised"]},
                "parameter":{}
            },
            "required":["label","origin","parameter"],"additionalProperties":false
        })json")));
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    operations_.back().outputSchema["items"]["properties"].getDynamicObject()->setProperty(
        "parameter", deviceParameterSchema());
    add("devices.setParameter", "Set one device parameter, in real units", OperationAccess::Write,
        &handlers::devicesSetParameter, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "devicePath":{},
                "parameterIndex":{"type":"integer","minimum":0},
                "value":{"type":"number"}
            },
            "required":["devicePath","parameterIndex","value"],"additionalProperties":false
        })json"),
        deviceParameterSchema());
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    add("devices.setParameters",
        "Set several device parameters in real units, checked as a whole so all or none are "
        "written",
        OperationAccess::Write, &handlers::devicesSetParameters, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "writes":{"type":"array","minItems":1,"items":{
                    "type":"object",
                    "properties":{
                        "devicePath":{},
                        "parameterIndex":{"type":"integer","minimum":0},
                        "value":{"type":"number"}
                    },
                    "required":["devicePath","parameterIndex","value"],
                    "additionalProperties":false
                }}
            },
            "required":["writes"],"additionalProperties":false
        })json"),
        arraySchema(deviceParameterSchema()));
    operations_.back()
        .inputSchema["properties"]["writes"]["items"]["properties"]
        .getDynamicObject()
        ->setProperty("devicePath", devicePathSchema());
    add("devices.setParameterConfig",
        "Update a device's saved parameter customization: the visible / mini-mixer / AI-agent "
        "selections and the per-plugin AI prompt",
        OperationAccess::Write, &handlers::devicesSetParameterConfig, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "devicePath":{},
                "visibleParameters":{"type":"array","items":{"type":"integer","minimum":0}},
                "miniMixerParameters":{"type":"array","items":{"type":"integer","minimum":0}},
                "aiAgentParameters":{"type":"array","items":{"type":"integer","minimum":0}},
                "aiPrompt":{"type":"string"},
                "parameterOverrides":{"type":"array","items":{
                    "type":"object",
                    "properties":{
                        "index":{"type":"integer","minimum":0},
                        "unit":{"type":"string"},
                        "scale":{"type":"string","enum":["linear","logarithmic","exponential",
                                                          "discrete","boolean","fader_db"]},
                        "minValue":{"type":"number"},
                        "maxValue":{"type":"number"},
                        "choices":{"type":"array","items":{"type":"string"}}
                    },
                    "required":["index"],"additionalProperties":false
                }}
            },
            "required":["devicePath"],"additionalProperties":false
        })json"),
        arraySchema(deviceParameterSchema()));
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    add("devices.openEditor", "Open a device's plugin editor window", OperationAccess::Write,
        &handlers::devicesOpenEditor, operationInputSchema(R"json({
            "type":"object","properties":{"devicePath":{}},
            "required":["devicePath"],"additionalProperties":false
        })json"),
        okResult);
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    // Device-owned mods and macros (#2294). The operation registry is shared by
    // WebSocket and MCP, so both transports expose exactly this contract.
    const auto addModulationOperation = [&](const char* name, const char* summary,
                                            OperationAccess access, OperationHandler handler,
                                            juce::var input, juce::var output) {
        add(name, summary, access, handler, std::move(input), std::move(output));
        operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
            "devicePath", devicePathSchema());
    };
    addModulationOperation("mods.list", "List modulators on a device", OperationAccess::Read,
                           &handlers::modsList, operationInputSchema(R"json({
        "type":"object","properties":{"devicePath":{}},
        "required":["devicePath"],"additionalProperties":false
    })json"),
                           arraySchema(deviceModSchema()));
    addModulationOperation("mods.create", "Create a device modulator", OperationAccess::Write,
                           &handlers::modsCreate, operationInputSchema(R"json({
        "type":"object","properties":{
            "devicePath":{},
            "type":{"type":"string","enum":["lfo","envelope","random","follower"]},
            "waveform":{"type":"string","enum":["sine","triangle","square","saw","reverse_saw","custom"]},
            "name":{"type":"string"},
            "rate":{"type":"number","exclusiveMinimum":0},
            "enabled":{"type":"boolean"},"tempoSync":{"type":"boolean"},
            "syncDivision":{"type":"integer","enum":[1,2,3,4,6,8,12,16,24,32,33,48,66,132,200,264,400,528,800,1600]},
            "oneShot":{"type":"boolean"},
            "triggerMode":{"type":"string","enum":["free","transport","midi","audio"]},
            "attackMs":{"type":"number","minimum":0,"maximum":30000},
            "decayMs":{"type":"number","minimum":0,"maximum":30000},
            "sustain":{"type":"number","minimum":0,"maximum":1},
            "releaseMs":{"type":"number","minimum":0,"maximum":30000},
            "parameterIndex":{"type":"integer","minimum":0},
            "amount":{"type":"number","minimum":-1,"maximum":1},
            "bipolar":{"type":"boolean"}
        },"required":["devicePath","type"],"additionalProperties":false
    })json"),
                           deviceModSchema());
    addModulationOperation("mods.update", "Update a device modulator", OperationAccess::Write,
                           &handlers::modsUpdate, operationInputSchema(R"json({
        "type":"object","properties":{
            "devicePath":{},"modId":{"type":"integer","minimum":0},
            "name":{"type":"string"},
            "type":{"type":"string","enum":["lfo","envelope","random","follower"]},
            "waveform":{"type":"string","enum":["sine","triangle","square","saw","reverse_saw","custom"]},
            "rate":{"type":"number","exclusiveMinimum":0},
            "enabled":{"type":"boolean"},"tempoSync":{"type":"boolean"},
            "syncDivision":{"type":"integer","enum":[1,2,3,4,6,8,12,16,24,32,33,48,66,132,200,264,400,528,800,1600]},
            "oneShot":{"type":"boolean"},
            "triggerMode":{"type":"string","enum":["free","transport","midi","audio"]},
            "attackMs":{"type":"number","minimum":0,"maximum":30000},
            "decayMs":{"type":"number","minimum":0,"maximum":30000},
            "sustain":{"type":"number","minimum":0,"maximum":1},
            "releaseMs":{"type":"number","minimum":0,"maximum":30000}
        },"required":["devicePath","modId"],"additionalProperties":false
    })json"),
                           deviceModSchema());
    addModulationOperation("mods.remove", "Remove a device modulator", OperationAccess::Write,
                           &handlers::modsRemove, operationInputSchema(R"json({
        "type":"object","properties":{"devicePath":{},"modId":{"type":"integer","minimum":0}},
        "required":["devicePath","modId"],"additionalProperties":false
    })json"),
                           okResult);
    addModulationOperation("mods.link", "Link a modulator to an AI-enabled device parameter",
                           OperationAccess::Write, &handlers::modsLink,
                           operationInputSchema(R"json({
        "type":"object","properties":{
            "devicePath":{},"modId":{"type":"integer","minimum":0},
            "parameterIndex":{"type":"integer","minimum":0},
            "amount":{"type":"number","minimum":-1,"maximum":1},
            "bipolar":{"type":"boolean"}
        },"required":["devicePath","modId","parameterIndex","amount"],
        "additionalProperties":false
    })json"),
                           deviceModSchema());
    addModulationOperation("mods.unlink", "Remove a modulator's parameter link",
                           OperationAccess::Write, &handlers::modsUnlink,
                           operationInputSchema(R"json({
        "type":"object","properties":{"devicePath":{},"modId":{"type":"integer","minimum":0},
                                        "parameterIndex":{"type":"integer","minimum":0}},
        "required":["devicePath","modId","parameterIndex"],"additionalProperties":false
    })json"),
                           okResult);
    addModulationOperation("macros.list", "List device macros and their links",
                           OperationAccess::Read, &handlers::macrosList,
                           operationInputSchema(R"json({
        "type":"object","properties":{"devicePath":{}},
        "required":["devicePath"],"additionalProperties":false
    })json"),
                           arraySchema(deviceMacroSchema()));
    addModulationOperation("macros.setValue", "Set a device macro value", OperationAccess::Write,
                           &handlers::macrosSetValue, operationInputSchema(R"json({
        "type":"object","properties":{"devicePath":{},"macroIndex":{"type":"integer","minimum":0},
                                        "value":{"type":"number","minimum":0,"maximum":1}},
        "required":["devicePath","macroIndex","value"],"additionalProperties":false
    })json"),
                           deviceMacroSchema());
    addModulationOperation("macros.link", "Link a macro to an AI-enabled device parameter",
                           OperationAccess::Write, &handlers::macrosLink,
                           operationInputSchema(R"json({
        "type":"object","properties":{
            "devicePath":{},"macroIndex":{"type":"integer","minimum":0},
            "parameterIndex":{"type":"integer","minimum":0},
            "amount":{"type":"number","minimum":-1,"maximum":1},
            "bipolar":{"type":"boolean"}
        },"required":["devicePath","macroIndex","parameterIndex","amount"],
        "additionalProperties":false
    })json"),
                           deviceMacroSchema());
    addModulationOperation("macros.unlink", "Remove a macro's parameter link",
                           OperationAccess::Write, &handlers::macrosUnlink,
                           operationInputSchema(R"json({
        "type":"object","properties":{"devicePath":{},"macroIndex":{"type":"integer","minimum":0},
                                        "parameterIndex":{"type":"integer","minimum":0}},
        "required":["devicePath","macroIndex","parameterIndex"],"additionalProperties":false
    })json"),
                           okResult);
    addModulationOperation("macros.rename", "Name a device macro", OperationAccess::Write,
                           &handlers::macrosRename, operationInputSchema(R"json({
        "type":"object","properties":{"devicePath":{},"macroIndex":{"type":"integer","minimum":0},
                                        "name":{"type":"string","maxLength":64}},
        "required":["devicePath","macroIndex","name"],"additionalProperties":false
    })json"),
                           deviceMacroSchema());
    add("racks.create", "Create a rack on a track or inside a rack chain", OperationAccess::Write,
        &handlers::racksCreate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "parentPath":{},
                "name":{"type":"string"}
            },
            "required":["name"],
            "oneOf":[{"required":["trackId"]},{"required":["parentPath"]}],
            "additionalProperties":false
        })json"),
        idResult);
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "parentPath", devicePathSchema());
    add("racks.remove", "Remove a rack at any nesting depth", OperationAccess::Write,
        &handlers::racksRemove, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "rackId":{"type":"integer","minimum":0},
                "rackPath":{}
            },
            "oneOf":[{"required":["trackId","rackId"]},{"required":["rackPath"]}],
            "additionalProperties":false
        })json"),
        okResult);
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "rackPath", devicePathSchema());
    add("racks.setBypassed", "Set rack bypass", OperationAccess::Write, &handlers::racksSetBypassed,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "rackId":{"type":"integer","minimum":0},
                "rackPath":{},
                "bypassed":{"type":"boolean"}
            },
            "required":["bypassed"],
            "oneOf":[{"required":["trackId","rackId"]},{"required":["rackPath"]}],
            "additionalProperties":false
        })json"),
        rackSchema());
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "rackPath", devicePathSchema());
    add("racks.update", "Update a rack at any nesting depth", OperationAccess::Write,
        &handlers::racksUpdate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "rackPath":{},
                "bypassed":{"type":"boolean"},
                "volumeDb":{"type":"number"},
                "chainSelector":{"type":"number","minimum":0,"maximum":127}
            },
            "required":["rackPath"],
            "additionalProperties":false
        })json"),
        rackSchema());
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "rackPath", devicePathSchema());

    add("chains.create", "Create a chain inside a rack at any nesting depth",
        OperationAccess::Write, &handlers::chainsCreate, operationInputSchema(R"json({
            "type":"object",
            "properties":{"rackPath":{},"name":{"type":"string"}},
            "required":["rackPath","name"],"additionalProperties":false
        })json"),
        idResult);
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "rackPath", devicePathSchema());
    add("chains.remove", "Remove a chain from a rack at any nesting depth", OperationAccess::Write,
        &handlers::chainsRemove, operationInputSchema(R"json({
            "type":"object","properties":{"chainPath":{}},
            "required":["chainPath"],"additionalProperties":false
        })json"),
        okResult);
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "chainPath", devicePathSchema());
    add("chains.update", "Update a chain at any nesting depth", OperationAccess::Write,
        &handlers::chainsUpdate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "chainPath":{},
                "name":{"type":"string"},
                "outputIndex":{"type":"integer","minimum":0},
                "muted":{"type":"boolean"},
                "solo":{"type":"boolean"},
                "bypassed":{"type":"boolean"},
                "volumeDb":{"type":"number"},
                "pan":{"type":"number","minimum":-1,"maximum":1},
                "zones":{}
            },
            "required":["chainPath"],
            "additionalProperties":false
        })json"),
        chainSchema());
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "chainPath", devicePathSchema());
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "zones", chainZonesPatchSchema());

    add("selection.get", "Get the current selection", OperationAccess::Read,
        &handlers::selectionGet, emptyObjectSchema(), selectionSchema());
    add("selection.set", "Replace the current track, clip, or note selection",
        OperationAccess::Write, &handlers::selectionSet, selectionSchema(), selectionSchema());

    const auto historySchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "canUndo":{"type":"boolean"},
            "canRedo":{"type":"boolean"},
            "undoDescription":{"type":"string"},
            "redoDescription":{"type":"string"}
        },
        "required":["canUndo","canRedo","undoDescription","redoDescription"],
        "additionalProperties":false
    })json");
    add("history.get", "Get whether an undo and a redo step exist, and what each would do",
        OperationAccess::Read, &handlers::historyGet, emptyObjectSchema(), historySchema);
    add("history.undo", "Undo the last edit step, whoever made it", OperationAccess::Write,
        &handlers::historyUndo, emptyObjectSchema(), historySchema);
    add("history.redo", "Redo the last undone edit step", OperationAccess::Write,
        &handlers::historyRedo, emptyObjectSchema(), historySchema);

    add("transport.get", "Get transport state", OperationAccess::Read, &handlers::transportGet,
        emptyObjectSchema(), transportSchema());
    add("transport.play", "Start playback", OperationAccess::Write, &handlers::transportPlay,
        emptyObjectSchema(), transportSchema());
    add("transport.stop", "Stop playback", OperationAccess::Write, &handlers::transportStop,
        emptyObjectSchema(), transportSchema());
    add("transport.setRecording", "Set recording state", OperationAccess::Write,
        &handlers::transportSetRecording, operationInputSchema(R"json({
            "type":"object","properties":{"recording":{"type":"boolean"}},
            "required":["recording"],"additionalProperties":false
        })json"),
        transportSchema());
    add("transport.setLoopEnabled", "Set transport loop state", OperationAccess::Write,
        &handlers::transportSetLoopEnabled, operationInputSchema(R"json({
            "type":"object","properties":{"enabled":{"type":"boolean"}},
            "required":["enabled"],"additionalProperties":false
        })json"),
        transportSchema());
    add("transport.seek", "Seek the transport in beats", OperationAccess::Write,
        &handlers::transportSeek, operationInputSchema(R"json({
            "type":"object","properties":{"positionBeats":{"type":"number","minimum":0}},
            "required":["positionBeats"],"additionalProperties":false
        })json"),
        transportSchema());
    add("transport.seekRelative", "Move the transport by beats or bars, clamped at zero",
        OperationAccess::Write, &handlers::transportSeekRelative, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "deltaBeats":{"type":"number"},
                "deltaBars":{"type":"integer","minimum":-1000000,"maximum":1000000}
            },
            "oneOf":[{"required":["deltaBeats"]},{"required":["deltaBars"]}],
            "additionalProperties":false
        })json"),
        transportSchema());

    add("session.get", "Get scenes, tracks, and every session slot state", OperationAccess::Read,
        &handlers::sessionGet, emptyObjectSchema(), sessionSchema());
    add("session.createScene", "Create a durable session scene", OperationAccess::Write,
        &handlers::sessionCreateScene, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "index":{"type":"integer","minimum":0},
                "name":{"type":"string","maxLength":256},
                "colourArgb":{"type":"integer","minimum":0,"maximum":4294967295}
            },
            "additionalProperties":false
        })json"),
        sessionSchema());
    add("session.updateScene", "Atomically update session scene metadata", OperationAccess::Write,
        &handlers::sessionUpdateScene, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "sceneId":{"type":"integer","minimum":0},
                "name":{"type":"string","maxLength":256},
                "colourArgb":{"type":"integer","minimum":0,"maximum":4294967295}
            },
            "required":["sceneId"],
            "anyOf":[{"required":["name"]},{"required":["colourArgb"]}],
            "additionalProperties":false
        })json"),
        sessionSchema());
    add("session.moveScene", "Move a session scene by stable id", OperationAccess::Write,
        &handlers::sessionMoveScene, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "sceneId":{"type":"integer","minimum":0},
                "toIndex":{"type":"integer","minimum":0}
            },
            "required":["sceneId","toIndex"],"additionalProperties":false
        })json"),
        sessionSchema());
    add("session.duplicateScene", "Duplicate a scene with explicit clip-copy behaviour",
        OperationAccess::Write, &handlers::sessionDuplicateScene, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "sceneId":{"type":"integer","minimum":0},
                "copyClips":{"type":"boolean"}
            },
            "required":["sceneId","copyClips"],"additionalProperties":false
        })json"),
        sessionSchema());
    add("session.deleteScene", "Delete a scene with an explicit populated-slot policy",
        OperationAccess::Write, &handlers::sessionDeleteScene, operationInputSchema(R"json({
            "type":"object",
            "oneOf":[
                {
                    "type":"object",
                    "properties":{
                        "sceneId":{"type":"integer","minimum":0},
                        "populatedPolicy":{"const":"fail"}
                    },
                    "required":["sceneId","populatedPolicy"],"additionalProperties":false
                },
                {
                    "type":"object",
                    "properties":{
                        "sceneId":{"type":"integer","minimum":0},
                        "populatedPolicy":{"const":"deleteClips"}
                    },
                    "required":["sceneId","populatedPolicy"],"additionalProperties":false
                },
                {
                    "type":"object",
                    "properties":{
                        "sceneId":{"type":"integer","minimum":0},
                        "populatedPolicy":{"const":"moveClips"},
                        "destinationSceneId":{"type":"integer","minimum":0}
                    },
                    "required":["sceneId","populatedPolicy","destinationSceneId"],
                    "additionalProperties":false
                }
            ]
        })json"),
        sessionSchema());
    add("session.launchClip", "Launch a session clip", OperationAccess::Write,
        &handlers::sessionLaunchClip, operationInputSchema(R"json({
            "type":"object","properties":{"clipId":{"type":"integer","minimum":0}},
            "required":["clipId"],"additionalProperties":false
        })json"),
        sessionSchema());
    add("session.stopClip", "Stop a session clip", OperationAccess::Write,
        &handlers::sessionStopClip, operationInputSchema(R"json({
            "type":"object","properties":{"clipId":{"type":"integer","minimum":0}},
            "required":["clipId"],"additionalProperties":false
        })json"),
        sessionSchema());
    add("session.stopTrack", "Stop the active session clip on a track", OperationAccess::Write,
        &handlers::sessionStopTrack, operationInputSchema(R"json({
            "type":"object","properties":{"trackId":{"type":"integer","minimum":0}},
            "required":["trackId"],"additionalProperties":false
        })json"),
        sessionSchema());
    add("session.stopAll", "Stop all session clips", OperationAccess::Write,
        &handlers::sessionStopAll, emptyObjectSchema(), sessionSchema());
    add("session.launchScene", "Launch a session scene", OperationAccess::Write,
        &handlers::sessionLaunchScene, operationInputSchema(R"json({
            "type":"object","properties":{"sceneIndex":{"type":"integer","minimum":0}},
            "required":["sceneIndex"],"additionalProperties":false
        })json"),
        sessionSchema());
    add("session.updateClipSettings", "Atomically update session clip launch behaviour",
        OperationAccess::Write, &handlers::sessionUpdateClipSettings, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "launchMode":{"type":"string","enum":["trigger","toggle"]},
                "launchQuantize":{"type":"string","enum":["none","8_bars","4_bars",
                    "2_bars","1_bar","1/2","1/4","1/8","1/16"]},
                "followAction":{"type":"string","enum":["none","next","previous",
                    "random","stop","again"]},
                "followActionDelayBeats":{"type":"number","minimum":0,"maximum":1000000},
                "followActionLoopCount":{"type":"integer","minimum":1,"maximum":100000}
            },
            "required":["clipId"],
            "anyOf":[{"required":["launchMode"]},{"required":["launchQuantize"]},
                     {"required":["followAction"]},{"required":["followActionDelayBeats"]},
                     {"required":["followActionLoopCount"]}],
            "additionalProperties":false
        })json"),
        clipSchema());
    add("session.returnToArrangement", "Return one or every track to arrangement playback",
        OperationAccess::Control, &handlers::sessionReturnToArrangement,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{"trackId":{"type":"integer","minimum":0}},
            "additionalProperties":false
        })json"),
        sessionSchema());
    add("session.recordingCapabilities", "Inspect Session recording support and stop policy",
        OperationAccess::Read, &handlers::sessionRecordingCapabilities, emptyObjectSchema(),
        sessionRecordingCapabilitiesSchema());
    add("session.armSlotRecording", "Arm or unarm an empty addressed Session slot",
        OperationAccess::Control, &handlers::sessionArmSlotRecording, operationInputSchema(R"json({
            "type":"object","properties":{
                "trackId":{"type":"integer","minimum":0},
                "sceneId":{"type":"integer","minimum":0},
                "armed":{"type":"boolean"},
                "occupiedPolicy":{"const":"fail"}
            },
            "required":["trackId","sceneId","armed","occupiedPolicy"],
            "additionalProperties":false
        })json"),
        sessionSchema());
    add("session.beginSlotRecording", "Begin a queued slot take as an asynchronous job",
        OperationAccess::Control, &handlers::sessionBeginSlotRecording,
        operationInputSchema(R"json({
            "type":"object","properties":{
                "trackId":{"type":"integer","minimum":0},
                "sceneId":{"type":"integer","minimum":0},
                "occupiedPolicy":{"const":"fail"}
            },
            "required":["trackId","sceneId","occupiedPolicy"],
            "additionalProperties":false
        })json"),
        remoteJobSchema());
    add("session.stopSlotRecording", "Stop a slot take and complete its recording job",
        OperationAccess::Write, &handlers::sessionStopSlotRecording, operationInputSchema(R"json({
            "type":"object","properties":{"jobId":{"type":"string","minLength":1}},
            "required":["jobId"],"additionalProperties":false
        })json"),
        remoteJobSchema());
    add("session.beginPerformanceCapture",
        "Capture launched Session performance into Arrangement as an asynchronous job",
        OperationAccess::Control, &handlers::sessionBeginPerformanceCapture, emptyObjectSchema(),
        remoteJobSchema());
    add("session.stopPerformanceCapture", "Stop and commit a Session performance capture",
        OperationAccess::Write, &handlers::sessionStopPerformanceCapture,
        operationInputSchema(R"json({
            "type":"object","properties":{"jobId":{"type":"string","minLength":1}},
            "required":["jobId"],"additionalProperties":false
        })json"),
        remoteJobSchema());

    add("automation.listLanes", "List every automation lane in the project", OperationAccess::Read,
        &handlers::automationListLanes, emptyObjectSchema(), arraySchema(automationLaneSchema()));
    add("automation.getLane", "Get an automation lane", OperationAccess::Read,
        &handlers::automationGetLane, operationInputSchema(R"json({
            "type":"object","properties":{"laneId":{"type":"integer","minimum":0}},
            "required":["laneId"],"additionalProperties":false
        })json"),
        automationLaneSchema());
    add("automation.createLane", "Create an automation lane", OperationAccess::Write,
        &handlers::automationCreateLane, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "target":{},
                "type":{"type":"string","enum":["absolute","clip_based"]}
            },
            "required":["target","type"],"additionalProperties":false
        })json"),
        idResult);
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "target", automationTargetSchema());
    add("automation.addPoint", "Add a point to an automation lane", OperationAccess::Write,
        &handlers::automationAddPoint, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "laneId":{"type":"integer","minimum":0},
                "beatPosition":{"type":"number","minimum":0},
                "value":{"type":"number","minimum":0,"maximum":1},
                "realValue":{"type":"number"},
                "curve":{"type":"string","enum":["linear","bezier","step","hard_corner"]}
            },
            "required":["laneId","beatPosition","curve"],
            "additionalProperties":false
        })json"),
        automationLaneSchema());
    add("automation.setPoints", "Replace every point on an absolute automation lane",
        OperationAccess::Write, &handlers::automationSetPoints, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "laneId":{"type":"integer","minimum":0},
                "points":{"type":"array","maxItems":100000}
            },
            "required":["laneId","points"],
            "additionalProperties":false
        })json"),
        automationLaneSchema());
    operations_.back().inputSchema["properties"]["points"].getDynamicObject()->setProperty(
        "items", automationPointInputSchema());
    add("automation.clearLane", "Remove all points from an automation lane", OperationAccess::Write,
        &handlers::automationClearLane, operationInputSchema(R"json({
            "type":"object","properties":{"laneId":{"type":"integer","minimum":0}},
            "required":["laneId"],"additionalProperties":false
        })json"),
        automationLaneSchema());
    add("automation.deleteLane", "Delete an automation lane and its clips", OperationAccess::Write,
        &handlers::automationDeleteLane, operationInputSchema(R"json({
            "type":"object","properties":{"laneId":{"type":"integer","minimum":0}},
            "required":["laneId"],"additionalProperties":false
        })json"),
        okResult);
    add("automation.listClips", "List automation clips, optionally filtered by lane",
        OperationAccess::Read, &handlers::automationListClips, operationInputSchema(R"json({
            "type":"object","properties":{"laneId":{"type":"integer","minimum":0}},
            "additionalProperties":false
        })json"),
        arraySchema(automationClipSchema()));
    add("automation.getClip", "Get an automation clip", OperationAccess::Read,
        &handlers::automationGetClip, operationInputSchema(R"json({
            "type":"object","properties":{"clipId":{"type":"integer","minimum":0}},
            "required":["clipId"],"additionalProperties":false
        })json"),
        automationClipSchema());
    add("automation.createClip", "Create a clip on a clip-based automation lane",
        OperationAccess::Write, &handlers::automationCreateClip, operationInputSchema(R"json({
            "type":"object","properties":{
                "laneId":{"type":"integer","minimum":0},
                "startBeat":{"type":"number","minimum":0},
                "lengthBeats":{"type":"number","minimum":0.1}
            },
            "required":["laneId","startBeat","lengthBeats"],"additionalProperties":false
        })json"),
        automationClipSchema());
    add("automation.deleteClip", "Delete an automation clip", OperationAccess::Write,
        &handlers::automationDeleteClip, operationInputSchema(R"json({
            "type":"object","properties":{"clipId":{"type":"integer","minimum":0}},
            "required":["clipId"],"additionalProperties":false
        })json"),
        okResult);
    add("automation.moveClip", "Move an automation clip", OperationAccess::Write,
        &handlers::automationMoveClip, operationInputSchema(R"json({
            "type":"object","properties":{
                "clipId":{"type":"integer","minimum":0},
                "startBeat":{"type":"number","minimum":0}
            },
            "required":["clipId","startBeat"],"additionalProperties":false
        })json"),
        automationClipSchema());
    add("automation.resizeClip", "Resize an automation clip from either edge",
        OperationAccess::Write, &handlers::automationResizeClip, operationInputSchema(R"json({
            "type":"object","properties":{
                "clipId":{"type":"integer","minimum":0},
                "lengthBeats":{"type":"number","minimum":0.1},
                "edge":{"type":"string","enum":["start","end"]}
            },
            "required":["clipId","lengthBeats","edge"],"additionalProperties":false
        })json"),
        automationClipSchema());
    add("automation.duplicateClip", "Duplicate an automation clip after its source",
        OperationAccess::Write, &handlers::automationDuplicateClip, operationInputSchema(R"json({
            "type":"object","properties":{"clipId":{"type":"integer","minimum":0}},
            "required":["clipId"],"additionalProperties":false
        })json"),
        automationClipSchema());
    add("automation.updateClip", "Update automation clip metadata, looping, or points",
        OperationAccess::Write, &handlers::automationUpdateClip, operationInputSchema(R"json({
            "type":"object","properties":{
                "clipId":{"type":"integer","minimum":0},
                "name":{"type":"string"},
                "colourArgb":{"type":"integer","minimum":0,"maximum":4294967295},
                "looping":{"type":"boolean"},
                "loopLengthBeats":{"type":"number","minimum":0.1},
                "points":{"type":"array","maxItems":100000}
            },
            "required":["clipId"],"additionalProperties":false
        })json"),
        automationClipSchema());
    operations_.back().inputSchema["properties"]["points"].getDynamicObject()->setProperty(
        "items", automationPointInputSchema());

    const auto stringArraySchema = arraySchema(parseSchema(R"json({"type":"string"})json"));
    add("grooves.list", "List groove template names", OperationAccess::Read, &handlers::groovesList,
        emptyObjectSchema(), stringArraySchema);
    add("grooves.upsert",
        "Create or replace a groove template; latenessProportions is one entry per grid slot, "
        "-1..1 of the slot length",
        OperationAccess::Write, &handlers::groovesUpsert, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "name":{"type":"string","minLength":1},
                "notesPerBeat":{"type":"integer","minimum":1,"maximum":16},
                "parameterized":{"type":"boolean"},
                "latenessProportions":{"type":"array","minItems":1,
                                       "items":{"type":"number","minimum":-1,"maximum":1}}
            },
            "required":["name","notesPerBeat","latenessProportions"],
            "additionalProperties":false
        })json"),
        okResult);

    // The focused device's macro page — the same surface controller scripts
    // drive. Reads answer safely with hasFocus=false when nothing is focused.
    const auto focusedSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "hasFocus":{"type":"boolean"},
            "name":{"type":"string"},
            "macros":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "index":{"type":"integer"},
                    "name":{"type":"string"},
                    "value":{"type":"number"}
                },
                "required":["index","name","value"],
                "additionalProperties":false
            }}
        },
        "required":["hasFocus","name","macros"],
        "additionalProperties":false
    })json");
    add("focused.get", "Get the focused device or rack and its macro page", OperationAccess::Read,
        &handlers::focusedGet, emptyObjectSchema(), focusedSchema);
    add("focused.setMacro", "Write a normalized value to a macro on the focused device",
        OperationAccess::Write, &handlers::focusedSetMacro, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "index":{"type":"integer","minimum":0,"maximum":15},
                "value":{"type":"number","minimum":0,"maximum":1}
            },
            "required":["index","value"],"additionalProperties":false
        })json"),
        focusedSchema);
    add("focused.cycleDevice", "Move device focus to the previous or next top-level chain node",
        OperationAccess::Write, &handlers::focusedCycleDevice, operationInputSchema(R"json({
            "type":"object",
            "properties":{"direction":{"type":"integer","enum":[-1,1]}},
            "required":["direction"],"additionalProperties":false
        })json"),
        focusedSchema);

    // Hardware MIDI out — the first operations behind the `hardware-midi`
    // scope, which was declared ahead of them (#1860) precisely so existing
    // grants read as "not granted" when these landed.
    add("midi.listOutputPorts", "List available MIDI output port names", OperationAccess::Read,
        &handlers::midiListOutputPorts, emptyObjectSchema(), stringArraySchema);
    add("midi.send", "Send one channel message to a MIDI output, as status-first raw bytes",
        OperationAccess::Write, &handlers::midiSend, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "port":{"type":"string","minLength":1},
                "bytes":{"type":"array","minItems":1,"maxItems":3,
                         "items":{"type":"integer","minimum":0,"maximum":255}}
            },
            "required":["port","bytes"],"additionalProperties":false
        })json"),
        okResult);
    add("midi.sendSysEx", "Send a SysEx payload to a MIDI output; F0/F7 framing is added",
        OperationAccess::Write, &handlers::midiSendSysEx, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "port":{"type":"string","minLength":1},
                "bytes":{"type":"array","minItems":1,"maxItems":4096,
                         "items":{"type":"integer","minimum":0,"maximum":127}}
            },
            "required":["port","bytes"],"additionalProperties":false
        })json"),
        okResult);

    // -----------------------------------------------------------------------
    // Machine settings: the audio interface, the MIDI ports, the plug-in scan.
    //
    // What the Settings window decides, for a front end that is not that window.
    // None of it is project state, so these are control operations: no undo step
    // and no revision. They sit behind a scope of their own because reopening the
    // audio interface is not something an editing client should be able to do by
    // holding `edit`.
    // -----------------------------------------------------------------------

    const auto audioChannelsSchema = parseSchema(R"json({
        "type":"array","items":{
            "type":"object",
            "properties":{
                "index":{"type":"integer","minimum":0},
                "name":{"type":"string"},
                "enabled":{"type":"boolean"},
                "mono":{"type":"boolean"},
                "userName":{"type":"string"},
                "pairName":{"type":"string"}
            },
            "required":["index","name","enabled","mono","userName","pairName"],
            "additionalProperties":false
        }
    })json");
    auto audioDeviceSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "available":{"type":"boolean"},
            "backends":{"type":"array","items":{"type":"string"}},
            "backend":{"type":"string"},
            "singleInterface":{"type":"boolean"},
            "inputInterfaces":{"type":"array","items":{"type":"string"}},
            "outputInterfaces":{"type":"array","items":{"type":"string"}},
            "inputInterface":{"type":"string"},
            "outputInterface":{"type":"string"},
            "sampleRate":{"type":"number","minimum":0},
            "bufferSize":{"type":"integer","minimum":0},
            "sampleRates":{"type":"array","items":{"type":"number"}},
            "bufferSizes":{"type":"array","items":{"type":"integer"}},
            "open":{"type":"boolean"},
            "openInterface":{"type":"string"},
            "openSampleRate":{"type":"number","minimum":0},
            "openBufferSize":{"type":"integer","minimum":0},
            "hasControlPanel":{"type":"boolean"},
            "previewOutputChannel":{"type":"integer","minimum":0}
        },
        "required":["available","backends","backend","singleInterface","inputInterfaces",
                    "outputInterfaces","inputInterface","outputInterface","inputChannels",
                    "outputChannels","sampleRate","bufferSize","sampleRates","bufferSizes","open",
                    "openInterface","openSampleRate","openBufferSize","hasControlPanel",
                    "previewOutputChannel"],
        "additionalProperties":false
    })json");
    audioDeviceSchema["properties"].getDynamicObject()->setProperty("inputChannels",
                                                                    audioChannelsSchema);
    audioDeviceSchema["properties"].getDynamicObject()->setProperty("outputChannels",
                                                                    audioChannelsSchema);
    add("audioDevice.get",
        "Get the chosen audio interface, what it may be changed to, and what is open",
        OperationAccess::Read, &handlers::audioDeviceGet, emptyObjectSchema(), audioDeviceSchema);
    add("audioDevice.set",
        "Choose the audio backend, interfaces, channels, sample rate or buffer size and reopen "
        "the interface; a field left out keeps its value, and 0 is the interface's own rate or "
        "size",
        OperationAccess::Control, &handlers::audioDeviceSet, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "backend":{"type":"string","minLength":1,"maxLength":256},
                "inputInterface":{"type":"string","maxLength":512},
                "outputInterface":{"type":"string","maxLength":512},
                "sampleRate":{"type":"number","minimum":0,"maximum":768000},
                "bufferSize":{"type":"integer","minimum":0,"maximum":65536},
                "inputChannels":{"type":"array","maxItems":512,
                                 "items":{"type":"integer","minimum":0,"maximum":511}},
                "outputChannels":{"type":"array","maxItems":512,
                                  "items":{"type":"integer","minimum":0,"maximum":511}},
                "inputMonoChannels":{"type":"array","maxItems":512,
                                     "items":{"type":"integer","minimum":0,"maximum":511}},
                "outputMonoChannels":{"type":"array","maxItems":512,
                                      "items":{"type":"integer","minimum":0,"maximum":511}},
                "previewOutputChannel":{"type":"integer","minimum":0,"maximum":510}
            },
            "additionalProperties":false
        })json"),
        audioDeviceSchema);
    add("audioDevice.openControlPanel",
        "Show the settings window of the open interface's driver, as ASIO drivers have",
        OperationAccess::Control, &handlers::audioDeviceOpenControlPanel, emptyObjectSchema(),
        okResult);
    add("audioDevice.setChannelName",
        "Name a channel of the chosen interface, or the pair of neighbours it starts, as the "
        "routing menus then call it; an empty name gives the driver's own back",
        OperationAccess::Control, &handlers::audioDeviceSetChannelName,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "direction":{"type":"string","enum":["input","output"]},
                "channel":{"type":"integer","minimum":0,"maximum":511},
                "pair":{"type":"boolean"},
                "name":{"type":"string","maxLength":64}
            },
            "required":["direction","channel","name"],"additionalProperties":false
        })json"),
        audioDeviceSchema);

    const auto midiPortsSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "inputs":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "id":{"type":"string"},
                    "name":{"type":"string"},
                    "enabled":{"type":"boolean"}
                },
                "required":["id","name","enabled"],"additionalProperties":false
            }},
            "outputs":{"type":"array","items":{
                "type":"object",
                "properties":{"id":{"type":"string"},"name":{"type":"string"}},
                "required":["id","name"],"additionalProperties":false
            }},
            "defaultOutput":{"type":"string"}
        },
        "required":["inputs","outputs","defaultOutput"],"additionalProperties":false
    })json");
    add("midiPorts.get",
        "List the MIDI inputs with whether each is listened to, the MIDI outputs, and the "
        "default output",
        OperationAccess::Read, &handlers::midiPortsGet, emptyObjectSchema(), midiPortsSchema);
    add("midiPorts.setInputEnabled", "Start or stop listening to one MIDI input",
        OperationAccess::Control, &handlers::midiPortsSetInputEnabled,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "id":{"type":"string","minLength":1,"maxLength":1024},
                "enabled":{"type":"boolean"}
            },
            "required":["id","enabled"],"additionalProperties":false
        })json"),
        midiPortsSchema);
    add("midiPorts.setDefaultOutput", "Choose the default MIDI output; an empty id is none",
        OperationAccess::Control, &handlers::midiPortsSetDefaultOutput,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{"id":{"type":"string","maxLength":1024}},
            "required":["id"],"additionalProperties":false
        })json"),
        midiPortsSchema);

    const auto pluginScanSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "available":{"type":"boolean"},
            "scanning":{"type":"boolean"},
            "mode":{"type":["string","null"]},
            "progress":{"type":["number","null"],"minimum":0,"maximum":1},
            "current":{"type":"string"},
            "currentName":{"type":"string"},
            "pluginCount":{"type":"integer","minimum":0},
            "last":{"anyOf":[{"type":"null"},{
                "type":"object",
                "properties":{
                    "mode":{"type":"string","enum":["all","new"]},
                    "success":{"type":"boolean"},
                    "cancelled":{"type":"boolean"},
                    "added":{"type":["integer","null"],"minimum":0},
                    "total":{"type":"integer","minimum":0},
                    "failed":{"type":"array","items":{"type":"string"}}
                },
                "required":["mode","success","cancelled","added","total","failed"],
                "additionalProperties":false
            }]},
            "scanOnStartup":{"type":"boolean"},
            "customPaths":{"type":"array","items":{"type":"string"}},
            "systemPaths":{"type":"array","items":{"type":"string"}},
            "excluded":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "path":{"type":"string"},
                    "name":{"type":"string"},
                    "reason":{"type":"string"},
                    "timestamp":{"type":"string"}
                },
                "required":["path","name","reason","timestamp"],"additionalProperties":false
            }}
        },
        "required":["available","scanning","mode","progress","current","currentName",
                    "pluginCount","last","scanOnStartup","customPaths","systemPaths","excluded"],
        "additionalProperties":false
    })json");
    add("pluginScan.get",
        "Get whether a plug-in scan is running and how far it is, how the last one ended, the "
        "folders searched and the plug-ins left out",
        OperationAccess::Read, &handlers::pluginScanGet, emptyObjectSchema(), pluginScanSchema);
    add("pluginScan.start",
        "Start a plug-in scan: all rescans everything and forgets what was left out, new scans "
        "only what is installed but not yet known; read pluginScan.get for its progress",
        OperationAccess::Control, &handlers::pluginScanStart, operationInputSchema(R"json({
            "type":"object",
            "properties":{"mode":{"type":"string","enum":["all","new"]}},
            "required":["mode"],"additionalProperties":false
        })json"),
        pluginScanSchema);
    add("pluginScan.cancel", "Stop the running plug-in scan", OperationAccess::Control,
        &handlers::pluginScanCancel, emptyObjectSchema(), pluginScanSchema);
    add("pluginScan.setOptions",
        "Set whether new plug-ins are looked for at startup, the extra folders searched, or "
        "the plug-ins left out of scans; a field left out keeps its value",
        OperationAccess::Control, &handlers::pluginScanSetOptions, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "scanOnStartup":{"type":"boolean"},
                "customPaths":{"type":"array","maxItems":64,
                               "items":{"type":"string","minLength":1,"maxLength":1024}},
                "excluded":{"type":"array","maxItems":4096,
                            "items":{"type":"string","minLength":1,"maxLength":2048}}
            },
            "additionalProperties":false
        })json"),
        pluginScanSchema);

    // -----------------------------------------------------------------------
    // The models MAGDA fetches when asked: Settings > AI > Local models.
    //
    // None ships with the application and some are gigabytes. A download is not a
    // job of the request that started it: it goes on when the client leaves, and
    // models.list says how far it is.
    // -----------------------------------------------------------------------
    const auto modelsSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "models":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "id":{"type":"string"},
                    "name":{"type":"string"},
                    "purpose":{"type":"string",
                               "enum":["assistant","media","stems","commands","speech"]},
                    "sizeBytes":{"type":"number","minimum":0},
                    "installed":{"type":"boolean"},
                    "state":{"type":"string",
                             "enum":["idle","downloading","verifying","paused","failed"]},
                    "bytesDone":{"type":"number","minimum":0},
                    "bytesTotal":{"type":"number","minimum":0},
                    "location":{"type":"string"},
                    "source":{"type":"string"},
                    "error":{"type":"string"},
                    "resumable":{"type":"boolean"},
                    "removable":{"type":"boolean"},
                    "takesFolder":{"type":"boolean"}
                },
                "required":["id","name","purpose","sizeBytes","installed","state","bytesDone",
                            "bytesTotal","location","source","error","resumable","removable",
                            "takesFolder"],
                "additionalProperties":false
            }}
        },
        "required":["models"],
        "additionalProperties":false
    })json");
    const auto modelIdInput = operationInputSchema(R"json({
        "type":"object",
        "properties":{"id":{"type":"string","minLength":1,"maxLength":64}},
        "required":["id"],"additionalProperties":false
    })json");
    add("models.list",
        "List the models MAGDA fetches when asked (the assistant's, the media library's, stem "
        "separation's, the command model, speech): the size of each, whether it is installed, "
        "where it is kept, where it comes from, and how far a download is",
        OperationAccess::Read, &handlers::modelsList, emptyObjectSchema(), modelsSchema);
    add("models.download",
        "Start a model's download, or go on with the part a stopped one left (resumable); it "
        "runs on after the answer and models.list follows it. folder says where the file is "
        "kept, for a model that takes one (takesFolder)",
        OperationAccess::Control, &handlers::modelsDownload, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "id":{"type":"string","minLength":1,"maxLength":64},
                "folder":{"type":"string","maxLength":2048}
            },
            "required":["id"],"additionalProperties":false
        })json"),
        modelsSchema);
    add("models.cancel", "Stop a model's download", OperationAccess::Control,
        &handlers::modelsCancel, modelIdInput, modelsSchema);
    add("models.remove",
        "Delete a model's files, or the part a stopped download left (removable); refused "
        "while it downloads",
        OperationAccess::Control, &handlers::modelsRemove, modelIdInput, modelsSchema);

    // -----------------------------------------------------------------------
    // The media library: the files MAGDA has indexed, what it knows about each,
    // and reading a folder in.
    //
    // It belongs to the machine, so its writes are control operations behind the
    // settings scope: no undo step and no project revision. Putting a file on a
    // track is clips.loadSample.
    // -----------------------------------------------------------------------
    const auto mediaLibrarySchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "available":{"type":"boolean"},
            "totalFiles":{"type":"integer","minimum":0},
            "analysedFiles":{"type":"integer","minimum":0},
            "revision":{"type":"integer","minimum":0},
            "sampleTaggerInstalled":{"type":"boolean"},
            "beatTrackerInstalled":{"type":"boolean"},
            "textSearchLoaded":{"type":"boolean"},
            "indexing":{"anyOf":[{"type":"null"},{
                "type":"object",
                "properties":{
                    "folder":{"type":"string"},
                    "mode":{"type":"string","enum":["changed","new","all"]},
                    "stage":{"type":"string","enum":["scan","tempo","analysis"]},
                    "done":{"type":"integer","minimum":0},
                    "total":{"type":"integer","minimum":0},
                    "current":{"type":"string"}
                },
                "required":["folder","mode","stage","done","total","current"],
                "additionalProperties":false
            }]},
            "last":{"anyOf":[{"type":"null"},{
                "type":"object",
                "properties":{
                    "folder":{"type":"string"},
                    "mode":{"type":"string","enum":["changed","new","all"]},
                    "cancelled":{"type":"boolean"},
                    "error":{"type":"string"},
                    "inserted":{"type":"integer","minimum":0},
                    "updated":{"type":"integer","minimum":0},
                    "skipped":{"type":"integer","minimum":0},
                    "failed":{"type":"integer","minimum":0},
                    "analysed":{"type":"integer","minimum":0}
                },
                "required":["folder","mode","cancelled","error","inserted","updated","skipped",
                            "failed","analysed"],
                "additionalProperties":false
            }]}
        },
        "required":["available","totalFiles","analysedFiles","revision","sampleTaggerInstalled",
                    "beatTrackerInstalled","textSearchLoaded","indexing","last"],
        "additionalProperties":false
    })json");
    const auto mediaPageSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "items":{"type":"array","items":{
            "type":"object",
            "properties":{
                "id":{"type":"integer","minimum":0},
                "path":{"type":"string"},
                "name":{"type":"string"},
                "kind":{"type":"string"},
                "format":{"type":"string"},
                "family":{"type":"string"},
                "shape":{"type":"string"},
                "bpm":{"type":["number","null"]},
                "keyRoot":{"type":["string","null"]},
                "keyScale":{"type":["string","null"]},
                "duration":{"type":["number","null"]},
                "tags":{"type":"array","items":{"type":"string"}},
                "sizeBytes":{"type":"integer","minimum":0},
                "userEdited":{"type":"boolean"},
                "analysed":{"type":"boolean"},
                "missing":{"type":"boolean"},
                "score":{"type":["number","null"]}
            },
            "required":["id","path","name","kind","format","family","shape","bpm","keyRoot",
                        "keyScale","duration","tags","sizeBytes","userEdited","analysed",
                        "missing","score"],
            "additionalProperties":false
        }},
            "offset":{"type":"integer","minimum":0},
            "total":{"type":["integer","null"],"minimum":0},
            "semantic":{"type":"boolean"},
            "revision":{"type":"integer","minimum":0}
        },
        "required":["items","offset","total","semantic","revision"],
        "additionalProperties":false
    })json");
    const auto mediaChangedSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "changed":{"type":"integer","minimum":0},
            "items":{"type":"array","items":{
            "type":"object",
            "properties":{
                "id":{"type":"integer","minimum":0},
                "path":{"type":"string"},
                "name":{"type":"string"},
                "kind":{"type":"string"},
                "format":{"type":"string"},
                "family":{"type":"string"},
                "shape":{"type":"string"},
                "bpm":{"type":["number","null"]},
                "keyRoot":{"type":["string","null"]},
                "keyScale":{"type":["string","null"]},
                "duration":{"type":["number","null"]},
                "tags":{"type":"array","items":{"type":"string"}},
                "sizeBytes":{"type":"integer","minimum":0},
                "userEdited":{"type":"boolean"},
                "analysed":{"type":"boolean"},
                "missing":{"type":"boolean"},
                "score":{"type":["number","null"]}
            },
            "required":["id","path","name","kind","format","family","shape","bpm","keyRoot",
                        "keyScale","duration","tags","sizeBytes","userEdited","analysed",
                        "missing","score"],
            "additionalProperties":false
        }}
        },
        "required":["changed","items"],"additionalProperties":false
    })json");
    const auto mediaRemovedSchema = parseSchema(R"json({
        "type":"object",
        "properties":{"removed":{"type":"integer","minimum":0}},
        "required":["removed"],"additionalProperties":false
    })json");
    const auto mediaFavoritesSchema = parseSchema(R"json({
        "type":"object",
        "properties":{"paths":{"type":"array","items":{"type":"string"}}},
        "required":["paths"],"additionalProperties":false
    })json");
    const auto mediaFolderInput = operationInputSchema(R"json({
        "type":"object",
        "properties":{"path":{"type":"string","minLength":1,"maxLength":1024}},
        "required":["path"],"additionalProperties":false
    })json");
    const auto mediaIdsInput = operationInputSchema(R"json({
        "type":"object",
        "properties":{"fileIds":{"type":"array","minItems":1,"maxItems":1000,
                           "items":{"type":"integer","minimum":0}}},
        "required":["fileIds"],"additionalProperties":false
    })json");
    add("media.getLibrary",
        "Get the media library's size, whether its models are installed, the folder being read "
        "in and how far that is, and how the last read ended",
        OperationAccess::Read, &handlers::mediaGetLibrary, emptyObjectSchema(), mediaLibrarySchema);
    add("media.search",
        "List the library's files that pass the filters, a page at a time; text matches words "
        "of the name, the path and the tags",
        OperationAccess::Read, &handlers::mediaSearch, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "text":{"type":"string","maxLength":256},
                "kind":{"type":"string","enum":["audio","preset","clip","progression"]},
                "family":{"type":"string","maxLength":64},
                "shape":{"type":"string","enum":["one-shot","loop","sustained"]},
                "tonal":{"type":"boolean"},
                "bpmMin":{"type":"number","minimum":1,"maximum":999},
                "bpmMax":{"type":"number","minimum":1,"maximum":999},
                "keyRoot":{"type":"string","maxLength":8},
                "keyScale":{"type":"string","maxLength":16},
                "format":{"type":"string","maxLength":16},
                "tags":{"type":"string","maxLength":256},
                "sort":{"type":"string","enum":["default","name","family","shape","bpm","key",
                                                "duration","tags"]},
                "descending":{"type":"boolean"},
                "limit":{"type":"integer","minimum":1,"maximum":500},
                "offset":{"type":"integer","minimum":0}
            },
            "additionalProperties":false
        })json"),
        mediaPageSchema);
    add("media.searchRanked",
        "Rank the library's files with the Sample Tagger models, by what text means or by "
        "likeness to the sound of the file similarTo names; runs as a job whose result is a page",
        OperationAccess::Read, &handlers::mediaSearchRanked, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "text":{"type":"string","minLength":1,"maxLength":256},
                "similarTo":{"type":"integer","minimum":0},
                "kind":{"type":"string","enum":["audio","preset","clip","progression"]},
                "family":{"type":"string","maxLength":64},
                "shape":{"type":"string","enum":["one-shot","loop","sustained"]},
                "tonal":{"type":"boolean"},
                "bpmMin":{"type":"number","minimum":1,"maximum":999},
                "bpmMax":{"type":"number","minimum":1,"maximum":999},
                "keyRoot":{"type":"string","maxLength":8},
                "keyScale":{"type":"string","maxLength":16},
                "format":{"type":"string","maxLength":16},
                "tags":{"type":"string","maxLength":256},
                "sort":{"type":"string","enum":["default","name","family","shape","bpm","key",
                                                "duration","tags"]},
                "descending":{"type":"boolean"},
                "limit":{"type":"integer","minimum":1,"maximum":50},
                "offset":{"type":"integer","minimum":0}
            },
            "additionalProperties":false
        })json"),
        remoteJobSchema());
    add("media.listTags", "List the library's tags that start with a prefix, most used first",
        OperationAccess::Read, &handlers::mediaListTags, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "prefix":{"type":"string","maxLength":64},
                "limit":{"type":"integer","minimum":1,"maximum":100}
            },
            "additionalProperties":false
        })json"),
        parseSchema(R"json({
            "type":"object",
            "properties":{"tags":{"type":"array","items":{"type":"string"}}},
            "required":["tags"],"additionalProperties":false
        })json"));
    add("media.update",
        "Set the user's own name, family, shape, tempo, key or tags for library files; tags "
        "replace the files' tags, and a field left out keeps its value",
        OperationAccess::Control, &handlers::mediaUpdate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "fileIds":{"type":"array","minItems":1,"maxItems":1000,
                           "items":{"type":"integer","minimum":0}},
                "name":{"type":"string","maxLength":256},
                "family":{"type":"string","enum":["drum","bass","lead","pad","keys","guitar",
                                                  "orchestral","vocal","fx","texture"]},
                "shape":{"type":"string","enum":["one-shot","loop","sustained"]},
                "bpm":{"type":"number","minimum":1,"maximum":999},
                "keyRoot":{"type":"string","minLength":1,"maxLength":8},
                "keyScale":{"type":"string","minLength":1,"maxLength":16},
                "tags":{"type":"array","maxItems":64,
                        "items":{"type":"string","minLength":1,"maxLength":64}}
            },
            "required":["fileIds"],"additionalProperties":false
        })json"),
        mediaChangedSchema);
    add("media.resetDetected",
        "Drop the user's own values for library files and show what indexing found again",
        OperationAccess::Control, &handlers::mediaResetDetected, mediaIdsInput,
        mediaChangedSchema);
    add("media.remove", "Forget library files; the files themselves stay on disk",
        OperationAccess::Control, &handlers::mediaRemove, mediaIdsInput, mediaRemovedSchema);
    add("media.getFolder", "Get whether a folder exists and whether the library holds files of it",
        OperationAccess::Read, &handlers::mediaGetFolder, mediaFolderInput, parseSchema(R"json({
            "type":"object",
            "properties":{
                "path":{"type":"string"},
                "exists":{"type":"boolean"},
                "indexed":{"type":"boolean"}
            },
            "required":["path","exists","indexed"],"additionalProperties":false
        })json"));
    add("media.indexFolder",
        "Read a folder into the library off the audio and message threads: changed reads new "
        "and changed files, new only unseen ones, all everything again; read media.getLibrary "
        "for its progress",
        OperationAccess::Control, &handlers::mediaIndexFolder, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "path":{"type":"string","minLength":1,"maxLength":1024},
                "mode":{"type":"string","enum":["changed","new","all"]},
                "tags":{"type":"array","maxItems":32,
                        "items":{"type":"string","minLength":1,"maxLength":64}},
                "tagFolderName":{"type":"boolean"},
                "tagPath":{"type":"boolean"}
            },
            "required":["path"],"additionalProperties":false
        })json"),
        mediaLibrarySchema);
    add("media.cancelIndex", "Stop reading a folder into the library; what was read stays",
        OperationAccess::Control, &handlers::mediaCancelIndex, emptyObjectSchema(),
        mediaLibrarySchema);
    add("media.removeFolder",
        "Forget every library file under a folder; the files themselves stay on disk",
        OperationAccess::Control, &handlers::mediaRemoveFolder, mediaFolderInput,
        mediaRemovedSchema);
    add("media.getFavorites", "List the folders the file browser keeps at hand",
        OperationAccess::Read, &handlers::mediaGetFavorites, emptyObjectSchema(),
        mediaFavoritesSchema);
    add("media.setFavorites", "Replace the folders the file browser keeps at hand",
        OperationAccess::Control, &handlers::mediaSetFavorites, operationInputSchema(R"json({
            "type":"object",
            "properties":{"paths":{"type":"array","maxItems":256,
                                   "items":{"type":"string","minLength":1,"maxLength":1024}}},
            "required":["paths"],"additionalProperties":false
        })json"),
        mediaFavoritesSchema);

    // -----------------------------------------------------------------------
    // The AI console.
    //
    // The conversation lives in the console panel; a line sent here is a line typed
    // there. What an agent then changes in the project it changes through this API's
    // own operations, each its own undo step, so sending is a control operation. It
    // needs `edit` all the same: the reply may rewrite the project.
    // -----------------------------------------------------------------------
    const auto chatSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "available":{"type":"boolean"},
            "busy":{"type":"boolean"},
            "activity":{"type":"string"},
            "revision":{"type":"integer"},
            "target":{"type":"string"},
            "agent":{"type":"string"},
            "status":{"type":"string"},
            "unchanged":{"type":"boolean"},
            "blocks":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "role":{"type":"string","enum":["user","magda"]},
                    "text":{"type":"string"},
                    "dim":{"type":"boolean"},
                    "error":{"type":"boolean"},
                    "target":{"type":"string"}
                },
                "required":["role","text","dim","error","target"],
                "additionalProperties":false
            }}
        },
        "required":["available","busy","activity","revision","target","agent","status",
                    "unchanged"],
        "additionalProperties":false
    })json");
    add("chat.get",
        "Read the AI console: the conversation as blocks, whether a request runs and what it "
        "is doing; with sinceRevision an unchanged log is answered without its blocks",
        OperationAccess::Read, &handlers::chatGet, operationInputSchema(R"json({
            "type":"object",
            "properties":{"sinceRevision":{"type":"integer"}},
            "additionalProperties":false
        })json"),
        chatSchema);
    add("chat.listCommands", "List the AI console's slash commands", OperationAccess::Read,
        &handlers::chatListCommands, emptyObjectSchema(), parseSchema(R"json({
            "type":"object",
            "properties":{"commands":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "name":{"type":"string"},
                    "description":{"type":"string"},
                    "usage":{"type":"string"}
                },
                "required":["name","description","usage"],"additionalProperties":false
            }}},
            "required":["commands"],"additionalProperties":false
        })json"));
    add("chat.send",
        "Send a line to the AI console as if typed there; the answer arrives in chat.get",
        OperationAccess::Control, &handlers::chatSend, operationInputSchema(R"json({
            "type":"object",
            "properties":{"text":{"type":"string","minLength":1,"maxLength":16000}},
            "required":["text"],"additionalProperties":false
        })json"),
        chatSchema);
    add("chat.cancel", "Stop the AI console's running request", OperationAccess::Control,
        &handlers::chatCancel, emptyObjectSchema(), chatSchema);
    add("chat.clear",
        "Empty the AI console's log and the agents' memory of the conversation, stopping a "
        "running request first",
        OperationAccess::Control, &handlers::chatClear, emptyObjectSchema(), chatSchema);

    // -----------------------------------------------------------------------
    // Which model answers: presets, per-agent providers, API keys, the local server.
    //
    // A key goes in and never comes out: the settings say only whether one is stored.
    // -----------------------------------------------------------------------
    const auto aiSettingsSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "preset":{"type":"string"},
            "cloudPreset":{"type":"string"},
            "presets":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "id":{"type":"string"},
                    "name":{"type":"string"},
                    "hybrid":{"type":"boolean"}
                },
                "required":["id","name","hybrid"],
                "additionalProperties":false
            }},
            "providers":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "id":{"type":"string"},
                    "name":{"type":"string"},
                    "hasKey":{"type":"boolean"},
                    "models":{"type":"array","items":{"type":"string"}},
                    "test":{
                        "type":"object",
                        "properties":{
                            "state":{"type":"string","enum":["idle","running","ok","failed"]},
                            "message":{"type":"string"}
                        },
                        "required":["state","message"],
                        "additionalProperties":false
                    }
                },
                "required":["id","name","hasKey","models","test"],
                "additionalProperties":false
            }},
            "agentProviders":{"type":"array","items":{"type":"string"}},
            "agents":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "role":{"type":"string"},
                    "provider":{"type":"string"},
                    "model":{"type":"string"}
                },
                "required":["role","provider","model"],
                "additionalProperties":false
            }},
            "localServer":{
                "type":"object",
                "properties":{
                    "url":{"type":"string"},
                    "model":{"type":"string"},
                    "hasKey":{"type":"boolean"},
                    "probe":{
                        "type":"object",
                        "properties":{
                            "state":{"type":"string","enum":["idle","running","ok","failed"]},
                            "message":{"type":"string"}
                        },
                        "required":["state","message"],
                        "additionalProperties":false
                    },
                    "models":{"type":"array","items":{"type":"string"}}
                },
                "required":["url","model","hasKey","probe","models"],
                "additionalProperties":false
            },
            "embeddedModel":{
                "type":"object",
                "properties":{
                    "path":{"type":"string"},
                    "loaded":{"type":"boolean"},
                    "loading":{"type":"boolean"},
                    "error":{"type":"string"}
                },
                "required":["path","loaded","loading","error"],
                "additionalProperties":false
            },
            "toolLoop":{"type":"boolean"}
        },
        "required":["preset","cloudPreset","presets","providers","agentProviders","agents",
                    "localServer","embeddedModel","toolLoop"],
        "additionalProperties":false
    })json");
    add("ai.getSettings",
        "Read which model answers the AI console: the preset, each agent's provider and model, "
        "which providers have an API key stored (never the keys), the local server and the "
        "embedded model, how the last test of each provider's key went, and what the local "
        "server said it has",
        OperationAccess::Read, &handlers::aiGetSettings, emptyObjectSchema(), aiSettingsSchema);
    add("ai.updateSettings",
        "Choose a preset or set agents one by one (which makes the preset \"advanced\"), store "
        "or forget API keys (an empty key forgets), set the local server, the embedded model's "
        "file or the tool loop; a field left out keeps its value. A preset marked hybrid takes "
        "its cloud agents from cloudPreset, one of the cloud presets, and puts commands on the "
        "embedded model unless it is the one for speed",
        OperationAccess::Control, &handlers::aiUpdateSettings, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "preset":{"type":"string","minLength":1,"maxLength":64},
                "cloudPreset":{"type":"string","minLength":1,"maxLength":64},
                "agents":{"type":"array","minItems":1,"maxItems":16,"items":{
                    "type":"object",
                    "properties":{
                        "role":{"type":"string","minLength":1,"maxLength":32},
                        "provider":{"type":"string","minLength":1,"maxLength":32},
                        "model":{"type":"string","maxLength":200}
                    },
                    "required":["role","provider"],
                    "additionalProperties":false
                }},
                "keys":{"type":"array","minItems":1,"maxItems":16,"items":{
                    "type":"object",
                    "properties":{
                        "provider":{"type":"string","minLength":1,"maxLength":32},
                        "key":{"type":"string","maxLength":4096}
                    },
                    "required":["provider","key"],
                    "additionalProperties":false
                }},
                "localServer":{
                    "type":"object",
                    "properties":{
                        "url":{"type":"string","maxLength":2048},
                        "model":{"type":"string","maxLength":200},
                        "key":{"type":"string","maxLength":4096}
                    },
                    "additionalProperties":false
                },
                "embeddedModelPath":{"type":"string","maxLength":2048},
                "toolLoop":{"type":"boolean"}
            },
            "additionalProperties":false
        })json"),
        aiSettingsSchema);
    add("ai.setEmbeddedModelLoaded",
        "Load the embedded model's file into memory, or let it go; loading takes a while and "
        "ai.getSettings says when it is done",
        OperationAccess::Control, &handlers::aiSetEmbeddedModelLoaded, operationInputSchema(R"json({
            "type":"object",
            "properties":{"loaded":{"type":"boolean"}},
            "required":["loaded"],
            "additionalProperties":false
        })json"),
        aiSettingsSchema);
    add("ai.testProvider",
        "Put one short question to a cloud provider, with the key given or else the stored "
        "one; the request goes out after the answer, and ai.getSettings says how it went "
        "under the provider's test",
        OperationAccess::Control, &handlers::aiTestProvider, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "provider":{"type":"string","minLength":1,"maxLength":32},
                "key":{"type":"string","maxLength":4096}
            },
            "required":["provider"],
            "additionalProperties":false
        })json"),
        aiSettingsSchema);
    add("ai.probeLocalServer",
        "Ask the local server which models it has, at the address and with the key given or "
        "else the stored ones; the request goes out after the answer, and ai.getSettings says "
        "how it went (localServer.probe) and lists the models (localServer.models)",
        OperationAccess::Control, &handlers::aiProbeLocalServer, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "url":{"type":"string","maxLength":2048},
                "key":{"type":"string","maxLength":4096}
            },
            "additionalProperties":false
        })json"),
        aiSettingsSchema);

    // -----------------------------------------------------------------------
    // Hardware controllers, what their controls are bound to, and MIDI learn.
    //
    // The window keeps none of it in the undo history. There is no event topic: each
    // answer carries a revision that moves when a controller or a binding changes.
    // -----------------------------------------------------------------------
    const auto controllersSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "controllers":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "id":{"type":"string"},
                    "name":{"type":"string"},
                    "vendor":{"type":"string"},
                    "profileId":{"type":"string"},
                    "inputPort":{"type":"string"},
                    "inputPortName":{"type":"string"},
                    "enabled":{"type":"boolean"},
                    "connected":{"type":"boolean"},
                    "bindingCount":{"type":"integer"}
                },
                "required":["id","name","vendor","profileId","inputPort","inputPortName",
                            "enabled","connected","bindingCount"],
                "additionalProperties":false
            }},
            "profiles":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "id":{"type":"string"},
                    "vendor":{"type":"string"},
                    "name":{"type":"string"},
                    "controlCount":{"type":"integer"}
                },
                "required":["id","vendor","name","controlCount"],
                "additionalProperties":false
            }},
            "inputs":{"type":"array","items":{
                "type":"object",
                "properties":{"id":{"type":"string"},"name":{"type":"string"}},
                "required":["id","name"],"additionalProperties":false
            }},
            "revision":{"type":"integer"},
            "profilesFolder":{"type":"string"},
            "id":{"type":"string"},
            "profileId":{"type":"string"}
        },
        "required":["controllers","profiles","inputs","revision","profilesFolder"],
        "additionalProperties":false
    })json");
    add("controllers.list",
        "List the hardware controllers, the profiles one can be made from, the MIDI inputs "
        "that are there, and the folder the user's own profiles are kept in",
        OperationAccess::Read, &handlers::controllersList, emptyObjectSchema(),
        controllersSchema);
    add("controllers.add",
        "Add a controller from a profile, with its profile's bindings; the answer names it in id",
        OperationAccess::Control, &handlers::controllersAdd, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "profileId":{"type":"string","minLength":1,"maxLength":256},
                "inputPort":{"type":"string","maxLength":1024}
            },
            "required":["profileId"],"additionalProperties":false
        })json"),
        controllersSchema);
    add("controllers.update",
        "Give a controller another MIDI input (empty for none), or switch it on or off: one "
        "controller is on per input",
        OperationAccess::Control, &handlers::controllersUpdate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "id":{"type":"string","minLength":1,"maxLength":64},
                "inputPort":{"type":"string","maxLength":1024},
                "enabled":{"type":"boolean"}
            },
            "required":["id"],"additionalProperties":false
        })json"),
        controllersSchema);
    add("controllers.importProfile",
        "Keep a controller profile file at an absolute path among the user's own profiles "
        "and list it; the answer names it in profileId. A profile the user has already is "
        "replaced only with overwrite",
        OperationAccess::Control, &handlers::controllersImportProfile,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "path":{"type":"string","minLength":1,"maxLength":4096},
                "overwrite":{"type":"boolean"}
            },
            "required":["path"],"additionalProperties":false
        })json"),
        controllersSchema);
    add("controllers.remove", "Remove a controller and its bindings", OperationAccess::Control,
        &handlers::controllersRemove, operationInputSchema(R"json({
            "type":"object",
            "properties":{"id":{"type":"string","minLength":1,"maxLength":64}},
            "required":["id"],"additionalProperties":false
        })json"),
        controllersSchema);

    const auto bindingsSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "bindings":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "id":{"type":"string"},
                    "scope":{"type":"string","enum":["project","global"]},
                    "source":{
                        "type":"object",
                        "properties":{
                            "kind":{"type":"string","enum":["midi","osc"]},
                            "port":{"type":"string"},
                            "controllerId":{"type":"string"},
                            "controllerName":{"type":"string"},
                            "message":{"type":"string"},
                            "channel":{"type":"integer"},
                            "number":{"type":"integer"},
                            "oscAddress":{"type":"string"},
                            "oscArgIndex":{"type":"integer"}
                        },
                        "required":["kind","port","controllerId","controllerName","message",
                                    "channel","number","oscAddress","oscArgIndex"],
                        "additionalProperties":false
                    },
                    "targetKind":{"type":"string","enum":["control","alias","resolver"]},
                    "targetName":{"type":"string"},
                    "target":{},
                    "label":{"type":"string"},
                    "mode":{"type":"string"},
                    "min":{"type":"number"},
                    "max":{"type":"number"},
                    "curve":{"type":"string"}
                },
                "required":["id","scope","source","targetKind","targetName","target","label",
                            "mode","min","max","curve"],
                "additionalProperties":false
            }},
            "revision":{"type":"integer"},
            "removed":{"type":"integer"}
        },
        "required":["bindings","revision"],
        "additionalProperties":false
    })json");
    add("bindings.list",
        "List what controller controls are bound to: the learned bindings of the project and "
        "the bindings of the controllers; target is null where it cannot be told right now, "
        "and the target of a send's level carries sendId, the send's id in sends.list",
        OperationAccess::Read, &handlers::bindingsList, emptyObjectSchema(), bindingsSchema);
    add("bindings.remove", "Remove one binding", OperationAccess::Control,
        &handlers::bindingsRemove, operationInputSchema(R"json({
            "type":"object",
            "properties":{"id":{"type":"string","minLength":1,"maxLength":64}},
            "required":["id"],"additionalProperties":false
        })json"),
        bindingsSchema);
    add("bindings.update",
        "Change how a binding turns what its control sends into a value: the mode (a knob "
        "that sends positions, one that sends steps, or a button that toggles), the range "
        "(max below min inverts) and the curve; a field left out keeps its value. A rule of "
        "a controller's profile cannot be changed",
        OperationAccess::Control, &handlers::bindingsUpdate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "id":{"type":"string","minLength":1,"maxLength":64},
                "mode":{"type":"string","enum":["absolute","relative_2scomp","relative_signmag",
                                                "relative_binoff","toggle"]},
                "min":{"type":"number","minimum":0,"maximum":1},
                "max":{"type":"number","minimum":0,"maximum":1},
                "curve":{"type":"string","enum":["linear","log","exp","scurve"]}
            },
            "required":["id"],"additionalProperties":false
        })json"),
        bindingsSchema);
    add("bindings.clear",
        "Remove what was learned for a target; removed says how many bindings went",
        OperationAccess::Control, &handlers::bindingsClear, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "target":{
                    "type":"object",
                    "properties":{
                        "kind":{"type":"string","enum":["plugin_param","device_macro","mod_param",
                            "track_volume","track_pan","send_level","tempo","rack_chain_selector"]},
                        "devicePath":{},
                        "parameterIndex":{"type":"integer","minimum":-1},
                        "modId":{"type":"integer","minimum":-1},
                        "modParameterIndex":{"type":"integer","minimum":-1},
                        "sendBusIndex":{"type":"integer","minimum":-1},
                        "sendId":{"type":"string","minLength":1,"maxLength":256}
                    },
                    "required":["kind"],
                    "additionalProperties":false
                }
            },
            "required":["target"],"additionalProperties":false
        })json"),
        bindingsSchema);

    const auto midiLearnSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "learning":{"type":"boolean"},
            "target":{},
            "name":{"type":"string"},
            "label":{"type":"string"},
            "revision":{"type":"integer"}
        },
        "required":["learning","target","name","label","revision"],
        "additionalProperties":false
    })json");
    add("midiLearn.get",
        "Read whether a target waits for a controller to move; the revision moves when a "
        "binding was made",
        OperationAccess::Read, &handlers::midiLearnGet, emptyObjectSchema(), midiLearnSchema);
    add("midiLearn.begin",
        "Arm a target: the next controller control that moves is bound to it, in place of "
        "what was armed before. A send's level is named by the track's path and sendId, the "
        "send's id from sends.list",
        OperationAccess::Control, &handlers::midiLearnBegin, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "target":{
                    "type":"object",
                    "properties":{
                        "kind":{"type":"string","enum":["plugin_param","device_macro","mod_param",
                            "track_volume","track_pan","send_level","tempo","rack_chain_selector"]},
                        "devicePath":{},
                        "parameterIndex":{"type":"integer","minimum":-1},
                        "modId":{"type":"integer","minimum":-1},
                        "modParameterIndex":{"type":"integer","minimum":-1},
                        "sendBusIndex":{"type":"integer","minimum":-1},
                        "sendId":{"type":"string","minLength":1,"maxLength":256}
                    },
                    "required":["kind"],
                    "additionalProperties":false
                },
                "name":{"type":"string","maxLength":256}
            },
            "required":["target"],"additionalProperties":false
        })json"),
        midiLearnSchema);
    add("midiLearn.cancel", "Stop waiting for a controller to move", OperationAccess::Control,
        &handlers::midiLearnCancel, emptyObjectSchema(), midiLearnSchema);

    // -----------------------------------------------------------------------
    // Controller scripts: the Lua page of the Controllers settings.
    //
    // A script is a .lua file that drives one surface; one runs at a time. The user's
    // own are files in a folder, the ones MAGDA ships are listed once switched on.
    // The script engine is the application's: a MAGDA built without it answers
    // available false and refuses the rest.
    // -----------------------------------------------------------------------
    const auto scriptsSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "available":{"type":"boolean"},
            "scripts":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "name":{"type":"string"},
                    "factory":{"type":"boolean"},
                    "active":{"type":"boolean"},
                    "midiOutputPort":{"type":"string"},
                    "dawInputPort":{"type":"string"}
                },
                "required":["name","factory","active","midiOutputPort","dawInputPort"],
                "additionalProperties":false
            }},
            "offered":{"type":"array","items":{"type":"string"}},
            "folder":{"type":"string"},
            "active":{"type":"string"},
            "error":{"type":"string"},
            "inputs":{"type":"array","items":{
                "type":"object",
                "properties":{"id":{"type":"string"},"name":{"type":"string"}},
                "required":["id","name"],"additionalProperties":false
            }},
            "outputs":{"type":"array","items":{
                "type":"object",
                "properties":{"id":{"type":"string"},"name":{"type":"string"}},
                "required":["id","name"],"additionalProperties":false
            }}
        },
        "required":["available","scripts","offered","folder","active","error","inputs","outputs"],
        "additionalProperties":false
    })json");
    const auto scriptNameInput = operationInputSchema(R"json({
        "type":"object",
        "properties":{"name":{"type":"string","minLength":1,"maxLength":256}},
        "required":["name"],"additionalProperties":false
    })json");
    add("controllerScripts.list",
        "List the controller scripts: the user's own and the factory ones switched on, which "
        "one runs, each one's MIDI ports, the factory scripts on offer, the user's scripts "
        "folder, why the last load failed (error), and the MIDI ports that are there",
        OperationAccess::Read, &handlers::controllerScriptsList, emptyObjectSchema(),
        scriptsSchema);
    add("controllerScripts.activate",
        "Run a listed script in place of the one that runs; one that does not load is "
        "refused with its error and nothing runs",
        OperationAccess::Control, &handlers::controllerScriptsActivate, scriptNameInput,
        scriptsSchema);
    add("controllerScripts.deactivate", "Stop the script that runs", OperationAccess::Control,
        &handlers::controllerScriptsDeactivate, emptyObjectSchema(), scriptsSchema);
    add("controllerScripts.reload",
        "Read the running script's file again; with none running, the one that ran last, or "
        "the first of the list",
        OperationAccess::Control, &handlers::controllerScriptsReload, emptyObjectSchema(),
        scriptsSchema);
    add("controllerScripts.setPorts",
        "Give a script the MIDI output it writes to and the input it alone listens to, by "
        "identifier (empty for none); a port left out keeps its value. A running script is "
        "loaded again",
        OperationAccess::Control, &handlers::controllerScriptsSetPorts,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "name":{"type":"string","minLength":1,"maxLength":256},
                "midiOutputPort":{"type":"string","maxLength":1024},
                "dawInputPort":{"type":"string","maxLength":1024}
            },
            "required":["name"],"additionalProperties":false
        })json"),
        scriptsSchema);
    add("controllerScripts.import",
        "Keep a .lua file at an absolute path among the user's scripts, under its own name; "
        "one of that name is replaced only with overwrite",
        OperationAccess::Control, &handlers::controllerScriptsImport,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "path":{"type":"string","minLength":1,"maxLength":4096},
                "overwrite":{"type":"boolean"}
            },
            "required":["path"],"additionalProperties":false
        })json"),
        scriptsSchema);
    add("controllerScripts.setFactoryEnabled",
        "List a factory script from offered, or take it off the list; one that runs stops",
        OperationAccess::Control, &handlers::controllerScriptsSetFactoryEnabled,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "name":{"type":"string","minLength":1,"maxLength":256},
                "enabled":{"type":"boolean"}
            },
            "required":["name","enabled"],"additionalProperties":false
        })json"),
        scriptsSchema);
    add("controllerScripts.remove",
        "Move one of the user's own scripts to the bin; one that runs stops. A factory "
        "script is switched off instead",
        OperationAccess::Control, &handlers::controllerScriptsRemove, scriptNameInput,
        scriptsSchema);

    // -----------------------------------------------------------------------
    // The Clients page of the Connections settings: who connects and what each may do.
    //
    // A MAGDA with no window has no such page and asks nobody when a client is refused,
    // so a client the user gave the `permissions` scope does both. None of it is project
    // state. A client never changes what it may do itself.
    // -----------------------------------------------------------------------
    const auto scopeNameList = R"json({"type":"array","items":{"type":"string"}})json";
    const auto clientsSchema = parseSchema(juce::String(R"json({
        "type":"object",
        "properties":{
            "self":{"type":"string"},
            "scopes":SCOPES,
            "clients":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "name":{"type":"string"},
                    "scopes":SCOPES,
                    "declined":SCOPES,
                    "connections":{"type":"array","items":{
                        "type":"object",
                        "properties":{
                            "id":{"type":"string"},
                            "transport":{"type":"string"},
                            "connectedAtMs":{"type":"number"}
                        },
                        "required":["id","transport","connectedAtMs"],
                        "additionalProperties":false
                    }},
                    "firstSeenMs":{"type":"number"},
                    "lastSeenMs":{"type":"number"}
                },
                "required":["name","scopes","declined","connections","firstSeenMs","lastSeenMs"],
                "additionalProperties":false
            }},
            "requests":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "client":{"type":"string"},
                    "transports":{"type":"array","items":{"type":"string"}},
                    "scopes":SCOPES
                },
                "required":["client","transports","scopes"],
                "additionalProperties":false
            }},
            "disconnected":{"type":"integer"}
        },
        "required":["self","scopes","clients","requests"],
        "additionalProperties":false
    })json")
                                               .replace("SCOPES", scopeNameList)
                                               .toRawUTF8());
    add("clients.list",
        "List the clients MAGDA remembers or has connected: what each may do (scopes), what "
        "the user declined for it, its open connections, and the requests that were refused "
        "and wait for an answer; self is the caller's own name and scopes every scope there is",
        OperationAccess::Read, &handlers::clientsList, emptyObjectSchema(), clientsSchema);
    add("clients.setScopes",
        "Say exactly what another client may do from its next request on; read is always "
        "kept, and a name MAGDA has not seen yet is remembered with these scopes",
        OperationAccess::Control, &handlers::clientsSetScopes, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "client":{"type":"string","minLength":1,"maxLength":64},
                "scopes":{"type":"array","maxItems":16,"items":{"type":"string",
                    "enum":["read","edit","transport","session","hardware-midi","settings",
                            "permissions"]}}
            },
            "required":["client","scopes"],"additionalProperties":false
        })json"),
        clientsSchema);
    add("clients.forget",
        "Forget what another client was granted and declined: it is read-only again at its "
        "next request, and stays connected",
        OperationAccess::Control, &handlers::clientsForget, operationInputSchema(R"json({
            "type":"object",
            "properties":{"client":{"type":"string","minLength":1,"maxLength":64}},
            "required":["client"],"additionalProperties":false
        })json"),
        clientsSchema);
    add("clients.disconnect",
        "Close every connection another client holds; disconnected says how many. It may "
        "connect again",
        OperationAccess::Control, &handlers::clientsDisconnect, operationInputSchema(R"json({
            "type":"object",
            "properties":{"client":{"type":"string","minLength":1,"maxLength":64}},
            "required":["client"],"additionalProperties":false
        })json"),
        clientsSchema);
    add("clients.resolveRequest",
        "Answer a refused client that waits in requests: allow grants what it was refused "
        "and remembers it, otherwise it keeps what it has and does not ask for those again",
        OperationAccess::Control, &handlers::clientsResolveRequest, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "client":{"type":"string","minLength":1,"maxLength":64},
                "allow":{"type":"boolean"}
            },
            "required":["client","allow"],"additionalProperties":false
        })json"),
        clientsSchema);

    // -----------------------------------------------------------------------
    // The transport bar and the ruler: metronome, count-in, punch region, markers.
    //
    // What a recording needs besides the record button, and the named places of a
    // song. The window keeps none of it in the undo history, so these are control
    // operations. Markers are saved with the project and mark it unsaved; the
    // metronome, the count-in and the punch region are the running application's.
    // -----------------------------------------------------------------------

    const auto metronomeSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "enabled":{"type":"boolean"},
            "countIn":{"type":"string","enum":["none","1_bar","2_bars","2_beats","1_beat"]}
        },
        "required":["enabled","countIn"],"additionalProperties":false
    })json");
    add("metronome.get", "Get whether the metronome clicks and what is counted in before recording",
        OperationAccess::Read, &handlers::metronomeGet, emptyObjectSchema(), metronomeSchema);
    add("metronome.set",
        "Switch the metronome on or off, or choose the count-in before a recording; a field "
        "left out keeps its value",
        OperationAccess::Control, &handlers::metronomeSet, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "enabled":{"type":"boolean"},
                "countIn":{"type":"string","enum":["none","1_bar","2_bars","2_beats","1_beat"]}
            },
            "additionalProperties":false
        })json"),
        metronomeSchema);

    const auto punchSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "region":{"anyOf":[{"type":"null"},{
                "type":"object",
                "properties":{
                    "startBeats":{"type":"number","minimum":0},
                    "endBeats":{"type":"number","minimum":0}
                },
                "required":["startBeats","endBeats"],"additionalProperties":false
            }]},
            "inEnabled":{"type":"boolean"},
            "outEnabled":{"type":"boolean"}
        },
        "required":["region","inEnabled","outEnabled"],"additionalProperties":false
    })json");
    add("punch.get", "Get the punch region and whether recording starts and ends at it",
        OperationAccess::Read, &handlers::punchGet, emptyObjectSchema(), punchSchema);
    add("punch.set",
        "Set the punch region (both beats together), or whether recording starts at its start "
        "and ends at its end; a first region switches both on",
        OperationAccess::Control, &handlers::punchSet, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "startBeats":{"type":"number","minimum":0},
                "endBeats":{"type":"number","minimum":0},
                "inEnabled":{"type":"boolean"},
                "outEnabled":{"type":"boolean"}
            },
            "additionalProperties":false
        })json"),
        punchSchema);
    add("punch.clear", "Remove the punch region", OperationAccess::Control, &handlers::punchClear,
        emptyObjectSchema(), punchSchema);

    const auto markerSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "id":{"type":"integer","minimum":1},
            "positionBeats":{"type":"number","minimum":0},
            "name":{"type":"string"},
            "colourArgb":{"type":"integer","minimum":0,"maximum":4294967295}
        },
        "required":["id","positionBeats","name","colourArgb"],"additionalProperties":false
    })json");
    auto markerListSchema = parseSchema(R"json({"type":"array"})json");
    markerListSchema.getDynamicObject()->setProperty("items", markerSchema);
    add("markers.list", "List the timeline markers in order of position", OperationAccess::Read,
        &handlers::markersList, emptyObjectSchema(), markerListSchema);
    add("markers.create",
        "Add a timeline marker; where one already is, that marker is answered instead. Not an "
        "undo step",
        OperationAccess::Control, &handlers::markersCreate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "positionBeats":{"type":"number","minimum":0},
                "name":{"type":"string","maxLength":256},
                "colourArgb":{"type":"integer","minimum":0,"maximum":4294967295}
            },
            "required":["positionBeats"],"additionalProperties":false
        })json"),
        markerSchema);
    add("markers.update", "Move, rename or recolour a timeline marker. Not an undo step",
        OperationAccess::Control, &handlers::markersUpdate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "markerId":{"type":"integer","minimum":1},
                "positionBeats":{"type":"number","minimum":0},
                "name":{"type":"string","minLength":1,"maxLength":256},
                "colourArgb":{"type":"integer","minimum":0,"maximum":4294967295}
            },
            "required":["markerId"],"additionalProperties":false
        })json"),
        markerSchema);
    add("markers.remove", "Remove a timeline marker and answer the ones left. Not an undo step",
        OperationAccess::Control, &handlers::markersRemove, operationInputSchema(R"json({
            "type":"object",
            "properties":{"markerId":{"type":"integer","minimum":1}},
            "required":["markerId"],"additionalProperties":false
        })json"),
        markerListSchema);

    // -----------------------------------------------------------------------
    // What the window's Edit, Track and File menus do besides editing one clip or one
    // track property: saved presets, a copy of a track, a note played into one, edits of
    // a stretch of time on several tracks, rendering a clip, the project's own settings
    // and the other files a project is written to.
    // -----------------------------------------------------------------------

    add("trackPresets.save",
        "Save a track (its devices, mixer and routing) as a track preset; the name may hold "
        "folders divided by \"/\". Writes the preset library, not the project",
        OperationAccess::Control, &handlers::trackPresetsSave, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "name":{"type":"string","minLength":1,"maxLength":200},
                "overwritePolicy":{"type":"string","enum":["fail","replace"]}
            },
            "required":["trackId","name"],"additionalProperties":false
        })json"),
        trackPresetSchema());
    add("trackPresets.rename", "Rename a saved track preset, or move it to another folder",
        OperationAccess::Control, &handlers::trackPresetsRename, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "presetId":{"type":"string","minLength":1},
                "name":{"type":"string","minLength":1,"maxLength":200}
            },
            "required":["presetId","name"],"additionalProperties":false
        })json"),
        trackPresetSchema());
    add("trackPresets.remove", "Delete a saved track preset and answer the ones left",
        OperationAccess::Control, &handlers::trackPresetsRemove, operationInputSchema(R"json({
            "type":"object",
            "properties":{"presetId":{"type":"string","minLength":1}},
            "required":["presetId"],"additionalProperties":false
        })json"),
        arraySchema(trackPresetSchema()));

    add("devicePresets.save",
        "Save a device as it is now, its hosted plug-in's state included, as a preset for "
        "that kind of device; the name may hold folders divided by \"/\"",
        OperationAccess::Control, &handlers::devicePresetsSave, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "devicePath":{},
                "name":{"type":"string","minLength":1,"maxLength":200},
                "overwritePolicy":{"type":"string","enum":["fail","replace"]}
            },
            "required":["devicePath","name"],"additionalProperties":false
        })json"),
        devicePresetSchema());
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    add("devicePresets.rename",
        "Rename a preset saved in MAGDA, or move it to another folder; a plug-in's own "
        "preset files are not changed",
        OperationAccess::Control, &handlers::devicePresetsRename, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "devicePath":{},
                "presetId":{"type":"string","minLength":1},
                "name":{"type":"string","minLength":1,"maxLength":200}
            },
            "required":["devicePath","presetId","name"],"additionalProperties":false
        })json"),
        devicePresetSchema());
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());
    add("devicePresets.remove",
        "Delete a preset saved in MAGDA and answer the device's presets that are left",
        OperationAccess::Control, &handlers::devicePresetsRemove, operationInputSchema(R"json({
            "type":"object",
            "properties":{"devicePath":{},"presetId":{"type":"string","minLength":1}},
            "required":["devicePath","presetId"],"additionalProperties":false
        })json"),
        arraySchema(devicePresetSchema()));
    operations_.back().inputSchema["properties"].getDynamicObject()->setProperty(
        "devicePath", devicePathSchema());

    add("tracks.duplicate",
        // A write's summary names its undo step, so these are kept to a few words. The copy
        // has the track's devices, sends and routing, and its clips unless content is false; a
        // group's children and automation lanes are not copied.
        "Duplicate a track",
        OperationAccess::Write, &handlers::tracksDuplicate, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "content":{"type":"boolean"},
                "devices":{"type":"boolean"}
            },
            "required":["trackId"],"additionalProperties":false
        })json"),
        trackSchema());
    add("tracks.auditionNote",
        "Play a note into a track's instrument as the piano roll and a drum pad do: heard, "
        "never recorded. oneShot ends it after durationMs; on holds it until off",
        OperationAccess::Control, &handlers::tracksAuditionNote, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "note":{"type":"integer","minimum":0,"maximum":127},
                "velocity":{"type":"integer","minimum":1,"maximum":127},
                "gate":{"type":"string","enum":["oneShot","on","off"]},
                "durationMs":{"type":"integer","minimum":20,"maximum":5000}
            },
            "required":["trackId","note"],"additionalProperties":false
        })json"),
        parseSchema(R"json({
            "type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "note":{"type":"integer","minimum":0,"maximum":127},
                "gate":{"type":"string","enum":["oneShot","on","off"]}
            },
            "required":["trackId","note","gate"],"additionalProperties":false
        })json"));

    const auto rangeResultSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "trackIds":{"type":"array","items":{"type":"integer","minimum":0}},
            "allTracks":{"type":"boolean"},
            "startBeat":{"type":"number"},
            "endBeat":{"type":"number"}
        },
        "required":["trackIds","allTracks","startBeat","endBeat"],"additionalProperties":false
    })json");
    const auto beatRangeInput = operationInputSchema(R"json({
        "type":"object",
        "properties":{
            "startBeat":{"type":"number","minimum":0,"maximum":1000000},
            "endBeat":{"type":"number","exclusiveMinimum":0,"maximum":1000000},
            "trackIds":{"type":"array","items":{"type":"integer","minimum":0}}
        },
        "required":["startBeat","endBeat"],"additionalProperties":false
    })json");
    add("range.insertTime",
        // Clips and automation from atBeat on move right by lengthBeats, a clip across it is
        // split. No trackIds means every track, and then the markers and the tempo curve move
        // too.
        "Insert time",
        OperationAccess::Write, &handlers::rangeInsertTime, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "atBeat":{"type":"number","minimum":0,"maximum":1000000},
                "lengthBeats":{"type":"number","exclusiveMinimum":0,"maximum":1000000},
                "trackIds":{"type":"array","items":{"type":"integer","minimum":0}}
            },
            "required":["atBeat","lengthBeats"],"additionalProperties":false
        })json"),
        rangeResultSchema);
    add("range.removeTime",
        // Cuts a stretch of time out and closes the gap; on every track the markers and the
        // tempo curve follow. Track automation is left where it is.
        "Delete time",
        OperationAccess::Write, &handlers::rangeRemoveTime, beatRangeInput, rangeResultSchema);
    add("range.clear",
        // Deletes what the clips hold inside the range and leaves everything else in place.
        "Clear a time range",
        OperationAccess::Write, &handlers::rangeClear, beatRangeInput, rangeResultSchema);
    add("range.duplicate",
        // Repeats the range after itself, moving what follows right. It goes through the
        // application's clip clipboard, which then holds the range.
        "Duplicate a time range",
        OperationAccess::Write, &handlers::rangeDuplicate, beatRangeInput, rangeResultSchema);
    // Splits every clip that crosses one of the beats, on the tracks named or on all.
    add("range.split", "Split clips at beats",
        OperationAccess::Write, &handlers::rangeSplit, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "beats":{"type":"array","minItems":1,"maxItems":64,
                         "items":{"type":"number","minimum":0,"maximum":1000000}},
                "trackIds":{"type":"array","items":{"type":"integer","minimum":0}}
            },
            "required":["beats"],"additionalProperties":false
        })json"),
        rangeResultSchema);

    add("clips.render",
        "Render an arrangement clip to audio as a job that answers the new clip. clip: an "
        "audio clip's own speed, pitch, fades and gain, in its place. instrument: a MIDI "
        "clip through its track's instrument alone, in its place. newTrack: the clip "
        "through the whole track, on a new audio track",
        OperationAccess::Control, &handlers::clipsRender, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "clipId":{"type":"integer","minimum":0},
                "mode":{"type":"string","enum":["clip","instrument","newTrack"]},
                "range":{"type":"object","properties":{
                    "startBeat":{"type":"number","minimum":0,"maximum":1000000},
                    "endBeat":{"type":"number","exclusiveMinimum":0,"maximum":1000000}
                },"required":["startBeat","endBeat"],"additionalProperties":false}
            },
            "required":["clipId","mode"],"additionalProperties":false
        })json"),
        remoteJobSchema());
    add("clips.flatten",
        // Writes the clip's loop repeats and offsets out as plain notes over its length.
        "Flatten a MIDI clip",
        OperationAccess::Write, &handlers::clipsFlatten, operationInputSchema(R"json({
            "type":"object","properties":{"clipId":{"type":"integer","minimum":0}},
            "required":["clipId"],"additionalProperties":false
        })json"),
        clipSchema());

    const auto metadataProperties = R"json({
        "title":{"type":"string","maxLength":1024},
        "artist":{"type":"string","maxLength":1024},
        "album":{"type":"string","maxLength":1024},
        "originalArtist":{"type":"string","maxLength":1024},
        "composer":{"type":"string","maxLength":1024},
        "songwriter":{"type":"string","maxLength":1024},
        "producer":{"type":"string","maxLength":1024},
        "arranger":{"type":"string","maxLength":1024},
        "year":{"type":"string","maxLength":64},
        "genre":{"type":"string","maxLength":1024},
        "copyright":{"type":"string","maxLength":1024},
        "website":{"type":"string","maxLength":1024},
        "comment":{"type":"string","maxLength":16384}
    })json";
    auto settingsSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "timelineLengthBars":{"type":"integer","minimum":1},
            "sampleRate":{"type":"number"},
            "renderBitDepth":{"type":"integer"},
            "bounceBitDepth":{"type":"integer"},
            "keyRoot":{"type":"integer","minimum":-1,"maximum":11},
            "keyQuality":{"type":"string","enum":["major","minor"]},
            "metadata":{"type":"object","additionalProperties":false}
        },
        "required":["timelineLengthBars","sampleRate","renderBitDepth","bounceBitDepth",
                    "keyRoot","keyQuality","metadata"],
        "additionalProperties":false
    })json");
    settingsSchema["properties"]["metadata"].getDynamicObject()->setProperty(
        "properties", parseSchema(metadataProperties));
    add("project.getSettings",
        "Get the project's settings: the timeline's length, the rate and bit depths its "
        "renders use, its key (keyRoot -1 is none) and its metadata",
        OperationAccess::Read, &handlers::projectGetSettings, emptyObjectSchema(),
        settingsSchema);
    add("project.updateSettings",
        "Change project settings; a field left out keeps its value. Not an undo step, as in "
        "the settings dialog; marks the project unsaved",
        OperationAccess::Control, &handlers::projectUpdateSettings, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "timelineLengthBars":{"type":"integer","minimum":16,"maximum":4096,
                                      "multipleOf":16},
                "sampleRate":{"type":"integer",
                              "enum":[44100,48000,88200,96000,176400,192000]},
                "renderBitDepth":{"type":"integer","enum":[16,24,32]},
                "bounceBitDepth":{"type":"integer","enum":[16,24,32]},
                "keyRoot":{"type":"integer","minimum":-1,"maximum":11},
                "keyQuality":{"type":"string","enum":["major","minor"]},
                "metadata":{"type":"object","additionalProperties":false}
            },
            "additionalProperties":false
        })json"),
        settingsSchema);
    operations_.back().inputSchema["properties"]["metadata"].getDynamicObject()->setProperty(
        "properties", parseSchema(metadataProperties));
    add("project.listRecent", "List the projects opened or saved lately, the latest first",
        OperationAccess::Read, &handlers::projectListRecent, emptyObjectSchema(),
        parseSchema(R"json({
            "type":"array",
            "items":{
                "type":"object",
                "properties":{
                    "path":{"type":"string"},
                    "name":{"type":"string"},
                    "exists":{"type":"boolean"}
                },
                "required":["path","name","exists"],"additionalProperties":false
            }
        })json"));
    const auto recoveryListSchema = parseSchema(R"json({
        "type":"object",
        "properties":{
            "entries":{"type":"array","items":{
                "type":"object",
                "properties":{
                    "id":{"type":"string"},
                    "name":{"type":"string"},
                    "originalPath":{"type":"string"},
                    "savedAt":{"type":"string"},
                    "editedAt":{"type":"string"},
                    "version":{"type":"string"},
                    "tracks":{"type":"integer"},
                    "clips":{"type":"integer"},
                    "sizeBytes":{"type":"number","minimum":0},
                    "legacy":{"type":"boolean"}
                },
                "required":["id","name","originalPath","savedAt","editedAt","version","tracks",
                            "clips","sizeBytes","legacy"],
                "additionalProperties":false
            }},
            "retentionDays":{"type":"integer"}
        },
        "required":["entries","retentionDays"],"additionalProperties":false
    })json");
    add("recovery.list",
        "List the unsaved work MAGDA kept from sessions that ended without saving it, the "
        "latest first; originalPath is empty for a project that was never saved, and what "
        "nobody recovers is deleted after retentionDays days",
        OperationAccess::Read, &handlers::recoveryList, emptyObjectSchema(), recoveryListSchema);
    add("recovery.recover",
        "Open kept unsaved work in place of the project: a never-saved one as an untitled "
        "project, another under its file, unsaved either way; it then leaves the list",
        OperationAccess::Write, &handlers::recoveryRecover,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "id":{"type":"string","minLength":1,"maxLength":256},
                "discardUnsavedChanges":{"type":"boolean"}
            },
            "required":["id"],"additionalProperties":false
        })json"),
        projectSchema());
    add("recovery.discard", "Delete kept unsaved work without opening it",
        OperationAccess::Control, &handlers::recoveryDiscard,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{"id":{"type":"string","minLength":1,"maxLength":256}},
            "required":["id"],"additionalProperties":false
        })json"),
        recoveryListSchema);
    add("project.exportMidi",
        "Write the arrangement's MIDI clips to a standard MIDI file at an absolute path: "
        "type 1 has one track per MAGDA track, type 0 one track for all. The project tempo "
        "and meter are written once; the range defaults to the whole song",
        OperationAccess::Control, &handlers::projectExportMidi, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "path":{"type":"string","minLength":1,"maxLength":4096},
                "type":{"type":"integer","enum":[0,1]},
                "range":{"type":"object","properties":{
                    "startBeat":{"type":"number","minimum":0,"maximum":1000000},
                    "endBeat":{"type":"number","exclusiveMinimum":0,"maximum":1000000}
                },"required":["startBeat","endBeat"],"additionalProperties":false},
                "trackIds":{"type":"array","items":{"type":"integer","minimum":0}},
                "overwritePolicy":{"type":"string","enum":["fail","replace"]}
            },
            "required":["path","overwritePolicy"],"additionalProperties":false
        })json"),
        parseSchema(R"json({
            "type":"object",
            "properties":{
                "type":{"type":"integer","enum":[0,1]},
                "trackCount":{"type":"integer","minimum":1},
                "clipCount":{"type":"integer","minimum":1},
                "startBeat":{"type":"number"},
                "endBeat":{"type":"number"}
            },
            "required":["type","trackCount","clipCount","startBeat","endBeat"],
            "additionalProperties":false
        })json"));
    add("project.exportDawProject",
        "Write the project as a .dawproject archive at an absolute path, for another DAW",
        OperationAccess::Control, &handlers::projectExportDawProject,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "path":{"type":"string","minLength":1,"maxLength":4096},
                "overwritePolicy":{"type":"string","enum":["fail","replace"]}
            },
            "required":["path","overwritePolicy"],"additionalProperties":false
        })json"),
        parseSchema(R"json({
            "type":"object",
            "properties":{"bytes":{"type":"integer","minimum":0}},
            "required":["bytes"],"additionalProperties":false
        })json"));
    add("project.importDawProject",
        "Open a .dawproject archive as a new unsaved project, in place of the open one",
        OperationAccess::Control, &handlers::projectImportDawProject,
        operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "path":{"type":"string","minLength":1,"maxLength":4096},
                "dirtyPolicy":{"type":"string","enum":["fail","discard"]}
            },
            "required":["path","dirtyPolicy"],"additionalProperties":false
        })json"),
        remoteJobSchema());

    add("batch.apply",
        "Apply up to 1024 content edits as one undo step, or none if any fails; a step may use "
        "an earlier step's id as {\"$ref\":\"N.id\"}, or an item of its list as "
        "{\"$ref\":\"N.2.id\"}",
        OperationAccess::Write, &handlers::batchApply, operationInputSchema(R"json({
            "type":"object",
            "properties":{
                "steps":{"type":"array","minItems":1,"maxItems":1024,"items":{
                    "type":"object",
                    "properties":{"method":{"type":"string"},"params":{"type":"object"}},
                    "required":["method","params"],"additionalProperties":false
                }}
            },
            "required":["steps"],"additionalProperties":false
        })json"),
        parseSchema(R"json({
            "type":"object",
            "properties":{
                "revision":{"type":"integer","minimum":0},
                "results":{"type":"array","items":{
                    "type":"object",
                    "properties":{
                        "id":{"anyOf":[{"type":"integer"},{"type":"string"}]},
                        "ids":{"type":"array","items":{"anyOf":[{"type":"integer"},{"type":"string"}]}}
                    },
                    "additionalProperties":false
                }}
            },
            "required":["revision","results"],"additionalProperties":false
        })json"));
    {
        juce::Array<juce::var> methods;
        for (const auto& name : batchStepOperations())
            methods.add(name);
        operations_.back()
            .inputSchema["properties"]["steps"]["items"]["properties"]["method"]
            .getDynamicObject()
            ->setProperty("enum", methods);
    }

    // -----------------------------------------------------------------------
    // Subscriptions (#1857)
    //
    // Declared here and executed by the transport. Subscribing is per-connection
    // state and the dispatcher has no connections, but the contract — names,
    // schemas, what a snapshot looks like — has to be one thing or the WebSocket
    // and MCP adapters will grow two. `system.describe` therefore lists these
    // like any other operation, marked so a client can tell that reaching them
    // needs a transport that can push.
    // -----------------------------------------------------------------------

    auto addTransportScoped = [this](const char* name, const char* summary, juce::var input,
                                     juce::var output) {
        input = input.clone();
        applyRequestLimits(input);
        // `read`, like any other read: subscribing pushes the same projections
        // the read operations return, so it cannot need less.
        operations_.push_back({juce::String(name), juce::String(summary), OperationAccess::Read,
                               Scope::Read, std::move(input), std::move(output), nullptr, true});
    };

    addTransportScoped(
        "subscriptions.subscribe",
        "Start receiving change events for the given topics, with an initial snapshot",
        subscribeInputSchema(), subscriptionResultSchema(true));
    addTransportScoped("subscriptions.unsubscribe",
                       "Stop receiving change events; no topics means every topic",
                       topicSelectionSchema(), subscriptionResultSchema(false));
    addTransportScoped("subscriptions.list", "List the topics this connection is subscribed to",
                       emptyObjectSchema(), subscriptionResultSchema(false));
    addTransportScoped("subscriptions.resync",
                       "Re-send a complete snapshot for the subscribed topics",
                       topicSelectionSchema(), subscriptionResultSchema(true));

    // -----------------------------------------------------------------------
    // Permission policy (#1860)
    //
    // One table rather than an argument on forty multi-line `add` calls,
    // because the thing a reviewer needs to check is not "does this operation
    // declare a scope" but "is the *whole* division of the API into scopes the
    // one we meant" — and that is a question you can only answer by reading the
    // policy contiguously. `docs/remote-api-permissions.md` mirrors this list,
    // and the conformance test compares the two.
    //
    // Reads are absent by design: `read` is the descriptor default and every
    // client has it, so listing fifteen operations to say "yes, readable" would
    // bury the fifteen decisions that actually matter. Writes are never absent —
    // one that is keeps the `read` default, which the check below turns into a
    // startup failure rather than a client discovering it can edit.
    // -----------------------------------------------------------------------
    struct ScopePolicy {
        const char* operation;
        Scope scope;
    };
    static constexpr ScopePolicy kWriteScopes[] = {
        // Project content. Selection is here rather than in a scope of its own:
        // it changes what the user is looking at and what their next keystroke
        // acts on, which is not something a read-only client should reach.
        {"project.setTempo", Scope::Edit},
        {"project.setTimeSignature", Scope::Edit},
        {"project.setLoopRange", Scope::Edit},
        {"project.new", Scope::Edit},
        {"recovery.recover", Scope::Edit},
        {"recovery.discard", Scope::Edit},
        {"project.close", Scope::Edit},
        {"project.open", Scope::Edit},
        {"project.save", Scope::Edit},
        {"project.saveAs", Scope::Edit},
        {"engine.renderRange", Scope::Edit},
        {"tracks.freeze", Scope::Edit},
        {"tracks.unfreeze", Scope::Edit},
        {"engine.masterCapture.start", Scope::Edit},
        {"engine.masterCapture.stop", Scope::Edit},
        {"capture.recentMaster", Scope::Edit},
        {"chordTrack.ensure", Scope::Edit},
        {"chordTrack.replaceProgression", Scope::Edit},
        {"chordTrack.extract", Scope::Edit},
        {"chordTrack.sendToTrack", Scope::Edit},
        {"tracks.create", Scope::Edit},
        {"tracks.createFromPreset", Scope::Edit},
        {"tracks.applyPreset", Scope::Edit},
        {"tracks.update", Scope::Edit},
        {"tracks.delete", Scope::Edit},
        {"tracks.group", Scope::Edit},
        {"tracks.move", Scope::Edit},
        {"routing.set", Scope::Edit},
        {"sends.create", Scope::Edit},
        {"sends.update", Scope::Edit},
        {"sends.remove", Scope::Edit},
        {"sidechains.set", Scope::Edit},
        {"clips.createMidi", Scope::Edit},
        {"clips.loadSample", Scope::Edit},
        {"clips.updateAudio", Scope::Edit},
        {"clips.setCrossfade", Scope::Edit},
        {"clips.split", Scope::Edit},
        {"clips.join", Scope::Edit},
        {"clips.addMidiNote", Scope::Edit},
        {"clips.addMidiEvents", Scope::Edit},
        {"clips.updateMidiEvents", Scope::Edit},
        {"clips.replaceMidiEvents", Scope::Edit},
        {"clips.deleteMidiEvents", Scope::Edit},
        {"clips.delete", Scope::Edit},
        {"clips.move", Scope::Edit},
        {"clips.resize", Scope::Edit},
        {"clips.duplicate", Scope::Edit},
        {"clips.update", Scope::Edit},
        {"clips.transpose", Scope::Edit},
        {"clips.quantize", Scope::Edit},
        {"clips.sliceNotes", Scope::Edit},
        {"grooves.upsert", Scope::Edit},
        // Focused-macro writes edit device state; cycling focus changes what
        // the user is looking at, the same reasoning as selection.set.
        {"focused.setMacro", Scope::Edit},
        {"focused.cycleDevice", Scope::Edit},
        {"racks.create", Scope::Edit},
        {"racks.remove", Scope::Edit},
        {"racks.setBypassed", Scope::Edit},
        {"racks.update", Scope::Edit},
        {"chains.create", Scope::Edit},
        {"chains.remove", Scope::Edit},
        {"chains.update", Scope::Edit},
        {"devices.add", Scope::Edit},
        {"devices.applyPreset", Scope::Edit},
        {"devices.replace", Scope::Edit},
        {"pads.create", Scope::Edit},
        {"pads.setDevice", Scope::Edit},
        {"pads.setSample", Scope::Edit},
        {"pads.clear", Scope::Edit},
        {"pads.swap", Scope::Edit},
        {"pads.update", Scope::Edit},
        {"devices.remove", Scope::Edit},
        {"devices.move", Scope::Edit},
        {"devices.setBypassed", Scope::Edit},
        {"devices.setInsert", Scope::Edit},
        {"devices.setParameter", Scope::Edit},
        {"devices.setParameters", Scope::Edit},
        {"devices.setParameterConfig", Scope::Edit},
        {"mods.create", Scope::Edit},
        {"mods.update", Scope::Edit},
        {"mods.remove", Scope::Edit},
        {"mods.link", Scope::Edit},
        {"mods.unlink", Scope::Edit},
        {"macros.setValue", Scope::Edit},
        {"macros.link", Scope::Edit},
        {"macros.unlink", Scope::Edit},
        {"macros.rename", Scope::Edit},
        // Opening a plugin editor changes no project content, but it takes
        // over part of the user's screen — an edit-grade intrusion, not
        // something a read-only client should reach.
        {"devices.openEditor", Scope::Edit},
        {"selection.set", Scope::Edit},
        {"automation.createLane", Scope::Edit},
        {"automation.addPoint", Scope::Edit},
        {"automation.setPoints", Scope::Edit},
        {"automation.clearLane", Scope::Edit},
        {"automation.deleteLane", Scope::Edit},
        {"automation.createClip", Scope::Edit},
        {"automation.deleteClip", Scope::Edit},
        {"automation.moveClip", Scope::Edit},
        {"automation.resizeClip", Scope::Edit},
        {"automation.duplicateClip", Scope::Edit},
        {"automation.updateClip", Scope::Edit},
        {"session.createScene", Scope::Edit},
        {"session.updateScene", Scope::Edit},
        {"session.moveScene", Scope::Edit},
        {"session.duplicateScene", Scope::Edit},
        {"session.deleteScene", Scope::Edit},
        {"session.updateClipSettings", Scope::Edit},
        {"history.undo", Scope::Edit},
        {"history.redo", Scope::Edit},

        // The timeline. Separable from editing because a remote that only
        // starts and stops playback is a thing people actually want, and it
        // must not also be able to delete a track.
        {"transport.play", Scope::Transport},
        {"transport.stop", Scope::Transport},
        {"transport.setRecording", Scope::Transport},
        {"transport.setLoopEnabled", Scope::Transport},
        {"transport.seek", Scope::Transport},
        {"transport.seekRelative", Scope::Transport},

        // Clip launching. Neither editing nor the timeline transport: a
        // performance controller firing scenes changes no project content and
        // does not move the playhead.
        {"session.launchClip", Scope::Session},
        {"session.stopClip", Scope::Session},
        {"session.stopTrack", Scope::Session},
        {"session.stopAll", Scope::Session},
        {"session.launchScene", Scope::Session},
        {"session.returnToArrangement", Scope::Session},
        {"session.armSlotRecording", Scope::Session},
        {"session.beginSlotRecording", Scope::Session},
        {"session.stopSlotRecording", Scope::Session},
        {"session.beginPerformanceCapture", Scope::Session},
        {"session.stopPerformanceCapture", Scope::Session},

        // Physical MIDI ports. The scope existed before any operation did
        // (#1860); these are the operations it was declared for.
        {"midi.send", Scope::HardwareMidi},
        {"midi.sendSysEx", Scope::HardwareMidi},

        // The machine rather than the project: which audio interface is open,
        // which MIDI inputs are listened to, and what the plug-in scan does.
        {"audioDevice.set", Scope::Settings},
        {"audioDevice.openControlPanel", Scope::Settings},
        {"audioDevice.setChannelName", Scope::Settings},
        {"midiPorts.setInputEnabled", Scope::Settings},
        {"midiPorts.setDefaultOutput", Scope::Settings},
        {"pluginScan.start", Scope::Settings},
        {"pluginScan.cancel", Scope::Settings},
        {"pluginScan.setOptions", Scope::Settings},
        {"models.download", Scope::Settings},
        {"models.cancel", Scope::Settings},
        {"models.remove", Scope::Settings},
        {"clients.setScopes", Scope::Permissions},
        {"clients.forget", Scope::Permissions},
        {"clients.disconnect", Scope::Permissions},
        {"clients.resolveRequest", Scope::Permissions},

        // The media library is the machine's too: what it holds and what the
        // user said about a file outlive any project.
        {"media.update", Scope::Settings},
        {"media.resetDetected", Scope::Settings},
        {"media.remove", Scope::Settings},
        {"media.indexFolder", Scope::Settings},
        {"media.cancelIndex", Scope::Settings},
        {"media.removeFolder", Scope::Settings},
        {"media.setFavorites", Scope::Settings},

        // A reply of the AI console may rewrite the project.
        {"chat.send", Scope::Edit},
        {"chat.cancel", Scope::Edit},
        {"chat.clear", Scope::Edit},
        {"ai.updateSettings", Scope::Settings},
        {"ai.setEmbeddedModelLoaded", Scope::Settings},
        {"ai.testProvider", Scope::Settings},
        {"ai.probeLocalServer", Scope::Settings},

        // A controller and what its profile binds are the computer's; a learned
        // binding is saved with the project.
        {"controllers.add", Scope::Settings},
        {"controllers.update", Scope::Settings},
        {"controllers.remove", Scope::Settings},
        {"controllers.importProfile", Scope::Settings},
        {"controllerScripts.activate", Scope::Settings},
        {"controllerScripts.deactivate", Scope::Settings},
        {"controllerScripts.reload", Scope::Settings},
        {"controllerScripts.setPorts", Scope::Settings},
        {"controllerScripts.import", Scope::Settings},
        {"controllerScripts.setFactoryEnabled", Scope::Settings},
        {"controllerScripts.remove", Scope::Settings},
        {"bindings.remove", Scope::Edit},
        {"bindings.update", Scope::Edit},
        {"bindings.clear", Scope::Edit},
        {"midiLearn.begin", Scope::Edit},
        {"midiLearn.cancel", Scope::Edit},

        // How a recording is made is the transport's; the named places of a song
        // are project content.
        {"metronome.set", Scope::Transport},
        {"punch.set", Scope::Transport},
        {"punch.clear", Scope::Transport},
        {"markers.create", Scope::Edit},
        {"markers.update", Scope::Edit},
        {"markers.remove", Scope::Edit},

        // The preset library is the user's, not the project's, but saving into it is
        // still a change a read-only client must not make.
        {"trackPresets.save", Scope::Edit},
        {"trackPresets.rename", Scope::Edit},
        {"trackPresets.remove", Scope::Edit},
        {"devicePresets.save", Scope::Edit},
        {"devicePresets.rename", Scope::Edit},
        {"devicePresets.remove", Scope::Edit},
        {"tracks.duplicate", Scope::Edit},
        // A note that is heard and never recorded is the transport's kind of control.
        {"tracks.auditionNote", Scope::Transport},
        {"range.insertTime", Scope::Edit},
        {"range.removeTime", Scope::Edit},
        {"range.clear", Scope::Edit},
        {"range.duplicate", Scope::Edit},
        {"range.split", Scope::Edit},
        {"clips.render", Scope::Edit},
        {"clips.flatten", Scope::Edit},
        {"project.updateSettings", Scope::Edit},
        {"project.exportMidi", Scope::Edit},
        {"project.exportDawProject", Scope::Edit},
        {"project.importDawProject", Scope::Edit},
        {"batch.apply", Scope::Edit},
    };

    for (const auto& [name, scope] : kWriteScopes) {
        const auto found =
            std::ranges::find(operations_, juce::String(name), &OperationDescriptor::name);
        // A policy entry naming an operation that does not exist is a rename
        // that updated one side. Silently ignoring it would leave the renamed
        // operation on the `read` default, which the check below catches — but
        // this says which end is wrong.
        if (found == operations_.end()) {
            jassertfalse;
            juce::Logger::writeToLog(juce::String("Remote API scope policy names an unknown "
                                                  "operation: ") +
                                     name);
            continue;
        }
        found->requiredScope = scope;
    }

    // A declared operation with no implementation is a startup failure, not a
    // runtime surprise. Before handlers lived on the descriptor there was
    // nothing to catch it, and the registry advertised 36 operations that
    // `system.describe` would happily list and no transport could execute. A
    // transport-scoped operation is the one legitimate exception: its
    // implementation lives in the adapter, so there is nothing to point at here.
    //
    // The scope check beside it is the same kind of guarantee for the same kind
    // of mistake: a write that never reached the policy table above would be
    // callable by every read-only client, and nothing else in the system would
    // notice.
    for (const auto& operation : operations_) {
        jassert(operation.transportScoped == (operation.handler == nullptr));
        if (!operation.transportScoped && operation.handler == nullptr)
            juce::Logger::writeToLog("Remote API operation has no handler: " + operation.name);

        // Project writes may never ride the read grant. A control operation can:
        // `jobs.cancel` first requires ownership and then dynamically requires
        // the scope captured by the job it addresses.
        const bool writeNeedsMoreThanRead =
            operation.access != OperationAccess::Write || operation.requiredScope != Scope::Read;
        jassert(writeNeedsMoreThanRead);
        if (!writeNeedsMoreThanRead)
            juce::Logger::writeToLog("Remote API write operation has no scope: " + operation.name);
    }
}

const OperationRegistry& OperationRegistry::instance() {
    static const OperationRegistry registry;
    return registry;
}

const std::vector<OperationDescriptor>& OperationRegistry::operations() const {
    return operations_;
}

const OperationDescriptor* OperationRegistry::find(const juce::String& name) const {
    const auto found = std::ranges::find(operations_, name, &OperationDescriptor::name);
    return found == operations_.end() ? nullptr : &*found;
}

juce::var OperationRegistry::describe() const {
    auto* result = new juce::DynamicObject();
    result->setProperty("apiVersion", juce::String(API_VERSION.data(), API_VERSION.size()));
    juce::Array<juce::var> operations;
    for (const auto& operation : operations_) {
        auto* object = new juce::DynamicObject();
        object->setProperty("name", operation.name);
        object->setProperty("summary", operation.summary);
        object->setProperty("access", operation.access == OperationAccess::Read ? "read" : "write");
        // The scope a caller needs, so a client can tell "I may not do this"
        // apart from "this does not exist" before it tries, and can present the
        // user with what to grant rather than with a refusal.
        object->setProperty("requiredScope", scopeName(operation.requiredScope));
        object->setProperty("inputSchema", operation.inputSchema.clone());
        object->setProperty("outputSchema", operation.outputSchema.clone());
        // Always present rather than only when true: a client deciding whether
        // it can call something should read a field, not infer one from silence.
        object->setProperty("transportScoped", operation.transportScoped);
        operations.add(object);
    }
    result->setProperty("operations", operations);
    return result;
}

}  // namespace magda::remote

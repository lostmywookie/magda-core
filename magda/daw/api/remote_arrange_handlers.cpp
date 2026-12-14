// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "../core/AutomationCommands.hpp"
#include "../core/ClipCommands.hpp"
#include "../core/ClipInfo.hpp"
#include "../core/ClipManager.hpp"
#include "../core/DeviceInfo.hpp"
#include "../core/PresetManager.hpp"
#include "../core/TempoAutomationCommands.hpp"
#include "../core/TempoMap.hpp"
#include "../core/TrackCommands.hpp"
#include "../core/TrackInfo.hpp"
#include "../core/TrackManager.hpp"
#include "../engine/PluginService.hpp"
#include "../project/ProjectInfo.hpp"
#include "clip_api.hpp"
#include "device_api.hpp"
#include "magda_api.hpp"
#include "project_api.hpp"
#include "remote_handler_fields.hpp"
#include "remote_handlers.hpp"
#include "timeline_api.hpp"
#include "track_api.hpp"
#include "undo_api.hpp"

/**
 * @file
 * @brief What the window's Edit, Track and File menus do besides editing one clip or one
 *        track property: saving presets, duplicating a track, auditioning a note, editing a
 *        stretch of time on several tracks at once, and the project's own settings.
 *
 * Every edit runs the command the window's menu runs, so a remote edit and the same edit
 * made by hand undo the same way. Saving a preset writes the user's library, not the
 * project, and the project settings are not in the undo history in the window either:
 * those are control operations.
 */

namespace magda::remote::handlers {

namespace {

template <typename Command, typename Projection, typename... Args>
auto runAndRead(MagdaApi& api, Projection project, Args&&... args) {
    auto command = std::make_unique<Command>(std::forward<Args>(args)...);
    auto* raw = command.get();
    api.undo().executeCommand(std::move(command));
    return project(*raw);
}

template <typename Command, typename... Args> void run(MagdaApi& api, Args&&... args) {
    api.undo().executeCommand(std::make_unique<Command>(std::forward<Args>(args)...));
}

// ---------------------------------------------------------------------------
// Presets
// ---------------------------------------------------------------------------

/**
 * A preset's name is its place in the library: folders divided by "/", each part a file
 * name. A part the file system would rewrite is refused rather than saved under another
 * name than the one asked for.
 */
std::optional<juce::String> presetName(const juce::var& input, Error& error) {
    const auto name = input["name"].toString().trim();
    juce::StringArray parts;
    parts.addTokens(name, "/", {});
    for (const auto& part : parts) {
        if (part.trim().isEmpty() || part != part.trim() ||
            juce::File::createLegalFileName(part) != part || part == "." || part == "..") {
            error = {ErrorCode::ValidationFailed,
                     "a preset name is file names divided by \"/\"; this one holds a part a "
                     "file cannot be named",
                     {}};
            return std::nullopt;
        }
    }
    if (parts.isEmpty()) {
        error = {ErrorCode::ValidationFailed, "the preset needs a name", {}};
        return std::nullopt;
    }
    return parts.joinIntoString("/");
}

template <typename Metadata> juce::String relativeName(const Metadata& preset) {
    return preset.category.isEmpty() ? preset.name : preset.category + "/" + preset.name;
}

juce::var trackPresetJson(const PresetManager::TrackPresetMetadata& preset) {
    auto* item = new juce::DynamicObject();
    item->setProperty("id", preset.id);
    item->setProperty("name", preset.name);
    item->setProperty("category", preset.category);
    return item;
}

juce::var trackPresetsJson() {
    std::vector<juce::var> items;
    for (const auto& preset : PresetManager::getInstance().getTrackPresetMetadata())
        items.push_back(trackPresetJson(preset));
    return toJsonArray(items);
}

std::optional<PresetManager::TrackPresetMetadata> findTrackPreset(const juce::String& id) {
    const auto all = PresetManager::getInstance().getTrackPresetMetadata();
    const auto found = std::ranges::find(all, id, &PresetManager::TrackPresetMetadata::id);
    return found == all.end() ? std::nullopt : std::optional(*found);
}

std::optional<PresetManager::TrackPresetMetadata> findTrackPresetNamed(const juce::String& name) {
    for (const auto& preset : PresetManager::getInstance().getTrackPresetMetadata())
        if (relativeName(preset) == name)
            return preset;
    return std::nullopt;
}

juce::var devicePresetsJson(MagdaApi& api, const ChainNodePath& path) {
    std::vector<juce::var> items;
    for (const auto& preset : api.devices().getDevicePresets(path))
        items.push_back(toJson(makeDevicePresetDto(preset)));
    return toJsonArray(items);
}

/// A preset MAGDA saved for the device at @p path; the plug-in's own files are not ours.
std::optional<DevicePresetEntry> findSavedDevicePreset(MagdaApi& api, const ChainNodePath& path,
                                                       const juce::String& id, Error& error) {
    const auto all = api.devices().getDevicePresets(path);
    const auto found = std::ranges::find(all, id, &DevicePresetEntry::id);
    if (found == all.end()) {
        error = {ErrorCode::NotFound, "preset is not available for this device", {}};
        return std::nullopt;
    }
    if (found->source != "magda") {
        error = {ErrorCode::Conflict,
                 "only a preset saved in MAGDA can be changed; this one is the plug-in's file",
                 {}};
        return std::nullopt;
    }
    return *found;
}

struct DeviceAtPath {
    ChainNodePath path;
    const DeviceInfo* device = nullptr;
};

std::optional<DeviceAtPath> deviceAt(MagdaApi& api, const juce::var& input, Error& error) {
    const auto path = toChainNodePath(devicePathFromJson(input["devicePath"]));
    if (!path) {
        error = {ErrorCode::ValidationFailed, "devicePath does not resolve", {}};
        return std::nullopt;
    }
    const auto* device = api.devices().getDevice(*path);
    if (device == nullptr) {
        error = {ErrorCode::NotFound, "no device at devicePath", {}};
        return std::nullopt;
    }
    return DeviceAtPath{*path, device};
}

// ---------------------------------------------------------------------------
// A stretch of time on several tracks
// ---------------------------------------------------------------------------

struct RangeTracks {
    /// Empty means every track, which is also when the markers and the tempo move along.
    std::vector<TrackId> ids;

    bool all() const {
        return ids.empty();
    }
};

std::optional<RangeTracks> rangeTracks(MagdaApi& api, const juce::var& input, Error& error) {
    RangeTracks tracks;
    if (const auto* ids = input["trackIds"].getArray()) {
        for (const auto& value : *ids) {
            const auto id = static_cast<TrackId>(static_cast<int>(value));
            if (api.tracks().getTrack(id) == nullptr) {
                error = {ErrorCode::NotFound, "track " + juce::String(id) + " not found", {}};
                return std::nullopt;
            }
            if (std::ranges::find(tracks.ids, id) == tracks.ids.end())
                tracks.ids.push_back(id);
        }
    }
    return tracks;
}

double bpmAt(MagdaApi& api, double beat) {
    if (const auto* tempo = api.project().tempoMap())
        return tempo->bpmAt(beat);
    const auto bpm = api.project().getCurrentProjectInfo().tempo;
    return bpm > 0.0 ? bpm : 120.0;
}

double secondsAt(MagdaApi& api, double beat) {
    if (const auto* tempo = api.project().tempoMap())
        return tempo->beatToTime(beat);
    return beat * 60.0 / bpmAt(api, beat);
}

/// The markers and the tempo curve belong to no track: they follow an edit of every track.
void rippleTheRest(MagdaApi& api, TimeRipple ripple, double startBeat, double endBeat) {
    api.timeline().rippleMarkers(ripple, startBeat, endBeat);
    const auto mode = ripple == TimeRipple::Insert   ? RippleTempoAutomationCommand::Mode::Insert
                      : ripple == TimeRipple::Delete ? RippleTempoAutomationCommand::Mode::Delete
                                                     : RippleTempoAutomationCommand::Mode::Duplicate;
    run<RippleTempoAutomationCommand>(api, mode, startBeat, endBeat);
}

juce::var rangeResult(const RangeTracks& tracks, double startBeat, double endBeat) {
    auto* result = new juce::DynamicObject();
    juce::Array<juce::var> ids;
    for (const auto id : tracks.ids)
        ids.add(id);
    result->setProperty("trackIds", ids);
    result->setProperty("allTracks", tracks.all());
    result->setProperty("startBeat", startBeat);
    result->setProperty("endBeat", endBeat);
    return result;
}

struct BeatSpan {
    double start = 0.0;
    double end = 0.0;
};

std::optional<BeatSpan> beatSpan(const juce::var& input, Error& error) {
    const BeatSpan span{readDouble(input, "startBeat"), readDouble(input, "endBeat")};
    if (!std::isfinite(span.start) || !std::isfinite(span.end) || span.end <= span.start) {
        error = {ErrorCode::ValidationFailed, "endBeat must be after startBeat", {}};
        return std::nullopt;
    }
    return span;
}

// ---------------------------------------------------------------------------
// Project settings
// ---------------------------------------------------------------------------

constexpr std::array<int, 3> kBitDepths = {16, 24, 32};

juce::var settingsJson(const ProjectInfo& info) {
    auto* object = new juce::DynamicObject();
    object->setProperty("timelineLengthBars", info.timelineLengthBars);
    object->setProperty("sampleRate", info.sampleRate);
    object->setProperty("renderBitDepth", info.renderBitDepth);
    object->setProperty("bounceBitDepth", info.bounceBitDepth);
    object->setProperty("keyRoot", info.keyRoot);
    object->setProperty("keyQuality", info.keyQuality == 1 ? "minor" : "major");
    auto* metadata = new juce::DynamicObject();
    for (const auto& field : kProjectMetadataFields)
        metadata->setProperty(field.key, info.metadata.*field.member);
    object->setProperty("metadata", metadata);
    return object;
}

}  // namespace

// ===========================================================================
// Saved presets: tracks
// ===========================================================================

HandlerResult trackPresetsSave(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto trackId = static_cast<TrackId>(readInt(input, "trackId"));
    if (api.tracks().getTrack(trackId) == nullptr)
        return notFound("track", trackId);
    Error error;
    const auto name = presetName(input, error);
    if (!name)
        return HandlerResult::fail(std::move(error));
    if (findTrackPresetNamed(*name) && input["overwritePolicy"].toString() != "replace")
        return HandlerResult::fail(ErrorCode::Conflict, "a track preset of that name exists");

    // A hosted plug-in keeps its state to itself until asked; a preset without it would
    // load the plug-in as it was when the project was opened.
    PluginService::getInstance().captureAllPluginStates();
    const auto* track = api.tracks().getTrack(trackId);
    if (track == nullptr)
        return notFound("track", trackId);
    if (!PresetManager::getInstance().saveChainPreset(*track, *name))
        // PresetManager's own message names the file on disk; it stays off the wire.
        return HandlerResult::fail(ErrorCode::InternalError, "the track preset was not saved");

    const auto saved = findTrackPresetNamed(*name);
    if (!saved)
        return HandlerResult::fail(ErrorCode::InternalError, "the saved preset is not listed");
    return HandlerResult::ok(trackPresetJson(*saved));
}

HandlerResult trackPresetsRename(MagdaApi&, const juce::var& input, const RequestContext&) {
    const auto preset = findTrackPreset(input["presetId"].toString());
    if (!preset)
        return HandlerResult::fail(ErrorCode::NotFound, "track preset not found");
    Error error;
    const auto name = presetName(input, error);
    if (!name)
        return HandlerResult::fail(std::move(error));
    if (relativeName(*preset) == *name)
        return HandlerResult::unchanged(trackPresetJson(*preset));
    if (findTrackPresetNamed(*name))
        return HandlerResult::fail(ErrorCode::Conflict, "a track preset of that name exists");
    if (!PresetManager::getInstance().renameChainPreset(relativeName(*preset), *name))
        return HandlerResult::fail(ErrorCode::InternalError, "the track preset was not renamed");

    const auto renamed = findTrackPresetNamed(*name);
    if (!renamed)
        return HandlerResult::fail(ErrorCode::InternalError, "the renamed preset is not listed");
    return HandlerResult::ok(trackPresetJson(*renamed));
}

HandlerResult trackPresetsRemove(MagdaApi&, const juce::var& input, const RequestContext&) {
    const auto preset = findTrackPreset(input["presetId"].toString());
    if (!preset)
        return HandlerResult::fail(ErrorCode::NotFound, "track preset not found");
    if (!PresetManager::getInstance().deleteChainPreset(relativeName(*preset)))
        return HandlerResult::fail(ErrorCode::InternalError, "the track preset was not removed");
    return HandlerResult::ok(trackPresetsJson());
}

// ===========================================================================
// Saved presets: devices
// ===========================================================================

HandlerResult devicePresetsSave(MagdaApi& api, const juce::var& input, const RequestContext&) {
    Error error;
    const auto target = deviceAt(api, input, error);
    if (!target)
        return HandlerResult::fail(std::move(error));
    const auto name = presetName(input, error);
    if (!name)
        return HandlerResult::fail(std::move(error));

    const auto named = [&]() -> std::optional<DevicePresetEntry> {
        for (const auto& preset : api.devices().getDevicePresets(target->path))
            if (preset.source == "magda" && relativeName(preset) == *name)
                return preset;
        return std::nullopt;
    };
    if (named() && input["overwritePolicy"].toString() != "replace")
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "a preset of that name exists for this device");

    PluginService::getInstance().capturePluginStateAt(target->path);
    // The capture writes the live model, which the facade's pointer may no longer be.
    const auto* device = api.devices().getDevice(target->path);
    if (device == nullptr)
        return HandlerResult::fail(ErrorCode::NotFound, "no device at devicePath");
    if (!PresetManager::getInstance().saveDevicePreset(*device, *name))
        return HandlerResult::fail(ErrorCode::InternalError, "the device preset was not saved");
    auto& tracks = TrackManager::getInstance();
    if (auto* live = tracks.getDeviceInChainByPath(target->path)) {
        live->presetName = *name;
        tracks.notifyDevicePropertyChanged(target->path);
    }

    const auto saved = named();
    if (!saved)
        return HandlerResult::fail(ErrorCode::InternalError, "the saved preset is not listed");
    return HandlerResult::ok(toJson(makeDevicePresetDto(*saved)));
}

HandlerResult devicePresetsRename(MagdaApi& api, const juce::var& input, const RequestContext&) {
    Error error;
    const auto target = deviceAt(api, input, error);
    if (!target)
        return HandlerResult::fail(std::move(error));
    const auto preset =
        findSavedDevicePreset(api, target->path, input["presetId"].toString(), error);
    if (!preset)
        return HandlerResult::fail(std::move(error));
    const auto name = presetName(input, error);
    if (!name)
        return HandlerResult::fail(std::move(error));
    if (relativeName(*preset) == *name)
        return HandlerResult::unchanged(toJson(makeDevicePresetDto(*preset)));

    const auto named = [&]() -> std::optional<DevicePresetEntry> {
        for (const auto& other : api.devices().getDevicePresets(target->path))
            if (other.source == "magda" && relativeName(other) == *name)
                return other;
        return std::nullopt;
    };
    if (named())
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "a preset of that name exists for this device");
    if (!PresetManager::getInstance().renameDevicePreset(target->device->name,
                                                         relativeName(*preset), *name))
        return HandlerResult::fail(ErrorCode::InternalError, "the device preset was not renamed");
    const auto renamed = named();
    if (!renamed)
        return HandlerResult::fail(ErrorCode::InternalError, "the renamed preset is not listed");
    return HandlerResult::ok(toJson(makeDevicePresetDto(*renamed)));
}

HandlerResult devicePresetsRemove(MagdaApi& api, const juce::var& input, const RequestContext&) {
    Error error;
    const auto target = deviceAt(api, input, error);
    if (!target)
        return HandlerResult::fail(std::move(error));
    const auto preset =
        findSavedDevicePreset(api, target->path, input["presetId"].toString(), error);
    if (!preset)
        return HandlerResult::fail(std::move(error));
    if (!PresetManager::getInstance().deleteDevicePreset(target->device->name,
                                                         relativeName(*preset)))
        return HandlerResult::fail(ErrorCode::InternalError, "the device preset was not removed");
    return HandlerResult::ok(devicePresetsJson(api, target->path));
}

// ===========================================================================
// Tracks: a copy, and a note played into one
// ===========================================================================

HandlerResult tracksDuplicate(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto trackId = static_cast<TrackId>(readInt(input, "trackId"));
    if (api.tracks().getTrack(trackId) == nullptr)
        return notFound("track", trackId);

    const auto id = runAndRead<DuplicateTrackCommand>(
        api, [](const DuplicateTrackCommand& command) { return command.getDuplicatedTrackId(); },
        trackId, readBool(input, "content", true), readBool(input, "devices", true));
    if (id == INVALID_TRACK_ID)
        return HandlerResult::fail(ErrorCode::Conflict, "this track cannot be duplicated");
    const auto* copy = api.tracks().getTrack(id);
    if (copy == nullptr)
        return HandlerResult::fail(ErrorCode::InternalError, "the duplicate is unavailable");
    return HandlerResult::ok(toJson(makeTrackDto(*copy)));
}

HandlerResult tracksAuditionNote(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto trackId = static_cast<TrackId>(readInt(input, "trackId"));
    if (api.tracks().getTrack(trackId) == nullptr)
        return notFound("track", trackId);
    const auto note = readInt(input, "note");
    const auto velocity = readInt(input, "velocity", 100);
    const auto gate = input.getProperty("gate", "oneShot").toString();

    // The way the piano roll and a drum pad play a note: straight into the track's
    // instrument, whatever the track is monitoring, and into no recording.
    auto& tracks = TrackManager::getInstance();
    if (gate != "off")
        tracks.previewNote(trackId, note, velocity, true);
    if (gate == "off") {
        tracks.previewNote(trackId, note, 0, false);
    } else if (gate == "oneShot") {
        // Through the singleton, not `api`: the note must end even if this facade does not
        // live that long.
        juce::Timer::callAfterDelay(readInt(input, "durationMs", 250), [trackId, note] {
            TrackManager::getInstance().previewNote(trackId, note, 0, false);
        });
    }

    auto* result = new juce::DynamicObject();
    result->setProperty("trackId", trackId);
    result->setProperty("note", note);
    result->setProperty("gate", gate);
    return HandlerResult::unchanged(result);
}

// ===========================================================================
// A stretch of time on several tracks
// ===========================================================================

HandlerResult rangeInsertTime(MagdaApi& api, const juce::var& input, const RequestContext&) {
    Error error;
    const auto tracks = rangeTracks(api, input, error);
    if (!tracks)
        return HandlerResult::fail(std::move(error));
    const auto at = readDouble(input, "atBeat");
    const auto length = readDouble(input, "lengthBeats");

    run<InsertTimeCommand>(api, at, length, tracks->ids, bpmAt(api, at));
    auto automation = std::make_unique<InsertTimeAutomationCommand>(at, length, tracks->ids);
    if (automation->canShiftPoints())
        api.undo().executeCommand(std::move(automation));
    if (tracks->all())
        rippleTheRest(api, TimeRipple::Insert, at, at + length);
    return HandlerResult::ok(rangeResult(*tracks, at, at + length));
}

HandlerResult rangeRemoveTime(MagdaApi& api, const juce::var& input, const RequestContext&) {
    Error error;
    const auto tracks = rangeTracks(api, input, error);
    const auto span = beatSpan(input, error);
    if (!tracks || !span)
        return HandlerResult::fail(std::move(error));

    run<RippleDeleteRangeCommand>(api, span->start, span->end, tracks->ids,
                                  bpmAt(api, span->start));
    if (tracks->all())
        rippleTheRest(api, TimeRipple::Delete, span->start, span->end);
    return HandlerResult::ok(rangeResult(*tracks, span->start, span->start));
}

HandlerResult rangeClear(MagdaApi& api, const juce::var& input, const RequestContext&) {
    Error error;
    const auto tracks = rangeTracks(api, input, error);
    const auto span = beatSpan(input, error);
    if (!tracks || !span)
        return HandlerResult::fail(std::move(error));

    run<DeleteTimeSelectionCommand>(api, secondsAt(api, span->start), secondsAt(api, span->end),
                                    tracks->ids, bpmAt(api, span->start));
    return HandlerResult::ok(rangeResult(*tracks, span->start, span->end));
}

HandlerResult rangeDuplicate(MagdaApi& api, const juce::var& input, const RequestContext&) {
    Error error;
    const auto tracks = rangeTracks(api, input, error);
    const auto span = beatSpan(input, error);
    if (!tracks || !span)
        return HandlerResult::fail(std::move(error));
    const auto length = span->end - span->start;
    const auto bpm = bpmAt(api, span->start);

    // As Duplicate Time Range does it: the range goes to the application's clip clipboard,
    // a gap of its length opens after it, and the copy is pasted into the gap.
    auto& clips = ClipManager::getInstance();
    clips.copyBeatRangeToClipboard(span->start, span->end, tracks->ids, bpm);
    const bool hasClips = clips.hasClipsInClipboard();
    auto copyAutomation = std::make_unique<DuplicateAutomationTimeSelectionCommand>(
        span->start, span->end, tracks->ids, span->end);
    const bool hasAutomation = copyAutomation->canDuplicatePoints();

    run<InsertTimeCommand>(api, span->end, length, tracks->ids, bpm);
    auto shiftAutomation = std::make_unique<InsertTimeAutomationCommand>(span->end, length,
                                                                          tracks->ids);
    if (shiftAutomation->canShiftPoints())
        api.undo().executeCommand(std::move(shiftAutomation));
    if (hasClips)
        run<PasteClipCommand>(api, BeatPosition{span->end});
    if (hasAutomation)
        api.undo().executeCommand(std::move(copyAutomation));
    if (tracks->all())
        rippleTheRest(api, TimeRipple::Duplicate, span->start, span->end);
    return HandlerResult::ok(rangeResult(*tracks, span->end, span->end + length));
}

HandlerResult rangeSplit(MagdaApi& api, const juce::var& input, const RequestContext&) {
    Error error;
    const auto tracks = rangeTracks(api, input, error);
    if (!tracks)
        return HandlerResult::fail(std::move(error));
    std::vector<double> beats;
    for (const auto& beat : *input["beats"].getArray())
        beats.push_back(static_cast<double>(beat));
    std::ranges::sort(beats);
    beats.erase(std::unique(beats.begin(), beats.end()), beats.end());

    // Right to left, so a cut never moves the place of one still to make.
    for (auto beat = beats.rbegin(); beat != beats.rend(); ++beat)
        run<SplitClipsAtBeatCommand>(api, *beat, tracks->ids, bpmAt(api, *beat));
    return HandlerResult::ok(rangeResult(*tracks, beats.front(), beats.back()));
}

// ===========================================================================
// Clips
// ===========================================================================

HandlerResult clipsFlatten(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto clipId = static_cast<ClipId>(readInt(input, "clipId"));
    const auto* clip = api.clips().getClip(clipId);
    if (clip == nullptr)
        return notFound("clip", clipId);
    if (!clip->isMidi())
        return HandlerResult::fail(ErrorCode::Conflict, "only a MIDI clip flattens");

    run<FlattenMidiClipCommand>(api, clipId);
    const auto* flat = api.clips().getClip(clipId);
    if (flat == nullptr)
        return notFound("clip", clipId);
    return HandlerResult::ok(toJson(makeClipDto(*flat, api.project().tempoMap())));
}

// ===========================================================================
// The project's own settings
// ===========================================================================

HandlerResult projectGetSettings(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(settingsJson(api.project().getCurrentProjectInfo()));
}

HandlerResult projectUpdateSettings(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& project = api.project();
    if (!project.hasOpenProject())
        return HandlerResult::fail(ErrorCode::Conflict, "no project is open");

    const auto before = project.getCurrentProjectInfo();
    auto wanted = before;
    wanted.timelineLengthBars = readInt(input, "timelineLengthBars", wanted.timelineLengthBars);
    wanted.sampleRate = readDouble(input, "sampleRate", wanted.sampleRate);
    wanted.renderBitDepth = readInt(input, "renderBitDepth", wanted.renderBitDepth);
    wanted.bounceBitDepth = readInt(input, "bounceBitDepth", wanted.bounceBitDepth);
    wanted.keyRoot = readInt(input, "keyRoot", wanted.keyRoot);
    if (has(input, "keyQuality"))
        wanted.keyQuality = input["keyQuality"].toString() == "minor" ? 1 : 0;
    if (const auto* metadata = input["metadata"].getDynamicObject())
        for (const auto& field : kProjectMetadataFields)
            if (metadata->hasProperty(field.key))
                wanted.metadata.*field.member = metadata->getProperty(field.key).toString();

    // The settings dialog steps the length by 16 bars, and the timeline is drawn for it.
    if (wanted.timelineLengthBars != before.timelineLengthBars &&
        (wanted.timelineLengthBars < 16 || wanted.timelineLengthBars % 16 != 0))
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "the timeline's length is a multiple of 16 bars");
    for (const auto depth : {wanted.renderBitDepth, wanted.bounceBitDepth})
        if (std::ranges::find(kBitDepths, depth) == kBitDepths.end())
            return HandlerResult::fail(ErrorCode::ValidationFailed,
                                       "a bit depth is 16, 24 or 32");

    const auto same = [&before](const ProjectInfo& info) {
        bool equal = info.timelineLengthBars == before.timelineLengthBars &&
                     info.sampleRate == before.sampleRate &&
                     info.renderBitDepth == before.renderBitDepth &&
                     info.bounceBitDepth == before.bounceBitDepth &&
                     info.keyRoot == before.keyRoot && info.keyQuality == before.keyQuality;
        for (const auto& field : kProjectMetadataFields)
            equal = equal && info.metadata.*field.member == before.metadata.*field.member;
        return equal;
    };
    if (same(wanted))
        return HandlerResult::unchanged(settingsJson(before));

    const bool applied = project.editSettings([&wanted](ProjectInfo& info) {
        info.timelineLengthBars = wanted.timelineLengthBars;
        info.sampleRate = wanted.sampleRate;
        info.renderBitDepth = wanted.renderBitDepth;
        info.bounceBitDepth = wanted.bounceBitDepth;
        info.keyRoot = wanted.keyRoot;
        info.keyQuality = wanted.keyQuality;
        info.metadata = wanted.metadata;
    });
    if (!applied)
        return HandlerResult::fail(ErrorCode::InternalError, "the settings were not applied");
    if (wanted.timelineLengthBars != before.timelineLengthBars)
        api.timeline().applyTimelineLength(wanted.timelineLengthBars);
    return HandlerResult::ok(settingsJson(project.getCurrentProjectInfo()));
}

HandlerResult projectListRecent(MagdaApi& api, const juce::var&, const RequestContext&) {
    std::vector<juce::var> items;
    for (const auto& recent : api.project().recentProjects()) {
        auto* item = new juce::DynamicObject();
        item->setProperty("path", recent.path);
        item->setProperty("name", juce::File(recent.path).getFileNameWithoutExtension());
        item->setProperty("exists", recent.exists);
        items.emplace_back(item);
    }
    return HandlerResult::ok(toJsonArray(items));
}

}  // namespace magda::remote::handlers

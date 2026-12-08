// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Header-only test double for magda::MagdaApi. Provides minimal
// implementations of every sub-interface — Selection, Track, Clip,
// Session, Project, and Undo are functional enough for tests; Automation
// and Alias are inert stubs that abort on use (the binding tests don't touch them).
//
// The mock records writes (set_volume, set_muted, etc.) into vectors so
// tests can assert what the bindings invoked. Reads are seeded by
// populating the public state members directly.

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "magda/daw/api/alias_api.hpp"
#include "magda/daw/api/automation_api.hpp"
#include "magda/daw/api/chat_api.hpp"
#include "magda/daw/api/controllers_api.hpp"
#include "magda/daw/api/clip_api.hpp"
#include "magda/daw/api/device_api.hpp"
#include "magda/daw/api/focused_api.hpp"
#include "magda/daw/api/groove_api.hpp"
#include "magda/daw/api/magda_api.hpp"
#include "magda/daw/api/media_api.hpp"
#include "magda/daw/api/midi_api.hpp"
#include "magda/daw/api/plugin_api.hpp"
#include "magda/daw/api/project_api.hpp"
#include "magda/daw/api/selection_api.hpp"
#include "magda/daw/api/session_api.hpp"
#include "magda/daw/api/settings_api.hpp"
#include "magda/daw/api/timeline_api.hpp"
#include "magda/daw/api/track_api.hpp"
#include "magda/daw/api/transport_api.hpp"
#include "magda/daw/api/undo_api.hpp"
#include "magda/daw/core/ClipInfo.hpp"
#include "magda/daw/core/ClipTypes.hpp"
#include "magda/daw/core/ParameterUtils.hpp"
#include "magda/daw/core/TrackInfo.hpp"
#include "magda/daw/core/TrackTypes.hpp"
#include "magda/daw/core/TypeIds.hpp"
// UndoableCommand's full definition lives in UndoManager.hpp; undo_api.hpp
// only forward-declares it. We need the complete type because StubUndoApi
// takes std::unique_ptr<UndoableCommand> by value — MSVC instantiates
// ~unique_ptr eagerly when parsing the inline body, and the default
// deleter static_asserts on a complete type.
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/ProjectInfo.hpp"

namespace magda::test {

// ---- inert stubs for sub-APIs the bindings don't exercise -------------

class StubAutomationApi : public AutomationApi {
  public:
    /// Seedable, unlike the rest of this stub. `automation.listLanes` backs the
    /// `automation` subscription topic, so enumerating lanes has to be a read a
    /// test can drive rather than an abort.
    std::vector<AutomationLaneInfo> lanes;

    AutomationLaneId createLane(const AutomationTarget&, AutomationLaneType) override {
        std::abort();
    }
    AutomationLaneId getLaneForTarget(const AutomationTarget&) const override {
        std::abort();
    }
    AutomationLaneInfo* getLane(AutomationLaneId) override {
        std::abort();
    }
    const AutomationLaneInfo* getLane(AutomationLaneId) const override {
        std::abort();
    }
    AutomationPointId addPoint(AutomationLaneId, double, double, AutomationCurveType) override {
        std::abort();
    }
    void clearLanePoints(AutomationLaneId) override {
        std::abort();
    }
    const std::vector<AutomationLaneInfo>& getLanes() const override {
        return lanes;
    }
    std::vector<AutomationLaneId> getLanesForTrack(TrackId) const override {
        std::abort();
    }
    std::vector<AutomationLaneId> getEditScopedLanes() const override {
        std::abort();
    }
    const std::vector<AutomationClipInfo>& getClips() const override {
        std::abort();
    }
    bool setLanePoints(AutomationLaneId, std::vector<AutomationPoint>) override {
        std::abort();
    }
    bool deleteLane(AutomationLaneId) override {
        std::abort();
    }
    bool retypeEmptyLane(AutomationLaneId, AutomationLaneType) override {
        std::abort();
    }
    AutomationClipId createClip(AutomationLaneId, double, double) override {
        std::abort();
    }
    AutomationClipInfo* getClip(AutomationClipId) override {
        std::abort();
    }
    const AutomationClipInfo* getClip(AutomationClipId) const override {
        std::abort();
    }
    void deleteClip(AutomationClipId) override {
        std::abort();
    }
    void moveClip(AutomationClipId, double) override {
        std::abort();
    }
    void resizeClip(AutomationClipId, double, bool) override {
        std::abort();
    }
    AutomationClipId duplicateClip(AutomationClipId) override {
        std::abort();
    }
    void setClipName(AutomationClipId, const juce::String&) override {
        std::abort();
    }
    void setClipColour(AutomationClipId, juce::Colour) override {
        std::abort();
    }
    void setClipLooping(AutomationClipId, bool) override {
        std::abort();
    }
    void setClipLoopLength(AutomationClipId, double) override {
        std::abort();
    }
    void setClipPoints(AutomationClipId, std::vector<AutomationPoint>) override {
        std::abort();
    }
    void beginNotificationBatch() override {
        std::abort();
    }
    void endNotificationBatch() override {
        std::abort();
    }
};

class StubAliasApi : public AliasApi {
  public:
    AliasRegistry& aliasRegistry() override {
        std::abort();
    }
    ResolverRegistry& resolverRegistry() override {
        std::abort();
    }
};

class StubUndoApi : public UndoApi {
  public:
    int executeCalls = 0;
    int compoundDepth = 0;

    /// Descriptions of every compound opened, in order, and the depth reached.
    /// The remote dispatcher promises one named undo step per mutating request,
    /// which is only assertable if the names and the nesting are both visible.
    std::vector<juce::String> compoundDescriptions;
    int maxCompoundDepth = 0;

    /// Retained, not dropped: callers read ids off the raw pointer after this
    /// returns, so destroying the command here would dangle them. Deliberately
    /// not executed — commands act on the real singletons, which a mock-facade
    /// test is not driving.
    std::vector<std::unique_ptr<UndoableCommand>> commands;

    void executeCommand(std::unique_ptr<UndoableCommand> command) override {
        ++executeCalls;
        commands.push_back(std::move(command));
    }
    void beginCompound(const juce::String& description) override {
        ++compoundDepth;
        maxCompoundDepth = std::max(maxCompoundDepth, compoundDepth);
        compoundDescriptions.push_back(description);
    }
    void endCompound() override {
        --compoundDepth;
    }
    int rollbacks = 0;
    void rollbackCompound() override {
        ++rollbacks;
    }

    /// History steps available to take, and how deep a compound was open when one was taken.
    int undoSteps = 0;
    int redoSteps = 0;
    std::vector<int> depthAtHistoryStep;

    bool undo() override {
        depthAtHistoryStep.push_back(compoundDepth);
        if (undoSteps == 0)
            return false;
        --undoSteps;
        ++redoSteps;
        return true;
    }
    bool redo() override {
        depthAtHistoryStep.push_back(compoundDepth);
        if (redoSteps == 0)
            return false;
        --redoSteps;
        ++undoSteps;
        return true;
    }
    bool canUndo() const override {
        return undoSteps > 0;
    }
    bool canRedo() const override {
        return redoSteps > 0;
    }
    juce::String undoDescription() const override {
        return undoSteps > 0 ? "Stub Step" : "";
    }
    juce::String redoDescription() const override {
        return redoSteps > 0 ? "Stub Step" : "";
    }
};

// ---- functional sub-APIs ---------------------------------------------

class MockSelectionApi : public SelectionApi {
  public:
    // State (writeable by tests to seed reads)
    TrackId selectedTrack = INVALID_TRACK_ID;
    ClipId selectedClip = INVALID_CLIP_ID;
    std::unordered_set<ClipId> selectedClips;
    ChainNodePath selectedChainNode;
    AutomationLaneId selectedAutomationLane = INVALID_AUTOMATION_LANE_ID;
    bool noteSelectionPresent = false;
    ClipId noteSelectionClipId = INVALID_CLIP_ID;
    std::vector<size_t> noteSelectionIndices;

    // Captured writes
    TrackId currentTrack = INVALID_TRACK_ID;
    std::vector<TrackId> trackSelections;
    std::vector<std::unordered_set<TrackId>> tracksSelections;
    std::vector<ClipId> clipSelections;
    std::vector<std::unordered_set<ClipId>> clipsSelections;
    int clearNoteCalls = 0;
    int clearSelectionCalls = 0;

    TrackId getSelectedTrack() const override {
        return selectedTrack;
    }
    ClipId getSelectedClip() const override {
        return selectedClip;
    }
    const std::unordered_set<ClipId>& getSelectedClips() const override {
        return selectedClips;
    }
    ChainNodePath getSelectedChainNode() const override {
        return selectedChainNode;
    }
    AutomationLaneId getSelectedAutomationLaneId() const override {
        return selectedAutomationLane;
    }
    AutomationClipId getSelectedAutomationClipId() const override {
        return INVALID_AUTOMATION_CLIP_ID;
    }
    bool hasNoteSelection() const override {
        return noteSelectionPresent;
    }
    ClipId getNoteSelectionClipId() const override {
        return noteSelectionClipId;
    }
    const std::vector<size_t>& getNoteSelectionIndices() const override {
        return noteSelectionIndices;
    }
    void selectTrack(TrackId id) override {
        trackSelections.push_back(id);
    }
    void setCurrentTrack(TrackId id) override {
        currentTrack = id;
    }
    void selectTracks(const std::unordered_set<TrackId>& ids) override {
        tracksSelections.push_back(ids);
    }
    void selectClip(ClipId id) override {
        clipSelections.push_back(id);
    }
    void selectClips(const std::unordered_set<ClipId>& ids) override {
        clipsSelections.push_back(ids);
    }
    void selectAutomationClip(AutomationClipId, AutomationLaneId) override {
        // not exercised by current DSL binding tests
    }
    void selectNotes(ClipId, const std::vector<size_t>&) override {
        // not exercised by current bindings
    }
    void clearNoteSelection() override {
        ++clearNoteCalls;
    }
    std::vector<AutomationLaneId> automationLaneSelections;

    void selectAutomationLane(AutomationLaneId laneId) override {
        automationLaneSelections.push_back(laneId);
        selectedAutomationLane = laneId;
    }
    void clearSelection() override {
        ++clearSelectionCalls;
        selectedTrack = INVALID_TRACK_ID;
        selectedClip = INVALID_CLIP_ID;
        selectedClips.clear();
        noteSelectionPresent = false;
        noteSelectionClipId = INVALID_CLIP_ID;
        noteSelectionIndices.clear();
    }
};

class MockTrackApi : public TrackApi {
  public:
    std::vector<TrackInfo> tracks;
    ApplyTrackPresetResult applyPresetResult{ApplyTrackPresetStatus::Applied, {}};
    std::vector<std::pair<TrackId, juce::String>> appliedPresets;
    std::vector<RoutingEndpoint> routingEndpoints;
    SetTrackRoutingResult routingResult{SetTrackRoutingStatus::Applied, {}};
    std::vector<std::pair<TrackId, TrackRoutingPatch>> routingWrites;
    std::optional<TrackSendMutationStatus> sendStatusOverride;
    int nextSendId = 1;

    struct VolumeWrite {
        TrackId id;
        float value;
    };
    struct PanWrite {
        TrackId id;
        float value;
    };
    struct MuteWrite {
        TrackId id;
        bool value;
    };
    struct SoloWrite {
        TrackId id;
        bool value;
    };
    struct RecordArmWrite {
        TrackId id;
        bool value;
    };
    struct NameWrite {
        TrackId id;
        juce::String value;
    };
    struct ColourWrite {
        TrackId id;
        juce::Colour value;
    };
    struct GroupWrite {
        std::vector<TrackId> ids;
        juce::String name;
        TrackId groupId;
    };
    struct MoveWrite {
        TrackId id;
        int position;
    };
    struct DeviceWrite {
        TrackId trackId;
        DeviceInfo device;
    };

    std::vector<TrackInfo> created;
    std::vector<TrackId> deleted;
    std::vector<NameWrite> nameWrites;
    std::vector<ColourWrite> colourWrites;
    std::vector<GroupWrite> groupWrites;
    std::vector<MoveWrite> moveWrites;
    std::vector<VolumeWrite> volumeWrites;
    std::vector<PanWrite> panWrites;
    std::vector<MuteWrite> muteWrites;
    std::vector<SoloWrite> soloWrites;
    std::vector<RecordArmWrite> recordArmWrites;
    std::vector<DeviceWrite> deviceWrites;

    TrackId nextId = 1;
    DeviceId nextDeviceId = 1;

    TrackId createTrack(const juce::String& name, TrackType type) override {
        TrackInfo t;
        t.id = nextId++;
        t.name = name;
        t.type = type;
        tracks.push_back(t);
        created.push_back(t);
        return t.id;
    }
    TrackId groupTracks(const std::vector<TrackId>& ids, const juce::String& name) override {
        TrackInfo group;
        group.id = nextId++;
        group.name = name;
        group.type = TrackType::Group;
        group.childIds = ids;
        tracks.push_back(group);
        groupWrites.push_back({ids, name, group.id});
        return group.id;
    }
    void deleteTrack(TrackId id) override {
        deleted.push_back(id);
    }
    void moveTrackToPosition(TrackId id, int oneBasedPosition) override {
        moveWrites.push_back({id, oneBasedPosition});
    }
    int getNumTracks() const override {
        return static_cast<int>(tracks.size());
    }
    /// Counted so a test can assert how often the model was read, not only what
    /// came back — the subscription hub promises one projection per flush no
    /// matter how many clients are watching.
    mutable int getTracksCalls = 0;

    const std::vector<TrackInfo>& getTracks() const override {
        ++getTracksCalls;
        return tracks;
    }
    TrackInfo* getTrack(TrackId id) override {
        for (auto& t : tracks)
            if (t.id == id)
                return &t;
        return nullptr;
    }
    const TrackInfo* getTrack(TrackId id) const override {
        for (auto& t : tracks)
            if (t.id == id)
                return &t;
        return nullptr;
    }
    ApplyTrackPresetResult applyPreset(TrackId id, const juce::String& presetId) override {
        appliedPresets.emplace_back(id, presetId);
        return applyPresetResult;
    }
    std::vector<RoutingEndpoint> getRoutingEndpoints() const override {
        return routingEndpoints;
    }
    std::optional<TrackRoutingView> getRouting(TrackId id) const override {
        const auto* track = getTrack(id);
        if (track == nullptr)
            return std::nullopt;
        juce::String midiOutput = track->midiOutputDevice;
        const auto source = "track:" + juce::String(id);
        if (!midiOutput.startsWith("track:"))
            for (const auto& candidate : tracks)
                if (candidate.midiInputDevice == source) {
                    midiOutput = "track:" + juce::String(candidate.id);
                    break;
                }
        const auto publicId = [](RoutingMedia media, RoutingDirection direction,
                                 const juce::String& internalId) {
            if (internalId.isNotEmpty())
                return routingEndpointId(media, direction, internalId);
            return "none:" + juce::String(media == RoutingMedia::Audio ? "audio" : "midi") + ":" +
                   (direction == RoutingDirection::Input ? "input" : "output");
        };
        return TrackRoutingView{
            id,
            publicId(RoutingMedia::Audio, RoutingDirection::Input, track->audioInputDevice),
            publicId(RoutingMedia::Midi, RoutingDirection::Input, track->midiInputDevice),
            publicId(RoutingMedia::Audio, RoutingDirection::Output, track->audioOutputDevice),
            publicId(RoutingMedia::Midi, RoutingDirection::Output, midiOutput),
            track->midiInputChannel,
            track->midiOutputChannel,
            track->recordArmed,
            track->inputMonitor};
    }
    SetTrackRoutingResult setRouting(TrackId id, const TrackRoutingPatch& patch) override {
        routingWrites.emplace_back(id, patch);
        if (routingResult.status != SetTrackRoutingStatus::Applied &&
            routingResult.status != SetTrackRoutingStatus::Unchanged)
            return routingResult;
        auto* track = getTrack(id);
        if (track == nullptr)
            return {SetTrackRoutingStatus::TrackNotFound, {}};
        const auto resolve = [&](const std::optional<juce::String>& endpointId, RoutingMedia media,
                                 RoutingDirection direction) -> std::optional<juce::String> {
            if (!endpointId)
                return std::nullopt;
            const auto found = std::ranges::find_if(routingEndpoints, [&](const auto& endpoint) {
                return endpoint.id == *endpointId && endpoint.media == media &&
                       endpoint.direction == direction;
            });
            return found == routingEndpoints.end() ? std::optional<juce::String>(*endpointId)
                                                   : std::optional<juce::String>(found->internalId);
        };
        if (const auto value =
                resolve(patch.audioInputEndpointId, RoutingMedia::Audio, RoutingDirection::Input))
            track->audioInputDevice = *value;
        if (const auto value =
                resolve(patch.midiInputEndpointId, RoutingMedia::Midi, RoutingDirection::Input))
            track->midiInputDevice = *value;
        if (const auto value =
                resolve(patch.audioOutputEndpointId, RoutingMedia::Audio, RoutingDirection::Output))
            track->audioOutputDevice = *value;
        if (const auto value =
                resolve(patch.midiOutputEndpointId, RoutingMedia::Midi, RoutingDirection::Output))
            track->midiOutputDevice = *value;
        return routingResult;
    }
    std::vector<TrackSendView> getSends(TrackId id) const override {
        const auto* track = getTrack(id);
        if (track == nullptr)
            return {};
        std::vector<TrackSendView> result;
        for (const auto& send : track->sends)
            result.push_back({trackSendId(id, send), id, "track:" + juce::String(send.destTrackId),
                              send.level, send.enabled, send.preFader});
        return result;
    }
    TrackSendMutationResult createSend(TrackId id, const TrackSendPatch& patch) override {
        if (sendStatusOverride && *sendStatusOverride != TrackSendMutationStatus::Applied)
            return {*sendStatusOverride, std::nullopt, {}};
        auto* track = getTrack(id);
        if (track == nullptr)
            return {TrackSendMutationStatus::TrackNotFound, std::nullopt, {}};
        if (!patch.destinationEndpointId)
            return {TrackSendMutationStatus::EndpointNotFound, std::nullopt, {}};
        const auto endpoint =
            std::ranges::find(routingEndpoints, *patch.destinationEndpointId, &RoutingEndpoint::id);
        if (endpoint == routingEndpoints.end() || !endpoint->trackId)
            return {TrackSendMutationStatus::EndpointNotFound, std::nullopt, {}};
        SendInfo send;
        send.busIndex = static_cast<int>(track->sends.size());
        send.level = patch.level.value_or(1.0f);
        send.preFader = patch.preFader.value_or(false);
        send.destTrackId = *endpoint->trackId;
        send.enabled = patch.enabled.value_or(true);
        send.id = "send:mock:" + juce::String(nextSendId++);
        track->sends.push_back(send);
        return {TrackSendMutationStatus::Applied,
                TrackSendView{send.id, id, *patch.destinationEndpointId, send.level, send.enabled,
                              send.preFader},
                {}};
    }
    TrackSendMutationResult updateSend(const juce::String& sendId,
                                       const TrackSendPatch& patch) override {
        if (sendStatusOverride && *sendStatusOverride != TrackSendMutationStatus::Applied &&
            *sendStatusOverride != TrackSendMutationStatus::Unchanged)
            return {*sendStatusOverride, std::nullopt, {}};
        for (auto& track : tracks) {
            const auto found = std::ranges::find_if(track.sends, [&](const auto& send) {
                return trackSendId(track.id, send) == sendId;
            });
            if (found == track.sends.end())
                continue;
            const auto oldDestination = "track:" + juce::String(found->destTrackId);
            std::vector<InvalidatedSendConnection> invalidated;
            if (patch.destinationEndpointId) {
                const auto endpoint = std::ranges::find(
                    routingEndpoints, *patch.destinationEndpointId, &RoutingEndpoint::id);
                if (endpoint == routingEndpoints.end() || !endpoint->trackId)
                    return {TrackSendMutationStatus::EndpointNotFound, std::nullopt, {}};
                if (found->destTrackId != *endpoint->trackId)
                    invalidated.push_back({sendId, oldDestination, "destination_replaced"});
                found->destTrackId = *endpoint->trackId;
            }
            if (patch.level)
                found->level = *patch.level;
            if (patch.enabled)
                found->enabled = *patch.enabled;
            if (patch.preFader)
                found->preFader = *patch.preFader;
            const auto status = sendStatusOverride.value_or(TrackSendMutationStatus::Applied);
            return {status,
                    TrackSendView{sendId, track.id, "track:" + juce::String(found->destTrackId),
                                  found->level, found->enabled, found->preFader},
                    std::move(invalidated)};
        }
        return {TrackSendMutationStatus::SendNotFound, std::nullopt, {}};
    }
    TrackSendMutationResult removeSend(const juce::String& sendId) override {
        if (sendStatusOverride && *sendStatusOverride != TrackSendMutationStatus::Applied)
            return {*sendStatusOverride, std::nullopt, {}};
        for (auto& track : tracks) {
            const auto found = std::ranges::find_if(track.sends, [&](const auto& send) {
                return trackSendId(track.id, send) == sendId;
            });
            if (found == track.sends.end())
                continue;
            const auto destination = "track:" + juce::String(found->destTrackId);
            track.sends.erase(found);
            return {TrackSendMutationStatus::Applied,
                    std::nullopt,
                    {{sendId, destination, "send_removed"}}};
        }
        return {TrackSendMutationStatus::SendNotFound, std::nullopt, {}};
    }
    void setTrackName(TrackId id, const juce::String& name) override {
        nameWrites.push_back({id, name});
    }
    void setTrackColour(TrackId id, juce::Colour colour) override {
        colourWrites.push_back({id, colour});
    }
    void setTrackVolume(TrackId id, float v, bool /*fromAuto*/) override {
        volumeWrites.push_back({id, v});
    }
    void setTrackPan(TrackId id, float v, bool /*fromAuto*/) override {
        panWrites.push_back({id, v});
    }
    void setTrackMuted(TrackId id, bool v) override {
        muteWrites.push_back({id, v});
    }
    void setTrackSoloed(TrackId id, bool v) override {
        soloWrites.push_back({id, v});
    }
    void setTrackRecordArmed(TrackId id, bool v) override {
        recordArmWrites.push_back({id, v});
    }
    DeviceId addDeviceToTrack(TrackId trackId, const DeviceInfo& device) override {
        deviceWrites.push_back({trackId, device});
        return nextDeviceId++;
    }
    // -----------------------------------------------------------------------
    // Racks and chains
    //
    // A real nested tree, held in `TrackInfo::chain.fxChainElements` exactly
    // as `TrackManager` holds it, resolved by walking `ChainNodePath` the same
    // way `getRackByPath` does.
    //
    // Every one of these used to return `INVALID_*_ID` or nullptr. That made
    // the mock agree with a facade that could not address nested racks (#1993)
    // — it had nothing to disagree with — so the gap was invisible from the
    // tests. Modelling it properly is what stops it coming back: a facade that
    // silently loses depth now fails here rather than in a bug report.
    // -----------------------------------------------------------------------

    RackId nextRackId = 1;
    ChainId nextChainId = 1;

    RackInfo* resolveRack(const ChainNodePath& rackPath) {
        if (rackPath.steps.empty() || rackPath.steps.back().type != ChainStepType::Rack)
            return nullptr;
        return resolveEnclosingRack(rackPath);
    }

    RackInfo* resolveEnclosingRack(const ChainNodePath& rackPath) {
        auto* track = getTrack(rackPath.trackId);
        if (track == nullptr)
            return nullptr;
        if (rackPath.isTrackLevel || rackPath.topLevelDeviceId != INVALID_DEVICE_ID)
            return nullptr;

        // Mirrors the walk in `TrackManager::getRackByPath`: a route alternates
        // `Rack > Chain > Rack`, a Device is a leaf, and a Segment never resolves.
        RackInfo* rack = nullptr;
        ChainInfo* chain = nullptr;
        for (std::size_t index = 0; index < rackPath.steps.size(); ++index) {
            const auto& step = rackPath.steps[index];
            const bool isLast = index + 1 == rackPath.steps.size();

            if (step.type == ChainStepType::Rack) {
                if (rack != nullptr && chain == nullptr)
                    return nullptr;
                // A rack sits either directly in the track's FX list or inside
                // the chain reached by the previous step.
                auto& elements = chain != nullptr ? chain->elements : track->chain.fxChainElements;
                RackInfo* found = nullptr;
                for (auto& element : elements) {
                    if (magda::isRack(element) && magda::getRack(element).id == step.id) {
                        found = &magda::getRack(element);
                        break;
                    }
                }
                if (found == nullptr)
                    return nullptr;
                rack = found;
                chain = nullptr;
            } else if (step.type == ChainStepType::Chain) {
                if (rack == nullptr || chain != nullptr)
                    return nullptr;
                ChainInfo* found = nullptr;
                for (auto& candidate : rack->chains) {
                    if (candidate.id == step.id) {
                        found = &candidate;
                        break;
                    }
                }
                if (found == nullptr)
                    return nullptr;
                chain = found;
            } else if (step.type == ChainStepType::Device) {
                if (!isLast || chain == nullptr)
                    return nullptr;
                const auto found = std::find_if(chain->elements.begin(), chain->elements.end(),
                                                [&step](const ChainElement& element) {
                                                    return magda::isDevice(element) &&
                                                           magda::getDevice(element).id == step.id;
                                                });
                if (found == chain->elements.end())
                    return nullptr;
            } else if (step.type == ChainStepType::Segment) {
                return nullptr;
            }
        }
        // The innermost rack traversed; resolveRack() adds the last-step rule.
        return rack;
    }

    ChainInfo* resolveChain(const ChainNodePath& chainPath) {
        if (chainPath.steps.empty() || chainPath.steps.back().type != ChainStepType::Chain)
            return nullptr;
        // A chain hangs directly off a rack. Resolving the prefix is not enough
        // by itself — for `rack > chain1 > chain2` the prefix is legal, and the
        // search below would find `chain2` beside `chain1` in the same rack.
        // Mirrors the same guard in `TrackManager::getChainByPath`.
        if (chainPath.steps.size() < 2 ||
            chainPath.steps[chainPath.steps.size() - 2].type != ChainStepType::Rack)
            return nullptr;
        auto* rack = resolveRack(chainPath.parent());
        if (rack == nullptr)
            return nullptr;
        for (auto& chain : rack->chains) {
            if (chain.id == chainPath.steps.back().id)
                return &chain;
        }
        return nullptr;
    }

    RackId addRackToChainByPath(const ChainNodePath& chainPath, const juce::String& name) override {
        auto* chain = resolveChain(chainPath);
        if (chain == nullptr)
            return INVALID_RACK_ID;
        RackInfo rack;
        rack.id = nextRackId++;
        rack.name = name;
        // A new rack comes with one chain, like the real thing — otherwise a
        // test that nests two racks has nowhere to put the second.
        ChainInfo defaultChain;
        defaultChain.id = nextChainId++;
        defaultChain.name = "Chain 1";
        rack.chains.push_back(std::move(defaultChain));
        const auto id = rack.id;
        chain->elements.push_back(makeRackElement(std::move(rack)));
        return id;
    }

    void removeRackFromChainByPath(const ChainNodePath& rackPath) override {
        if (rackPath.steps.empty() || rackPath.steps.back().type != ChainStepType::Rack)
            return;
        const auto rackId = rackPath.steps.back().id;
        const auto parent = rackPath.parent();

        std::vector<ChainElement>* elements = nullptr;
        if (parent.steps.empty()) {
            if (auto* track = getTrack(parent.trackId))
                elements = &track->chain.fxChainElements;
        } else if (auto* chain = resolveChain(parent)) {
            elements = &chain->elements;
        }
        if (elements == nullptr)
            return;

        elements->erase(std::remove_if(elements->begin(), elements->end(),
                                       [rackId](const ChainElement& element) {
                                           return magda::isRack(element) &&
                                                  magda::getRack(element).id == rackId;
                                       }),
                        elements->end());
    }

    const RackInfo* getRackByPath(const ChainNodePath& rackPath) const override {
        return const_cast<MockTrackApi*>(this)->resolveRack(rackPath);
    }

    void setRackBypassedByPath(const ChainNodePath& rackPath, bool bypassed) override {
        if (auto* rack = resolveRack(rackPath))
            rack->bypassed = bypassed;
    }

    void setRackVolume(const ChainNodePath& rackPath, float volumeDb) override {
        if (auto* rack = resolveRack(rackPath))
            rack->volume = volumeDb;
    }
    void setRackChainSelector(const ChainNodePath& rackPath, float value) override {
        if (auto* rack = resolveRack(rackPath))
            rack->chainSelector = value;
    }

    ChainId addChainToRack(const ChainNodePath& rackPath, const juce::String& name) override {
        auto* rack = resolveRack(rackPath);
        if (rack == nullptr)
            return INVALID_CHAIN_ID;
        ChainInfo chain;
        chain.id = nextChainId++;
        chain.name = name;
        const auto id = chain.id;
        rack->chains.push_back(std::move(chain));
        return id;
    }

    void removeChainByPath(const ChainNodePath& chainPath) override {
        if (chainPath.steps.empty() || chainPath.steps.back().type != ChainStepType::Chain)
            return;
        const auto chainId = chainPath.steps.back().id;
        if (auto* rack = resolveRack(chainPath.parent())) {
            auto& chains = rack->chains;
            chains.erase(std::remove_if(chains.begin(), chains.end(),
                                        [chainId](const ChainInfo& c) { return c.id == chainId; }),
                         chains.end());
        }
    }

    const ChainInfo* getChainByPath(const ChainNodePath& chainPath) const override {
        return const_cast<MockTrackApi*>(this)->resolveChain(chainPath);
    }

    void setChainOutput(const ChainNodePath& chainPath, int outputIndex) override {
        if (auto* chain = resolveChain(chainPath))
            chain->outputIndex = outputIndex;
    }
    void setChainMuted(const ChainNodePath& chainPath, bool muted) override {
        if (auto* chain = resolveChain(chainPath))
            chain->muted = muted;
    }
    void setChainBypassed(const ChainNodePath& chainPath, bool bypassed) override {
        if (auto* chain = resolveChain(chainPath))
            chain->bypassed = bypassed;
    }
    void setChainSolo(const ChainNodePath& chainPath, bool solo) override {
        if (auto* chain = resolveChain(chainPath))
            chain->solo = solo;
    }
    void setChainVolume(const ChainNodePath& chainPath, float volumeDb) override {
        if (auto* chain = resolveChain(chainPath))
            chain->volume = volumeDb;
    }
    void setChainPan(const ChainNodePath& chainPath, float pan) override {
        if (auto* chain = resolveChain(chainPath))
            chain->pan = pan;
    }
    void setChainName(const ChainNodePath& chainPath, const juce::String& name) override {
        if (auto* chain = resolveChain(chainPath))
            chain->name = name;
    }
    void setChainZones(const ChainNodePath& chainPath, const ChainZones& zones) override {
        if (auto* chain = resolveChain(chainPath))
            chain->zones = zones.clamped();
    }

    DeviceId addDeviceToChainByPath(const ChainNodePath& chainPath,
                                    const DeviceInfo& device) override {
        auto* chain = resolveChain(chainPath);
        if (chain == nullptr)
            return INVALID_DEVICE_ID;
        DeviceInfo copy = device;
        copy.id = nextDeviceId++;
        const auto id = copy.id;
        chain->elements.push_back(ChainElement{std::move(copy)});
        return id;
    }

    RackId addRackToTrack(TrackId trackId, const juce::String& name) override {
        auto* track = getTrack(trackId);
        if (track == nullptr)
            return INVALID_RACK_ID;
        RackInfo rack;
        rack.id = nextRackId++;
        rack.name = name;
        ChainInfo defaultChain;
        defaultChain.id = nextChainId++;
        defaultChain.name = "Chain 1";
        rack.chains.push_back(std::move(defaultChain));
        const auto id = rack.id;
        track->chain.fxChainElements.push_back(makeRackElement(std::move(rack)));
        return id;
    }

    // The triple-based surface, as shims — the same shape `TrackApiLive` uses,
    // so a test driving either form exercises one model.
    DeviceId addDeviceToChain(TrackId trackId, RackId rackId, ChainId chainId,
                              const DeviceInfo& device) override {
        return addDeviceToChainByPath(ChainNodePath::chain(trackId, rackId, chainId), device);
    }
    void removeRackFromTrack(TrackId trackId, RackId rackId) override {
        removeRackFromChainByPath(ChainNodePath::rack(trackId, rackId));
    }
    const RackInfo* getRack(TrackId trackId, RackId rackId) const override {
        return getRackByPath(ChainNodePath::rack(trackId, rackId));
    }
    void setRackBypassed(TrackId trackId, RackId rackId, bool bypassed) override {
        setRackBypassedByPath(ChainNodePath::rack(trackId, rackId), bypassed);
    }
    void setRackVolume(TrackId trackId, RackId rackId, float volumeDb) override {
        setRackVolume(ChainNodePath::rack(trackId, rackId), volumeDb);
    }
    ChainId addChainToRack(TrackId trackId, RackId rackId, const juce::String& name) override {
        return addChainToRack(ChainNodePath::rack(trackId, rackId), name);
    }
    void removeChainFromRack(TrackId trackId, RackId rackId, ChainId chainId) override {
        removeChainByPath(ChainNodePath::chain(trackId, rackId, chainId));
    }
    const ChainInfo* getChain(TrackId trackId, RackId rackId, ChainId chainId) const override {
        return getChainByPath(ChainNodePath::chain(trackId, rackId, chainId));
    }
    void setChainOutput(TrackId trackId, RackId rackId, ChainId chainId, int outputIndex) override {
        setChainOutput(ChainNodePath::chain(trackId, rackId, chainId), outputIndex);
    }
    void setChainMuted(TrackId trackId, RackId rackId, ChainId chainId, bool muted) override {
        setChainMuted(ChainNodePath::chain(trackId, rackId, chainId), muted);
    }
    void setChainBypassed(TrackId trackId, RackId rackId, ChainId chainId, bool bypassed) override {
        setChainBypassed(ChainNodePath::chain(trackId, rackId, chainId), bypassed);
    }
    void setChainSolo(TrackId trackId, RackId rackId, ChainId chainId, bool solo) override {
        setChainSolo(ChainNodePath::chain(trackId, rackId, chainId), solo);
    }
    void setChainVolume(TrackId trackId, RackId rackId, ChainId chainId, float volumeDb) override {
        setChainVolume(ChainNodePath::chain(trackId, rackId, chainId), volumeDb);
    }
    void setChainPan(TrackId trackId, RackId rackId, ChainId chainId, float pan) override {
        setChainPan(ChainNodePath::chain(trackId, rackId, chainId), pan);
    }
    void setChainName(TrackId trackId, RackId rackId, ChainId chainId,
                      const juce::String& name) override {
        setChainName(ChainNodePath::chain(trackId, rackId, chainId), name);
    }

    const DeviceInfo* getPrimaryInstrument(TrackId) const override {
        return nullptr;
    }
};

class MockClipApi : public ClipApi {
  public:
    std::unordered_map<ClipId, ClipInfo> clips;
    std::vector<ClipInfo> arrangement;
    std::unordered_map<TrackId, std::vector<ClipId>> clipsOnTrack;

    struct CreateMidi {
        TrackId trackId;
        double startBeats;
        double lengthBeats;
        ClipView view;
    };
    std::vector<CreateMidi> midiCreations;
    std::vector<ClipId> deleted;
    std::vector<std::pair<ClipId, juce::String>> nameWrites;
    std::vector<std::pair<ClipId, bool>> enabledWrites;
    std::vector<std::pair<ClipId, sdk::sequencer::TimeBend>> timeBendWrites;
    std::vector<std::pair<ClipId, MidiNote>> noteAdds;

    struct QuantizeCall {
        ClipId clipId;
        std::vector<size_t> noteIndices;
        double gridResolution;
        MidiNoteQuantizeMode mode;
    };
    std::vector<QuantizeCall> quantizeCalls;

    struct SliceCall {
        ClipId clipId;
        std::vector<size_t> noteIndices;
        int subdivisions;
    };
    std::vector<SliceCall> sliceCalls;

    std::vector<std::pair<ClipId, int>> transposeCalls;

    ClipId nextId = 100;

    ClipInfo* getClip(ClipId id) override {
        auto it = clips.find(id);
        return it != clips.end() ? &it->second : nullptr;
    }
    std::vector<ClipInfo> getArrangementClips() const override {
        return arrangement;
    }
    std::vector<ClipId> getClipsOnTrack(TrackId trackId) const override {
        auto it = clipsOnTrack.find(trackId);
        return it != clipsOnTrack.end() ? it->second : std::vector<ClipId>{};
    }
    ClipId createMidiClipBeats(TrackId trackId, double start, double length,
                               ClipView view) override {
        midiCreations.push_back({trackId, start, length, view});
        return nextId++;
    }
    void deleteClip(ClipId id) override {
        deleted.push_back(id);
    }
    void setClipName(ClipId id, const juce::String& name) override {
        nameWrites.push_back({id, name});
    }
    void setClipEnabled(ClipId id, bool enabled) override {
        enabledWrites.push_back({id, enabled});
    }
    void setTimeBend(ClipId id, const sdk::sequencer::TimeBend& bend) override {
        timeBendWrites.push_back({id, bend});
    }
    bool addMidiNote(ClipId id, double startBeat, int noteNumber, double lengthBeats,
                     int velocity) override {
        auto* clip = getClip(id);
        if (clip == nullptr || !clip->isMidi() || lengthBeats <= 0.0)
            return false;

        MidiNote note;
        note.startBeat = startBeat;
        note.noteNumber = noteNumber;
        note.lengthBeats = lengthBeats;
        note.velocity = velocity;
        noteAdds.push_back({id, note});
        clip->midiNotes.push_back(note);
        return true;
    }
    bool quantizeMidiNotes(ClipId id, const std::vector<size_t>& noteIndices, double gridResolution,
                           MidiNoteQuantizeMode mode) override {
        auto* clip = getClip(id);
        if (clip == nullptr || !clip->isMidi() || noteIndices.empty() || gridResolution <= 0.0)
            return false;

        quantizeCalls.push_back({id, noteIndices, gridResolution, mode});
        for (auto index : noteIndices) {
            if (index >= clip->midiNotes.size())
                continue;

            auto& note = clip->midiNotes[index];
            if (mode == MidiNoteQuantizeMode::StartOnly ||
                mode == MidiNoteQuantizeMode::StartAndLength)
                note.startBeat = std::round(note.startBeat / gridResolution) * gridResolution;
            if (mode == MidiNoteQuantizeMode::LengthOnly ||
                mode == MidiNoteQuantizeMode::StartAndLength)
                note.lengthBeats = std::max(
                    gridResolution, std::round(note.lengthBeats / gridResolution) * gridResolution);
        }
        return true;
    }
    bool sliceMidiNotes(ClipId id, const std::vector<size_t>& noteIndices,
                        int subdivisions) override {
        auto* clip = getClip(id);
        if (clip == nullptr || !clip->isMidi() || noteIndices.empty() || subdivisions < 2)
            return false;

        sliceCalls.push_back({id, noteIndices, subdivisions});
        auto original = clip->midiNotes;
        std::vector<MidiNote> sliced;
        for (size_t index = 0; index < original.size(); ++index) {
            const bool shouldSlice =
                std::find(noteIndices.begin(), noteIndices.end(), index) != noteIndices.end();
            if (!shouldSlice || original[index].lengthBeats <= 0.0) {
                sliced.push_back(original[index]);
                continue;
            }

            const double sliceLength = original[index].lengthBeats / subdivisions;
            for (int slice = 0; slice < subdivisions; ++slice) {
                auto note = original[index];
                note.startBeat += sliceLength * slice;
                note.lengthBeats = sliceLength;
                sliced.push_back(note);
            }
        }
        clip->midiNotes = std::move(sliced);
        return true;
    }
    bool transposeMidiClip(ClipId id, int semitones) override {
        auto* clip = getClip(id);
        if (clip == nullptr || !clip->isMidi())
            return false;

        transposeCalls.push_back({id, semitones});
        for (auto& note : clip->midiNotes)
            note.noteNumber += semitones;
        return true;
    }
    const juce::Array<double>* getCachedTransients(const juce::String&) const override {
        return nullptr;
    }
};

class MockSessionApi : public SessionApi {
  public:
    std::vector<ClipId> launchedClips;
    std::vector<ClipId> stoppedClips;
    std::vector<TrackId> stoppedTracks;
    std::vector<int> launchedScenes;
    int stopAllCalls = 0;
    std::vector<std::optional<TrackId>> arrangementReturns;
    std::unordered_map<TrackId, ClipId> activeOnTrack;

    void launchClip(ClipId id) override {
        launchedClips.push_back(id);
    }
    void stopClip(ClipId id) override {
        stoppedClips.push_back(id);
    }
    void stopTrack(TrackId id) override {
        stoppedTracks.push_back(id);
    }
    void stopAll() override {
        ++stopAllCalls;
    }
    void launchScene(int sceneIndex) override {
        launchedScenes.push_back(sceneIndex);
    }
    ClipId getActiveClipOnTrack(TrackId id) const override {
        auto it = activeOnTrack.find(id);
        return it != activeOnTrack.end() ? it->second : INVALID_CLIP_ID;
    }

    // Tests can populate slots[(trackId, sceneIndex)] = clipId.
    std::map<std::pair<TrackId, int>, ClipId> slots;
    ClipId getClipInSlot(TrackId trackId, int sceneIndex) const override {
        auto it = slots.find({trackId, sceneIndex});
        return it != slots.end() ? it->second : INVALID_CLIP_ID;
    }

    // Tests can populate clipStates[clipId].
    std::unordered_map<ClipId, SessionClipPlayState> clipStates;
    SessionClipPlayState getClipPlayState(ClipId clipId) const override {
        auto it = clipStates.find(clipId);
        return it != clipStates.end() ? it->second : SessionClipPlayState::Stopped;
    }

    std::set<std::pair<TrackId, int>> armedSlots;
    std::set<std::pair<TrackId, int>> recordingSlots;
    SessionRecordingCapabilities recordingSupport{true, true, true, false, false};
    SessionSceneState sceneState;
    bool isSlotRecordArmed(TrackId trackId, int sceneIndex) const override {
        return armedSlots.contains({trackId, sceneIndex});
    }
    bool isSlotRecording(TrackId trackId, int sceneIndex) const override {
        return recordingSlots.contains({trackId, sceneIndex});
    }
    SessionRecordingCapabilities recordingCapabilities() const override {
        return recordingSupport;
    }
    bool setSlotRecordArmed(TrackId trackId, int sceneIndex, bool armed) override {
        const auto key = std::pair{trackId, sceneIndex};
        if (armed)
            armedSlots.insert(key);
        else
            armedSlots.erase(key);
        return true;
    }
    bool beginSlotRecording(TrackId trackId, int sceneIndex) override {
        const auto key = std::pair{trackId, sceneIndex};
        if (!armedSlots.contains(key))
            return false;
        recordingSlots.insert(key);
        return true;
    }
    bool stopSlotRecording(TrackId trackId, int sceneIndex, bool commit) override {
        const auto key = std::pair{trackId, sceneIndex};
        if (!armedSlots.contains(key))
            return false;
        armedSlots.erase(key);
        recordingSlots.erase(key);
        if (commit && !slots.contains(key))
            slots[key] = nextRecordedClipId++;
        return true;
    }
    ClipId nextRecordedClipId = 10000;
    bool setClipLaunchSettings(ClipId clipId, const SessionClipLaunchSettings& settings) override {
        launchSettings[clipId] = settings;
        return true;
    }
    bool returnToArrangement(std::optional<TrackId> trackId) override {
        arrangementReturns.push_back(trackId);
        return true;
    }
    std::unordered_map<ClipId, SessionClipLaunchSettings> launchSettings;
    SessionSceneState captureSceneState() const override {
        return sceneState;
    }
    void restoreSceneState(const SessionSceneState& state) override {
        sceneState = state;
    }
    SceneId createScene(int index, const juce::String& name, std::uint32_t colourArgb) override {
        if (index < 0 || index > static_cast<int>(sceneState.scenes.size()))
            return INVALID_SCENE_ID;
        const auto id = sceneState.nextSceneId++;
        sceneState.scenes.insert(sceneState.scenes.begin() + index, {id, name, colourArgb});
        return id;
    }
    bool updateScene(SceneId id, const juce::String& name, std::uint32_t colourArgb) override {
        auto it = std::ranges::find(sceneState.scenes, id, &ProjectScene::id);
        if (it == sceneState.scenes.end() || (it->name == name && it->colourArgb == colourArgb))
            return false;
        it->name = name;
        it->colourArgb = colourArgb;
        return true;
    }
    bool moveScene(SceneId id, int toIndex) override {
        auto it = std::ranges::find(sceneState.scenes, id, &ProjectScene::id);
        if (it == sceneState.scenes.end() || toIndex < 0 ||
            toIndex >= static_cast<int>(sceneState.scenes.size()))
            return false;
        const auto from = static_cast<int>(it - sceneState.scenes.begin());
        if (from == toIndex)
            return false;
        auto scene = *it;
        sceneState.scenes.erase(it);
        sceneState.scenes.insert(sceneState.scenes.begin() + toIndex, std::move(scene));
        return true;
    }
    SceneId duplicateScene(SceneId id, bool) override {
        auto it = std::ranges::find(sceneState.scenes, id, &ProjectScene::id);
        if (it == sceneState.scenes.end())
            return INVALID_SCENE_ID;
        const auto index = static_cast<int>(it - sceneState.scenes.begin());
        auto copy = *it;
        copy.id = sceneState.nextSceneId++;
        copy.name += " Copy";
        sceneState.scenes.insert(sceneState.scenes.begin() + index + 1, copy);
        return copy.id;
    }
    bool deleteScene(SceneId id, PopulatedScenePolicy, SceneId) override {
        auto it = std::ranges::find(sceneState.scenes, id, &ProjectScene::id);
        if (it == sceneState.scenes.end() || sceneState.scenes.size() <= 1)
            return false;
        sceneState.scenes.erase(it);
        return true;
    }
};

class MockProjectApi : public ProjectApi {
  public:
    ProjectInfo info;
    bool open = true;
    bool dirty = false;
    bool saveTarget = false;
    bool saveSucceeds = true;
    int saveCalls = 0;
    int newCalls = 0;
    int closeCalls = 0;
    int openAsyncCalls = 0;
    int saveAsAsyncCalls = 0;
    bool deferOpenAsync = false;
    bool deferSaveAsAsync = false;
    ProjectFileOperationResult openAsyncResult = succeededFileOperation();
    ProjectFileOperationResult saveAsAsyncResult = succeededFileOperation();
    ProjectOpenOptions lastOpenOptions;
    ProjectSaveAsOptions lastSaveAsOptions;
    ProjectFileOperationCallback pendingOpenCallback;
    ProjectFileOperationCallback pendingSaveAsCallback;
    juce::File lastOpenSource;
    juce::File lastSaveAsDestination;
    juce::String currentPath;
    const TempoMap* map = nullptr;
    static ProjectFileOperationResult succeededFileOperation() {
        ProjectFileOperationResult result;
        result.status = ProjectFileOperationStatus::Succeeded;
        return result;
    }
    const TempoMap* tempoMap() const override {
        return map;
    }
    const ProjectInfo& getCurrentProjectInfo() const override {
        return info;
    }
    bool hasOpenProject() const override {
        return open;
    }
    bool isDirty() const override {
        return dirty;
    }
    bool hasSaveTarget() const override {
        return saveTarget;
    }
    juce::String getCurrentProjectPath() const override {
        return currentPath;
    }
    juce::File saveTargetFor(const juce::File& requested) const override {
        const auto projectName = requested.getFileNameWithoutExtension();
        const auto parent = requested.getParentDirectory();
        return parent.getFileName() == projectName
                   ? requested
                   : parent.getChildFile(projectName).getChildFile(requested.getFileName());
    }
    bool saveProject() override {
        ++saveCalls;
        if (!saveSucceeds)
            return false;
        dirty = false;
        return true;
    }
    bool newProject(bool discardUnsavedChanges) override {
        ++newCalls;
        if (dirty && !discardUnsavedChanges)
            return false;
        info = ProjectInfo{};
        info.name = "Untitled";
        open = true;
        dirty = false;
        saveTarget = false;
        currentPath.clear();
        return true;
    }
    bool closeProject(bool discardUnsavedChanges) override {
        ++closeCalls;
        if (dirty && !discardUnsavedChanges)
            return false;
        info = ProjectInfo{};
        open = false;
        dirty = false;
        saveTarget = false;
        currentPath.clear();
        return true;
    }
    std::vector<RecentProject> recent;
    bool exportSucceeds = true;
    juce::File lastExportDestination;
    juce::File lastImportSource;
    ProjectFileOperationResult importResult = succeededFileOperation();
    bool editSettings(const std::function<void(ProjectInfo&)>& edit) override {
        if (!open)
            return false;
        edit(info);
        dirty = true;
        return true;
    }
    bool exportDawProject(const juce::File& destination, juce::String& error) override {
        lastExportDestination = destination;
        if (!exportSucceeds) {
            error = "refused by the test";
            return false;
        }
        return destination.replaceWithText("dawproject");
    }
    void importDawProjectAsync(const juce::File& source,
                               ProjectFileOperationCallback onComplete) override {
        lastImportSource = source;
        if (importResult.status == ProjectFileOperationStatus::Succeeded) {
            open = true;
            dirty = true;
            saveTarget = false;
            currentPath.clear();
            importResult.project = info;
            importResult.projectOpen = true;
            importResult.projectDirty = true;
        }
        onComplete(importResult);
    }
    std::vector<RecentProject> recentProjects() const override {
        return recent;
    }
    std::vector<RecoveredProject> recovered;
    bool recoverSucceeds = true;
    std::vector<RecoveredProject> recoveredProjects() override {
        return recovered;
    }
    int recoveryRetentionDays() const override {
        return 30;
    }
    ProjectRecoveryStatus recoverProject(const juce::String& id, bool discardUnsavedChanges,
                                         juce::String& error) override {
        const auto found = std::ranges::find(recovered, id, &RecoveredProject::id);
        if (found == recovered.end())
            return ProjectRecoveryStatus::NotFound;
        if (open && dirty && !discardUnsavedChanges)
            return ProjectRecoveryStatus::Conflict;
        if (!recoverSucceeds) {
            error = "refused by the test";
            return ProjectRecoveryStatus::Failed;
        }
        info = ProjectInfo{};
        info.name = found->name;
        open = true;
        dirty = true;
        saveTarget = found->originalPath.isNotEmpty();
        currentPath = found->originalPath;
        recovered.erase(found);
        return ProjectRecoveryStatus::Recovered;
    }
    bool discardRecoveredProject(const juce::String& id) override {
        return std::erase_if(recovered, [&id](const RecoveredProject& kept) {
                   return kept.id == id;
               }) > 0;
    }
    void openProjectAsync(const juce::File& source, ProjectOpenOptions options,
                          ProjectFileOperationCallback onComplete) override {
        ++openAsyncCalls;
        lastOpenSource = source;
        lastOpenOptions = std::move(options);
        if (deferOpenAsync) {
            pendingOpenCallback = std::move(onComplete);
            return;
        }
        if (openAsyncResult.status == ProjectFileOperationStatus::Succeeded) {
            open = true;
            dirty = openAsyncResult.recoveredAutosave;
            saveTarget = true;
            currentPath = source.getFullPathName();
            openAsyncResult.project = info;
            openAsyncResult.projectOpen = open;
            openAsyncResult.projectDirty = dirty;
            openAsyncResult.hasSaveTarget = saveTarget;
            openAsyncResult.path = currentPath;
        }
        onComplete(openAsyncResult);
    }
    void saveProjectAsAsync(const juce::File& destination, ProjectSaveAsOptions options,
                            ProjectFileOperationCallback onComplete) override {
        ++saveAsAsyncCalls;
        lastSaveAsDestination = destination;
        lastSaveAsOptions = std::move(options);
        if (deferSaveAsAsync) {
            pendingSaveAsCallback = std::move(onComplete);
            return;
        }
        if (saveAsAsyncResult.status == ProjectFileOperationStatus::Succeeded) {
            dirty = false;
            saveTarget = true;
            currentPath = destination.getFullPathName();
            saveAsAsyncResult.project = info;
            saveAsAsyncResult.projectOpen = open;
            saveAsAsyncResult.projectDirty = dirty;
            saveAsAsyncResult.hasSaveTarget = saveTarget;
            saveAsAsyncResult.path = currentPath;
        }
        onComplete(saveAsAsyncResult);
    }
    void setTempo(double bpm) override {
        info.tempo = bpm;
    }
    void setTimeSignature(int numerator, int denominator) override {
        info.timeSignatureNumerator = numerator;
        info.timeSignatureDenominator = denominator;
    }
    void setLoopRange(double startBeats, double endBeats) override {
        info.loopStartBeats = startBeats;
        info.loopEndBeats = endBeats;
    }
};

class MockFocusedApi : public FocusedApi {
  public:
    bool focused = false;
    juce::String focusedName;
    std::vector<juce::String> macroNames;  // index → name
    std::vector<float> macroValues;        // index → value

    struct MacroWrite {
        int idx;
        float value;
    };
    std::vector<MacroWrite> macroWrites;

    bool hasFocus() const override {
        return focused;
    }
    juce::String getFocusedName() const override {
        return focusedName;
    }
    juce::String getMacroName(int idx) const override {
        if (idx < 0 || idx >= static_cast<int>(macroNames.size()))
            return {};
        return macroNames[static_cast<size_t>(idx)];
    }
    float getMacroValue(int idx) const override {
        if (idx < 0 || idx >= static_cast<int>(macroValues.size()))
            return 0.0f;
        return macroValues[static_cast<size_t>(idx)];
    }
    void setMacroValue(int idx, float value) override {
        macroWrites.push_back({idx, value});
    }

    int engageAutoMapCalls = 0;
    int clearAutoMapCalls = 0;
    void engageAutoMap() override {
        ++engageAutoMapCalls;
    }
    void clearAutoMap() override {
        ++clearAutoMapCalls;
    }

    std::vector<int> cycleDeviceCalls;
    void cycleDevice(int direction) override {
        cycleDeviceCalls.push_back(direction);
    }
};

class MockTransportApi : public TransportApi {
  public:
    bool playing = false;
    bool recording = false;
    bool loopEnabled = false;
    double positionBeats = 0.0;

    int playCalls = 0;
    int stopCalls = 0;
    int refreshStateSourceCalls = 0;
    std::function<void(bool)> recordingChanged;

    void play() override {
        ++playCalls;
        playing = true;
    }
    void stop() override {
        ++stopCalls;
        playing = false;
        recording = false;
    }
    void setRecording(bool r) override {
        recording = r;
        if (recordingChanged)
            recordingChanged(r);
    }
    bool isPlaying() const override {
        return playing;
    }
    bool isRecording() const override {
        return recording;
    }
    bool isLoopEnabled() const override {
        return loopEnabled;
    }
    void setLoopEnabled(bool e) override {
        loopEnabled = e;
    }
    double getPositionBeats() const override {
        return positionBeats;
    }
    void setPositionBeats(double b) override {
        positionBeats = b;
    }

    /// A fixed meter, so a test that seeks by bars gets an arithmetic answer.
    /// Set it to something else to check that seeking follows the meter rather
    /// than assuming four.
    double beatsPerBar = 4.0;

    /// The last offset seekBars passed down, so a test can see what the
    /// facade's clamp did to an out-of-range one.
    mutable int lastBarOffset = 0;

    double beatsAtBarOffset(double beats, int deltaBars) const override {
        lastBarOffset = deltaBars;
        return beats + (beatsPerBar * deltaBars);
    }

    int addStateListener(StateListener listener) override {
        const auto token = nextStateListenerToken++;
        stateListeners.emplace_back(token, std::move(listener));
        return token;
    }

    void removeStateListener(int token) override {
        stateListeners.erase(
            std::remove_if(stateListeners.begin(), stateListeners.end(),
                           [token](const auto& entry) { return entry.first == token; }),
            stateListeners.end());
    }

    void refreshStateSource() override {
        ++refreshStateSourceCalls;
    }

    void notifyStateChanged() {
        const auto listeners = stateListeners;
        for (const auto& [_, listener] : listeners)
            listener();
    }

    int stateListenerCount() const {
        return static_cast<int>(stateListeners.size());
    }

  private:
    int nextStateListenerToken = 1;
    std::vector<std::pair<int, StateListener>> stateListeners;
};

class MockMidiApi : public MidiApi {
  public:
    struct Send {
        juce::String port;
        juce::MidiMessage msg;
    };
    std::vector<Send> sends;
    struct Injection {
        TrackId trackId;
        juce::MidiMessage msg;
    };
    std::vector<Injection> injections;
    std::vector<juce::String> outputPortNames;
    juce::String defaultOutputPort;

    bool sendMidi(const juce::String& port, const juce::MidiMessage& msg) override {
        sends.push_back({port, msg});
        return true;
    }
    bool sendSysEx(const juce::String& port, const juce::uint8* data, size_t numBytes) override {
        sends.push_back(
            {port, juce::MidiMessage::createSysExMessage(data, static_cast<int>(numBytes))});
        return true;
    }
    std::vector<juce::String> getOutputPortNames() const override {
        return outputPortNames;
    }
    juce::String getDefaultOutputPort() const override {
        return defaultOutputPort;
    }
    bool injectTrackMidi(TrackId trackId, const juce::MidiMessage& msg) override {
        injections.push_back({trackId, msg});
        return true;
    }
};

class MockPluginApi : public PluginApi {
  public:
    std::vector<DeviceInfo> preferred;
    std::vector<DeviceInfo> all;

    std::vector<DeviceInfo> getExternalPlugins() const override {
        return preferred;
    }
    std::vector<DeviceInfo> getAllExternalPlugins() const override {
        return all.empty() ? preferred : all;
    }
    std::optional<SequencerRuntimeContext> getStepSequencerContext(
        const ChainNodePath&) const override {
        return std::nullopt;
    }
    std::optional<SequencerRuntimeContext> getPolySequencerContext(
        const ChainNodePath&) const override {
        return std::nullopt;
    }
    juce::String applyStepSequencerPattern(const ChainNodePath&,
                                           const StepSequencerPattern&) override {
        return {};
    }
    juce::String applyPolySequencerPattern(const ChainNodePath&,
                                           const PolySequencerPattern&) override {
        return {};
    }
    juce::String applyFaustSource(const ChainNodePath&, const juce::String&, const juce::String&,
                                  bool) override {
        return {};
    }
};

class MockDeviceApi : public DeviceApi {
  public:
    std::vector<DeviceCatalogEntry> catalog;
    std::map<ChainNodePath, std::vector<DevicePresetEntry>> presets;
    std::vector<std::pair<ChainNodePath, juce::String>> appliedPresets;
    ApplyDevicePresetResult applyPresetResult{ApplyDevicePresetStatus::Applied, {}};
    struct ReplaceCall {
        ChainNodePath devicePath;
        juce::String catalogId;
        std::optional<juce::String> presetId;
    };
    std::vector<ReplaceCall> replacements;
    ReplaceDeviceResult replaceDeviceResult{ReplaceDeviceStatus::Replaced, {}, {}};
    // Live devices, keyed by the path that addresses them.
    std::map<ChainNodePath, DeviceInfo> devices;
    std::map<ChainNodePath, SidechainView> sidechains;
    std::vector<std::pair<ChainNodePath, SidechainPatch>> sidechainWrites;
    SetSidechainResult setSidechainResult{SetSidechainStatus::Applied, std::nullopt, {}};

    std::vector<DeviceCatalogEntry> getCatalog() const override {
        return catalog;
    }
    std::optional<DeviceCatalogEntry> findCatalogEntry(
        const juce::String& catalogId) const override {
        for (const auto& entry : catalog) {
            if (entry.catalogId == catalogId)
                return entry;
        }
        return std::nullopt;
    }
    const DeviceInfo* getDevice(const ChainNodePath& devicePath) const override {
        const auto it = devices.find(devicePath);
        return it != devices.end() ? &it->second : nullptr;
    }
    ChainId createPad(const ChainNodePath&, int) override {
        return INVALID_CHAIN_ID;
    }
    DeviceId setPadVoice(const ChainNodePath&, int, const juce::String&) override {
        return INVALID_DEVICE_ID;
    }
    DeviceId setPadSample(const ChainNodePath&, int, const juce::String&) override {
        return INVALID_DEVICE_ID;
    }
    bool clearPad(const ChainNodePath&, int) override {
        return false;
    }
    bool swapPads(const ChainNodePath&, int, int) override {
        return false;
    }
    bool updatePad(const ChainNodePath&, int, const PadUpdate&) override {
        return false;
    }
    std::vector<DeviceParameter> getDeviceParameters(
        const ChainNodePath& devicePath) const override {
        const auto* device = getDevice(devicePath);
        if (device == nullptr)
            return {};
        std::vector<DeviceParameter> parameters;
        for (const auto& info : device->parameters) {
            parameters.push_back({info.paramIndex, info.stableId, info.name, info.unit,
                                  info.minValue, info.maxValue,
                                  ParameterUtils::modelToRealValue({info.defaultValue}, info),
                                  ParameterUtils::modelToRealValue({info.currentValue}, info)});
        }
        return parameters;
    }
    std::vector<DevicePresetEntry> getDevicePresets(
        const ChainNodePath& devicePath) const override {
        const auto it = presets.find(devicePath);
        return it != presets.end() ? it->second : std::vector<DevicePresetEntry>{};
    }
    ApplyDevicePresetResult applyPreset(const ChainNodePath& devicePath,
                                        const juce::String& presetId) override {
        if (!devices.contains(devicePath))
            return {ApplyDevicePresetStatus::DeviceNotFound, {}};
        appliedPresets.emplace_back(devicePath, presetId);
        return applyPresetResult;
    }
    ReplaceDeviceResult replaceDevice(
        const ChainNodePath& devicePath, const juce::String& catalogId,
        const std::optional<juce::String>& presetId = std::nullopt) override {
        if (!devices.contains(devicePath))
            return {ReplaceDeviceStatus::DeviceNotFound, {}, {}};
        replacements.push_back({devicePath, catalogId, presetId});
        return replaceDeviceResult;
    }

    std::vector<ModInfo> getDeviceMods(const ChainNodePath& path) const override {
        const auto* device = getDevice(path);
        return device && !path.isPostFx() ? device->mods : std::vector<ModInfo>{};
    }
    std::vector<MacroInfo> getDeviceMacros(const ChainNodePath& path) const override {
        const auto* device = getDevice(path);
        return device && !path.isPostFx() ? device->macros : std::vector<MacroInfo>{};
    }
    ModId createDeviceMod(const ChainNodePath& path, ModType type, LFOWaveform waveform) override {
        auto it = devices.find(path);
        if (it == devices.end() || path.isPostFx())
            return INVALID_MOD_ID;
        auto& mods = it->second.mods;
        const auto id = static_cast<ModId>(mods.size());
        mods.emplace_back(id);
        mods.back().setType(type);
        mods.back().waveform = waveform;
        mods.back().name = ModInfo::getDefaultName(id, type);
        return id;
    }
    bool updateDeviceMod(const ChainNodePath& path, ModId id,
                         const DeviceModUpdate& update) override {
        auto it = devices.find(path);
        if (it == devices.end() || path.isPostFx() || id < 0 ||
            id >= static_cast<int>(it->second.mods.size()))
            return false;
        auto& mod = it->second.mods[static_cast<size_t>(id)];
        if (update.type)
            mod.setType(*update.type);
        if (update.name)
            mod.name = *update.name;
        if (update.waveform)
            mod.waveform = *update.waveform;
        if (update.rate)
            mod.rate = *update.rate;
        if (update.enabled)
            mod.enabled = *update.enabled;
        if (update.tempoSync)
            mod.tempoSync = *update.tempoSync;
        if (update.syncDivision)
            mod.syncDivision = *update.syncDivision;
        if (update.oneShot)
            mod.oneShot = *update.oneShot;
        if (update.attackMs)
            mod.envAttackMs = *update.attackMs;
        if (update.decayMs)
            mod.envDecayMs = *update.decayMs;
        if (update.sustain)
            mod.envSustain = *update.sustain;
        if (update.releaseMs)
            mod.envReleaseMs = *update.releaseMs;
        return true;
    }
    bool removeDeviceMod(const ChainNodePath& path, ModId id) override {
        auto it = devices.find(path);
        if (it == devices.end() || path.isPostFx() || id < 0 ||
            id >= static_cast<int>(it->second.mods.size()))
            return false;
        auto& mods = it->second.mods;
        mods.erase(mods.begin() + id);
        for (int i = id; i < static_cast<int>(mods.size()); ++i)
            mods[static_cast<size_t>(i)].id = i;
        return true;
    }
    bool mayLink(const ChainNodePath& path, int index) const {
        const auto* device = getDevice(path);
        if (device == nullptr || path.isPostFx() ||
            !std::ranges::contains(device->parameters, index, &ParameterInfo::paramIndex))
            return false;
        return device->format == PluginFormat::Internal ||
               std::ranges::contains(device->aiSoundDesignerParameters, index);
    }
    bool linkDeviceMod(const ChainNodePath& path, ModId id, int index, float amount,
                       bool bipolar) override {
        auto it = devices.find(path);
        if (it == devices.end() || id < 0 || id >= static_cast<int>(it->second.mods.size()) ||
            !mayLink(path, index) || !std::isfinite(amount) || amount < -1 || amount > 1)
            return false;
        auto& mod = it->second.mods[static_cast<size_t>(id)];
        const auto target = ControlTarget::pluginParam(path, index);
        if (auto* link = mod.getLink(target)) {
            link->amount = amount;
            link->bipolar = bipolar;
        } else {
            mod.links.push_back({target, amount, bipolar, true});
        }
        return true;
    }
    bool unlinkDeviceMod(const ChainNodePath& path, ModId id, int index) override {
        auto it = devices.find(path);
        if (it == devices.end() || id < 0 || id >= static_cast<int>(it->second.mods.size()))
            return false;
        auto& mod = it->second.mods[static_cast<size_t>(id)];
        const auto target = ControlTarget::pluginParam(path, index);
        if (mod.getLink(target) == nullptr)
            return false;
        mod.removeLink(target);
        return true;
    }
    bool setDeviceMacroValue(const ChainNodePath& path, int index, float value) override {
        auto it = devices.find(path);
        if (it == devices.end() || path.isPostFx() || index < 0 ||
            index >= static_cast<int>(it->second.macros.size()) || !std::isfinite(value) ||
            value < 0 || value > 1)
            return false;
        it->second.macros[static_cast<size_t>(index)].value = value;
        return true;
    }
    bool linkDeviceMacro(const ChainNodePath& path, int macroIndex, int index, float amount,
                         bool bipolar) override {
        auto it = devices.find(path);
        if (it == devices.end() || macroIndex < 0 ||
            macroIndex >= static_cast<int>(it->second.macros.size()) || !mayLink(path, index) ||
            !std::isfinite(amount) || amount < -1 || amount > 1)
            return false;
        auto& macro = it->second.macros[static_cast<size_t>(macroIndex)];
        const auto target = ControlTarget::pluginParam(path, index);
        if (auto* link = macro.getLink(target)) {
            link->amount = amount;
            link->bipolar = bipolar;
        } else {
            macro.links.push_back({target, amount, bipolar});
        }
        return true;
    }
    bool unlinkDeviceMacro(const ChainNodePath& path, int macroIndex, int index) override {
        auto it = devices.find(path);
        if (it == devices.end() || macroIndex < 0 ||
            macroIndex >= static_cast<int>(it->second.macros.size()))
            return false;
        auto& macro = it->second.macros[static_cast<size_t>(macroIndex)];
        const auto target = ControlTarget::pluginParam(path, index);
        if (macro.getLink(target) == nullptr)
            return false;
        macro.removeLink(target);
        return true;
    }

    // Recorded mutations, for asserting what a caller invoked.
    struct AddRecord {
        ChainNodePath parentPath;
        juce::String catalogId;
        int index = -1;
    };
    std::vector<AddRecord> added;
    std::vector<ChainNodePath> removed;
    std::vector<std::pair<ChainNodePath, int>> moved;
    std::vector<std::pair<ChainNodePath, bool>> bypassed;
    std::vector<std::tuple<ChainNodePath, int, float>> parameterWrites;
    DeviceId nextDeviceId = 1;

    DeviceId addDevice(const ChainNodePath& parentPath, const juce::String& catalogId,
                       int index) override {
        if (!findCatalogEntry(catalogId).has_value())
            return INVALID_DEVICE_ID;
        added.push_back({parentPath, catalogId, index});
        return nextDeviceId++;
    }
    bool removeDevice(const ChainNodePath& devicePath) override {
        if (getDevice(devicePath) == nullptr)
            return false;
        removed.push_back(devicePath);
        return true;
    }
    bool moveDevice(const ChainNodePath& devicePath, int toIndex) override {
        if (toIndex < 0 || getDevice(devicePath) == nullptr)
            return false;
        moved.emplace_back(devicePath, toIndex);
        return true;
    }
    bool setDeviceBypassed(const ChainNodePath& devicePath, bool value) override {
        const auto it = devices.find(devicePath);
        if (it == devices.end())
            return false;
        it->second.bypassed = value;
        if (value)
            it->second.deltaSolo = false;
        bypassed.emplace_back(devicePath, value);
        return true;
    }
    bool updateInsert(const ChainNodePath& devicePath, const InsertUpdate&) override {
        return devices.contains(devicePath);
    }
    std::optional<SidechainView> getSidechain(const ChainNodePath& ownerPath) const override {
        const auto found = sidechains.find(ownerPath);
        return found == sidechains.end() ? std::nullopt
                                         : std::optional<SidechainView>{found->second};
    }
    std::vector<SidechainView> getSidechains(
        std::optional<TrackId> trackId = std::nullopt) const override {
        std::vector<SidechainView> result;
        for (const auto& [path, sidechain] : sidechains)
            if (!trackId || path.trackId == *trackId)
                result.push_back(sidechain);
        return result;
    }
    SetSidechainResult setSidechain(const ChainNodePath& ownerPath,
                                    const SidechainPatch& patch) override {
        sidechainWrites.emplace_back(ownerPath, patch);
        return setSidechainResult;
    }
    bool setDeviceParameter(const ChainNodePath& devicePath, int paramIndex, float value) override {
        const auto it = devices.find(devicePath);
        if (it == devices.end())
            return false;
        for (auto& info : it->second.parameters) {
            if (info.paramIndex != paramIndex)
                continue;
            if (value < info.minValue || value > info.maxValue)
                return false;
            // The live manager updates the model synchronously — and stores the
            // model-domain value, which for a configured external parameter is
            // TE-native, not the display value the caller sent.
            const auto model = ParameterUtils::realToModelValue(value, info);
            info.currentValue = model.value;
            parameterWrites.emplace_back(devicePath, paramIndex, model.value);
            return true;
        }
        return false;
    }

    // Mirrors the live semantics: each provided list replaces that selection
    // on the stored device, exactly what refreshLiveDevices would produce.
    std::vector<std::pair<ChainNodePath, DeviceParameterConfigUpdate>> configUpdates;

    bool setDeviceParameterConfig(const ChainNodePath& devicePath,
                                  const DeviceParameterConfigUpdate& update) override {
        const auto it = devices.find(devicePath);
        if (it == devices.end())
            return false;
        auto& device = it->second;
        if (device.format == PluginFormat::Internal)
            return false;
        const auto count = static_cast<int>(device.parameters.size());
        for (const auto* indices :
             {&update.visibleParameters, &update.miniMixerParameters, &update.aiAgentParameters}) {
            if (!indices->has_value())
                continue;
            for (const int index : **indices) {
                if (index < 0 || index >= count)
                    return false;
            }
        }
        if (update.parameterOverrides) {
            for (const auto& override_ : *update.parameterOverrides) {
                if (override_.index < 0 || override_.index >= count)
                    return false;
                const auto& info = device.parameters[static_cast<size_t>(override_.index)];
                if (override_.minValue.value_or(info.minValue) >=
                    override_.maxValue.value_or(info.maxValue))
                    return false;
            }
        }
        if (update.visibleParameters)
            device.visibleParameters = *update.visibleParameters;
        if (update.miniMixerParameters)
            device.miniMixerParameters = *update.miniMixerParameters;
        if (update.aiAgentParameters)
            device.aiSoundDesignerParameters = *update.aiAgentParameters;
        if (update.aiPrompt)
            device.aiSoundDesignerPrompt = *update.aiPrompt;
        if (update.parameterOverrides) {
            for (const auto& override_ : *update.parameterOverrides) {
                auto& info = device.parameters[static_cast<size_t>(override_.index)];
                if (override_.unit)
                    info.unit = *override_.unit;
                if (override_.scale)
                    info.scale = *override_.scale;
                if (override_.minValue)
                    info.minValue = *override_.minValue;
                if (override_.maxValue)
                    info.maxValue = *override_.maxValue;
                if (override_.choices)
                    info.choices = *override_.choices;
            }
        }
        configUpdates.emplace_back(devicePath, update);
        return true;
    }

    std::vector<ChainNodePath> openedEditors;

    bool openDeviceEditor(const ChainNodePath& devicePath) override {
        if (getDevice(devicePath) == nullptr)
            return false;
        openedEditors.push_back(devicePath);
        return true;
    }
};

class MockGrooveApi : public GrooveApi {
  public:
    juce::StringArray names;

    bool upsertTemplate(const juce::String& name, int, bool, const std::vector<float>&) override {
        names.addIfNotAlreadyThere(name);
        return true;
    }
    juce::StringArray getTemplateNames() const override {
        return names;
    }
    std::optional<sdk::sequencer::TimeBend> timeBend(const juce::String& name,
                                                     float strength) const override {
        if (!names.contains(name))
            return std::nullopt;
        auto bend = sdk::sequencer::makeTimeBend(sdk::sequencer::TimeBendShape::Rush);
        bend.on = true;
        bend.amount = strength;
        return bend;
    }
};

/// A machine with a few audio interfaces, MIDI ports and a plug-in scan that never ends
/// by itself. A test fills in what it has and reads back what it was told.
class MockSettingsApi : public SettingsApi {
  public:
    struct Interface {
        juce::String backend;
        juce::String name;
        int inputs = 0;
        int outputs = 0;
    };
    std::vector<Interface> interfaces;
    juce::StringArray singleInterfaceBackends;
    /// `available`, `backends` and `chosen` are the test's; the lists are worked out.
    AudioDeviceView device;
    /// Settings the interface refuses to open, and what it says.
    std::optional<AudioIOSettings> refused;
    juce::String refusal = "device refused";
    std::vector<AudioIOSettings> applied;
    int controlPanelsOpened = 0;

    MidiPortsView ports;
    /** An output another program holds: it cannot be opened. */
    juce::String busyOutput;
    PluginScanView scan;
    std::vector<PluginScanOptions> optionsSet;

    AudioDeviceView audioDevice() override {
        auto view = device;
        if (!view.available)
            return view;
        const juce::String backend(view.chosen.backend);
        view.singleInterface = isSingleInterfaceBackend(backend);
        view.inputInterfaces = audioInterfaces(backend, true);
        view.outputInterfaces = audioInterfaces(backend, false);
        view.inputChannelNames = channelNames(backend, view.chosen.inputInterface, true);
        view.outputChannelNames = channelNames(backend, view.chosen.outputInterface, false);
        return view;
    }
    juce::StringArray audioInterfaces(const juce::String& backend, bool inputs) override {
        juce::StringArray names;
        for (const auto& entry : interfaces)
            if (entry.backend == backend && (inputs ? entry.inputs : entry.outputs) > 0)
                names.add(entry.name);
        return names;
    }
    juce::String defaultAudioInterface(const juce::String& backend, bool inputs) override {
        return audioInterfaces(backend, inputs)[0];
    }
    bool isSingleInterfaceBackend(const juce::String& backend) override {
        return singleInterfaceBackends.contains(backend);
    }
    int audioChannelCount(const juce::String& backend, const juce::String& interfaceName,
                          bool inputs) override {
        return channelNames(backend, interfaceName, inputs).size();
    }
    juce::String applyAudioDevice(const AudioIOSettings& settings) override {
        applied.push_back(settings);
        if (refused && settings == *refused) {
            device.open = false;
            return refusal;
        }
        device.chosen = settings;
        device.open = true;
        device.openInterface = settings.outputInterface;
        return {};
    }
    void setPreviewOutputChannel(int channel) override {
        device.previewOutputChannel = channel;
    }
    bool setAudioChannelName(bool inputs, int firstChannel, bool stereo,
                             const juce::String& name) override {
        if ((inputs ? device.chosen.inputInterface : device.chosen.outputInterface).empty())
            return false;
        (inputs ? device.inputUserNames : device.outputUserNames)
            .setName(firstChannel, stereo, name.toStdString());
        return true;
    }
    bool openAudioControlPanel() override {
        if (!device.hasControlPanel)
            return false;
        ++controlPanelsOpened;
        return true;
    }

    MidiPortsView midiPorts() override {
        return ports;
    }
    bool setMidiInputEnabled(const juce::String& id, bool enabled) override {
        for (auto& port : ports.inputs) {
            if (port.id == id) {
                port.enabled = enabled;
                return true;
            }
        }
        return false;
    }
    bool setDefaultMidiOutput(const juce::String& id) override {
        if (id.isNotEmpty() && id == busyOutput) {
            ports.defaultOutput = {};
            return false;
        }
        ports.defaultOutput = id;
        return true;
    }

    PluginScanView pluginScan() override {
        return scan;
    }
    bool startPluginScan(bool newOnly) override {
        if (scan.scanning)
            return false;
        scan.scanning = true;
        scan.newOnly = newOnly;
        return true;
    }
    void cancelPluginScan() override {
        scan.scanning = false;
        scan.newOnly.reset();
    }
    void setPluginScanOptions(const PluginScanOptions& options) override {
        optionsSet.push_back(options);
        if (options.scanOnStartup)
            scan.scanOnStartup = *options.scanOnStartup;
        if (options.customPaths)
            scan.customPaths = *options.customPaths;
        if (options.excludedPaths) {
            scan.excluded.clear();
            for (const auto& path : *options.excludedPaths)
                scan.excluded.push_back({path, "unknown", {}});
        }
    }

    /// The models as a test set them up; a download stays on its way until it is cancelled.
    std::vector<ModelView> modelList;
    /// What download, cancel and remove answer instead of doing anything, when set.
    std::optional<ModelChange> modelAnswer;
    juce::StringArray modelCalls;

    std::vector<ModelView> models() override {
        return modelList;
    }
    ModelChange downloadModel(const juce::String& id, const juce::String& folder) override {
        modelCalls.add("download " + id + (folder.isEmpty() ? juce::String() : " into " + folder));
        return changeModel(id, [](ModelView& model) {
            model.state = "downloading";
            model.bytesTotal = model.sizeBytes;
        });
    }
    ModelChange cancelModelDownload(const juce::String& id) override {
        modelCalls.add("cancel " + id);
        return changeModel(id, [](ModelView& model) {
            model.state = "idle";
            model.bytesDone = 0;
            model.bytesTotal = 0;
        });
    }
    ModelChange removeModel(const juce::String& id) override {
        modelCalls.add("remove " + id);
        return changeModel(id, [](ModelView& model) {
            model.installed = false;
            model.removable = false;
        });
    }

  private:
    template <typename Change> ModelChange changeModel(const juce::String& id, Change change) {
        if (modelAnswer)
            return *modelAnswer;
        const auto found = std::ranges::find(modelList, id, &ModelView::id);
        if (found == modelList.end())
            return {ModelChange::Status::NotFound, "there is no model " + id};
        change(*found);
        return {ModelChange::Status::Done, {}};
    }

    juce::StringArray channelNames(const juce::String& backend, const juce::String& interfaceName,
                                   bool inputs) const {
        juce::StringArray names;
        for (const auto& entry : interfaces) {
            if (entry.backend != backend || entry.name != interfaceName)
                continue;
            for (int channel = 0; channel < (inputs ? entry.inputs : entry.outputs); ++channel)
                names.add(juce::String(inputs ? "In " : "Out ") + juce::String(channel + 1));
        }
        return names;
    }
};

// ---- composite -------------------------------------------------------

/// A timeline 64 beats long with the window's rules: a first punch region switches both
/// ends on, two markers never share a place, and markers stay in order.
class MockTimelineApi : public TimelineApi {
  public:
    bool attached = true;
    MetronomeState metronomeState;
    PunchState punchState;
    std::vector<TimelineMarkerInfo> markerList;
    int nextMarkerId = 1;
    double lengthBeats = 64.0;

    bool available() const override {
        return attached;
    }
    MetronomeState metronome() const override {
        return metronomeState;
    }
    void setMetronome(const MetronomeState& state) override {
        metronomeState = state;
    }
    PunchState punch() const override {
        return punchState;
    }
    void setPunchRegion(double startBeats, double endBeats) override {
        const bool first = !punchState.hasRegion || (!punchState.inEnabled && !punchState.outEnabled);
        punchState.hasRegion = true;
        punchState.startBeats = std::clamp(startBeats, 0.0, lengthBeats);
        punchState.endBeats = std::clamp(endBeats, 0.0, lengthBeats);
        if (first)
            punchState.inEnabled = punchState.outEnabled = true;
    }
    void setPunchEnabled(bool inEnabled, bool outEnabled) override {
        if (!punchState.hasRegion)
            return;
        punchState.inEnabled = inEnabled;
        punchState.outEnabled = outEnabled;
    }
    void clearPunch() override {
        punchState = {};
    }
    std::vector<TimelineMarkerInfo> markers() const override {
        return markerList;
    }
    int addMarker(double positionBeats, const juce::String& name,
                  std::optional<std::uint32_t> colourArgb) override {
        const auto position = std::clamp(positionBeats, 0.0, lengthBeats);
        for (const auto& marker : markerList)
            if (std::abs(marker.positionBeats - position) < 1e-6)
                return marker.id;
        TimelineMarkerInfo marker;
        marker.id = nextMarkerId++;
        marker.positionBeats = position;
        marker.name = name.isNotEmpty() ? name : "Marker " + juce::String(marker.id);
        if (colourArgb)
            marker.colourArgb = *colourArgb;
        markerList.push_back(marker);
        sortMarkers();
        return marker.id;
    }
    bool updateMarker(const TimelineMarkerInfo& marker) override {
        const auto found = std::ranges::find(markerList, marker.id, &TimelineMarkerInfo::id);
        if (found == markerList.end())
            return false;
        *found = marker;
        found->positionBeats = std::clamp(marker.positionBeats, 0.0, lengthBeats);
        sortMarkers();
        return true;
    }
    bool removeMarker(int markerId) override {
        return std::erase_if(markerList, [markerId](const TimelineMarkerInfo& marker) {
                   return marker.id == markerId;
               }) > 0;
    }

    struct Ripple {
        TimeRipple kind;
        double startBeat;
        double endBeat;
    };
    std::vector<Ripple> ripples;
    std::vector<int> appliedLengths;
    void rippleMarkers(TimeRipple ripple, double startBeat, double endBeat) override {
        ripples.push_back({ripple, startBeat, endBeat});
    }
    void applyTimelineLength(int bars) override {
        appliedLengths.push_back(bars);
    }

  private:
    void sortMarkers() {
        std::ranges::sort(markerList, {}, &TimelineMarkerInfo::positionBeats);
    }
};

/// A library of a few rows kept in memory. Searching it is a plain scan: the tests are of
/// what the Remote API asks and answers, not of the query engine.
class MockMediaApi : public MediaApi {
  public:
    MediaLibraryView view;
    std::vector<media::QueryResult> rows;
    std::vector<std::string> favoritePaths;
    std::vector<MediaIndexRequest> indexRequests;
    std::optional<MediaQuery> lastQuery;
    /// What a ranked search refuses with, when not empty.
    juce::String rankedRefusal;
    int rankedCalls = 0;

    media::QueryResult& add(std::int64_t id, const std::string& path, const std::string& family,
                            std::vector<std::string> tags = {}) {
        media::QueryResult row;
        row.fileId = id;
        row.path = path;
        row.kind = "audio";
        row.family = family;
        row.shape = "one-shot";
        row.tags = std::move(tags);
        row.score = std::numeric_limits<float>::quiet_NaN();
        rows.push_back(std::move(row));
        view.available = true;
        view.totalFiles = static_cast<int>(rows.size());
        return rows.back();
    }

    MediaLibraryView library() override {
        view.totalFiles = static_cast<int>(rows.size());
        return view;
    }

    MediaPage search(const MediaQuery& query) override {
        lastQuery = query;
        std::vector<media::QueryResult> matching;
        for (const auto& row : rows)
            if (passes(row, query))
                matching.push_back(row);
        MediaPage page;
        if (!query.text)
            page.total = static_cast<int>(matching.size());
        for (int index = query.offset;
             index < static_cast<int>(matching.size()) && index < query.offset + query.limit;
             ++index)
            page.items.push_back(matching[static_cast<std::size_t>(index)]);
        return page;
    }

    MediaPage searchRanked(const MediaQuery& query, const std::atomic_bool&,
                           juce::String& refusal) override {
        ++rankedCalls;
        lastQuery = query;
        if (rankedRefusal.isNotEmpty()) {
            refusal = rankedRefusal;
            return {};
        }
        MediaPage page;
        page.semantic = true;
        for (const auto& row : rows) {
            if (query.similarTo && row.fileId == *query.similarTo)
                continue;
            page.items.push_back(row);
            page.items.back().score = 0.5F;
            if (static_cast<int>(page.items.size()) == query.limit)
                break;
        }
        return page;
    }

    std::vector<std::string> tags(const std::string& prefix, int limit) override {
        std::vector<std::string> found;
        for (const auto& row : rows)
            for (const auto& tag : row.tags)
                if (tag.starts_with(prefix) && std::ranges::find(found, tag) == found.end() &&
                    static_cast<int>(found.size()) < limit)
                    found.push_back(tag);
        return found;
    }

    std::vector<media::QueryResult> items(const std::vector<std::int64_t>& fileIds) override {
        std::vector<media::QueryResult> found;
        for (const auto fileId : fileIds)
            if (auto* row = find(fileId))
                found.push_back(*row);
        return found;
    }

    int update(const std::vector<std::int64_t>& fileIds,
               const media::BulkEditableMediaUpdate& update,
               const std::optional<std::string>& displayName) override {
        int changed = 0;
        for (const auto fileId : fileIds) {
            auto* row = find(fileId);
            if (row == nullptr)
                continue;
            if (update.family)
                row->family = *update.family;
            if (update.shape)
                row->shape = *update.shape;
            if (update.bpm)
                row->bpm = update.bpm;
            if (update.keyRoot)
                row->keyRoot = update.keyRoot;
            if (update.keyScale)
                row->keyScale = update.keyScale;
            if (update.tags)
                row->tags = *update.tags;
            if (displayName)
                row->displayName = displayName->empty() ? std::nullopt : displayName;
            row->userEdited = true;
            ++changed;
        }
        if (changed > 0)
            ++view.revision;
        return changed;
    }

    int resetToDetected(const std::vector<std::int64_t>& fileIds) override {
        int changed = 0;
        for (const auto fileId : fileIds)
            if (auto* row = find(fileId); row != nullptr && row->userEdited) {
                row->userEdited = false;
                row->bpm.reset();
                ++changed;
            }
        return changed;
    }

    int remove(const std::vector<std::int64_t>& fileIds) override {
        return static_cast<int>(std::erase_if(rows, [&](const media::QueryResult& row) {
            return std::ranges::find(fileIds, row.fileId) != fileIds.end();
        }));
    }

    bool folderIndexed(const juce::File& folder) override {
        return std::ranges::any_of(rows, [&](const media::QueryResult& row) {
            return juce::File(juce::String(row.path.string())).isAChildOf(folder);
        });
    }

    int removeFolder(const juce::File& folder) override {
        return static_cast<int>(std::erase_if(rows, [&](const media::QueryResult& row) {
            return juce::File(juce::String(row.path.string())).isAChildOf(folder);
        }));
    }

    bool startIndex(const MediaIndexRequest& request) override {
        if (view.indexing)
            return false;
        indexRequests.push_back(request);
        view.indexing = MediaIndexProgress{.folder = request.folder.getFullPathName(),
                                           .mode = request.mode,
                                           .stage = "scan"};
        return true;
    }

    bool cancelIndex() override {
        if (!view.indexing)
            return false;
        view.last = MediaIndexOutcome{.folder = view.indexing->folder,
                                      .mode = view.indexing->mode,
                                      .cancelled = true};
        view.indexing.reset();
        return true;
    }

    std::vector<std::string> favorites() override {
        return favoritePaths;
    }

    void setFavorites(const std::vector<std::string>& paths) override {
        favoritePaths = paths;
    }

  private:
    media::QueryResult* find(std::int64_t fileId) {
        const auto found = std::ranges::find(rows, fileId, &media::QueryResult::fileId);
        return found == rows.end() ? nullptr : &*found;
    }

    static bool passes(const media::QueryResult& row, const MediaQuery& query) {
        const auto& filters = query.filters;
        if (filters.kind && row.kind != *filters.kind)
            return false;
        if (filters.family && row.family != *filters.family)
            return false;
        if (filters.shape && row.shape != *filters.shape)
            return false;
        if (filters.bpmMin && (!row.bpm || *row.bpm < *filters.bpmMin))
            return false;
        if (filters.bpmMax && (!row.bpm || *row.bpm > *filters.bpmMax))
            return false;
        if (filters.tags && std::ranges::find(row.tags, *filters.tags) == row.tags.end())
            return false;
        if (query.text && row.path.string().find(*query.text) == std::string::npos)
            return false;
        return true;
    }
};

/** An AI console that answers nothing: it records what it was sent and stays "thinking". */
class MockChatApi : public ChatApi {
  public:
    bool available = true;
    bool busy = false;
    std::vector<ChatBlock> blocks;
    std::int64_t revision = 1;
    /// What send() answers instead of sending, when set.
    std::string refusal;
    std::vector<std::string> sent;
    int cancels = 0;
    int clears = 0;

    /// Empty for a MAGDA without the AI settings.
    std::optional<AiSettings> settings = defaultSettings();
    std::vector<AiSettingsPatch> patches;
    std::string settingsProblem;
    std::string loadProblem;

    static AiSettings defaultSettings() {
        AiSettings result;
        result.preset = "local_embedded";
        result.presets = {{"local_embedded", "Local (Embedded)"},
                          {"cloud_anthropic", "Cloud (Anthropic)"},
                          {"hybrid_speed", "Hybrid - Optimize for Speed", true}};
        result.providers = {{"openai_chat", "OpenAI", false, {"gpt-5"}},
                            {"anthropic", "Anthropic", false, {"claude-opus-5"}}};
        result.agentProviders = {"openai_chat", "anthropic", "llama_local"};
        result.agents = {{"command", "llama_local", ""}, {"music", "llama_local", ""}};
        result.localServerUrl = "http://localhost:11434/v1";
        return result;
    }

    ChatView chat() override {
        ChatView view;
        view.available = available;
        if (!available)
            return view;
        view.busy = busy;
        view.activity = busy ? "Thinking" : "";
        view.blocks = blocks;
        view.revision = revision;
        view.status = "Mock model";
        return view;
    }
    std::vector<ChatCommand> commands() override {
        return {{"theme", "Design a colour theme", "/theme <description>"},
                {"groove", "Write with a groove", "/groove <name> <request>"}};
    }
    std::string send(const std::string& text) override {
        if (!refusal.empty())
            return refusal;
        sent.push_back(text);
        blocks.push_back({true, text, false, false, ""});
        blocks.push_back({false, "Thinking", true, false, ""});
        busy = true;
        ++revision;
        return {};
    }
    void cancel() override {
        ++cancels;
        busy = false;
        blocks.push_back({false, "[cancelled]", false, false, ""});
        ++revision;
    }
    void clear() override {
        ++clears;
        busy = false;
        blocks.clear();
        ++revision;
    }

    std::optional<AiSettings> aiSettings() override {
        return settings;
    }
    std::string updateAiSettings(const AiSettingsPatch& patch) override {
        if (!settingsProblem.empty())
            return settingsProblem;
        patches.push_back(patch);
        if (patch.preset)
            settings->preset = *patch.preset;
        if (patch.cloudPreset)
            settings->cloudPreset = *patch.cloudPreset;
        if (!patch.agents.empty()) {
            settings->preset = "advanced";
            settings->agents = patch.agents;
        }
        for (const auto& [provider, key] : patch.keys)
            for (auto& known : settings->providers)
                if (known.id == provider)
                    known.hasKey = !key.empty();
        if (patch.localServerUrl)
            settings->localServerUrl = *patch.localServerUrl;
        if (patch.localServerModel)
            settings->localServerModel = *patch.localServerModel;
        if (patch.localServerKey)
            settings->localServerHasKey = !patch.localServerKey->empty();
        if (patch.embeddedModelPath)
            settings->embeddedModelPath = *patch.embeddedModelPath;
        if (patch.toolLoop)
            settings->toolLoop = *patch.toolLoop;
        return {};
    }
    std::string setEmbeddedModelLoaded(bool loaded) override {
        if (!loadProblem.empty())
            return loadProblem;
        settings->embeddedModelLoading = loaded;
        settings->embeddedModelLoaded = false;
        return {};
    }

    /// What a test or a probe answers instead of starting, when set.
    std::string probeProblem;
    /// The key a test was given (nothing for the stored one), and the address a probe asked.
    std::vector<std::pair<std::string, std::optional<std::string>>> tested;
    std::vector<std::optional<std::string>> probed;

    std::string testAiProvider(const std::string& provider,
                               const std::optional<std::string>& key) override {
        if (!probeProblem.empty())
            return probeProblem;
        tested.emplace_back(provider, key);
        for (auto& known : settings->providers)
            if (known.id == provider)
                known.test = {"running", ""};
        return {};
    }
    std::string probeLocalServer(const std::optional<std::string>& url,
                                 const std::optional<std::string>&) override {
        if (!probeProblem.empty())
            return probeProblem;
        probed.push_back(url);
        settings->localServerProbe = {"running", ""};
        return {};
    }
};

/** Controllers and bindings held in plain lists; a learn stays armed until it is cancelled. */
class MockControllersApi : public ControllersApi {
  public:
    ControllersView view;
    BindingsView bound;
    MidiLearnView learning;
    /// What add and update answer instead of doing anything, when set.
    juce::String problem;
    std::vector<ControlTarget> cleared;
    /// What importProfile answers; an Imported one is listed too.
    ProfileImport importAnswer{ProfileImport::Status::Imported, "imported.profile", {}};
    juce::File importedFile;
    bool importedOverwrite = false;

    ControllersView controllers() override {
        return view;
    }
    ProfileImport importProfile(const juce::File& file, bool overwrite) override {
        importedFile = file;
        importedOverwrite = overwrite;
        if (importAnswer.status == ProfileImport::Status::Imported) {
            view.profiles.push_back({importAnswer.profileId, "Test", importAnswer.profileId, 1});
            ++view.revision;
        }
        return importAnswer;
    }
    BindingUpdateStatus updateBinding(const juce::String& id, const BindingEdit& edit) override {
        for (auto& row : bound.bindings) {
            if (row.id != id)
                continue;
            if (row.targetKind == "resolver")
                return BindingUpdateStatus::OfProfile;
            const auto before = std::tuple(row.mode, row.min, row.max, row.curve);
            row.mode = edit.mode.value_or(row.mode);
            row.min = edit.min.value_or(row.min);
            row.max = edit.max.value_or(row.max);
            row.curve = edit.curve.value_or(row.curve);
            if (before == std::tuple(row.mode, row.min, row.max, row.curve))
                return BindingUpdateStatus::Unchanged;
            ++bound.revision;
            return BindingUpdateStatus::Updated;
        }
        return BindingUpdateStatus::NotFound;
    }
    juce::String addController(const juce::String& profileId, const juce::String& inputPort,
                               juce::String& newId) override {
        if (problem.isNotEmpty())
            return problem;
        ControllerView row;
        row.id = "c" + juce::String(static_cast<int>(view.controllers.size()) + 1);
        row.name = profileId;
        row.profileId = profileId;
        row.inputPort = inputPort;
        row.enabled = true;
        view.controllers.push_back(row);
        ++view.revision;
        newId = row.id;
        return {};
    }
    juce::String updateController(const juce::String& id,
                                  const std::optional<juce::String>& inputPort,
                                  const std::optional<bool>& enabled) override {
        if (problem.isNotEmpty())
            return problem;
        for (auto& row : view.controllers) {
            if (row.id != id)
                continue;
            if (inputPort)
                row.inputPort = *inputPort;
            if (enabled)
                row.enabled = *enabled;
            ++view.revision;
            return {};
        }
        return "there is no controller " + id;
    }
    bool removeController(const juce::String& id) override {
        const auto removed =
            std::erase_if(view.controllers, [&](const auto& row) { return row.id == id; });
        return removed > 0;
    }
    BindingsView bindings() override {
        return bound;
    }
    bool removeBinding(const juce::String& id) override {
        const auto removed =
            std::erase_if(bound.bindings, [&](const auto& row) { return row.id == id; });
        return removed > 0;
    }
    int clearBindings(const ControlTarget& target) override {
        cleared.push_back(target);
        const auto removed = std::erase_if(
            bound.bindings, [&](const auto& row) { return row.target && *row.target == target; });
        return static_cast<int>(removed);
    }
    /// The scripts as a test set them up; every change answers scriptAnswer and is noted.
    ControllerScriptsView scriptsView;
    ScriptChange scriptAnswer{ScriptChange::Status::Done, {}};
    juce::StringArray scriptCalls;

    ControllerScriptsView scripts() override {
        return scriptsView;
    }
    ScriptChange activateScript(const juce::String& name) override {
        scriptCalls.add("activate " + name);
        if (scriptAnswer.status == ScriptChange::Status::Done) {
            scriptsView.active = name;
            for (auto& script : scriptsView.scripts)
                script.active = script.name == name;
        }
        return scriptAnswer;
    }
    ScriptChange deactivateScript() override {
        scriptCalls.add("deactivate");
        if (scriptAnswer.status == ScriptChange::Status::Done) {
            scriptsView.active = {};
            for (auto& script : scriptsView.scripts)
                script.active = false;
        }
        return scriptAnswer;
    }
    ScriptChange reloadScript() override {
        scriptCalls.add("reload");
        return scriptAnswer;
    }
    ScriptChange setScriptPorts(const juce::String& name,
                                const std::optional<juce::String>& midiOutputPort,
                                const std::optional<juce::String>& dawInputPort) override {
        scriptCalls.add("ports " + name + " out=" + midiOutputPort.value_or("(kept)") +
                        " in=" + dawInputPort.value_or("(kept)"));
        return scriptAnswer;
    }
    ScriptChange importScript(const juce::File& file, bool overwrite) override {
        scriptCalls.add("import " + file.getFileName() + (overwrite ? " overwrite" : ""));
        return scriptAnswer;
    }
    ScriptChange setFactoryScriptEnabled(const juce::String& name, bool enabled) override {
        scriptCalls.add(juce::String(enabled ? "enable " : "disable ") + name);
        return scriptAnswer;
    }
    ScriptChange removeScript(const juce::String& name) override {
        scriptCalls.add("remove " + name);
        return scriptAnswer;
    }

    MidiLearnView learn() override {
        return learning;
    }
    void beginLearn(const ControlTarget& target, const juce::String& name) override {
        learning.learning = true;
        learning.target = target;
        learning.name = name;
    }
    bool cancelLearn() override {
        const bool was = learning.learning;
        learning.learning = false;
        learning.target.reset();
        learning.name = {};
        return was;
    }
};

class MockMagdaApi : public MagdaApi {
  public:
    MockChatApi chat_;
    MockControllersApi controllers_;
    MockSelectionApi selection_;
    StubAutomationApi automation_;
    StubAliasApi aliases_;
    MockTrackApi tracks_;
    MockClipApi clips_;
    MockSessionApi session_;
    MockProjectApi project_;
    StubUndoApi undo_;
    MockMidiApi midi_;
    MockTransportApi transport_;
    MockFocusedApi focused_;
    MockPluginApi plugins_;
    MockDeviceApi devices_;
    MockGrooveApi grooves_;
    MockSettingsApi settings_;
    MockMediaApi media_;
    MockTimelineApi timeline_;

    SelectionApi& selection() override {
        return selection_;
    }
    AutomationApi& automation() override {
        return automation_;
    }
    AliasApi& aliases() override {
        return aliases_;
    }
    TrackApi& tracks() override {
        return tracks_;
    }
    ClipApi& clips() override {
        return clips_;
    }
    SessionApi& session() override {
        return session_;
    }
    ProjectApi& project() override {
        return project_;
    }
    UndoApi& undo() override {
        return undo_;
    }
    MidiApi& midi() override {
        return midi_;
    }
    TransportApi& transport() override {
        return transport_;
    }
    FocusedApi& focused() override {
        return focused_;
    }
    PluginApi& plugins() override {
        return plugins_;
    }
    DeviceApi& devices() override {
        return devices_;
    }
    GrooveApi& grooves() override {
        return grooves_;
    }
    SettingsApi& settings() override {
        return settings_;
    }
    MediaApi& media() override {
        return media_;
    }
    ChatApi& chat() override {
        return chat_;
    }
    ControllersApi& controllers() override {
        return controllers_;
    }
    TimelineApi& timeline() override {
        return timeline_;
    }
};

}  // namespace magda::test

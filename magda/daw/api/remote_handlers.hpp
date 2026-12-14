// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "remote_api.hpp"

namespace magda {
class MagdaApi;

namespace remote {
/// The operations a `batch.apply` step may name (#3377).
const std::vector<juce::String>& batchStepOperations();
}  // namespace remote

namespace remote::handlers {

HandlerResult batchApply(MagdaApi&, const juce::var&, const RequestContext&);

/**
 * @brief Implementations behind the operations declared in `OperationRegistry`.
 *
 * One free function per declared operation, wired into its `OperationDescriptor`
 * at registry construction. They are declared here rather than defined inline in
 * the registry constructor purely to keep that constructor readable — the
 * descriptor still owns the pointer, so there is no name-keyed lookup a
 * transport could diverge from.
 *
 * Every handler runs on the JUCE message thread with input already validated
 * against the operation's `inputSchema`. That means a handler may read a
 * required field directly: schema validation has established it is present and
 * of the declared type. What it must still check is *semantic* validity —
 * whether the id names something that exists — which is where `NotFound` and
 * `Conflict` come from.
 */

// System
HandlerResult systemDescribe(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult engineHealth(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult metersRead(MagdaApi&, const juce::var&, const RequestContext&);

// Asynchronous jobs
HandlerResult jobsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult jobsGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult jobsCancel(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult engineRenderRange(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksFreeze(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksUnfreeze(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult engineMasterCaptureStart(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult engineMasterCaptureStop(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult captureRecentMaster(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult engineMasterCaptureStatus(MagdaApi&, const juce::var&, const RequestContext&);

// Project
HandlerResult projectGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectNew(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectClose(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectOpen(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectSaveAs(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectSave(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectSetTempo(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectSetTimeSignature(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectSetLoopRange(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectGetSettings(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectUpdateSettings(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectListRecent(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult recoveryList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult recoveryRecover(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult recoveryDiscard(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectExportMidi(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectExportDawProject(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectImportDawProject(MagdaApi&, const juce::var&, const RequestContext&);

// Saved track-chain presets
HandlerResult trackPresetsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult trackPresetsSave(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult trackPresetsRename(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult trackPresetsRemove(MagdaApi&, const juce::var&, const RequestContext&);

// Tracks
HandlerResult tracksList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksCreateFromPreset(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksApplyPreset(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksDelete(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksGroup(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksMove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksDuplicate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksAuditionNote(MagdaApi&, const juce::var&, const RequestContext&);

// A stretch of time on several tracks at once
HandlerResult rangeInsertTime(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult rangeRemoveTime(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult rangeClear(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult rangeDuplicate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult rangeSplit(MagdaApi&, const juce::var&, const RequestContext&);

// Track audio/MIDI routing
HandlerResult routingListEndpoints(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult routingGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult routingSet(MagdaApi&, const juce::var&, const RequestContext&);

// Track sends
HandlerResult sendsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sendsCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sendsUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sendsRemove(MagdaApi&, const juce::var&, const RequestContext&);

// Device/rack sidechains
HandlerResult sidechainsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sidechainsGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sidechainsSet(MagdaApi&, const juce::var&, const RequestContext&);

// Singleton chord track
HandlerResult chordTrackGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chordTrackEnsure(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chordTrackReplaceProgression(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chordTrackDetect(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chordTrackExtract(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chordTrackSendToTrack(MagdaApi&, const juce::var&, const RequestContext&);

// Clips
HandlerResult clipsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsCreateMidi(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsLoadSample(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsUpdateAudio(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsSetCrossfade(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsSplit(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsJoin(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsRender(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsFlatten(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsAnalyzeSpeech(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsAddMidiNote(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsListMidiEvents(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsAddMidiEvents(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsUpdateMidiEvents(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsReplaceMidiEvents(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsDeleteMidiEvents(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsDelete(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsMove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsResize(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsDuplicate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsTranspose(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsQuantize(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsSliceNotes(MagdaApi&, const juce::var&, const RequestContext&);

// Devices and racks
HandlerResult devicesList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsSetDevice(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsSetSample(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsClear(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsSwap(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesCatalog(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicePresetsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicePresetsSave(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicePresetsRename(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicePresetsRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesApplyPreset(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesReplace(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesAdd(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesMove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesSetBypassed(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesSetInsert(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesListParameters(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesQuickControls(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesSetParameter(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesSetParameters(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesSetParameterConfig(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesOpenEditor(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modsCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modsUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modsRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modsLink(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modsUnlink(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult macrosList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult macrosSetValue(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult macrosLink(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult macrosUnlink(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult macrosRename(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult racksCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult racksRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult racksSetBypassed(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult racksUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chainsCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chainsRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chainsUpdate(MagdaApi&, const juce::var&, const RequestContext&);

// Selection
HandlerResult selectionGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult selectionSet(MagdaApi&, const juce::var&, const RequestContext&);

// Transport
HandlerResult transportGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult transportPlay(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult transportStop(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult transportSetRecording(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult transportSetLoopEnabled(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult transportSeek(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult transportSeekRelative(MagdaApi&, const juce::var&, const RequestContext&);

// Undo history
HandlerResult historyGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult historyUndo(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult historyRedo(MagdaApi&, const juce::var&, const RequestContext&);

// Session
HandlerResult sessionGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionLaunchClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionStopClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionStopTrack(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionStopAll(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionLaunchScene(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionUpdateClipSettings(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionReturnToArrangement(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionCreateScene(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionUpdateScene(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionMoveScene(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionDuplicateScene(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionDeleteScene(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionRecordingCapabilities(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionArmSlotRecording(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionBeginSlotRecording(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionStopSlotRecording(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionBeginPerformanceCapture(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionStopPerformanceCapture(MagdaApi&, const juce::var&, const RequestContext&);

// Automation
HandlerResult automationListLanes(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationGetLane(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationCreateLane(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationAddPoint(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationSetPoints(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationClearLane(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationDeleteLane(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationListClips(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationGetClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationCreateClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationDeleteClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationMoveClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationResizeClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationDuplicateClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationUpdateClip(MagdaApi&, const juce::var&, const RequestContext&);

// Grooves
HandlerResult groovesList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult groovesUpsert(MagdaApi&, const juce::var&, const RequestContext&);

// Focused device macros
HandlerResult focusedGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult focusedSetMacro(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult focusedCycleDevice(MagdaApi&, const juce::var&, const RequestContext&);

// Hardware MIDI out
HandlerResult midiListOutputPorts(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult midiSend(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult midiSendSysEx(MagdaApi&, const juce::var&, const RequestContext&);

// Machine settings: the audio interface, the MIDI ports, the plug-in scan
HandlerResult audioDeviceGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult audioDeviceSet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult audioDeviceOpenControlPanel(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult audioDeviceSetChannelName(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult midiPortsGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult midiPortsSetInputEnabled(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult midiPortsSetDefaultOutput(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult pluginScanGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult pluginScanStart(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult pluginScanCancel(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult pluginScanSetOptions(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modelsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modelsDownload(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modelsCancel(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modelsRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult mediaGetLibrary(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult mediaSearch(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult mediaSearchRanked(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult mediaListTags(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult mediaUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult mediaResetDetected(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult mediaRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult mediaGetFolder(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult mediaIndexFolder(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult mediaCancelIndex(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult mediaRemoveFolder(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult mediaGetFavorites(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult mediaSetFavorites(MagdaApi&, const juce::var&, const RequestContext&);

// The AI console: the conversation a front end without MAGDA's window drives.
HandlerResult chatGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chatListCommands(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chatSend(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chatCancel(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chatClear(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult aiGetSettings(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult aiUpdateSettings(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult aiSetEmbeddedModelLoaded(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult aiTestProvider(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult aiProbeLocalServer(MagdaApi&, const juce::var&, const RequestContext&);

// Hardware controllers, what their controls are bound to, and MIDI learn
HandlerResult controllersList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult controllersAdd(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult controllersUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult controllersRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult controllersImportProfile(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult controllerScriptsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult controllerScriptsActivate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult controllerScriptsDeactivate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult controllerScriptsReload(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult controllerScriptsSetPorts(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult controllerScriptsImport(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult controllerScriptsSetFactoryEnabled(MagdaApi&, const juce::var&,
                                                 const RequestContext&);
HandlerResult controllerScriptsRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clientsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clientsSetScopes(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clientsForget(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clientsDisconnect(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clientsResolveRequest(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult bindingsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult bindingsRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult bindingsUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult bindingsClear(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult midiLearnGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult midiLearnBegin(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult midiLearnCancel(MagdaApi&, const juce::var&, const RequestContext&);

// The transport bar and the ruler: metronome, count-in, punch region, markers
HandlerResult metronomeGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult metronomeSet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult punchGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult punchSet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult punchClear(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult markersList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult markersCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult markersUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult markersRemove(MagdaApi&, const juce::var&, const RequestContext&);

}  // namespace remote::handlers
}  // namespace magda

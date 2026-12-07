// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "project_api_live.hpp"

#include <algorithm>
#include <optional>
#include <set>

#include "../audio/plugins/InternalPluginRegistry.hpp"
#include "../core/Config.hpp"
#include "../project/ProjectManager.hpp"
#include "../project/serialization/ProjectSerializer.hpp"

namespace magda {

namespace {

/// What File > Open Recent lists: a project this application opened or saved.
void rememberRecentProject(const juce::String& path) {
    if (path.isEmpty())
        return;
    auto& config = Config::getInstance();
    config.addRecentProject(path.toStdString());
    config.save();
}

/// A session keeps its snapshot in a folder of its own; the older single file has none.
const char* const kLegacyRecoveryId = "legacy";

juce::String recoveryId(const RecoveryEntry& entry) {
    return entry.directory == juce::File() ? juce::String(kLegacyRecoveryId)
                                           : entry.directory.getFileName();
}

std::optional<RecoveryEntry> findRecovery(const juce::String& id) {
    if (id.isEmpty())
        return std::nullopt;
    for (auto& entry : ProjectManager::getInstance().getRecoveryEntries())
        if (recoveryId(entry) == id)
            return entry;
    return std::nullopt;
}

}  // namespace

const ProjectInfo& ProjectApiLive::getCurrentProjectInfo() const {
    return ProjectManager::getInstance().getCurrentProjectInfo();
}

bool ProjectApiLive::hasOpenProject() const {
    return ProjectManager::getInstance().hasOpenProject();
}

bool ProjectApiLive::isDirty() const {
    return ProjectManager::getInstance().isDirty();
}

bool ProjectApiLive::hasSaveTarget() const {
    const auto& projects = ProjectManager::getInstance();
    return projects.hasOpenProject() &&
           projects.getCurrentProjectFile().getFullPathName().isNotEmpty();
}

juce::String ProjectApiLive::getCurrentProjectPath() const {
    const auto& projects = ProjectManager::getInstance();
    return projects.hasOpenProject() ? projects.getCurrentProjectFile().getFullPathName()
                                     : juce::String{};
}

juce::File ProjectApiLive::saveTargetFor(const juce::File& requested) const {
    return ProjectManager::saveTargetFor(requested);
}

bool ProjectApiLive::saveProject() {
    return ProjectManager::getInstance().saveProject();
}

bool ProjectApiLive::newProject(bool discardUnsavedChanges) {
    const auto created = ProjectManager::getInstance().newProject(
        discardUnsavedChanges ? ProjectManager::UnsavedChangesPolicy::Discard
                              : ProjectManager::UnsavedChangesPolicy::Refuse);
    if (created)
        restoreCurrentProject();
    return created;
}

bool ProjectApiLive::closeProject(bool discardUnsavedChanges) {
    const auto closed = ProjectManager::getInstance().closeProject(
        discardUnsavedChanges ? ProjectManager::UnsavedChangesPolicy::Discard
                              : ProjectManager::UnsavedChangesPolicy::Refuse);
    if (closed)
        restoreCurrentProject();
    return closed;
}

void ProjectApiLive::restoreCurrentProject() const {
    if (projectRestorer_)
        projectRestorer_(ProjectManager::getInstance().getCurrentProjectInfo());
}

namespace {

ProjectFileOperationStatus mapStatus(ProjectManager::ControlledLoadStatus status) {
    switch (status) {
        case ProjectManager::ControlledLoadStatus::Succeeded:
            return ProjectFileOperationStatus::Succeeded;
        case ProjectManager::ControlledLoadStatus::Cancelled:
            return ProjectFileOperationStatus::Cancelled;
        case ProjectManager::ControlledLoadStatus::Conflict:
            return ProjectFileOperationStatus::Conflict;
        case ProjectManager::ControlledLoadStatus::NotFound:
            return ProjectFileOperationStatus::NotFound;
        case ProjectManager::ControlledLoadStatus::InvalidFormat:
            return ProjectFileOperationStatus::InvalidFormat;
        case ProjectManager::ControlledLoadStatus::Failed:
            return ProjectFileOperationStatus::Failed;
    }
    return ProjectFileOperationStatus::Failed;
}

void inspectElements(const std::vector<ChainElement>& elements,
                     const std::vector<juce::String>& available, int& unavailable) {
    for (const auto& element : elements) {
        if (isRack(element)) {
            for (const auto& chain : getRack(element).chains)
                inspectElements(chain.elements, available, unavailable);
            continue;
        }

        const auto& device = getDevice(element);
        // An External Insert is the host's own wiring, listed under its two variants' ids.
        const bool insert = daw::audio::internalPluginHasTag(device.pluginId, "external-insert");
        if (device.pluginId.isNotEmpty() && !insert &&
            !std::ranges::contains(available, device.pluginId))
            ++unavailable;
        if (device.pads)
            for (const auto& pad : device.pads->chains)
                inspectElements(pad.elements, available, unavailable);
    }
}

ProjectManager::LoadInspection inspectLoad(
    const StagedProjectData& staged, const std::vector<juce::String>& availableDeviceCatalogIds) {
    std::set<juce::String> missing;
    const auto inspectPath = [&missing](const juce::String& path) {
        if (path.isEmpty())
            return;
        const auto file = ProjectManager::localFileForStoredMediaPath(path);
        if (file == juce::File{} || !file.existsAsFile())
            missing.insert(path);
    };
    for (const auto& source : staged.sources)
        inspectPath(source.filePath);
    for (const auto& source : staged.legacySources)
        inspectPath(source.filePath);
    for (const auto& clip : staged.clips)
        if (clip.isAudio())
            for (const auto& take : clip.audio().takes)
                inspectPath(take.filePath);

    int unavailable = 0;
    const auto inspectTrack = [&](const TrackInfo& track) {
        inspectElements(track.chain.fxChainElements, availableDeviceCatalogIds, unavailable);
        for (const auto& device : track.chain.postFxChainElements)
            if (device.device.pluginId.isNotEmpty() &&
                !std::ranges::contains(availableDeviceCatalogIds, device.device.pluginId))
                ++unavailable;
    };
    for (const auto& track : staged.tracks)
        inspectTrack(track);
    if (staged.masterTrack)
        inspectTrack(*staged.masterTrack);

    return {static_cast<int>(missing.size()), unavailable};
}

}  // namespace

void ProjectApiLive::openProjectAsync(const juce::File& source, ProjectOpenOptions options,
                                      ProjectFileOperationCallback onComplete) {
    ProjectManager::ControlledLoadOptions loadOptions;
    loadOptions.unsavedChanges = options.discardUnsavedChanges
                                     ? ProjectManager::UnsavedChangesPolicy::Discard
                                     : ProjectManager::UnsavedChangesPolicy::Refuse;
    switch (options.autosavePolicy) {
        case ProjectOpenAutosavePolicy::Fail:
            loadOptions.autosaveRecovery = ProjectManager::AutosaveRecoveryPolicy::Fail;
            break;
        case ProjectOpenAutosavePolicy::Recover:
            loadOptions.autosaveRecovery = ProjectManager::AutosaveRecoveryPolicy::Recover;
            break;
        case ProjectOpenAutosavePolicy::Ignore:
            loadOptions.autosaveRecovery = ProjectManager::AutosaveRecoveryPolicy::Ignore;
            break;
    }
    loadOptions.allowMissingMedia = options.allowMissingMedia;
    loadOptions.allowUnavailableDevices = options.allowUnavailableDevices;
    loadOptions.shouldCancel = [cancelled = options.cancelled] {
        return cancelled && cancelled->load(std::memory_order_acquire);
    };
    loadOptions.inspect = [available = std::move(options.availableDeviceCatalogIds)](
                              const StagedProjectData& staged) {
        return inspectLoad(staged, available);
    };

    ProjectManager::getInstance().loadProjectAsyncControlled(
        source, std::move(loadOptions),
        [this](const ProjectInfo& info) {
            if (projectRestorer_) {
                projectRestorer_(info);
                return;
            }
            if (engineTempoWriter_)
                engineTempoWriter_(info.tempo);
            if (engineTimeSignatureWriter_)
                engineTimeSignatureWriter_(info.timeSignatureNumerator,
                                           info.timeSignatureDenominator);
            if (engineLoopRangeWriter_)
                engineLoopRangeWriter_(info.loopStartBeats, info.loopEndBeats);
            if (engineLoopEnabledWriter_)
                engineLoopEnabledWriter_(info.loopEnabled);
        },
        [onComplete = std::move(onComplete)](ProjectManager::ControlledLoadResult result) {
            if (!onComplete)
                return;
            ProjectFileOperationResult operation;
            operation.status = mapStatus(result.status);
            operation.recoveredAutosave = result.recoveredAutosave;
            operation.missingMediaCount = result.inspection.missingMediaCount;
            operation.unavailableDeviceCount = result.inspection.unavailableDeviceCount;
            if (result.status == ProjectManager::ControlledLoadStatus::Succeeded) {
                const auto& projects = ProjectManager::getInstance();
                operation.project = projects.getCurrentProjectInfo();
                operation.projectOpen = projects.hasOpenProject();
                operation.projectDirty = projects.isDirty();
                operation.hasSaveTarget =
                    projects.getCurrentProjectFile().getFullPathName().isNotEmpty();
                operation.path = projects.getCurrentProjectFile().getFullPathName();
                rememberRecentProject(operation.path);
            }
            onComplete(std::move(operation));
        });
}

void ProjectApiLive::saveProjectAsAsync(const juce::File& destination, ProjectSaveAsOptions options,
                                        ProjectFileOperationCallback onComplete) {
    auto save = [destination, options = std::move(options),
                 onComplete = std::move(onComplete)]() mutable {
        ProjectFileOperationResult result;
        const auto target = ProjectManager::saveTargetFor(destination);
        if (options.cancelled && options.cancelled->load(std::memory_order_acquire)) {
            result.status = ProjectFileOperationStatus::Cancelled;
        } else if (!destination.hasFileExtension(".mgd")) {
            result.status = ProjectFileOperationStatus::InvalidFormat;
        } else if (!options.overwrite && target.existsAsFile()) {
            result.status = ProjectFileOperationStatus::Conflict;
        } else {
            const auto transfer = options.copyMedia ? ProjectManager::MediaTransfer::Copy
                                                    : ProjectManager::MediaTransfer::Move;
            result.status = ProjectManager::getInstance().saveProjectAs(destination, transfer)
                                ? ProjectFileOperationStatus::Succeeded
                                : ProjectFileOperationStatus::Failed;
        }
        if (result.status == ProjectFileOperationStatus::Succeeded) {
            const auto& projects = ProjectManager::getInstance();
            result.project = projects.getCurrentProjectInfo();
            result.projectOpen = projects.hasOpenProject();
            result.projectDirty = projects.isDirty();
            result.hasSaveTarget = projects.getCurrentProjectFile().getFullPathName().isNotEmpty();
            result.path = projects.getCurrentProjectFile().getFullPathName();
            rememberRecentProject(result.path);
        }
        if (onComplete)
            onComplete(result);
    };

    if (juce::MessageManager::getInstanceWithoutCreating() == nullptr) {
        save();
        return;
    }
    auto sharedSave = std::make_shared<std::function<void()>>(std::move(save));
    if (!juce::MessageManager::callAsync([sharedSave] { (*sharedSave)(); }))
        (*sharedSave)();
}

void ProjectApiLive::setTempo(double bpm) {
    if (engineTempoWriter_)
        engineTempoWriter_(bpm);
    ProjectManager::getInstance().setTempo(bpm);
}

void ProjectApiLive::setTimeSignature(int numerator, int denominator) {
    if (engineTimeSignatureWriter_)
        engineTimeSignatureWriter_(numerator, denominator);
    ProjectManager::getInstance().setTimeSignature(numerator, denominator);
}

void ProjectApiLive::setLoopRange(double startBeats, double endBeats) {
    if (loopRangeDispatch_) {
        loopRangeDispatch_(startBeats, endBeats);
        return;
    }
    if (engineLoopRangeWriter_)
        engineLoopRangeWriter_(startBeats, endBeats);
    auto& projects = ProjectManager::getInstance();
    projects.setLoopSettings(projects.getCurrentProjectInfo().loopEnabled, startBeats, endBeats);
}

const TempoMap* ProjectApiLive::tempoMap() const {
    return engineTempoMap_ ? engineTempoMap_() : nullptr;
}

bool ProjectApiLive::editSettings(const std::function<void(ProjectInfo&)>& edit) {
    auto& projects = ProjectManager::getInstance();
    if (!projects.hasOpenProject() || !edit)
        return false;

    auto& info = projects.getMutableProjectInfo();
    auto edited = info;
    edit(edited);
    // Only what the settings dialog holds: everything else has its own writer.
    info.timelineLengthBars = edited.timelineLengthBars;
    info.sampleRate = edited.sampleRate;
    info.renderBitDepth = edited.renderBitDepth;
    info.bounceBitDepth = edited.bounceBitDepth;
    info.metadata = edited.metadata;
    projects.markDirty();
    // The key has listeners (the transport bar's key chip), so it goes through its setter.
    projects.setKey(edited.keyRoot, edited.keyQuality);
    return true;
}

bool ProjectApiLive::exportDawProject(const juce::File& destination, juce::String& error) {
    auto& projects = ProjectManager::getInstance();
    if (projects.exportDawProject(destination))
        return true;
    error = projects.getLastError();
    return false;
}

void ProjectApiLive::importDawProjectAsync(const juce::File& source,
                                           ProjectFileOperationCallback onComplete) {
    ProjectManager::getInstance().importDawProjectAsync(
        source,
        [this](const ProjectInfo& info) {
            if (projectRestorer_)
                projectRestorer_(info);
        },
        [onComplete = std::move(onComplete)](bool succeeded, const juce::String&) {
            if (!onComplete)
                return;
            ProjectFileOperationResult operation;
            operation.status = succeeded ? ProjectFileOperationStatus::Succeeded
                                         : ProjectFileOperationStatus::InvalidFormat;
            if (succeeded) {
                const auto& projects = ProjectManager::getInstance();
                operation.project = projects.getCurrentProjectInfo();
                operation.projectOpen = projects.hasOpenProject();
                operation.projectDirty = projects.isDirty();
                operation.hasSaveTarget =
                    projects.getCurrentProjectFile().getFullPathName().isNotEmpty();
                operation.path = projects.getCurrentProjectFile().getFullPathName();
            }
            onComplete(std::move(operation));
        },
        ProjectManager::UnsavedChangesPolicy::Discard);
}

std::vector<RecentProject> ProjectApiLive::recentProjects() const {
    std::vector<RecentProject> recent;
    for (const auto& path : Config::getInstance().getRecentProjects()) {
        const juce::String text(juce::CharPointer_UTF8(path.c_str()));
        if (juce::File::isAbsolutePath(text))
            recent.push_back({text, juce::File(text).existsAsFile()});
    }
    return recent;
}

std::vector<RecoveredProject> ProjectApiLive::recoveredProjects() {
    std::vector<RecoveredProject> recovered;
    for (const auto& entry : ProjectManager::getInstance().getRecoveryEntries()) {
        RecoveredProject item;
        item.id = recoveryId(entry);
        item.name = entry.name;
        item.originalPath = entry.originalFile;
        item.saved = entry.saved;
        item.edited = entry.edited;
        item.version = entry.version;
        item.tracks = entry.tracks;
        item.clips = entry.clips;
        item.sizeBytes = entry.snapshot.getSize();
        item.legacy = item.id == kLegacyRecoveryId;
        recovered.push_back(std::move(item));
    }
    return recovered;
}

int ProjectApiLive::recoveryRetentionDays() const {
    return ProjectManager::recoveryRetentionDays();
}

ProjectRecoveryStatus ProjectApiLive::recoverProject(const juce::String& id,
                                                     bool discardUnsavedChanges,
                                                     juce::String& error) {
    const auto entry = findRecovery(id);
    if (!entry)
        return ProjectRecoveryStatus::NotFound;
    auto& projects = ProjectManager::getInstance();
    if (projects.hasOpenProject() && projects.isDirty() && !discardUnsavedChanges)
        return ProjectRecoveryStatus::Conflict;

    const bool recovered = projects.recoverProject(
        *entry,
        [this](const ProjectInfo& info) {
            if (projectRestorer_)
                projectRestorer_(info);
        },
        discardUnsavedChanges ? ProjectManager::UnsavedChangesPolicy::Discard
                              : ProjectManager::UnsavedChangesPolicy::Refuse,
        false);
    if (!recovered) {
        error = projects.getLastError();
        return ProjectRecoveryStatus::Failed;
    }
    return ProjectRecoveryStatus::Recovered;
}

bool ProjectApiLive::discardRecoveredProject(const juce::String& id) {
    const auto entry = findRecovery(id);
    return entry && ProjectManager::getInstance().discardRecovery(*entry);
}

void ProjectApiLive::setEngineTempoWriter(std::function<void(double)> writer) {
    engineTempoWriter_ = std::move(writer);
}

void ProjectApiLive::setEngineTimeSignatureWriter(std::function<void(int, int)> writer) {
    engineTimeSignatureWriter_ = std::move(writer);
}

void ProjectApiLive::setEngineLoopRangeWriter(std::function<void(double, double)> writer) {
    engineLoopRangeWriter_ = std::move(writer);
}

void ProjectApiLive::setEngineLoopEnabledWriter(std::function<void(bool)> writer) {
    engineLoopEnabledWriter_ = std::move(writer);
}

void ProjectApiLive::setProjectRestorer(std::function<void(const ProjectInfo&)> restore) {
    projectRestorer_ = std::move(restore);
}

void ProjectApiLive::setLoopRangeDispatcher(std::function<void(double, double)> dispatch) {
    loopRangeDispatch_ = std::move(dispatch);
}

void ProjectApiLive::setEngineTempoMap(std::function<const TempoMap*()> getter) {
    engineTempoMap_ = std::move(getter);
}

}  // namespace magda

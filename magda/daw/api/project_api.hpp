// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

#include "../project/ProjectInfo.hpp"

namespace magda {

class TempoMap;

enum class ProjectOpenAutosavePolicy { Fail, Recover, Ignore };
enum class ProjectFileOperationStatus {
    Succeeded,
    Cancelled,
    Conflict,
    NotFound,
    InvalidFormat,
    Failed
};

struct ProjectOpenOptions {
    bool discardUnsavedChanges = false;
    ProjectOpenAutosavePolicy autosavePolicy = ProjectOpenAutosavePolicy::Fail;
    bool allowMissingMedia = false;
    bool allowUnavailableDevices = false;
    std::vector<juce::String> availableDeviceCatalogIds;
    std::shared_ptr<std::atomic_bool> cancelled;
};

struct ProjectSaveAsOptions {
    bool overwrite = false;
    bool copyMedia = true;
    std::shared_ptr<std::atomic_bool> cancelled;
};

struct ProjectFileOperationResult {
    ProjectFileOperationStatus status = ProjectFileOperationStatus::Failed;
    bool recoveredAutosave = false;
    int missingMediaCount = 0;
    int unavailableDeviceCount = 0;
    ProjectInfo project;
    bool projectOpen = false;
    bool projectDirty = false;
    bool hasSaveTarget = false;
    juce::String path;
};

using ProjectFileOperationCallback = std::function<void(ProjectFileOperationResult)>;

/** A project the application opened or saved lately. */
struct RecentProject {
    juce::String path;
    bool exists = false;
};

/** Unsaved work MAGDA kept when a session ended without saving it (File > Recover Unsaved Project). */
struct RecoveredProject {
    /// Names the snapshot in recover and discard for as long as it is kept.
    juce::String id;
    juce::String name;
    /// The project file the work belongs to; empty when it was never saved.
    juce::String originalPath;
    juce::Time saved;
    juce::Time edited;
    /// The MAGDA that wrote it.
    juce::String version;
    int tracks = 0;
    int clips = 0;
    juce::int64 sizeBytes = 0;
    /// The single autosave file older versions wrote, rather than a session's snapshot.
    bool legacy = false;
};

enum class ProjectRecoveryStatus { Recovered, NotFound, Conflict, Failed };

/// Abstract view onto ProjectManager.
class ProjectApi {
  public:
    virtual ~ProjectApi() = default;

    virtual const ProjectInfo& getCurrentProjectInfo() const = 0;
    virtual bool hasOpenProject() const = 0;
    virtual bool isDirty() const = 0;
    /** Whether Save can write without asking the user to choose a path. */
    virtual bool hasSaveTarget() const = 0;
    /** Absolute path of the current project file, or empty for an untitled project. */
    virtual juce::String getCurrentProjectPath() const = 0;
    /** Resolve the wrapper-folder file that Save As will actually write. */
    virtual juce::File saveTargetFor(const juce::File& requested) const = 0;
    /** Save to the existing target. Never opens a file chooser. */
    virtual bool saveProject() = 0;
    /** Never opens a dialog; dirty projects require explicit discard. */
    virtual bool newProject(bool discardUnsavedChanges) = 0;
    /** Never opens a dialog; dirty projects require explicit discard. */
    virtual bool closeProject(bool discardUnsavedChanges) = 0;
    /** Load the supplied absolute path; never opens a dialog. */
    virtual void openProjectAsync(const juce::File& source, ProjectOpenOptions options,
                                  ProjectFileOperationCallback onComplete) = 0;
    /** Save to the supplied absolute path; never opens a dialog. */
    virtual void saveProjectAsAsync(const juce::File& destination, ProjectSaveAsOptions options,
                                    ProjectFileOperationCallback onComplete) = 0;
    virtual void setTempo(double bpm) = 0;
    virtual void setTimeSignature(int numerator, int denominator) = 0;
    virtual void setLoopRange(double startBeats, double endBeats) = 0;

    /**
     * Change what the project settings dialog holds: the timeline's length, the render
     * rate and bit depths, the key and the metadata. @p edit changes a copy the project
     * then takes; as in the dialog it is not an undo step and marks the project unsaved.
     * False when no project is open.
     */
    virtual bool editSettings(const std::function<void(ProjectInfo&)>& /*edit*/) {
        return false;
    }

    /** Write the project as a .dawproject archive; @p error says why when false. */
    virtual bool exportDawProject(const juce::File& /*destination*/, juce::String& error) {
        error = "DAWproject export is unavailable";
        return false;
    }

    /**
     * Replace the project with a .dawproject archive, as an unsaved project. The caller
     * has settled what happens to unsaved changes: they are discarded.
     */
    virtual void importDawProjectAsync(const juce::File& /*source*/,
                                       ProjectFileOperationCallback onComplete) {
        if (onComplete)
            onComplete({});
    }

    /** The projects opened or saved lately, the latest first. */
    virtual std::vector<RecentProject> recentProjects() const {
        return {};
    }

    /** The snapshots of unsaved work that are kept, the latest first. */
    virtual std::vector<RecoveredProject> recoveredProjects() {
        return {};
    }
    virtual int recoveryRetentionDays() const {
        return 0;
    }
    /**
     * Open a snapshot in place of the project, as the unsaved project it was. Never opens
     * a dialog: a dirty project is a Conflict unless its changes are to be discarded.
     * @p error says why when Failed; the snapshot is kept then.
     */
    virtual ProjectRecoveryStatus recoverProject(const juce::String& /*id*/,
                                                 bool /*discardUnsavedChanges*/,
                                                 juce::String& /*error*/) {
        return ProjectRecoveryStatus::NotFound;
    }
    /** Delete a snapshot. False when there is none with @p id or it would not go. */
    virtual bool discardRecoveredProject(const juce::String& /*id*/) {
        return false;
    }

    /// The project's tempo map; null until an engine is wired.
    virtual const TempoMap* tempoMap() const = 0;
};

}  // namespace magda

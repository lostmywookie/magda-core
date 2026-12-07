// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "AppServices.hpp"

#include <juce_events/juce_events.h>

#include <cstdlib>
#include <memory>
#include <ranges>
#include <set>

#include "../audio/DeviceParameterDisplayTextProvider.hpp"
#include "../audio/MidiBridge.hpp"
#include "../audio/controllers/ControllerParamWriter.hpp"
#include "../audio/controllers/ControllerRouter.hpp"
#include "../core/Config.hpp"
#include "../core/ViewModeController.hpp"
#include "../core/aliases/AliasRegistry.hpp"
#include "../core/aliases/CuratedAliasLoader.hpp"
#include "../core/controllers/BindingRegistry.hpp"
#include "../core/controllers/ControllerProfileRegistry.hpp"
#include "../core/controllers/ControllerRegistry.hpp"
#include "../core/controllers/MidiLearnCoordinator.hpp"
#include "../project/ProjectManager.hpp"
#include "../ui/state/TimelineController.hpp"
#include "../ui/state/TimelineEvents.hpp"
#include "PluginService.hpp"

namespace magda::app_services {

namespace {

void hookProjectState() {
    // Wire up state capture before project save
    ProjectManager::getInstance().onBeforeSave = []() {
        // The service is fed by whichever engine renders: only that instance
        // holds the chunk a project saves (#2758).
        PluginService::getInstance().captureAllPluginStates();

        // Capture zoom/scroll state
        if (auto* tc = TimelineController::getCurrent()) {
            const auto& timelineState = tc->getState();
            const auto& zoom = timelineState.zoom;
            auto& proj = ProjectManager::getInstance().getMutableProjectInfo();
            proj.horizontalZoom = zoom.horizontalZoom;
            proj.verticalZoom = zoom.verticalZoom;
            proj.scrollX = zoom.scrollX;
            proj.scrollY = zoom.scrollY;

            proj.markers.clear();
            proj.markers.reserve(timelineState.markers.size());
            for (const auto& marker : timelineState.markers) {
                ProjectTimelineMarker projectMarker;
                projectMarker.id = marker.id;
                projectMarker.positionBeats = marker.positionBeats;
                projectMarker.name = marker.name;
                projectMarker.colourArgb = marker.colour.getARGB();
                proj.markers.push_back(projectMarker);
            }
        }

        // Capture active view mode
        auto viewMode = ViewModeController::getInstance().getViewMode();
        ProjectManager::getInstance().getMutableProjectInfo().activeView =
            static_cast<int>(viewMode);

        // Capture project-scoped bindings
        ProjectManager::getInstance().getMutableProjectInfo().projectBindings =
            BindingRegistry::getInstance().saveProject();
    };

    // Wire up state restore after project load
    ProjectManager::getInstance().onAfterLoad = [](const ProjectInfo& info) {
        // Restore active view mode
        auto viewMode = static_cast<ViewMode>(info.activeView);
        ViewModeController::getInstance().setViewMode(viewMode);

        // Restore project-scoped bindings
        BindingRegistry::getInstance().loadProject(info.projectBindings);

        // Restore zoom/scroll state
        if (info.horizontalZoom > 0.0) {
            double hz = info.horizontalZoom;
            int sx = info.scrollX;
            int sy = info.scrollY;
            // Try immediate dispatch first
            if (auto* tc = TimelineController::getCurrent()) {
                tc->dispatch(SetZoomEvent{hz});
                tc->dispatch(SetScrollPositionEvent{sx, sy});
            }
            // Also defer to catch cases where UI isn't ready yet
            juce::MessageManager::callAsync([hz, sx, sy]() {
                if (auto* tc = TimelineController::getCurrent()) {
                    tc->dispatch(SetZoomEvent{hz});
                    tc->dispatch(SetScrollPositionEvent{sx, sy});
                }
            });
        }
    };
}

}  // namespace

bool isHeadless(bool asked) {
    if (asked)
        return true;

    if (const auto* value = std::getenv("MAGDA_HEADLESS")) {
        const auto flag = juce::String(value).trim().toLowerCase();
        return flag.isNotEmpty() && flag != "0" && flag != "false" && flag != "off" && flag != "no";
    }
    return false;
}

void bringUp() {
    static bool done = false;
    if (std::exchange(done, true))
        return;

    // Asked of whichever engine renders a device, so registered with nothing tied to one.
    installDeviceParameterDisplayTextProviderFactory();

    juce::Logger::writeToLog("[Init] Loading config...");
    Config::getInstance().load();

    juce::Logger::writeToLog("[Init] Loading controller profiles...");
    ControllerProfileRegistry::getInstance().load();

    hookProjectState();
}

void bringUpSession() {
    auto& config = Config::getInstance();
    config.load();

    // ProjectManager exists before Config is loaded. Snapshot the real
    // new-project preferences before any timeline/controller component reads
    // the initial untitled ProjectInfo.
    ProjectManager::getInstance().seedCurrentProjectFromConfig();

    // Load parameter alias layers
    CuratedAliasLoader::loadFromBinary();
    AliasRegistry::getInstance().loadUserGlobal(config.getParamAliases());

    // Load controller + binding state and start the MIDI dispatch router
    ControllerRegistry::getInstance().loadFromConfig(config.getControllers());
    BindingRegistry::getInstance().loadGlobal(config.getGlobalBindings());

    // Enforce one-enabled-controller-per-port. Multiple rows on the same
    // hardware port are fine (different profiles for the same device), but
    // only one should be firing at a time. Older configs may have ended up
    // with bindings registered for several rows on the same port; walk
    // newest-to-oldest and silence (drop bindings of) every row whose port
    // already has an enabled neighbour.
    {
        auto& cReg = ControllerRegistry::getInstance();
        auto& bReg = BindingRegistry::getInstance();
        auto rows = cReg.all();
        std::set<juce::String> portWithEnabled;
        bool changed = false;
        for (auto& row : std::views::reverse(rows)) {
            if (row.inputPort.isEmpty())
                continue;
            const bool hasBindings = bReg.hasAnyBindingForController(row.id);
            if (!hasBindings)
                continue;
            if (!portWithEnabled.insert(row.inputPort).second) {
                bReg.removeAllForController(BindingScope::Global, row.id);
                bReg.removeAllForController(BindingScope::Project, row.id);
                changed = true;
            }
        }
        if (changed) {
            config.setGlobalBindings(bReg.saveGlobal());
            config.save();
        }
    }

    ControllerRouter::getInstance().reconfigure();
    ControllerRouter::getInstance().setParamWriter(
        std::make_unique<DefaultControllerParamWriter>());
    ControllerRouter::getInstance().setMidiBridge(&MidiBridge::getInstance());

    // Attach MIDI Learn coordinator to the router and seed scope from config
    MidiLearnCoordinator::getInstance().attach(ControllerRouter::getInstance());
    MidiLearnCoordinator::getInstance().setScope(
        static_cast<BindingScope>(config.getMidiLearnDefaultScopeRaw()));

    // Apply auto-save settings from config
    ProjectManager::getInstance().setAutoSaveEnabled(config.getAutoSaveEnabled(),
                                                     config.getAutoSaveIntervalSeconds());
}

}  // namespace magda::app_services

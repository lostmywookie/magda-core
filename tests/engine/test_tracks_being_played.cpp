// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <set>
#include <string>
#include <vector>

#include "../../magda/daw/core/ClipManager.hpp"
#include "../../magda/daw/core/SelectionManager.hpp"
#include "../../magda/daw/core/TrackManager.hpp"
#include "../../magda/daw/engine/host/TracksBeingPlayed.hpp"

// Which tracks render at the callback while the rest render ahead (#1898).

using namespace magda;
using magda::daw::engine_host::tracksBeingPlayed;

namespace {

struct Project {
    Project() {
        clips.clearAllClips();
        tracks.clearAllTracks();
        for (int i = 0; i < 4; ++i)
            ids.push_back(tracks.createTrack("Track " + std::to_string(i), TrackType::Media));
        selection.clearSelection();
        selection.setClipInEditor(INVALID_CLIP_ID);
    }
    ~Project() {
        selection.clearSelection();
        selection.setClipInEditor(INVALID_CLIP_ID);
        clips.clearAllClips();
        tracks.clearAllTracks();
    }

    std::set<TrackId> played() const {
        return tracksBeingPlayed(tracks.getTracks(), selection, clips);
    }

    TrackInfo& track(int index) {
        return *tracks.getTrack(ids[static_cast<std::size_t>(index)]);
    }

    ClipManager& clips = ClipManager::getInstance();
    TrackManager& tracks = TrackManager::getInstance();
    SelectionManager& selection = SelectionManager::getInstance();
    std::vector<TrackId> ids;
};

}  // namespace

TEST_CASE("An idle, unselected track is not being played", "[engine][1898]") {
    Project project;
    CHECK(project.played().empty());
}

TEST_CASE("An armed or monitoring track is being played", "[engine][1898]") {
    Project project;
    project.track(0).recordArmed = true;
    project.track(0).inputMonitor = InputMonitorMode::Off;
    project.track(1).inputMonitor = InputMonitorMode::In;
    project.track(2).inputMonitor = InputMonitorMode::Auto;

    CHECK(project.played() == std::set<TrackId>{project.ids[0], project.ids[1]});
}

TEST_CASE("A selected track, clip or notes alone are not being played with the monitor off",
          "[engine][1898]") {
    Project project;
    for (int i = 0; i < 4; ++i)
        project.track(i).inputMonitor = InputMonitorMode::Off;
    const auto clip = project.clips.createMidiClip(project.ids[2], 0.0, 2.0, ClipView::Arrangement);

    SECTION("a track") {
        project.selection.selectTrack(project.ids[1]);
    }
    SECTION("a clip") {
        project.selection.selectClip(clip);
    }
    SECTION("notes in a clip") {
        project.selection.selectNotes(clip, {0});
    }
    CHECK(project.played().empty());
}

// The keyboard follows the work: a new track monitors on Auto, and Auto listens
// on the current track as it does on an armed one.

TEST_CASE("A new track monitors on Auto, and one with no input does not monitor", "[engine]") {
    Project project;
    CHECK(project.track(0).inputMonitor == InputMonitorMode::Auto);
    CHECK_FALSE(project.track(0).monitorsInput());

    const auto aux = project.tracks.createTrack("Bus", TrackType::Aux);
    CHECK(project.tracks.getTrack(aux)->inputMonitor == InputMonitorMode::Off);
}

TEST_CASE("The current track with an Auto monitor is being played", "[engine]") {
    Project project;
    const auto clip = project.clips.createMidiClip(project.ids[2], 0.0, 2.0, ClipView::Arrangement);

    SECTION("a selected track") {
        project.selection.selectTrack(project.ids[1]);
        CHECK(project.played() == std::set<TrackId>{project.ids[1]});
        CHECK(project.track(1).monitorsInput());
    }
    SECTION("the track of a selected clip") {
        project.selection.selectClip(clip);
        CHECK(project.played() == std::set<TrackId>{project.ids[2]});
    }
    SECTION("only one at a time") {
        project.selection.selectTrack(project.ids[1]);
        project.selection.selectTrack(project.ids[3]);
        CHECK(project.played() == std::set<TrackId>{project.ids[3]});
        CHECK_FALSE(project.track(1).current);
    }
    SECTION("not with its monitor off, though Record writes to it") {
        project.track(1).inputMonitor = InputMonitorMode::Off;
        project.selection.selectTrack(project.ids[1]);
        CHECK(project.track(1).recordsInput());
        CHECK(project.played().empty());
    }
}

TEST_CASE("Record writes to the current track while no track is armed", "[engine]") {
    Project project;
    for (int i = 0; i < 4; ++i)
        CHECK_FALSE(project.track(i).recordsInput());

    project.selection.selectTrack(project.ids[1]);
    CHECK(project.track(1).recordsInput());
    CHECK_FALSE(project.track(1).recordArmed);
    CHECK_FALSE(project.track(0).recordsInput());

    SECTION("it follows the current track") {
        project.selection.selectTrack(project.ids[3]);
        CHECK(project.track(3).recordsInput());
        CHECK_FALSE(project.track(1).recordsInput());
    }
    SECTION("it stays when nothing is selected") {
        project.selection.clearSelection();
        CHECK(project.track(1).recordsInput());
    }
    SECTION("whatever its monitor says") {
        project.tracks.setTrackInputMonitor(project.ids[1], InputMonitorMode::Off);
        CHECK(project.track(1).recordsInput());
        CHECK_FALSE(project.track(1).monitorsInput());
    }
    SECTION("an armed track takes Record from it, and gives it back") {
        project.tracks.setTrackRecordArmed(project.ids[2], true);
        CHECK(project.track(2).recordsInput());
        CHECK_FALSE(project.track(1).recordsInput());
        CHECK(project.track(1).monitorsInput());

        project.tracks.setTrackRecordArmed(project.ids[2], false);
        CHECK(project.track(1).recordsInput());
    }
    SECTION("deleting the armed track gives it back too") {
        project.tracks.setTrackRecordArmed(project.ids[2], true);
        project.tracks.deleteTrack(project.ids[2]);
        CHECK(project.track(1).recordsInput());
    }
    SECTION("the current track armed is simply armed") {
        project.tracks.setTrackRecordArmed(project.ids[1], true);
        CHECK(project.track(1).recordsInput());
        CHECK_FALSE(project.track(1).recordsUnarmed);
    }
}

TEST_CASE("The current track is the last one with an input that the selection touched",
          "[engine]") {
    Project project;
    CHECK(project.tracks.getCurrentTrack() == INVALID_TRACK_ID);

    project.selection.selectTrack(project.ids[1]);
    CHECK(project.tracks.getCurrentTrack() == project.ids[1]);

    SECTION("it stays when nothing is selected") {
        project.selection.clearSelection();
        CHECK(project.tracks.getCurrentTrack() == project.ids[1]);
        CHECK(project.track(1).current);
    }
    SECTION("it stays when the master or a bus is selected") {
        const auto aux = project.tracks.createTrack("Bus", TrackType::Aux);
        project.selection.selectTrack(aux);
        CHECK(project.tracks.getCurrentTrack() == project.ids[1]);
        project.selection.selectTrack(MASTER_TRACK_ID);
        CHECK(project.tracks.getCurrentTrack() == project.ids[1]);
    }
    SECTION("a clip, its editor and a device move it") {
        const auto clip =
            project.clips.createMidiClip(project.ids[2], 0.0, 2.0, ClipView::Arrangement);
        project.selection.selectClip(clip);
        CHECK(project.tracks.getCurrentTrack() == project.ids[2]);
        project.selection.selectDevice(project.ids[0], 7);
        CHECK(project.tracks.getCurrentTrack() == project.ids[0]);
        project.selection.setClipInEditor(clip);
        CHECK(project.tracks.getCurrentTrack() == project.ids[2]);
    }
    SECTION("a track that is deleted is no longer it") {
        project.tracks.deleteTrack(project.ids[1]);
        CHECK(project.tracks.getCurrentTrack() == INVALID_TRACK_ID);
    }
    SECTION("a new project has none") {
        project.tracks.clearAllTracks();
        CHECK(project.tracks.getCurrentTrack() == INVALID_TRACK_ID);
    }
}

TEST_CASE("The clip open in an editor and the selected device are being played", "[engine][1898]") {
    Project project;

    SECTION("a clip in an editor") {
        const auto clip =
            project.clips.createMidiClip(project.ids[2], 0.0, 2.0, ClipView::Arrangement);
        project.selection.setClipInEditor(clip);
        CHECK(project.played() == std::set<TrackId>{project.ids[2]});
    }
    SECTION("a device") {
        project.selection.selectDevice(project.ids[0], 7);
        CHECK(project.played().contains(project.ids[0]));
    }
}

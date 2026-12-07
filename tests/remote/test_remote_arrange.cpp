// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "MockMagdaApi.hpp"
#include "RemoteTestScopes.hpp"
#include "magda/daw/api/remote_service.hpp"
#include "magda/daw/core/ClipCommands.hpp"
#include "magda/daw/core/TempoAutomationCommands.hpp"

using namespace magda;
using namespace magda::remote;
using magda::test::fullyGrantedContext;
using magda::test::MockMagdaApi;

namespace {

/// The service asserts it runs on the JUCE message thread, and the test runner has
/// no MessageManager.
struct MessageThreadRelaxation {
    ScopedMessageThreadAssertionDisabler disabler;
};

juce::var emptyInput() {
    return juce::var(new juce::DynamicObject());
}

juce::var object(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    auto* result = new juce::DynamicObject();
    for (const auto& [key, value] : fields)
        result->setProperty(key, value);
    return result;
}

juce::var array(std::initializer_list<juce::var> items) {
    juce::Array<juce::var> result;
    for (const auto& item : items)
        result.add(item);
    return result;
}

Response run(RemoteApiService& service, const juce::String& name, const juce::var& input,
             RequestContext context = fullyGrantedContext()) {
    Response captured;
    int completions = 0;
    service.dispatch(name, input, context, [&](Response response) {
        captured = std::move(response);
        ++completions;
    });
    REQUIRE(completions == 1);
    return captured;
}

bool matchesSchema(const Response& response, const char* operation) {
    return validateJson(response.result, OperationRegistry::instance().find(operation)->outputSchema)
        .empty();
}

void seedTrack(MockMagdaApi& api, TrackId id, const juce::String& name) {
    TrackInfo track;
    track.id = id;
    track.name = name;
    api.tracks_.tracks.push_back(track);
}

void seedMidiClip(MockMagdaApi& api, ClipId id, TrackId trackId, double startBeat,
                  std::initializer_list<int> notes) {
    ClipInfo clip;
    clip.id = id;
    clip.trackId = trackId;
    clip.setMidiContent();
    clip.setPlacementBeats(startBeat, 4.0);
    double at = 0.0;
    for (const auto number : notes) {
        MidiNote note;
        note.noteNumber = number;
        note.startBeat = at;
        note.lengthBeats = 1.0;
        clip.midiNotes.push_back(note);
        at += 1.0;
    }
    api.clips_.clips[id] = clip;
    api.clips_.arrangement.push_back(clip);
}

void setEnvironment(const char* name, const juce::String& value) {
#if JUCE_WINDOWS
    _putenv_s(name, value.toRawUTF8());
#else
    setenv(name, value.toRawUTF8(), 1);
#endif
}

/// A folder of its own that goes when the test does.
struct TemporaryFolder {
    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("magda-arrange-" + juce::Uuid().toString());
    TemporaryFolder() {
        folder.createDirectory();
    }
    ~TemporaryFolder() {
        folder.deleteRecursively();
    }
    juce::String path(const char* name) const {
        return folder.getChildFile(name).getFullPathName();
    }
};

}  // namespace

TEST_CASE("project.updateSettings changes what it is given and nothing else",
          "[remote][arrange]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    api.project_.info.timelineLengthBars = 64;
    api.project_.info.metadata.artist = "Someone";
    RemoteApiService service(api);

    const auto initial = run(service, "project.getSettings", emptyInput());
    REQUIRE(initial.ok);
    REQUIRE(matchesSchema(initial, "project.getSettings"));
    CHECK(static_cast<int>(initial.result["timelineLengthBars"]) == 64);
    CHECK(initial.result["metadata"]["artist"].toString() == "Someone");
    CHECK(static_cast<int>(initial.result["keyRoot"]) == -1);

    const auto changed =
        run(service, "project.updateSettings",
            object({{"timelineLengthBars", 128},
                    {"keyRoot", 9},
                    {"keyQuality", "minor"},
                    {"metadata", object({{"title", "A Song"}})}}));
    REQUIRE(changed.ok);
    REQUIRE(matchesSchema(changed, "project.updateSettings"));
    CHECK(api.project_.info.timelineLengthBars == 128);
    CHECK(api.project_.info.keyRoot == 9);
    CHECK(api.project_.info.keyQuality == 1);
    CHECK(api.project_.info.metadata.title == "A Song");
    // A field left out keeps its value.
    CHECK(api.project_.info.metadata.artist == "Someone");
    CHECK(api.project_.dirty);
    // The live timeline takes the new length as the settings dialog gives it.
    REQUIRE(api.timeline_.appliedLengths == std::vector<int>{128});
    // Not an undo step, as in the dialog.
    CHECK(api.undo_.executeCalls == 0);

    api.project_.dirty = false;
    const auto same = run(service, "project.updateSettings", object({{"keyRoot", 9}}));
    REQUIRE(same.ok);
    CHECK_FALSE(api.project_.dirty);
    CHECK(api.timeline_.appliedLengths.size() == 1);
}

TEST_CASE("project.updateSettings refuses what the settings dialog cannot hold",
          "[remote][arrange]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    for (const auto& input : {object({{"timelineLengthBars", 100}}),
                              object({{"renderBitDepth", 20}}),
                              object({{"sampleRate", 12345}}),
                              object({{"metadata", object({{"mood", "blue"}})}})}) {
        const auto refused = run(service, "project.updateSettings", input);
        INFO(juce::JSON::toString(input));
        REQUIRE_FALSE(refused.ok);
        CHECK(refused.error.code == ErrorCode::ValidationFailed);
    }
    CHECK_FALSE(api.project_.dirty);

    api.project_.open = false;
    const auto closed = run(service, "project.updateSettings", object({{"keyRoot", 2}}));
    REQUIRE_FALSE(closed.ok);
    CHECK(closed.error.code == ErrorCode::Conflict);
}

TEST_CASE("project.listRecent answers the application's list", "[remote][arrange]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    api.project_.recent = {{"C:/Songs/First Song.mgd", true}, {"C:/Songs/Gone.mgd", false}};
    RemoteApiService service(api);

    const auto listed = run(service, "project.listRecent", emptyInput());
    REQUIRE(listed.ok);
    REQUIRE(matchesSchema(listed, "project.listRecent"));
    REQUIRE(listed.result.size() == 2);
    CHECK(listed.result[0]["name"].toString() == "First Song");
    CHECK(static_cast<bool>(listed.result[0]["exists"]));
    CHECK_FALSE(static_cast<bool>(listed.result[1]["exists"]));
}

TEST_CASE("recovery lists, opens and deletes kept unsaved work", "[remote][arrange]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RecoveredProject untitled;
    untitled.id = "3f2a";
    untitled.name = "Untitled";
    untitled.saved = juce::Time(2026, 11, 3, 21, 4, 0);
    untitled.version = "0.4.0";
    untitled.tracks = 3;
    untitled.clips = 5;
    untitled.sizeBytes = 2048;
    RecoveredProject song;
    song.id = "legacy";
    song.name = "Song";
    song.originalPath = "C:/Songs/Song/Song.mgd";
    song.legacy = true;
    api.project_.recovered = {untitled, song};
    RemoteApiService service(api);

    const auto listed = run(service, "recovery.list", emptyInput());
    REQUIRE(listed.ok);
    REQUIRE(matchesSchema(listed, "recovery.list"));
    REQUIRE(listed.result["entries"].size() == 2);
    CHECK(static_cast<int>(listed.result["retentionDays"]) == 30);
    const auto& first = listed.result["entries"][0];
    CHECK(first["id"].toString() == "3f2a");
    CHECK(first["originalPath"].toString().isEmpty());
    CHECK(first["savedAt"].toString().startsWith("2026-12-03T21:04"));
    CHECK(static_cast<int>(first["tracks"]) == 3);
    CHECK(static_cast<double>(first["sizeBytes"]) == 2048.0);
    // A time nobody wrote down is no time rather than 1970.
    CHECK(listed.result["entries"][1]["savedAt"].toString().isEmpty());
    CHECK(static_cast<bool>(listed.result["entries"][1]["legacy"]));

    SECTION("an unsaved project is not replaced unasked") {
        api.project_.dirty = true;
        const auto refused = run(service, "recovery.recover", object({{"id", "3f2a"}}));
        REQUIRE_FALSE(refused.ok);
        CHECK(refused.error.code == ErrorCode::Conflict);
        CHECK(api.project_.recovered.size() == 2);

        const auto recovered = run(service, "recovery.recover",
                                   object({{"id", "3f2a"}, {"discardUnsavedChanges", true}}));
        REQUIRE(recovered.ok);
        REQUIRE(matchesSchema(recovered, "recovery.recover"));
        CHECK(static_cast<bool>(recovered.result["dirty"]));
        CHECK_FALSE(static_cast<bool>(recovered.result["hasSaveTarget"]));
        CHECK(recovered.result["path"].toString().isEmpty());
        CHECK(api.project_.recovered.size() == 1);
    }

    SECTION("work on a saved project comes back under its file") {
        const auto recovered = run(service, "recovery.recover", object({{"id", "legacy"}}));
        REQUIRE(recovered.ok);
        CHECK(recovered.result["path"].toString() == "C:/Songs/Song/Song.mgd");
        CHECK(static_cast<bool>(recovered.result["dirty"]));
        CHECK(static_cast<bool>(recovered.result["hasSaveTarget"]));
    }

    SECTION("a snapshot that will not load is kept") {
        api.project_.recoverSucceeds = false;
        const auto failed = run(service, "recovery.recover", object({{"id", "3f2a"}}));
        REQUIRE_FALSE(failed.ok);
        CHECK(failed.error.code == ErrorCode::InternalError);
        CHECK(failed.error.message.contains("refused by the test"));
        CHECK(api.project_.recovered.size() == 2);
    }

    SECTION("discard deletes one and answers the rest") {
        const auto discarded = run(service, "recovery.discard", object({{"id", "3f2a"}}));
        REQUIRE(discarded.ok);
        REQUIRE(matchesSchema(discarded, "recovery.discard"));
        REQUIRE(discarded.result["entries"].size() == 1);
        CHECK(discarded.result["entries"][0]["id"].toString() == "legacy");
    }

    SECTION("an id nobody has is not found") {
        CHECK(run(service, "recovery.recover", object({{"id", "gone"}})).error.code ==
              ErrorCode::NotFound);
        CHECK(run(service, "recovery.discard", object({{"id", "gone"}})).error.code ==
              ErrorCode::NotFound);
    }

    SECTION("reading needs no more than read; opening and deleting are edits") {
        RequestContext reader = fullyGrantedContext();
        reader.scopes = {Scope::Read};
        CHECK(run(service, "recovery.list", emptyInput(), reader).ok);
        CHECK(run(service, "recovery.recover", object({{"id", "3f2a"}}), reader).error.code ==
              ErrorCode::PermissionDenied);
        CHECK(run(service, "recovery.discard", object({{"id", "3f2a"}}), reader).error.code ==
              ErrorCode::PermissionDenied);
        CHECK(api.project_.recovered.size() == 2);
    }
}

TEST_CASE("project.exportMidi writes the arrangement's MIDI clips", "[remote][arrange]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    api.project_.info.tempo = 100.0;
    seedTrack(api, 1, "Keys");
    seedTrack(api, 2, "Bass");
    seedTrack(api, 3, "Silent");
    seedMidiClip(api, 10, 1, 0.0, {60, 64, 67});
    seedMidiClip(api, 11, 2, 4.0, {36});
    seedMidiClip(api, 12, 3, 0.0, {});
    RemoteApiService service(api);
    const TemporaryFolder folder;

    const auto perTrack = run(service, "project.exportMidi",
                              object({{"path", folder.path("song.mid")},
                                      {"overwritePolicy", "fail"}}));
    REQUIRE(perTrack.ok);
    REQUIRE(matchesSchema(perTrack, "project.exportMidi"));
    CHECK(static_cast<int>(perTrack.result["type"]) == 1);
    CHECK(static_cast<int>(perTrack.result["trackCount"]) == 2);
    CHECK(static_cast<int>(perTrack.result["clipCount"]) == 2);
    CHECK(static_cast<double>(perTrack.result["endBeat"]) == 8.0);

    juce::MidiFile written;
    {
        juce::FileInputStream stream(folder.folder.getChildFile("song.mid"));
        REQUIRE(stream.openedOk());
        REQUIRE(written.readFrom(stream));
    }
    // The tempo track, then one track for each MAGDA track that holds MIDI.
    REQUIRE(written.getNumTracks() == 3);
    int noteOns = 0;
    for (int track = 1; track < written.getNumTracks(); ++track)
        for (const auto* event : *written.getTrack(track))
            noteOns += event->message.isNoteOn() ? 1 : 0;
    CHECK(noteOns == 4);

    // The file is there now, and only an explicit replace writes over it.
    const auto again = run(service, "project.exportMidi",
                           object({{"path", folder.path("song.mid")},
                                   {"overwritePolicy", "fail"}}));
    REQUIRE_FALSE(again.ok);
    CHECK(again.error.code == ErrorCode::Conflict);

    const auto oneTrack = run(service, "project.exportMidi",
                              object({{"path", folder.path("song.mid")},
                                      {"type", 0},
                                      {"trackIds", array({2})},
                                      {"overwritePolicy", "replace"}}));
    REQUIRE(oneTrack.ok);
    CHECK(static_cast<int>(oneTrack.result["type"]) == 0);
    CHECK(static_cast<int>(oneTrack.result["clipCount"]) == 1);

    const auto empty =
        run(service, "project.exportMidi",
            object({{"path", folder.path("empty.mid")},
                    {"range", object({{"startBeat", 100.0}, {"endBeat", 104.0}})},
                    {"overwritePolicy", "fail"}}));
    REQUIRE_FALSE(empty.ok);
    CHECK(empty.error.code == ErrorCode::Conflict);
    CHECK_FALSE(folder.folder.getChildFile("empty.mid").existsAsFile());

    const auto wrongKind = run(service, "project.exportMidi",
                               object({{"path", folder.path("song.wav")},
                                       {"overwritePolicy", "fail"}}));
    REQUIRE_FALSE(wrongKind.ok);
    CHECK(wrongKind.error.code == ErrorCode::ValidationFailed);
}

TEST_CASE("project.exportDawProject writes where it is told and nowhere else",
          "[remote][arrange]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    const TemporaryFolder folder;

    const auto written = run(service, "project.exportDawProject",
                             object({{"path", folder.path("song.dawproject")},
                                     {"overwritePolicy", "fail"}}));
    REQUIRE(written.ok);
    REQUIRE(matchesSchema(written, "project.exportDawProject"));
    CHECK(api.project_.lastExportDestination.getFileName() == "song.dawproject");
    CHECK(static_cast<int>(written.result["bytes"]) > 0);

    const auto relative = run(service, "project.exportDawProject",
                              object({{"path", "song.dawproject"}, {"overwritePolicy", "fail"}}));
    REQUIRE_FALSE(relative.ok);
    CHECK(relative.error.code == ErrorCode::ValidationFailed);

    api.project_.exportSucceeds = false;
    const auto failed = run(service, "project.exportDawProject",
                            object({{"path", folder.path("other.dawproject")},
                                    {"overwritePolicy", "fail"}}));
    REQUIRE_FALSE(failed.ok);
    // The serializer's own words can name files; they stay off the wire.
    CHECK_FALSE(failed.error.message.contains("refused by the test"));
}

TEST_CASE("project.importDawProject refuses before it touches an unsaved project",
          "[remote][arrange]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    const TemporaryFolder folder;
    folder.folder.getChildFile("song.dawproject").replaceWithText("archive");
    folder.folder.getChildFile("song.txt").replaceWithText("text");

    const auto missing = run(service, "project.importDawProject",
                             object({{"path", folder.path("none.dawproject")},
                                     {"dirtyPolicy", "fail"}}));
    REQUIRE_FALSE(missing.ok);

    const auto wrongKind = run(service, "project.importDawProject",
                               object({{"path", folder.path("song.txt")},
                                       {"dirtyPolicy", "discard"}}));
    REQUIRE_FALSE(wrongKind.ok);

    api.project_.dirty = true;
    const auto unsaved = run(service, "project.importDawProject",
                             object({{"path", folder.path("song.dawproject")},
                                     {"dirtyPolicy", "fail"}}));
    REQUIRE_FALSE(unsaved.ok);
    CHECK(api.project_.lastImportSource == juce::File());
}

TEST_CASE("an edit of time on every track takes the markers and the tempo along",
          "[remote][arrange]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    seedTrack(api, 1, "Keys");
    RemoteApiService service(api);

    const auto everywhere =
        run(service, "range.insertTime", object({{"atBeat", 4.0}, {"lengthBeats", 8.0}}));
    REQUIRE(everywhere.ok);
    REQUIRE(matchesSchema(everywhere, "range.insertTime"));
    CHECK(static_cast<bool>(everywhere.result["allTracks"]));
    REQUIRE(api.timeline_.ripples.size() == 1);
    CHECK(api.timeline_.ripples[0].kind == TimeRipple::Insert);
    CHECK(api.timeline_.ripples[0].startBeat == 4.0);
    CHECK(api.timeline_.ripples[0].endBeat == 12.0);
    // The clips' command and the tempo curve's, in the request's one undo step.
    REQUIRE(api.undo_.commands.size() == 2);
    CHECK(dynamic_cast<InsertTimeCommand*>(api.undo_.commands[0].get()) != nullptr);
    CHECK(dynamic_cast<RippleTempoAutomationCommand*>(api.undo_.commands[1].get()) != nullptr);
    CHECK(api.undo_.maxCompoundDepth == 1);

    const auto oneTrack =
        run(service, "range.removeTime",
            object({{"startBeat", 4.0}, {"endBeat", 8.0}, {"trackIds", array({1})}}));
    REQUIRE(oneTrack.ok);
    CHECK_FALSE(static_cast<bool>(oneTrack.result["allTracks"]));
    // One track's time is its own: the markers stay.
    CHECK(api.timeline_.ripples.size() == 1);
    REQUIRE(api.undo_.commands.size() == 3);
    CHECK(dynamic_cast<RippleDeleteRangeCommand*>(api.undo_.commands[2].get()) != nullptr);

    const auto cleared = run(service, "range.clear", object({{"startBeat", 0.0}, {"endBeat", 4.0}}));
    REQUIRE(cleared.ok);
    // Clearing leaves time where it is, so nothing else moves either.
    CHECK(api.timeline_.ripples.size() == 1);
    REQUIRE(api.undo_.commands.size() == 4);
    CHECK(dynamic_cast<DeleteTimeSelectionCommand*>(api.undo_.commands[3].get()) != nullptr);

    const auto split = run(service, "range.split", object({{"beats", array({8.0, 4.0, 8.0})}}));
    REQUIRE(split.ok);
    // One cut for each different beat.
    CHECK(api.undo_.commands.size() == 6);
}

TEST_CASE("the range operations refuse a range or a track that is not there",
          "[remote][arrange]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    seedTrack(api, 1, "Keys");
    RemoteApiService service(api);

    for (const char* name : {"range.removeTime", "range.clear", "range.duplicate"}) {
        INFO(name);
        const auto backwards = run(service, name, object({{"startBeat", 8.0}, {"endBeat", 4.0}}));
        REQUIRE_FALSE(backwards.ok);
        CHECK(backwards.error.code == ErrorCode::ValidationFailed);
        const auto noTrack =
            run(service, name,
                object({{"startBeat", 0.0}, {"endBeat", 4.0}, {"trackIds", array({77})}}));
        REQUIRE_FALSE(noTrack.ok);
        CHECK(noTrack.error.code == ErrorCode::NotFound);
    }
    CHECK(api.undo_.commands.empty());
    CHECK(api.timeline_.ripples.empty());
}

TEST_CASE("presets, copies and notes name something that exists", "[remote][arrange]") {
    const MessageThreadRelaxation relaxation;
    // The preset library of the test is an empty folder, never the user's own.
    const TemporaryFolder library;
    setEnvironment("MAGDA_PRESETS_DIR", library.folder.getFullPathName());
    MockMagdaApi api;
    seedTrack(api, 1, "Keys");
    RemoteApiService service(api);

    const auto noTrack =
        run(service, "trackPresets.save", object({{"trackId", 9}, {"name", "Warm Keys"}}));
    REQUIRE_FALSE(noTrack.ok);
    CHECK(noTrack.error.code == ErrorCode::NotFound);

    // A name the file system would rewrite is refused, not saved as something else.
    for (const char* name : {"Bass/", "/Bass", "Bass//Sub", "a:b", "..", " "}) {
        INFO(name);
        const auto refused =
            run(service, "trackPresets.save", object({{"trackId", 1}, {"name", name}}));
        REQUIRE_FALSE(refused.ok);
        CHECK(refused.error.code == ErrorCode::ValidationFailed);
    }

    const auto noPreset =
        run(service, "trackPresets.remove", object({{"presetId", "track-preset:none"}}));
    REQUIRE_FALSE(noPreset.ok);
    CHECK(noPreset.error.code == ErrorCode::NotFound);

    const auto noCopy = run(service, "tracks.duplicate", object({{"trackId", 9}}));
    REQUIRE_FALSE(noCopy.ok);
    CHECK(noCopy.error.code == ErrorCode::NotFound);

    const auto noNote =
        run(service, "tracks.auditionNote", object({{"trackId", 9}, {"note", 60}}));
    REQUIRE_FALSE(noNote.ok);
    CHECK(noNote.error.code == ErrorCode::NotFound);

    const auto held = run(service, "tracks.auditionNote",
                          object({{"trackId", 1}, {"note", 60}, {"gate", "on"}}));
    REQUIRE(held.ok);
    REQUIRE(matchesSchema(held, "tracks.auditionNote"));
    // Heard, never recorded: not an undo step.
    CHECK(api.undo_.executeCalls == 0);

    const auto noClip = run(service, "clips.flatten", object({{"clipId", 5}}));
    REQUIRE_FALSE(noClip.ok);
    CHECK(noClip.error.code == ErrorCode::NotFound);
}

TEST_CASE("the new writes ask for the scope of what they change", "[remote][arrange]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    seedTrack(api, 1, "Keys");
    RemoteApiService service(api);

    RequestContext reader = fullyGrantedContext();
    reader.scopes = {Scope::Read};
    REQUIRE(run(service, "project.getSettings", emptyInput(), reader).ok);
    REQUIRE(run(service, "project.listRecent", emptyInput(), reader).ok);

    for (const auto& [name, input] : std::initializer_list<std::pair<const char*, juce::var>>{
             {"project.updateSettings", object({{"keyRoot", 2}})},
             {"trackPresets.save", object({{"trackId", 1}, {"name", "Keys"}})},
             {"tracks.duplicate", object({{"trackId", 1}})},
             {"tracks.auditionNote", object({{"trackId", 1}, {"note", 60}, {"gate", "on"}})},
             {"range.insertTime", object({{"atBeat", 0.0}, {"lengthBeats", 4.0}})},
             {"range.split", object({{"beats", array({4.0})}})},
             {"clips.render", object({{"clipId", 1}, {"mode", "clip"}})},
             {"project.exportMidi", object({{"path", "C:/x.mid"}, {"overwritePolicy", "fail"}})}}) {
        INFO(name);
        const auto denied = run(service, name, input, reader);
        REQUIRE_FALSE(denied.ok);
        CHECK(denied.error.code == ErrorCode::PermissionDenied);
    }
    CHECK(api.undo_.commands.empty());
    CHECK_FALSE(api.project_.dirty);

    // A note is the transport's to play, without the right to edit.
    RequestContext player = fullyGrantedContext();
    player.scopes = {Scope::Read, Scope::Transport};
    CHECK(run(service, "tracks.auditionNote",
              object({{"trackId", 1}, {"note", 60}, {"gate", "on"}}), player)
              .ok);
    CHECK_FALSE(run(service, "tracks.duplicate", object({{"trackId", 1}}), player).ok);
}

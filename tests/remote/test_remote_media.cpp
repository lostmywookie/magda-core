// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "MockMagdaApi.hpp"
#include "RemoteTestScopes.hpp"
#include "magda/daw/api/remote_engine_jobs.hpp"
#include "magda/daw/api/remote_service.hpp"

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

juce::var list(std::initializer_list<juce::var> items) {
    juce::Array<juce::var> array;
    for (const auto& item : items)
        array.add(item);
    return array;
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

/// A folder that is absolute on whatever this runs on; nothing is written to it.
juce::File folderOf(const char* name) {
    return juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile(name);
}

std::string fileIn(const juce::File& folder, const char* name) {
    return folder.getChildFile(name).getFullPathName().toStdString();
}

int count(const Response& response, const char* field = "items") {
    const auto* array = response.result[field].getArray();
    return array == nullptr ? -1 : array->size();
}

/// Runs a file task where it is asked for, so a job has ended by the time its start answers.
class InlineFileTasks final : public EngineJobSource {
  public:
    EngineJobStartStatus renderRange(OfflineRenderRequest, std::shared_ptr<std::atomic_bool>,
                                     ProgressCallback, CompletionCallback) override {
        return EngineJobStartStatus::Unsupported;
    }
    EngineJobStartStatus freezeTrack(TrackId, std::shared_ptr<std::atomic_bool>, ProgressCallback,
                                     CompletionCallback, juce::String&) override {
        return EngineJobStartStatus::Unsupported;
    }
    EngineJobStartStatus startMasterCapture(const juce::String&, const juce::String&,
                                            const MasterCaptureRequest&) override {
        return EngineJobStartStatus::Unsupported;
    }
    MasterCaptureResult stopMasterCapture(const juce::String&) override {
        return {false, "not active"};
    }
    void cancelMasterCapture(const juce::String&) override {}
    MasterCaptureSnapshot masterCaptureStatus() const override {
        return {};
    }
    EngineJobStartStatus runFileTask(std::function<void()> work, std::shared_ptr<std::atomic_bool>,
                                     std::function<void()> onComplete) override {
        if (start != EngineJobStartStatus::Started)
            return start;
        work();
        onComplete();
        return start;
    }
    void shutdown() override {}

    EngineJobStartStatus start = EngineJobStartStatus::Started;
};

/// Three drum hits and a bass loop under one folder.
juce::File giveLibrary(MockMagdaApi& api) {
    const auto folder = folderOf("magda-media-test");
    auto& media = api.media_;
    media.add(1, fileIn(folder, "kick 01.wav"), "drum", {"kick", "808"});
    media.add(2, fileIn(folder, "snare 01.wav"), "drum", {"snare"});
    media.add(3, fileIn(folder, "hat closed.wav"), "drum", {"hat"});
    auto& bass = media.add(4, fileIn(folder.getChildFile("loops"), "bass 120.wav"), "bass");
    bass.shape = "loop";
    bass.bpm = 120.0;
    bass.keyRoot = "A";
    bass.keyScale = "minor";
    bass.durationS = 8.0;
    return folder;
}

}  // namespace

TEST_CASE("media.getLibrary and media.search page through the library", "[remote][media]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    // No database: the library still answers what it is, and a search says why not.
    const auto none = run(service, "media.getLibrary", emptyInput());
    REQUIRE(none.ok);
    REQUIRE(matchesSchema(none, "media.getLibrary"));
    REQUIRE_FALSE(static_cast<bool>(none.result["available"]));
    const auto closed = run(service, "media.search", emptyInput());
    REQUIRE_FALSE(closed.ok);
    REQUIRE(closed.error.code == ErrorCode::Conflict);

    giveLibrary(api);
    const auto library = run(service, "media.getLibrary", emptyInput());
    REQUIRE(matchesSchema(library, "media.getLibrary"));
    REQUIRE(static_cast<int>(library.result["totalFiles"]) == 4);
    REQUIRE(library.result["indexing"].isVoid());
    REQUIRE(library.result["last"].isVoid());

    const auto all = run(service, "media.search", emptyInput());
    REQUIRE(all.ok);
    REQUIRE(matchesSchema(all, "media.search"));
    REQUIRE(count(all) == 4);
    REQUIRE(static_cast<int>(all.result["total"]) == 4);
    REQUIRE_FALSE(static_cast<bool>(all.result["semantic"]));
    REQUIRE(api.media_.lastQuery->limit == 100);

    const auto& kick = (*all.result["items"].getArray())[0];
    REQUIRE(kick["name"].toString() == "kick 01");
    REQUIRE(kick["format"].toString() == "wav");
    REQUIRE(kick["bpm"].isVoid());
    REQUIRE(kick["score"].isVoid());
    REQUIRE(static_cast<bool>(kick["missing"]));

    const auto page = run(service, "media.search",
                          object({{"family", "drum"}, {"limit", 2}, {"offset", 2}}));
    REQUIRE(matchesSchema(page, "media.search"));
    REQUIRE(count(page) == 1);
    REQUIRE(static_cast<int>(page.result["total"]) == 3);
    REQUIRE(static_cast<int>(page.result["offset"]) == 2);

    const auto loops = run(service, "media.search",
                           object({{"shape", "loop"},
                                   {"bpmMin", 100},
                                   {"bpmMax", 130},
                                   {"sort", "bpm"},
                                   {"descending", true}}));
    REQUIRE(count(loops) == 1);
    REQUIRE(static_cast<double>((*loops.result["items"].getArray())[0]["bpm"]) == 120.0);
    REQUIRE((*loops.result["items"].getArray())[0]["keyRoot"].toString() == "A");
    REQUIRE(api.media_.lastQuery->sort.field == media::QuerySortField::Bpm);
    REQUIRE_FALSE(api.media_.lastQuery->sort.ascending);

    // Words decide the order, so how many there are in all is not known.
    const auto words = run(service, "media.search", object({{"text", " snare "}}));
    REQUIRE(count(words) == 1);
    REQUIRE(words.result["total"].isVoid());
    REQUIRE(*api.media_.lastQuery->text == "snare");

    const auto backwards =
        run(service, "media.search", object({{"bpmMin", 140}, {"bpmMax", 90}}));
    REQUIRE_FALSE(backwards.ok);
    REQUIRE(backwards.error.code == ErrorCode::ValidationFailed);

    const auto tags = run(service, "media.listTags", object({{"prefix", "k"}}));
    REQUIRE(tags.ok);
    REQUIRE(matchesSchema(tags, "media.listTags"));
    REQUIRE(count(tags, "tags") == 1);
    REQUIRE(all.revision == INITIAL_REVISION);
}

TEST_CASE("media.update, resetDetected and remove change rows, not the project",
          "[remote][media]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    giveLibrary(api);

    const auto tagged = run(service, "media.update",
                            object({{"fileIds", list({1, 2})},
                                    {"tags", list({"punchy", " tight "})},
                                    {"bpm", 98.5}}));
    REQUIRE(tagged.ok);
    REQUIRE(matchesSchema(tagged, "media.update"));
    REQUIRE(static_cast<int>(tagged.result["changed"]) == 2);
    REQUIRE(count(tagged) == 2);
    REQUIRE(api.media_.rows[0].tags == std::vector<std::string>{"punchy", "tight"});
    REQUIRE(*api.media_.rows[1].bpm == 98.5);
    REQUIRE(api.media_.rows[2].tags == std::vector<std::string>{"hat"});
    // The library is the machine's: no undo step, no revision.
    REQUIRE(tagged.revision == INITIAL_REVISION);

    const auto named =
        run(service, "media.update", object({{"fileIds", list({3})}, {"name", "Closed hat"}}));
    REQUIRE(named.ok);
    REQUIRE((*named.result["items"].getArray())[0]["name"].toString() == "Closed hat");

    const auto twoNames =
        run(service, "media.update", object({{"fileIds", list({1, 2})}, {"name", "Both"}}));
    REQUIRE_FALSE(twoNames.ok);
    REQUIRE(twoNames.error.code == ErrorCode::ValidationFailed);

    const auto nothing = run(service, "media.update", object({{"fileIds", list({1})}}));
    REQUIRE_FALSE(nothing.ok);
    REQUIRE(nothing.error.code == ErrorCode::ValidationFailed);

    const auto unknown =
        run(service, "media.update", object({{"fileIds", list({1, 99})}, {"family", "fx"}}));
    REQUIRE_FALSE(unknown.ok);
    REQUIRE(unknown.error.code == ErrorCode::NotFound);
    REQUIRE(api.media_.rows[0].family == "drum");

    const auto reset = run(service, "media.resetDetected", object({{"fileIds", list({2, 4})}}));
    REQUIRE(reset.ok);
    REQUIRE(matchesSchema(reset, "media.resetDetected"));
    REQUIRE(static_cast<int>(reset.result["changed"]) == 1);
    REQUIRE_FALSE(api.media_.rows[1].bpm.has_value());

    const auto removed = run(service, "media.remove", object({{"fileIds", list({1, 99})}}));
    REQUIRE(removed.ok);
    REQUIRE(matchesSchema(removed, "media.remove"));
    REQUIRE(static_cast<int>(removed.result["removed"]) == 1);
    REQUIRE(api.media_.rows.size() == 3);
}

TEST_CASE("media.indexFolder reads one folder at a time", "[remote][media]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    const auto folder = giveLibrary(api);
    const auto here = juce::File::getSpecialLocation(juce::File::tempDirectory);

    const auto relative = run(service, "media.indexFolder", object({{"path", "samples"}}));
    REQUIRE_FALSE(relative.ok);
    REQUIRE(relative.error.code == ErrorCode::ValidationFailed);

    const auto missing =
        run(service, "media.indexFolder",
            object({{"path", here.getChildFile("magda-no-such-folder").getFullPathName()}}));
    REQUIRE_FALSE(missing.ok);
    REQUIRE(missing.error.code == ErrorCode::NotFound);
    REQUIRE(api.media_.indexRequests.empty());

    const auto started = run(service, "media.indexFolder",
                             object({{"path", here.getFullPathName()},
                                     {"mode", "new"},
                                     {"tags", list({"pack"})},
                                     {"tagFolderName", true}}));
    REQUIRE(started.ok);
    REQUIRE(matchesSchema(started, "media.indexFolder"));
    REQUIRE(started.result["indexing"]["mode"].toString() == "new");
    REQUIRE(started.result["indexing"]["stage"].toString() == "scan");
    REQUIRE(api.media_.indexRequests.size() == 1);
    REQUIRE(api.media_.indexRequests[0].mode == media::MediaDbIndexer::Mode::OnlyNew);
    REQUIRE(api.media_.indexRequests[0].customTags == std::vector<std::string>{"pack"});
    REQUIRE(api.media_.indexRequests[0].tagRootFolderName);
    REQUIRE_FALSE(api.media_.indexRequests[0].tagPathNodes);
    REQUIRE(started.revision == INITIAL_REVISION);

    const auto second =
        run(service, "media.indexFolder", object({{"path", here.getFullPathName()}}));
    REQUIRE_FALSE(second.ok);
    REQUIRE(second.error.code == ErrorCode::Conflict);

    // Rows cannot be dropped from under the scan that is writing them.
    const auto busy =
        run(service, "media.removeFolder", object({{"path", here.getFullPathName()}}));
    REQUIRE_FALSE(busy.ok);
    REQUIRE(busy.error.code == ErrorCode::Conflict);

    const auto stopped = run(service, "media.cancelIndex", emptyInput());
    REQUIRE(stopped.ok);
    REQUIRE(matchesSchema(stopped, "media.cancelIndex"));
    REQUIRE(stopped.result["indexing"].isVoid());
    REQUIRE(static_cast<bool>(stopped.result["last"]["cancelled"]));
    REQUIRE(run(service, "media.cancelIndex", emptyInput()).ok);

    const auto known =
        run(service, "media.getFolder", object({{"path", folder.getFullPathName()}}));
    REQUIRE(known.ok);
    REQUIRE(matchesSchema(known, "media.getFolder"));
    REQUIRE(static_cast<bool>(known.result["indexed"]));

    const auto forgotten = run(service, "media.removeFolder",
                               object({{"path", folder.getChildFile("loops").getFullPathName()}}));
    REQUIRE(forgotten.ok);
    REQUIRE(matchesSchema(forgotten, "media.removeFolder"));
    REQUIRE(static_cast<int>(forgotten.result["removed"]) == 1);
    REQUIRE(api.media_.rows.size() == 3);
}

TEST_CASE("media.searchRanked is a job whose result is a page", "[remote][media]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    giveLibrary(api);
    // A job belongs to the connection that asked for it.
    auto client = fullyGrantedContext();
    client.clientId = "media-client";

    // No engine attached: there is no worker to rank on.
    const auto noEngine = run(service, "media.searchRanked", object({{"text", "warm pad"}}), client);
    REQUIRE_FALSE(noEngine.ok);

    auto engine = std::make_shared<InlineFileTasks>();
    service.setEngineJobSource(engine);

    const auto neither = run(service, "media.searchRanked", emptyInput(), client);
    REQUIRE_FALSE(neither.ok);
    REQUIRE(neither.error.code == ErrorCode::ValidationFailed);
    const auto both =
        run(service, "media.searchRanked", object({{"text", "kick"}, {"similarTo", 1}}), client);
    REQUIRE_FALSE(both.ok);
    REQUIRE(both.error.code == ErrorCode::ValidationFailed);

    // Meaning needs the text model; likeness needs only what indexing left.
    const auto noModels = run(service, "media.searchRanked", object({{"text", "warm pad"}}), client);
    REQUIRE_FALSE(noModels.ok);
    REQUIRE(noModels.error.code == ErrorCode::Conflict);
    const auto stranger = run(service, "media.searchRanked", object({{"similarTo", 99}}), client);
    REQUIRE_FALSE(stranger.ok);
    REQUIRE(stranger.error.code == ErrorCode::NotFound);
    REQUIRE(api.media_.rankedCalls == 0);

    const auto alike =
        run(service, "media.searchRanked", object({{"similarTo", 1}, {"limit", 2}}), client);
    REQUIRE(alike.ok);
    REQUIRE(matchesSchema(alike, "media.searchRanked"));
    REQUIRE(alike.result["kind"].toString() == "media.searchRanked");
    REQUIRE(alike.result["state"].toString() == "completed");
    const auto& ranked = alike.result["result"];
    REQUIRE(static_cast<bool>(ranked["semantic"]));
    REQUIRE(ranked["items"].getArray()->size() == 2);
    REQUIRE(static_cast<int>((*ranked["items"].getArray())[0]["id"]) == 2);
    REQUIRE(static_cast<double>((*ranked["items"].getArray())[0]["score"]) == 0.5);
    REQUIRE(ranked["total"].isVoid());
    REQUIRE(api.media_.lastQuery->limit == 2);

    api.media_.view.sampleTaggerInstalled = true;
    const auto meant = run(service, "media.searchRanked", object({{"text", "warm pad"}}), client);
    REQUIRE(meant.ok);
    REQUIRE(meant.result["state"].toString() == "completed");
    REQUIRE(api.media_.lastQuery->limit == 50);

    api.media_.rankedRefusal = "that file has not been analysed";
    const auto refused = run(service, "media.searchRanked", object({{"similarTo", 1}}), client);
    REQUIRE(refused.ok);
    REQUIRE(refused.result["state"].toString() == "failed");
    REQUIRE(refused.result["error"]["message"].toString() == "that file has not been analysed");

    engine->start = EngineJobStartStatus::Busy;
    const auto crowded = run(service, "media.searchRanked", object({{"similarTo", 1}}), client);
    REQUIRE(crowded.ok);
    REQUIRE(crowded.result["state"].toString() == "failed");
}

TEST_CASE("media favourites and the scopes of the library", "[remote][media]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    const auto folder = giveLibrary(api);

    const auto empty = run(service, "media.getFavorites", emptyInput());
    REQUIRE(empty.ok);
    REQUIRE(matchesSchema(empty, "media.getFavorites"));
    REQUIRE(count(empty, "paths") == 0);

    const auto set = run(service, "media.setFavorites",
                         object({{"paths", list({folder.getFullPathName()})}}));
    REQUIRE(set.ok);
    REQUIRE(matchesSchema(set, "media.setFavorites"));
    REQUIRE(api.media_.favoritePaths.size() == 1);
    const auto relative =
        run(service, "media.setFavorites", object({{"paths", list({"samples"})}}));
    REQUIRE_FALSE(relative.ok);
    REQUIRE(relative.error.code == ErrorCode::ValidationFailed);
    REQUIRE(api.media_.favoritePaths.size() == 1);

    struct Case {
        const char* operation;
        juce::var input;
    };
    const std::vector<Case> writes = {
        {"media.update", object({{"fileIds", list({1})}, {"family", "fx"}})},
        {"media.resetDetected", object({{"fileIds", list({1})}})},
        {"media.remove", object({{"fileIds", list({1})}})},
        {"media.indexFolder", object({{"path", folder.getParentDirectory().getFullPathName()}})},
        {"media.cancelIndex", emptyInput()},
        {"media.removeFolder", object({{"path", folder.getFullPathName()}})},
        {"media.setFavorites", object({{"paths", list({})}})},
    };

    // Editing a project does not carry the machine's library.
    RequestContext editor;
    editor.scopes = ScopeSet{Scope::Read, Scope::Edit, Scope::Transport, Scope::Session};
    for (const auto& write : writes) {
        const auto denied = run(service, write.operation, write.input, editor);
        INFO(write.operation);
        REQUIRE_FALSE(denied.ok);
        REQUIRE(denied.error.code == ErrorCode::PermissionDenied);
    }
    REQUIRE(api.media_.rows.size() == 4);
    REQUIRE(api.media_.rows[0].family == "drum");
    REQUIRE(api.media_.indexRequests.empty());

    RequestContext reader;
    reader.scopes = ScopeSet{Scope::Read};
    for (const auto* operation : {"media.getLibrary", "media.search", "media.getFavorites"})
        REQUIRE(run(service, operation, emptyInput(), reader).ok);
    REQUIRE(run(service, "media.listTags", emptyInput(), reader).ok);
    REQUIRE(
        run(service, "media.getFolder", object({{"path", folder.getFullPathName()}}), reader).ok);

    RequestContext settings;
    settings.scopes = ScopeSet{Scope::Read, Scope::Settings};
    for (const auto& write : writes) {
        const auto allowed = run(service, write.operation, write.input, settings);
        INFO(write.operation);
        REQUIRE(allowed.error.code != ErrorCode::PermissionDenied);
    }
}

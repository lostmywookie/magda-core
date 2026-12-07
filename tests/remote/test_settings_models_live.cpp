// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>

#include "../../magda/daw/api/settings_api_live.hpp"

using namespace magda;

namespace {

/// A model whose downloader is the test's: nothing is fetched and nothing is written.
struct FakeModel {
    ModelView view;
    juce::String downloadProblem;
    juce::String removeProblem;
    juce::StringArray log;

    SettingsApiLive::ModelSource source(const juce::String& id) {
        SettingsApiLive::ModelSource source;
        source.id = id;
        source.view = [this] { return view; };
        source.download = [this](const juce::String& folder) {
            log.add("download" + (folder.isEmpty() ? juce::String() : " into " + folder));
            if (downloadProblem.isEmpty()) {
                view.state = "downloading";
                view.resumable = false;
            }
            return downloadProblem;
        };
        source.cancel = [this] {
            log.add("cancel");
            view.state = "idle";
        };
        source.remove = [this] {
            log.add("remove");
            if (removeProblem.isEmpty()) {
                view.installed = false;
                view.resumable = false;
                view.removable = false;
            }
            return removeProblem;
        };
        return source;
    }
};

const ModelView& modelOf(const std::vector<ModelView>& models, const juce::String& id) {
    const auto found = std::ranges::find(models, id, &ModelView::id);
    REQUIRE(found != models.end());
    return *found;
}

}  // namespace

TEST_CASE("the media and stem models are this library's own", "[settings][models]") {
    SettingsApiLive api;
    const auto models = api.models();
    // Reading them fetches nothing: sizes, folders and whether the files are there.
    for (const char* id : {"sample-tagger", "beat-tracker", "stems-htdemucs", "stems-spleeter"}) {
        const auto& model = modelOf(models, id);
        REQUIRE(model.name.isNotEmpty());
        REQUIRE(model.sizeBytes > 0);
        REQUIRE(model.location.isNotEmpty());
        REQUIRE(model.source.startsWith("https://"));
        REQUIRE(model.state == "idle");
        REQUIRE(model.removable == model.installed);
        REQUIRE_FALSE(model.takesFolder);
    }
    REQUIRE(modelOf(models, "beat-tracker").purpose == "media");
    REQUIRE(modelOf(models, "stems-htdemucs").purpose == "stems");
}

TEST_CASE("a model's download is started, stopped and removed through its source",
          "[settings][models]") {
    using Status = ModelChange::Status;
    SettingsApiLive api;
    FakeModel speech;
    speech.view.name = "Speech";
    speech.view.purpose = "speech";
    speech.view.sizeBytes = 1000;
    FakeModel assistant;
    assistant.view.name = "Assistant";
    assistant.view.purpose = "assistant";
    assistant.view.takesFolder = true;
    api.setModelSources({speech.source("speech")});
    api.addModelSource(assistant.source("llm"));

    SECTION("the list is the sources', under their ids") {
        const auto models = api.models();
        REQUIRE(models.size() == 2);
        REQUIRE(models[0].id == "speech");
        REQUIRE(models[0].sizeBytes == 1000);
        REQUIRE(models[1].id == "llm");

        // A source added under an id that is there takes its place; one taken away is gone.
        FakeModel other;
        other.view.name = "Other speech";
        api.addModelSource(other.source("speech"));
        REQUIRE(api.models().size() == 2);
        REQUIRE(modelOf(api.models(), "speech").name == "Other speech");
        api.removeModelSource("speech");
        REQUIRE(api.models().size() == 1);
        REQUIRE(api.downloadModel("speech", {}).status == Status::NotFound);
    }

    SECTION("a download starts once") {
        REQUIRE(api.downloadModel("nothing", {}).status == Status::NotFound);
        REQUIRE(api.downloadModel("speech", {}).status == Status::Done);
        REQUIRE(modelOf(api.models(), "speech").state == "downloading");
        REQUIRE(api.downloadModel("speech", {}).status == Status::Unchanged);
        speech.view.state = "verifying";
        REQUIRE(api.downloadModel("speech", {}).status == Status::Unchanged);

        speech.view.state = "idle";
        speech.view.installed = true;
        REQUIRE(api.downloadModel("speech", {}).status == Status::Unchanged);
        REQUIRE(speech.log == juce::StringArray{"download"});

        // What the downloader says is wrong is passed on.
        assistant.downloadProblem = "the folder could not be made";
        const auto refused = api.downloadModel("llm", {});
        REQUIRE(refused.status == Status::Failed);
        REQUIRE(refused.message == "the folder could not be made");
    }

    SECTION("a folder goes to a model that takes one") {
        const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory);
        REQUIRE(api.downloadModel("speech", folder.getFullPathName()).status == Status::Invalid);
        REQUIRE(api.downloadModel("llm", "models").status == Status::Invalid);
        REQUIRE(api.downloadModel("llm", folder.getChildFile("magda-no-such-folder")
                                             .getFullPathName())
                    .status == Status::Invalid);
        REQUIRE(speech.log.isEmpty());
        REQUIRE(assistant.log.isEmpty());

        REQUIRE(api.downloadModel("llm", folder.getFullPathName()).status == Status::Done);
        REQUIRE(assistant.log == juce::StringArray{"download into " + folder.getFullPathName()});
    }

    SECTION("a stopped download goes on from its part, or the part is removed") {
        assistant.view.state = "paused";
        assistant.view.resumable = true;
        assistant.view.removable = true;
        REQUIRE(api.cancelModelDownload("llm").status == Status::Unchanged);
        REQUIRE(api.downloadModel("llm", {}).status == Status::Done);
        REQUIRE(api.removeModel("llm").status == Status::Busy);
        REQUIRE(api.cancelModelDownload("llm").status == Status::Done);
        REQUIRE(api.cancelModelDownload("nothing").status == Status::NotFound);

        assistant.view.state = "paused";
        assistant.view.resumable = true;
        REQUIRE(api.removeModel("llm").status == Status::Done);
        REQUIRE(api.removeModel("llm").status == Status::Unchanged);
        REQUIRE(assistant.log == juce::StringArray{"download", "cancel", "remove"});
    }

    SECTION("installed files are removed, unless they are the user's own") {
        REQUIRE(api.removeModel("nothing").status == Status::NotFound);
        REQUIRE(api.removeModel("speech").status == Status::Unchanged);

        speech.view.installed = true;
        speech.view.removable = true;
        speech.removeProblem = "its files could not be deleted";
        const auto failed = api.removeModel("speech");
        REQUIRE(failed.status == Status::Failed);
        REQUIRE(failed.message == "its files could not be deleted");
        speech.removeProblem = {};
        REQUIRE(api.removeModel("speech").status == Status::Done);
        REQUIRE_FALSE(modelOf(api.models(), "speech").installed);

        // The assistant's finished file is kept wherever the user put it.
        assistant.view.installed = true;
        const auto kept = api.removeModel("llm");
        REQUIRE(kept.status == Status::Invalid);
        REQUIRE(kept.message.contains("Assistant"));
        REQUIRE(assistant.log.isEmpty());
    }
}

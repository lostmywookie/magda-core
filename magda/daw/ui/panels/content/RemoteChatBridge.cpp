// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "RemoteChatBridge.hpp"

#include <memory>
#include <optional>
#include <string>

#include "../../../../agents/ai_settings.hpp"
#include "../../../../agents/command_model_downloader.hpp"
#include "../../../../agents/model_downloader.hpp"
#include "../../../../agents/speech_transcriber.hpp"
#include "../../../api/magda_api_live.hpp"
#include "AIChatConsoleContent.hpp"
#include "SpeechModel.hpp"
#include "core/AppPaths.hpp"
#include "core/Config.hpp"

namespace magda::daw::ui {

namespace {

using ModelSource = magda::SettingsApiLive::ModelSource;

/// Where the assistant's model goes when a download names no folder.
juce::File assistantModelFolder() {
    const juce::File configured(
        juce::String::fromUTF8(Config::getInstance().getLocalModelPath().c_str()));
    if (configured.existsAsFile())
        return configured.getParentDirectory();
    return magda::paths::dataDir().getChildFile("Models");
}

juce::String failureText(ModelDownloadManager::Failure failure) {
    using Failure = ModelDownloadManager::Failure;
    switch (failure) {
        case Failure::Unreachable:
            return "the download server could not be reached";
        case Failure::Network:
            return "the connection was lost";
        case Failure::Disk:
            return "the file could not be written; the disk may be full";
        case Failure::Damaged:
            return "the downloaded file is damaged";
        case Failure::Move:
            return "the finished file could not be moved into place";
        case Failure::None:
            break;
    }
    return "the download failed";
}

/// The assistant's own model: one large file, kept where the user says, resumable.
ModelSource assistantModel() {
    ModelSource source;
    source.id = "llm";
    source.view = [] {
        using Phase = ModelDownloadManager::Phase;
        const auto status = ModelDownloadManager::getInstance().status();
        magda::ModelView view;
        view.name = "MAGDA model";
        view.purpose = "assistant";
        view.sizeBytes = ModelDownloadManager::sizeBytes();
        view.source = ModelDownloadManager::sourcePage();
        view.takesFolder = true;

        // The file the embedded provider is set to counts when it is this model.
        const juce::File configured(
            juce::String::fromUTF8(Config::getInstance().getLocalModelPath().c_str()));
        const bool configuredIsIt = configured.existsAsFile() &&
                                    configured.getFileName() == ModelDownloadManager::fileName();
        const bool fetched = status.phase == Phase::Done && status.target.existsAsFile();
        view.installed = fetched || configuredIsIt;
        if (fetched || status.running() || status.resumable)
            view.location = status.target.getFullPathName();
        else if (configuredIsIt)
            view.location = configured.getFullPathName();
        else
            view.location = assistantModelFolder().getFullPathName();

        view.resumable = status.resumable && !status.running();
        view.removable = view.resumable;
        view.bytesDone = status.bytesDone;
        view.bytesTotal = status.bytesTotal;
        switch (status.phase) {
            case Phase::Connecting:
            case Phase::Downloading:
            case Phase::Stopping:
                view.state = "downloading";
                break;
            case Phase::Verifying:
                view.state = "verifying";
                view.bytesDone = status.bytesChecked;
                break;
            case Phase::Paused:
                view.state = "paused";
                break;
            case Phase::Failed:
                view.state = "failed";
                view.error = failureText(status.failure);
                break;
            case Phase::Idle:
            case Phase::Done:
                break;
        }
        return view;
    };
    source.download = [](const juce::String& folder) {
        auto& downloads = ModelDownloadManager::getInstance();
        if (folder.isEmpty() && downloads.status().resumable) {
            downloads.resume();
            return juce::String();
        }
        const auto target = folder.isNotEmpty() ? juce::File(folder) : assistantModelFolder();
        if (!target.isDirectory() && !target.createDirectory())
            return "the folder " + target.getFullPathName() + " could not be made";
        downloads.start(target.getChildFile(ModelDownloadManager::fileName()));
        return juce::String();
    };
    source.cancel = [] { ModelDownloadManager::getInstance().cancel(); };
    // Only the part a stopped download left: a finished file is the user's to keep.
    source.remove = [] {
        ModelDownloadManager::getInstance().discard();
        return juce::String();
    };
    return source;
}

/// The larger command model, in place of the small one that is built in.
ModelSource commandModel() {
    struct Download {
        CommandModelDownloader downloader;
        CommandModelDownloader::Progress last;
    };
    const auto state = std::make_shared<Download>();
    ModelSource source;
    source.id = "command";
    source.view = [state] {
        using Phase = CommandModelDownloader::Phase;
        magda::ModelView view;
        view.name = CommandModelDownloader::displayName();
        view.purpose = "commands";
        view.sizeBytes = CommandModelDownloader::expectedTotalBytes();
        view.installed = CommandModelDownloader::isInstalled();
        view.removable = view.installed;
        view.location = CommandModelDownloader::modelsDir().getFullPathName();
        view.source = CommandModelDownloader::sourceUrl();
        if (state->downloader.isRunning()) {
            view.state = state->last.phase == Phase::Verifying ? "verifying" : "downloading";
            view.bytesDone = state->last.bytesDone;
            view.bytesTotal = state->last.bytesTotal > 0 ? state->last.bytesTotal : view.sizeBytes;
        } else if (state->last.phase == Phase::Failed) {
            view.state = "failed";
            view.error = state->last.errorMessage;
        }
        return view;
    };
    source.download = [state](const juce::String&) {
        state->last = {};
        state->last.phase = CommandModelDownloader::Phase::Downloading;
        state->downloader.start(
            [weak = std::weak_ptr(state)](const CommandModelDownloader::Progress& progress) {
                if (const auto alive = weak.lock())
                    alive->last = progress;
            });
        return juce::String();
    };
    source.cancel = [state] { state->downloader.cancel(); };
    source.remove = [state] {
        state->last = {};
        return CommandModelDownloader::remove() ? juce::String()
                                                : juce::String("its files could not be deleted");
    };
    return source;
}

/// The speech-to-text model, which SpeechModel downloads and then loads.
ModelSource speechModel() {
    ModelSource source;
    source.id = "speech";
    source.view = [] {
        const auto& model = SpeechModel::getInstance();
        magda::ModelView view;
        view.name = "Whisper small (English)";
        view.purpose = "speech";
        view.sizeBytes = SpeechTranscriber::kModelBytes;
        view.installed = model.isDownloaded();
        view.removable = view.installed;
        view.location = SpeechTranscriber::modelsDir().getFullPathName();
        view.source = SpeechTranscriber::modelUrl();
        if (model.isDownloading()) {
            view.state = "downloading";
            view.bytesTotal = view.sizeBytes;
            view.bytesDone = static_cast<juce::int64>(model.downloadProgress() *
                                                      static_cast<double>(view.sizeBytes));
        } else if (!view.installed && model.lastError().isNotEmpty()) {
            view.state = "failed";
            view.error = model.lastError();
        }
        return view;
    };
    source.download = [](const juce::String&) {
        SpeechModel::getInstance().download();
        return juce::String();
    };
    source.cancel = [] { SpeechModel::getInstance().cancelDownload(); };
    source.remove = [] {
        SpeechModel::getInstance().remove();
        return juce::String();
    };
    return source;
}

}  // namespace

RemoteChatBridge::RemoteChatBridge(MagdaApiLive& api) : api_(api) {
    api_.setChatHooks({
        .chat = [this] { return console().remoteView(); },
        .commands = [this] { return console().remoteCommands(); },
        .send =
            [this](const std::string& text) {
                return console().remoteSend(juce::String::fromUTF8(text.c_str()));
            },
        .cancel = [this] { console().remoteCancel(); },
        .clear = [this] { console().remoteClear(); },
        .aiSettings = [] { return magda::readAiSettings(Config::getInstance()); },
        .updateAiSettings =
            [](const magda::AiSettingsPatch& patch) {
                auto& config = Config::getInstance();
                auto problem = magda::applyAiSettings(config, patch);
                if (problem.empty())
                    config.save();
                return problem;
            },
        .setEmbeddedModelLoaded =
            [](bool loaded) {
                return magda::setEmbeddedModelLoaded(Config::getInstance(), loaded);
            },
        .testAiProvider =
            [](const std::string& provider, const std::optional<std::string>& key) {
                return magda::testAiProvider(Config::getInstance(), provider, key);
            },
        .probeLocalServer =
            [](const std::optional<std::string>& url, const std::optional<std::string>& key) {
                return magda::probeLocalServer(Config::getInstance(), url, key);
            },
    });
    api_.addModelSource(assistantModel());
    api_.addModelSource(commandModel());
    api_.addModelSource(speechModel());
}

RemoteChatBridge::~RemoteChatBridge() {
    for (const char* id : {"llm", "command", "speech"})
        api_.removeModelSource(id);
    api_.setChatHooks({});
    offScreen_.reset();
}

AIChatConsoleContent& RemoteChatBridge::console() {
    // The panel's console when there is one; `current()` finds ours too once it exists.
    if (auto* existing = AIChatConsoleContent::current())
        return *existing;
    offScreen_ = std::make_unique<AIChatConsoleContent>();
    offScreen_->setSize(480, 640);
    return *offScreen_;
}

}  // namespace magda::daw::ui

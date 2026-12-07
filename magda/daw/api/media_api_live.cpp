// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "media_api_live.hpp"

#include <filesystem>

#include "../core/Config.hpp"
#include "../media_db/MediaDatabase.hpp"
#include "../media_db/MediaDbContext.hpp"
#include "../media_db/MediaModelDownloader.hpp"

namespace magda {

namespace {

using media::MediaDbContext;
using media::MediaDbIndexer;
using media::MediaDbQuery;
using media::MediaModelDownloader;

/// The library's rows are keyed by the path as the indexer spells it.
std::filesystem::path libraryPath(const juce::File& file) {
    return std::filesystem::path(file.getFullPathName().toStdString());
}

MediaDbContext* readyContext() {
    auto& context = MediaDbContext::getInstance();
    return context.ensureInitialized() ? &context : nullptr;
}

MediaPage pageOf(const MediaDbQuery& engine, const MediaQuery& query) {
    MediaPage page;
    const bool hasText = query.text && !query.text->empty();
    page.items = engine.search(hasText ? query.text : std::nullopt, query.filters, query.limit,
                               query.offset, {}, query.sort);
    if (!hasText)
        page.total = engine.countMatching(query.filters);
    return page;
}

}  // namespace

MediaApiLive::MediaApiLive() = default;

MediaApiLive::~MediaApiLive() {
    index_->cancel.store(true, std::memory_order_release);
    if (indexPool_)
        indexPool_->removeAllJobs(true, 20000);
}

MediaLibraryView MediaApiLive::library() {
    MediaLibraryView view;
    {
        const std::scoped_lock lock(index_->mutex);
        view.indexing = index_->running;
        view.last = index_->last;
    }
    view.sampleTaggerInstalled =
        MediaModelDownloader::isInstalled(MediaModelDownloader::Bundle::SampleTagger);
    view.beatTrackerInstalled =
        MediaModelDownloader::isInstalled(MediaModelDownloader::Bundle::BeatTracker);
    auto* context = readyContext();
    if (context == nullptr)
        return view;
    view.available = true;
    view.revision = context->mediaRevision();
    view.textSearchLoaded = context->isTextEncoderLoaded() && context->isTokenizerLoaded();
    try {
        const MediaDbQuery engine(context->db(), nullptr, nullptr);
        view.totalFiles = engine.totalFiles();
        view.totalEmbeddings = engine.totalEmbeddings();
    } catch (const std::exception&) {
        view.available = false;
    }
    return view;
}

MediaPage MediaApiLive::search(const MediaQuery& query) {
    auto* context = readyContext();
    if (context == nullptr)
        return {};
    try {
        return pageOf(MediaDbQuery(context->db(), nullptr, nullptr), query);
    } catch (const std::exception&) {
        return {};
    }
}

MediaPage MediaApiLive::searchRanked(const MediaQuery& query, const std::atomic_bool& cancelled,
                                     juce::String& refusal) {
    const std::scoped_lock lock(rankedMutex_);
    if (cancelled.load(std::memory_order_acquire))
        return {};
    auto& context = MediaDbContext::getInstance();
    MediaPage page;
    try {
        // A worker's own connection: SQLite wants one per thread, and WAL lets it read
        // beside the message thread's.
        media::MediaDatabase database(MediaDbContext::dbPath());
        if (query.similarTo) {
            const MediaDbQuery engine(database, nullptr, nullptr);
            if (!engine.hasEmbedding(*query.similarTo)) {
                refusal = engine.totalEmbeddings() == 0
                              ? "no file in the library has been analysed yet"
                              : "that file has not been analysed; index its folder again with "
                                "the Sample Tagger installed";
                return {};
            }
            page.items =
                engine.similarTo(*query.similarTo, query.filters, query.limit, query.offset, query.sort);
            page.semantic = true;
            return page;
        }
        auto* encoder = context.textEncoder();
        auto* tokenizer = context.tokenizer();
        if (encoder == nullptr || tokenizer == nullptr) {
            refusal = "the Sample Tagger models are not installed";
            return {};
        }
        if (cancelled.load(std::memory_order_acquire))
            return {};
        const MediaDbQuery engine(database, encoder, tokenizer);
        page.items =
            engine.search(query.text, query.filters, query.limit, query.offset, {}, query.sort);
        page.semantic = true;
    } catch (const std::exception& error) {
        refusal = juce::String("the library could not be searched: ") + error.what();
        return {};
    }
    return page;
}

std::vector<std::string> MediaApiLive::tags(const std::string& prefix, int limit) {
    auto* context = readyContext();
    if (context == nullptr)
        return {};
    try {
        return MediaDbQuery(context->db(), nullptr, nullptr).tagsWithPrefix(prefix, limit);
    } catch (const std::exception&) {
        return {};
    }
}

std::vector<media::QueryResult> MediaApiLive::items(const std::vector<std::int64_t>& fileIds) {
    auto* context = readyContext();
    if (context == nullptr)
        return {};
    try {
        return MediaDbQuery(context->db(), nullptr, nullptr).rows(fileIds);
    } catch (const std::exception&) {
        return {};
    }
}

int MediaApiLive::update(const std::vector<std::int64_t>& fileIds,
                         const media::BulkEditableMediaUpdate& update,
                         const std::optional<std::string>& displayName) {
    auto* context = readyContext();
    if (context == nullptr)
        return 0;
    int changed = media::updateEditableMediaRows(context->db(), fileIds, update);
    if (displayName) {
        // A name belongs to one file, so it goes through the single-row edit.
        for (const auto fileId : fileIds) {
            auto row = media::getEditableMediaRow(context->db(), fileId);
            if (!row)
                continue;
            if (displayName->empty())
                row->displayName.reset();
            else
                row->displayName = *displayName;
            if (media::updateEditableMediaRow(context->db(), *row))
                changed = std::max(changed, 1);
        }
    }
    if (changed > 0)
        context->bumpMediaRevision();
    return changed;
}

int MediaApiLive::resetToDetected(const std::vector<std::int64_t>& fileIds) {
    auto* context = readyContext();
    if (context == nullptr)
        return 0;
    const int changed = media::resetMediaRowsToDetected(context->db(), fileIds);
    if (changed > 0)
        context->bumpMediaRevision();
    return changed;
}

int MediaApiLive::remove(const std::vector<std::int64_t>& fileIds) {
    auto* context = readyContext();
    if (context == nullptr)
        return 0;
    const int removed = media::deleteMediaRows(context->db(), fileIds);
    if (removed > 0)
        context->bumpMediaRevision();
    return removed;
}

bool MediaApiLive::folderIndexed(const juce::File& folder) {
    auto* context = readyContext();
    return context != nullptr && media::hasIndexedDescendant(context->db(), libraryPath(folder));
}

int MediaApiLive::removeFolder(const juce::File& folder) {
    auto* context = readyContext();
    if (context == nullptr)
        return 0;
    const int removed = media::removeFolderFromLibrary(context->db(), libraryPath(folder));
    if (removed > 0) {
        // The removal cannot take the files' words out of the text index.
        media::rebuildSearchIndex(context->db());
        context->bumpMediaRevision();
    }
    return removed;
}

bool MediaApiLive::startIndex(const MediaIndexRequest& request) {
    {
        const std::scoped_lock lock(index_->mutex);
        if (index_->running)
            return false;
        index_->running = MediaIndexProgress{.folder = request.folder.getFullPathName(),
                                             .mode = request.mode,
                                             .stage = "scan"};
    }
    index_->cancel.store(false, std::memory_order_release);
    if (!indexPool_)
        indexPool_ = std::make_unique<juce::ThreadPool>(1);
    indexPool_->addJob([state = index_, request] { runIndex(state, request); });
    return true;
}

bool MediaApiLive::cancelIndex() {
    const std::scoped_lock lock(index_->mutex);
    if (!index_->running)
        return false;
    index_->cancel.store(true, std::memory_order_release);
    return true;
}

void MediaApiLive::runIndex(const std::shared_ptr<IndexState>& state, MediaIndexRequest request) {
    MediaIndexOutcome outcome{.folder = request.folder.getFullPathName(), .mode = request.mode};
    const auto cancelled = [state] { return state->cancel.load(std::memory_order_acquire); };
    const auto enter = [state](const char* stage) {
        const std::scoped_lock lock(state->mutex);
        if (state->running) {
            state->running->stage = stage;
            state->running->done = 0;
            state->running->total = 0;
            state->running->current.clear();
        }
    };
    try {
        auto& context = MediaDbContext::getInstance();
        // The scan's own connection: the message thread keeps reading through its own.
        media::MediaDatabase database(MediaDbContext::dbPath());
        auto* encoder = context.audioEncoder();
        MediaDbIndexer indexer(
            database, encoder, [] { return MediaDbContext::getInstance().textEncoder(); },
            [] { return MediaDbContext::getInstance().tokenizer(); });
        const auto root = libraryPath(request.folder);
        indexer.setScanTagOptions({.customTags = request.customTags,
                                   .includeRootFolderName = request.tagRootFolderName,
                                   .includePathNodes = request.tagPathNodes,
                                   .root = root});
        indexer.setShouldCancel(cancelled);
        indexer.setProgress([state](int done, int total, const std::filesystem::path& current) {
            const std::scoped_lock lock(state->mutex);
            if (state->running) {
                state->running->done = done;
                state->running->total = total;
                state->running->current = juce::String(current.filename().string());
            }
        });

        const auto stats = indexer.indexDirectory(root, 0, request.mode);
        outcome.inserted = stats.inserted;
        outcome.updated = stats.updated;
        outcome.skipped = stats.skipped;
        outcome.failed = stats.failed;
        // A file read in again keeps its old words in the text index, and a new
        // row can get the id of one that was removed: write the index afresh.
        media::rebuildSearchIndex(database);
        // The rows are there now: let a browser show them before the models have heard them.
        context.bumpMediaRevision();

        if (!cancelled()) {
            enter("tempo");
            const auto tempo = indexer.measureMissingTempo(root);
            outcome.failed += tempo.failed;
        }
        if (encoder != nullptr && !cancelled()) {
            enter("analysis");
            const auto analysed = indexer.embedMissingAudio(root);
            outcome.analysed = analysed.embedded;
            outcome.failed += analysed.failed;
            if (analysed.embedded > 0)
                media::rebuildSearchIndex(database);
        }
        context.bumpMediaRevision();
    } catch (const std::exception& error) {
        outcome.error = error.what();
    } catch (...) {
        outcome.error = "the folder could not be read into the library";
    }
    outcome.cancelled = cancelled();
    const std::scoped_lock lock(state->mutex);
    state->running.reset();
    state->last = std::move(outcome);
}

std::vector<std::string> MediaApiLive::favorites() {
    return Config::getInstance().getBrowserFavorites();
}

void MediaApiLive::setFavorites(const std::vector<std::string>& paths) {
    auto& config = Config::getInstance();
    config.setBrowserFavorites(paths);
    config.save();
}

}  // namespace magda

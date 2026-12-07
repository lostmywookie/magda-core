// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <cmath>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

#include "magda_api.hpp"
#include "media_api.hpp"
#include "remote_engine_jobs.hpp"
#include "remote_handler_fields.hpp"
#include "remote_handlers.hpp"
#include "remote_jobs.hpp"

/**
 * @file
 * @brief The media library: search, the user's values for a file, and reading folders in.
 *
 * The library belongs to the machine. None of it is project state, so none of it is
 * undoable and none of it moves the revision. Putting a file it finds on a track is
 * `clips.loadSample`, which is.
 */

namespace magda::remote::handlers {

namespace {

using Mode = media::MediaDbIndexer::Mode;

/// Below the job manager's 64 KiB result limit, so a page of long paths gets a reason.
constexpr std::size_t kMaxRankedBytes = 60 * 1024;

const char* modeName(Mode mode) {
    switch (mode) {
        case Mode::OnlyNew:
            return "new";
        case Mode::ForceAll:
            return "all";
        case Mode::Incremental:
            break;
    }
    return "changed";
}

Mode modeNamed(const juce::String& name) {
    if (name == "new")
        return Mode::OnlyNew;
    if (name == "all")
        return Mode::ForceAll;
    return Mode::Incremental;
}

const char* sortName(media::QuerySortField field) {
    switch (field) {
        case media::QuerySortField::Name:
            return "name";
        case media::QuerySortField::Family:
            return "family";
        case media::QuerySortField::Shape:
            return "shape";
        case media::QuerySortField::Bpm:
            return "bpm";
        case media::QuerySortField::Key:
            return "key";
        case media::QuerySortField::Duration:
            return "duration";
        case media::QuerySortField::Tags:
            return "tags";
        case media::QuerySortField::Default:
            break;
    }
    return "default";
}

media::QuerySortField sortNamed(const juce::String& name) {
    for (const auto field :
         {media::QuerySortField::Name, media::QuerySortField::Family, media::QuerySortField::Shape,
          media::QuerySortField::Bpm, media::QuerySortField::Key, media::QuerySortField::Duration,
          media::QuerySortField::Tags})
        if (name == sortName(field))
            return field;
    return media::QuerySortField::Default;
}

template <typename Value> juce::var orNull(const std::optional<Value>& value) {
    return value ? juce::var(*value) : juce::var();
}

juce::var orNull(const std::optional<std::string>& value) {
    return value ? juce::var(juce::String(*value)) : juce::var();
}

juce::var itemJson(const media::QueryResult& row) {
    const juce::String path(row.path.string());
    const juce::File file(path);
    std::error_code ignored;
    auto* item = new juce::DynamicObject();
    item->setProperty("id", static_cast<juce::int64>(row.fileId));
    item->setProperty("path", path);
    item->setProperty("name", row.displayName && !row.displayName->empty()
                                  ? juce::String(*row.displayName)
                                  : file.getFileNameWithoutExtension());
    item->setProperty("kind", juce::String(row.kind));
    item->setProperty("format", file.getFileExtension().trimCharactersAtStart(".").toLowerCase());
    item->setProperty("family", juce::String(row.family));
    item->setProperty("shape", juce::String(row.shape));
    item->setProperty("bpm", orNull(row.bpm));
    item->setProperty("keyRoot", orNull(row.keyRoot));
    item->setProperty("keyScale", orNull(row.keyScale));
    item->setProperty("duration", orNull(row.durationS));
    juce::Array<juce::var> tags;
    for (const auto& tag : row.tags)
        tags.add(juce::String(tag));
    item->setProperty("tags", tags);
    item->setProperty("sizeBytes", static_cast<juce::int64>(row.sizeBytes));
    item->setProperty("userEdited", row.userEdited);
    item->setProperty("analysed", row.tagged);
    item->setProperty("missing", !std::filesystem::exists(row.path, ignored));
    item->setProperty("score", std::isfinite(row.score) ? juce::var(row.score) : juce::var());
    return item;
}

juce::var itemsJson(const std::vector<media::QueryResult>& rows) {
    juce::Array<juce::var> items;
    for (const auto& row : rows)
        items.add(itemJson(row));
    return items;
}

juce::var pageJson(const MediaPage& page, const MediaQuery& query, std::uint64_t revision) {
    auto* result = new juce::DynamicObject();
    result->setProperty("items", itemsJson(page.items));
    result->setProperty("offset", query.offset);
    result->setProperty("total", orNull(page.total));
    result->setProperty("semantic", page.semantic);
    result->setProperty("revision", static_cast<juce::int64>(revision));
    return result;
}

std::optional<std::string> readText(const juce::var& input, const char* key) {
    if (!has(input, key))
        return std::nullopt;
    const auto text = input[key].toString().trim();
    return text.isEmpty() ? std::nullopt : std::optional(text.toStdString());
}

MediaQuery readQuery(const juce::var& input, int defaultLimit) {
    MediaQuery query;
    query.text = readText(input, "text");
    if (has(input, "similarTo"))
        query.similarTo = static_cast<juce::int64>(input["similarTo"]);
    query.filters.kind = readText(input, "kind");
    query.filters.family = readText(input, "family");
    query.filters.shape = readText(input, "shape");
    if (has(input, "tonal"))
        query.filters.tonal = static_cast<bool>(input["tonal"]);
    if (has(input, "bpmMin"))
        query.filters.bpmMin = static_cast<double>(input["bpmMin"]);
    if (has(input, "bpmMax"))
        query.filters.bpmMax = static_cast<double>(input["bpmMax"]);
    query.filters.keyRoot = readText(input, "keyRoot");
    query.filters.keyScale = readText(input, "keyScale");
    if (auto format = readText(input, "format"))
        query.filters.format = juce::String(*format).toLowerCase().toStdString();
    query.filters.tags = readText(input, "tags");
    if (has(input, "sort")) {
        query.sort.field = sortNamed(input["sort"].toString());
        query.sort.ascending = !readBool(input, "descending");
    }
    query.limit = readInt(input, "limit", defaultLimit);
    query.offset = readInt(input, "offset");
    return query;
}

std::vector<std::int64_t> readIds(const juce::var& input) {
    std::vector<std::int64_t> ids;
    if (const auto* array = input["fileIds"].getArray())
        for (const auto& id : *array)
            ids.push_back(static_cast<juce::int64>(id));
    return ids;
}

std::vector<std::string> readStrings(const juce::var& value) {
    std::vector<std::string> strings;
    if (const auto* array = value.getArray())
        for (const auto& string : *array)
            if (const auto text = string.toString().trim(); text.isNotEmpty())
                strings.push_back(text.toStdString());
    return strings;
}

juce::var libraryJson(const MediaLibraryView& view) {
    auto* library = new juce::DynamicObject();
    library->setProperty("available", view.available);
    library->setProperty("totalFiles", view.totalFiles);
    library->setProperty("analysedFiles", view.totalEmbeddings);
    library->setProperty("revision", static_cast<juce::int64>(view.revision));
    library->setProperty("sampleTaggerInstalled", view.sampleTaggerInstalled);
    library->setProperty("beatTrackerInstalled", view.beatTrackerInstalled);
    library->setProperty("textSearchLoaded", view.textSearchLoaded);
    if (view.indexing) {
        auto* indexing = new juce::DynamicObject();
        indexing->setProperty("folder", view.indexing->folder);
        indexing->setProperty("mode", modeName(view.indexing->mode));
        indexing->setProperty("stage", view.indexing->stage);
        indexing->setProperty("done", view.indexing->done);
        indexing->setProperty("total", view.indexing->total);
        indexing->setProperty("current", view.indexing->current);
        library->setProperty("indexing", indexing);
    } else {
        library->setProperty("indexing", juce::var());
    }
    if (view.last) {
        auto* last = new juce::DynamicObject();
        last->setProperty("folder", view.last->folder);
        last->setProperty("mode", modeName(view.last->mode));
        last->setProperty("cancelled", view.last->cancelled);
        last->setProperty("error", view.last->error);
        last->setProperty("inserted", view.last->inserted);
        last->setProperty("updated", view.last->updated);
        last->setProperty("skipped", view.last->skipped);
        last->setProperty("failed", view.last->failed);
        last->setProperty("analysed", view.last->analysed);
        library->setProperty("last", last);
    } else {
        library->setProperty("last", juce::var());
    }
    return library;
}

HandlerResult libraryUnavailable() {
    return HandlerResult::fail(ErrorCode::Conflict, "the media library could not be opened");
}

/// An absolute path to a folder that exists, or the reason it is not one.
std::optional<juce::File> readFolder(const juce::var& input, HandlerResult& refusal) {
    const auto path = input["path"].toString();
    if (!juce::File::isAbsolutePath(path)) {
        refusal = HandlerResult::fail(ErrorCode::ValidationFailed, "path must be absolute");
        return std::nullopt;
    }
    return juce::File(path);
}

Error startError(EngineJobStartStatus status) {
    switch (status) {
        case EngineJobStartStatus::Busy:
            return {ErrorCode::Conflict, "too many file jobs are running; try again shortly", {}};
        case EngineJobStartStatus::Unsupported:
            return {ErrorCode::ValidationFailed, "this engine runs no file jobs", {}};
        case EngineJobStartStatus::Unavailable:
            return {ErrorCode::Conflict, "the audio engine is unavailable", {}};
        case EngineJobStartStatus::Failed:
        case EngineJobStartStatus::Started:
            break;
    }
    return {ErrorCode::InternalError, "the search could not start", {}};
}

}  // namespace

HandlerResult mediaGetLibrary(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(libraryJson(api.media().library()));
}

HandlerResult mediaSearch(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& media = api.media();
    const auto library = media.library();
    if (!library.available)
        return libraryUnavailable();
    const auto query = readQuery(input, 100);
    if (query.filters.bpmMin && query.filters.bpmMax &&
        *query.filters.bpmMin > *query.filters.bpmMax)
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "bpmMin must not be above bpmMax");
    return HandlerResult::ok(pageJson(media.search(query), query, library.revision));
}

HandlerResult mediaSearchRanked(MagdaApi& api, const juce::var& input,
                                const RequestContext& context) {
    if (context.jobs == nullptr || context.engineJobs == nullptr)
        return HandlerResult::fail(ErrorCode::InternalError,
                                   "engine file services are unavailable");
    auto& media = api.media();
    const auto library = media.library();
    if (!library.available)
        return libraryUnavailable();
    const auto query = readQuery(input, 50);
    if (query.similarTo.has_value() == query.text.has_value())
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "give either text or similarTo");
    if (query.text && !library.sampleTaggerInstalled)
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "the Sample Tagger models are not installed");
    if (query.similarTo && media.items({*query.similarTo}).empty())
        return HandlerResult::fail(ErrorCode::NotFound,
                                   "file " + juce::String(*query.similarTo) +
                                       " is not in the library");

    struct Work {
        MediaQuery query;
        MediaPage page;
        juce::String refusal;
        std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>(false);
    };
    auto work = std::make_shared<Work>();
    work->query = query;
    const auto jobId = context.jobs->accept(
        {.kind = "media.searchRanked",
         .ownerClientId = context.clientId,
         .requiredScope = Scope::Read,
         .acceptedRevision = context.revision,
         .revisionPolicy = JobRevisionPolicy::CheckAtStartOnly,
         .projectBound = false,
         .cancellable = true},
        [cancelled = work->cancelled] { cancelled->store(true, std::memory_order_release); });
    if (jobId.isEmpty())
        return HandlerResult::fail(ErrorCode::InternalError, "search job was not accepted");

    auto jobs = context.jobsOwner;
    auto revision = context.revisionOwner;
    const auto owner = context.clientId;
    auto* live = &media;
    const auto started = context.engineJobs->runFileTask(
        [work, live] { work->page = live->searchRanked(work->query, *work->cancelled, work->refusal); },
        work->cancelled, [work, jobs, revision, jobId, owner, live] {
            if (!jobs)
                return;
            const auto now =
                revision ? revision->load(std::memory_order_acquire) : INITIAL_REVISION;
            Error lookup;
            const auto job = jobs->get(jobId, owner, allScopes(), lookup);
            if (!job ||
                (job->state != RemoteJobState::Accepted && job->state != RemoteJobState::Running))
                return;
            if (work->cancelled->load(std::memory_order_acquire))
                return void(
                    jobs->fail(jobId, {ErrorCode::Cancelled, "the search was cancelled", {}}, now));
            if (work->refusal.isNotEmpty())
                return void(jobs->fail(jobId, {ErrorCode::Conflict, work->refusal, {}}, now));
            auto result = pageJson(work->page, work->query, live->library().revision);
            if (juce::JSON::toString(result, true).getNumBytesAsUTF8() > kMaxRankedBytes)
                return void(jobs->fail(jobId,
                                       {ErrorCode::ValidationFailed,
                                        "the page is too large for one result; ask for fewer "
                                        "with limit",
                                        {}},
                                       now));
            jobs->complete(jobId, std::move(result), now);
        });

    if (started == EngineJobStartStatus::Started)
        context.jobs->markRunning(jobId);
    else
        context.jobs->fail(jobId, startError(started), context.revision);
    Error error;
    const auto job = context.jobs->get(jobId, context.clientId, context.scopes, error);
    return job ? HandlerResult::unchanged(toJson(*job)) : HandlerResult::fail(std::move(error));
}

HandlerResult mediaListTags(MagdaApi& api, const juce::var& input, const RequestContext&) {
    juce::Array<juce::var> tags;
    for (const auto& tag : api.media().tags(input["prefix"].toString().trim().toStdString(),
                                            readInt(input, "limit", 12)))
        tags.add(juce::String(tag));
    auto* result = new juce::DynamicObject();
    result->setProperty("tags", tags);
    return HandlerResult::ok(result);
}

HandlerResult mediaUpdate(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& media = api.media();
    if (!media.library().available)
        return libraryUnavailable();
    const auto ids = readIds(input);
    const auto known = media.items(ids);
    if (known.size() != ids.size())
        return HandlerResult::fail(ErrorCode::NotFound, "a file is not in the library");
    std::optional<std::string> name;
    if (has(input, "name")) {
        if (ids.size() != 1)
            return HandlerResult::fail(ErrorCode::ValidationFailed,
                                       "a name is given to one file at a time");
        name = input["name"].toString().trim().toStdString();
    }
    media::BulkEditableMediaUpdate update;
    update.family = readText(input, "family");
    update.shape = readText(input, "shape");
    if (has(input, "bpm"))
        update.bpm = static_cast<double>(input["bpm"]);
    update.keyRoot = readText(input, "keyRoot");
    update.keyScale = readText(input, "keyScale");
    if (has(input, "tags"))
        update.tags = readStrings(input["tags"]);
    const bool asked = name || update.family || update.shape || update.bpm || update.keyRoot ||
                       update.keyScale || update.tags;
    if (!asked)
        return HandlerResult::fail(ErrorCode::ValidationFailed, "nothing to change was given");
    const int changed = media.update(ids, update, name);
    auto* result = new juce::DynamicObject();
    result->setProperty("changed", changed);
    result->setProperty("items", itemsJson(media.items(ids)));
    return changed > 0 ? HandlerResult::ok(result) : HandlerResult::unchanged(result);
}

HandlerResult mediaResetDetected(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& media = api.media();
    if (!media.library().available)
        return libraryUnavailable();
    const auto ids = readIds(input);
    const int changed = media.resetToDetected(ids);
    auto* result = new juce::DynamicObject();
    result->setProperty("changed", changed);
    result->setProperty("items", itemsJson(media.items(ids)));
    return changed > 0 ? HandlerResult::ok(result) : HandlerResult::unchanged(result);
}

HandlerResult mediaRemove(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& media = api.media();
    if (!media.library().available)
        return libraryUnavailable();
    const int removed = media.remove(readIds(input));
    auto* result = new juce::DynamicObject();
    result->setProperty("removed", removed);
    return removed > 0 ? HandlerResult::ok(result) : HandlerResult::unchanged(result);
}

HandlerResult mediaGetFolder(MagdaApi& api, const juce::var& input, const RequestContext&) {
    HandlerResult refusal;
    const auto folder = readFolder(input, refusal);
    if (!folder)
        return refusal;
    auto* result = new juce::DynamicObject();
    result->setProperty("path", folder->getFullPathName());
    result->setProperty("exists", folder->isDirectory());
    result->setProperty("indexed", api.media().folderIndexed(*folder));
    return HandlerResult::ok(result);
}

HandlerResult mediaRemoveFolder(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& media = api.media();
    if (!media.library().available)
        return libraryUnavailable();
    HandlerResult refusal;
    const auto folder = readFolder(input, refusal);
    if (!folder)
        return refusal;
    const auto library = media.library();
    if (library.indexing && juce::File(library.indexing->folder) == *folder)
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "that folder is being read into the library; stop that first");
    const int removed = media.removeFolder(*folder);
    auto* result = new juce::DynamicObject();
    result->setProperty("removed", removed);
    return removed > 0 ? HandlerResult::ok(result) : HandlerResult::unchanged(result);
}

HandlerResult mediaIndexFolder(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& media = api.media();
    const auto before = media.library();
    if (!before.available)
        return libraryUnavailable();
    HandlerResult refusal;
    const auto folder = readFolder(input, refusal);
    if (!folder)
        return refusal;
    if (!folder->isDirectory())
        return HandlerResult::fail(ErrorCode::NotFound,
                                   "no folder at " + folder->getFullPathName());
    if (before.indexing)
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "a folder is already being read into the library");
    MediaIndexRequest request{.folder = *folder,
                              .mode = modeNamed(input["mode"].toString()),
                              .customTags = readStrings(input["tags"]),
                              .tagRootFolderName = readBool(input, "tagFolderName"),
                              .tagPathNodes = readBool(input, "tagPath")};
    if (!media.startIndex(request))
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "a folder is already being read into the library");
    return HandlerResult::ok(libraryJson(media.library()));
}

HandlerResult mediaCancelIndex(MagdaApi& api, const juce::var&, const RequestContext&) {
    auto& media = api.media();
    const bool stopped = media.cancelIndex();
    const auto library = libraryJson(media.library());
    return stopped ? HandlerResult::ok(library) : HandlerResult::unchanged(library);
}

namespace {

juce::var favoritesJson(const std::vector<std::string>& paths) {
    juce::Array<juce::var> array;
    for (const auto& path : paths)
        array.add(juce::String(path));
    auto* result = new juce::DynamicObject();
    result->setProperty("paths", array);
    return result;
}

}  // namespace

HandlerResult mediaGetFavorites(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(favoritesJson(api.media().favorites()));
}

HandlerResult mediaSetFavorites(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& media = api.media();
    const auto paths = readStrings(input["paths"]);
    for (const auto& path : paths)
        if (!juce::File::isAbsolutePath(juce::String(path)))
            return HandlerResult::fail(ErrorCode::ValidationFailed, "every path must be absolute");
    if (paths == media.favorites())
        return HandlerResult::unchanged(favoritesJson(paths));
    media.setFavorites(paths);
    return HandlerResult::ok(favoritesJson(media.favorites()));
}

}  // namespace magda::remote::handlers

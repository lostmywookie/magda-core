// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "../media_db/MediaDbIndexer.hpp"
#include "../media_db/MediaDbMetadata.hpp"
#include "../media_db/MediaDbQuery.hpp"

namespace magda {

/** @brief One page of the library, as the library browser lists it. */
struct MediaPage {
    std::vector<media::QueryResult> items;
    /// Rows the filters match in all; nothing when the text decides the order, where only
    /// the best are ranked.
    std::optional<int> total;
    /// The models ranked this page, rather than the file names and tags alone.
    bool semantic = false;
};

struct MediaQuery {
    std::optional<std::string> text;
    /// Rank by likeness to this file's sound instead of by text.
    std::optional<std::int64_t> similarTo;
    media::QueryFilters filters;
    media::QuerySort sort;
    int limit = 100;
    int offset = 0;
};

/** @brief A folder being read into the library. */
struct MediaIndexProgress {
    juce::String folder;
    media::MediaDbIndexer::Mode mode = media::MediaDbIndexer::Mode::Incremental;
    /// `scan`, then `tempo`, then `analysis`: the last two only with their models installed.
    juce::String stage;
    int done = 0;
    int total = 0;
    juce::String current;
};

/** @brief How the last read of a folder this API started ended. */
struct MediaIndexOutcome {
    juce::String folder;
    media::MediaDbIndexer::Mode mode = media::MediaDbIndexer::Mode::Incremental;
    bool cancelled = false;
    /// The read itself broke (the database would not open, say); files that would not
    /// decode are counted in @ref failed instead.
    juce::String error;
    int inserted = 0;
    int updated = 0;
    int skipped = 0;
    int failed = 0;
    /// Files the models described after the scan.
    int analysed = 0;
};

struct MediaLibraryView {
    /// False when the library's database cannot be opened; nothing else is filled in then.
    bool available = false;
    int totalFiles = 0;
    /// Files the Sample Tagger has heard: what a search by sound can rank.
    int totalEmbeddings = 0;
    /// Moves whenever the library's rows change.
    std::uint64_t revision = 0;
    /// The models that describe a sound are on this machine.
    bool sampleTaggerInstalled = false;
    /// The model that measures tempo is on this machine.
    bool beatTrackerInstalled = false;
    /// The text model is in memory, so a search by meaning starts at once.
    bool textSearchLoaded = false;
    std::optional<MediaIndexProgress> indexing;
    std::optional<MediaIndexOutcome> last;
};

struct MediaIndexRequest {
    juce::File folder;
    media::MediaDbIndexer::Mode mode = media::MediaDbIndexer::Mode::Incremental;
    /// Tags every file found gets.
    std::vector<std::string> customTags;
    bool tagRootFolderName = false;
    bool tagPathNodes = false;
};

/**
 * @brief The media library: the files MAGDA has indexed, searched and described.
 *
 * It belongs to the machine, not to a project: nothing here is undoable and nothing here
 * moves the project revision. Every method is for the message thread except
 * @ref searchRanked, which is for a worker.
 */
class MediaApi {
  public:
    virtual ~MediaApi() = default;

    virtual MediaLibraryView library() = 0;

    /** @brief Filters, sort and words matched against names and tags. Cheap. */
    virtual MediaPage search(const MediaQuery& query) = 0;

    /**
     * @brief Rank by meaning (@p query.text) or by sound (@p query.similarTo) with the models.
     *
     * Loads a model of half a gigabyte the first time and reads every embedding, so it
     * runs on a worker thread with a connection of its own. A non-empty @p refusal says
     * why nothing could be ranked.
     */
    virtual MediaPage searchRanked(const MediaQuery& query, const std::atomic_bool& cancelled,
                                   juce::String& refusal) = 0;

    virtual std::vector<std::string> tags(const std::string& prefix, int limit) = 0;

    /** @brief The rows with these ids, in the order asked; ids the library lacks are left out. */
    virtual std::vector<media::QueryResult> items(const std::vector<std::int64_t>& fileIds) = 0;

    /** @brief The user's own values for these rows; returns how many changed. */
    virtual int update(const std::vector<std::int64_t>& fileIds,
                       const media::BulkEditableMediaUpdate& update,
                       const std::optional<std::string>& displayName) = 0;

    /** @brief Drop the user's values and show what the indexer found again. */
    virtual int resetToDetected(const std::vector<std::int64_t>& fileIds) = 0;

    /** @brief Forget rows. The files stay on disk. */
    virtual int remove(const std::vector<std::int64_t>& fileIds) = 0;

    virtual bool folderIndexed(const juce::File& folder) = 0;

    /** @brief Forget every row under @p folder. The files stay on disk. */
    virtual int removeFolder(const juce::File& folder) = 0;

    /** @brief Read a folder into the library off the message thread. False if one is being read. */
    virtual bool startIndex(const MediaIndexRequest& request) = 0;

    /** @brief False when nothing is being read. */
    virtual bool cancelIndex() = 0;

    /** @brief The folders the file browser keeps at hand. */
    virtual std::vector<std::string> favorites() = 0;
    virtual void setFavorites(const std::vector<std::string>& paths) = 0;
};

}  // namespace magda

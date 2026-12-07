// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <atomic>
#include <memory>
#include <mutex>

#include "media_api.hpp"

namespace magda {

/// Forwards to MediaDbContext, the indexer and Config.
class MediaApiLive : public MediaApi {
  public:
    MediaApiLive();
    ~MediaApiLive() override;

    MediaLibraryView library() override;
    MediaPage search(const MediaQuery& query) override;
    MediaPage searchRanked(const MediaQuery& query, const std::atomic_bool& cancelled,
                           juce::String& refusal) override;
    std::vector<std::string> tags(const std::string& prefix, int limit) override;
    std::vector<media::QueryResult> items(const std::vector<std::int64_t>& fileIds) override;
    int update(const std::vector<std::int64_t>& fileIds,
               const media::BulkEditableMediaUpdate& update,
               const std::optional<std::string>& displayName) override;
    int resetToDetected(const std::vector<std::int64_t>& fileIds) override;
    int remove(const std::vector<std::int64_t>& fileIds) override;
    bool folderIndexed(const juce::File& folder) override;
    int removeFolder(const juce::File& folder) override;
    bool startIndex(const MediaIndexRequest& request) override;
    bool cancelIndex() override;
    std::vector<std::string> favorites() override;
    void setFavorites(const std::vector<std::string>& paths) override;

  private:
    /**
     * @brief What the read this object started has reported.
     *
     * The indexer reports from its workers' threads and can outlive this object's
     * callers, so the worker holds this rather than the object.
     */
    struct IndexState {
        std::mutex mutex;
        std::optional<MediaIndexProgress> running;
        std::optional<MediaIndexOutcome> last;
        std::atomic_bool cancel{false};
    };

    static void runIndex(const std::shared_ptr<IndexState>& state, MediaIndexRequest request);

    std::shared_ptr<IndexState> index_ = std::make_shared<IndexState>();
    std::unique_ptr<juce::ThreadPool> indexPool_;
    /// One ranked search at a time: the models load lazily and not under a lock of their own.
    std::mutex rankedMutex_;
};

}  // namespace magda

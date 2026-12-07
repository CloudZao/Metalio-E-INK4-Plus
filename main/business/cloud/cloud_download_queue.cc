#include <algorithm>
#include "cloud_download_queue.h"

void CloudDownloadQueue::Reset(size_t count) {
    if (count == 0) {
        std::vector<CloudDownloadEntry>().swap(entries_);
        std::vector<size_t>().swap(pending_);
        current_ = -1;
        return;
    }
    std::vector<CloudDownloadEntry> entries(count);
    std::vector<size_t> pending;
    pending.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        pending.push_back(i);
    }
    entries_.swap(entries);
    pending_.swap(pending);
    current_ = -1;
}

bool CloudDownloadQueue::Enqueue(size_t index) {
    if (index >= entries_.size()) {
        return false;
    }
    auto& entry = entries_[index];
    if (entry.state != CloudDownloadState::Cancelled && entry.state != CloudDownloadState::Failed &&
        entry.state != CloudDownloadState::SyncPending) {
        return false;
    }
    pending_.push_back(index);
    entry.state = CloudDownloadState::Waiting;
    entry.error.clear();
    return true;
}

int CloudDownloadQueue::StartNext() {
    if (current_ >= 0 || pending_.empty()) {
        return current_;
    }
    current_ = static_cast<int>(pending_.front());
    pending_.erase(pending_.begin());
    entries_[current_].state = CloudDownloadState::Downloading;
    return current_;
}

bool CloudDownloadQueue::Cancel(size_t index) {
    if (index >= entries_.size()) {
        return false;
    }
    auto& entry = entries_[index];
    if (entry.state == CloudDownloadState::Waiting) {
        const auto found = std::find(pending_.begin(), pending_.end(), index);
        if (found != pending_.end()) {
            pending_.erase(found);
        }
        entry.state = entry.saved ? CloudDownloadState::SyncPending : CloudDownloadState::Cancelled;
        return true;
    }
    if (static_cast<int>(index) == current_ && entry.state == CloudDownloadState::Downloading) {
        entry.state = CloudDownloadState::Cancelling;
        return true;
    }
    return false;
}

void CloudDownloadQueue::Stop() {
    for (size_t index : pending_) {
        auto& entry = entries_[index];
        entry.state = entry.saved ? CloudDownloadState::SyncPending : CloudDownloadState::Cancelled;
    }
    pending_.clear();
    if (current_ >= 0) {
        Cancel(static_cast<size_t>(current_));
    }
}

void CloudDownloadQueue::Finish(bool saved, bool acknowledged, const char* error) {
    if (current_ < 0) {
        return;
    }
    auto& entry = entries_[current_];
    entry.saved = entry.saved || saved;
    if (entry.saved) {
        entry.state = acknowledged ? CloudDownloadState::Downloaded : CloudDownloadState::SyncPending;
    } else if (entry.state == CloudDownloadState::Cancelling) {
        entry.state = CloudDownloadState::Cancelled;
    } else {
        entry.state = CloudDownloadState::Failed;
    }
    current_ = -1;
    entry.error = entry.state == CloudDownloadState::Cancelled ? "" : (error != nullptr ? error : "");
}

const CloudDownloadEntry& CloudDownloadQueue::Entry(size_t index) const {
    return entries_[index];
}

int CloudDownloadQueue::Current() const {
    return current_;
}

size_t CloudDownloadQueue::WaitingCount() const {
    return static_cast<size_t>(std::count_if(pending_.begin(), pending_.end(), [this](size_t index) {
        return !entries_[index].saved;
    }));
}

size_t CloudDownloadQueue::DownloadedCount() const {
    return static_cast<size_t>(std::count_if(entries_.begin(), entries_.end(), [](const CloudDownloadEntry& entry) {
        return entry.saved;
    }));
}

#include "storage.hpp"
#include "platform.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace storage {

static std::string sanitize(std::string s) {
    for (char& c : s) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return s;
}

void UserStore::load() {
    platform::ensure_data_dir();
    load_tsv(platform::data_dir() + "/favorites.tsv", favorites_);
    load_tsv(platform::data_dir() + "/history.tsv", history_);
}

void UserStore::save() const {
    platform::ensure_data_dir();
    save_tsv(platform::data_dir() + "/favorites.tsv", favorites_);
    save_tsv(platform::data_dir() + "/history.tsv", history_);
}

bool UserStore::is_favorite(const std::string& vkey) const {
    return std::any_of(favorites_.begin(), favorites_.end(),
                       [&](const pornhub::VideoItem& v) { return v.vkey == vkey; });
}

void UserStore::toggle_favorite(const pornhub::VideoItem& item) {
    auto it = std::find_if(favorites_.begin(), favorites_.end(),
                           [&](const pornhub::VideoItem& v) { return v.vkey == item.vkey; });
    if (it != favorites_.end()) {
        favorites_.erase(it);
    } else {
        favorites_.insert(favorites_.begin(), item);
        if (favorites_.size() > 200) favorites_.resize(200);
    }
    save();
}

void UserStore::add_history(const pornhub::VideoItem& item) {
    auto it = std::find_if(history_.begin(), history_.end(),
                           [&](const pornhub::VideoItem& v) { return v.vkey == item.vkey; });
    if (it != history_.end()) {
        history_.erase(it);
    }
    history_.insert(history_.begin(), item);
    if (history_.size() > 100) history_.resize(100);
    save();
}

void UserStore::load_tsv(const std::string& path, std::vector<pornhub::VideoItem>& out) {
    out.clear();
    std::ifstream f(path);
    if (!f.is_open()) return;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty()) continue;
        std::istringstream iss(line);
        pornhub::VideoItem item;
        std::getline(iss, item.vkey, '\t');
        std::getline(iss, item.title, '\t');
        std::getline(iss, item.thumb_url, '\t');
        std::getline(iss, item.duration, '\t');
        std::getline(iss, item.views, '\t');
        std::getline(iss, item.rating, '\t');
        if (!item.vkey.empty()) out.push_back(std::move(item));
    }
}

void UserStore::save_tsv(const std::string& path, const std::vector<pornhub::VideoItem>& items) {
    std::ofstream f(path, std::ios::trunc);
    if (!f.is_open()) return;
    for (const auto& it : items) {
        f << sanitize(it.vkey) << '\t'
          << sanitize(it.title) << '\t'
          << sanitize(it.thumb_url) << '\t'
          << sanitize(it.duration) << '\t'
          << sanitize(it.views) << '\t'
          << sanitize(it.rating) << '\n';
    }
}

} // namespace storage

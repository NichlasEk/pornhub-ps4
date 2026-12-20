#pragma once

#include "pornhub.hpp"
#include <string>
#include <vector>

namespace storage {

class UserStore {
public:
    void load();
    void save() const;

    bool is_favorite(const std::string& vkey) const;
    void toggle_favorite(const pornhub::VideoItem& item);
    const std::vector<pornhub::VideoItem>& favorites() const { return favorites_; }

    void add_history(const pornhub::VideoItem& item);
    const std::vector<pornhub::VideoItem>& history() const { return history_; }

private:
    std::vector<pornhub::VideoItem> favorites_;
    std::vector<pornhub::VideoItem> history_;

    static void load_tsv(const std::string& path, std::vector<pornhub::VideoItem>& out);
    static void save_tsv(const std::string& path, const std::vector<pornhub::VideoItem>& items);
};

} // namespace storage

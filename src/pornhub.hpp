#pragma once

#include <atomic>
#include <string>
#include <vector>

namespace pornhub {

struct VideoItem {
    std::string vkey;
    std::string title;
    std::string thumb_url;
    std::string duration;
    std::string views;
    std::string rating;
};

struct StreamQuality {
    std::string label; // e.g. "1080p", "720p"
    int height = 0;
    std::string hls_url;
};

struct VideoDetails {
    std::string vkey;
    std::string title;
    std::string thumb_url;
    int duration_sec = 0;
    bool is_vr = false;
    std::vector<StreamQuality> qualities;
};

struct Category {
    std::string name;
    std::string url_path; // e.g. "/video?c=1" or "/video?o=mv"
};

const std::vector<Category>& get_categories();

bool fetch_feed_url(const std::string& url,
                    std::vector<VideoItem>& out_items,
                    std::atomic<bool>* cancel = nullptr);

bool fetch_popular(int page, std::vector<VideoItem>& out_items, std::atomic<bool>* cancel = nullptr);
bool fetch_latest(int page, std::vector<VideoItem>& out_items, std::atomic<bool>* cancel = nullptr);
bool fetch_top_rated(int page, std::vector<VideoItem>& out_items, std::atomic<bool>* cancel = nullptr);
bool fetch_category(const Category& cat, int page, std::vector<VideoItem>& out_items, std::atomic<bool>* cancel = nullptr);
bool search_videos(const std::string& query, int page, std::vector<VideoItem>& out_items, std::atomic<bool>* cancel = nullptr);

bool fetch_video_details(const std::string& vkey,
                         VideoDetails& out_details,
                         std::atomic<bool>* cancel = nullptr);

} // namespace pornhub

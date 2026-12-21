#include "pornhub.hpp"
#include "http_client.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <unordered_set>

namespace pornhub {

static std::string decode_html_entities(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '&') {
            size_t semi = in.find(';', i);
            if (semi != std::string::npos && semi - i <= 10) {
                std::string ent = in.substr(i + 1, semi - i - 1);
                if (ent == "amp") { out.push_back('&'); i = semi; continue; }
                if (ent == "quot") { out.push_back('"'); i = semi; continue; }
                if (ent == "apos" || ent == "#039" || ent == "#39") { out.push_back('\''); i = semi; continue; }
                if (ent == "lt") { out.push_back('<'); i = semi; continue; }
                if (ent == "gt") { out.push_back('>'); i = semi; continue; }
                if (ent == "nbsp") { out.push_back(' '); i = semi; continue; }
                if (!ent.empty() && ent[0] == '#') {
                    int code = 0;
                    if (ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X')) {
                        code = static_cast<int>(std::strtol(ent.c_str() + 2, nullptr, 16));
                    } else {
                        code = std::atoi(ent.c_str() + 1);
                    }
                    if (code > 0 && code < 128) {
                        out.push_back(static_cast<char>(code));
                        i = semi;
                        continue;
                    }
                }
            }
        }
        out.push_back(in[i]);
    }
    return out;
}

static std::string unescape_json_string(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char next = s[i + 1];
            switch (next) {
                case '/': out.push_back('/'); ++i; break;
                case '"': out.push_back('"'); ++i; break;
                case '\\': out.push_back('\\'); ++i; break;
                case 'n': out.push_back('\n'); ++i; break;
                case 'r': out.push_back('\r'); ++i; break;
                case 't': out.push_back('\t'); ++i; break;
                case 'u':
                    if (i + 5 < s.size()) {
                        unsigned int cp = static_cast<unsigned int>(
                            std::strtoul(s.substr(i + 2, 4).c_str(), nullptr, 16));
                        if (cp < 0x80) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        }
                        i += 5;
                    }
                    break;
                default:
                    out.push_back(next);
                    ++i;
                    break;
            }
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

static std::string extract_attr(const std::string& chunk, const std::string& attr_name, size_t start = 0) {
    std::string needle = attr_name + "=\"";
    size_t pos = chunk.find(needle, start);
    if (pos == std::string::npos) return {};
    pos += needle.size();
    size_t end = chunk.find('"', pos);
    if (end == std::string::npos) return {};
    return chunk.substr(pos, end - pos);
}

static std::string extract_between(const std::string& chunk, const std::string& open, const std::string& close, size_t start = 0) {
    size_t pos = chunk.find(open, start);
    if (pos == std::string::npos) return {};
    pos += open.size();
    size_t end = chunk.find(close, pos);
    if (end == std::string::npos) return {};
    return chunk.substr(pos, end - pos);
}

static std::string trim(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

const std::vector<Category>& get_categories() {
    static const std::vector<Category> cats = {
        {"Popular",       "/video"},
        {"Most Viewed",   "/video?o=mv"},
        {"Top Rated",     "/video?o=tr"},
        {"Latest",        "/video?o=cm"},
        {"HD 1080p",      "/video?hd=1"},
        {"Amateur",       "/video?c=3"},
        {"MILF",          "/video?c=29"},
        {"Lesbian",       "/video?c=27"},
        {"Threesome",     "/video?c=65"},
        {"Anal",          "/video?c=35"},
        {"Blowjob",       "/video?c=13"},
        {"Hardcore",      "/video?c=21"},
        {"POV",           "/video?c=41"},
        {"Big Tits",      "/video?c=8"},
        {"Big Ass",       "/video?c=4"},
        {"Latina",        "/video?c=26"},
        {"Ebony",         "/video?c=17"},
        {"Asian",         "/video?c=1"},
        {"Japanese",      "/video?c=111"},
        {"Compilation",   "/video?c=57"},
        {"Hentai",        "/video?c=36"},
        {"VR",            "/video?c=104"},
    };
    return cats;
}

static std::string append_page(const std::string& base_url, int page) {
    if (page <= 1) return base_url;
    char sep = (base_url.find('?') == std::string::npos) ? '?' : '&';
    return base_url + sep + "page=" + std::to_string(page);
}

bool fetch_feed_url(const std::string& url,
                    std::vector<VideoItem>& out_items,
                    std::atomic<bool>* cancel) {
    out_items.clear();
    std::string html;
    if (!http::get_string(url, html, "https://www.pornhub.com/", 20, cancel)) {
        return false;
    }

    std::unordered_set<std::string> seen;
    const std::string marker = "data-video-vkey=\"";
    size_t pos = 0;

    while ((pos = html.find(marker, pos)) != std::string::npos) {
        size_t vkey_start = pos + marker.size();
        size_t vkey_end = html.find('"', vkey_start);
        if (vkey_end == std::string::npos) break;

        std::string vkey = html.substr(vkey_start, vkey_end - vkey_start);
        size_t next_card = html.find(marker, vkey_end);
        size_t chunk_end = (next_card != std::string::npos)
            ? std::min(next_card, vkey_end + 8000)
            : std::min(html.size(), vkey_end + 8000);

        pos = vkey_end;

        if (vkey.empty() || seen.count(vkey)) continue;

        std::string chunk = html.substr(vkey_end, chunk_end - vkey_end);

        // Extract title
        std::string title;
        size_t href_pos = chunk.find("/view_video.php?viewkey=" + vkey);
        if (href_pos != std::string::npos) {
            title = extract_attr(chunk, "title", href_pos);
        }
        if (title.empty()) {
            title = extract_attr(chunk, "alt", 0);
        }
        if (title.empty()) {
            title = extract_attr(chunk, "title", 0);
        }
        title = trim(decode_html_entities(title));
        if (title.empty()) continue;

        // Extract thumbnail
        std::string thumb = extract_attr(chunk, "data-image", 0);
        if (thumb.empty()) thumb = extract_attr(chunk, "data-src", 0);
        if (thumb.empty()) thumb = extract_attr(chunk, "data-mediumthumb", 0);
        if (thumb.empty()) {
            size_t img_pos = chunk.find("<img");
            if (img_pos != std::string::npos) {
                thumb = extract_attr(chunk, "src", img_pos);
            }
        }
        thumb = decode_html_entities(thumb);
        if (thumb.rfind("//", 0) == 0) thumb = "https:" + thumb;

        // Extract duration
        std::string dur = trim(extract_between(chunk, "<var class=\"duration\">", "</var>"));

        // Extract views
        std::string views;
        size_t vpos = chunk.find("class=\"views\"");
        if (vpos != std::string::npos) {
            views = trim(extract_between(chunk, "<var>", "</var>", vpos));
        }

        // Extract rating
        std::string rating;
        size_t rpos = chunk.find("class=\"rating-container");
        if (rpos != std::string::npos) {
            rating = trim(extract_between(chunk, "<div class=\"value\">", "</div>", rpos));
        }

        seen.insert(vkey);
        VideoItem item;
        item.vkey = std::move(vkey);
        item.title = std::move(title);
        item.thumb_url = std::move(thumb);
        item.duration = std::move(dur);
        item.views = std::move(views);
        item.rating = std::move(rating);
        out_items.push_back(std::move(item));
    }

    return !out_items.empty();
}

bool fetch_popular(int page, std::vector<VideoItem>& out_items, std::atomic<bool>* cancel) {
    return fetch_feed_url(append_page("https://www.pornhub.com/video", page), out_items, cancel);
}

bool fetch_latest(int page, std::vector<VideoItem>& out_items, std::atomic<bool>* cancel) {
    return fetch_feed_url(append_page("https://www.pornhub.com/video?o=cm", page), out_items, cancel);
}

bool fetch_top_rated(int page, std::vector<VideoItem>& out_items, std::atomic<bool>* cancel) {
    return fetch_feed_url(append_page("https://www.pornhub.com/video?o=tr", page), out_items, cancel);
}

bool fetch_category(const Category& cat, int page, std::vector<VideoItem>& out_items, std::atomic<bool>* cancel) {
    return fetch_feed_url(append_page("https://www.pornhub.com" + cat.url_path, page), out_items, cancel);
}

bool search_videos(const std::string& query, int page, std::vector<VideoItem>& out_items, std::atomic<bool>* cancel) {
    std::string url = "https://www.pornhub.com/video/search?search=" + http::url_encode(query);
    return fetch_feed_url(append_page(url, page), out_items, cancel);
}

// Helper to extract a JSON string field value `"key":"value"` from a JSON object substring
static std::string extract_json_str(const std::string& json, const std::string& key, size_t start = 0) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle, start);
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return {};
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != '"') return {};
    ++pos;
    std::string raw;
    while (pos < json.size()) {
        if (json[pos] == '\\' && pos + 1 < json.size()) {
            raw.push_back(json[pos]);
            raw.push_back(json[pos + 1]);
            pos += 2;
        } else if (json[pos] == '"') {
            break;
        } else {
            raw.push_back(json[pos]);
            ++pos;
        }
    }
    return unescape_json_string(raw);
}

static int extract_json_int(const std::string& json, const std::string& key, size_t start = 0) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle, start);
    if (pos == std::string::npos) return 0;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return 0;
    ++pos;
    while (pos < json.size() && (std::isspace(static_cast<unsigned char>(json[pos])) || json[pos] == '"')) ++pos;
    return std::atoi(json.c_str() + pos);
}

bool fetch_video_details(const std::string& vkey,
                         VideoDetails& out_details,
                         std::atomic<bool>* cancel) {
    out_details = VideoDetails{};
    out_details.vkey = vkey;

    std::string url = "https://www.pornhub.com/view_video.php?viewkey=" + vkey;
    std::string html;
    if (!http::get_string(url, html, "https://www.pornhub.com/", 20, cancel)) {
        return false;
    }

    size_t fv_pos = html.find("var flashvars_");
    if (fv_pos == std::string::npos) return false;

    size_t brace_start = html.find('{', fv_pos);
    if (brace_start == std::string::npos) return false;

    // Find matching closing brace while respecting JSON strings
    int depth = 0;
    bool in_str = false;
    size_t brace_end = std::string::npos;
    for (size_t i = brace_start; i < html.size(); ++i) {
        char c = html[i];
        if (in_str) {
            if (c == '\\') { ++i; continue; }
            if (c == '"') in_str = false;
        } else {
            if (c == '"') in_str = true;
            else if (c == '{') ++depth;
            else if (c == '}') {
                --depth;
                if (depth == 0) {
                    brace_end = i;
                    break;
                }
            }
        }
    }
    if (brace_end == std::string::npos) return false;

    std::string fv_json = html.substr(brace_start, brace_end - brace_start + 1);

    out_details.title = decode_html_entities(extract_json_str(fv_json, "video_title"));
    out_details.thumb_url = extract_json_str(fv_json, "image_url");
    out_details.duration_sec = extract_json_int(fv_json, "video_duration");

    // Detect VR video from flashvars JSON flags or title cues
    if (fv_json.find("\"isVR\":1") != std::string::npos ||
        fv_json.find("\"isVR\":true") != std::string::npos ||
        fv_json.find("\"vr\":true") != std::string::npos ||
        fv_json.find("\"projection\"") != std::string::npos ||
        html.find("vrPlayer") != std::string::npos) {
        out_details.is_vr = true;
    } else {
        std::string up = out_details.title;
        for (char& ch : up) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        if (up.find(" VR") != std::string::npos || up.find("VR ") != std::string::npos ||
            up.find("[VR]") != std::string::npos || up.find("(VR)") != std::string::npos ||
            up.find("180 SBS") != std::string::npos || up.find("PSVR") != std::string::npos) {
            out_details.is_vr = true;
        }
    }

    // Parse mediaDefinitions array
    size_t md_pos = fv_json.find("\"mediaDefinitions\"");
    if (md_pos == std::string::npos) return false;
    size_t arr_start = fv_json.find('[', md_pos);
    if (arr_start == std::string::npos) return false;

    size_t cur = arr_start + 1;
    while (cur < fv_json.size()) {
        size_t obj_start = fv_json.find('{', cur);
        size_t arr_end = fv_json.find(']', cur);
        if (obj_start == std::string::npos || (arr_end != std::string::npos && arr_end < obj_start)) {
            break;
        }
        // Find matching '}'
        int od = 0;
        bool os = false;
        size_t obj_end = std::string::npos;
        for (size_t i = obj_start; i < fv_json.size(); ++i) {
            char c = fv_json[i];
            if (os) {
                if (c == '\\') { ++i; continue; }
                if (c == '"') os = false;
            } else {
                if (c == '"') os = true;
                else if (c == '{') ++od;
                else if (c == '}') {
                    --od;
                    if (od == 0) { obj_end = i; break; }
                }
            }
        }
        if (obj_end == std::string::npos) break;

        std::string obj = fv_json.substr(obj_start, obj_end - obj_start + 1);
        std::string fmt = extract_json_str(obj, "format");
        std::string vurl = extract_json_str(obj, "videoUrl");
        std::string qstr = extract_json_str(obj, "quality");
        int qint = qstr.empty() ? extract_json_int(obj, "quality") : std::atoi(qstr.c_str());

        if (fmt == "hls" && !vurl.empty() && qint > 0) {
            StreamQuality sq;
            sq.height = qint;
            sq.label = std::to_string(qint) + "p";
            sq.hls_url = vurl;
            out_details.qualities.push_back(std::move(sq));
        }

        cur = obj_end + 1;
    }

    std::sort(out_details.qualities.begin(), out_details.qualities.end(),
              [](const StreamQuality& a, const StreamQuality& b) {
                  return a.height > b.height;
              });

    return !out_details.qualities.empty();
}

} // namespace pornhub

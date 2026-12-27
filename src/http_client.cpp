#include "http_client.hpp"

#include <curl/curl.h>
#include <algorithm>
#include <iomanip>
#include <sstream>

namespace http {

static constexpr const char* kUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36";

static constexpr const char* kCookies =
    "age_verified=1; accessAgeDisclaimerPH=1";

bool global_init() {
    return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
}

void global_cleanup() {
    curl_global_cleanup();
}

static size_t write_string_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    size_t total = size * nmemb;
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, total);
    return total;
}

static size_t write_bytes_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    size_t total = size * nmemb;
    auto* out = static_cast<std::vector<uint8_t>*>(userdata);
    size_t old_sz = out->size();
    out->resize(old_sz + total);
    std::copy(ptr, ptr + total, reinterpret_cast<char*>(out->data() + old_sz));
    return total;
}

static int xfer_progress_cb(void* clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto* cancel = static_cast<std::atomic<bool>*>(clientp);
    if (cancel && cancel->load(std::memory_order_relaxed)) {
        return 1; // abort transfer
    }
    return 0;
}

Session::Session() {
    CURL* c = curl_easy_init();
    curl_ = c;
    if (c) {
        curl_easy_setopt(c, CURLOPT_USERAGENT, kUserAgent);
        curl_easy_setopt(c, CURLOPT_COOKIE, kCookies);
        curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(c, CURLOPT_MAXREDIRS, 8L);
        curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 5L);
        curl_easy_setopt(c, CURLOPT_DNS_CACHE_TIMEOUT, 300L);
        curl_easy_setopt(c, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
        curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(c, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(c, CURLOPT_TCP_NODELAY, 1L);
        curl_easy_setopt(c, CURLOPT_BUFFERSIZE, 131072L);
        // PS4 mbedTLS does not bundle system CA store; disable peer verify
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
    }
}

Session::~Session() {
    if (curl_) {
        curl_easy_cleanup(static_cast<CURL*>(curl_));
        curl_ = nullptr;
    }
}

static void prepare_session(CURL* c,
                            const std::string& url,
                            const std::string& referer,
                            long timeout_sec,
                            std::atomic<bool>* cancel,
                            bool allow_gzip) {
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_REFERER, referer.empty() ? nullptr : referer.c_str());
    curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout_sec);
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, allow_gzip ? "" : nullptr);
    if (cancel) {
        curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, xfer_progress_cb);
        curl_easy_setopt(c, CURLOPT_XFERINFODATA, cancel);
    } else {
        curl_easy_setopt(c, CURLOPT_NOPROGRESS, 1L);
        curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, nullptr);
        curl_easy_setopt(c, CURLOPT_XFERINFODATA, nullptr);
    }
}

bool Session::get_string(const std::string& url,
                         std::string& out_body,
                         const std::string& referer,
                         long timeout_sec,
                         std::atomic<bool>* cancel,
                         std::string* out_err) {
    out_body.clear();
    if (!curl_) {
        if (out_err) *out_err = "curl_easy_init failed";
        return false;
    }
    CURL* c = static_cast<CURL*>(curl_);
    prepare_session(c, url, referer, timeout_sec, cancel, true);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_string_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &out_body);

    CURLcode res = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    if (res != CURLE_OK) {
        if (out_err) *out_err = std::string("curl: ") + curl_easy_strerror(res);
        return false;
    }
    if (code < 200 || code >= 400) {
        if (out_err) *out_err = "HTTP " + std::to_string(code);
        return false;
    }
    return true;
}

bool Session::get_bytes(const std::string& url,
                        std::vector<uint8_t>& out_bytes,
                        const std::string& referer,
                        long timeout_sec,
                        std::atomic<bool>* cancel,
                        std::string* out_err) {
    out_bytes.clear();
    if (!curl_) {
        if (out_err) *out_err = "curl_easy_init failed";
        return false;
    }
    CURL* c = static_cast<CURL*>(curl_);
    prepare_session(c, url, referer, timeout_sec, cancel, false);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_bytes_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &out_bytes);

    CURLcode res = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    if (res != CURLE_OK) {
        if (out_err) *out_err = std::string("curl: ") + curl_easy_strerror(res);
        return false;
    }
    if (code < 200 || code >= 400) {
        if (out_err) *out_err = "HTTP " + std::to_string(code);
        return false;
    }
    return true;
}

bool get_string(const std::string& url,
                std::string& out_body,
                const std::string& referer,
                long timeout_sec,
                std::atomic<bool>* cancel) {
    Session s;
    return s.get_string(url, out_body, referer, timeout_sec, cancel);
}

bool get_bytes(const std::string& url,
               std::vector<uint8_t>& out_bytes,
               const std::string& referer,
               long timeout_sec,
               std::atomic<bool>* cancel,
               std::string* out_err) {
    Session s;
    return s.get_bytes(url, out_bytes, referer, timeout_sec, cancel, out_err);
}

std::string url_encode(const std::string& input) {
    std::ostringstream oss;
    oss << std::hex << std::uppercase;
    for (unsigned char c : input) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            oss << c;
        } else if (c == ' ') {
            oss << '+';
        } else {
            oss << '%' << std::setw(2) << std::setfill('0') << static_cast<int>(c);
        }
    }
    return oss.str();
}

} // namespace http

#include "http_client.hpp"

#include <curl/curl.h>
#include <cstdio>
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

static void configure_common(CURL* curl,
                             const std::string& url,
                             const std::string& referer,
                             long timeout_sec,
                             std::atomic<bool>* cancel,
                             bool allow_gzip) {
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, kUserAgent);
    curl_easy_setopt(curl, CURLOPT_COOKIE, kCookies);
    if (!referer.empty()) {
        curl_easy_setopt(curl, CURLOPT_REFERER, referer.c_str());
    }
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 12L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_sec);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    // PS4 mbedTLS does not bundle system CA store; disable peer verify
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    if (allow_gzip) {
        curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    }

    if (cancel) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xfer_progress_cb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancel);
    }
}

bool get_string(const std::string& url,
                std::string& out_body,
                const std::string& referer,
                long timeout_sec,
                std::atomic<bool>* cancel) {
    out_body.clear();
    CURL* curl = curl_easy_init();
    if (!curl) return false;

    configure_common(curl, url, referer, timeout_sec, cancel, true);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_string_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out_body);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);

    return (res == CURLE_OK && code >= 200 && code < 400);
}

bool get_bytes(const std::string& url,
               std::vector<uint8_t>& out_bytes,
               const std::string& referer,
               long timeout_sec,
               std::atomic<bool>* cancel,
               std::string* out_err) {
    out_bytes.clear();
    CURL* curl = curl_easy_init();
    if (!curl) {
        if (out_err) *out_err = "curl_easy_init failed";
        return false;
    }

    configure_common(curl, url, referer, timeout_sec, cancel, false);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_bytes_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out_bytes);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);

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

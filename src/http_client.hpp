#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace http {

bool global_init();
void global_cleanup();

// Persistent HTTP/HTTPS Keep-Alive session (reuses TCP + TLS/mbedTLS connection!)
class Session {
public:
    Session();
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    bool get_string(const std::string& url,
                    std::string& out_body,
                    const std::string& referer = "https://www.pornhub.com/",
                    long timeout_sec = 20,
                    std::atomic<bool>* cancel = nullptr,
                    std::string* out_err = nullptr);

    bool get_bytes(const std::string& url,
                   std::vector<uint8_t>& out_bytes,
                   const std::string& referer = "https://www.pornhub.com/",
                   long timeout_sec = 20,
                   std::atomic<bool>* cancel = nullptr,
                   std::string* out_err = nullptr);

private:
    void* curl_ = nullptr;
};

// Convenience wrappers using a thread-local persistent Keep-Alive Session
bool get_string(const std::string& url,
                std::string& out_body,
                const std::string& referer = "https://www.pornhub.com/",
                long timeout_sec = 20,
                std::atomic<bool>* cancel = nullptr);

bool get_bytes(const std::string& url,
               std::vector<uint8_t>& out_bytes,
               const std::string& referer = "https://www.pornhub.com/",
               long timeout_sec = 20,
               std::atomic<bool>* cancel = nullptr,
               std::string* out_err = nullptr);

std::string url_encode(const std::string& input);

} // namespace http

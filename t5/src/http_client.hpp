#pragma once
#include <Windows.h>
#include <winhttp.h>
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include "config.hpp"

namespace t5
{
inline constexpr std::size_t MaxRequestBytes = 64U * 1024U;
inline constexpr std::size_t MaxResponseBytes = 1024U * 1024U;
inline constexpr DWORD ResolveTimeoutMs = 5000;
inline constexpr DWORD ConnectTimeoutMs = 5000;
inline constexpr DWORD SendTimeoutMs = 10000;
inline constexpr DWORD ReceiveTimeoutMs = 10000;
inline constexpr DWORD GlobalDeadlineMs = 60000;

enum class TransportResult
{
    Ok, HttpError, Unauthorized, Exhausted, Timeout, TooLarge, Disconnected, Aborted, NetworkError
};

struct HttpRequest
{
    std::wstring method;
    std::wstring path;      // relativ la apiBase, ex. L"/models" (vezi fromRoot)
    std::string body;       // UTF-8
    std::string scenario;   // transportul il trimite in X-CSSO-Scenario (daca nu e gol)
    bool fromRoot = false;  // true: path relativ la scheme://host:port (raportul)
};

struct HttpResponse
{
    TransportResult result = TransportResult::NetworkError;
    DWORD statusCode = 0;
    DWORD winError = 0;
    std::string requestId;  // generat de transport, acelasi la retry
    unsigned attempts = 0;
    std::size_t bytes = 0;
    LONGLONG sentQpc = 0;   // QPC la trimiterea ultimei incercari
    std::string body;       // doar Send; si la erori HTTP (ex. 401)
};

// false = opreste citirea (result = Aborted)
using ResponseChunkCallback = std::function<bool(const char*, std::size_t)>;

class HttpClient
{
public:
    explicit HttpClient(Config config) : config_(std::move(config)) {}
    HttpClient(const HttpClient&) = delete;
    HttpClient& operator=(const HttpClient&) = delete;
    virtual ~HttpClient() = default;

    virtual void Send(const HttpRequest& request, HttpResponse& response) const;
    // la retry, callback-ul primeste doar body-ul raspunsului de succes
    virtual void Stream(const HttpRequest& request, const ResponseChunkCallback& onChunk,
                        HttpResponse& response) const;
private:
    Config config_;
};
}

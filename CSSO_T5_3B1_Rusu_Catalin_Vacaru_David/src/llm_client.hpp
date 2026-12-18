#pragma once
#include <functional>
#include <string>
#include <string_view>
#include "http_client.hpp"

namespace t5
{
struct ChatRequest
{
    std::string prompt;
    std::string scenario = "ok";
    bool stream = false;
};

struct ChatResult
{
    std::string result;         // OK, INVALID_JSON, TRUNCATED, ...
    std::string text;           // UTF-8
    HttpResponse http;
    long long ttftMs = -1;
    long long totalMs = 0;
    unsigned chunks = 0;        // evenimente SSE JSON
};

using TextCallback = std::function<void(std::string_view)>;

std::string ResultText(const HttpResponse& response);

class LlmClient
{
public:
    explicit LlmClient(const HttpClient& http) : http_(http) {}
    ChatResult Chat(const ChatRequest& request, const TextCallback& onText) const;
private:
    const HttpClient& http_;
};
}

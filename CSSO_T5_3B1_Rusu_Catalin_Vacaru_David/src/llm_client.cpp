#include "llm_client.hpp"
#include "sse_parser.hpp"
#include "third_party/nlohmann/json.hpp"

namespace t5
{
namespace
{
using nlohmann::json;
constexpr char Model[] = "csso-mini-1";

LONGLONG Now()
{
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

long long MsSince(LONGLONG start)
{
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    return (Now() - start) * 1000 / frequency.QuadPart;
}

// choices[0].<key>.content; false daca JSON-ul nu are forma asteptata
bool Extract(const std::string& source, const char* key, std::string& text, bool& finished)
{
    const json doc = json::parse(source, nullptr, false);
    if (!doc.is_object() || !doc.contains("choices") || !doc["choices"].is_array()) return false;
    if (doc["choices"].empty()) return std::string_view(key) == "delta";
    const json& choice = doc["choices"][0];
    if (!choice.is_object() || !choice.contains(key) || !choice[key].is_object()) return false;
    const json& part = choice[key];
    if (choice.contains("finish_reason") && choice["finish_reason"].is_string()) finished = true;
    if (std::string_view(key) == "message" && !(part.contains("content") && part["content"].is_string())) return false;
    if (part.contains("content") && part["content"].is_string()) text = part["content"].get<std::string>();
    return true;
}
}

std::string ResultText(const HttpResponse& response)
{
    switch (response.result)
    {
    case TransportResult::Ok: return "OK";
    case TransportResult::HttpError: return "HTTP_ERROR_" + std::to_string(response.statusCode);
    case TransportResult::Unauthorized: return "UNAUTHORIZED";
    case TransportResult::Exhausted: return "EXHAUSTED";
    case TransportResult::Timeout: return "TIMEOUT";
    case TransportResult::TooLarge: return "TOO_LARGE";
    case TransportResult::Disconnected: return "DISCONNECTED";
    default: return "NETWORK_ERROR_" + std::to_string(response.winError);
    }
}

ChatResult LlmClient::Chat(const ChatRequest& request, const TextCallback& onText) const
{
    ChatResult out;
    const json body = {{"model", Model}, {"stream", request.stream},
                       {"messages", json::array({{{"role", "user"}, {"content", request.prompt}}})}};
    const HttpRequest http{L"POST", L"/chat/completions",
                           body.dump(-1, ' ', false, json::error_handler_t::replace), request.scenario};
    const LONGLONG start = Now();

    if (!request.stream)
    {
        http_.Send(http, out.http);
        out.result = ResultText(out.http);
        if (out.http.result == TransportResult::Ok)
        {
            bool finished = false;
            if (!Extract(out.http.body, "message", out.text, finished)) out.result = "INVALID_JSON";
            else if (!out.text.empty()) onText(out.text);
        }
    }
    else
    {
        SseParser parser;
        bool done = false;
        bool invalid = false;
        bool finished = false;
        const auto onEvent = [&](std::string_view event)
        {
            if (done) return true;
            if (event == "[DONE]") { done = true; return true; }
            std::string piece;
            if (!Extract(std::string(event), "delta", piece, finished)) { invalid = true; return false; }
            ++out.chunks;
            if (!piece.empty())
            {
                // sentQpc trebuie completat de transport inainte de primul callback
                if (out.ttftMs < 0) out.ttftMs = MsSince(out.http.sentQpc);
                out.text += piece;
                onText(piece);
            }
            return true;
        };
        http_.Stream(http, [&](const char* data, std::size_t size)
                     { return parser.Feed(data, size, onEvent); }, out.http);

        if (invalid) out.result = "INVALID_JSON";
        else if (out.http.result != TransportResult::Ok) out.result = ResultText(out.http);
        else out.result = done && finished ? "OK" : "TRUNCATED";
    }
    out.totalMs = MsSince(start);
    return out;
}
}

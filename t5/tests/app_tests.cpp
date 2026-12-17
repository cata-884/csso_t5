// Teste pentru partea B cu transport simulat (fara server).
#include <algorithm>
#include <cstdio>
#include <string>
#include "llm_client.hpp"

namespace
{
    int failures = 0;

    class FakeHttp : public t5::HttpClient
    {
    public:
        FakeHttp() : t5::HttpClient(t5::Config{}) {}
        std::string body;
        t5::TransportResult result = t5::TransportResult::Ok;
        DWORD status = 200;

        void Send(const t5::HttpRequest&, t5::HttpResponse& response) const override
        {
            response.result = result;
            response.statusCode = status;
            response.body = body;
        }
        // livreaza cate un octet: cel mai rau caz de fragmentare
        void Stream(const t5::HttpRequest&, const t5::ResponseChunkCallback& onChunk,
            t5::HttpResponse& response) const override
        {
            response.result = result;
            response.statusCode = status;
            for (std::size_t i = 0; i < body.size(); ++i)
            {
                if (!onChunk(body.data() + i, 1))
                {
                    response.result = t5::TransportResult::Aborted;
                    return;
                }
            }
        }
    };

    void Check(const char* name, bool stream, const std::string& body, const std::string& result,
        const std::string& text,
        t5::TransportResult transport = t5::TransportResult::Ok, DWORD status = 200)
    {
        FakeHttp http;
        http.body = body;
        http.result = transport;
        http.status = status;
        const auto out = t5::LlmClient(http).Chat({ "test", "ok", stream }, [](std::string_view) {});
        const bool ok = out.result == result && (result != "OK" || out.text == text);
        if (!ok) ++failures;
        std::printf("[%s] %s -> %s\n", ok ? "OK" : "FAIL", name, out.result.c_str());
    }
}

int main()
{
    using T = t5::TransportResult;
    const std::string a = "data: {\"choices\":[{\"delta\":{\"content\":\"caf\xC3\xA9 \"}}]}\n\n";
    const std::string b = "data: {\"choices\":[{\"delta\":{\"content\":\"\xF0\x9F\x98\x80\"}}]}\r\n\r\n";
    const std::string stop = "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n";
    const std::string done = "data: [DONE]\n\n";
    const std::string multi = "data: {\"choices\":\ndata: [{\"delta\":{\"content\":\"x\"}}]}\n\n";
    const std::string text = "caf\xC3\xA9 \xF0\x9F\x98\x80";

    Check("stream fragmentat + UTF-8", true, ": comentariu\n\n" + a + b + stop + done, "OK", text);
    Check("data pe doua linii", true, multi + stop + done, "OK", "x");
    Check("fara [DONE]", true, a + stop, "TRUNCATED", "");
    Check("fara finish_reason", true, a + done, "TRUNCATED", "");
    Check("chunk JSON invalid", true, "data: {\"choices\":[\n\n", "INVALID_JSON", "");
    Check("non-stream", false, "{\"choices\":[{\"message\":{\"content\":\"salut\"}}]}", "OK", "salut");
    Check("non-stream invalid", false, "{\"choices\":", "INVALID_JSON", "");
    Check("lipseste content", false, "{\"choices\":[{\"message\":{}}]}", "INVALID_JSON", "");
    Check("timeout", true, a, "TIMEOUT", "", T::Timeout);
    Check("HTTP 400", false, "", "HTTP_ERROR_400", "", T::HttpError, 400);

    std::printf("%d teste picate\n", failures);
    return failures == 0 ? 0 : 1;
}
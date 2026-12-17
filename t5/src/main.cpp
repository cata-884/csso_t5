#include <cstdio>
#include <sstream>
#include <string>
#include <string_view>
#include "config.hpp"
#include "llm_client.hpp"
#include "metrics.hpp"
#include "third_party/nlohmann/json.hpp"

namespace
{
std::string ToUtf8(std::wstring_view text)
{
    const int length = static_cast<int>(text.size());
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), length, out.data(), size, nullptr, nullptr);
    return out;
}

// consola: WriteConsoleW; redirectat: octeti UTF-8
void Print(std::string_view text)
{
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    DWORD written = 0;
    if (GetConsoleMode(out, &mode) == 0)
    {
        WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
        return;
    }
    const int length = static_cast<int>(text.size());
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), length, nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), length, wide.data(), size);
    WriteConsoleW(out, wide.data(), static_cast<DWORD>(wide.size()), &written, nullptr);
}

// 0 = OK, 1 = rezultat non-OK, 3 = nu pot salva
int RunChat(const t5::HttpClient& http, const char* command, const t5::ChatRequest& chat)
{
    const t5::ChatResult result = t5::LlmClient(http).Chat(chat, Print);
    Print("\n");
    if (result.result != "OK")
    {
        fwprintf(stderr, L"[ERROR] %hs\n", result.result.c_str());
        if (!result.http.body.empty()) Print(result.http.body + "\n");
    }
    if (!t5::SaveResult(command, chat, result))
    {
        fwprintf(stderr, L"[ERROR] cannot save results\n");
        return 3;
    }
    return result.result == "OK" ? 0 : 1;
}

int RunBatch(const t5::HttpClient& http, const wchar_t* path)
{
    std::string content;
    if (!t5::ReadUtf8File(path, content))
    {
        fwprintf(stderr, L"[ERROR] cannot read batch file: %lu\n", GetLastError());
        return 2;
    }
    if (content.rfind("\xEF\xBB\xBF", 0) == 0) content.erase(0, 3);
    std::istringstream lines(content);
    int code = 0;
    for (std::string line; std::getline(lines, line);)
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const auto first = line.find('\t');
        const auto second = first == std::string::npos ? first : line.find('\t', first + 1);
        const std::string stream = second == std::string::npos ? "" : line.substr(first + 1, second - first - 1);
        if (stream != "0" && stream != "1")
        {
            fwprintf(stderr, L"[ERROR] invalid batch line\n");
            return 2;
        }
        const t5::ChatRequest chat{line.substr(second + 1), line.substr(0, first), stream == "1"};
        const int rc = RunChat(http, "batch", chat);
        if (rc == 3) return rc;
        if (rc != 0) code = 1;
    }
    return code;
}

int Usage()
{
    fwprintf(stderr, L"usage: t5 models | chat [--stream] [--scenario S] <prompt> | batch <file> | report\n");
    return 2;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2) return Usage();
    const std::wstring_view command = argv[1];
    t5::ChatRequest chat;
    if (command == L"chat")
    {
        for (int i = 2; i < argc; ++i)
        {
            const std::wstring_view arg = argv[i];
            if (arg == L"--stream") chat.stream = true;
            else if (arg == L"--scenario" && i + 1 < argc) chat.scenario = ToUtf8(argv[++i]);
            else chat.prompt = ToUtf8(arg);
        }
        if (chat.prompt.empty()) return Usage();
    }
    else if (command == L"batch") { if (argc != 3) return Usage(); }
    else if (command != L"models" && command != L"report") return Usage();

    t5::Config config;
    if (!t5::LoadConfig(config))
    {
        fwprintf(stderr, L"[ERROR] invalid configuration (environment variables)\n");
        return 2;
    }
    const t5::HttpClient http(config);

    if (command == L"batch") return RunBatch(http, argv[2]);
    if (command == L"report")
    {
        std::string verdict;
        const int code = t5::SendReport(http, ToUtf8(config.studentId), verdict);
        Print(verdict + "\n");
        if (code != 0) fwprintf(stderr, L"[ERROR] report failed or invalid\n");
        return code;
    }
    if (command == L"chat") return RunChat(http, "chat", chat);

    t5::HttpResponse response;
    http.Send({L"GET", L"/models", "", ""}, response);
    const auto doc = nlohmann::json::parse(response.body, nullptr, false);
    if (response.result != t5::TransportResult::Ok || !doc.is_object()
        || !doc.contains("data") || !doc["data"].is_array())
    {
        fwprintf(stderr, L"[ERROR] models: %hs\n", t5::ResultText(response).c_str());
        return 1;
    }
    for (const auto& model : doc["data"])
        if (model.is_object() && model.contains("id") && model["id"].is_string())
            Print(model["id"].get<std::string>() + "\n");
    return 0;
}

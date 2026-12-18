#include "metrics.hpp"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <vector>
#include "third_party/nlohmann/json.hpp"

namespace t5
{
namespace
{
bool WriteUtf8File(const std::wstring& path, const std::string& data, bool append)
{
    const HANDLE file = CreateFileW(path.c_str(), append ? FILE_APPEND_DATA : GENERIC_WRITE,
                                    FILE_SHARE_READ, nullptr, append ? OPEN_ALWAYS : CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) != 0
                    && written == data.size();
    CloseHandle(file);
    return ok;
}
}

bool ReadUtf8File(const std::wstring& path, std::string& data)
{
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    data.clear();
    char buffer[4096];
    DWORD read = 0;
    BOOL ok = FALSE;
    while ((ok = ReadFile(file, buffer, sizeof(buffer), &read, nullptr)) != 0 && read > 0)
        data.append(buffer, read);
    CloseHandle(file);
    return ok != 0;
}

bool SaveResult(const std::string& command, const ChatRequest& request, const ChatResult& result)
{
    if (result.http.requestId.empty()) return false;
    const std::wstring base = ResultsDirectory;
    std::error_code error;
    std::filesystem::create_directories(base + L"transcripts", error);
    if (error) return false;

    SYSTEMTIME t{};
    GetSystemTime(&t);
    char time[32]{};
    sprintf_s(time, "%04u-%02u-%02uT%02u:%02u:%02uZ", t.wYear, t.wMonth, t.wDay,
              t.wHour, t.wMinute, t.wSecond);

    const std::wstring metrics = base + L"metrics.tsv";
    std::string line;
    if (!std::filesystem::exists(metrics, error))
        line = "request_id\ttime_utc\tcommand\tscenario\tstream\tattempts\thttp_status\t"
               "result\tttft_ms\ttotal_ms\tchunks\tbytes\n";
    line += result.http.requestId + '\t' + time + '\t' + command + '\t' + request.scenario + '\t'
          + (request.stream ? "1" : "0") + '\t' + std::to_string(result.http.attempts) + '\t'
          + (result.http.statusCode ? std::to_string(result.http.statusCode) : "-") + '\t' + result.result + '\t'
          + (result.ttftMs < 0 ? "-" : std::to_string(result.ttftMs)) + '\t' + std::to_string(result.totalMs) + '\t'
          + (request.stream ? std::to_string(result.chunks) : "-") + '\t' + std::to_string(result.http.bytes) + '\n';

    const std::wstring id(result.http.requestId.begin(), result.http.requestId.end());  // ASCII
    const bool transcript = result.result != "OK"
        || WriteUtf8File(base + L"transcripts\\" + id + L".txt", result.text, false);
    return WriteUtf8File(metrics, line, true) && transcript;
}
int SendReport(const HttpClient& http, const std::string& studentId, std::string& verdict)
{
    using nlohmann::json;
    const std::wstring base = ResultsDirectory;
    std::string metrics;
    if (!ReadUtf8File(base + L"metrics.tsv", metrics)) return 3;

    json requests = json::array();
    std::istringstream lines(metrics);
    std::string line;
    std::getline(lines, line);   // antetul
    while (std::getline(lines, line))
    {
        std::istringstream fields(line);
        std::vector<std::string> f;
        for (std::string field; std::getline(fields, field, '\t');) f.push_back(field);
        if (f.size() != 12) return 3;
        const auto number = [](const std::string& s) { return std::strtoll(s.c_str(), nullptr, 10); };
        requests.push_back({{"id", f[0]}, {"command", f[2]}, {"scenario", f[3]},
                            {"stream", number(f[4])}, {"attempts", number(f[5])},
                            {"http_status", f[6] == "-" ? json(nullptr) : json(number(f[6]))},
                            {"result", f[7]}, {"bytes", number(f[11])}});
    }
    const std::string body = json{{"student_id", studentId}, {"requests", requests}}
                                 .dump(-1, ' ', false, json::error_handler_t::replace);
    if (!WriteUtf8File(base + L"report_sent.json", body, false)) return 3;

    HttpResponse response;
    http.Send({L"POST", L"/csso/t5/report", body, "", true}, response);
    verdict = response.body;
    if (response.result != TransportResult::Ok) return 1;
    if (!WriteUtf8File(base + L"report_response.json", response.body, false)) return 3;
    const json doc = json::parse(response.body, nullptr, false);
    return doc.is_object() && doc.contains("valid") && doc["valid"] == true ? 0 : 1;
}
}

#pragma once
#include <string>
#include "llm_client.hpp"

namespace t5
{
// Adauga o linie in metrics.tsv si salveaza transcriptul.
bool SaveResult(const std::string& command, const ChatRequest& request, const ChatResult& result);
bool ReadUtf8File(const std::wstring& path, std::string& data);
// returneaza codul de iesire; verdict = raspunsul serverului
int SendReport(const HttpClient& http, const std::string& studentId, std::string& verdict);
}

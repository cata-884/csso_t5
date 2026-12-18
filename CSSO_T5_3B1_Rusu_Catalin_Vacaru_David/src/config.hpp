#pragma once

#include <string>

namespace t5
{
inline constexpr wchar_t DefaultApiBase[] = L"http://127.0.0.1:8765/v1";
inline constexpr wchar_t ResultsDirectory[] = L"C:\\Faculty\\CSSO\\T5\\";

struct Config
{
	std::wstring apiBase;
	std::wstring apiKey;
	std::wstring studentId;
	std::wstring validationError;
};

bool LoadConfig(Config& config);
}

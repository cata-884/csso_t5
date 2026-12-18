#include "config.hpp"

#include <Windows.h>

#include <algorithm>
#include <cwctype>

namespace t5
{
namespace
{
std::wstring ReadEnvironment(const wchar_t* name)
{
	const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
	if (size == 0)
	{
		return {};
	}

	std::wstring value(size, L'\0');
	const DWORD written = GetEnvironmentVariableW(name, value.data(), size);
	if (written == 0 || written >= size)
	{
		return {};
	}
	value.resize(written);
	return value;
}

void Trim(std::wstring& value)
{
	const auto first = std::find_if_not(value.begin(), value.end(), iswspace);
	const auto last = std::find_if_not(value.rbegin(), value.rend(), iswspace).base();
	if (first >= last)
	{
		value.clear();
		return;
	}
	value.assign(first, last);
}
}

bool LoadConfig(Config& config)
{
	config = {};
	config.apiBase = ReadEnvironment(L"CSSO_API_BASE");
	if (config.apiBase.empty())
	{
		config.apiBase = DefaultApiBase;
	}
	config.apiKey = ReadEnvironment(L"CSSO_API_KEY");
	config.studentId = ReadEnvironment(L"CSSO_STUDENT_ID");
	Trim(config.apiBase);
	Trim(config.apiKey);
	Trim(config.studentId);

	if (config.apiBase.size() > 2048U ||
		(config.apiBase.rfind(L"http://", 0) != 0 && config.apiBase.rfind(L"https://", 0) != 0))
	{
		config.validationError = L"CSSO_API_BASE must be an HTTP(S) URL";
		return false;
	}
	if (config.apiKey.empty() || config.apiKey.size() > 4096U)
	{
		config.validationError = L"CSSO_API_KEY is missing or too long";
		return false;
	}
	if (config.studentId.empty() || config.studentId.size() > 256U)
	{
		config.validationError = L"CSSO_STUDENT_ID is missing or too long";
		return false;
	}
	while (config.apiBase.size() > 1U && config.apiBase.back() == L'/')
	{
		config.apiBase.pop_back();
	}
	return true;
}
}

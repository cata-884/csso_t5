#include "retry.hpp"

#include <winhttp.h>

#include <algorithm>
#include <cwchar>
#include <limits>

namespace t5
{
bool IsRetryableStatus(DWORD statusCode)
{
	return statusCode == 429 || statusCode == 500 || statusCode == 502 || statusCode == 503;
}

DWORD ComputeBackoffMs(unsigned retryNumber, std::uint32_t jitterMs)
{
	const unsigned shift = retryNumber == 0U ? 0U : (std::min)(retryNumber - 1U, 4U);
	const DWORD base = 500U * (1U << shift);
	const DWORD factor = 800U + (jitterMs % 400U);
	return (std::min<DWORD>)(base * factor / 1000U, 8000U);
}

DWORD ParseRetryAfterMs(const std::wstring& value, const FILETIME& nowUtc)
{
	if (value.empty())
	{
		return 0;
	}

	wchar_t* end = nullptr;
	const unsigned long seconds = std::wcstoul(value.c_str(), &end, 10);
	if (end != value.c_str() && *end == L'\0')
	{
		const unsigned long capped = std::min<unsigned long>(seconds, 60UL);
		return static_cast<DWORD>(capped * 1000UL);
	}

	SYSTEMTIME retryTime{};
	if (WinHttpTimeToSystemTime(value.c_str(), &retryTime) == FALSE)
	{
		return 0;
	}
	FILETIME retryFileTime{};
	if (SystemTimeToFileTime(&retryTime, &retryFileTime) == FALSE)
	{
		return 0;
	}
	ULARGE_INTEGER retryTicks{};
	retryTicks.LowPart = retryFileTime.dwLowDateTime;
	retryTicks.HighPart = retryFileTime.dwHighDateTime;
	ULARGE_INTEGER nowTicks{};
	nowTicks.LowPart = nowUtc.dwLowDateTime;
	nowTicks.HighPart = nowUtc.dwHighDateTime;
	if (retryTicks.QuadPart <= nowTicks.QuadPart)
	{
		return 0;
	}
	const ULONGLONG milliseconds = (retryTicks.QuadPart - nowTicks.QuadPart) / 10000ULL;
	return static_cast<DWORD>(std::min<ULONGLONG>(milliseconds, 60000ULL));
}
}

#pragma once

#include <Windows.h>

#include <cstdint>
#include <string>

namespace t5
{
inline constexpr unsigned MaxAttempts = 4;

bool IsRetryableStatus(DWORD statusCode);
DWORD ComputeBackoffMs(unsigned retryNumber, std::uint32_t jitterMs);
DWORD ParseRetryAfterMs(const std::wstring& value, const FILETIME& nowUtc);
}

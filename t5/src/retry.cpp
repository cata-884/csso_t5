#include "retry.hpp"

namespace t5
{
bool IsRetryableStatus(DWORD statusCode)
{
	return statusCode == 429 || statusCode == 500 || statusCode == 502 || statusCode == 503;
}

DWORD ComputeBackoffMs(unsigned retryNumber, std::uint32_t jitterMs)
{
	(void)retryNumber;
	return jitterMs;
}
}

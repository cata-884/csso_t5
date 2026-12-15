#include "sse_parser.hpp"

namespace t5
{
bool SseParser::Feed(const char* data, std::size_t size, const SseEventCallback& onEvent)
{
	(void)data;
	(void)size;
	(void)onEvent;
	return false;
}

bool SseParser::Finish(const SseEventCallback& onEvent)
{
	(void)onEvent;
	return false;
}
}

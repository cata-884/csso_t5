#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace t5
{
using SseEventCallback = std::function<bool(std::string_view)>;

class SseParser
{
public:
	bool Feed(const char* data, std::size_t size, const SseEventCallback& onEvent);
	bool Finish(const SseEventCallback& onEvent);

private:
	std::string buffer_;
};
}

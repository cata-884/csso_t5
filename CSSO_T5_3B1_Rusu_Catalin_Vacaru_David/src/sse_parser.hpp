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
    // false daca callback-ul cere oprirea
    bool Feed(const char* data, std::size_t size, const SseEventCallback& onEvent);
    // false daca fluxul s-a terminat in mijlocul unui eveniment
    bool Finish() const { return buffer_.empty() && !hasData_; }
private:
    std::string buffer_;
    std::string event_;
    bool hasData_ = false;
};
}

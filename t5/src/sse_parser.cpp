#include "sse_parser.hpp"

namespace t5
{
bool SseParser::Feed(const char* data, std::size_t size, const SseEventCallback& onEvent)
{
    buffer_.append(data, size);
    std::size_t end = 0;
    while ((end = buffer_.find('\n')) != std::string::npos)
    {
        std::string line = buffer_.substr(0, end);
        buffer_.erase(0, end + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();

        if (line.empty())                       // sfarsit de eveniment
        {
            if (!hasData_) continue;
            const std::string event = std::move(event_);
            event_.clear();
            hasData_ = false;
            if (!onEvent(event)) return false;
        }
        else if (line.rfind("data:", 0) == 0)   // comentariile (':') sunt ignorate
        {
            std::size_t start = 5;
            if (line.size() > start && line[start] == ' ') ++start;
            if (hasData_) event_ += '\n';
            event_.append(line, start, std::string::npos);
            hasData_ = true;
        }
    }
    return true;
}
}

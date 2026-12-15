#pragma once

#include "http_client.hpp"

#include <string>

#include "third_party/nlohmann/json.hpp"

namespace t5
{
struct ChatRequest
{
	std::string prompt;
	bool stream = false;
};

struct ChatResponse
{
	nlohmann::json payload;
	DWORD statusCode = 0;
};

class LlmClient
{
public:
	explicit LlmClient(const HttpClient& http) : http_(http) {}

	bool Chat(const ChatRequest& request, ChatResponse& response) const;

private:
	const HttpClient& http_;
};
}

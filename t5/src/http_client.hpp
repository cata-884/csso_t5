#pragma once

#include <Windows.h>
#include <winhttp.h>

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace t5
{
inline constexpr std::size_t MaxRequestBytes = 64U * 1024U;
inline constexpr std::size_t MaxResponseBytes = 1024U * 1024U;
inline constexpr DWORD ResolveTimeoutMs = 5000;
inline constexpr DWORD ConnectTimeoutMs = 5000;
inline constexpr DWORD SendTimeoutMs = 10000;
inline constexpr DWORD ReceiveTimeoutMs = 10000;
inline constexpr DWORD GlobalDeadlineMs = 60000;

struct HttpRequest
{
	std::wstring method;
	std::wstring path;
	std::vector<std::pair<std::wstring, std::wstring>> headers;
	std::string body;
	std::wstring logicalRequestId;
};

struct HttpResponse
{
	DWORD statusCode = 0;
	std::vector<std::pair<std::wstring, std::wstring>> headers;
	std::string body;
};

using ResponseChunkCallback = std::function<bool(const char*, std::size_t)>;

class HttpClient
{
public:
	HttpClient() = default;
	HttpClient(const HttpClient&) = delete;
	HttpClient& operator=(const HttpClient&) = delete;
	~HttpClient() = default;

	bool Send(const HttpRequest& request, HttpResponse& response) const;
	bool Stream(const HttpRequest& request, const ResponseChunkCallback& onChunk) const;
};
}

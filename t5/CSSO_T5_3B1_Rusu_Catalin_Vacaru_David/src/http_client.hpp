#pragma once

#include <Windows.h>
#include <winhttp.h>

#include <cstddef>
#include <functional>
#include <string>
#include "config.hpp"

namespace t5
{
inline constexpr std::size_t MaxRequestBytes = 64U * 1024U;
inline constexpr std::size_t MaxResponseBytes = 1024U * 1024U;
inline constexpr DWORD ResolveTimeoutMs = 5000;
inline constexpr DWORD ConnectTimeoutMs = 5000;
inline constexpr DWORD SendTimeoutMs = 10000;
inline constexpr DWORD ReceiveTimeoutMs = 10000;
inline constexpr DWORD GlobalDeadlineMs = 60000;

enum class TransportResult
{
	Ok, HttpError, Unauthorized, Exhausted, Timeout, TooLarge, Disconnected, Aborted, NetworkError
};

struct HttpRequest
{
	std::wstring method;
	std::wstring path;
	std::string body;
	std::string scenario;
	bool fromRoot = false;
};

struct HttpResponse
{
	TransportResult result = TransportResult::NetworkError;
	DWORD statusCode = 0;
	DWORD winError = 0;
	std::string requestId;
	unsigned attempts = 0;
	std::size_t bytes = 0;
	LONGLONG sentQpc = 0;
	DWORD retryAfterMs = 0;
	std::string body;
};

using ResponseChunkCallback = std::function<bool(const char*, std::size_t)>;

class HttpClient
{
public:
	explicit HttpClient(Config config) : config_(std::move(config)) {}
	HttpClient(const HttpClient&) = delete;
	HttpClient& operator=(const HttpClient&) = delete;
	virtual ~HttpClient() = default;

	virtual void Send(const HttpRequest& request, HttpResponse& response) const;
	virtual void Stream(const HttpRequest& request, const ResponseChunkCallback& onChunk,
		HttpResponse& response) const;

private:
	Config config_;
};
}
#include "http_client.hpp"
#include "retry.hpp"

#include <bcrypt.h>
#include <algorithm>
#include <cwchar>
#include <sstream>
#include <utility>
#include <vector>

namespace t5
{
namespace
{
class Handle
{
public:
	explicit Handle(HINTERNET value = nullptr) : value_(value) {}
	Handle(const Handle&) = delete;
	Handle& operator=(const Handle&) = delete;
	~Handle() { if (value_ != nullptr) (void)WinHttpCloseHandle(value_); }
	HINTERNET get() const { return value_; }
	explicit operator bool() const { return value_ != nullptr; }
private:
	HINTERNET value_;
};

std::string NewId()
{
	static volatile LONG sequence = 0;
	LARGE_INTEGER qpc{};
	QueryPerformanceCounter(&qpc);
	std::ostringstream out;
	out << "t5-" << std::hex << qpc.QuadPart << '-' << std::dec
		<< InterlockedIncrement(&sequence);
	return out.str();
}

LONGLONG Now()
{
	LARGE_INTEGER value{};
	QueryPerformanceCounter(&value);
	return value.QuadPart;
}

bool DeadlinePassed(LONGLONG start)
{
	LARGE_INTEGER frequency{};
	QueryPerformanceFrequency(&frequency);
	return frequency.QuadPart != 0 && (Now() - start) * 1000 / frequency.QuadPart >= GlobalDeadlineMs;
}

TransportResult NetworkResult(DWORD error)
{
	if (error == ERROR_WINHTTP_TIMEOUT || error == WAIT_TIMEOUT) return TransportResult::Timeout;
	if (error == ERROR_WINHTTP_CONNECTION_ERROR || error == ERROR_WINHTTP_CANNOT_CONNECT ||
		error == ERROR_WINHTTP_NAME_NOT_RESOLVED || error == ERROR_WINHTTP_RESEND_REQUEST || error == 12152)
		return TransportResult::Disconnected;
	return TransportResult::NetworkError;
}

std::wstring UrlFor(const Config& config, const HttpRequest& request)
{
	if (!request.fromRoot) return config.apiBase + request.path;
	URL_COMPONENTS parts{};
	parts.dwStructSize = sizeof(parts);
	parts.dwSchemeLength = static_cast<DWORD>(-1);
	parts.dwHostNameLength = static_cast<DWORD>(-1);
	parts.dwUrlPathLength = static_cast<DWORD>(-1);
	if (WinHttpCrackUrl(config.apiBase.c_str(), 0, 0, &parts) == FALSE) return {};
	const std::wstring scheme(parts.lpszScheme, parts.dwSchemeLength);
	const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
	std::wstring url = scheme + L"://" + host;
	if ((parts.nPort != INTERNET_DEFAULT_HTTP_PORT && parts.nPort != INTERNET_DEFAULT_HTTPS_PORT) ||
		(parts.nScheme == INTERNET_SCHEME_HTTP && parts.nPort == INTERNET_DEFAULT_HTTP_PORT))
	{
		url += L":" + std::to_wstring(parts.nPort);
	}
	return url + request.path;
}

void SetResult(HttpResponse& response, DWORD status)
{
	response.statusCode = status;
	if (status == 200) response.result = TransportResult::Ok;
	else if (status == 401) response.result = TransportResult::Unauthorized;
	else response.result = TransportResult::HttpError;
}

bool ReadBody(HINTERNET request, const ResponseChunkCallback& callback, HttpResponse& response,
	bool deliver)
{
	std::vector<char> buffer(16U * 1024U);
	for (;;)
	{
		DWORD available = 0;
		if (WinHttpQueryDataAvailable(request, &available) == FALSE)
		{
			response.winError = GetLastError();
			response.result = NetworkResult(response.winError);
			return false;
		}
		if (available == 0) return true;
		DWORD read = 0;
		const DWORD count = (std::min)(available, static_cast<DWORD>(buffer.size()));
		if (WinHttpReadData(request, buffer.data(), count, &read) == FALSE)
		{
			response.winError = GetLastError();
			response.result = NetworkResult(response.winError);
			return false;
		}
		if (read == 0) return true;
		response.bytes += read;
		if (response.bytes > MaxResponseBytes)
		{
			response.result = TransportResult::TooLarge;
			return false;
		}
		if (deliver)
		{
			if (!callback(buffer.data(), read))
			{
				response.result = TransportResult::Aborted;
				return false;
			}
		}
		else response.body.append(buffer.data(), read);
	}
}

bool Attempt(const Config& config, const HttpRequest& input, const std::string& id,
	unsigned attempt, LONGLONG start, const ResponseChunkCallback& callback, bool stream,
	HttpResponse& response)
{
	response = {};
	response.requestId = id;
	response.attempts = attempt;
	if (input.body.size() > MaxRequestBytes || DeadlinePassed(start))
	{
		response.result = input.body.size() > MaxRequestBytes ? TransportResult::TooLarge : TransportResult::Timeout;
		return false;
	}
	const std::wstring url = UrlFor(config, input);
	URL_COMPONENTS parts{};
	parts.dwStructSize = sizeof(parts);
	parts.dwSchemeLength = static_cast<DWORD>(-1);
	parts.dwHostNameLength = static_cast<DWORD>(-1);
	parts.dwUrlPathLength = static_cast<DWORD>(-1);
	if (url.empty() || WinHttpCrackUrl(url.c_str(), 0, 0, &parts) == FALSE)
	{
		response.result = TransportResult::NetworkError;
		response.winError = GetLastError();
		return false;
	}
	const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
	const std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
	const DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
	Handle session(WinHttpOpen((L"CSSO-T5/1.0 (" + config.studentId + L")").c_str(),
		WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
	if (!session)
	{
		response.winError = GetLastError(); response.result = NetworkResult(response.winError); return false;
	}
	(void)WinHttpSetTimeouts(session.get(), ResolveTimeoutMs, ConnectTimeoutMs, SendTimeoutMs, ReceiveTimeoutMs);
	Handle connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
	if (!connection)
	{
		response.winError = GetLastError(); response.result = NetworkResult(response.winError); return false;
	}
	Handle request(WinHttpOpenRequest(connection.get(), input.method.c_str(), path.c_str(), nullptr,
		WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
	if (!request)
	{
		response.winError = GetLastError(); response.result = NetworkResult(response.winError); return false;
	}
	std::wstring headers = L"Authorization: Bearer " + config.apiKey + L"\r\nUser-Agent: CSSO-T5/1.0 (" +
		config.studentId + L")\r\nX-CSSO-Request: " + std::wstring(id.begin(), id.end()) + L"\r\n";
	if (!input.scenario.empty()) headers += L"X-CSSO-Scenario: " + std::wstring(input.scenario.begin(), input.scenario.end()) + L"\r\n";
	if (!input.body.empty()) headers += L"Content-Type: application/json\r\n";
	response.sentQpc = Now();
	if (WinHttpSendRequest(request.get(), headers.c_str(), static_cast<DWORD>(headers.size()),
		input.body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(input.body.data()),
		static_cast<DWORD>(input.body.size()), static_cast<DWORD>(input.body.size()), 0) == FALSE ||
		WinHttpReceiveResponse(request.get(), nullptr) == FALSE)
	{
		response.winError = GetLastError(); response.result = NetworkResult(response.winError); return false;
	}
	DWORD statusSize = sizeof(response.statusCode);
	if (WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
		WINHTTP_HEADER_NAME_BY_INDEX, &response.statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX) == FALSE)
	{
		response.winError = GetLastError(); response.result = NetworkResult(response.winError); return false;
	}
	SetResult(response, response.statusCode);
	DWORD retrySize = 0;
	(void)WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_CUSTOM, L"Retry-After", nullptr, &retrySize,
		WINHTTP_NO_HEADER_INDEX);
	if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && retrySize > 0)
	{
		std::wstring retry(retrySize, L'\0');
		if (WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_CUSTOM, L"Retry-After", retry.data(), &retrySize,
			WINHTTP_NO_HEADER_INDEX) != FALSE)
		{
			FILETIME now{};
			GetSystemTimeAsFileTime(&now);
			response.retryAfterMs = ParseRetryAfterMs(retry, now);
		}
	}
	const bool deliver = stream && response.result == TransportResult::Ok;
	return ReadBody(request.get(), callback, response, deliver);
}
}

void HttpClient::Send(const HttpRequest& request, HttpResponse& response) const
{
	std::string body;
	Stream(request, [&](const char* data, std::size_t size) { body.append(data, size); return true; }, response);
	if (response.result == TransportResult::Ok) response.body = std::move(body);
}

void HttpClient::Stream(const HttpRequest& request, const ResponseChunkCallback& onChunk,
	HttpResponse& response) const
{
	const std::string id = NewId();
	const LONGLONG start = Now();
	for (unsigned attempt = 1; attempt <= 4; ++attempt)
	{
		const bool read = Attempt(config_, request, id, attempt, start, onChunk, true, response);
		if (read && response.result == TransportResult::Ok) return;
		if (response.result == TransportResult::Unauthorized || response.result == TransportResult::Timeout ||
			response.result == TransportResult::Disconnected || response.result == TransportResult::TooLarge ||
			response.result == TransportResult::Aborted || !IsRetryableStatus(response.statusCode)) return;
		if (attempt == 4) { response.result = TransportResult::Exhausted; return; }
		unsigned int randomValue = 0;
		(void)BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&randomValue), sizeof(randomValue),
			BCRYPT_USE_SYSTEM_PREFERRED_RNG);
		const DWORD backoff = ComputeBackoffMs(attempt, randomValue % 1001U);
		Sleep((std::max)(backoff, response.retryAfterMs));
	}
}
}
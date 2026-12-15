#include "http_client.hpp"

namespace t5
{
bool HttpClient::Send(const HttpRequest& request, HttpResponse& response) const
{
	(void)request;
	(void)response;
	return false;
}

bool HttpClient::Stream(const HttpRequest& request, const ResponseChunkCallback& onChunk) const
{
	(void)request;
	(void)onChunk;
	return false;
}
}

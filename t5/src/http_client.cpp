// STUB temporar: Developer A il inlocuieste cu implementarea WinHTTP.
#include "http_client.hpp"

namespace t5
{
void HttpClient::Send(const HttpRequest&, HttpResponse& response) const
{
    response = {};
}

void HttpClient::Stream(const HttpRequest&, const ResponseChunkCallback&, HttpResponse& response) const
{
    response = {};
}
}

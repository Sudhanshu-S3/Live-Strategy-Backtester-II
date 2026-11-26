#ifndef HFT_SYSTEM_LIVE_HTTPCLIENT_H
#define HFT_SYSTEM_LIVE_HTTPCLIENT_H

#include <string>
#include <utility>
#include <vector>

#include "../core/Result.h"

namespace hft_system::live
{

    struct HttpHeader
    {
        std::string name;
        std::string value;
    };

    struct HttpRequest
    {
        std::string             url;
        std::vector<HttpHeader> headers;
        int                     timeout_seconds = 10;
    };

    struct HttpResponse
    {
        long        status_code = 0;
        std::string body;
    };

    // The HTTP seam.
    //
    // Injectable so that broker tests replay recorded fixtures instead of reaching the
    // network: no test in this project may make a real request.
    //
    // Note that there is only a GET. That is deliberate for now — everything the MVP does
    // is read-only, so the type system says so, and no amount of wiring mistakes can make
    // this client place an order. A `post` arrives with order placement (Session 12),
    // at which point that becomes a visible, reviewable change.
    //
    // Implementations must never put a header value in an error message or a log line.
    // The Authorization header carries the access token, and constraint 6's whole point is
    // that the token stays out of everything the bot writes down.
    class IHttpClient
    {
    public:
        virtual ~IHttpClient() = default;

        // A non-2xx reply is returned as a successful Result with that status code: it is
        // the caller's job to interpret it. Only a transport failure — unreachable host,
        // timeout, TLS error — comes back as an error Result.
        virtual Result<HttpResponse> get(const HttpRequest& request) = 0;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_HTTPCLIENT_H

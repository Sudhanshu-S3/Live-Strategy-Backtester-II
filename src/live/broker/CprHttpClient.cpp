#include "../../../include/live/broker/CprHttpClient.h"

#include <cpr/cpr.h>

namespace hft_system::live
{

    Result<HttpResponse> CprHttpClient::get(const HttpRequest& request)
    {
        cpr::Header headers;
        for (const HttpHeader& header : request.headers)
        {
            headers[header.name] = header.value;
        }

        const cpr::Response response =
            cpr::Get(cpr::Url{request.url}, headers, cpr::Timeout{request.timeout_seconds * 1000});

        if (response.error.code != cpr::ErrorCode::OK)
        {
            // Deliberately reports only cpr's own message and the error code, never the
            // request headers: the Authorization header holds the access token, and it must
            // not reach a log line or an alert.
            const bool timed_out = response.error.code == cpr::ErrorCode::OPERATION_TIMEDOUT;
            return Result<HttpResponse>::fail(timed_out ? ErrorCode::TIMEOUT : ErrorCode::NETWORK,
                                              "HTTP GET failed: " + response.error.message);
        }

        HttpResponse out;
        out.status_code = response.status_code;
        out.body        = response.text;
        return Result<HttpResponse>::ok(out);
    }

}  // namespace hft_system::live

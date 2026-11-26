#ifndef HFT_SYSTEM_LIVE_CPRHTTPCLIENT_H
#define HFT_SYSTEM_LIVE_CPRHTTPCLIENT_H

#include "HttpClient.h"

namespace hft_system::live
{

    // The real HTTP client, on cpr (which brings its own libcurl).
    //
    // No retries. A read-only GET would be safe to retry, but retry policy belongs with the
    // caller that knows whether the operation is idempotent, and constraint 7 says an
    // uncertain outcome means stop rather than try again.
    class CprHttpClient : public IHttpClient
    {
    public:
        Result<HttpResponse> get(const HttpRequest& request) override;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_CPRHTTPCLIENT_H

#ifndef HFT_SYSTEM_LIVE_TOKENFILE_H
#define HFT_SYSTEM_LIVE_TOKENFILE_H

#include <string>

#include "../core/Clock.h"
#include "../core/Result.h"

namespace hft_system::live
{

    // The day's access token, as read from the file the manual morning login wrote.
    struct AccessToken
    {
        std::string value;  // never logged, never alerted, never persisted by us

        Instant issued_at;
        Instant expires_at;

        // The token with nothing of it revealed: "eyJh…(214 chars)". Safe to log, and the
        // only form of the token that ever should be.
        std::string redacted() const;
    };

    // Reads the token file. Constraint 6: this never performs a login and never touches
    // 2FA. It only reads what a human wrote.
    //
    // File format (JSON, written by scripts/login.sh):
    //   { "access_token": "…", "issued_at": "2026-09-28T06:30:00+05:30" }
    //
    // `issued_at` is optional; when absent the file's modification time is used instead.
    // Expiry is derived, not read: Groww's token expires daily at 06:00, so the token is
    // valid until the first 06:00 IST strictly after it was issued.
    class TokenFile
    {
    public:
        // Fails with TOKEN_MISSING when the file is not there, TOKEN_UNREADABLE when it is
        // malformed or its permissions are too open, and TOKEN_EXPIRED when `now` is at or
        // past the derived expiry. Each of those means: place nothing, alert, exit cleanly.
        static Result<AccessToken> read(const std::string& path,
                                        Instant            now);

        // The first 06:00 IST strictly after `issued_at`.
        static Instant expiry_after(Instant issued_at);
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_TOKENFILE_H

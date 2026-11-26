#include "../../../include/live/ops/TokenFile.h"

#include <sys/stat.h>

#include <filesystem>
#include <string>

#include "../../../include/live/broker/GrowwEndpoints.h"
#include "simdjson.h"

namespace hft_system::live
{
    namespace
    {
        // Parses "2026-09-28T06:30:00+05:30", and also accepts a bare
        // "2026-09-28T06:30:00" or "2026-09-28 06:30:00", which are read as IST.
        Result<Instant> parse_issued_at(std::string_view text)
        {
            if (text.size() < 19 || (text[10] != 'T' && text[10] != ' '))
            {
                return Result<Instant>::fail(
                    ErrorCode::TOKEN_UNREADABLE,
                    "issued_at '" + std::string(text) + "' is not an ISO-8601 date and time");
            }

            auto date = IstDate::parse(text.substr(0, 10));
            if (date.is_err())
            {
                return Result<Instant>::fail(ErrorCode::TOKEN_UNREADABLE, date.error().message);
            }
            auto time = IstTimeOfDay::parse(text.substr(11, 8));
            if (time.is_err())
            {
                return Result<Instant>::fail(ErrorCode::TOKEN_UNREADABLE, time.error().message);
            }

            const std::string_view offset = text.substr(19);
            if (!offset.empty() && offset != "+05:30")
            {
                // Anything else would need real offset arithmetic, and a token file written
                // by our own script has no business being in another timezone. Refusing is
                // safer than guessing which way to shift it.
                return Result<Instant>::fail(ErrorCode::TOKEN_UNREADABLE,
                                             "issued_at offset '" +
                                                 std::string(offset) +
                                                 "' is not supported; write the token file in IST "
                                                 "(+05:30) or with no offset");
            }

            return Result<Instant>::ok(instant_of_ist(date.value(), time.value()));
        }
    }  // namespace

    std::string AccessToken::redacted() const
    {
        if (value.empty())
        {
            return "(empty)";
        }
        const std::size_t shown = value.size() < 4 ? value.size() : 4;
        return value.substr(0, shown) + "…(" + std::to_string(value.size()) + " chars)";
    }

    Instant TokenFile::expiry_after(Instant issued_at)
    {
        const IstDate      issued_date = ist_date_of(issued_at);
        const IstTimeOfDay cutoff{groww::kTokenExpiryHourIst, 0, 0};

        const Instant same_day = instant_of_ist(issued_date, cutoff);
        if (same_day > issued_at)
        {
            // Issued before 06:00, so it dies at 06:00 the same morning.
            return same_day;
        }

        // Issued at or after 06:00, so it lasts until 06:00 tomorrow. Adding a day via the
        // instant rather than the calendar avoids month-end and leap-year arithmetic.
        return same_day + std::chrono::hours{24};
    }

    Result<AccessToken> TokenFile::read(const std::string& path,
                                        Instant            now)
    {
        std::error_code ec;
        if (!std::filesystem::exists(path, ec) || ec)
        {
            return Result<AccessToken>::fail(ErrorCode::TOKEN_MISSING,
                                             "token file '" +
                                                 path +
                                                 "' does not exist; run the manual login first. "
                                                 "This bot never logs in by itself.");
        }

        struct stat info{};
        if (::stat(path.c_str(), &info) != 0)
        {
            return Result<AccessToken>::fail(ErrorCode::TOKEN_UNREADABLE,
                                             "could not stat token file '" + path + "'");
        }

        // A token readable by anyone but the owner is a credential leak waiting to happen.
        if ((info.st_mode & 0077) != 0)
        {
            return Result<AccessToken>::fail(
                ErrorCode::TOKEN_UNREADABLE,
                "token file '" + path + "' is readable by other users; run: chmod 600 " + path);
        }

        simdjson::padded_string text;
        if (simdjson::padded_string::load(path).get(text) != simdjson::SUCCESS)
        {
            return Result<AccessToken>::fail(ErrorCode::TOKEN_UNREADABLE,
                                             "could not read token file '" + path + "'");
        }

        simdjson::dom::parser  parser;
        simdjson::dom::element doc;
        if (parser.parse(text).get(doc) != simdjson::SUCCESS)
        {
            return Result<AccessToken>::fail(
                ErrorCode::TOKEN_UNREADABLE,
                "token file '" + path + "' is not valid JSON; expected {\"access_token\": \"…\"}");
        }
        simdjson::dom::object root;
        if (doc.get(root) != simdjson::SUCCESS)
        {
            return Result<AccessToken>::fail(ErrorCode::TOKEN_UNREADABLE,
                                             "token file '" + path + "' root is not an object");
        }

        std::string_view token_view;
        if (root["access_token"].get_string().get(token_view) != simdjson::SUCCESS)
        {
            return Result<AccessToken>::fail(
                ErrorCode::TOKEN_UNREADABLE,
                "token file '" + path + "' has no string 'access_token' field");
        }
        if (token_view.empty())
        {
            return Result<AccessToken>::fail(ErrorCode::TOKEN_UNREADABLE,
                                             "token file '" + path + "' has an empty access_token");
        }

        AccessToken token;
        token.value = std::string(token_view);

        std::string_view issued_view;
        if (root["issued_at"].get_string().get(issued_view) == simdjson::SUCCESS)
        {
            auto issued = parse_issued_at(issued_view);
            if (issued.is_err())
            {
                return Result<AccessToken>(issued.error());
            }
            token.issued_at = issued.value();
        }
        else
        {
            // Fall back to the file's own modification time, which the login script sets by
            // writing it.
            token.issued_at = Instant{std::chrono::seconds{info.st_mtime}};
        }

        token.expires_at = expiry_after(token.issued_at);

        if (now >= token.expires_at)
        {
            return Result<AccessToken>::fail(ErrorCode::TOKEN_EXPIRED,
                                             "token expired at " +
                                                 format_ist(token.expires_at) +
                                                 " (issued " +
                                                 format_ist(token.issued_at) +
                                                 "); log in again and rewrite " +
                                                 path);
        }

        return Result<AccessToken>::ok(token);
    }

}  // namespace hft_system::live

#include <sys/stat.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "gtest/gtest.h"
#include "live/ops/TokenFile.h"

using namespace hft_system::live;

namespace
{
    class TempToken
    {
    public:
        explicit TempToken(const std::string& name)
            : path_((std::filesystem::temp_directory_path() / name).string())
        {
            std::filesystem::remove(path_);
        }

        ~TempToken()
        {
            std::filesystem::remove(path_);
        }

        // Writes the file with 0600, as the login script is required to.
        void write(const std::string& contents,
                   mode_t             mode = 0600) const
        {
            std::ofstream out(path_, std::ios::trunc);
            out << contents;
            out.close();
            ::chmod(path_.c_str(), mode);
        }

        const std::string& path() const
        {
            return path_;
        }

    private:
        std::string path_;
    };

    Instant ist(int y,
                int m,
                int d,
                int hh,
                int mm)
    {
        return instant_of_ist(IstDate{y, m, d}, IstTimeOfDay{hh, mm, 0});
    }
}  // namespace

// --- the happy path ----------------------------------------------------------

TEST(TokenFileTest,
     ReadsAValidTokenFile)
{
    TempToken file("token_valid.json");
    file.write(R"({"access_token":"abc123","issued_at":"2026-09-28T06:30:00+05:30"})");

    auto token = TokenFile::read(file.path(), ist(2026, 9, 28, 9, 45));
    ASSERT_TRUE(token.is_ok()) << token.error().describe();
    EXPECT_EQ(token.value().value, "abc123");
    EXPECT_EQ(format_ist(token.value().issued_at), "2026-09-28 06:30:00 IST");
    // Issued after 06:00, so it lasts until 06:00 tomorrow.
    EXPECT_EQ(format_ist(token.value().expires_at), "2026-09-29 06:00:00 IST");
}

TEST(TokenFileTest,
     AcceptsIsoWithoutAnOffsetAndWithASpace)
{
    TempToken a("token_no_offset.json");
    a.write(R"({"access_token":"abc","issued_at":"2026-09-28T06:30:00"})");
    EXPECT_TRUE(TokenFile::read(a.path(), ist(2026, 9, 28, 9, 45)).is_ok());

    TempToken b("token_space.json");
    b.write(R"({"access_token":"abc","issued_at":"2026-09-28 06:30:00"})");
    EXPECT_TRUE(TokenFile::read(b.path(), ist(2026, 9, 28, 9, 45)).is_ok());
}

// --- expiry ------------------------------------------------------------------

// Groww's token expires daily at 06:00, so expiry is derived rather than trusted from the
// file: the first 06:00 IST strictly after it was issued.
TEST(TokenFileTest,
     DerivesExpiryFromTheDailySixAmCutoff)
{
    // Issued at 06:30 on the 28th -> expires 06:00 on the 29th.
    EXPECT_EQ(format_ist(TokenFile::expiry_after(ist(2026, 9, 28, 6, 30))),
              "2026-09-29 06:00:00 IST");

    // Issued at 05:30 on the 28th, before the cutoff -> expires 06:00 the same morning.
    EXPECT_EQ(format_ist(TokenFile::expiry_after(ist(2026, 9, 28, 5, 30))),
              "2026-09-28 06:00:00 IST");

    // Issued exactly at 06:00 -> the cutoff has arrived, so it runs to the next one.
    EXPECT_EQ(format_ist(TokenFile::expiry_after(ist(2026, 9, 28, 6, 0))),
              "2026-09-29 06:00:00 IST");
}

TEST(TokenFileTest,
     HandlesMonthAndYearBoundaries)
{
    EXPECT_EQ(format_ist(TokenFile::expiry_after(ist(2026, 9, 30, 7, 0))),
              "2026-10-01 06:00:00 IST");
    EXPECT_EQ(format_ist(TokenFile::expiry_after(ist(2026, 12, 31, 7, 0))),
              "2027-01-01 06:00:00 IST");
    // Leap year: 2024-02-28 -> 2024-02-29.
    EXPECT_EQ(format_ist(TokenFile::expiry_after(ist(2024, 2, 28, 7, 0))),
              "2024-02-29 06:00:00 IST");
}

TEST(TokenFileTest,
     RejectsAnExpiredToken)
{
    TempToken file("token_expired.json");
    file.write(R"({"access_token":"abc","issued_at":"2026-09-27T06:30:00+05:30"})");

    // Yesterday's token, read after this morning's 06:00 cutoff.
    auto token = TokenFile::read(file.path(), ist(2026, 9, 28, 9, 45));
    ASSERT_TRUE(token.is_err());
    EXPECT_EQ(token.error().code, ErrorCode::TOKEN_EXPIRED);
    EXPECT_NE(token.error().message.find("log in again"), std::string::npos);
}

TEST(TokenFileTest,
     AcceptsATokenRightUpToItsExpiry)
{
    TempToken file("token_edge.json");
    file.write(R"({"access_token":"abc","issued_at":"2026-09-27T06:30:00+05:30"})");

    // One second before the cutoff it is still good.
    EXPECT_TRUE(
        TokenFile::read(file.path(), ist(2026, 9, 28, 5, 59) + std::chrono::seconds{59}).is_ok());
    // Exactly at the cutoff it is not.
    EXPECT_TRUE(TokenFile::read(file.path(), ist(2026, 9, 28, 6, 0)).is_err());
}

// --- missing and malformed ---------------------------------------------------

// Constraint 6: a missing token means place nothing and exit cleanly. It must never be
// mistaken for a reason to log in.
TEST(TokenFileTest,
     ReportsAMissingFileAsTokenMissing)
{
    const std::string path =
        (std::filesystem::temp_directory_path() / "token_does_not_exist.json").string();
    std::filesystem::remove(path);

    auto token = TokenFile::read(path, ist(2026, 9, 28, 9, 45));
    ASSERT_TRUE(token.is_err());
    EXPECT_EQ(token.error().code, ErrorCode::TOKEN_MISSING);
    EXPECT_NE(token.error().message.find("never logs in by itself"), std::string::npos);
}

TEST(TokenFileTest,
     RejectsMalformedContent)
{
    TempToken not_json("token_not_json.json");
    not_json.write("this is not json");
    EXPECT_EQ(TokenFile::read(not_json.path(), ist(2026, 9, 28, 9, 45)).error().code,
              ErrorCode::TOKEN_UNREADABLE);

    TempToken no_field("token_no_field.json");
    no_field.write(R"({"token":"abc"})");
    EXPECT_EQ(TokenFile::read(no_field.path(), ist(2026, 9, 28, 9, 45)).error().code,
              ErrorCode::TOKEN_UNREADABLE);

    TempToken empty_value("token_empty.json");
    empty_value.write(R"({"access_token":""})");
    EXPECT_EQ(TokenFile::read(empty_value.path(), ist(2026, 9, 28, 9, 45)).error().code,
              ErrorCode::TOKEN_UNREADABLE);

    TempToken bad_date("token_bad_date.json");
    bad_date.write(R"({"access_token":"abc","issued_at":"yesterday"})");
    EXPECT_EQ(TokenFile::read(bad_date.path(), ist(2026, 9, 28, 9, 45)).error().code,
              ErrorCode::TOKEN_UNREADABLE);
}

TEST(TokenFileTest,
     RejectsANonIstOffsetRatherThanGuessing)
{
    TempToken file("token_utc.json");
    file.write(R"({"access_token":"abc","issued_at":"2026-09-28T06:30:00+00:00"})");
    auto token = TokenFile::read(file.path(), ist(2026, 9, 28, 9, 45));
    ASSERT_TRUE(token.is_err());
    EXPECT_NE(token.error().message.find("+05:30"), std::string::npos);
}

// --- permissions -------------------------------------------------------------

// A token any user on the box can read is a credential leak waiting to happen, so the file's
// mode is checked rather than assumed. scripts/login.sh writes it 0600.
TEST(TokenFileTest,
     RefusesAWorldOrGroupReadableFile)
{
    for (mode_t mode : {mode_t{0644}, mode_t{0640}, mode_t{0604}, mode_t{0666}})
    {
        TempToken file("token_perms.json");
        file.write(R"({"access_token":"abc","issued_at":"2026-09-28T06:30:00+05:30"})", mode);

        auto token = TokenFile::read(file.path(), ist(2026, 9, 28, 9, 45));
        ASSERT_TRUE(token.is_err()) << "mode " << std::oct << mode;
        EXPECT_EQ(token.error().code, ErrorCode::TOKEN_UNREADABLE);
        EXPECT_NE(token.error().message.find("chmod 600"), std::string::npos);
    }
}

TEST(TokenFileTest,
     AcceptsOwnerOnlyPermissions)
{
    for (mode_t mode : {mode_t{0600}, mode_t{0400}})
    {
        TempToken file("token_perms_ok.json");
        file.write(R"({"access_token":"abc","issued_at":"2026-09-28T06:30:00+05:30"})", mode);
        EXPECT_TRUE(TokenFile::read(file.path(), ist(2026, 9, 28, 9, 45)).is_ok())
            << "mode " << std::oct << mode;
    }
}

// --- redaction ---------------------------------------------------------------

// The token must never appear in a log line or an alert. The only permitted rendering shows
// its first few characters and its length.
TEST(AccessTokenTest,
     RedactsTheTokenValue)
{
    AccessToken token;
    token.value = "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.secret.parts";

    const std::string shown = token.redacted();
    EXPECT_EQ(shown.find(token.value), std::string::npos)
        << "the full token leaked into: " << shown;
    EXPECT_EQ(shown.find("secret"), std::string::npos);
    EXPECT_NE(shown.find("eyJh"), std::string::npos);
    EXPECT_NE(shown.find(std::to_string(token.value.size())), std::string::npos);
}

TEST(AccessTokenTest,
     RedactsShortAndEmptyValuesSafely)
{
    AccessToken empty;
    EXPECT_EQ(empty.redacted(), "(empty)");

    AccessToken tiny;
    tiny.value = "ab";
    EXPECT_NE(tiny.redacted().find("(2 chars)"), std::string::npos);
}

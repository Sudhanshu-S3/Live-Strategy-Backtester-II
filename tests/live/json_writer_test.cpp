#include <string>
#include <type_traits>

#include "gtest/gtest.h"
#include "live/core/JsonWriter.h"

namespace
{
    // Detects whether JsonWriter::value / ::field accept a given type.
    //
    // A plain `requires(w.value(d))` cannot be used: naming a deleted function inside a
    // requires-expression is a hard error in GCC rather than an unsatisfied requirement.
    // The void_t idiom puts the call in an immediate SFINAE context, where selecting the
    // deleted overload makes the specialisation drop out and the trait report false.
    template <typename T, typename = void>
    struct CanWriteValue : std::false_type
    {
    };

    template <typename T>
    struct CanWriteValue<T,
                         std::void_t<decltype(std::declval<hft_system::live::JsonWriter&>().value(
                             std::declval<T>()))>> : std::true_type
    {
    };

    template <typename T, typename = void>
    struct CanWriteField : std::false_type
    {
    };

    template <typename T>
    struct CanWriteField<T,
                         std::void_t<decltype(std::declval<hft_system::live::JsonWriter&>().field(
                             "k", std::declval<T>()))>> : std::true_type
    {
    };
}  // namespace

using namespace hft_system::live;

TEST(JsonWriterTest,
     WritesAnEmptyObjectAndArray)
{
    JsonWriter object;
    object.begin_object().end_object();
    EXPECT_EQ(object.str(), "{}");
    EXPECT_TRUE(object.is_complete());

    JsonWriter array;
    array.begin_array().end_array();
    EXPECT_EQ(array.str(), "[]");
}

TEST(JsonWriterTest,
     WritesFieldsWithCommasInTheRightPlaces)
{
    JsonWriter w;
    w.begin_object().field("a", std::int64_t{1}).field("b", "two").field("c", true).end_object();
    EXPECT_EQ(w.str(), R"({"a":1,"b":"two","c":true})");
}

TEST(JsonWriterTest,
     WritesNestedStructures)
{
    JsonWriter w;
    w.begin_object()
        .key("items")
        .begin_array()
        .begin_object()
        .field("id", std::int64_t{1})
        .end_object()
        .begin_object()
        .field("id", std::int64_t{2})
        .end_object()
        .end_array()
        .field("count", std::int64_t{2})
        .end_object();
    EXPECT_EQ(w.str(), R"({"items":[{"id":1},{"id":2}],"count":2})");
    EXPECT_TRUE(w.is_complete());
}

TEST(JsonWriterTest,
     WritesArraysOfScalars)
{
    JsonWriter w;
    w.begin_array().value(std::int64_t{1}).value(std::int64_t{2}).value("three").end_array();
    EXPECT_EQ(w.str(), R"([1,2,"three"])");
}

// Regression: a string literal passed to value() used to be written as `true`, because
// const char* -> bool is a standard conversion and beats the user-defined conversion to
// string_view in overload resolution. A dedicated const char* overload fixes it.
TEST(JsonWriterTest,
     WritesStringLiteralsAsStringsNotBooleans)
{
    JsonWriter w;
    w.begin_array().value("text").value(true).value(std::string_view("view")).end_array();
    EXPECT_EQ(w.str(), R"(["text",true,"view"])");

    JsonWriter field_writer;
    field_writer.begin_object().field("a", "text").field("b", true).end_object();
    EXPECT_EQ(field_writer.str(), R"({"a":"text","b":true})");
}

TEST(JsonWriterTest,
     WritesNullAndBooleans)
{
    JsonWriter w;
    w.begin_object().key("nothing").null_value().field("yes", true).field("no", false).end_object();
    EXPECT_EQ(w.str(), R"({"nothing":null,"yes":true,"no":false})");
}

TEST(JsonWriterTest,
     WritesNegativeAndLargeIntegers)
{
    JsonWriter w;
    w.begin_object()
        .field("negative", std::int64_t{-42})
        .field("big", std::int64_t{9223372036854775807LL})
        .end_object();
    EXPECT_EQ(w.str(), R"({"negative":-42,"big":9223372036854775807})");
}

// --- escaping ----------------------------------------------------------------

TEST(JsonWriterTest,
     EscapesQuotesAndBackslashes)
{
    JsonWriter w;
    w.begin_object().field("text", R"(a "quoted" \ backslash)").end_object();
    EXPECT_EQ(w.str(), R"({"text":"a \"quoted\" \\ backslash"})");
}

TEST(JsonWriterTest,
     EscapesControlCharacters)
{
    JsonWriter w;
    w.begin_object().field("text", std::string_view("line\nbreak\ttab\r\b\f")).end_object();
    EXPECT_EQ(w.str(), R"({"text":"line\nbreak\ttab\r\b\f"})");
}

TEST(JsonWriterTest,
     EscapesOtherControlCharactersAsUnicode)
{
    JsonWriter w;
    w.begin_object().field("text", std::string_view("\x01\x1f", 2)).end_object();
    EXPECT_EQ(w.str(), R"({"text":"\u0001\u001f"})");
}

TEST(JsonWriterTest,
     PassesUtf8Through)
{
    JsonWriter w;
    w.begin_object().field("symbol", "₹ रुपया").end_object();
    EXPECT_EQ(w.str(), R"({"symbol":"₹ रुपया"})");
}

TEST(JsonWriterTest,
     EscapesKeysToo)
{
    JsonWriter w;
    w.begin_object().field("a\"b", std::int64_t{1}).end_object();
    EXPECT_EQ(w.str(), R"({"a\"b":1})");
}

// --- money -------------------------------------------------------------------

// Money is emitted as an exact quoted decimal string, matching the config convention, so
// that whatever reads it back cannot turn it into a double without choosing to.
TEST(JsonWriterTest,
     WritesMoneyAsAnExactQuotedString)
{
    JsonWriter w;
    w.begin_object()
        .field("cash", Paise(100'000))
        .field("fee", Paise(5))
        .field("loss", Paise(-1234))
        .end_object();
    EXPECT_EQ(w.str(), R"({"cash":"1000.00","fee":"0.05","loss":"-12.34"})");
}

// --- the point of writing our own -------------------------------------------

// There is no way to emit a floating point number: the double and float overloads are
// deleted, so a price written as 142.55 is a compile error rather than a rounding bug in a
// live order. These static_asserts document that guarantee and would fail if an overload
// were ever added back.
TEST(JsonWriterTest,
     CannotEmitFloatingPointNumbers)
{
    static_assert(!CanWriteValue<double>::value, "JsonWriter must not be able to write a double");
    static_assert(!CanWriteValue<float>::value, "JsonWriter must not be able to write a float");
    static_assert(!CanWriteField<double>::value, "JsonWriter must not write a double field");
    static_assert(!CanWriteField<float>::value, "JsonWriter must not write a float field");

    // The supported types still work, so the assertions above are not vacuously true.
    static_assert(CanWriteValue<Paise>::value, "JsonWriter must be able to write money");
    static_assert(CanWriteValue<std::int64_t>::value, "JsonWriter must be able to write integers");
    static_assert(CanWriteField<Paise>::value, "JsonWriter must be able to write a money field");
    static_assert(CanWriteField<bool>::value, "JsonWriter must be able to write a bool field");

    EXPECT_FALSE(CanWriteValue<double>::value);
    EXPECT_TRUE(CanWriteValue<Paise>::value);
}

// --- balance -----------------------------------------------------------------

TEST(JsonWriterTest,
     ReportsUnbalancedOutput)
{
    JsonWriter w;
    w.begin_object().field("a", std::int64_t{1});
    EXPECT_FALSE(w.is_complete());
    w.end_object();
    EXPECT_TRUE(w.is_complete());
}

TEST(JsonWriterTest,
     ReportsUnbalancedNesting)
{
    JsonWriter w;
    w.begin_object().key("items").begin_array().end_array();
    EXPECT_FALSE(w.is_complete());  // the object is still open
    w.end_object();
    EXPECT_TRUE(w.is_complete());
}

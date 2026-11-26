#ifndef HFT_SYSTEM_LIVE_JSONWRITER_H
#define HFT_SYSTEM_LIVE_JSONWRITER_H

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "Money.h"

namespace hft_system::live
{

    // A minimal JSON writer.
    //
    // It exists because simdjson, which this project uses for all parsing, cannot build
    // JSON from C++ values: its `string_builder` only re-serialises an already-parsed
    // document, and the one type that could write from scratch,
    // `simdjson::internal::mini_formatter`, is documented as "not part of our public API
    // and subject to change at any time".
    //
    // Writing our own also buys something simdjson's formatter would not: there is
    // **no way to emit a floating point number**. The double overloads are explicitly
    // deleted, so `writer.field("price", 142.55)` is a compile error rather than a
    // rounding bug in a live order. Money goes out through the Paise overload, which
    // emits an exact quoted decimal string. That is rule 10 enforced by the type system
    // instead of by review.
    //
    // Correct nesting is the caller's responsibility; `is_complete()` reports whether
    // every container was closed, and `str()` on an unbalanced writer is a bug the
    // caller should check for before sending anything.
    class JsonWriter
    {
    public:
        JsonWriter() = default;

        JsonWriter& begin_object();
        JsonWriter& end_object();
        JsonWriter& begin_array();
        JsonWriter& end_array();

        // Writes a key inside an object. The next call must write a value.
        JsonWriter& key(std::string_view name);

        JsonWriter& value(std::string_view text);

        // Needed as its own overload, not just as string_view. For a `const char *`,
        // conversion to bool is a standard conversion while conversion to string_view is
        // user-defined, and standard conversions win overload resolution: without this,
        // value("three") would silently write `true`.
        JsonWriter& value(const char* text);

        JsonWriter& value(std::int64_t number);

        JsonWriter& value(int number)
        {
            return value(static_cast<std::int64_t>(number));
        }

        JsonWriter& value(bool flag);
        JsonWriter& null_value();

        // Money, as an exact quoted decimal string such as "1002.46". Quoted rather than
        // bare so that whatever reads it back cannot turn it into a double either.
        JsonWriter& value(Paise amount);

        // There is deliberately no way to write a float or a double. Prices and amounts
        // are Paise; anything else that looks like a real number in this system is a bug.
        JsonWriter& value(double) = delete;
        JsonWriter& value(float)  = delete;

        // key + value in one call.
        JsonWriter& field(std::string_view name,
                          std::string_view text);
        JsonWriter& field(std::string_view name,
                          const char*      text);
        JsonWriter& field(std::string_view name,
                          std::int64_t     number);
        JsonWriter& field(std::string_view name,
                          int              number);
        JsonWriter& field(std::string_view name,
                          bool             flag);
        JsonWriter& field(std::string_view name,
                          Paise            amount);
        JsonWriter& field(std::string_view,
                          double) = delete;
        JsonWriter& field(std::string_view,
                          float)  = delete;

        // True when every object and array opened has been closed.
        bool is_complete() const
        {
            return stack_.empty();
        }

        const std::string& str() const
        {
            return out_;
        }

    private:
        enum class Container
        {
            OBJECT,
            ARRAY
        };

        // Emits a separating comma when one is due, before a value or a key.
        void separate();
        void write_escaped(std::string_view text);

        std::string            out_;
        std::vector<Container> stack_;
        bool                   needs_comma_ = false;
        bool                   after_key_   = false;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_JSONWRITER_H

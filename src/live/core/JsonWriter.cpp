#include "../../../include/live/core/JsonWriter.h"

#include <cstdio>

namespace hft_system::live
{

    void JsonWriter::separate()
    {
        // After a key, a value follows directly with no comma. Otherwise a comma is due
        // if this is not the first entry in the current container.
        if (after_key_)
        {
            after_key_ = false;
            return;
        }
        if (needs_comma_)
        {
            out_ += ',';
        }
        needs_comma_ = true;
    }

    void JsonWriter::write_escaped(std::string_view text)
    {
        out_ += '"';
        for (unsigned char c : text)
        {
            switch (c)
            {
                case '"':
                    out_ += "\\\"";
                    break;
                case '\\':
                    out_ += "\\\\";
                    break;
                case '\b':
                    out_ += "\\b";
                    break;
                case '\f':
                    out_ += "\\f";
                    break;
                case '\n':
                    out_ += "\\n";
                    break;
                case '\r':
                    out_ += "\\r";
                    break;
                case '\t':
                    out_ += "\\t";
                    break;
                default:
                    if (c < 0x20)
                    {
                        // Remaining control characters must be escaped to stay valid JSON.
                        char buffer[7];
                        std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                        out_ += buffer;
                    }
                    else
                    {
                        // Bytes >= 0x20 pass through, which keeps valid UTF-8 intact.
                        out_ += static_cast<char>(c);
                    }
                    break;
            }
        }
        out_ += '"';
    }

    JsonWriter& JsonWriter::begin_object()
    {
        separate();
        out_ += '{';
        stack_.push_back(Container::OBJECT);
        needs_comma_ = false;
        return *this;
    }

    JsonWriter& JsonWriter::end_object()
    {
        out_ += '}';
        if (!stack_.empty())
        {
            stack_.pop_back();
        }
        needs_comma_ = true;
        after_key_   = false;
        return *this;
    }

    JsonWriter& JsonWriter::begin_array()
    {
        separate();
        out_ += '[';
        stack_.push_back(Container::ARRAY);
        needs_comma_ = false;
        return *this;
    }

    JsonWriter& JsonWriter::end_array()
    {
        out_ += ']';
        if (!stack_.empty())
        {
            stack_.pop_back();
        }
        needs_comma_ = true;
        after_key_   = false;
        return *this;
    }

    JsonWriter& JsonWriter::key(std::string_view name)
    {
        separate();
        write_escaped(name);
        out_       += ':';
        after_key_  = true;
        return *this;
    }

    JsonWriter& JsonWriter::value(std::string_view text)
    {
        separate();
        write_escaped(text);
        return *this;
    }

    JsonWriter& JsonWriter::value(const char* text)
    {
        return value(text == nullptr ? std::string_view() : std::string_view(text));
    }

    JsonWriter& JsonWriter::value(std::int64_t number)
    {
        separate();
        out_ += std::to_string(number);
        return *this;
    }

    JsonWriter& JsonWriter::value(bool flag)
    {
        separate();
        out_ += flag ? "true" : "false";
        return *this;
    }

    JsonWriter& JsonWriter::null_value()
    {
        separate();
        out_ += "null";
        return *this;
    }

    JsonWriter& JsonWriter::value(Paise amount)
    {
        // Quoted, exactly as the config files hold money, so a reader cannot parse it
        // into a double without deliberately choosing to. The string is held in a named
        // local rather than passed as a view over a temporary, which would be correct
        // here but only by the rules of full-expression lifetime.
        const std::string text = amount.to_string();
        return value(std::string_view(text));
    }

    JsonWriter& JsonWriter::field(std::string_view name,
                                  std::string_view text)
    {
        return key(name).value(text);
    }

    JsonWriter& JsonWriter::field(std::string_view name,
                                  const char*      text)
    {
        return key(name).value(std::string_view(text));
    }

    JsonWriter& JsonWriter::field(std::string_view name,
                                  std::int64_t     number)
    {
        return key(name).value(number);
    }

    JsonWriter& JsonWriter::field(std::string_view name,
                                  int              number)
    {
        return key(name).value(static_cast<std::int64_t>(number));
    }

    JsonWriter& JsonWriter::field(std::string_view name,
                                  bool             flag)
    {
        return key(name).value(flag);
    }

    JsonWriter& JsonWriter::field(std::string_view name,
                                  Paise            amount)
    {
        return key(name).value(amount);
    }

}  // namespace hft_system::live

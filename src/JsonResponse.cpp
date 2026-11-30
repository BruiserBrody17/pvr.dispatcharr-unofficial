#include "JsonResponse.h"

#include "UnicodeText.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <exception>
#include <utility>
#include <vector>

namespace dispatcharr
{

namespace
{

using nlohmann::json;

// Builds the document as nlohmann's own DOM parser does (a later duplicate key replaces an earlier one), without
// recursing, while leaving out a too-deep subtree and stopping at the value cap (see ParseJsonResponseBody()).
class BoundedDomBuilder final : public nlohmann::json_sax<json>
{
public:
  BoundedDomBuilder(json& root, std::size_t maxDepth, std::size_t maxValues)
      : m_root(root), m_maxDepth(maxDepth), m_maxValues(maxValues)
  {
  }

  bool null() override
  {
    return Value(json(nullptr));
  }
  bool boolean(bool val) override
  {
    return Value(json(val));
  }
  bool number_integer(number_integer_t val) override
  {
    return Value(json(val));
  }
  bool number_unsigned(number_unsigned_t val) override
  {
    return Value(json(val));
  }
  bool number_float(number_float_t val, const string_t&) override
  {
    return Value(json(val));
  }
  bool string(string_t& val) override
  {
    return Value(json(std::move(val)));
  }
  bool binary(binary_t& val) override
  {
    return Value(json::binary(std::move(val)));
  }
  bool start_object(std::size_t) override
  {
    return Open(json::value_t::object);
  }
  bool key(string_t& val) override
  {
    if (m_skipDepth > 0)
      return true;
    if (!Count())
      return false;
    m_key = std::move(val);
    return true;
  }
  bool end_object() override
  {
    return Close();
  }
  bool start_array(std::size_t) override
  {
    return Open(json::value_t::array);
  }
  bool end_array() override
  {
    return Close();
  }
  bool parse_error(std::size_t, const std::string&, const json::exception& ex) override
  {
    m_error = ex.what();
    return false;
  }

  bool TooManyValues() const
  {
    return m_tooManyValues;
  }
  std::size_t Dropped() const
  {
    return m_dropped;
  }
  const std::string& Error() const
  {
    return m_error;
  }

private:
  bool Count()
  {
    if (++m_values > m_maxValues)
    {
      m_tooManyValues = true;
      return false;
    }
    return true;
  }

  // Where a new value goes: the root, the end of the open array, or the open object under the last key.
  json* Place(json&& value)
  {
    if (m_open.empty())
    {
      m_root = std::move(value);
      return &m_root;
    }
    json& parent = *m_open.back();
    if (parent.is_array())
    {
      parent.push_back(std::move(value));
      return &parent.back();
    }
    json& slot = parent[m_key];
    slot = std::move(value);
    return &slot;
  }

  bool Value(json&& value)
  {
    if (m_skipDepth > 0)
      return true;
    if (!Count())
      return false;
    Place(std::move(value));
    return true;
  }

  // A child is only ever added to the innermost open container, so a pointer to an open one (an element of its
  // parent's vector, or a map node) stays valid until it is closed.
  bool Open(json::value_t type)
  {
    if (m_skipDepth > 0)
    {
      ++m_skipDepth;
      return true;
    }
    if (m_open.size() >= m_maxDepth)
    {
      m_skipDepth = 1;
      ++m_dropped;
      return true;
    }
    if (!Count())
      return false;
    m_open.push_back(Place(json(type)));
    return true;
  }

  bool Close()
  {
    if (m_skipDepth > 0)
      --m_skipDepth;
    else
      m_open.pop_back();
    return true;
  }

  json& m_root;
  std::size_t m_maxDepth;
  std::size_t m_maxValues;
  std::vector<json*> m_open;
  std::string m_key;
  std::size_t m_skipDepth = 0;
  std::size_t m_values = 0;
  std::size_t m_dropped = 0;
  bool m_tooManyValues = false;
  std::string m_error;
};

} // namespace

bool ParseJsonResponseBody(const std::string& body, nlohmann::json& out, std::string& error, bool* droppedTooDeepOut,
                           std::size_t maxDepth, std::size_t maxValues)
{
  try
  {
    nlohmann::json root;
    BoundedDomBuilder builder(root, maxDepth, maxValues);
    if (!nlohmann::json::sax_parse(body, &builder))
    {
      error = builder.TooManyValues()
                  ? "Failed to parse JSON response: it holds more than " + std::to_string(maxValues) + " values"
                  : std::string("Failed to parse JSON response: ") + builder.Error();
      return false;
    }
    out = std::move(root);
    if (droppedTooDeepOut)
      *droppedTooDeepOut = builder.Dropped() > 0;
    return true;
  }
  catch (const std::exception& e)
  {
    error = std::string("Failed to parse JSON response: ") + e.what();
    return false;
  }
}

nlohmann::json ParseJsonOrDiscarded(const std::string& text)
{
  return nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
}

std::string DumpJson(const nlohmann::json& value)
{
  return value.dump();
}

std::string SanitizeServerErrorBody(const std::string& body, std::size_t maxBytes)
{
  std::size_t end = std::min(body.size(), maxBytes);
  // Never cut inside a multi-byte sequence: back up over continuation bytes (10xxxxxx), and over the lead
  // byte they belong to if the sequence would be incomplete.
  if (end < body.size())
  {
    while (end > 0 && (static_cast<unsigned char>(body[end]) & 0xC0) == 0x80)
      --end;
  }
  const std::string kept = body.substr(0, end);
  std::string out;
  out.reserve(kept.size());
  // C1 controls too (U+0080-U+009F, and a stray raw 0x80-0x9F byte, which a terminal not in UTF-8 reads the same):
  // U+009B is CSI on its own. A raw 0x80-0x9F byte inside a valid sequence is a continuation byte, so decode first.
  for (std::size_t pos = 0; pos < kept.size();)
  {
    std::size_t length = 1;
    const char32_t cp = DecodeUtf8At(kept, pos, length);
    const unsigned char lead = static_cast<unsigned char>(kept[pos]);
    const bool stray = length == 1 && lead >= 0x80 && lead <= 0x9F;
    if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F) || stray)
      out += ' ';
    else
      out.append(kept, pos, length);
    pos += length;
  }
  if (end < body.size())
    out += "... [" + std::to_string(body.size() - end) + " more bytes not shown]";
  return out;
}

} // namespace dispatcharr

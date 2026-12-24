#ifndef FORKEDJTX_JSON_HPP_
#define FORKEDJTX_JSON_HPP_

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace forkedjtx {

class JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue>;

// Minimal, fast-compiling RFC 8259 JSON value, parser, and serializer (zero dependencies).
class JsonValue
{
public:
  enum class Type { Null, Bool, Int, Double, String, Array, Object };

  JsonValue() : type_(Type::Null) {}
  JsonValue(std::nullptr_t) : type_(Type::Null) {}
  JsonValue(bool v) : type_(Type::Bool), b_(v) {}
  JsonValue(int v) : type_(Type::Int), i_(v) {}
  JsonValue(long v) : type_(Type::Int), i_(static_cast<int64_t>(v)) {}
  JsonValue(long long v) : type_(Type::Int), i_(static_cast<int64_t>(v)) {}
  JsonValue(unsigned int v) : type_(Type::Int), i_(static_cast<int64_t>(v)) {}
  JsonValue(unsigned long v) : type_(Type::Int), i_(static_cast<int64_t>(v)) {}
  JsonValue(unsigned long long v) : type_(Type::Int), i_(static_cast<int64_t>(v)) {}
  JsonValue(double v) : type_(Type::Double), d_(v) {}
  JsonValue(char const * v) : type_(Type::String), s_(v ? v : "") {}
  JsonValue(std::string v) : type_(Type::String), s_(std::move(v)) {}
  JsonValue(JsonArray v) : type_(Type::Array), a_(std::move(v)) {}
  JsonValue(JsonObject v) : type_(Type::Object), o_(std::move(v)) {}

  static JsonValue array() { return JsonValue(JsonArray{}); }
  static JsonValue object() { return JsonValue(JsonObject{}); }

  Type type() const { return type_; }
  bool is_null() const { return type_ == Type::Null; }
  bool is_bool() const { return type_ == Type::Bool; }
  bool is_int() const { return type_ == Type::Int; }
  bool is_double() const { return type_ == Type::Double; }
  bool is_number() const { return type_ == Type::Int || type_ == Type::Double; }
  bool is_string() const { return type_ == Type::String; }
  bool is_array() const { return type_ == Type::Array; }
  bool is_object() const { return type_ == Type::Object; }

  bool as_bool(bool def = false) const
  {
    return type_ == Type::Bool ? b_ : def;
  }

  int64_t as_int64(int64_t def = 0) const
  {
    if (type_ == Type::Int) return i_;
    if (type_ == Type::Double) return static_cast<int64_t>(std::llround(d_));
    return def;
  }

  int as_int(int def = 0) const
  {
    return static_cast<int>(as_int64(def));
  }

  double as_double(double def = 0.0) const
  {
    if (type_ == Type::Double) return d_;
    if (type_ == Type::Int) return static_cast<double>(i_);
    return def;
  }

  std::string as_string(std::string const& def = {}) const
  {
    return type_ == Type::String ? s_ : def;
  }

  JsonArray const& as_array() const { return a_; }
  JsonArray& as_array() { return a_; }
  JsonObject const& as_object() const { return o_; }
  JsonObject& as_object() { return o_; }

  bool contains(std::string const& key) const
  {
    return type_ == Type::Object && o_.find(key) != o_.end();
  }

  JsonValue const& value(std::string const& key) const
  {
    static const JsonValue kNull;
    if (type_ != Type::Object) return kNull;
    auto it = o_.find(key);
    return it != o_.end() ? it->second : kNull;
  }

  void set(std::string const& key, JsonValue v)
  {
    if (type_ != Type::Object) {
      type_ = Type::Object;
      o_.clear();
    }
    o_[key] = std::move(v);
  }

  void push_back(JsonValue v)
  {
    if (type_ != Type::Array) {
      type_ = Type::Array;
      a_.clear();
    }
    a_.push_back(std::move(v));
  }

  std::string dump(int indent = -1) const
  {
    std::string out;
    out.reserve(128);
    dump_impl(out, indent, 0);
    return out;
  }

  static bool parse(std::string_view input, JsonValue & out, std::string * err = nullptr)
  {
    Parser p{input, 0};
    p.skip_ws();
    if (!p.parse_value(out, 0)) {
      if (err) *err = p.error;
      return false;
    }
    p.skip_ws();
    if (p.pos != p.in.size()) {
      if (err) *err = "Trailing garbage after JSON value";
      return false;
    }
    return true;
  }

private:
  static void escape_string(std::string & out, std::string const& s)
  {
    out.push_back('"');
    for (unsigned char c : s) {
      switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
      }
    }
    out.push_back('"');
  }

  void dump_impl(std::string & out, int indent, int depth) const
  {
    switch (type_) {
    case Type::Null:
      out += "null";
      break;
    case Type::Bool:
      out += b_ ? "true" : "false";
      break;
    case Type::Int:
      out += std::to_string(i_);
      break;
    case Type::Double:
      if (!std::isfinite(d_)) {
        out += "null";
      } else {
        std::ostringstream oss;
        oss << std::setprecision(15) << d_;
        out += oss.str();
      }
      break;
    case Type::String:
      escape_string(out, s_);
      break;
    case Type::Array:
      out.push_back('[');
      for (size_t i = 0; i < a_.size(); ++i) {
        if (i > 0) out.push_back(',');
        if (indent >= 0) {
          out.push_back('\n');
          out.append(static_cast<size_t>((depth + 1) * indent), ' ');
        }
        a_[i].dump_impl(out, indent, depth + 1);
      }
      if (!a_.empty() && indent >= 0) {
        out.push_back('\n');
        out.append(static_cast<size_t>(depth * indent), ' ');
      }
      out.push_back(']');
      break;
    case Type::Object:
      out.push_back('{');
      bool first = true;
      for (auto const& kv : o_) {
        if (!first) out.push_back(',');
        first = false;
        if (indent >= 0) {
          out.push_back('\n');
          out.append(static_cast<size_t>((depth + 1) * indent), ' ');
        }
        escape_string(out, kv.first);
        out.push_back(':');
        if (indent >= 0) out.push_back(' ');
        kv.second.dump_impl(out, indent, depth + 1);
      }
      if (!o_.empty() && indent >= 0) {
        out.push_back('\n');
        out.append(static_cast<size_t>(depth * indent), ' ');
      }
      out.push_back('}');
      break;
    }
  }

  struct Parser
  {
    std::string_view in;
    size_t pos {0};
    std::string error;

    void skip_ws()
    {
      while (pos < in.size()) {
        char c = in[pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos;
        else break;
      }
    }

    bool parse_value(JsonValue & out, int depth)
    {
      if (depth > 64) { error = "JSON nesting too deep"; return false; }
      skip_ws();
      if (pos >= in.size()) { error = "Unexpected end of JSON"; return false; }
      char c = in[pos];
      if (c == '{') return parse_object(out, depth + 1);
      if (c == '[') return parse_array(out, depth + 1);
      if (c == '"') {
        std::string s;
        if (!parse_string(s)) return false;
        out = JsonValue(std::move(s));
        return true;
      }
      if (c == 't') {
        if (in.substr(pos, 4) == "true") { pos += 4; out = JsonValue(true); return true; }
        error = "Invalid token"; return false;
      }
      if (c == 'f') {
        if (in.substr(pos, 5) == "false") { pos += 5; out = JsonValue(false); return true; }
        error = "Invalid token"; return false;
      }
      if (c == 'n') {
        if (in.substr(pos, 4) == "null") { pos += 4; out = JsonValue(nullptr); return true; }
        error = "Invalid token"; return false;
      }
      if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out);
      error = std::string("Unexpected character: ") + c;
      return false;
    }

    bool parse_object(JsonValue & out, int depth)
    {
      ++pos; // '{'
      JsonObject obj;
      skip_ws();
      if (pos < in.size() && in[pos] == '}') {
        ++pos;
        out = JsonValue(std::move(obj));
        return true;
      }
      while (true) {
        skip_ws();
        if (pos >= in.size() || in[pos] != '"') {
          error = "Expected string key in object";
          return false;
        }
        std::string key;
        if (!parse_string(key)) return false;
        skip_ws();
        if (pos >= in.size() || in[pos] != ':') {
          error = "Expected ':' after object key";
          return false;
        }
        ++pos;
        JsonValue val;
        if (!parse_value(val, depth)) return false;
        obj[std::move(key)] = std::move(val);
        skip_ws();
        if (pos >= in.size()) { error = "Unterminated object"; return false; }
        if (in[pos] == '}') { ++pos; break; }
        if (in[pos] != ',') { error = "Expected ',' or '}' in object"; return false; }
        ++pos;
      }
      out = JsonValue(std::move(obj));
      return true;
    }

    bool parse_array(JsonValue & out, int depth)
    {
      ++pos; // '['
      JsonArray arr;
      skip_ws();
      if (pos < in.size() && in[pos] == ']') {
        ++pos;
        out = JsonValue(std::move(arr));
        return true;
      }
      while (true) {
        JsonValue elem;
        if (!parse_value(elem, depth)) return false;
        arr.push_back(std::move(elem));
        skip_ws();
        if (pos >= in.size()) { error = "Unterminated array"; return false; }
        if (in[pos] == ']') { ++pos; break; }
        if (in[pos] != ',') { error = "Expected ',' or ']' in array"; return false; }
        ++pos;
      }
      out = JsonValue(std::move(arr));
      return true;
    }

    static void append_utf8(std::string & out, uint32_t cp)
    {
      if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
      } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      }
    }

    bool parse_hex4(uint32_t & val)
    {
      if (pos + 4 > in.size()) { error = "Truncated \\u escape"; return false; }
      val = 0;
      for (int i = 0; i < 4; ++i) {
        char c = in[pos++];
        val <<= 4;
        if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(c - 'A' + 10);
        else { error = "Invalid hex digit in \\u escape"; return false; }
      }
      return true;
    }

    bool parse_string(std::string & out)
    {
      ++pos; // '"'
      out.clear();
      while (pos < in.size()) {
        char c = in[pos++];
        if (c == '"') return true;
        if (c == '\\') {
          if (pos >= in.size()) { error = "Truncated escape sequence"; return false; }
          char e = in[pos++];
          switch (e) {
          case '"':  out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/':  out.push_back('/'); break;
          case 'b':  out.push_back('\b'); break;
          case 'f':  out.push_back('\f'); break;
          case 'n':  out.push_back('\n'); break;
          case 'r':  out.push_back('\r'); break;
          case 't':  out.push_back('\t'); break;
          case 'u': {
            uint32_t cp = 0;
            if (!parse_hex4(cp)) return false;
            append_utf8(out, cp);
            break;
          }
          default:
            error = "Invalid string escape";
            return false;
          }
        } else {
          out.push_back(c);
        }
      }
      error = "Unterminated string";
      return false;
    }

    bool parse_number(JsonValue & out)
    {
      size_t start = pos;
      bool is_float = false;
      if (in[pos] == '-') ++pos;
      if (pos >= in.size() || in[pos] < '0' || in[pos] > '9') {
        error = "Invalid number";
        return false;
      }
      while (pos < in.size() && in[pos] >= '0' && in[pos] <= '9') ++pos;
      if (pos < in.size() && in[pos] == '.') {
        is_float = true;
        ++pos;
        if (pos >= in.size() || in[pos] < '0' || in[pos] > '9') {
          error = "Invalid fractional number";
          return false;
        }
        while (pos < in.size() && in[pos] >= '0' && in[pos] <= '9') ++pos;
      }
      if (pos < in.size() && (in[pos] == 'e' || in[pos] == 'E')) {
        is_float = true;
        ++pos;
        if (pos < in.size() && (in[pos] == '+' || in[pos] == '-')) ++pos;
        if (pos >= in.size() || in[pos] < '0' || in[pos] > '9') {
          error = "Invalid exponent";
          return false;
        }
        while (pos < in.size() && in[pos] >= '0' && in[pos] <= '9') ++pos;
      }
      std::string tok(in.substr(start, pos - start));
      if (!is_float) {
        char * endp = nullptr;
        long long iv = std::strtoll(tok.c_str(), &endp, 10);
        if (endp && *endp == '\0') {
          out = JsonValue(static_cast<int64_t>(iv));
          return true;
        }
      }
      char * endp = nullptr;
      double dv = std::strtod(tok.c_str(), &endp);
      if (!endp || *endp != '\0') {
        error = "Failed to parse number";
        return false;
      }
      out = JsonValue(dv);
      return true;
    }
  };

  Type type_ {Type::Null};
  bool b_ {false};
  int64_t i_ {0};
  double d_ {0.0};
  std::string s_;
  JsonArray a_;
  JsonObject o_;
};

} // namespace forkedjtx

#endif // FORKEDJTX_JSON_HPP_

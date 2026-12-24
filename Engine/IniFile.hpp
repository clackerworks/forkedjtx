#ifndef FORKEDJTX_INI_FILE_HPP_
#define FORKEDJTX_INI_FILE_HPP_

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace forkedjtx {

// Lightweight INI reader/writer compatible with ~/.config/WSJT-X.ini (including @Variant(...) values)
// and plain human-readable INI files. Zero Qt dependencies.
class IniFile
{
public:
  bool load(std::string const& path)
  {
    path_ = path;
    sections_.clear();
    section_order_.clear();

    std::ifstream in(path);
    if (!in.is_open()) return false;

    std::string current_section;
    std::string line;
    while (std::getline(in, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      std::string trimmed = trim(line);
      if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#') continue;

      if (trimmed.front() == '[' && trimmed.back() == ']') {
        current_section = trim(trimmed.substr(1, trimmed.size() - 2));
        ensure_section(current_section);
        continue;
      }

      auto eq = line.find('=');
      if (eq == std::string::npos) continue;
      std::string key = trim(line.substr(0, eq));
      std::string val = trim(line.substr(eq + 1));
      if (key.empty()) continue;

      ensure_section(current_section);
      auto & sec = sections_[current_section];
      if (sec.kv.find(key) == sec.kv.end()) {
        sec.key_order.push_back(key);
      }
      sec.kv[key] = unquote_ini(val);
    }
    return true;
  }

  bool save(std::string const& path_override = {}) const
  {
    std::string target = path_override.empty() ? path_ : path_override;
    if (target.empty()) return false;

    std::ofstream out(target, std::ios::trunc);
    if (!out.is_open()) return false;

    for (size_t i = 0; i < section_order_.size(); ++i) {
      std::string const& sname = section_order_[i];
      auto sit = sections_.find(sname);
      if (sit == sections_.end()) continue;
      if (i > 0) out << '\n';
      if (!sname.empty()) out << '[' << sname << "]\n";
      for (auto const& k : sit->second.key_order) {
        auto kit = sit->second.kv.find(k);
        if (kit != sit->second.kv.end()) {
          out << k << '=' << quote_if_needed(kit->second) << '\n';
        }
      }
    }
    return out.good();
  }

  std::string const& path() const { return path_; }
  void set_path(std::string const& path) { path_ = path; }

  bool has_key(std::string const& section, std::string const& key) const
  {
    auto sit = sections_.find(section);
    if (sit == sections_.end()) return false;
    return sit->second.kv.find(key) != sit->second.kv.end();
  }

  std::string get_string(std::string const& section, std::string const& key,
                         std::string const& def = {}) const
  {
    auto sit = sections_.find(section);
    if (sit == sections_.end()) return def;
    auto kit = sit->second.kv.find(key);
    return kit != sit->second.kv.end() ? kit->second : def;
  }

  int get_int(std::string const& section, std::string const& key, int def = 0) const
  {
    auto s = get_string(section, key);
    if (s.empty()) return def;
    char * endp = nullptr;
    long v = std::strtol(s.c_str(), &endp, 10);
    return (endp && endp != s.c_str()) ? static_cast<int>(v) : def;
  }

  double get_double(std::string const& section, std::string const& key, double def = 0.0) const
  {
    auto s = get_string(section, key);
    if (s.empty()) return def;
    char * endp = nullptr;
    double v = std::strtod(s.c_str(), &endp);
    return (endp && endp != s.c_str()) ? v : def;
  }

  bool get_bool(std::string const& section, std::string const& key, bool def = false) const
  {
    auto s = to_lower(trim(get_string(section, key)));
    if (s.empty()) return def;
    if (s == "true" || s == "1" || s == "yes" || s == "on") return true;
    if (s == "false" || s == "0" || s == "no" || s == "off") return false;
    return def;
  }

  void set_string(std::string const& section, std::string const& key, std::string const& val)
  {
    ensure_section(section);
    auto & sec = sections_[section];
    if (sec.kv.find(key) == sec.kv.end()) {
      sec.key_order.push_back(key);
    }
    sec.kv[key] = val;
  }

  void set_int(std::string const& section, std::string const& key, int val)
  {
    set_string(section, key, std::to_string(val));
  }

  void set_double(std::string const& section, std::string const& key, double val)
  {
    std::ostringstream oss;
    oss << val;
    set_string(section, key, oss.str());
  }

  void set_bool(std::string const& section, std::string const& key, bool val)
  {
    set_string(section, key, val ? "true" : "false");
  }

  // Decode QSettings @Variant(\0\0...\x64...) byte escapes into readable ASCII for legacy WSJT-X.ini
  static std::string decode_qvariant_ascii(std::string const& raw)
  {
    if (raw.rfind("@Variant(", 0) != 0) return raw;
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 9; i < raw.size(); ++i) {
      if (raw[i] == '\\' && i + 1 < raw.size()) {
        if (raw[i + 1] == 'x' && i + 2 < raw.size()) {
          // Consume 1 or 2 hex digits
          unsigned val = 0;
          size_t j = i + 2;
          int digits = 0;
          while (j < raw.size() && digits < 2 && std::isxdigit(static_cast<unsigned char>(raw[j]))) {
            val <<= 4;
            char h = raw[j++];
            if (h >= '0' && h <= '9') val |= static_cast<unsigned>(h - '0');
            else if (h >= 'a' && h <= 'f') val |= static_cast<unsigned>(h - 'a' + 10);
            else val |= static_cast<unsigned>(h - 'A' + 10);
            ++digits;
          }
          if (val >= 0x20 && val < 0x7F) out.push_back(static_cast<char>(val));
          else out.push_back(' ');
          i = j - 1;
        } else if (raw[i + 1] == '0') {
          out.push_back(' ');
          ++i;
        } else {
          out.push_back(raw[++i]);
        }
      } else {
        out.push_back(raw[i]);
      }
    }
    return out;
  }

  static std::string trim(std::string const& s)
  {
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
  }

  static std::string to_lower(std::string s)
  {
    for (char & c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
  }

  static std::string to_upper(std::string s)
  {
    for (char & c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
  }

private:
  struct Section
  {
    std::vector<std::string> key_order;
    std::map<std::string, std::string> kv;
  };

  void ensure_section(std::string const& name)
  {
    if (sections_.find(name) == sections_.end()) {
      section_order_.push_back(name);
      sections_[name] = Section{};
    }
  }

  static std::string unquote_ini(std::string const& v)
  {
    if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
      return v.substr(1, v.size() - 2);
    }
    return v;
  }

  static std::string quote_if_needed(std::string const& v)
  {
    if (v.rfind("@Variant(", 0) == 0) return v;
    if (v.find(',') != std::string::npos || v.find(':') != std::string::npos) {
      return std::string("\"") + v + "\"";
    }
    return v;
  }

  std::string path_;
  std::vector<std::string> section_order_;
  std::map<std::string, Section> sections_;
};

} // namespace forkedjtx

#endif // FORKEDJTX_INI_FILE_HPP_

#pragma once

#include <iomanip>
#include <sstream>
#include <string>

namespace amr {

inline std::string json_escape(const std::string& input) {
  std::ostringstream out;
  for (const char ch : input) {
    switch (ch) {
      case '"':
        out << "\\\"";
        break;
      case '\\':
        out << "\\\\";
        break;
      case '\b':
        out << "\\b";
        break;
      case '\f':
        out << "\\f";
        break;
      case '\n':
        out << "\\n";
        break;
      case '\r':
        out << "\\r";
        break;
      case '\t':
        out << "\\t";
        break;
      default:
        if (static_cast<unsigned char>(ch) < 0x20) {
          out << "\\u" << std::hex << std::setw(4) << std::setfill('0')
              << static_cast<int>(ch);
        } else {
          out << ch;
        }
    }
  }
  return out.str();
}

inline std::string quote(const std::string& input) {
  return "\"" + json_escape(input) + "\"";
}

inline std::string bool_json(const bool value) {
  return value ? "true" : "false";
}

}  // namespace amr


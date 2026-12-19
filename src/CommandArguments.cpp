#include "CommandArguments.h"

#include <algorithm>
#include <cctype>

namespace {

bool nameChar(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-'; }

}  // namespace

CommandArguments CommandArguments::parse(const std::string & text) {
  CommandArguments out;
  size_t i = 0;
  const size_t n = text.size();
  while (i < n) {
    while (i < n && (text[i] == ' ' || text[i] == '\t')) i++;
    if (i >= n) break;
    std::string token, name;
    bool quoted = false, have_name = false, unquoted_start = true;
    while (i < n && text[i] != ' ' && text[i] != '\t') {
      const char c = text[i];
      if (c == '"' || c == '\'') {
        quoted = true;
        i++;
        bool closed = false;
        while (i < n) {
          if (text[i] == c) {
            closed = true;
            i++;
            break;
          }
          if (c == '"' && text[i] == '\\' && i + 1 < n && (text[i + 1] == '"' || text[i + 1] == '\\')) i++;
          token += text[i++];
        }
        if (!closed) {
          out.error = std::string("a quote is not closed: ") + c;
          return out;
        }
        continue;
      }
      if (c == '=' && !quoted && !have_name && !token.empty() && std::all_of(token.begin(), token.end(), nameChar) && unquoted_start) {
        name = token;
        std::transform(name.begin(), name.end(), name.begin(), [](char ch) { return static_cast<char>(std::tolower(static_cast<unsigned char>(ch))); });
        have_name = true;
        token.clear();
        i++;
        continue;
      }
      token += c;
      i++;
    }
    if (have_name) out.options.emplace_back(std::move(name), std::move(token));
    else out.words.push_back(std::move(token));
  }
  return out;
}

std::optional<std::string> CommandArguments::option(const std::string & name) const {
  for (const auto & [key, value] : options)
    if (key == name) return value;
  return std::nullopt;
}

std::string CommandArguments::checkOptions(const std::vector<std::string> & allowed) const {
  for (size_t i = 0; i < options.size(); i++) {
    const std::string & key = options[i].first;
    if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) return "unknown option " + key + "=";
    for (size_t j = 0; j < i; j++)
      if (options[j].first == key) return "option " + key + "= is given twice";
  }
  return {};
}

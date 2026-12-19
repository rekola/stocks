#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

// The rest of a command line as a command reads it: positional words and `name=value` options, either of which may be quoted
// ("two words", 'two words'; inside double quotes \" and \\ stand for themselves). A name is letters and hyphens, lower-cased; a
// quoted word is never a name. Only what the text says: the command decides which words and options it takes.
struct CommandArguments {
  std::vector<std::string> words;
  std::vector<std::pair<std::string, std::string>> options;
  std::string error;  // why the text could not be read (an open quote), else empty

  static CommandArguments parse(const std::string & text);

  bool has(const std::string & name) const { return option(name).has_value(); }
  std::optional<std::string> option(const std::string & name) const;
  // Why the options are not acceptable: a name outside `allowed` or a name given twice; empty where they are.
  std::string checkOptions(const std::vector<std::string> & allowed) const;
};

#include "SourceStatus.h"

#include <cellui/Markdown.h>

#include <algorithm>

namespace {

std::string ago(int64_t now, int64_t then) {
  const int64_t s = std::max<int64_t>(0, now - then);
  if (s < 60) return std::to_string(s) + " s ago";
  if (s < 3600) return std::to_string(s / 60) + " min ago";
  if (s < 86400) return std::to_string(s / 3600) + " h ago";
  return std::to_string(s / 86400) + " d ago";
}

}  // namespace

const char * sourceState(const SourceRunner::Status & s) {
  if (!s.error.empty()) return "trouble";
  if (!s.last_load) return s.message.empty() ? "waiting" : "trouble";
  // Something said after the last good load is a failure it handled itself, or a note: shown as trouble until a load that says nothing.
  if (s.message_at && *s.message_at >= *s.last_load) return "trouble";
  return "working";
}

std::string sourceStatusMarkdown(const std::vector<SourceRunner::Status> & statuses, int64_t now) {
  using cellui::markdown::escape;
  if (statuses.empty()) return "No data source is running.";
  std::string out;
  for (const SourceRunner::Status & s : statuses) {
    const std::string state = sourceState(s);
    out += "**" + escape(s.name) + "**: " + state;
    if (s.last_load) out += ", loaded " + ago(now, *s.last_load);
    out += ".";
    if (!s.datasets.empty()) {
      out += " Writes ";
      for (size_t i = 0; i < s.datasets.size(); i++) out += (i ? ", " : "") + escape(s.datasets[i]);
      out += ".";
    }
    if (!s.error.empty()) out += " Error: " + escape(s.error);
    else if (!s.message.empty()) out += " Last message" + (s.message_at ? " (" + ago(now, *s.message_at) + ")" : std::string()) + ": " + escape(s.message);
    out += "\n\n";
  }
  out.resize(out.size() - 2);
  return out;
}

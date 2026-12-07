#include "TestFramework.h"

#include "SourceStatus.h"

namespace {
SourceRunner::Status status(std::string name, std::optional<int64_t> loaded, std::string error = {}, std::string message = {}, std::optional<int64_t> message_at = std::nullopt) {
  return {std::move(name), {"a", "b"}, loaded, std::move(error), std::move(message), message_at};
}
bool has(const std::string & s, const std::string & part) { return s.find(part) != std::string::npos; }
}  // namespace

TEST(a_source_that_loaded_and_said_nothing_is_working_and_one_that_has_not_loaded_is_waiting) {
  CHECK(std::string(sourceState(status("x", 100))) == "working");
  CHECK(std::string(sourceState(status("x", std::nullopt))) == "waiting");
}

TEST(a_source_that_threw_or_said_something_after_its_last_load_is_in_trouble_until_a_clean_load) {
  CHECK(std::string(sourceState(status("x", 100, "boom"))) == "trouble");
  CHECK(std::string(sourceState(status("x", 100, "", "429", 120))) == "trouble");
  CHECK(std::string(sourceState(status("x", std::nullopt, "", "no list", 50))) == "trouble");
  CHECK(std::string(sourceState(status("x", 200, "", "429", 120))) == "working");  // a later load came back clean
}

TEST(the_status_text_names_each_source_its_state_when_it_loaded_and_what_went_wrong) {
  const std::string text = sourceStatusMarkdown({status("yahoo", 940), status("nordnet", 0, "timed out"), status("funds", std::nullopt)}, 1000);
  CHECK(has(text, "**yahoo**: working, loaded 1 min ago."));
  CHECK(has(text, "**nordnet**: trouble"));
  CHECK(has(text, "Error: timed out"));
  CHECK(has(text, "**funds**: waiting."));
  CHECK(has(text, "Writes a, b."));
  CHECK(sourceStatusMarkdown({}, 0) == "No data source is running.");
}

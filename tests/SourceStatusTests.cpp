#include "TestFramework.h"

#include "SourceStatus.h"

#include <cellui/Application.h>
#include <cellui/TestBackend.h>

namespace {
SourceRunner::Status status(std::string name, std::optional<int64_t> loaded, std::string error = {}, std::string message = {}, std::optional<int64_t> message_at = std::nullopt) {
  return {std::move(name), {"a", "b"}, loaded, std::move(error), std::move(message), message_at};
}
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

TEST(the_status_table_has_a_row_for_each_source_with_its_state_load_datasets_and_what_went_wrong) {
  using T = SourceStatusTable;
  const T table = buildSourceStatusTable({status("yahoo", 940), status("nordnet", 0, "timed out"), status("funds", std::nullopt, "", "429", 990)}, 1000);
  CHECK(table.rows.size() == 3);
  CHECK(table.rows[0].cells[T::SOURCE] == "yahoo" && table.rows[0].cells[T::STATE] == "working" && table.rows[0].cells[T::LOADED] == "1 min ago");
  CHECK(table.rows[0].cells[T::DATASETS] == "a, b" && table.rows[0].cells[T::DETAIL].empty());
  CHECK(table.rows[1].cells[T::STATE] == "trouble" && table.rows[1].cells[T::DETAIL] == "timed out");
  CHECK(table.rows[2].cells[T::LOADED] == "never" && table.rows[2].cells[T::DETAIL] == "10 s ago: 429");
}

TEST(the_status_modal_shows_the_table_with_its_headings) {
  using namespace cellui;
  auto app = Application::adopt(std::make_unique<test::TestBackend>(24, 100));
  SourceStatusModal modal(app->widgets(), app->root(), app->backend().eventLoop(), buildSourceStatusTable({status("yahoo", 940), status("nordnet", 0, "timed out")}, 1000));
  const std::vector<std::string> lines = modal.lines();
  CHECK(lines.size() == 3);
  CHECK(lines[0] == "Source   State    Loaded      Datasets  Error or last message");
  CHECK(lines[1] == "yahoo    working  1 min ago   a, b");
  CHECK(lines[2] == "nordnet  trouble  16 min ago  a, b      timed out");
}

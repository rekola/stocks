#pragma once

#include "load/Record.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Where the record of what was asked is kept between runs (plans/load-coordinator.md: where the data is). The record is a cache: a file of another
// schema, or one that is damaged, starts over, and the loader then plans from the coverage alone (a request more than it need have made).
namespace load {

struct RecordData {
  std::vector<Record::Entry> entries;
  std::vector<EmptySpan> spans;
  std::vector<Record::Tally> tallies;
};

class RecordStore {
 public:
  virtual ~RecordStore() = default;
  virtual RecordData read() = 0;
  virtual void write(const RecordData &) = 0;
};

// Kept in memory only (a test's, which hands the same one to a second run).
std::shared_ptr<RecordStore> makeMemoryRecordStore();
// In a SQLite file, written whole in one transaction. Never throws: where the file cannot be had nothing is kept, and `log` says so.
std::shared_ptr<RecordStore> openSqliteRecordStore(const std::filesystem::path & file, std::function<void(const std::string &)> log = {});

}  // namespace load

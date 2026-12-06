#include "load/RecordStore.h"

#include <SQLiteCpp/SQLiteCpp.h>

#include <mutex>

namespace load {

namespace {

constexpr int kRecordVersion = 1;

class MemoryRecordStore : public RecordStore {
 public:
  RecordData read() override {
    std::lock_guard lock(mutex_);
    return data_;
  }
  void write(const RecordData & data) override {
    std::lock_guard lock(mutex_);
    data_ = data;
  }

 private:
  std::mutex mutex_;
  RecordData data_;
};

class SqliteRecordStore : public RecordStore {
 public:
  SqliteRecordStore(const std::filesystem::path & file, std::function<void(const std::string &)> log) : file_(file), log_(std::move(log)) {
    try {
      std::error_code ignored;
      if (file_.has_parent_path()) std::filesystem::create_directories(file_.parent_path(), ignored);
      open();
    } catch (const std::exception & e) {
      say(file_.string() + ": " + e.what() + "; the record of what was asked is not kept");
      db_.reset();
    }
  }

  RecordData read() override {
    std::lock_guard lock(mutex_);
    RecordData out;
    if (!db_) return out;
    try {
      {
        SQLite::Statement q(*db_, "SELECT base, quote, market, dataset, resolution, answered, has_bars, first_key, last_key, deficit FROM marks");
        while (q.executeStep()) {
          Record::Entry e;
          e.edge = edgeOf(q, 0);
          e.resolution = static_cast<Resolution>(q.getColumn(4).getInt());
          e.mark.answered = q.getColumn(5).getInt64();
          e.mark.has_bars = q.getColumn(6).getInt() != 0;
          e.mark.first_key = q.getColumn(7).getInt64();
          e.mark.last_key = q.getColumn(8).getInt64();
          e.mark.deficit = static_cast<uint32_t>(q.getColumn(9).getInt64());
          out.entries.push_back(e);
        }
      }
      {
        SQLite::Statement q(*db_, "SELECT base, quote, market, dataset, resolution, from_day, to_day FROM spans");
        while (q.executeStep()) out.spans.push_back({edgeOf(q, 0), static_cast<Resolution>(q.getColumn(4).getInt()), q.getColumn(5).getInt64(), q.getColumn(6).getInt64()});
      }
      {
        SQLite::Statement q(*db_, "SELECT base, quote, market, dataset, resolution, gap, at_key, count FROM tallies");
        while (q.executeStep())
          out.tallies.push_back({edgeOf(q, 0), static_cast<Resolution>(q.getColumn(4).getInt()), static_cast<GapKind>(q.getColumn(5).getInt()), q.getColumn(6).getInt64(),
                                 q.getColumn(7).getInt()});
      }
    } catch (const std::exception & e) {
      say(file_.string() + ": " + e.what());
      return {};
    }
    return out;
  }

  void write(const RecordData & data) override {
    std::lock_guard lock(mutex_);
    if (!db_) return;
    try {
      SQLite::Transaction transaction(*db_);
      db_->exec("DELETE FROM marks");
      db_->exec("DELETE FROM spans");
      db_->exec("DELETE FROM tallies");
      SQLite::Statement mark(*db_, "INSERT INTO marks VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
      for (const Record::Entry & e : data.entries) {
        bindEdge(mark, e.edge);
        mark.bind(5, static_cast<int>(e.resolution));
        mark.bind(6, static_cast<int64_t>(e.mark.answered));
        mark.bind(7, e.mark.has_bars ? 1 : 0);
        mark.bind(8, e.mark.first_key);
        mark.bind(9, e.mark.last_key);
        mark.bind(10, static_cast<int64_t>(e.mark.deficit));
        mark.exec();
        mark.reset();
      }
      SQLite::Statement span(*db_, "INSERT INTO spans VALUES (?, ?, ?, ?, ?, ?, ?)");
      for (const EmptySpan & s : data.spans) {
        bindEdge(span, s.edge);
        span.bind(5, static_cast<int>(s.resolution));
        span.bind(6, s.from_day);
        span.bind(7, s.to_day);
        span.exec();
        span.reset();
      }
      SQLite::Statement tally(*db_, "INSERT INTO tallies VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
      for (const Record::Tally & t : data.tallies) {
        bindEdge(tally, t.edge);
        tally.bind(5, static_cast<int>(t.resolution));
        tally.bind(6, static_cast<int>(t.gap));
        tally.bind(7, t.at_key);
        tally.bind(8, t.count);
        tally.exec();
        tally.reset();
      }
      transaction.commit();
    } catch (const std::exception & e) {
      say(file_.string() + ": " + e.what());
    }
  }

 private:
  static EdgeKey edgeOf(SQLite::Statement & q, int at) {
    const auto id = [&](int i) { return static_cast<uint64_t>(q.getColumn(at + i).getInt64()); };
    return EdgeKey{InstrumentId{id(0)}, InstrumentId{id(1)}, MarketId{id(2)}, DatasetId{id(3)}};
  }
  static void bindEdge(SQLite::Statement & s, const EdgeKey & e) {
    s.bind(1, static_cast<int64_t>(e.base.value));
    s.bind(2, static_cast<int64_t>(e.quote.value));
    s.bind(3, static_cast<int64_t>(e.market.value));
    s.bind(4, static_cast<int64_t>(e.dataset.value));
  }
  void say(const std::string & text) const {
    if (log_) log_("asked: " + text);
  }
  void open() {
    db_ = std::make_unique<SQLite::Database>(file_.string(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    db_->setBusyTimeout(2000);
    const int version = db_->execAndGet("PRAGMA user_version").getInt();
    db_->exec("PRAGMA journal_mode = WAL");
    db_->exec("PRAGMA synchronous = NORMAL");
    if (version != kRecordVersion) {
      // A cache: another schema is emptied in place.
      SQLite::Transaction transaction(*db_);
      for (const char * table : {"marks", "spans", "tallies"}) db_->exec(std::string("DROP TABLE IF EXISTS ") + table);
      db_->exec("PRAGMA user_version = " + std::to_string(kRecordVersion));
      transaction.commit();
    }
    const std::string edge = "base INTEGER NOT NULL, quote INTEGER NOT NULL, market INTEGER NOT NULL, dataset INTEGER NOT NULL, resolution INTEGER NOT NULL, ";
    db_->exec("CREATE TABLE IF NOT EXISTS marks (" + edge + "answered INTEGER NOT NULL, has_bars INTEGER NOT NULL, first_key INTEGER NOT NULL, last_key INTEGER NOT NULL, deficit INTEGER NOT NULL)");
    db_->exec("CREATE TABLE IF NOT EXISTS spans (" + edge + "from_day INTEGER NOT NULL, to_day INTEGER NOT NULL)");
    db_->exec("CREATE TABLE IF NOT EXISTS tallies (" + edge + "gap INTEGER NOT NULL, at_key INTEGER NOT NULL, count INTEGER NOT NULL)");
  }

  std::filesystem::path file_;
  std::function<void(const std::string &)> log_;
  std::mutex mutex_;
  std::unique_ptr<SQLite::Database> db_;
};

}  // namespace

std::shared_ptr<RecordStore> makeMemoryRecordStore() { return std::make_shared<MemoryRecordStore>(); }

std::shared_ptr<RecordStore> openSqliteRecordStore(const std::filesystem::path & file, std::function<void(const std::string &)> log) {
  return std::make_shared<SqliteRecordStore>(file, std::move(log));
}

}  // namespace load

#pragma once

#include <string>
#include <string_view>
#include <vector>

// A parser of server-sent events (the text/event-stream format, WHATWG HTML "Server-sent events"), knowing nothing of any provider. It is fed the
// bytes as they arrive, in any pieces, and gives back what they completed, in order: an event is a block of lines ended by a blank line, and a
// comment is a line that starts with a colon (a server's keep-alive).
//
// What it does, as the specification says:
//   - a line ends with CRLF, LF or CR, and a CR at the end of one piece and the LF at the start of the next are one ending;
//   - `id`, `event` and `data` are the fields it keeps (`data` lines are joined with a newline), `retry` and any other field are read and dropped;
//     one space after the colon is not part of the value, and a line with no colon is a field with an empty value;
//   - an event with no `data` line is not an event (a block of only `id:` or `event:` is dropped, as the specification says);
//   - an event with no `event` field has the type "message";
//   - a byte order mark at the very start is skipped.
// An event is given when its blank line has come, not before: the last event of a stream that ends without one was not finished and is not given
// (`finish()` says so). A line longer than `kMaxLine` ends the parse for good (`failed()`): nothing a provider sends is that long.
namespace sse {

struct Event {
  std::string id;    // the last `id` of the block, empty if none
  std::string type;  // the `event` field, "message" if the block has none
  std::string data;  // the `data` lines joined by "\n", without the last newline
};

struct Item {
  enum class Kind { Event, Comment } kind = Kind::Event;
  Event event;          // Kind::Event
  std::string comment;  // Kind::Comment: the text after the colon, without one leading space
};

class Parser {
 public:
  static constexpr size_t kMaxLine = 1 << 20;

  // What these bytes completed.
  std::vector<Item> feed(std::string_view bytes);
  // The stream has ended: true if it ended in the middle of a line or of an event (what was held is dropped), false if it ended cleanly.
  bool finish();
  // A line was too long: the parser takes nothing more.
  bool failed() const { return failed_; }

 private:
  void line(std::vector<Item> & out);

  std::string line_;           // the line so far
  std::string id_, type_, data_;
  bool has_data_ = false;      // a `data` line has been seen in this block
  bool block_started_ = false; // any field line has been seen in this block
  bool skip_lf_ = false;       // the last piece ended with a CR: an LF now is part of it
  bool started_ = false;       // some bytes have been fed (the byte order mark is looked for in the first)
  bool failed_ = false;
};

}  // namespace sse

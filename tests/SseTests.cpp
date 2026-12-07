#include "TestFramework.h"

#include "FakeHttp.h"
#include "source/Sse.h"

#include <fstream>
#include <sstream>

// The server-sent-events parser (source/Sse.h): any pieces, several events in one read, comments, CRLF, an event that is never finished.
namespace {

using sse::Item;

std::vector<Item> all(const std::string & text) {
  sse::Parser p;
  return p.feed(text);
}

// The same text fed in pieces of `n` bytes.
std::vector<Item> inPieces(const std::string & text, size_t n) {
  sse::Parser p;
  std::vector<Item> out;
  for (size_t i = 0; i < text.size(); i += n) {
    auto items = p.feed(std::string_view(text).substr(i, n));
    out.insert(out.end(), std::make_move_iterator(items.begin()), std::make_move_iterator(items.end()));
  }
  return out;
}

bool same(const std::vector<Item> & a, const std::vector<Item> & b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); i++)
    if (a[i].kind != b[i].kind || a[i].event.id != b[i].event.id || a[i].event.type != b[i].event.type || a[i].event.data != b[i].event.data ||
        a[i].comment != b[i].comment)
      return false;
  return true;
}

std::string recording(const std::string & name) {
  std::ifstream in(std::string(STOCKS_FIXTURES_DIR) + "/nordnet/" + name);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

}  // namespace

TEST(sse_an_event_is_its_id_type_and_data_ended_by_a_blank_line) {
  const auto items = all("id:1\nevent:price\ndata:{\"last\":1.5}\n\n");
  CHECK(items.size() == 1 && items[0].kind == Item::Kind::Event);
  CHECK(items[0].event.id == "1" && items[0].event.type == "price" && items[0].event.data == "{\"last\":1.5}");
}

TEST(sse_an_event_is_not_given_before_its_blank_line) {
  sse::Parser p;
  CHECK(p.feed("id:1\nevent:price\ndata:x\n").empty());
  const auto items = p.feed("\n");
  CHECK(items.size() == 1 && items[0].event.data == "x");
}

TEST(sse_several_events_in_one_read_come_in_order) {
  const auto items = all("id:1\nevent:price\ndata:a\n\nid:2\nevent:heartbeat\ndata:b\n\nid:3\ndata:c\n\n");
  CHECK(items.size() == 3);
  CHECK(items[0].event.data == "a" && items[1].event.type == "heartbeat" && items[1].event.id == "2");
  CHECK(items[2].event.type == "message" && items[2].event.data == "c");  // no event field: the default type
}

TEST(sse_pieces_of_any_size_give_the_same_events_as_one_read) {
  const std::string text = recording("stream-de-index.txt");
  CHECK(!text.empty());
  const auto whole = all(text);
  CHECK(whole.size() == 9);
  for (size_t n : {size_t(1), size_t(2), size_t(3), size_t(7), size_t(37), size_t(100), size_t(1000)}) CHECK(same(whole, inPieces(text, n)));
  size_t prices = 0, heartbeats = 0;
  for (const Item & i : whole) {
    prices += i.event.type == "price";
    heartbeats += i.event.type == "heartbeat";
  }
  CHECK(prices == 7 && heartbeats == 2);
}

TEST(sse_a_piece_may_end_in_the_middle_of_a_line_a_field_name_or_the_blank_line) {
  sse::Parser p;
  CHECK(p.feed("id:1\neve").empty());
  CHECK(p.feed("nt:pr").empty());
  CHECK(p.feed("ice\nda").empty());
  CHECK(p.feed("ta:12").empty());
  CHECK(p.feed("3\n").empty());
  const auto items = p.feed("\n");
  CHECK(items.size() == 1 && items[0].event.type == "price" && items[0].event.data == "123");
}

TEST(sse_comments_are_given_and_are_no_part_of_an_event) {
  const auto items = all(": keep-alive\nid:1\n: in the middle\ndata:x\n\n:\n");
  CHECK(items.size() == 4);
  CHECK(items[0].kind == Item::Kind::Comment && items[0].comment == "keep-alive");
  CHECK(items[1].kind == Item::Kind::Comment && items[1].comment == "in the middle");
  CHECK(items[2].kind == Item::Kind::Event && items[2].event.data == "x" && items[2].event.id == "1");  // the comment did not end the block
  CHECK(items[3].kind == Item::Kind::Comment && items[3].comment.empty());  // a bare colon is a comment of nothing
}

TEST(sse_a_comment_is_given_alone_too) {
  const auto items = all(":ping\n");
  CHECK(items.size() == 1 && items[0].kind == Item::Kind::Comment && items[0].comment == "ping");
}

TEST(sse_the_last_event_without_its_blank_line_is_not_given_and_finish_says_so) {
  sse::Parser p;
  const auto items = p.feed("id:1\ndata:one\n\nid:2\nevent:price\ndata:two\n");
  CHECK(items.size() == 1 && items[0].event.data == "one");
  CHECK(p.finish());   // it ended in the middle of an event
  CHECK(!p.finish());  // and what was held is gone
  sse::Parser clean;
  clean.feed("id:1\ndata:one\n\n");
  CHECK(!clean.finish());
  sse::Parser line;
  line.feed("id:1\ndata:one\n\ndata:tw");  // the middle of a line
  CHECK(line.finish());
}

TEST(sse_crlf_lf_and_cr_all_end_a_line) {
  for (const char * eol : {"\r\n", "\n", "\r"}) {
    const std::string e = eol;
    const auto items = all("id:1" + e + "event:price" + e + "data:x" + e + e + "data:y" + e + e);
    CHECK(items.size() == 2 && items[0].event.type == "price" && items[0].event.data == "x" && items[1].event.data == "y");
  }
}

TEST(sse_a_crlf_split_between_two_reads_is_one_line_end) {
  sse::Parser p;
  CHECK(p.feed("data:x\r").empty());
  CHECK(p.feed("\ndata:y\r\n\r").size() == 1);  // the LF is the end of the first line, and the lone CR at the end is the blank line
  CHECK(p.feed("\n").empty());                  // that LF belongs to the CR: it is no second blank line
  const auto items = all("data:x\r\ndata:y\r\n\r\n");
  CHECK(items.size() == 1 && items[0].event.data == "x\ny");
}

TEST(sse_a_stream_with_crlf_in_pieces_gives_the_events_of_the_lf_stream) {
  std::string text = recording("stream-de-index.txt"), crlf;
  for (char c : text) {
    if (c == '\n') crlf += '\r';
    crlf += c;
  }
  const auto lf = all(text);
  for (size_t n : {size_t(1), size_t(5), size_t(64)}) CHECK(same(lf, inPieces(crlf, n)));
}

TEST(sse_data_lines_are_joined_by_a_newline_and_one_space_after_the_colon_is_dropped) {
  const auto items = all("data: one\ndata:  two\ndata\ndata:last\n\n");
  CHECK(items.size() == 1 && items[0].event.data == "one\n two\n\nlast");
}

TEST(sse_a_block_with_no_data_is_no_event_and_retry_and_unknown_fields_are_dropped) {
  const auto items = all("id:7\nevent:price\n\nretry:3000\nfoo:bar\ndata:x\n\n");
  CHECK(items.size() == 1 && items[0].event.data == "x" && items[0].event.id.empty() && items[0].event.type == "message");  // the first block's fields are not the second's
}

TEST(sse_a_byte_order_mark_at_the_start_is_skipped) {
  const auto items = all("\xEF\xBB\xBF" "data:x\n\n");
  CHECK(items.size() == 1 && items[0].event.data == "x");
}

TEST(sse_a_line_that_is_too_long_ends_the_parse) {
  sse::Parser p;
  const std::string long_line(sse::Parser::kMaxLine + 10, 'x');
  CHECK(p.feed("data:" + long_line).empty());
  CHECK(p.failed());
  CHECK(p.feed("data:x\n\n").empty());  // nothing more is taken
}

TEST(a_plain_http_streams_its_answer_as_one_chunk_after_telling_the_status) {
  FakeHttp http;
  http.answer = [](const std::string &) { return ok("data:x\n\n"); };
  int status = 0;
  std::string got;
  const HttpResult r = http.stream("u", {}, [&](int s) { status = s; }, [&](std::string_view c) {
    got += c;
    return true;
  });
  CHECK(status == 200 && got == "data:x\n\n" && r.status == 200 && r.body.empty());
  http.answer = [](const std::string &) { return failed(403); };
  got.clear();
  http.stream("u", {}, [&](int s) { status = s; }, [&](std::string_view c) {
    got += c;
    return true;
  });
  CHECK(status == 403 && got.empty());  // an error's body is not the stream
}

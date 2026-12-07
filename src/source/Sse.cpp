#include "source/Sse.h"

namespace sse {

std::vector<Item> Parser::feed(std::string_view bytes) {
  std::vector<Item> out;
  if (failed_) return out;
  if (!started_ && !bytes.empty()) {
    started_ = true;
    if (bytes.substr(0, 3) == "\xEF\xBB\xBF") bytes.remove_prefix(3);
  }
  size_t i = 0;
  while (i < bytes.size()) {
    if (skip_lf_) {
      skip_lf_ = false;
      if (bytes[i] == '\n') {
        i++;
        continue;
      }
    }
    const size_t end = bytes.find_first_of("\r\n", i);
    if (end == std::string_view::npos) {
      line_.append(bytes.substr(i));
      if (line_.size() > kMaxLine) {
        failed_ = true;
        line_.clear();
      }
      break;
    }
    line_.append(bytes.substr(i, end - i));
    if (bytes[end] == '\r') skip_lf_ = true;
    i = end + 1;
    if (line_.size() > kMaxLine) {
      failed_ = true;
      line_.clear();
      break;
    }
    line(out);
    line_.clear();
  }
  return out;
}

void Parser::line(std::vector<Item> & out) {
  if (line_.empty()) {  // the blank line: the block is an event if it has data
    if (has_data_) {
      Item item;
      item.event.id = std::move(id_);
      item.event.type = type_.empty() ? "message" : std::move(type_);
      item.event.data = std::move(data_);
      if (!item.event.data.empty()) item.event.data.pop_back();  // the newline each data line added
      out.push_back(std::move(item));
    }
    id_.clear();
    type_.clear();
    data_.clear();
    has_data_ = false;
    block_started_ = false;
    return;
  }
  if (line_[0] == ':') {
    Item item;
    item.kind = Item::Kind::Comment;
    item.comment = line_.substr(line_.size() > 1 && line_[1] == ' ' ? 2 : 1);
    out.push_back(std::move(item));
    return;
  }
  const size_t colon = line_.find(':');
  const std::string name = line_.substr(0, colon);
  std::string value = colon == std::string::npos ? std::string() : line_.substr(colon + (colon + 1 < line_.size() && line_[colon + 1] == ' ' ? 2 : 1));
  block_started_ = true;
  if (name == "data") {
    data_ += value;
    data_ += '\n';
    has_data_ = true;
  } else if (name == "event") {
    type_ = std::move(value);
  } else if (name == "id") {
    if (value.find('\0') == std::string::npos) id_ = std::move(value);
  }
  // `retry` and anything else: read, and of no use here.
}

bool Parser::finish() {
  const bool unfinished = !line_.empty() || block_started_ || has_data_;
  line_.clear();
  id_.clear();
  type_.clear();
  data_.clear();
  has_data_ = false;
  block_started_ = false;
  skip_lf_ = false;
  return unfinished;
}

}  // namespace sse

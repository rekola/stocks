#include "source/NordnetBooks.h"

#include <algorithm>

namespace nordnet {

std::string listNameOfUrl(const std::string & url) {
  const size_t query = url.find('?');
  const std::string path = url.substr(0, query);
  const size_t slash = path.rfind('/');
  return slash == std::string::npos ? std::string() : path.substr(slash + 1);
}

void Books::setList(const std::string & list, const std::vector<Member> & members) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<EdgeKey> edges;
  for (const Member & m : members) {
    edges_[m.orderBook] = m.edge;
    if (std::find(edges.begin(), edges.end(), m.edge) == edges.end()) edges.push_back(m.edge);
  }
  lists_[list] = std::move(edges);
}

std::optional<EdgeKey> Books::find(const std::string & orderBook) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = edges_.find(orderBook);
  return it == edges_.end() ? std::nullopt : std::optional<EdgeKey>(it->second);
}

std::vector<EdgeKey> Books::edgesOf(const std::string & list) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = lists_.find(list);
  return it == lists_.end() ? std::vector<EdgeKey>() : it->second;
}

bool Books::onAnyList(const EdgeKey & edge) const {
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto & [name, edges] : lists_)
    if (std::find(edges.begin(), edges.end(), edge) != edges.end()) return true;
  return false;
}

}  // namespace nordnet

#pragma once

#include "model/Types.h"

#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// Which order books discovery found on which of Nordnet's indicator lists, and the edge each was written to: what the stream of the lists needs to
// turn a message ("this order book now costs ...") into a write ("this edge"), and to say which edges a channel carries.
//
// The names of the lists are declared HERE, once, as Nordnet names them: the last part of the URL of the screening list that discovery reads
// (`.../instrument-screening/v1/indicator/web/list/DE_INDEX`) is also the last part of the URL of its stream (`.../streaming/sse/list/DE_INDEX`),
// and it is the name of the stream's channel. Every name here is a list discovery reads (NordnetSource::defaultLists, checked by a test), since a
// message can only be written for an order book that discovery found.
//
// The discovery thread writes it, the stream's threads read it: it is locked inside.
namespace nordnet {

// Indices and commodities, then the currency pairs; the global list and each of the five countries' own.
inline constexpr const char * kListChannels[] = {"WORLDMAP",   "COMMODITIES",     "FI_INDEX",    "SE_INDEX",    "NO_INDEX",    "DK_INDEX",   "DE_INDEX",
                                                 "CURRENCY_GLOBAL", "FI_CURRENCY", "SE_CURRENCY", "NO_CURRENCY", "DK_CURRENCY", "DE_CURRENCY"};

// The name of the list a screening or stream URL is of: its last path segment, without a query ("" for none).
std::string listNameOfUrl(const std::string & url);

class Books {
 public:
  // A list as discovery just read it: each order book on it and the edge it is written to (a book that was written to no edge, for it had no price or
  // no instrument, is not given). It replaces what was known of the list.
  struct Member {
    std::string orderBook;
    EdgeKey edge;
  };
  void setList(const std::string & list, const std::vector<Member> & members);

  // The edge an order book was written to, whichever list it was found on (a book can be on several: a currency pair on four lists, an index on the world
  // map and its country's).
  std::optional<EdgeKey> find(const std::string & orderBook) const;
  // The edges a list holds, as far as discovery has found them (none before it has read the list).
  std::vector<EdgeKey> edgesOf(const std::string & list) const;
  // Whether some list holds the edge: an edge that is not on any is one only a poll, or a stream of its own, can bring.
  bool onAnyList(const EdgeKey &) const;

 private:
  mutable std::mutex mutex_;
  std::unordered_map<std::string, EdgeKey> edges_;                   // by order book
  std::unordered_map<std::string, std::vector<EdgeKey>> lists_;      // by list name
};

}  // namespace nordnet

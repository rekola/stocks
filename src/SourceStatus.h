#pragma once

#include "source/SourceRunner.h"

#include <cstdint>
#include <string>
#include <vector>

// The data source adapters and whether each is working, as the Markdown of a dialog (cellui's tiny subset), one paragraph an adapter.
//   working   its last load came back without an error and it has said nothing since
//   trouble   its last load threw (the error is shown), or it said something after its last good load (the message is shown)
//   waiting   it has not finished a load yet
// `now` is UTC seconds, for "12 s ago".
std::string sourceStatusMarkdown(const std::vector<SourceRunner::Status> & statuses, int64_t now);
// The same state as one word: "working", "trouble" or "waiting".
const char * sourceState(const SourceRunner::Status & status);

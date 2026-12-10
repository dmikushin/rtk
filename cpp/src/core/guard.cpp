// Never-worse output guard: RTK never emits more tokens than the raw command.
//
// Two callers are allowed past it. `rtk diff` prints a one-line message for a
// difference `str::lines()` cannot render — CRLF against LF, or a missing
// final newline — where the raw fallback is two blobs that look identical and
// answer the question worse at any size. The exception is bounded by the case
// rather than by a token count: it fires only when the bytes differ and the
// line vectors do not, so the message never competes with a change list. A
// fixed allowance above raw was tried and could not be met by construction:
// the shortest form of the message is ~20 tokens and a one-line pair is ~2, so
// the ceiling sat under the message's own floor and dropped it on 90% of
// one-line pairs.
//
// The other is a clean run of a command whose output format rtk injected
// (`runner::RunOptions::clean_outputs`): ruff's `[]` answers a question the
// user never asked, so the filter's summary is shown although it is longer.
//
// `rtk json --keys-only` bypasses the guard outright rather than being allowed
// past it. It asks for the structure *without* the values, so a raw fallback
// prints exactly what the flag exists to hide. Raw JSON is not a rendering of
// the schema, so there is no pair to compare: the schema is the answer, and in
// compact form it is also smaller than the input in practice.

#include "core/guard.hpp"

// `use crate::core::tracking::estimate_tokens;` — that is tracking's re-export
// of the `rtk-text` function (`using rtk::text::estimate_tokens;` in
// core/tracking.hpp), so the entity is the same one; including the defining
// header reaches it without pulling in the database layer tracking.hpp declares.
#include "text/lib.hpp"

#include <string_view>

namespace rtk::core::guard {

/// Returns `filtered`, or `raw` when `filtered` would emit more tokens.
std::string_view never_worse(std::string_view raw, std::string_view filtered) {
  if (rtk::text::estimate_tokens(filtered) > rtk::text::estimate_tokens(raw)) {
    return raw;
  } else {
    return filtered;
  }
}

}  // namespace rtk::core::guard

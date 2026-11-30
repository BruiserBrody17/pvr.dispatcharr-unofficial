#pragma once

#include "CurlCallbacks.h"

#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <string>

namespace dispatcharr
{

// Parses an API response body without ever throwing. Found by the 2026-10-04 second hardening
// sweep, proven against the vendored nlohmann: json::parse() throws json::out_of_range (not
// json::parse_error) for an integer literal of about 1.8e308 or more, and Request() caught only
// parse_error, so a response carrying one (Python's json.dumps(10**400) emits it, and a recording's
// custom_properties is a JSON field a DVR-manage account can store anything in) escaped every caller
// and, on the recording-refresh thread, ended in std::terminate for every Kodi client of the server on
// each start while that row existed. std::bad_alloc on a body too big for a constrained address space
// takes the same path, so any std::exception is a failed parse here, not just the JSON library's own.
//
// Also bounded, since 2026-11-30 (docs/CLOSED_ITEMS.md, "A deeply nested core-settings or current-user answer overflows
// the stack again", and "The response size caps bound the bytes read, not the memory the parse builds"):
//  - a container opened more than `maxDepth` levels deep is left out with everything in it (an object's key with it),
//    and `droppedTooDeepOut` says so. nlohmann parses and destroys any depth without recursing, but its copy
//    constructor and dump() recurse once per level, so a deep value overflowed a 1 MiB thread stack wherever one was
//    copied; leaving out only the deep part keeps one hostile recording from emptying the whole list. A caller that
//    writes a value it read back to the server must refuse when anything was left out, or it would delete that part.
//  - more than `maxValues` values (keys and containers included) fails the parse: see kMaxJsonResponseValues.
// Built with a SAX handler, not nlohmann's parser callback: that callback's parser rescans the whole parent container
// each time an object closes, which made 1 MiB of `[{},{},...]` take 152 s.
constexpr std::size_t kMaxJsonNestingDepth = 64;
bool ParseJsonResponseBody(const std::string& body, nlohmann::json& out, std::string& error,
                           bool* droppedTooDeepOut = nullptr, std::size_t maxDepth = kMaxJsonNestingDepth,
                           std::size_t maxValues = kMaxJsonResponseValues);

// json::parse(text, nullptr, false) and json::dump(), compiled once here rather than in each module that reads or
// writes one small document: each call instantiates nlohmann's whole parser or serializer in its own translation unit
// (about 7 CPU-seconds of a clean unit-test build across the five that did). The parse is the non-throwing one: a
// malformed text, or a number too large for a double, comes back discarded (`is_discarded()`).
nlohmann::json ParseJsonOrDiscarded(const std::string& text);
std::string DumpJson(const nlohmann::json& value);

// A server's error response body made fit to go into an error string: control characters (which
// include the ESC of a terminal escape sequence and the NULs and newlines of a multi-line page)
// become spaces and the length is cut to `maxBytes` on a UTF-8 code-point boundary, with a note of
// how much was dropped. A non-2xx body went into the error text verbatim, and those strings reach
// kodi.log, which users paste into public issues: a proxy's HTML error page, or a Django debug 500
// page (which lists the request headers, Authorization included), could be up to the 128 MiB response
// ceiling (found by the 2026-10-04 eighth hardening sweep).
std::string SanitizeServerErrorBody(const std::string& body, std::size_t maxBytes = 512);

} // namespace dispatcharr

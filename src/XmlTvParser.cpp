#include "XmlTvParser.h"

#include "TimeUtil.h"

#include <pugixml.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace dispatcharr
{

namespace
{

// Parses a run of decimal digits starting at `start`, advancing `end` past
// them and writing the parsed value to `out`. Returns false (leaving `out`
// untouched) when there are no digits at `start` at all, or when the run
// doesn't fit in an int (std::stoi throws std::out_of_range rather than
// clamping -- confirmed, see ParseEpisodeNum's own comment on this same
// point) -- either way, the caller treats it as "not a form this
// recognizes" rather than guessing. Shared by ParseOnscreenEpisodeNum's
// two digit runs below.
bool ParseDigitsAt(const std::string& s, size_t start, size_t& end, int& out)
{
  end = start;
  while (end < s.size() && std::isdigit(static_cast<unsigned char>(s[end])))
    ++end;
  if (end == start)
    return false;
  try
  {
    out = std::stoi(s.substr(start, end - start));
    return true;
  }
  catch (const std::exception&)
  {
    return false;
  }
}

} // namespace

std::string NormalizeXmlTvDateToW3C(const std::string& dateStr)
{
  // Bare year-only, or already hyphenated -- see this function's own
  // header comment for why both are left as-is.
  if (dateStr.size() <= 4 || dateStr[4] == '-')
    return dateStr;

  const size_t digits = static_cast<size_t>(
      std::find_if(dateStr.begin(), dateStr.end(), [](unsigned char c) { return !std::isdigit(c); }) - dateStr.begin());
  if (digits == 6 && dateStr.size() == 6)
    return dateStr.substr(0, 4) + "-" + dateStr.substr(4, 2);
  // Any longer prefix of YYYYMMDDhhmmss, alone or followed by a space and an offset: the date is its first 8 digits.
  // Dispatcharr's export after 0.34.1 writes stored "YYYY-MM-DD hh:mm:ss" values as 14 digits, which passed through
  // unchanged and Kodi read month and day from the wrong characters (AHD-3, docs/CLOSED_ITEMS.md).
  const bool prefixEnds = digits == dateStr.size() || dateStr[digits] == ' ';
  if (digits >= 8 && digits <= 14 && prefixEnds)
    return dateStr.substr(0, 4) + "-" + dateStr.substr(4, 2) + "-" + dateStr.substr(6, 2);
  return dateStr;
}

void ParseEpisodeNum(const std::string& value, int& season, int& episode)
{
  season = -1;
  episode = -1;

  std::stringstream ss(value);
  std::string field;
  int index = 0;
  while (std::getline(ss, field, '.') && index < 2)
  {
    // Per-field "N/total" form (this field's own position out of a
    // known total, e.g. "3/10" meaning the 4th of 10, 0-indexed) --
    // drop everything from the first '/' onward within THIS field
    // only. Fix for a real, confirmed bug (found via a project-wide
    // review): the previous version dropped everything after the
    // FIRST '/' in the WHOLE value up front, assuming a '/' could only
    // ever appear on the trailing part-number field -- but per the
    // XMLTV DTD, the season and episode fields can each independently
    // carry their own "/total" too. "1/3.4/10." (season 1 of 3,
    // episode 4 of 10) lost its episode entirely under the old logic:
    // truncated to just "1" at the very first slash, before the "."
    // split even ran.
    size_t slashPos = field.find('/');
    if (slashPos != std::string::npos)
      field = field.substr(0, slashPos);

    if (!field.empty())
    {
      try
      {
        int parsed = std::stoi(field);
        // Corrected 2026-09-27, a 51st-pass audit, fixing a real,
        // confirmed factual error in this comment's own original wording,
        // found via a project-wide review, confirmed by direct
        // compilation (g++ -std=c++17): std::stoi does NOT clamp an
        // overlong digit string to INT_MAX -- it throws std::out_of_range
        // for any value outside int's range (confirmed:
        // "99999999999999999999" and "2147483648" both throw;
        // "2147483647" itself parses to INT_MAX cleanly), so an overlong
        // string is already caught by the catch block below, not reaching
        // this check at all. The only way parsed == INT_MAX is reachable
        // is a field std::stoi actually parses to exactly that value (the
        // literal "2147483647" itself, but also e.g. a leading-zero-padded
        // or leading-"+"-signed variant of it, or one with trailing
        // non-digit garbage stoi simply stops at -- a 52nd-pass audit
        // precision correction) -- still
        // be signed-integer overflow (undefined behavior in C++) for that
        // exact value, found via a project-wide UB review, not reproduced
        // live. No real season/episode number is ever legitimately this
        // large, so treat it the same as any other unparseable value:
        // leave as unknown rather than risk the overflow.
        //
        // Below -1 is just as unparseable ("-3", which stoi accepts, reached Kodi as season -2; found by the
        // 2026-10-18 read-only audit). -1 itself stays: Dispatcharr's own export writes it for season 0 (see the
        // specials test in ../tests/test_xmltv_parser.cpp).
        if (parsed >= -1 && parsed < std::numeric_limits<int>::max())
        {
          if (index == 0)
            season = parsed + 1; // xmltv_ns is 0-indexed
          else
            episode = parsed + 1;
        }
      }
      catch (const std::exception&)
      {
        // leave as unknown
      }
    }
    ++index;
  }
}

void ParseOnscreenEpisodeNum(const std::string& value, int& season, int& episode)
{
  season = -1;
  episode = -1;

  size_t begin = value.find_first_not_of(" \t\r\n");
  if (begin == std::string::npos)
    return;
  size_t last = value.find_last_not_of(" \t\r\n");
  std::string trimmed = value.substr(begin, last - begin + 1);

  size_t pos = 0;
  int parsedSeason = -1;
  if (trimmed[0] == 'S' || trimmed[0] == 's')
  {
    size_t digitsEnd = 0;
    if (!ParseDigitsAt(trimmed, 1, digitsEnd, parsedSeason))
      return; // "S" with nothing (parseable) after it -- not a recognized form
    pos = digitsEnd;
  }

  if (pos >= trimmed.size() || (trimmed[pos] != 'E' && trimmed[pos] != 'e'))
    return; // no episode marker at this position -- not a recognized form

  size_t episodeDigitsEnd = 0;
  int parsedEpisode = -1;
  if (!ParseDigitsAt(trimmed, pos + 1, episodeDigitsEnd, parsedEpisode) || episodeDigitsEnd != trimmed.size())
    return; // no digits after "E", or trailing garbage after them -- don't guess

  season = parsedSeason;
  episode = parsedEpisode;
}

time_t ParseXmlTvTime(const std::string& timeStr)
{
  if (timeStr.size() < 14)
    return 0;

  tm tmVal{};
  try
  {
    tmVal.tm_year = std::stoi(timeStr.substr(0, 4)) - 1900;
    tmVal.tm_mon = std::stoi(timeStr.substr(4, 2)) - 1;
    tmVal.tm_mday = std::stoi(timeStr.substr(6, 2));
    tmVal.tm_hour = std::stoi(timeStr.substr(8, 2));
    tmVal.tm_min = std::stoi(timeStr.substr(10, 2));
    tmVal.tm_sec = std::stoi(timeStr.substr(12, 2));
  }
  catch (const std::exception&)
  {
    return 0;
  }

  time_t utcTime = 0;
  if (!ValidatedUtcFromCivilFields(tmVal, utcTime))
    return 0;

  // The offset follows the 14 digits, after any spaces: XMLTV allows it directly attached too
  // ("20370828230612+0530"), which reading only after a space treated as UTC.
  size_t offsetPos = 14;
  while (offsetPos < timeStr.size() && timeStr[offsetPos] == ' ')
    ++offsetPos;
  int offsetSeconds = 0;
  if (ParseUtcOffsetSeconds(timeStr, offsetPos, offsetSeconds))
    utcTime -= offsetSeconds;
  return utcTime;
}

namespace
{

// Appends a name to a comma-joined credits string (EPG_STRING_TOKEN_SEPARATOR),
// skipping empty names.
void AppendCredit(std::string& joined, const std::string& name)
{
  if (name.empty())
    return;
  if (!joined.empty())
    joined += ",";
  joined += name;
}

} // namespace

bool XmlTvParser::Parse(const std::string& xmlContent, std::unordered_map<std::string, std::vector<EpgEntry>>& out,
                        std::string& error, std::size_t maxProgrammes)
{
  std::string copy(xmlContent);
  return Parse(std::move(copy), out, error, maxProgrammes);
}

bool XmlTvParser::Parse(std::string&& xmlContent, std::unordered_map<std::string, std::vector<EpgEntry>>& out,
                        std::string& error, std::size_t maxProgrammes)
{
  pugi::xml_document doc;
  // The document's strings point into xmlContent, which outlives doc: both end with this call.
  pugi::xml_parse_result result = doc.load_buffer_inplace(xmlContent.data(), xmlContent.size());
  if (!result)
  {
    error = std::string("Failed to parse XMLTV document: ") + result.description();
    return false;
  }

  pugi::xml_node tv = doc.child("tv");
  if (!tv)
  {
    error = "XMLTV document has no <tv> root element";
    return false;
  }

  out.clear();

  // Each channel's vector is reserved to its programme count when its first programme is stored, so the guide does not
  // keep the spare capacity of growth by doubling for its whole lifetime (EnsureEpgLoaded() swaps this map in as it
  // is): 63,104 slots for 45,103 entries in a synthetic guide, and 55 MB less at the peak for 327k entries (2026-11-28
  // refactoring sweep). Counted here, not reserved here, so a channel whose programmes are all skipped gets no key.
  // The views point into xmlContent, which outlives this map. Both the count and the total reserved stop at
  // maxProgrammes, which bounds the parse's memory: a document of unusable programmes must not reserve past it.
  std::unordered_map<std::string_view, std::size_t> programmesPerChannel;
  std::size_t counted = 0;
  for (pugi::xml_node programme : tv.children("programme"))
  {
    std::string_view channel = programme.attribute("channel").as_string();
    if (channel.empty())
      continue;
    if (++counted > maxProgrammes)
      break;
    ++programmesPerChannel[channel];
  }

  // Each programme's node is removed once the loop has moved past it (so on the skip paths too): pugixml frees a page
  // of the DOM when its last node goes, and the guide map then reuses that memory. Kept until the parse returned, the
  // DOM sat beside the whole map at the peak, and glibc could not give its pages back afterwards because the map's
  // allocations lay above them. The texts are in xmlContent, not in the nodes, so programmesPerChannel's keys stay
  // valid.
  std::size_t reserved = 0;
  std::size_t stored = 0;
  pugi::xml_node converted;
  for (pugi::xml_node programme : tv.children("programme"))
  {
    if (converted)
      tv.remove_child(converted);
    converted = programme;

    std::string_view channel = programme.attribute("channel").as_string();
    if (channel.empty())
      continue;

    EpgEntry entry;

    entry.startTime = ParseXmlTvTime(programme.attribute("start").as_string());
    entry.endTime = ParseXmlTvTime(programme.attribute("stop").as_string());
    if (entry.startTime == 0 || entry.endTime == 0)
      continue;
    // A programme that ends at or before it starts has no airtime to show: a feed
    // with a swapped or copied stop (found by the 2026-10-04 hardening sweep to be
    // kept as-is) would hand Kodi a tag of zero or negative length, and the
    // overlap arithmetic that links recordings to guide entries (EpgProgramMatch.h)
    // treats a reversed window as matching nothing.
    if (entry.endTime <= entry.startTime)
      continue;

    entry.title = programme.child("title").text().as_string();
    entry.subtitle = programme.child("sub-title").text().as_string();
    entry.description = programme.child("desc").text().as_string();

    for (pugi::xml_node category : programme.children("category"))
    {
      std::string value = category.text().as_string();
      if (!value.empty())
        entry.categories.push_back(std::move(value));
    }

    // Only an http(s) address, as for a recording's poster_url (RecordingParser.cpp): Dispatcharr passes the XMLTV
    // provider's value through unchanged, and Kodi opens an artwork path through its own file layer, which also serves
    // smb://, nfs://, ftp://, special:// and local paths, so a hostile or compromised guide source chose where the Kodi
    // machine connected just by showing the guide (on Windows an smb:// or UNC path can offer the logged-in user's NTLM
    // credentials; the 2026-11-28 security audit).
    EpgEntryExtras extras;
    extras.iconPath = programme.child("icon").attribute("src").as_string();
    if (extras.iconPath.rfind("http://", 0) != 0 && extras.iconPath.rfind("https://", 0) != 0)
      extras.iconPath.clear();

    pugi::xml_node credits = programme.child("credits");
    if (credits)
    {
      for (pugi::xml_node director : credits.children("director"))
        AppendCredit(extras.director, director.text().as_string());
      for (pugi::xml_node writer : credits.children("writer"))
        AppendCredit(extras.writer, writer.text().as_string());
      for (pugi::xml_node adapter : credits.children("adapter"))
        AppendCredit(extras.writer, adapter.text().as_string());
      // Everyone else visible on screen (as opposed to behind the camera)
      // goes into "cast", matching how most PVR clients bucket xmltv credits.
      for (const char* role : {"actor", "presenter", "guest", "producer", "commentator", "composer", "editor"})
      {
        for (pugi::xml_node person : credits.children(role))
          AppendCredit(extras.cast, person.text().as_string());
      }
    }
    entry.extras.Set(std::move(extras));

    std::string dateStr = programme.child("date").text().as_string();
    if (dateStr.size() >= 4)
    {
      entry.firstAired = NormalizeXmlTvDateToW3C(dateStr);
      try
      {
        entry.year = std::stoi(dateStr.substr(0, 4));
      }
      catch (const std::exception&)
      {
        entry.year = 0;
      }
    }

    entry.isNew = static_cast<bool>(programme.child("new"));
    entry.isPremiere = static_cast<bool>(programme.child("premiere"));
    entry.isLive = static_cast<bool>(programme.child("live"));

    bool matchedXmltvNs = false;
    for (pugi::xml_node episodeNum : programme.children("episode-num"))
    {
      if (std::string(episodeNum.attribute("system").as_string()) == "xmltv_ns")
      {
        ParseEpisodeNum(episodeNum.text().as_string(), entry.seasonNumber, entry.episodeNumber);
        matchedXmltvNs = true;
        break;
      }
    }
    // Fallback for an episode-only programme with no season -- see
    // ParseOnscreenEpisodeNum's own comment in XmlTvParser.h. Only tried
    // when xmltv_ns is absent entirely, matching Dispatcharr's own export
    // behavior (it emits xmltv_ns whenever both season and episode are
    // known, onscreen only as a substitute when season isn't).
    if (!matchedXmltvNs)
    {
      for (pugi::xml_node episodeNum : programme.children("episode-num"))
      {
        if (std::string(episodeNum.attribute("system").as_string()) == "onscreen")
        {
          ParseOnscreenEpisodeNum(episodeNum.text().as_string(), entry.seasonNumber, entry.episodeNumber);
          break;
        }
      }
    }

    if (++stored > maxProgrammes)
    {
      out.clear();
      error = "XMLTV document holds more than " + std::to_string(maxProgrammes) + " programmes";
      return false;
    }
    auto [slot, inserted] = out.try_emplace(std::string(channel));
    if (inserted)
    {
      auto count = programmesPerChannel.find(slot->first);
      if (count != programmesPerChannel.end())
      {
        std::size_t reserve = std::min(count->second, maxProgrammes - reserved);
        slot->second.reserve(reserve);
        reserved += reserve;
      }
    }
    slot->second.push_back(std::move(entry));
  }

  // The count included the channel's skipped programmes (an unusable time), which are rare: give those back.
  for (auto& [channel, programmes] : out)
  {
    if (programmes.capacity() != programmes.size())
      programmes.shrink_to_fit();
  }

  return true;
}

} // namespace dispatcharr

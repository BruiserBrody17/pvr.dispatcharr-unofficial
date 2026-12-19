#pragma once

#include "CurlCallbacks.h"

#include <cstddef>
#include <ctime>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace dispatcharr
{

// The per-programme fields most guides leave empty, kept out of EpgEntry so an entry without them costs one null
// pointer instead of four inline strings (docs/CLOSED_ITEMS.md, "`EpgEntry` is 352 bytes, most of it inline strings few
// programmes use").
struct EpgEntryExtras
{
  std::string iconPath; // xmltv <icon src="..."> -- per-programme
                        // poster/artwork, distinct from the
                        // channel's own logo; http(s) only
  std::string cast;     // joined actor/presenter/guest/producer/commentator/
                        // composer/editor credits, comma-separated
                        // (EPG_STRING_TOKEN_SEPARATOR)
  std::string director; // joined <credits><director>, comma-separated
  std::string writer;   // joined <credits><writer>/<adapter>, comma-separated

  bool IsEmpty() const
  {
    return iconPath.empty() && cast.empty() && director.empty() && writer.empty();
  }
};

// Owns an EpgEntryExtras only when a programme has one; copying copies it, so EpgEntry stays an ordinary value type.
class EpgEntryExtrasHolder
{
public:
  EpgEntryExtrasHolder() = default;
  EpgEntryExtrasHolder(const EpgEntryExtrasHolder& other)
      : m_extras(other.m_extras ? std::make_unique<EpgEntryExtras>(*other.m_extras) : nullptr)
  {
  }
  EpgEntryExtrasHolder(EpgEntryExtrasHolder&&) noexcept = default;
  EpgEntryExtrasHolder& operator=(const EpgEntryExtrasHolder& other)
  {
    if (this != &other)
      m_extras = other.m_extras ? std::make_unique<EpgEntryExtras>(*other.m_extras) : nullptr;
    return *this;
  }
  EpgEntryExtrasHolder& operator=(EpgEntryExtrasHolder&&) noexcept = default;

  // Keeps nothing for an all-empty value, so a programme without any of the four fields allocates nothing.
  void Set(EpgEntryExtras&& extras)
  {
    if (extras.IsEmpty())
      m_extras.reset();
    else
      m_extras = std::make_unique<EpgEntryExtras>(std::move(extras));
  }
  const EpgEntryExtras* Get() const
  {
    return m_extras.get();
  }

private:
  std::unique_ptr<EpgEntryExtras> m_extras;
};

// The programme's channel is the key of the map Parse() fills, not a field here. Members are ordered largest first so
// the struct has no padding inside it; tests/test_xmltv_parser.cpp pins the size.
struct EpgEntry
{
  std::string title;
  std::string subtitle; // xmltv <sub-title> -- episode title, not a plot summary
  std::string description;
  std::string firstAired;              // <date> normalized via NormalizeXmlTvDateToW3C()
                                       // below (YYYY-MM-DD or just YYYY), empty = unknown
  std::vector<std::string> categories; // xmltv <category>, 0+ (can repeat)
  EpgEntryExtrasHolder extras;         // icon and credits; read through the accessors below
  time_t startTime = 0;
  time_t endTime = 0;
  int year = 0;            // parsed from <date>'s leading YYYY; 0 = unknown
  int seasonNumber = -1;   // -1 = unknown; xmltv_ns is 0-indexed, we store as
  int episodeNumber = -1;  // human-readable (1-indexed) once parsed
  bool isNew = false;      // <new/> present
  bool isPremiere = false; // <premiere/> present
  bool isLive = false;     // <live/> present

  const std::string& IconPath() const
  {
    return ExtraOrEmpty(&EpgEntryExtras::iconPath);
  }
  const std::string& Cast() const
  {
    return ExtraOrEmpty(&EpgEntryExtras::cast);
  }
  const std::string& Director() const
  {
    return ExtraOrEmpty(&EpgEntryExtras::director);
  }
  const std::string& Writer() const
  {
    return ExtraOrEmpty(&EpgEntryExtras::writer);
  }

private:
  const std::string& ExtraOrEmpty(std::string EpgEntryExtras::*field) const
  {
    static const std::string kEmpty;
    const EpgEntryExtras* extrasValue = extras.Get();
    return extrasValue ? extrasValue->*field : kEmpty;
  }
};

// Normalizes an XMLTV <date> value into the "YYYY-MM-DD"/"YYYY-MM" shape
// Kodi's own CDateTime::SetFromW3CDate() needs to read a month/day out of
// it. The XMLTV DTD's own <date> format is a plain digit-string prefix of
// "YYYYMMDDhhmmss" -- no
// hyphens at all -- but SetFromW3CDate() only reads month/day when the
// string is at least 10 characters long AND has hyphens at exactly
// positions 4 and 7 ("YYYY-MM-DD"); a raw 8-digit "YYYYMMDD" is only 8
// characters, so it silently defaults month/day to January 1st despite
// carrying a real one -- a real display bug (confirmed against Kodi's
// own XBDateTime.cpp source, not yet reproduced against a live provider
// emitting this fully spec-compliant, unhyphenated form). A bare 4-digit
// "YYYY" (year-only) and an already-hyphenated value are both left
// unchanged -- the former already round-trips correctly through
// SetFromW3CDate() as-is (year known, month/day intentionally default to
// January 1st), matching EpgEntry::firstAired's own documented "YYYY-MM-DD
// or just YYYY" contract. A plain 6-digit ("YYYYMM") value becomes
// "YYYY-MM"; 8 to 14 digits (a prefix of "YYYYMMDDhhmmss"), alone or
// followed by a space and an offset, become "YYYY-MM-DD" from the first 8.
// Anything else (malformed, 7 digits, digits run into other characters) is
// returned unchanged rather than guessed at.
std::string NormalizeXmlTvDateToW3C(const std::string& dateStr);

// Parses an xmltv_ns <episode-num system="xmltv_ns"> value
// ("season.episode.part", each component 0-indexed and optional, e.g.
// "2.4." or ".4." or "2..") into 1-indexed season/episode numbers, -1
// for a component that's absent or unparseable. Each of the three
// dot-separated fields (only the first two are used here) can
// independently carry its own "/total" suffix per the XMLTV DTD (e.g.
// "1/3.4/10." means season 1 of 3, episode 4 of 10) -- stripped per
// field before parsing the leading number, not once up front against
// the whole value (a real, confirmed bug this fixes: doing it once
// against the whole value assumed a '/' could only ever appear on the
// trailing part-number field, silently truncating and losing the
// episode number whenever the season field itself carried its own
// "/total" first).
void ParseEpisodeNum(const std::string& value, int& season, int& episode);

// Parses a plain <episode-num system="onscreen"> value ("as it would
// appear on screen", per the XMLTV DTD -- unlike xmltv_ns's 0-indexed
// dot-separated triple, these are freeform, already-1-indexed human-
// readable numbers) into season/episode, as a fallback for when no
// xmltv_ns entry is present at all. Flagged from a 23rd-pass audit
// (docs/OPEN_ITEMS.md), confirmed against Dispatcharr's own real current
// upstream source: its XMLTV export (apps/output/epg.py) only emits
// xmltv_ns when BOTH season and episode are known -- an episode-only
// programme (no season) is instead exported solely as an onscreen value
// like "E12", which this addon never read at all before this, silently
// losing that episode's own number, its EPG_TAG_FLAG_IS_SERIES flag, and
// (per ShouldIncludeEpisodeDates()) its Year/FirstAired display.
// Recognizes "S<n>E<m>" (season+episode) and a bare "E<m>" (episode
// only, season left -1/unknown) case-insensitively, with leading/
// trailing whitespace ignored; anything else -- a free-text form this
// fallback doesn't recognize, or digits followed by trailing garbage --
// leaves both as -1 rather than guessing at it, the same "don't guess"
// convention ParseEpisodeNum() above already uses. Neither field gets
// xmltv_ns's own +1 adjustment: an onscreen number is already exactly
// what it says.
void ParseOnscreenEpisodeNum(const std::string& value, int& season, int& episode);

// Parses an XMLTV programme start/stop attribute, "YYYYMMDDHHMMSS" optionally
// followed, after any spaces, by a "+HHMM"/"-HHMM" (or "+HH:MM") UTC offset,
// into a UTC time_t (ParseUtcOffsetSeconds(), TimeUtil.h). The offset is applied (a "-0700" time is seven hours later
// in UTC); a malformed or absent offset leaves the time read as UTC. Returns 0 for anything shorter than the 14 digits
// or with a non-numeric field -- the parser skips such a programme. Dispatcharr's own export always writes " +0000",
// but an EPG source relayed through it may not. Exposed (2026-10-03) so the offset handling is tested directly, not
// only through whole documents.
time_t ParseXmlTvTime(const std::string& timeStr);

// Parses a Dispatcharr XMLTV guide document (as returned by
// GET {base}/output/epg) into programme entries keyed by the XMLTV
// <channel id="..."> value. Confirmed against a live instance: Dispatcharr
// uses the channel's number here, NOT its tvg_id (e.g. Channel G
// with channel_number 1 and tvg_id "ChannelG.example" appears in the XMLTV
// as <channel id="1">) -- match on Channel::channelNumber, not tvgId. The
// number is the override-aware effective_channel_number (0.34.1's
// apps/output/epg.py), which ChannelParser prefers too, and it is the
// channel's number only because the request pins
// tvg_id_source=channel_number (BuildXmlTvQuery()).
class XmlTvParser
{
public:
  // Parses in place: pugixml builds its DOM inside xmlContent's own buffer instead of a copy of the whole document,
  // so a guide costs one document's worth of memory less at the peak (about 15% for a large guide). The
  // string's contents are unspecified afterwards. More than `maxProgrammes` programmes fails the parse with `out`
  // empty, as a guide past the byte ceiling does: see kMaxXmlTvProgrammes.
  static bool Parse(std::string&& xmlContent, std::unordered_map<std::string, std::vector<EpgEntry>>& out,
                    std::string& error, std::size_t maxProgrammes = kMaxXmlTvProgrammes);
  // Copies, then parses the copy in place.
  static bool Parse(const std::string& xmlContent, std::unordered_map<std::string, std::vector<EpgEntry>>& out,
                    std::string& error, std::size_t maxProgrammes = kMaxXmlTvProgrammes);
};

} // namespace dispatcharr

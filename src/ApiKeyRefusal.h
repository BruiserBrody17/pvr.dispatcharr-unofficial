#pragma once

#include <chrono>
#include <optional>
#include <string>

namespace dispatcharr
{

// Dispatcharr (0.33.0 and later; read in 0.34.1's apps/accounts/authentication.py and throttling.py) records every
// refused X-API-Key against the client's IP (scope api_key_auth, 10 a minute). Once ten are on record within the
// minute, every request from that IP that carries an X-API-Key answers 429 until the window clears, a valid key
// included, since the limit is checked before the key is looked up; a request with no key, or one turned away by the
// limit, records nothing. A recording read whose key is refused and cannot be replaced (the account deactivated, or its
// password and key changed together) used to send the same key again on every read Kodi retried, about eight a second,
// and so locked out every API-key client behind the same IP, such as other Kodi boxes behind one router, within two
// seconds (docs/CLOSED_ITEMS.md, "A 429 from Dispatcharr's failed-API-key limit ends a recording read, and a refused
// key can trip the limit"). The cooldown is the limit's own window.
constexpr std::chrono::seconds kRefusedApiKeyCooldown{60};
// How often, while a key is withheld, the account's current key is looked up again, so a key regenerated in the web
// interface or an account reactivated is picked up within seconds rather than at the end of the cooldown. The lookup
// goes through the login token (FetchCurrentApiKey()), which the failed-key limit does not count.
constexpr std::chrono::seconds kWithheldApiKeyRecoveryInterval{5};
// The same after a lookup that got no answer (a 503, a timeout): sooner, because a recording read waits for the answer
// (IsLookupUnanswered()), and the viewer with it.
constexpr std::chrono::seconds kFailedApiKeyLookupRetryInterval{1};
// How long after the first failed lookup a refused read still waits for one to be answered: room for two more tries.
// Not the 20 s of an outage, because a login refused as well (a deleted account) fails every lookup for good, and a
// read that waits holds up Stop.
constexpr std::chrono::seconds kUnansweredApiKeyLookupWait{3};

// The one key whose refusal recovery could not get past, and when. Not thread-safe: DispatcharrClient guards it with
// the same mutex as the key itself.
template <typename Clock = std::chrono::steady_clock> class RefusedApiKeyCooldown
{
public:
  // A request that carried `key` was refused (401) and recovery found no other key to try. An empty key (a request
  // sent without one) is not a refusal of anything.
  void NoteRefused(const std::string& key, typename Clock::time_point now)
  {
    if (key.empty())
      return;
    m_key = key;
    m_refusedAt = now;
    m_lastRecoveryAt = now; // the refusal's own recovery attempt counts as the first
    m_lastLookupFailed = false;
    m_lookupUnanswered = false;
    m_firstLookupFailedAt.reset();
  }

  // The same for a request with no recovery of its own (a HEAD): nothing has looked for another key yet, so the next
  // request turned away for want of one may do so at once. Counting this refusal as a lookup held the first real one
  // back 5 s, and Kodi ended the recording at the first read refused meanwhile. Several such requests can be in flight
  // at once, so a refusal of a key already withheld leaves the pace of the lookups alone.
  void NoteRefusedWithoutRecovery(const std::string& key, typename Clock::time_point now)
  {
    if (key.empty())
      return;
    if (KeyToSend(key, now) == key)
    {
      m_lastRecoveryAt.reset();
      m_lastLookupFailed = false;
      m_lookupUnanswered = true;
      m_firstLookupFailedAt.reset();
    }
    m_key = key;
    m_refusedAt = now;
  }

  // The key to put on a request that would carry `key`: `key` itself, or empty (no X-API-Key header at all, which the
  // limit does not count) while that same key is in its cooldown. A different key, a new one recovered or entered by
  // the user, is sent at once. A clock that went backwards (steady_clock cannot) ends the cooldown.
  std::string KeyToSend(const std::string& key, typename Clock::time_point now) const
  {
    if (!key.empty() && key == m_key && now >= m_refusedAt && now - m_refusedAt < kRefusedApiKeyCooldown)
      return std::string();
    return key;
  }

  // The lookup made for `key` got no answer: the next may follow after kFailedApiKeyLookupRetryInterval. Ignored unless
  // `key` is the one withheld.
  void NoteLookupFailed(const std::string& key, typename Clock::time_point now)
  {
    if (KeyToSend(key, now) == key)
      return;
    m_lastRecoveryAt = now;
    m_lastLookupFailed = true;
    m_lookupUnanswered = true;
    if (!m_firstLookupFailedAt)
      m_firstLookupFailedAt = now;
  }

  // The lookup made for `key` was answered. A new key is sent at once whatever this holds, so it matters when the
  // account still reports `key` itself: the refusal then stands.
  void NoteLookupAnswered(const std::string& key)
  {
    if (key != m_key)
      return;
    m_lookupUnanswered = false;
    m_firstLookupFailedAt.reset();
  }

  // Whether `key` is withheld and it is not known yet if the account has another: no lookup made so far, one in flight
  // (on this thread or another) or the last one failed. A read refused meanwhile has to wait and try again, as in a
  // short outage: Kodi ends a recording at the first read that fails. No longer than kUnansweredApiKeyLookupWait after
  // the first failed lookup, though.
  bool IsLookupUnanswered(const std::string& key, typename Clock::time_point now) const
  {
    return m_lookupUnanswered && KeyToSend(key, now) != key &&
           (!m_firstLookupFailedAt || now - *m_firstLookupFailedAt < kUnansweredApiKeyLookupWait);
  }

  // While `key` is withheld: whether to look the account's key up again now, at most once per
  // kWithheldApiKeyRecoveryInterval (kFailedApiKeyLookupRetryInterval after a failed lookup); when it answers yes it
  // records the lookup.
  bool TakeRecoveryTurn(const std::string& key, typename Clock::time_point now)
  {
    if (KeyToSend(key, now) == key)
      return false;
    const auto interval = m_lastLookupFailed ? kFailedApiKeyLookupRetryInterval : kWithheldApiKeyRecoveryInterval;
    if (m_lastRecoveryAt && now >= *m_lastRecoveryAt && now - *m_lastRecoveryAt < interval)
      return false;
    m_lastRecoveryAt = now;
    m_lastLookupFailed = false;
    m_lookupUnanswered = true;
    return true;
  }

private:
  std::string m_key;
  typename Clock::time_point m_refusedAt{};
  // Empty: no lookup since the key was first refused.
  std::optional<typename Clock::time_point> m_lastRecoveryAt;
  bool m_lastLookupFailed = false;
  bool m_lookupUnanswered = false;
  // Empty: no lookup has failed since the key was refused or a lookup was last answered.
  std::optional<typename Clock::time_point> m_firstLookupFailedAt;
};

// Whether a request was turned away because its key was withheld: it went out without a key on behalf of one
// (`sentKey` empty, `heldKey` not), and Dispatcharr refused it. The recording file and HLS views answer a request with
// no credentials 403 (`AllowAny`, then _playable_recording() in 0.34.1's apps/channels/api_views.py), not the 401 a bad
// key gets, so without this check nothing would try for another key until the cooldown ends.
inline bool IsWithheldKeyRefusal(const std::string& sentKey, const std::string& heldKey, long httpCode)
{
  return sentKey.empty() && !heldKey.empty() && (httpCode == 401 || httpCode == 403);
}

// After a 401 to a request made on behalf of `heldKey` (the key the client held when it built the request, whether or
// not it was sent): whether the key recovery's result is worth one more try. Only a key other than `heldKey` is: the
// account's current key coming back unchanged means the server refused the very key it reports, and retrying it was
// one more refusal on the record for nothing.
inline bool ShouldRetryWithRecoveredApiKey(bool recovered, const std::string& heldKey, const std::string& recoveredKey)
{
  return recovered && !recoveredKey.empty() && recoveredKey != heldKey;
}

} // namespace dispatcharr

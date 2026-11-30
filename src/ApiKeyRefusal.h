#pragma once

#include <chrono>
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

  // While `key` is withheld: whether to look the account's key up again now, at most once per
  // kWithheldApiKeyRecoveryInterval; when it answers yes it records the lookup.
  bool TakeRecoveryTurn(const std::string& key, typename Clock::time_point now)
  {
    if (KeyToSend(key, now) == key)
      return false;
    if (now >= m_lastRecoveryAt && now - m_lastRecoveryAt < kWithheldApiKeyRecoveryInterval)
      return false;
    m_lastRecoveryAt = now;
    return true;
  }

private:
  std::string m_key;
  typename Clock::time_point m_refusedAt{};
  typename Clock::time_point m_lastRecoveryAt{};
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

#include "ApiKeyRefusal.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>

using namespace dispatcharr;

namespace
{

// A clock the tests set by hand.
struct FakeClock
{
  using duration = std::chrono::milliseconds;
  using rep = duration::rep;
  using period = duration::period;
  using time_point = std::chrono::time_point<FakeClock>;
  static constexpr bool is_steady = true;
};

FakeClock::time_point At(long long ms)
{
  return FakeClock::time_point(std::chrono::milliseconds(ms));
}

} // namespace

// The 2026-11-28 bug sweep: a refused key that could not be replaced was sent again on every read Kodi retried, about
// eight a second, and ten in a minute lock every API-key client behind the same address out of Dispatcharr.
TEST_CASE("RefusedApiKeyCooldown withholds a refused key for the limit's window", "[ApiKeyRefusal]")
{
  RefusedApiKeyCooldown<FakeClock> cooldown;
  CHECK(cooldown.KeyToSend("K1", At(0)) == "K1");
  cooldown.NoteRefused("K1", At(1000));
  CHECK(cooldown.KeyToSend("K1", At(1000)).empty());
  CHECK(cooldown.KeyToSend("K1", At(1000 + 59999)).empty());
  CHECK(cooldown.KeyToSend("K1", At(1000 + 60000)) == "K1");
  CHECK(kRefusedApiKeyCooldown == std::chrono::seconds(60));
}

TEST_CASE("RefusedApiKeyCooldown sends any other key at once", "[ApiKeyRefusal]")
{
  RefusedApiKeyCooldown<FakeClock> cooldown;
  cooldown.NoteRefused("K1", At(0));
  // A key recovered from the server, or one the user entered.
  CHECK(cooldown.KeyToSend("K2", At(10)) == "K2");
  CHECK(cooldown.KeyToSend("", At(10)).empty());
  // A later refusal of the other key replaces the first: only one key is ever withheld.
  cooldown.NoteRefused("K2", At(20));
  CHECK(cooldown.KeyToSend("K2", At(30)).empty());
  CHECK(cooldown.KeyToSend("K1", At(30)) == "K1");
}

TEST_CASE("RefusedApiKeyCooldown ignores a request sent without a key, and a clock that went back", "[ApiKeyRefusal]")
{
  RefusedApiKeyCooldown<FakeClock> cooldown;
  cooldown.NoteRefused("K1", At(5000));
  // The keyless request a withheld key leaves behind is refused too; that must not restart the cooldown.
  cooldown.NoteRefused("", At(30000));
  // Still withheld in between: without the empty-key guard the keyless refusal replaced the withheld key, which put
  // K1 straight back on the wire (the 2026-12-18 test-effectiveness sweep; the check at the end alone cannot tell).
  CHECK(cooldown.KeyToSend("K1", At(40000)).empty());
  CHECK(cooldown.KeyToSend("K1", At(5000 + 60000)) == "K1");
  cooldown.NoteRefused("K1", At(5000));
  CHECK(cooldown.KeyToSend("K1", At(4999)) == "K1");
}

TEST_CASE("ShouldRetryWithRecoveredApiKey retries only with a key other than the one refused", "[ApiKeyRefusal]")
{
  CHECK(ShouldRetryWithRecoveredApiKey(true, "K1", "K2"));
  // The account's current key is the one that was refused: retrying it was one more refusal on the record.
  CHECK_FALSE(ShouldRetryWithRecoveredApiKey(true, "K1", "K1"));
  CHECK_FALSE(ShouldRetryWithRecoveredApiKey(false, "K1", "K2"));
  CHECK_FALSE(ShouldRetryWithRecoveredApiKey(true, "K1", ""));
  // A client that held no key at all takes whatever recovery found.
  CHECK(ShouldRetryWithRecoveredApiKey(true, "", "K1"));
}

// The review of the cooldown: Dispatcharr answers a request with no credentials 403 on the recording file and HLS
// views, so while a key was withheld nothing looked for another one, and a key regenerated in the web interface (or an
// account reactivated) stayed unusable for the whole minute.
TEST_CASE("RefusedApiKeyCooldown allows a key lookup at most every few seconds while the key is withheld",
          "[ApiKeyRefusal]")
{
  RefusedApiKeyCooldown<FakeClock> cooldown;
  CHECK_FALSE(cooldown.TakeRecoveryTurn("K1", At(0))); // nothing withheld
  cooldown.NoteRefused("K1", At(1000));
  // The refusal's own recovery attempt was the first lookup.
  CHECK_FALSE(cooldown.TakeRecoveryTurn("K1", At(1000 + 4999)));
  CHECK(cooldown.TakeRecoveryTurn("K1", At(1000 + 5000)));
  CHECK_FALSE(cooldown.TakeRecoveryTurn("K1", At(1000 + 5001)));
  CHECK(cooldown.TakeRecoveryTurn("K1", At(1000 + 10000)));
  // Only for the withheld key, and only while it is withheld.
  CHECK_FALSE(cooldown.TakeRecoveryTurn("K2", At(1000 + 20000)));
  CHECK_FALSE(cooldown.TakeRecoveryTurn("", At(1000 + 20000)));
  CHECK_FALSE(cooldown.TakeRecoveryTurn("K1", At(1000 + 60000)));
  CHECK(kWithheldApiKeyRecoveryInterval == std::chrono::seconds(5));
}

TEST_CASE("IsWithheldKeyRefusal is a refused request that went out without the key it was made for", "[ApiKeyRefusal]")
{
  CHECK(IsWithheldKeyRefusal("", "K1", 403));
  CHECK(IsWithheldKeyRefusal("", "K1", 401));
  CHECK_FALSE(IsWithheldKeyRefusal("K1", "K1", 401)); // the key was sent: an ordinary refusal
  CHECK_FALSE(IsWithheldKeyRefusal("", "", 403));     // no key to withhold
  for (long status : {200L, 206L, 404L, 429L, 500L, 503L})
    CHECK_FALSE(IsWithheldKeyRefusal("", "K1", status));
}

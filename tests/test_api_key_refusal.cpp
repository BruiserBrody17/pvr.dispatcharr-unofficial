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

// The 2026-12-12 sweep: the keep-alive HEAD of a paused in-progress recording has no recovery of its own, and its
// refusal was taken for a lookup, so a resume was refused for 3 s and the stream ended before anything asked for the
// new key.
TEST_CASE("RefusedApiKeyCooldown allows a lookup at once after a refusal that had no recovery", "[ApiKeyRefusal]")
{
  RefusedApiKeyCooldown<FakeClock> cooldown;
  cooldown.NoteRefusedWithoutRecovery("K1", At(1000));
  CHECK(cooldown.KeyToSend("K1", At(1000)).empty());
  CHECK(cooldown.TakeRecoveryTurn("K1", At(1000)));
  // From then on at the ordinary pace, whatever other requests of the same burst still come back refused.
  cooldown.NoteRefusedWithoutRecovery("K1", At(1100));
  CHECK_FALSE(cooldown.TakeRecoveryTurn("K1", At(1200)));
  CHECK_FALSE(cooldown.TakeRecoveryTurn("K1", At(5999)));
  CHECK(cooldown.TakeRecoveryTurn("K1", At(6000)));
  // A keyless request refuses nothing.
  cooldown.NoteRefusedWithoutRecovery("", At(6100));
  CHECK(cooldown.KeyToSend("K1", At(6200)).empty());
  // Another key's refusal, and one after the cooldown ran out, start afresh.
  cooldown.NoteRefusedWithoutRecovery("K2", At(6300));
  CHECK(cooldown.TakeRecoveryTurn("K2", At(6300)));
  cooldown.NoteRefusedWithoutRecovery("K2", At(6300 + 60000));
  CHECK(cooldown.TakeRecoveryTurn("K2", At(6300 + 60000)));
}

// The review of that fix: one lookup answered 503 put the next one 5 s off.
TEST_CASE("RefusedApiKeyCooldown repeats a failed key lookup sooner than an answered one", "[ApiKeyRefusal]")
{
  RefusedApiKeyCooldown<FakeClock> cooldown;
  cooldown.NoteLookupFailed("K1", At(0)); // nothing withheld: nothing to pace
  cooldown.NoteRefused("K1", At(1000));
  CHECK_FALSE(cooldown.TakeRecoveryTurn("K1", At(2500)));
  // The refusal's own lookup failed.
  cooldown.NoteLookupFailed("K1", At(2500));
  CHECK_FALSE(cooldown.TakeRecoveryTurn("K1", At(3499)));
  CHECK(cooldown.TakeRecoveryTurn("K1", At(3500)));
  // That one was answered, with the same key: back to the ordinary pace.
  CHECK_FALSE(cooldown.TakeRecoveryTurn("K1", At(8499)));
  CHECK(cooldown.TakeRecoveryTurn("K1", At(8500)));
  // A failed lookup for another key changes nothing, and a new refusal forgets the failure.
  cooldown.NoteLookupFailed("K2", At(8600));
  CHECK_FALSE(cooldown.TakeRecoveryTurn("K1", At(9700)));
  cooldown.NoteLookupFailed("K1", At(9700));
  cooldown.NoteRefused("K1", At(9800));
  CHECK_FALSE(cooldown.TakeRecoveryTurn("K1", At(10900)));
}

// Seen live on Kodi 22.0 RC2 (2026-12-22): Kodi ends a recording at the first read that fails, so a read refused while
// nobody knows yet whether there is another key has to wait for the answer.
TEST_CASE("RefusedApiKeyCooldown says whether the lookup for a withheld key is still unanswered", "[ApiKeyRefusal]")
{
  RefusedApiKeyCooldown<FakeClock> cooldown;
  CHECK_FALSE(cooldown.IsLookupUnanswered("K1", At(0)));
  // Refused on a HEAD: nothing has asked yet, then a lookup is in flight, then it fails.
  cooldown.NoteRefusedWithoutRecovery("K1", At(0));
  CHECK(cooldown.IsLookupUnanswered("K1", At(1)));
  CHECK(cooldown.TakeRecoveryTurn("K1", At(10)));
  CHECK(cooldown.IsLookupUnanswered("K1", At(20)));
  cooldown.NoteLookupFailed("K1", At(30));
  CHECK(cooldown.IsLookupUnanswered("K1", At(40)));
  // Answered with the same key: the refusal stands, also when another request of the burst comes back refused.
  CHECK(cooldown.TakeRecoveryTurn("K1", At(1030)));
  cooldown.NoteLookupAnswered("K2");
  CHECK(cooldown.IsLookupUnanswered("K1", At(1040)));
  cooldown.NoteLookupAnswered("K1");
  CHECK_FALSE(cooldown.IsLookupUnanswered("K1", At(1040)));
  cooldown.NoteRefusedWithoutRecovery("K1", At(1050));
  CHECK_FALSE(cooldown.IsLookupUnanswered("K1", At(1060)));
  // Never for another key, nor once the cooldown is over.
  cooldown.NoteLookupFailed("K1", At(1100));
  CHECK_FALSE(cooldown.IsLookupUnanswered("K2", At(1110)));
  CHECK_FALSE(cooldown.IsLookupUnanswered("K1", At(1050 + 60000)));
  // The wait ends 3 s after the first failed lookup, however many follow: with the login refused too, none is ever
  // answered, and each read would otherwise hold up Stop for the 20 s of an outage.
  cooldown.NoteRefused("K1", At(62000));
  cooldown.NoteLookupFailed("K1", At(62000));
  CHECK(cooldown.TakeRecoveryTurn("K1", At(63000)));
  cooldown.NoteLookupFailed("K1", At(63100));
  CHECK(cooldown.IsLookupUnanswered("K1", At(64999)));
  CHECK_FALSE(cooldown.IsLookupUnanswered("K1", At(65000)));
  CHECK(cooldown.TakeRecoveryTurn("K1", At(65100)));
  CHECK_FALSE(cooldown.IsLookupUnanswered("K1", At(65100)));
  // A refusal whose own lookup was answered is a plain refusal.
  cooldown.NoteRefused("K1", At(70000));
  CHECK_FALSE(cooldown.IsLookupUnanswered("K1", At(70001)));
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

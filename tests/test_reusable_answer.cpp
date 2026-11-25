#include "ReusableAnswer.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>

using dispatcharr::ReusableAnswer;
using Clock = std::chrono::steady_clock;
using std::chrono::seconds;

namespace
{
const Clock::time_point t0 = Clock::time_point{} + seconds(1000);
}

TEST_CASE("Nothing is reused before an answer is stored", "[ReusableAnswer]")
{
  ReusableAnswer<std::string> answer(seconds(30));
  CHECK_FALSE(answer.Get(t0).has_value());
}

TEST_CASE("A stored answer is reused up to the limit, and not after", "[ReusableAnswer]")
{
  ReusableAnswer<std::string> answer(seconds(30));
  answer.Store("a", t0, answer.Ticket());
  CHECK(answer.Get(t0) == "a");
  CHECK(answer.Get(t0 + seconds(30)) == "a");
  CHECK_FALSE(answer.Get(t0 + seconds(31)).has_value());
}

TEST_CASE("A later answer replaces the stored one and restarts its age", "[ReusableAnswer]")
{
  ReusableAnswer<std::string> answer(seconds(30));
  answer.Store("a", t0, answer.Ticket());
  answer.Store("b", t0 + seconds(20), answer.Ticket());
  CHECK(answer.Get(t0 + seconds(45)) == "b");
}

TEST_CASE("A time before the stored answer counts as too old", "[ReusableAnswer]")
{
  ReusableAnswer<std::string> answer(seconds(30));
  answer.Store("a", t0, answer.Ticket());
  CHECK_FALSE(answer.Get(t0 - seconds(1)).has_value());
}

TEST_CASE("Forget drops the stored answer", "[ReusableAnswer]")
{
  ReusableAnswer<std::string> answer(seconds(30));
  answer.Store("a", t0, answer.Ticket());
  answer.Forget();
  CHECK_FALSE(answer.Get(t0).has_value());
  answer.Store("b", t0, answer.Ticket());
  CHECK(answer.Get(t0) == "b");
}

TEST_CASE("An answer fetched before a Forget is not stored after it", "[ReusableAnswer]")
{
  // A read that started before a write to the same endpoint and finished after it holds the value from before the
  // write.
  ReusableAnswer<std::string> answer(seconds(30));
  const auto ticket = answer.Ticket();
  answer.Forget();
  answer.Store("before the write", t0, ticket);
  CHECK_FALSE(answer.Get(t0).has_value());
  // One fetched after the write is.
  answer.Store("after the write", t0, answer.Ticket());
  CHECK(answer.Get(t0) == "after the write");
}

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <utility>

namespace dispatcharr
{

// How long a GET answer from /api/core/settings/ or /api/accounts/users/me/ is reused (DispatcharrClient). The
// constructor's syncs read each of them up to three times within a second or two (the padding, the zone and the global
// catch-up flag from the one; the admin flag, the per-user catch-up flag and the DVR access level from the other). The
// background thread's first cycle, seconds later, may reuse the answer too; its later retries come minutes apart, long
// after it has gone stale here. A failed read stores nothing, so a retry after one always asks again.
constexpr std::chrono::seconds kReusableAnswerMaxAge{30};

// The last answer to one GET, reused while it is younger than a limit (docs/CLOSED_ITEMS.md, "Startup fetches the core
// settings and the current user three times each"). Forget() drops it, after a write to the same endpoint. A fetch
// takes a ticket first and stores only if no Forget() came in meanwhile, so an answer read before a write cannot be
// stored after it and then reused as current.
//
// Not thread-safe: the caller holds its own mutex around every call, never across the request itself.
template <typename T, typename Clock = std::chrono::steady_clock> class ReusableAnswer
{
public:
  explicit ReusableAnswer(typename Clock::duration maxAge) : m_maxAge(maxAge)
  {
  }

  // The stored answer, if there is one no older than the limit at `now`. A clock that went backwards (it cannot, for
  // steady_clock) counts as too old.
  std::optional<T> Get(typename Clock::time_point now) const
  {
    if (!m_value || now < m_storedAt || now - m_storedAt > m_maxAge)
      return std::nullopt;
    return m_value;
  }

  // Taken before the request; handed back to Store().
  std::uint64_t Ticket() const
  {
    return m_generation;
  }

  // Stores the answer fetched under `ticket` unless Forget() was called since.
  void Store(T value, typename Clock::time_point now, std::uint64_t ticket)
  {
    if (ticket != m_generation)
      return;
    m_value = std::move(value);
    m_storedAt = now;
  }

  void Forget()
  {
    m_value.reset();
    ++m_generation;
  }

private:
  typename Clock::duration m_maxAge;
  std::optional<T> m_value;
  typename Clock::time_point m_storedAt{};
  std::uint64_t m_generation = 0;
};

} // namespace dispatcharr

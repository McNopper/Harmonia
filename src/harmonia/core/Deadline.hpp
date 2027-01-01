#ifndef HARMONIA_CORE_DEADLINE_HPP
#define HARMONIA_CORE_DEADLINE_HPP

#include <chrono>

namespace harmonia::core {

/// A point in time by which bounded work must have finished: the stamp of its start
/// plus a budget on the steady clock. Pure arithmetic, so a test can move the clock.
class Deadline {
  public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    constexpr Deadline(TimePoint started, Clock::duration budget) noexcept : m_started(started), m_budget(budget) {}

    /// A deadline that starts at @p now (the steady clock by default) and lasts @p budget.
    [[nodiscard]] static Deadline fromNow(Clock::duration budget, TimePoint now = Clock::now()) noexcept {
        return {now, budget};
    }

    /// The instant the budget is used up.
    [[nodiscard]] constexpr TimePoint point() const noexcept { return m_started + m_budget; }

    /// True at or after point() (at the steady clock's now unless a test passes its own).
    [[nodiscard]] bool expired(TimePoint now = Clock::now()) const noexcept { return now >= point(); }

    /// The time left at @p now; zero once the deadline has expired.
    [[nodiscard]] Clock::duration remaining(TimePoint now = Clock::now()) const noexcept {
        const TimePoint end = point();
        return now < end ? end - now : Clock::duration::zero();
    }

    [[nodiscard]] constexpr Clock::duration budget() const noexcept { return m_budget; }

  private:
    TimePoint m_started;
    Clock::duration m_budget;
};

} // namespace harmonia::core

#endif // HARMONIA_CORE_DEADLINE_HPP

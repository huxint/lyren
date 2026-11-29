#pragma once
#include <chrono>
#include <ctime>

namespace lyren {

    template <class Precision = std::chrono::seconds>
    auto unix_timestamp() {
        return std::chrono::duration_cast<Precision>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    // libc observes the process TZ, including POSIX rules that need no IANA zone name.
    template <class Rep, class Period>
    std::tm local_calendar(std::chrono::duration<Rep, Period> since_epoch) {
        const std::time_t at = std::chrono::duration_cast<std::chrono::seconds>(since_epoch).count();
        std::tm local{};
        localtime_r(&at, &local);
        return local;
    }

    inline std::chrono::year_month_day calendar_date(const std::tm &local) {
        return std::chrono::year(local.tm_year + 1900) / (local.tm_mon + 1) / local.tm_mday;
    }

} // namespace lyren

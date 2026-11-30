#pragma once
#include <chrono>
#include <ctime>

namespace lyren {

    template <class Precision = std::chrono::seconds>
    auto unix_timestamp() {
        return std::chrono::duration_cast<Precision>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    struct LocalCalendar {
        std::chrono::year_month_day date;
        std::chrono::seconds time; // since local midnight
    };

    // libc observes the process TZ, including POSIX rules that need no IANA zone name.
    template <class Duration = std::chrono::system_clock::duration>
    LocalCalendar local_calendar(Duration since_epoch = std::chrono::system_clock::now().time_since_epoch()) {
        using namespace std::chrono;
        const std::time_t at = floor<seconds>(since_epoch).count();
        std::tm local{};
        if (!localtime_r(&at, &local)) {
            return {};
        }
        return {year(local.tm_year + 1900) / (local.tm_mon + 1) / local.tm_mday, hours(local.tm_hour) + minutes(local.tm_min) + seconds(local.tm_sec)};
    }

} // namespace lyren

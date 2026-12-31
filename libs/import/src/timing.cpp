#include "mapp/timing.hpp"

#include <chrono>
#include <cmath>

namespace mapp::har {
namespace {
int digits(std::string_view value) {
    int result = 0;
    for (char c : value) {
        if (c < '0' || c > '9')
            return -1;
        result = result * 10 + (c - '0');
    }
    return result;
}
} // namespace

std::optional<StartTime> parse_start_time(std::string_view source) {
    if (source.size() < 20 || source.size() > 35 || source[4] != '-' || source[7] != '-' ||
        source[10] != 'T' || source[13] != ':' || source[16] != ':')
        return {};
    const int year = digits(source.substr(0, 4)), month = digits(source.substr(5, 2)),
              day = digits(source.substr(8, 2));
    const int hour = digits(source.substr(11, 2)), minute = digits(source.substr(14, 2)),
              second = digits(source.substr(17, 2));
    if (year < 1 || month < 1 || day < 1 || hour < 0 || hour > 23 || minute < 0 || minute > 59 ||
        second < 0 || second > 59)
        return {};
    const auto date = std::chrono::year{year} / month / day;
    if (!date.ok())
        return {};

    auto suffix = source.substr(19);
    unsigned fraction = 0, precision = 0;
    if (suffix.starts_with('.')) {
        suffix.remove_prefix(1);
        while (!suffix.empty() && suffix.front() >= '0' && suffix.front() <= '9') {
            if (++precision > 9)
                return {};
            fraction = fraction * 10 + static_cast<unsigned>(suffix.front() - '0');
            suffix.remove_prefix(1);
        }
        if (!precision)
            return {};
        for (unsigned n = precision; n < 9; ++n)
            fraction *= 10;
    }
    int offset = 0;
    if (suffix != "Z") {
        if (suffix.size() != 6 || (suffix[0] != '+' && suffix[0] != '-') || suffix[3] != ':')
            return {};
        const int hours = digits(suffix.substr(1, 2)), minutes = digits(suffix.substr(4, 2));
        if (hours < 0 || hours > 23 || minutes < 0 || minutes > 59)
            return {};
        offset = (hours * 60 + minutes) * (suffix[0] == '-' ? -1 : 1);
    }
    const auto days = std::chrono::sys_days{date}.time_since_epoch().count();
    const auto utc = days * 86400LL + hour * 3600 + minute * 60 + second - offset * 60;
    return StartTime{std::string(source), {utc, fraction}, offset, precision};
}

std::optional<double> Timing::phase_total_ms() const noexcept {
    double sum = 0;
    for (auto phase :
         {Phase::blocked, Phase::dns, Phase::connect, Phase::send, Phase::wait, Phase::receive}) {
        const auto value = phase_ms(phase);
        if (!value || *value < 0 || !std::isfinite(*value))
            return {};
        sum += *value;
    }
    if (!std::isfinite(sum))
        return {};
    return sum;
}
} // namespace mapp::har

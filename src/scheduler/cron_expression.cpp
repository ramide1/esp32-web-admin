#include "scheduler/cron_expression.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <string>
#include <utility>

namespace esp_admin::scheduler {
namespace {

constexpr int maximum_search_days = 366 * 5;
constexpr int seconds_per_day = 86400;
constexpr int seconds_per_hour = 3600;
constexpr int seconds_per_minute = 60;

std::vector<std::string_view> split_whitespace(std::string_view value) {
    std::vector<std::string_view> parts;
    std::size_t cursor = 0;

    while (cursor < value.size()) {
        while (cursor < value.size() &&
               std::isspace(static_cast<unsigned char>(value[cursor])) != 0) {
            cursor += 1;
        }
        if (cursor >= value.size()) {
            break;
        }

        const std::size_t start = cursor;
        while (cursor < value.size() &&
               std::isspace(static_cast<unsigned char>(value[cursor])) == 0) {
            cursor += 1;
        }
        parts.push_back(value.substr(start, cursor - start));
    }

    return parts;
}

std::string uppercase(std::string_view value) {
    std::string result(value);
    for (char& character : result) {
        character = static_cast<char>(
            std::toupper(static_cast<unsigned char>(character)));
    }
    return result;
}

std::optional<int> numeric_value(std::string_view value, int minimum, int maximum,
                                 bool allow_month_names,
                                 bool allow_day_names,
                                 const std::array<std::pair<std::string_view, int>, 12>& month_names,
                                 const std::array<std::pair<std::string_view, int>, 7>& day_names) {
    if (value.empty()) {
        return std::nullopt;
    }

    if (allow_month_names) {
        for (const auto& [name, number] : month_names) {
            if (uppercase(value) == name) {
                return number;
            }
        }
    }
    if (allow_day_names) {
        for (const auto& [name, number] : day_names) {
            if (uppercase(value) == name) {
                return number;
            }
        }
    }

    if (value.find_first_not_of("0123456789") != std::string_view::npos) {
        return std::nullopt;
    }

    int parsed = 0;
    const std::string owned(value);
    char* end = nullptr;
    const long number = std::strtol(owned.c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || number < minimum || number > maximum) {
        return std::nullopt;
    }
    parsed = static_cast<int>(number);
    return parsed;
}

bool parse_field(std::string_view field, int minimum, int maximum, bool allow_month_names,
                 bool allow_day_names,
                 const std::array<std::pair<std::string_view, int>, 12>& month_names,
                 const std::array<std::pair<std::string_view, int>, 7>& day_names,
                 std::vector<int>& values, bool* wildcard, std::string& error_message) {
    values.clear();
    bool parsed_wildcard = field == "*";

    std::size_t component_start = 0;
    while (component_start <= field.size()) {
        const std::size_t comma = field.find(',', component_start);
        const std::size_t component_end =
            comma == std::string_view::npos ? field.size() : comma;
        const std::string_view component = field.substr(component_start,
                                                          component_end - component_start);
        if (component.empty()) {
            error_message = "La expresión cron contiene un elemento vacío";
            return false;
        }

        std::string_view base = component;
        int step = 1;
        const std::size_t slash = component.find('/');
        if (slash != std::string_view::npos) {
            base = component.substr(0, slash);
            const std::string_view step_text = component.substr(slash + 1);
            if (step_text.find_first_not_of("0123456789") != std::string_view::npos) {
                error_message = "El paso de la expresión cron no es válido";
                return false;
            }
            const std::string owned_step(step_text);
            char* end = nullptr;
            const long parsed_step = std::strtol(owned_step.c_str(), &end, 10);
            if (end == nullptr || *end != '\0' || parsed_step <= 0 || parsed_step > maximum) {
                error_message = "El paso de la expresión cron está fuera de rango";
                return false;
            }
            step = static_cast<int>(parsed_step);
            parsed_wildcard = false;
        }

        int range_start = minimum;
        int range_end = maximum;
        if (base != "*") {
            const std::size_t dash = base.find('-');
            if (dash == std::string_view::npos) {
                const std::optional<int> parsed = numeric_value(
                    base, minimum, maximum, allow_month_names, allow_day_names,
                    month_names, day_names);
                if (!parsed.has_value()) {
                    error_message = "La expresión cron contiene un valor no válido";
                    return false;
                }
                range_start = *parsed;
                range_end = *parsed;
            } else {
                const std::optional<int> parsed_start = numeric_value(
                    base.substr(0, dash), minimum, maximum, allow_month_names,
                    allow_day_names, month_names, day_names);
                const std::optional<int> parsed_end = numeric_value(
                    base.substr(dash + 1), minimum, maximum, allow_month_names,
                    allow_day_names, month_names, day_names);
                if (!parsed_start.has_value() || !parsed_end.has_value() ||
                    *parsed_start > *parsed_end) {
                    error_message = "La expresión cron contiene un rango no válido";
                    return false;
                }
                range_start = *parsed_start;
                range_end = *parsed_end;
                parsed_wildcard = false;
            }
        }

        for (int value = range_start; value <= range_end; value += step) {
            values.push_back(value);
        }

        if (comma == std::string_view::npos) {
            break;
        }
        component_start = comma + 1;
    }

    if (values.empty()) {
        error_message = "La expresión cron no contiene valores";
        return false;
    }

    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
    if (wildcard != nullptr) {
        *wildcard = parsed_wildcard;
    }
    return true;
}

std::int64_t floor_div(std::int64_t numerator, std::int64_t denominator) {
    std::int64_t quotient = numerator / denominator;
    const std::int64_t remainder = numerator % denominator;
    if (remainder != 0 && ((remainder < 0) != (denominator < 0))) {
        quotient -= 1;
    }
    return quotient;
}

}  // namespace

std::optional<CronExpression> CronExpression::parse(std::string_view expression,
                                                     std::string& error_message) {
    constexpr std::array<std::pair<std::string_view, int>, 12> month_names{{
        {"JAN", 1}, {"FEB", 2}, {"MAR", 3}, {"APR", 4}, {"MAY", 5}, {"JUN", 6},
        {"JUL", 7}, {"AUG", 8}, {"SEP", 9}, {"OCT", 10}, {"NOV", 11}, {"DEC", 12},
    }};
    constexpr std::array<std::pair<std::string_view, int>, 7> day_names{{
        {"SUN", 0}, {"MON", 1}, {"TUE", 2}, {"WED", 3},
        {"THU", 4}, {"FRI", 5}, {"SAT", 6},
    }};

    const std::vector<std::string_view> fields = split_whitespace(expression);
    if (fields.size() != 5) {
        error_message = "La expresión cron debe tener cinco campos";
        return std::nullopt;
    }

    CronExpression result;
    if (!parse_field(fields[0], 0, 59, false, false, month_names, day_names,
                     result.minutes_, nullptr, error_message) ||
        !parse_field(fields[1], 0, 23, false, false, month_names, day_names,
                     result.hours_, nullptr, error_message) ||
        !parse_field(fields[2], 1, 31, false, false, month_names, day_names,
                     result.days_of_month_, &result.day_of_month_wildcard_,
                     error_message) ||
        !parse_field(fields[3], 1, 12, true, false, month_names, day_names,
                     result.months_, nullptr, error_message) ||
        !parse_field(fields[4], 0, 7, false, true, month_names, day_names,
                     result.days_of_week_, &result.day_of_week_wildcard_,
                     error_message)) {
        return std::nullopt;
    }

    if (std::find(result.days_of_week_.begin(), result.days_of_week_.end(), 7) !=
        result.days_of_week_.end()) {
        std::replace(result.days_of_week_.begin(), result.days_of_week_.end(), 7, 0);
        result.days_of_week_.erase(
            std::unique(result.days_of_week_.begin(), result.days_of_week_.end()),
            result.days_of_week_.end());
    }

    return result;
}

std::optional<std::int64_t> CronExpression::next_occurrence(
    std::int64_t unix_time, int timezone_offset_minutes) const {
    if (unix_time <= 0 || timezone_offset_minutes < -720 ||
        timezone_offset_minutes > 840) {
        return std::nullopt;
    }

    const std::int64_t offset_seconds =
        static_cast<std::int64_t>(timezone_offset_minutes) * seconds_per_minute;
    const std::int64_t local_now = unix_time + offset_seconds;
    const std::int64_t local_start = floor_div(local_now, seconds_per_minute) *
                                         seconds_per_minute +
                                     seconds_per_minute;
    const std::int64_t start_day = floor_div(local_start, seconds_per_day);

    for (int day_offset = 0; day_offset <= maximum_search_days; day_offset += 1) {
        const std::int64_t local_day = start_day + day_offset;
        const std::int64_t local_day_start = local_day * seconds_per_day;
        const time_t local_time = static_cast<time_t>(local_day_start);
        std::tm calendar{};
        if (gmtime_r(&local_time, &calendar) == nullptr) {
            return std::nullopt;
        }

        if (std::find(months_.begin(), months_.end(), calendar.tm_mon + 1) == months_.end()) {
            continue;
        }

        const bool day_of_month_matches =
            std::find(days_of_month_.begin(), days_of_month_.end(), calendar.tm_mday) !=
            days_of_month_.end();
        const bool day_of_week_matches =
            std::find(days_of_week_.begin(), days_of_week_.end(), calendar.tm_wday) !=
            days_of_week_.end();

        bool day_matches = false;
        if (day_of_month_wildcard_ || day_of_week_wildcard_) {
            day_matches = day_of_month_matches && day_of_week_matches;
        } else {
            day_matches = day_of_month_matches || day_of_week_matches;
        }
        if (!day_matches) {
            continue;
        }

        for (const int hour : hours_) {
            for (const int minute : minutes_) {
                const std::int64_t local_candidate =
                    local_day_start + static_cast<std::int64_t>(hour) * seconds_per_hour +
                    static_cast<std::int64_t>(minute) * seconds_per_minute;
                if (local_candidate >= local_start) {
                    return local_candidate - offset_seconds;
                }
            }
        }
    }

    return std::nullopt;
}

std::string CronExpression::normalized() const {
    // The expression is built by hand instead of with std::ostringstream:
    // the stream pulls the whole std::locale machinery (time_get, strftime,
    // vfwprintf) into the firmware for no benefit on a microcontroller.
    std::string output;
    output.reserve(32);

    const auto write_field = [&output](const std::vector<int>& values) {
        for (std::size_t index = 0; index < values.size(); index += 1) {
            if (index > 0) {
                output.push_back(',');
            }
            output.append(std::to_string(values[index]));
        }
    };

    write_field(minutes_);
    output.push_back(' ');
    write_field(hours_);
    output.push_back(' ');
    write_field(days_of_month_);
    output.push_back(' ');
    write_field(months_);
    output.push_back(' ');
    write_field(days_of_week_);
    return output;
}

}  // namespace esp_admin::scheduler

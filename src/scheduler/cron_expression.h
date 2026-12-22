#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace esp_admin::scheduler {

class CronExpression {
public:
    static std::optional<CronExpression> parse(std::string_view expression,
                                                std::string& error_message);

    std::optional<std::int64_t> next_occurrence(
        std::int64_t unix_time, int timezone_offset_minutes) const;

    std::string normalized() const;

private:
    std::vector<int> minutes_;
    std::vector<int> hours_;
    std::vector<int> days_of_month_;
    std::vector<int> months_;
    std::vector<int> days_of_week_;
    bool day_of_month_wildcard_{true};
    bool day_of_week_wildcard_{true};
};

}  // namespace esp_admin::scheduler

/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 *
 * This software is dual-licensed under GPLv3 and a commercial
 * license. See the file LICENSE.md distributed with this software for
 * full license information.
 *
 * Date: Oct 23rd, 2026
 * Author: Zuo, Ruoyu
 *
 **/

#include <chrono>
#include <iomanip>
#include <sstream>
#include "DateTimeUtils.hxx"

namespace DexRobot
{

int64_t current_timestamp()
{
    using namespace std::chrono;

    auto clock_now = system_clock::now();
    return time_point_cast<microseconds>(clock_now).time_since_epoch().count();
}

std::tm *timestamp_to_utc_datetime(const int64_t timestamp, const TS_RADIX src_ts_radix)
{
    using namespace std::chrono;

    time_point<system_clock> tp;

    if (MILLISECOND == src_ts_radix)
    {
        tp = time_point<system_clock>(milliseconds(timestamp));
    }
    else if (MICROSECOND == src_ts_radix)
    {
        tp = time_point<system_clock>(microseconds(timestamp));
    }
    else if (NANOSECOND == src_ts_radix)
    {
        tp =
            time_point<system_clock>(duration_cast<system_clock::duration>(nanoseconds(timestamp)));
    }
    else
    {
        tp = time_point<system_clock>(seconds(timestamp));
    }

    const auto tt = system_clock::to_time_t(tp);

    return gmtime(&tt);
}

std::tm *timestamp_to_loc_datetime(const int64_t timestamp, const TS_RADIX src_ts_radix)
{
    using namespace std::chrono;

    system_clock::time_point tp;

    if (MILLISECOND == src_ts_radix)
    {
        tp = time_point<system_clock>(milliseconds(timestamp));
    }
    else if (MICROSECOND == src_ts_radix)
    {
        tp = time_point<system_clock>(microseconds(timestamp));
    }
    else if (NANOSECOND == src_ts_radix)
    {
        tp =
            time_point<system_clock>(duration_cast<system_clock::duration>(nanoseconds(timestamp)));
    }
    else
    {
        tp = time_point<system_clock>(seconds(timestamp));
    }

    const auto tt = system_clock::to_time_t(tp);

    return localtime(&tt);
}

std::string timestamp_to_utc_string(const int64_t timestamp, const TS_RADIX src_ts_radix)
{
    using namespace std::chrono;

    time_point<system_clock> tp;

    if (MILLISECOND == src_ts_radix)
    {
        tp = time_point<system_clock>(milliseconds(timestamp));
    }
    else if (MICROSECOND == src_ts_radix)
    {
        tp = time_point<system_clock>(microseconds(timestamp));
    }
    else if (NANOSECOND == src_ts_radix)
    {
        tp =
            time_point<system_clock>(duration_cast<system_clock::duration>(nanoseconds(timestamp)));
    }
    else
    {
        tp = time_point<system_clock>(seconds(timestamp));
    }

    const auto milliseconds = duration_cast<std::chrono::milliseconds>(tp.time_since_epoch());
    const auto seconds = duration_cast<std::chrono::seconds>(tp.time_since_epoch());
    const auto decplms = milliseconds - seconds;

    const auto tt = system_clock::to_time_t(tp);
    const std::tm tm = *std::gmtime(&tt);
    std::stringstream ss;
    ss << std::put_time(&tm, "UTC-%Y%m%d-%H.%M.%S.") << std::setfill('0') << std::setw(3)
       << decplms.count();

    return ss.str();
}

std::string timestamp_to_loc_string(const int64_t timestamp, const TS_RADIX src_ts_radix)
{
    using namespace std::chrono;
    system_clock::time_point tp;

    if (MILLISECOND == src_ts_radix)
    {
        tp = time_point<system_clock>(milliseconds(timestamp));
    }
    else if (MICROSECOND == src_ts_radix)
    {
        tp = time_point<system_clock>(microseconds(timestamp));
    }
    else if (NANOSECOND == src_ts_radix)
    {
        tp =
            time_point<system_clock>(duration_cast<system_clock::duration>(nanoseconds(timestamp)));
    }
    else
    {
        tp = time_point<system_clock>(seconds(timestamp));
    }

    const auto milliseconds = duration_cast<std::chrono::milliseconds>(tp.time_since_epoch());
    const auto seconds = duration_cast<std::chrono::seconds>(tp.time_since_epoch());
    const auto decplms = milliseconds - seconds;

    const auto tt = system_clock::to_time_t(tp);
    const std::tm tm = *std::localtime(&tt);
    std::stringstream ss;

#ifdef WIN32
    ss << std::put_time(&tm, "%Y%m%d-%H.%M.%S.") << std::setfill('0') << std::setw(3)
       << decplms.count();
#else
    ss << std::put_time(&tm, "%Y%m%d-%H:%M:%S.") << std::setfill('0') << std::setw(3)
       << decplms.count();
#endif
    return ss.str();
}

} // namespace DexRobot

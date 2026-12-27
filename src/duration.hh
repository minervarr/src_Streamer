#pragma once
// Human-friendly durations, shared by the search box (query_dsl), the CLI (--min-dur / --max-dur) and the track tables.
//
// Accepted, case-insensitive, accents optional:
//   90            seconds (a bare number)
//   3m  3M  3min  3 mins  3 minutes  3 minutos       minutes
//   2h  2 hr  2 hours  2 horas                        hours
//   45s  45 sec  45 seconds  45 segundos              seconds
//   1h30m  1h 30m  1 hora 30 minutos  1h y 30m        sums
//   1.5h  1,5 h                                       decimals
//   1h30  3m30                                        a bare number after a unit takes the next smaller unit
//   3:30  1:02:03                                     m:ss and h:mm:ss

#include <string>
#include <string_view>

namespace duration {

struct Parsed {
    int  secs     = 0;
    bool has_unit = false;   // false for a bare number of seconds ("90")
};

// True and fills `out` on success. On failure returns false and, when `error` is not null, a short reason.
bool parse(std::string_view text, Parsed &out, std::string *error = nullptr);

// Seconds per unit word ("min", "minutos", "h", "segundos"...), 0 when `word` is not a unit.
int unit_seconds(std::string_view word);

// "3:05" or "1:02:03".
std::string format(int secs);

} // namespace duration

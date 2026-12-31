// time_zone.h — which time zones sys.timezone() takes, and how far one is from UTC.
//
// The C library works out local time from a POSIX TZ string and reports nothing about one it
// cannot read: "Europe/Berlin" is UTC to it, and a name without a rule for summer time gets
// that of the USA. So the string is read here first, and only one that is understood whole is
// taken. What was read is also enough to say how far a zone is from UTC, which sys.utcOffset()
// does for one that is not the board's. Kept apart from bindings_sys.cpp because it needs
// nothing of the board.
#pragma once

#include <stdint.h>

namespace jsvm_time_zone {

// When summer time starts or ends: a day of the week in a week of a month, where week 5 is
// the last, and the seconds from the start of that day, which can be before it or days after.
struct Rule {
  int month = 0, week = 0, day = 0, seconds = 0;
};

// Both offsets are what to add to UTC, in seconds. One that starts out like this is UTC.
struct Zone {
  int standard = 0, summer = 0;
  bool has_summer = false;
  Rule start, end;
};

inline bool digit(char c) { return c >= '0' && c <= '9'; }
inline bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// Each of these moves s past what it is named for, or answers false.

inline bool character(const char *&s, char c) {
  if (*s != c) return false;
  s++;
  return true;
}

inline bool number(const char *&s, int min, int max, int &n) {
  int digits = 0;
  for (n = 0; digits < 3 && digit(*s); digits++) n = n * 10 + (*s++ - '0');
  return digits > 0 && n >= min && n <= max;
}

// Letters, or letters, digits and signs between < and >. newlib keeps at most 10.
inline bool name(const char *&s) {
  const bool quoted = character(s, '<');
  int n = 0;
  for (; letter(*s) || (quoted && (digit(*s) || *s == '+' || *s == '-')); s++) n++;
  return n >= 3 && n <= 10 && (!quoted || character(s, '>'));
}

// [+|-]hours[:minutes[:seconds]], where the sign is for all three
inline bool time(const char *&s, int max_hours, int &seconds) {
  const bool minus = *s == '-';
  if (minus || *s == '+') s++;
  int n;
  if (!number(s, 0, max_hours, n)) return false;
  seconds = n * 3600;
  for (int unit = 60; unit && character(s, ':'); unit /= 60) {
    if (!number(s, 0, 59, n)) return false;
    seconds += n * unit;
  }
  if (minus) seconds = -seconds;
  return true;
}

// The string has what to add to local time to get UTC.
inline bool offset(const char *&s, int &add_to_utc) {
  if (!time(s, 24, add_to_utc)) return false;
  add_to_utc = -add_to_utc;
  return true;
}

// ,Mmonth.week.day[/time]
inline bool rule(const char *&s, Rule &r) {
  r.seconds = 2 * 3600;
  return character(s, ',') && character(s, 'M') && number(s, 1, 12, r.month) && character(s, '.') &&
         number(s, 1, 5, r.week) && character(s, '.') && number(s, 0, 6, r.day) &&
         (!character(s, '/') || time(s, 167, r.seconds));
}

// False for a string that is not a time zone, with nothing in z to go by.
inline bool read(const char *s, Zone &z) {
  if (!name(s) || !offset(s, z.standard)) return false;
  z.has_summer = *s != '\0';
  if (!z.has_summer) return true;
  if (!name(s)) return false;
  z.summer = z.standard + 3600;
  if (*s != ',' && !offset(s, z.summer)) return false;
  return rule(s, z.start) && rule(s, z.end) && !*s;
}

inline int64_t divided_down(int64_t a, int64_t b) { return a / b - (a % b < 0); }

// Days from 1 January 1970 to the first of a month, 13 being January of the next year.
// Counts in years that start in March, so that a leap day is the last of one.
inline int64_t first_of_month(int64_t year, int month) {
  const int64_t y = year - (month <= 2);
  const int from_march = (month + 9) % 12;
  return y * 365 + divided_down(y, 4) - divided_down(y, 100) + divided_down(y, 400) +
         (153 * from_march + 2) / 5 - 719468;
}

inline int64_t year_of(int64_t days) {
  const int64_t year = 1970 + divided_down(days * 400, 146097);  // right but for days around its ends
  if (days < first_of_month(year, 1)) return year - 1;
  return days < first_of_month(year + 1, 1) ? year : year + 1;
}

// Seconds from 1970 to the change that r describes. `before` is the offset until then.
inline int64_t change(const Rule &r, int64_t year, int before) {
  const int64_t first = first_of_month(year, r.month);
  const int weekday = static_cast<int>((first + 4) % 7);  // Thursday in 1970, below 0 before that
  int64_t day = first + (r.day - weekday + 7) % 7 + (r.week - 1) * 7;
  if (day >= first_of_month(year, r.month + 1)) day -= 7;  // the fifth week is the last one, whether there are five or four
  return day * 86400 + r.seconds - before;
}

// What to add to UTC, in seconds, at a moment in seconds from 1970. Goes by the changes of
// the year it is in UTC then, as the C library does.
inline int offset_at(const Zone &z, int64_t t) {
  if (!z.has_summer) return z.standard;
  const int64_t year = year_of(divided_down(t, 86400));
  const int64_t start = change(z.start, year, z.standard), end = change(z.end, year, z.summer);
  const bool summer = start < end ? t >= start && t < end : t >= start || t < end;
  return summer ? z.summer : z.standard;
}

}  // namespace jsvm_time_zone

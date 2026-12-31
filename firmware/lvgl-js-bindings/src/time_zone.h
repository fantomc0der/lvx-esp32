// time_zone.h — which time zones sys.timezone() takes.
//
// The C library works out local time from a POSIX TZ string and reports nothing about one it
// cannot read: "Europe/Berlin" is UTC to it, and a name without a rule for summer time gets
// that of the USA. So the string is checked here first, and what passes is what newlib reads
// as it was meant. Kept apart from bindings_sys.cpp because it needs nothing at all.
#pragma once

namespace jsvm_time_zone {

inline bool digit(char c) { return c >= '0' && c <= '9'; }
inline bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// Each of these moves s past what it is named for, or answers false.

inline bool character(const char *&s, char c) {
  if (*s != c) return false;
  s++;
  return true;
}

inline bool number(const char *&s, int min, int max) {
  int n = 0, digits = 0;
  for (; digits < 3 && digit(*s); digits++) n = n * 10 + (*s++ - '0');
  return digits > 0 && n >= min && n <= max;
}

// Letters, or letters, digits and signs between < and >. newlib keeps at most 10.
inline bool name(const char *&s) {
  const bool quoted = character(s, '<');
  int n = 0;
  for (; letter(*s) || (quoted && (digit(*s) || *s == '+' || *s == '-')); s++) n++;
  return n >= 3 && n <= 10 && (!quoted || character(s, '>'));
}

// hours[:minutes[:seconds]]
inline bool time(const char *&s, int max_hours) {
  if (!number(s, 0, max_hours)) return false;
  for (int i = 0; i < 2 && character(s, ':'); i++)
    if (!number(s, 0, 59)) return false;
  return true;
}

inline bool offset(const char *&s) {
  if (*s == '+' || *s == '-') s++;
  return time(s, 24);
}

// ,Mmonth.week.day[/time]
inline bool rule(const char *&s) {
  return character(s, ',') && character(s, 'M') && number(s, 1, 12) && character(s, '.') &&
         number(s, 1, 5) && character(s, '.') && number(s, 0, 6) &&
         (!character(s, '/') || time(s, 167));
}

inline bool valid(const char *s) {
  if (!name(s) || !offset(s)) return false;
  if (!*s) return true;
  if (!name(s)) return false;
  if (*s != ',' && !offset(s)) return false;
  return rule(s) && rule(s) && !*s;
}

}  // namespace jsvm_time_zone

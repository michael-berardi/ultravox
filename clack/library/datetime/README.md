# datetime

Calendar time. `std::time` has the clock in seconds and milliseconds, sleep and a monotonic clock.

```
let t = datetime::parse_rfc3339("2026-12-23T20:45:06-03:00").unwrap();
println!("{}", datetime::to_rfc3339(&datetime::to_utc(&t)));
let now = datetime::now_local();
println!("{}", datetime::format_time(&now, "%Y-%m-%d %H:%M").unwrap());
```

## Functions

- `now_utc`, `now_local`, `from_unix`, `from_unix_ms`, `unix_ms`; `Time.secs` is seconds since 1970.
- `to_utc`, `to_local`, `to_offset`, `zone_name`.
- `parse_rfc3339`, `to_rfc3339`, `to_rfc3339_secs(&t, use_z)`, `to_rfc3339_millis(&t, use_z)`, `to_rfc3339_z`.
- `format_time(&t, pattern)`, `parse(text, pattern)`, `parse_with_offset`. Codes are listed in the source.
- `civil`, `fields`, `at_utc`, `at_offset`, `add_days`, `days_between`, `weekday` (1 is Monday), `is_leap`, `days_in_month`.
- `resolve_local`, `local_single`, `local_earliest`: daylight saving gaps and repeats.
- `add_ms` keeps a fixed offset and finds the local one again. `since_ms` rounds down.
- Durations are milliseconds: `seconds`, `minutes`, `hours`, `days`, `add_ms`, `since_ms`, `compare`.

## Does not do

- No named zones other than the local one (the `TZ` variable or the system's).
- No leap seconds and no week-number formats. `%Z` prints UTC or an offset, not a name.

## Licence

Apache-2.0, as Clack itself.

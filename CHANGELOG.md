# Changelog

## Upcoming

## v3.3.1

### Fixed

- MinGW builds now use `localtime_s` and `gmtime_s` on Windows instead of POSIX
 `localtime_r` and `gmtime_r`, even when `_GNU_SOURCE` or `_POSIX_C_SOURCE` is defined.

- C++ filter constructors now work with C++14. They no longer rely on C++20 designated
  initializers, and all built-in filter constructors are available in C++.

- MinGW printf format checking now uses `__MINGW_PRINTF_FORMAT` when available,
  matching the selected printf implementation. Also fixed the fallback when `__has_attribute`
  is available but the `format` attribute is not.

## v3.3.0

### Added
- `$(` and `$)` delimit format groups. `$<n` can now pad an entire group instead
   of only the preceding token, making it possible to align more complex prefixes:

  ```c
  "$([$M:$c$L$r]$)$<13 $m"
  ```

  Groups can be nested. Color tokens (`$c` and `$r`) do not contribute to the group width.
- `LOGCIE_GROUP_MAX_DEPTH` (default 16) controls the maximum group nesting depth.
  Groups exceeding this limit are not tracked, but their contents are still rendered
  normally and contribute to the width of enclosing tracked groups.
  Padding inside an untracked group falls back to normal token-level padding.

## v3.2.0

### Added
- `$T` renders the operating system's thread id, the one `top`, `gdb` and a
  journal show. Read on Windows, Linux, macOS, FreeBSD, OpenBSD and NetBSD, and
  empty anywhere else. On Linux it needs `_DEFAULT_SOURCE` or `_GNU_SOURCE`,
  which every dialect but a strict `-std=cNN` already sets.

## v3.1.0

### Changed
- **`log.msg` now holds the message.** `logcie_log` applies the `printf`
  arguments before any sink runs, so a formatter, writer or filter reading it
  sees finished text. It used to hold the format string.

  You are affected if you read `log.msg` expecting a format string, or filter on
  it: `logcie_filter_message_contains("needle")` did not match
  `LOGCIE_INFO("found %s", "needle")` before and does now.
- **Custom formatters lose their `va_list *` parameter.** The message is already
  rendered by the time a formatter runs, so it was always `NULL`:

  ```c
  /* v3.0 */ size_t my_formatter(Logcie_Writer *w, void *ud, Logcie_Log log, va_list *args);
  /* v3.1 */ size_t my_formatter(Logcie_Writer *w, void *ud, Logcie_Log log);
  ```

  `logcie_render_message(buf, cap, &log)` drops it too and now copies the
  message instead of rendering it. A formatter that only called it needs the
  signature change and no other edit.
- `LOGCIE_MAX_LINE` is now `LOGCIE_LINE_BUFFER_SIZE`. The old name claimed to be
  a maximum; with an allocator a line exceeds it freely. Defining
  `LOGCIE_MAX_LINE` still works and still wins.

### Added
- `examples/13_async_sink`: a writer that owns a queue and a thread, for a sink
  that would otherwise block the caller. Logcie has no worker threads of its
  own; a writer gets one complete line per call and `writer.flush` is where
  `logcie_flush()` drains it.

### Fixed
- `logcie_flush` documented a return value it does not have, and
  `logcie_get_default_sink` documented a const pointer it never returned.

## v3.0.0

### Added
- `Logcie_Writer` gained a `flush` field, for destinations that buffer. It is
  called with the same `data` as `write`, and `NULL` means there is nothing to
  flush. `logcie_file_flush` is the built-in one to pair with
  `logcie_file_writer`.
- `logcie_flush()` flushes every registered sink. Call it before exiting, and
  before removing a sink -- logcie does not flush on removal, because closing
  the destination is yours to do. It is safe to call from inside a formatter or
  a writer, unlike logging, which is refused there unless
  `LOGCIE_ALLOW_RECURSIVE_LOGGING` is defined.
- Logs at `LOGCIE_AUTOFLUSH_LEVEL` or above now flush the sink they were
  written to, so a crash does not take the lines explaining it. Defaults to
  `LOGCIE_LEVEL_ERROR`; define `LOGCIE_AUTOFLUSH_DISABLE` to switch it off.

### Fixed
- `logcie.h` builds with `NDEBUG` again. A probe in `logcie_set_colors` was
  used only inside an assertion, so once assertions compiled away
  `-Wall -Wextra -Werror` rejected it.


### Changed
- **You are affected if you initialize `Logcie_Writer` positionally.** The
  struct is now `{write, flush, data}`, so `{my_writer, target}` puts your
  target in the flush slot. Add the flush argument, or `NULL`:
  `{my_writer, NULL, target}`. Designated initializers (`.write`, `.data`) do
  not need changing.

## v2.0.0

### Added
- `LOGCIE_MAX_LINE` (default 1024) -- stack buffer a line is formatted into
- `LOGCIE_MALLOC` / `LOGCIE_FREE` -- allocator used only for lines longer than
  `LOGCIE_MAX_LINE`, so an arena or a debug allocator can be plugged in
- `LOGCIE_NO_MALLOC` -- forbid allocation entirely; long lines are truncated
- `logcie_render_message()` -- renders `log->msg` and its arguments into a
  buffer, so a custom formatter does not reimplement the `va_list` handling

### Changed
- **Writer signature.** `Logcie_WriterFn` is now
  `size_t (*)(void *user_data, const Logcie_Log *log, const char *bytes, size_t len)`.
  Writers get formatted bytes instead of a printf format string plus a
  `va_list *`, and they get the log so a transport can use metadata as a value:
  syslog wants a priority, Android wants a priority and a tag, a network sink
  may want the module as a routing key. None of that can be recovered from the
  formatted bytes without parsing them back
- **One writer call is one complete line**, terminating newline included. A
  writer is never handed a fragment, so a sink that treats each call as one
  record is safe
- **`logcie_printf_formatter` is now `logcie_token_formatter`.** printf named
  the part every formatter shares, not the part that makes this one different:
  it renders `$` tokens. A JSON or binary formatter is the same interface
- **`logcie_printf_writer` is now `logcie_file_writer`.** No printf remained in
  it; the name now says what its `user_data` must be
- A line that fits `LOGCIE_MAX_LINE` is formatted with no allocation at all.
  Longer lines are rendered again into an exact-sized buffer, so they arrive
  whole rather than truncated
- `logcie_add_sink` no longer touches the default sink; it is removable and
  gettable instead
- A writer with NULL `user_data` discards, which is /dev/null without the open()

### Fixed
- The format string was walked twice, once to size the buffer and once to
  render. `snprintf` reports the length it would have written even when it
  truncates, so one pass now does both and the two walks can no longer drift
- `$<n` dropped the rest of the line when the preceding token was already at
  least `n` columns wide
- `logcie_add_sink` compared a `Logcie_Sink *` against a `Logcie_Sink` in the
  branch used when `__attribute__((constructor))` is unavailable, so the header
  did not compile on MSVC
- `logcie_file_writer` passed a `size_t` to the `int` precision of `%.*s`; it
  uses `fwrite` now, which also skips re-scanning bytes that are already
  formatted

### Migrating from v1

Writers gain a parameter and lose the varargs:

```c
/* v1 */ size_t w(void *data, const char *fmt, va_list *va, ...);
/* v2 */ size_t w(void *data, const Logcie_Log *log, const char *bytes, size_t len);
```

Write `bytes` directly; there is no format string to interpret. `log->msg` is
the format string from the call site, *not* the rendered text.

Rename `logcie_printf_formatter` to `logcie_token_formatter` and
`logcie_printf_writer` to `logcie_file_writer`.

If you relied on the first `logcie_add_sink` removing the built-in sink, call
`logcie_remove_sink(logcie_get_default_sink())` explicitly.

`$<n` pads to `n` columns rather than `n-1`, so a format tuned against the old
behaviour gains one space.

## v1.3.0

### Added
- `$N` token for nanoseconds
- Introduced `logcie_get_default_sink()`

## v1.2.1

### Fixed
- Enchanged compatibility with c++ standars <20 with -pedantic flag

## v1.2.0

### Added
- `LOGCIE_MAX_SINKS` (default 16) — sinks live in a fixed array
- `LOGCIE_DEBUG_CHECKS`, replacing the undocumented `_LOGCIE_DEBUG`

### Changed
- logcie no longer allocates. No malloc, realloc or free anywhere, which is
  what allows it on targets where dynamic allocation is banned.
  `logcie_add_sink` returns 0 once `LOGCIE_MAX_SINKS` sinks are registered
- `$d`, `$t` and `$z` convert the timestamp on first use rather than on every
  line. The instant recorded is unchanged, still captured at the call site
- Internal macros renamed to `LOGCIE_INTERNAL_*`. The previous names began with
  an underscore followed by an uppercase letter, which C reserves for the
  implementation

### Fixed
- Both examples in the header documentation did not compile: filter
  constructors were shown as struct fields, and `stdout`/`fopen()` appeared in
  file-scope initializers where they are not constant expressions
- Documentation for `$<n` padding, sink limits, filter status, and when
  `logcie_add_sink` fails

## v1.1.0
- Introduced hierarchical modules and filterling by module prefixes
  with `logcie_filter_module_prefix_eq`

## v1.0.1

### Fixed
- `logcie.h` failed to compile with `-pedantic`: an empty `LOGCIE_MUTEX_DECLARE`
  left a stray `;` at file scope
- `LOGCIE_ALLOW_RECURSIVE_LOGGING` failed under `-Werror`: `logcie_log_depth`
  was declared but unused
- `logcie_filter_not` did not compile in C++: it took the address of a compound
  literal, which is an rvalue there
- `logcie_printf_formatter` asserted on `writer->data`, which it never uses,
  breaking custom writers that do not need it

### Added
- `.tspec` test suite in `tests/`, run with `./build tests`

## v1.0.0
- First release

# QuickJS (vendored)

QuickJS 2026-06-04, from <https://bellard.org/quickjs/> (MIT, see `LICENSE`).
Only the engine is included: `quickjs.c`, `cutils.c`, `dtoa.c`, `libregexp.c`
and `libunicode.c` with their headers. The command line tools and
`quickjs-libc` (the `os`/`std` modules) are not built on the device.

The runtime is used by `src/scripting/quickjs_service.cpp` and is only linked
when `QUICKJS_ENABLED=true` in `.env`; otherwise the linker discards it.
On the validated NodeMCU-32S the context alone needs ~149 KB of heap and the
board has ~52 KB free, so the flag stays off there.

Local changes to the upstream sources (kept to a minimum):

1. `quickjs.c`, `js_def_malloc_usable_size()`: the non-glibc branch returns 0
   instead of calling `malloc_usable_size()`, as the upstream comment
   suggests, because the ESP-IDF C library does not provide it.
2. `quickjs.c`, `js___date_getTimezoneOffset()`: the portable
   `gmtime`/`localtime` branch (the one used on Windows) is also used with
   `ESP_PLATFORM`, because the C library has no `tm_gmtoff`.

The component is compiled with `-Wno-error`: the engine is not warning-clean
for this target (`int32_t` is `long int` in this C library), and the project
builds with `-Werror`.

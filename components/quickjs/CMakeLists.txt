# QuickJS (https://bellard.org/quickjs/), MIT licensed, vendored as-is.
# Only the engine is built: the command line tools and the libc module
# (quickjs-libc) are not needed on the device.
idf_component_register(
    SRCS "quickjs.c" "cutils.c" "dtoa.c" "libregexp.c" "libunicode.c"
    INCLUDE_DIRS "."
)

# The engine only needs its version string and, on a 32-bit target, the
# default configuration (no CONFIG_ATOMICS: the ESP32 build runs scripts on
# a single task). CONFIG_STACK_CHECK turns a deep JS recursion into a clean
# exception (JS_SetMaxStackSize) instead of a task stack overflow.
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    "CONFIG_VERSION=\"2026-06-04\""
    "CONFIG_STACK_CHECK"
    "_GNU_SOURCE"
)

# The vendored engine is not warning-clean for this target (int32_t is long
# int in this C library, so pointer types and printf formats differ) and the
# project builds with -Werror: keep the warnings, not the errors.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error -Wno-incompatible-pointer-types)

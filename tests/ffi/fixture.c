#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(_WIN32)
#define PYFFI_EXPORT __declspec(dllexport)
#else
#define PYFFI_EXPORT __attribute__((visibility("default")))
#endif

PYFFI_EXPORT int32_t ffi_add_i32(int32_t left, int32_t right) {
    return left + right;
}

PYFFI_EXPORT double ffi_scale(double value, double factor) {
    return value * factor;
}

PYFFI_EXPORT bool ffi_flip(bool value) {
    return !value;
}

PYFFI_EXPORT int32_t ffi_byte_length(char const* value) {
    return value ? (int32_t)strlen(value) : -1;
}

PYFFI_EXPORT char const* ffi_echo(char const* value) {
    return value;
}

PYFFI_EXPORT char const* ffi_constant_bytes(void) {
    return "native-bytes";
}

PYFFI_EXPORT int32_t ffi_default_int(void) {
    return 37;
}

PYFFI_EXPORT void ffi_noop(void) {
}

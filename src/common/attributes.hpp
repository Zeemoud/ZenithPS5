// SPDX-License-Identifier: GPL-2.0-only
#pragma once

// Excludes a function from AddressSanitizer's instrumentation.
//
// Used by the few functions that run on a guest stack and then abandon it (exitGuest and the host functions that
// call it). The sanitizer inserts a call to __asan_handle_no_return before every call to a noreturn function, and
// complains that the stack is not the thread's own: here it is not, by design.
#define ZENITH_NO_SANITIZE_ADDRESS __attribute__((no_sanitize("address")))

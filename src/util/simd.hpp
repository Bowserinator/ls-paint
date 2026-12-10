#pragma once

// Marks a plain loop to be built twice, for AVX2 and for the baseline CPU, with
// the right one picked when the program starts. Where the compiler cannot do
// that the function is built once for the baseline.
#if defined(__GNUC__) && defined(__linux__) && defined(__x86_64__)
#define LSP_MULTIVERSION __attribute__((target_clones("avx2", "default")))
#else
#define LSP_MULTIVERSION
#endif

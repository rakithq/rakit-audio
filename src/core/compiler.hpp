#pragma once

// Keeps a function out of its callers. A recursive parser uses it, so that
// the work memory of a large helper is not on the stack once for each level
// of the recursion. No standard attribute does this.
#ifdef _MSC_VER
#define RAKIT_AUDIO_NOINLINE __declspec(noinline)
#else
#define RAKIT_AUDIO_NOINLINE __attribute__((noinline))
#endif

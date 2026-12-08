#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
// No crash handlers: wasmtime turns traps in extensions into signals it catches itself, and doctest's handlers, set
// again for each test case, would get them first
#define DOCTEST_CONFIG_NO_POSIX_SIGNALS
#include <doctest/doctest.h>

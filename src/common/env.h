#pragma once
#include <cstdlib>

// getenv() evaluated once per call site: debug switches in code that runs often (getenv walks the environment on every call).
#define TAURUS_ENV(name) ([]() -> const char* { static const char* const v = std::getenv(name); return v; }())

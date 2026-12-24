#pragma once

#include <string>
#include <vector>

// Converts without a window. Exit codes: 0 all good, 1 some file failed, 2 wrong arguments.
int run_cli(const std::vector<std::wstring>& args);

// parser.h - Reads an organizer-supplied scenario .txt file into a Scenario.
#pragma once

#include <string>

#include "model.h"

// Parses the scenario file at `path`. Throws std::runtime_error if the file
// cannot be opened or contains no usable network. Recoverable problems
// (unknown keys, odd formatting, inferred events) are recorded in
// Scenario::warnings instead of failing.
Scenario parseScenario(const std::string& path);

// Converts a condition string such as "Normal", "Reduced", "Reduced (50%)"
// or "40%" into a capacity multiplier. Returns false if it is unrecognized.
bool parseCondition(const std::string& text, double& factor, std::string& label);

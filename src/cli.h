#pragma once
#include <Arduino.h>

namespace cli {

// Execute one CRLF-stripped command line. Writes any response (success
// confirmations, errors, multi-line dumps) to `out`. Returns true if the
// command was recognised, false otherwise (caller may print a "try:"
// help line).
bool parseAndExec(const String& line, Print& out);

// Print the standard "try:" help line listing all known commands.
void printHelp(Print& out);

}  // namespace cli

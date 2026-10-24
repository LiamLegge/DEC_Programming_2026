// parser.h - Reads organizer scenario files and town-generator reports into a
// normalized Scenario that the planner can use.
#pragma once

#include <string>

#include "model.h"

// Reads `path`, recognizes the supported scenario and town-generator formats,
// and creates node/road indices and default values for omitted settings.
// Throws std::runtime_error if the file cannot be opened or contains no usable
// network. Recoverable input issues (such as unknown keys, unusual formatting,
// or inferred events) are recorded in Scenario::warnings for the report.
Scenario parseScenario(const std::string& path);

// Converts a road-condition label into its capacity multiplier and normalized
// display label. Accepts values such as "Normal", "Reduced", "Reduced (50%)",
// and "40%"; returns false without recognizing unsupported text.
// `factor` is a multiplier of nominal capacity (0 means closed, 1 means
// normal capacity); explicit percentages are converted to fractions.
bool parseCondition(const std::string& text, double& factor, std::string& label);

// Adds live incidents from `path` to `sc.events`, one per line:
//   <minute> | road | <road id, e.g. "A-B"> | <condition, e.g. Closed or 50%>
//   <minute> | shelter | <shelter name> | closed
//   <minute> | people | <node name> | <number of people>
// Names may contain spaces, which the free-text event forms cannot. Blank lines
// and lines starting with '#' are skipped. Throws std::runtime_error naming the
// line if a field is unknown, so a caller can reject a bad incident.
void readEventsFile(Scenario& sc, const std::string& path);

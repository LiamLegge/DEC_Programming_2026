// report.h - Writes the evacuation routing report (.txt).
#pragma once

#include <ostream>

#include "advisor.h"
#include "maxflow.h"
#include "model.h"
#include "planner.h"

// Everything the text and JSON reports need, gathered after planning.
struct ReportInput {
    const Scenario& sc;
    const PlannerOptions& opt;
    const Planner& planner;
    const PlanResult& plan;
    const FlowAnalysis& before;  // network at t = 0
    const FlowAnalysis& after;   // network once every event has happened
    bool hasEvents;
    const std::vector<ZoneAdvice>& advice;  // preventative measures, riskiest zone first
};

// Writes the human-readable summary, assignments, capacity checks and advice.
void writeReport(std::ostream& out, const ReportInput& in);

// Writes machine-readable plan data for replay by the animated viewer
// (docs/viewer.html); this is not a replacement for the text report.
void writeJson(std::ostream& out, const ReportInput& in);

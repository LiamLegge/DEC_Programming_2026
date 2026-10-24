// report.h - Writes the evacuation routing report (.txt).
#pragma once

#include <ostream>

#include "advisor.h"
#include "maxflow.h"
#include "model.h"
#include "planner.h"

// Everything the report needs, gathered after planning.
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

void writeReport(std::ostream& out, const ReportInput& in);

// Writes the same plan as JSON, for the animated viewer (docs/viewer.html).
void writeJson(std::ostream& out, const ReportInput& in);

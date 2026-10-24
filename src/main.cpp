// main.cpp - Command-line entry point for the DEC 2026 evacuation planner.
//
// Usage: evac <scenario.txt> [-o report.txt] [--json plan.json] [--foresight] [--bpr]
//
// Reads one organizer scenario file, plans the evacuation, and writes the
// routing report to a .txt file (default: <scenario>_report.txt) and stdout.
#include <climits>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "advisor.h"
#include "maxflow.h"
#include "parser.h"
#include "planner.h"
#include "report.h"

namespace {

void usage() {
    std::cerr << "Usage: evac <scenario.txt> [-o report.txt] [--json plan.json] [--foresight] [--bpr]\n"
                 "  --json FILE        also write the plan as JSON for docs/viewer.html\n"
                 "  --foresight        plan knowing every future event (default: react when they occur)\n"
                 "  --bpr              add congestion delay as roads fill (BPR curve)\n"
                 "Team assumptions can be set in the scenario file: CAR_OCCUPANCY (6), CAR_ACCESS (85%),\n"
                 "TENT_CAR_SHARE (10%), TENT_CAPACITY (4), EMS_VEHICLES_PER_SHELTER (2),\n"
                 "EMS_VEHICLE_CAPACITY (10), EMS_LOAD_TIME (5). Town-generator files (input.txt) are also read.\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::string inputPath, outputPath, jsonPath;
    PlannerOptions opt;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-o" && i + 1 < argc) outputPath = argv[++i];
        else if (a == "--json" && i + 1 < argc) jsonPath = argv[++i];
        else if (a == "--foresight") opt.foresight = true;
        else if (a == "--bpr") opt.bpr = true;
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (inputPath.empty() && a[0] != '-') inputPath = a;
        else { usage(); return 1; }
    }
    if (inputPath.empty()) { usage(); return 1; }
    if (outputPath.empty()) {
        size_t dot = inputPath.find_last_of('.');
        size_t slash = inputPath.find_last_of("/\\");
        bool hasExt = dot != std::string::npos && (slash == std::string::npos || dot > slash);
        outputPath = (hasExt ? inputPath.substr(0, dot) : inputPath) + "_report.txt";
    }

    try {
        Scenario sc = parseScenario(inputPath);

        Planner planner(sc, opt);
        PlanResult plan = planner.run();

        // Bottleneck analysis of the network at t = 0 and after every event.
        std::vector<double> factor0, factorEnd;
        std::vector<bool> open0, openEnd;
        for (const Road& r : sc.roads) factor0.push_back(r.initialFactor);
        for (size_t r = 0; r < sc.roads.size(); ++r) factorEnd.push_back(planner.factorAt(static_cast<int>(r), INT_MAX / 8));
        for (size_t i = 0; i < sc.nodes.size(); ++i) {
            open0.push_back(!sc.shelterClosed[i]);
            openEnd.push_back(planner.shelterOpenAt(static_cast<int>(i), INT_MAX / 8));
        }
        // In reactive mode the planner only learns events as they happen, so
        // the end-of-scenario network is the one after the last event either way.
        FlowAnalysis before = analyzeNetwork(sc, factor0, open0);
        FlowAnalysis after = analyzeNetwork(sc, factorEnd, openEnd);

        std::vector<ZoneAdvice> advice = adviseZones(sc, opt, planner, plan);

        ReportInput in{sc, opt, planner, plan, before, after, !sc.events.empty(), advice};
        std::ostringstream report;
        writeReport(report, in);

        std::ofstream out(outputPath);
        if (!out) throw std::runtime_error("Cannot write report to " + outputPath);
        out << report.str();
        std::cout << report.str() << "Report written to " << outputPath << "\n";

        if (!jsonPath.empty()) {
            std::ofstream json(jsonPath);
            if (!json) throw std::runtime_error("Cannot write JSON to " + jsonPath);
            writeJson(json, in);
            std::cout << "Plan JSON written to " << jsonPath << "\n";
        }
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 1;
    }
    return 0;
}

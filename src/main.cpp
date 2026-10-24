// main.cpp - Command-line entry point for the DEC 2026 evacuation planner.
//
// Usage: evac <scenario.txt> [-o report.txt] [--json plan.json] [--events FILE] [--foresight] [--bpr]
//             [--simulate N [--seed S] [--types wildfire,flood,hurricane]]
//             [--risk-aware [--learn-runs N] [--tune-runs N] [--test-runs N]]
//
// Reads one organizer scenario file, plans the evacuation, and writes the
// routing report to a .txt file (default: <scenario>_report.txt) and stdout.
#include <algorithm>
#include <climits>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "advisor.h"
#include "maxflow.h"
#include "parser.h"
#include "planner.h"
#include "report.h"
#include "risk.h"
#include "simulate.h"

namespace {

void usage() {
    // Keep CLI help in one place so invalid arguments and --help agree.
    std::cerr << "Usage: evac <scenario.txt> [-o report.txt] [--json plan.json] [--events FILE] [--foresight] [--bpr]\n"
                 "            [--simulate N [--seed S] [--types wildfire,flood,hurricane]]\n"
                 "  --simulate N       also run N randomized disasters of each type and write\n"
                 "                     <scenario>_disasters.txt (vulnerable zones + action plan)\n"
                 "  --seed S           random seed for the simulation (default 2026)\n"
                 "  --types LIST       disaster types to simulate (default: all three)\n"
                 "  --risk-aware       learn road/shelter/zone risk from simulated disasters, tune the\n"
                 "                     weights, test on held-out disasters (<scenario>_riskaware.txt) and\n"
                 "                     plan with the weights if they generalise\n"
                 "  --learn-runs N, --tune-runs N, --test-runs N   runs per disaster type (30, 15, 30)\n"
                 "  --json FILE        also write the plan as JSON for docs/viewer.html\n"
                 "  --events FILE      add live incidents, one per line: '<minute> | road | A-B | Closed',\n"
                 "                     '<minute> | shelter | <name> | closed' or '<minute> | people | <node> | <n>'\n"
                 "  --foresight        plan knowing every future event (default: react when they occur)\n"
                 "  --bpr              add congestion delay as roads fill (BPR curve)\n"
                 "Team assumptions can be set in the scenario file: CAR_OCCUPANCY (6), CAR_ACCESS (85%),\n"
                 "TENT_CAR_SHARE (10%), TENT_CAPACITY (4), EMS_VEHICLES_PER_SHELTER (2),\n"
                 "EMS_VEHICLE_CAPACITY (10), EMS_LOAD_TIME (5). Town-generator files (input.txt) are also read.\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::string inputPath, outputPath, jsonPath, eventsPath;
    PlannerOptions opt;
    SimOptions sim;
    bool simulate = false, riskAware = false;
    RiskOptions riskOpts;
    // Parse switches and retain the first positional argument as the scenario.
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-o" && i + 1 < argc) outputPath = argv[++i];
        else if (a == "--json" && i + 1 < argc) jsonPath = argv[++i];
        else if (a == "--events" && i + 1 < argc) eventsPath = argv[++i];
        else if (a == "--foresight") opt.foresight = true;
        else if (a == "--simulate" && i + 1 < argc) { simulate = true; sim.runs = std::max(1, std::atoi(argv[++i])); }
        else if (a == "--seed" && i + 1 < argc) sim.seed = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--risk-aware") riskAware = true;
        else if (a == "--learn-runs" && i + 1 < argc) riskOpts.learnRuns = std::max(1, std::atoi(argv[++i]));
        else if (a == "--tune-runs" && i + 1 < argc) riskOpts.tuneRuns = std::max(1, std::atoi(argv[++i]));
        else if (a == "--test-runs" && i + 1 < argc) riskOpts.testRuns = std::max(1, std::atoi(argv[++i]));
        else if (a == "--types" && i + 1 < argc) {
            sim.types.clear();
            std::stringstream list(argv[++i]);
            for (std::string t; std::getline(list, t, ',');) {
                if (t == "wildfire" || t == "flood" || t == "hurricane") sim.types.push_back(t);
                else { std::cerr << "Unknown disaster type '" << t << "'\n"; return 1; }
            }
            if (sim.types.empty()) { usage(); return 1; }
        }
        else if (a == "--bpr") opt.bpr = true;
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (inputPath.empty() && a[0] != '-') inputPath = a;
        else { usage(); return 1; }
    }
    if (inputPath.empty()) { usage(); return 1; }
    // Derive sibling output paths from the input name, preserving dots in folders.
    size_t dot = inputPath.find_last_of('.');
    size_t slash = inputPath.find_last_of("/\\");
    bool hasExt = dot != std::string::npos && (slash == std::string::npos || dot > slash);
    const std::string stem = hasExt ? inputPath.substr(0, dot) : inputPath;
    if (outputPath.empty()) outputPath = stem + "_report.txt";

    try {
        Scenario sc = parseScenario(inputPath);
        if (!eventsPath.empty()) readEventsFile(sc, eventsPath);

        // Optional learning is done before the scenario plan; only weights that
        // generalize to held-out disasters are passed to the planner.
        RiskModel riskModel;
        if (riskAware) {
            riskOpts.seed = sim.seed;
            riskOpts.types = sim.types;
            std::ostringstream riskReport;
            riskModel = trainRiskAware(sc, opt, riskOpts, riskReport);
            const std::string riskPath = stem + "_riskaware.txt";
            std::ofstream riskOut(riskPath);
            if (!riskOut) throw std::runtime_error("Cannot write risk-aware report to " + riskPath);
            riskOut << riskReport.str();
            std::cout << riskReport.str() << "Risk-aware evaluation written to " << riskPath << "\n\n";
            if (riskModel.active()) opt.risk = &riskModel;
        }

        Planner planner(sc, opt);
        PlanResult plan = planner.run();

        // Compare a static view of the network before any event and after all
        // scheduled events; these bounds supplement rather than replace the plan.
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

        // Derive preventative actions from the completed plan and its bottlenecks.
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

        // This report replaces the scenario's events with independent random
        // disaster events, leaving the ordinary evacuation report unchanged.
        if (simulate) {
            std::ostringstream sim_report;
            PlannerOptions simOpt = opt;
            simOpt.risk = nullptr;  // the simulator always describes the plain planner
            simulateDisasters(sc, simOpt, sim, sim_report);
            const std::string simPath = stem + "_disasters.txt";
            std::ofstream simOut(simPath);
            if (!simOut) throw std::runtime_error("Cannot write simulation report to " + simPath);
            simOut << sim_report.str();
            std::cout << "\n" << sim_report.str() << "Disaster simulation written to " << simPath << "\n";
        }
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 1;
    }
    return 0;
}

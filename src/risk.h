// risk.h - Risk-aware planning: learn which roads, shelters and zones fail
// in simulated disasters, and feed that into the real-time greedy planner.
//
// Three disjoint sets of disaster seeds keep the evaluation honest:
//   learn (seed + 101): estimate road closure / shelter loss probabilities and
//                       zone vulnerability with the plain planner;
//   tune  (seed + 202): choose the three weights by coordinate search;
//   test  (seed):       held-out disasters (the same ones --simulate uses),
//                       plain planner vs risk-aware, plus the plain scenario.
#pragma once

#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

#include "model.h"
#include "planner.h"

struct RiskModel {
    // Learned probabilities/scores indexed by road or node, then tuned costs
    // in minutes that the route search applies to those risks.
    std::vector<double> roadClose;    // per road: share of learning runs in which it closed
    std::vector<double> shelterLoss;  // per node: share of runs in which the shelter was lost
    std::vector<double> zoneVuln;     // per node: vulnerability score 0..1 (worst disaster type)
    double routeWeight = 0;   // minutes added per road on a route, x its closure probability
    double shelterWeight = 0; // minutes added for a destination shelter, x its loss probability
    double emsWeight = 0;     // minutes an EMS pickup counts as closer, x its zone's vulnerability
    int learnedRuns = 0;
    bool active() const { return routeWeight > 0 || shelterWeight > 0 || emsWeight > 0; }
};

struct RiskOptions {
    int learnRuns = 30;   // per disaster type
    int tuneRuns = 15;    // per disaster type
    int testRuns = 30;    // per disaster type
    uint32_t seed = 2026;
    std::vector<std::string> types = {"wildfire", "flood", "hurricane"};
    int horizonMin = 180;
    std::vector<double> grid = {0, 5, 10, 20, 40};
};

// Learns probabilities, tunes the weights, evaluates on held-out disasters and
// writes the risk-aware report. Returns active weights only if held-out results
// improve the objective; otherwise returns an inactive (zero-weight) model.
RiskModel trainRiskAware(const Scenario& base, const PlannerOptions& opt, const RiskOptions& ro, std::ostream& report);

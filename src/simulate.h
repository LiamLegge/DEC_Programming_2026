// simulate.h - Disaster scenario simulator: many randomized wildfires, floods
// and hurricanes on the same network, aggregated into zone vulnerability and
// a pre-disaster action plan.
//
// Each disaster type is a template that turns a random seed into timed events
// (roads Reduced / Hazardous / Closed, shelters closing). Disasters spread over
// the road network itself: "distance" is free-flow travel time from a random
// epicentre, scaled to 0..1, so the same templates work on files with or
// without coordinates. Every run is planned exactly like a live emergency
// (reactive by default), then graded zone by zone with the advisor.
#pragma once

#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

#include "model.h"
#include "planner.h"

struct SimOptions {
    int runs = 50;                 // randomized runs per disaster type
    uint32_t seed = 2026;          // same seed -> same disasters (and same as the viewer)
    std::vector<std::string> types = {"wildfire", "flood", "hurricane"};
    int horizonMin = 180;          // disasters only act within this window
    int whatIfZones = 3;           // top zones whose "station EMS vans" action is tested
};

// Mulberry32: a small deterministic generator, mirrored bit-for-bit in the
// viewer so identical seeds produce identical simulated events.
class Rng {
public:
    explicit Rng(uint32_t seed) : a_(seed) {}
    uint32_t next();
    double uniform() { return next() / 4294967296.0; }
    double uniform(double lo, double hi) { return lo + (hi - lo) * uniform(); }

private:
    uint32_t a_;
};

// Derives an independent deterministic seed for one type/run pair.
uint32_t runSeed(uint32_t seed, int type, int run);

// Timed events for one randomized disaster on the base network, sorted by
// time. `description` gets a one-line summary (where it starts, how fast).
std::vector<Event> generateDisaster(const Scenario& base, const std::string& type, uint32_t seed, int horizonMin,
                                   std::string& description);

// Runs every disaster type so.runs times and writes the simulation report.
void simulateDisasters(const Scenario& base, const PlannerOptions& opt, const SimOptions& so, std::ostream& out);

// planner.h - Capacity Constrained Route Planner (CCRP) with event replanning.
//
// Time is split into 1-minute slots. Every road direction can admit a limited
// number of vehicles per slot (its veh/hr capacity spread over the hour, scaled
// by the road's condition at that minute). The planner repeatedly finds, over
// all groups still waiting, the path that reaches an open shelter with spare
// room the earliest, sends as many vehicles down it as every slot on the path
// allows, and reserves that capacity. This is the CCRP heuristic of Lu, George
// and Shekhar (2005).
//
// In reactive mode (the default) events are not known in advance: the plan is
// made with current conditions, and when an event fires at time T every trip
// leg that has not started by T is cancelled and re-planned from wherever the
// vehicles are at T.
#pragma once

#include <string>
#include <vector>

#include "model.h"

struct PlannerOptions {
    bool foresight = false;       // plan with all future events known from t = 0
    bool bpr = false;             // slow roads down as they fill (BPR curve)
    bool sharedCapacity = false;  // both directions of a road share one capacity
    int horizonMin = 7 * 24 * 60; // give up on trips that cannot finish within this
    double bprAlpha = 0.15;
    double bprBeta = 4.0;
    double tentOwnerFraction = 0.10;
    int tentCapacity = 4;
};

// One road traversal by a convoy.
struct Leg {
    int road = -1;
    int from = -1, to = -1;  // node ids, in travel direction
    int enter = 0;           // minute the vehicles enter the road
    int exit = 0;            // minute they reach `to`
};

// A group of vehicles that travel together. While pending it waits at `node`
// from minute `ready`; once committed it has a full path to `shelter`.
struct Convoy {
    int origin = -1;          // node the people started at
    int start = 0;            // minute they became ready at the origin
    int node = -1;            // current node while pending
    int ready = 0;            // minute available at `node` while pending
    long long vehicles = 0;
    long long people = 0;
    long long tentOwners = 0;
    std::vector<Leg> legs;    // legs already travelled / planned
    int shelter = -1;         // destination once committed
    int arrival = -1;         // minute of arrival at the shelter
};

struct EventLog {
    int time = 0;
    std::string text;
    long long vehiclesReplanned = 0;
};

struct PlanResult {
    std::vector<Convoy> committed;   // groups with a complete trip to a shelter
    std::vector<Convoy> stranded;    // groups the planner could not place
    std::vector<long long> shelterUsed;
    std::vector<long long> shelterTentOwners;
    std::vector<EventLog> events;
    int completionMin = 0;           // latest arrival among committed groups
};

class Planner {
public:
    Planner(const Scenario& sc, const PlannerOptions& opt);

    // Runs the full evacuation (including events) and returns the plan.
    PlanResult run();

    // --- Queries used by the report, valid after run() ---
    int channelCount() const { return static_cast<int>(usage_.size()); }
    int channelOf(int road, int fromNode) const;
    int roadOfChannel(int ch) const { return opt_.sharedCapacity ? ch : ch / 2; }
    int slotCapacity(int road, int t) const;      // vehicles allowed to enter in minute t
    int used(int ch, int t) const;                // vehicles that entered in minute t
    int usageLength(int ch) const { return static_cast<int>(usage_[ch].size()); }
    double factorAt(int road, int t) const;       // condition multiplier in force at minute t
    bool shelterOpenAt(int node, int t) const { return t < closedFrom_[node]; }
    int shelterClosedFrom(int node) const { return closedFrom_[node]; }
    const std::vector<std::pair<int, double>>& schedule(int road) const { return sched_[road]; }

private:
    struct Path {
        int arrival = -1;
        int shelter = -1;
        std::vector<Leg> legs;
    };

    int earliestEntry(int road, int from, int t) const;
    int travelTime(int road, int ch, int t) const;
    long long vehiclesShelterAccepts(int shelter, const Convoy& c) const;
    static long long peopleFor(const Convoy& c, long long vehicles);
    static long long tentOwnersFor(const Convoy& c, long long people);
    bool findPath(const Convoy& c, Path& best) const;
    void commit(size_t pendingIdx, const Path& p);
    void planPending();
    void applyEvent(const Event& ev, int t, std::vector<std::string>& notes);
    long long releaseFrom(int t);

    const Scenario& sc_;
    PlannerOptions opt_;
    std::vector<std::vector<int>> adj_;                       // node -> incident roads
    std::vector<std::vector<std::pair<int, double>>> sched_;  // road -> (from minute, factor)
    std::vector<int> closedFrom_;                             // shelter node -> closing minute
    std::vector<std::vector<int>> usage_;                     // channel -> vehicles per minute
    std::vector<Convoy> pending_;
    std::vector<Convoy> committed_;
    std::vector<long long> shelterUsed_;
    std::vector<long long> shelterTentOwners_;
    long long populationTotal_ = 0;
    long long tentOwnersTotal_ = 0;
};

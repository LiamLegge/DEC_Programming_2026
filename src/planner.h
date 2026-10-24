// planner.h - Capacity Constrained Route Planner (CCRP) with an EMS fleet
// and event replanning.
//
// Time is split into 1-minute slots. In any minute a road carries traffic
// either one way, getting its full capacity, or both ways, with each
// direction limited to half (the halves always add up to the full slot).
//
// Residents are split into car drivers and people who need an EMS pickup.
// EMS is planned first (it has priority on the roads): the van that frees up
// soonest drives empty to the nearest waiting group, loads, and takes them to
// the earliest-reachable shelter with room. Cars are then routed with CCRP
// (Lu, George and Shekhar, 2005): repeatedly find, over all car groups still
// waiting, the path that reaches an open shelter with room the earliest, send
// as many vehicles as every slot on it allows, and reserve that capacity.
//
// In reactive mode (the default) events are not known in advance: when one
// fires at time T every trip leg that has not started by T is cancelled and
// re-planned from wherever the vehicles are at T.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "model.h"

struct RiskModel;  // risk.h

struct PlannerOptions {
    bool foresight = false;       // plan with all future events known from t = 0
    bool bpr = false;             // slow roads down as they fill (BPR curve)
    int horizonMin = 7 * 24 * 60; // give up on trips that cannot finish within this
    double bprAlpha = 0.15;
    double bprBeta = 4.0;
    const RiskModel* risk = nullptr;  // risk-aware mode: penalties learned from simulated disasters
};

// One road traversal.
struct Leg {
    int road = -1;
    int from = -1, to = -1;  // node ids, in travel direction
    int enter = 0;           // minute the vehicle(s) enter the road
    int exit = 0;            // minute they reach `to`
};

// A group of cars that travel together. While pending it waits at `node`
// from minute `ready`; once committed it has a full path to `shelter`.
struct Convoy {
    int origin = -1;          // node the people started at
    int start = 0;            // minute they became ready at the origin
    int node = -1;            // current node while pending
    int ready = 0;            // minute available at `node` while pending
    long long vehicles = 0;
    long long people = 0;
    long long tents = 0;      // cars in this group carrying a tent
    std::vector<Leg> legs;    // legs already travelled / planned
    int shelter = -1;         // destination once committed
    int arrival = -1;         // minute of arrival at the shelter
};

// One EMS van, based at a shelter.
struct EmsVehicle {
    int home = -1;            // shelter node it starts at
    int number = 0;           // 1, 2, ... within its home shelter
};

// People at one node waiting for an EMS pickup.
struct EmsRequest {
    int node = -1;
    int ready = 0;            // minute they are ready (0, or a population event's time)
    long long people = 0;     // still waiting
    bool blocked = false;     // no shelter reachable from here (retried after events)
};

// One EMS run: drive empty to a pickup, load, drive loaded to a shelter.
struct EmsTrip {
    int vehicle = -1;
    int request = -1;           // index of the EmsRequest served
    int zone = -1;              // pickup node
    long long people = 0;
    int start = 0;              // minute the van set off on this run
    std::vector<Leg> inbound;   // empty run to the pickup
    int pickupStart = 0;        // van arrives at the pickup
    int pickupDone = 0;         // loading finished
    std::vector<Leg> outbound;  // loaded run to the shelter
    int shelter = -1;
    int arrival = -1;
    // Set when an event cut the loaded run short: the van waits at `node`
    // from `ready` with its passengers until it is re-routed.
    bool rerouting = false;
    bool stranded = false;      // loaded but no shelter with room is reachable
    int node = -1, ready = 0;
};

struct EventLog {
    int time = 0;
    std::string text;
    long long vehiclesReplanned = 0;  // cars whose unstarted legs were re-planned
    long long emsTripsReplanned = 0;  // EMS runs cut short and re-planned
};

struct PlanResult {
    std::vector<Convoy> committed;    // car groups with a complete trip to a shelter
    std::vector<Convoy> stranded;     // car groups the planner could not place
    std::vector<EmsVehicle> emsVehicles;
    std::vector<EmsTrip> emsTrips;    // completed EMS runs (and any stranded aboard)
    std::vector<EmsRequest> emsLeft;  // EMS pickups never made
    std::vector<long long> shelterUsed;
    std::vector<long long> shelterTents;  // tents pitched at each shelter
    long long totalCars = 0, totalTents = 0;
    std::vector<EventLog> events;
    int carCompletionMin = 0;         // latest car arrival
    int emsCompletionMin = 0;         // latest EMS drop-off
    int completionMin = 0;            // the later of the two
    // Shelter shortfall: the first planning round in which more people needed a
    // place than were left. Places were then shared in proportion to need.
    bool shortfall = false;
    int shortfallMin = 0;
    long long shortfallDemand = 0, shortfallBeds = 0, shortfallTentPlaces = 0, shortfallEmsQuota = 0;
};

class Planner {
public:
    Planner(const Scenario& sc, const PlannerOptions& opt);

    // Runs the full evacuation (including events) and returns the plan.
    PlanResult run();

    // --- Queries used by the report, valid after run() ---
    int channelCount() const { return static_cast<int>(usage_.size()); }
    int channelOf(int road, int fromNode) const { return 2 * road + dirOf(road, fromNode); }
    static int roadOfChannel(int ch) { return ch / 2; }
    int slotCapacity(int road, int t) const;      // road's full capacity in minute t
    int effectiveCapacity(int ch, int t) const;   // this direction's limit given the other's use
    int used(int ch, int t) const;                // vehicles that entered in minute t
    int usageLength(int ch) const { return static_cast<int>(usage_[ch].size()); }
    double factorAt(int road, int t) const;       // condition multiplier in force at minute t
    bool shelterOpenAt(int node, int t) const { return t < closedFrom_[node]; }
    int shelterClosedFrom(int node) const { return closedFrom_[node]; }
    const std::vector<std::pair<int, double>>& schedule(int road) const { return sched_[road]; }

private:
    struct Path {
        int arrival = -1;
        int target = -1;
        double cost = 0;      // arrival plus any risk penalties (equals arrival in plain mode)
        std::vector<Leg> legs;
    };
    using TargetFn = std::function<bool(int node, int t)>;
    using PenaltyFn = std::function<double(int node)>;

    int dirOf(int road, int fromNode) const { return fromNode == sc_.roads[road].a ? 0 : 1; }
    int halfSlot(int road, int dir, int t) const;
    int freeSlots(int road, int from, int t) const;
    int earliestEntry(int road, int from, int t) const;
    int travelTime(int road, int ch, int t) const;
    bool earliestPath(int from, int ready, const TargetFn& isTarget, Path& best,
                      const PenaltyFn& targetPenalty = nullptr, double maxBonus = 0) const;
    double roadPenalty(int road) const;
    double shelterPenalty(int node) const;
    double zoneBonus(int node) const;
    void reserve(const std::vector<Leg>& legs, long long vehicles, int sign = 1);
    // Places left at a shelter: its beds plus the tents already pitched there.
    long long shelterRoom(int shelter) const {
        return sc_.shelterCapacity[shelter] + shelterTents_[shelter] * sc_.tentCapacity - shelterUsed_[shelter];
    }

    // Cars
    long long vehiclesShelterAccepts(int shelter, const Convoy& c) const;
    static long long peopleFor(const Convoy& c, long long vehicles);
    static long long tentsFor(const Convoy& c, long long vehicles);
    void commit(size_t pendingIdx, const Path& p);
    void planCars();

    // EMS
    bool addPopulation(int node, int t, long long people);
    void assignInitialTents();
    void planEms();
    void shareShelterPlaces(int t);
    void planRound(int t);

    // Events
    void applyEvent(const Event& ev, int t, std::vector<std::string>& notes);
    long long releaseFrom(int t, long long& emsReleased);

    const Scenario& sc_;
    PlannerOptions opt_;
    std::vector<std::vector<int>> adj_;                       // node -> incident roads
    std::vector<std::vector<std::pair<int, double>>> sched_;  // road -> (from minute, factor)
    std::vector<int> closedFrom_;                             // shelter node -> closing minute
    std::vector<std::vector<int>> usage_;                     // 2*road+dir -> vehicles per minute
    std::vector<Convoy> pending_;
    std::vector<Convoy> committed_;
    std::vector<long long> shelterUsed_;
    std::vector<long long> shelterTents_;
    long long carsTotal_ = 0, tentsTotal_ = 0;  // running totals for tent apportionment
    long long emsQuota_ = -1, emsPlaced_ = 0;   // EMS share of scarce places this round (-1 = no limit)
    bool shortfall_ = false;
    int shortfallMin_ = 0;
    long long shortfallDemand_ = 0, shortfallBeds_ = 0, shortfallTentPlaces_ = 0, shortfallEmsQuota_ = 0;

    std::vector<EmsVehicle> vans_;
    std::vector<int> vanNode_, vanReady_;     // where/when each van is next free
    std::vector<bool> vanRetired_, vanBusy_;  // can't reach anyone / carrying re-routed passengers
    std::vector<EmsRequest> requests_;
    std::vector<EmsTrip> trips_;
};

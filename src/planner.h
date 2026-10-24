// planner.h - Capacity Constrained Route Planner (CCRP) with an EMS fleet
// and event replanning.
//
// Time is split into 1-minute slots. In any minute a road carries traffic
// either one way, getting its full capacity, or both ways, with each
// direction limited to half (the halves always add up to the full slot).
// Node and road fields are indices into the Scenario; all times are minutes
// from the start of the evacuation, and capacities count vehicles or people
// as indicated by each field.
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
    double bprAlpha = 0.15;       // coefficient in the BPR congestion formula
    double bprBeta = 4.0;          // exponent in the BPR congestion formula
    const RiskModel* risk = nullptr;  // risk-aware mode: penalties learned from simulated disasters
};

// A group's traversal of one road in one direction during a time interval.
struct Leg {
    int road = -1;            // index of the physical, undirected road
    int from = -1, to = -1;  // node ids, in travel direction
    int enter = 0;           // minute the vehicle(s) enter the road
    int exit = 0;            // minute they reach `to`
};

// A group of cars that travel together. Pending groups wait at `node` from
// `ready`; committed groups have a planned route to `shelter`. The origin and
// start fields remain the original pickup location/time after replanning.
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

// One EMS van, based at a shelter or explicitly stationed node.
struct EmsVehicle {
    int home = -1;            // shelter node it starts at
    int number = 0;           // 1, 2, ... within its home shelter
};

// People at one node waiting for an EMS pickup. Blocked requests are retried
// when a later event could make a shelter reachable.
struct EmsRequest {
    int node = -1;
    int ready = 0;            // minute they are ready (0, or a population event's time)
    long long people = 0;     // still waiting
    bool blocked = false;     // no shelter reachable from here (retried after events)
};

// One EMS run: travel empty to a pickup, load passengers, then travel to a
// shelter. If an event interrupts the loaded leg, node/ready track the
// passengers' current location and earliest time they can be re-routed.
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
    int time = 0;                 // event time in minutes after evacuation start
    std::string text;
    long long vehiclesReplanned = 0;  // cars whose unstarted legs were re-planned
    long long emsTripsReplanned = 0;  // EMS runs cut short and re-planned
};

// One zone's fair share of scarce shelter places.
struct ZoneShare {
    int node = -1;
    long long people = 0;  // people from this zone still needing a place
    long long places = 0;  // places reserved for them (cars + EMS)
};

struct PlanResult {
    // Final categorized groups, vehicle trips, and counts produced by run().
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
    long long shortfallDemand = 0, shortfallBeds = 0, shortfallTentPlaces = 0;
    double shortfallShare = 0;              // share of each zone's people given a place
    std::vector<ZoneShare> shortfallZones;
};

class Planner {
public:
    Planner(const Scenario& sc, const PlannerOptions& opt);

    // Runs the full evacuation (including events) and returns the plan.
    PlanResult run();

    // --- Queries used by the report; use after run() to inspect reservations
    // and the final condition schedules. ---
    int channelCount() const { return static_cast<int>(usage_.size()); }
    // Each physical road has two channels: 2*road is a->b and 2*road+1 is b->a.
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
    // Best route found by earliestPath. Cost may include risk preferences;
    // arrival always remains the physical time at the destination.
    struct Path {
        int arrival = -1;
        int target = -1;
        double cost = 0;      // arrival plus any risk penalties (equals arrival in plain mode)
        std::vector<Leg> legs;
    };
    using TargetFn = std::function<bool(int node, int t)>;
    using PenaltyFn = std::function<double(int node)>;

    int dirOf(int road, int fromNode) const { return fromNode == sc_.roads[road].a ? 0 : 1; }
    // Capacity available to one direction when traffic also uses the reverse
    // direction, and the remaining slots after existing reservations.
    int halfSlot(int road, int dir, int t) const;
    int freeSlots(int road, int from, int t) const;
    // Finds the next minute with a free vehicle slot, accounting for road
    // schedules, direction sharing, and traffic already reserved by the plan.
    int earliestEntry(int road, int from, int t) const;
    // Travel duration at a departure time (including BPR congestion if enabled).
    int travelTime(int road, int ch, int t) const;
    // Finds a time/capacity-feasible route to any target accepted by isTarget.
    bool earliestPath(int from, int ready, const TargetFn& isTarget, Path& best,
                      const PenaltyFn& targetPenalty = nullptr, double maxBonus = 0) const;
    // Risk-aware adjustments affect route/shelter preference, not capacity.
    double roadPenalty(int road) const;
    double shelterPenalty(int node) const;
    double zoneBonus(int node) const;
    // Add or remove a route's vehicle reservations; sign=-1 rolls back a route.
    void reserve(const std::vector<Leg>& legs, long long vehicles, int sign = 1);
    // Places left at a shelter: its beds plus the tents already pitched there.
    long long shelterRoom(int shelter) const {
        return sc_.shelterCapacity[shelter] + shelterTents_[shelter] * sc_.tentCapacity - shelterUsed_[shelter];
    }

    // Cars: determine how many vehicles fit, account for their people/tents,
    // commit a route, and repeatedly plan the best available convoy.
    long long vehiclesShelterAccepts(int shelter, const Convoy& c) const;
    long long vehiclesQuotaAllows(const Convoy& c) const;
    static long long peopleFor(const Convoy& c, long long vehicles);
    static long long tentsFor(const Convoy& c, long long vehicles);
    void commit(size_t pendingIdx, const Path& p);
    void planCars();

    // EMS: accept new arrivals, apportion tent cars, dispatch vans, and share
    // constrained shelter places during each planning round.
    bool addPopulation(int node, int t, long long people);
    void assignInitialTents();
    void planEms();
    void shareShelterPlaces(int t);
    void planRound(int t);

    // Events: apply condition/population changes and release trips whose
    // unstarted legs must be reconsidered after the change.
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
    // Fair shares of scarce places this round, per zone (origin node).
    bool quotasOn_ = false;
    std::vector<long long> carQuotaLeft_, emsQuotaLeft_;
    bool shortfall_ = false;
    int shortfallMin_ = 0;
    long long shortfallDemand_ = 0, shortfallBeds_ = 0, shortfallTentPlaces_ = 0;
    double shortfallShare_ = 0;
    std::vector<ZoneShare> shortfallZones_;

    std::vector<EmsVehicle> vans_;
    std::vector<int> vanNode_, vanReady_;     // where/when each van is next free
    std::vector<bool> vanRetired_, vanBusy_;  // can't reach anyone / carrying re-routed passengers
    std::vector<EmsRequest> requests_;
    std::vector<EmsTrip> trips_;
};

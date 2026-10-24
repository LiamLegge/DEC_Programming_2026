// planner.cpp - CCRP evacuation planner with an EMS fleet. See planner.h.
#include "planner.h"

#include "risk.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <queue>
#include <sstream>

namespace {
const int INF = INT_MAX / 4;
}

Planner::Planner(const Scenario& sc, const PlannerOptions& opt) : sc_(sc), opt_(opt) {
    // Build node-to-road adjacency and initialize each road's condition
    // timeline. Traffic usage is kept separately for each travel direction.
    const int n = static_cast<int>(sc.nodes.size());
    const int m = static_cast<int>(sc.roads.size());
    adj_.assign(n, {});
    sched_.assign(m, {});
    for (int r = 0; r < m; ++r) {
        adj_[sc.roads[r].a].push_back(r);
        adj_[sc.roads[r].b].push_back(r);
        sched_[r].push_back({0, sc.roads[r].initialFactor});
    }
    closedFrom_.assign(n, INF);
    for (int i = 0; i < n; ++i)
        if (sc.shelterClosed[i]) closedFrom_[i] = 0;
    usage_.assign(2 * m, {});
    shelterUsed_.assign(n, 0);
    shelterTents_.assign(n, 0);

    // EMS vans are stationed at every shelter that is open at the start.
    for (int i = 0; i < n; ++i) {
        if (!sc.isShelter[i] || sc.shelterClosed[i]) continue;
        for (int k = 1; k <= sc.emsPerShelter; ++k) {
            vans_.push_back({i, k});
            vanNode_.push_back(i);
            vanReady_.push_back(0);
        }
    }
    // Vans stationed in zones ahead of time (EMS_STATIONED, or the advisor's what-ifs).
    for (int i = 0; i < n; ++i) {
        int already = 0;
        for (const EmsVehicle& v : vans_) already += v.home == i;
        for (int k = 1; k <= sc.emsStationed[i]; ++k) {
            vans_.push_back({i, already + k});
            vanNode_.push_back(i);
            vanReady_.push_back(0);
        }
    }
    vanRetired_.assign(vans_.size(), false);
    vanBusy_.assign(vans_.size(), false);
}

double Planner::factorAt(int road, int t) const {
    // Schedules are chronological; walking backward finds the last condition
    // change that has taken effect by minute t.
    const auto& s = sched_[road];
    for (auto it = s.rbegin(); it != s.rend(); ++it)
        if (it->first <= t) return it->second;
    return s.front().second;
}

// The hourly capacity is spread over the hour so that any 60 consecutive
// minutes at a constant condition admit exactly capacity x factor vehicles.
int Planner::slotCapacity(int road, int t) const {
    double rate = sc_.roads[road].capacityVehHr * factorAt(road, t);
    return static_cast<int>(std::floor(rate * (t + 1) / 60.0 + 1e-9) - std::floor(rate * t / 60.0 + 1e-9));
}

// Each direction's share of the slot when the road runs both ways. Direction 0
// gets the half-rate pattern and direction 1 the remainder, so the two always
// add up to the full slot and each gets 50% over an hour.
int Planner::halfSlot(int road, int dir, int t) const {
    double half = sc_.roads[road].capacityVehHr * factorAt(road, t) / 2.0;
    int h0 = static_cast<int>(std::floor(half * (t + 1) / 60.0 + 1e-9) - std::floor(half * t / 60.0 + 1e-9));
    return dir == 0 ? h0 : slotCapacity(road, t) - h0;
}

int Planner::used(int ch, int t) const {
    return t >= 0 && t < static_cast<int>(usage_[ch].size()) ? usage_[ch][t] : 0;
}

// One-way minute: full capacity. Two-way minute: half each.
int Planner::effectiveCapacity(int ch, int t) const {
    int road = ch / 2, dir = ch % 2;
    return used(2 * road + 1 - dir, t) > 0 ? halfSlot(road, dir, t) : slotCapacity(road, t);
}

// How many more vehicles may enter `road` from `from` in minute t. Adding the
// first vehicle against existing traffic turns the minute two-way, which is
// only allowed if the other direction is still within its half.
int Planner::freeSlots(int road, int from, int t) const {
    int dir = dirOf(road, from);
    int mine = used(2 * road + dir, t), other = used(2 * road + 1 - dir, t);
    if (other == 0) return slotCapacity(road, t) - mine;
    if (other > halfSlot(road, 1 - dir, t)) return 0;
    return std::max(0, halfSlot(road, dir, t) - mine);
}

// First minute >= t at which at least one more vehicle may enter the road,
// or INF if the road stays closed for good.
int Planner::earliestEntry(int road, int from, int t) const {
    const int lastChange = sched_[road].back().first;
    for (int k = t; k < opt_.horizonMin; ++k) {
        if (k >= lastChange && factorAt(road, k) <= 0) return INF;
        if (freeSlots(road, from, k) > 0) return k;
    }
    return INF;
}

// Minutes to traverse the road when entering at minute t. With BPR enabled the
// free-flow time grows with how full this direction was over the preceding
// hour: t = t0 * (1 + alpha * (v/c)^beta).
int Planner::travelTime(int road, int ch, int t) const {
    const int t0 = sc_.roads[road].travelMin;
    if (!opt_.bpr) return t0;
    long long vol = 0, cap = 0;
    for (int k = std::max(0, t - 59); k <= t; ++k) {
        vol += used(ch, k);
        cap += effectiveCapacity(ch, k);
    }
    double ratio = cap > 0 ? static_cast<double>(vol) / cap : 0.0;
    return static_cast<int>(std::lround(t0 * (1 + opt_.bprAlpha * std::pow(ratio, opt_.bprBeta))));
}

// Risk-aware penalties (all zero in plain mode).
double Planner::roadPenalty(int road) const {
    return opt_.risk ? opt_.risk->routeWeight * opt_.risk->roadClose[road] : 0.0;
}
double Planner::shelterPenalty(int node) const {
    return opt_.risk ? opt_.risk->shelterWeight * opt_.risk->shelterLoss[node] : 0.0;
}
double Planner::zoneBonus(int node) const {
    return opt_.risk ? opt_.risk->emsWeight * opt_.risk->zoneVuln[node] : 0.0;
}

// Time-dependent Dijkstra from `from` at minute `ready`. A label's cost is
// its arrival time plus the risk penalties of the roads used (so in plain
// mode cost = arrival). Vehicles may wait at a node for road space, so a full
// road means a later departure, not a dead end. Returns the target with the
// lowest cost + targetPenalty; targetPenalty may be negative down to
// -maxBonus, so the search continues until no cheaper target can remain. In
// plain mode this is the first target reached, exactly as in CCRP.
bool Planner::earliestPath(int from, int ready, const TargetFn& isTarget, Path& best,
                           const PenaltyFn& targetPenalty, double maxBonus) const {
    const int n = static_cast<int>(sc_.nodes.size());
    std::vector<double> cost(n, 1e18);
    std::vector<int> time(n, INF);
    std::vector<Leg> pred(n);
    using Item = std::pair<double, int>;  // (cost, node)
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> pq;
    cost[from] = ready;
    time[from] = ready;
    pq.push({static_cast<double>(ready), from});
    bool found = false;

    // `cost` includes road penalties, while `time` remains the real arrival
    // time used to evaluate closures, capacity slots, and target eligibility.
    while (!pq.empty()) {
        auto [c, u] = pq.top();
        pq.pop();
        if (c > cost[u]) continue;
        if (found && c - maxBonus >= best.cost) break;
        const int t = time[u];
        if (isTarget(u, t)) {
            double value = c + (targetPenalty ? targetPenalty(u) : 0.0);
            if (!found || value < best.cost) {
                found = true;
                best.arrival = t;
                best.target = u;
                best.cost = value;
                best.legs.clear();
                for (int v = u; v != from; v = pred[v].from) best.legs.push_back(pred[v]);
                std::reverse(best.legs.begin(), best.legs.end());
            }
        }
        for (int r : adj_[u]) {
            const Road& road = sc_.roads[r];
            if (road.oneWay && road.a != u) continue;  // one-way: only from a to b
            int v = road.a == u ? road.b : road.a;
            int enter = earliestEntry(r, u, t);
            if (enter >= INF) continue;
            int arrive = enter + travelTime(r, channelOf(r, u), enter);
            // Waiting and travel advance cost by elapsed minutes; road risk is
            // an extra preference only and never changes physical arrival time.
            double nc = c + (arrive - t) + roadPenalty(r);
            if (nc < cost[v] && arrive < opt_.horizonMin) {
                cost[v] = nc;
                time[v] = arrive;
                pred[v] = Leg{r, u, v, enter, arrive};
                pq.push({nc, v});
            }
        }
    }
    return found;
}

// Adds (sign = +1) or removes (sign = -1) vehicles from the reservation table.
void Planner::reserve(const std::vector<Leg>& legs, long long vehicles, int sign) {
    // The same routine reserves a new route or rolls it back after an event.
    for (const Leg& leg : legs) {
        auto& u = usage_[channelOf(leg.road, leg.from)];
        if (static_cast<int>(u.size()) <= leg.enter) u.resize(leg.enter + 1, 0);
        u[leg.enter] += sign * static_cast<int>(vehicles);
    }
}

// ============================== Cars ==============================

// People carried by the first `vehicles` cars of a convoy (the last car of a
// convoy may be partly empty).
long long Planner::peopleFor(const Convoy& c, long long vehicles) {
    // The last car may be partly occupied; rounding preserves integer people
    // while the final full convoy keeps its exact original count.
    if (vehicles >= c.vehicles) return c.people;
    return std::llround(static_cast<double>(vehicles) * c.people / c.vehicles);
}

// Tents carried by the first `vehicles` cars of a convoy (rounded up, so a
// part of the group takes its tents with it).
long long Planner::tentsFor(const Convoy& c, long long vehicles) {
    if (vehicles >= c.vehicles) return c.tents;
    return static_cast<long long>(std::ceil(static_cast<double>(c.tents) * vehicles / c.vehicles - 1e-9));
}

// How many of this convoy's cars the shelter has room for. Tents the cars
// bring are pitched at the shelter, adding tentCapacity places each.
long long Planner::vehiclesShelterAccepts(int shelter, const Convoy& c) const {
    const long long room = shelterRoom(shelter);
    auto fits = [&](long long v) { return peopleFor(c, v) <= room + tentsFor(c, v) * sc_.tentCapacity; };
    if (fits(c.vehicles)) return c.vehicles;
    // No subset can bring more places than all tents in the convoy, giving a
    // safe upper bound for the search starting point.
    const long long most = room + c.tents * sc_.tentCapacity;
    if (most <= 0) return 0;
    long long v = std::min(c.vehicles, static_cast<long long>(std::floor(static_cast<double>(most) * c.vehicles / c.people)));
    while (v > 0 && !fits(v)) --v;
    return v;
}

// Sends as many cars of pending convoy `idx` along `p` as every road slot and
// the shelter allow, and reserves that capacity.
// How many of this convoy's cars its zone's fair share still allows.
long long Planner::vehiclesQuotaAllows(const Convoy& c) const {
    if (!quotasOn_) return c.vehicles;
    const long long left = carQuotaLeft_[c.origin];
    if (left <= 0) return 0;
    if (c.people <= left) return c.vehicles;
    long long v = static_cast<long long>(std::floor(static_cast<double>(left) * c.vehicles / c.people));
    while (v > 0 && peopleFor(c, v) > left) --v;
    return v;
}

void Planner::commit(size_t idx, const Path& p) {
    Convoy& c = pending_[idx];
    long long flow = std::min({c.vehicles, vehiclesShelterAccepts(p.target, c), vehiclesQuotaAllows(c)});
    for (const Leg& leg : p.legs) flow = std::min<long long>(flow, freeSlots(leg.road, leg.from, leg.enter));
    if (flow <= 0) return;  // cannot happen: earliestPath only returns usable paths

    // Split off only the cars that fit both the tightest road slot and this
    // shelter. The remainder stays pending and can be sent on another route.
    Convoy part = c;
    part.vehicles = flow;
    part.people = peopleFor(c, flow);
    part.tents = tentsFor(c, flow);
    part.legs.insert(part.legs.end(), p.legs.begin(), p.legs.end());
    part.shelter = p.target;
    part.arrival = p.arrival;
    reserve(p.legs, flow);
    shelterUsed_[p.target] += part.people;
    shelterTents_[p.target] += part.tents;
    if (quotasOn_) carQuotaLeft_[c.origin] -= part.people;
    committed_.push_back(part);

    c.vehicles -= flow;
    c.people -= part.people;
    c.tents -= part.tents;
    if (c.vehicles <= 0 || c.people <= 0) pending_.erase(pending_.begin() + idx);
}

// Core CCRP loop: always route the car group that can reach safety soonest.
void Planner::planCars() {
    while (!pending_.empty()) {
        int bestIdx = -1;
        Path best;
        for (size_t i = 0; i < pending_.size(); ++i) {
            const Convoy& c = pending_[i];
            if (vehiclesQuotaAllows(c) <= 0) continue;  // this zone has used its fair share this round
            Path p;
            auto isShelterWithRoom = [&](int u, int t) {
                return sc_.isShelter[u] && shelterOpenAt(u, t) && vehiclesShelterAccepts(u, c) > 0;
            };
            auto penalty = [&](int u) { return shelterPenalty(u); };
            if (earliestPath(c.node, c.ready, isShelterWithRoom, p, penalty) && (bestIdx < 0 || p.cost < best.cost)) {
                best = p;
                bestIdx = static_cast<int>(i);
            }
        }
        if (bestIdx < 0) break;  // nobody left can reach a shelter
        commit(bestIdx, best);
    }
}

// ============================== EMS ==============================

// Splits newly-ready residents into a car group and an EMS request. People
// already at an open shelter stay there (they need neither). Returns true if
// a car group was added (it is pending_.back()).
bool Planner::addPopulation(int node, int t, long long people) {
    if (people <= 0) return false;
    // People already at an open shelter stay put; otherwise partition this
    // arrival into car users and an EMS request using the scenario share.
    bool atShelter = sc_.isShelter[node] && shelterOpenAt(node, t);
    long long ems = atShelter ? 0 : sc_.emsShare(people);
    long long cars = people - ems;
    if (cars > 0) {
        Convoy c;
        c.origin = c.node = node;
        c.start = c.ready = t;
        c.people = cars;
        c.vehicles = static_cast<long long>(std::ceil(cars / sc_.occupancy - 1e-9));
        pending_.push_back(c);
    }
    if (ems > 0) requests_.push_back({node, t, ems, false});
    return cars > 0;
}

// Tents: tentCarShare of all cars (rounded down) carry one. Split across the
// initial car groups by largest remainder, so the total is exact and each
// zone gets its fair share.
void Planner::assignInitialTents() {
    std::vector<std::pair<double, size_t>> remainders;
    for (size_t i = 0; i < pending_.size(); ++i) carsTotal_ += pending_[i].vehicles;
    tentsTotal_ = static_cast<long long>(std::floor(carsTotal_ * sc_.tentCarShare + 1e-9));
    long long assigned = 0;
    for (size_t i = 0; i < pending_.size(); ++i) {
        double expected = pending_[i].vehicles * sc_.tentCarShare;
        pending_[i].tents = static_cast<long long>(std::floor(expected + 1e-9));
        assigned += pending_[i].tents;
        remainders.push_back({expected - pending_[i].tents, i});
    }
    // Largest-remainder apportionment makes zone counts sum exactly to the
    // rounded-down overall tent-car total.
    std::sort(remainders.begin(), remainders.end(), [](const auto& a, const auto& b) {
        return a.first == b.first ? a.second < b.second : a.first > b.first;
    });
    for (size_t k = 0; assigned < tentsTotal_ && !remainders.empty(); ++k, ++assigned)
        ++pending_[remainders[k % remainders.size()].second].tents;
}

// EMS dispatch (runs before cars, so EMS has first claim on road capacity):
//   1. vans re-routed by an event with passengers aboard go to a shelter first;
//   2. then the van that is free soonest drives to the waiting group it can
//      reach earliest, loads, and takes them to the earliest-reachable shelter
//      with room. Repeat until nobody is waiting or no van can help.
void Planner::planEms() {
    auto isOpenShelterWithRoom = [&](long long need) {
        return [this, need](int u, int t) { return sc_.isShelter[u] && shelterOpenAt(u, t) && shelterRoom(u) >= need; };
    };

    // First finish re-routing passengers already aboard vans; do not dispatch
    // those vans to a new pickup until the current passengers reach safety.
    for (EmsTrip& trip : trips_) {
        if (!trip.rerouting) continue;
        Path p;
        trip.rerouting = false;
        if (!earliestPath(trip.node, trip.ready, isOpenShelterWithRoom(trip.people), p,
                          [&](int u) { return shelterPenalty(u); })) {
            trip.stranded = true;
            continue;
        }
        reserve(p.legs, 1);
        trip.outbound.insert(trip.outbound.end(), p.legs.begin(), p.legs.end());
        trip.shelter = p.target;
        trip.arrival = p.arrival;
        shelterUsed_[p.target] += trip.people;
        if (quotasOn_) emsQuotaLeft_[trip.zone] -= trip.people;  // passengers aboard are always placed
        vanBusy_[trip.vehicle] = false;
        vanNode_[trip.vehicle] = p.target;
        vanReady_[trip.vehicle] = p.arrival;
    }

    // A van that found nobody eligible earlier may find someone now (e.g. after quotas lift).
    for (size_t i = 0; i < vans_.size(); ++i) vanRetired_[i] = false;

    // Dispatch the earliest-free van repeatedly. Its inbound and loaded legs
    // both reserve a vehicle slot, and loading time delays its departure.
    while (true) {
        int v = -1;
        for (size_t i = 0; i < vans_.size(); ++i)
            if (!vanRetired_[i] && !vanBusy_[i] && (v < 0 || vanReady_[i] < vanReady_[v])) v = static_cast<int>(i);
        // Only groups whose zone still has fair-share places left can be served this round.
        auto eligible = [&](const EmsRequest& r) {
            return r.people > 0 && !r.blocked && (!quotasOn_ || emsQuotaLeft_[r.node] > 0);
        };
        bool anyWaiting = false;
        for (const EmsRequest& r : requests_) anyWaiting |= eligible(r);
        if (v < 0 || !anyWaiting) break;

        // Empty run to the nearest group that is ready by the time the van gets there.
        auto findRequest = [&](int u, int t) {
            int best = -1;
            for (size_t i = 0; i < requests_.size(); ++i) {
                const EmsRequest& r = requests_[i];
                if (r.node == u && eligible(r) && r.ready <= t && (best < 0 || r.ready < requests_[best].ready))
                    best = static_cast<int>(i);
            }
            return best;
        };
        // Risk-aware: a vulnerable zone counts as closer, so it is served first when distances are similar.
        double maxBonus = 0;
        for (const EmsRequest& r : requests_)
            if (eligible(r)) maxBonus = std::max(maxBonus, zoneBonus(r.node));
        Path in;
        if (!earliestPath(vanNode_[v], vanReady_[v], [&](int u, int t) { return findRequest(u, t) >= 0; }, in,
                          [&](int u) { return -zoneBonus(u); }, maxBonus)) {
            // Nobody reachable yet: wait for people who become ready later, or stand down.
            int next = INF;
            for (const EmsRequest& r : requests_)
                if (eligible(r) && r.ready > vanReady_[v]) next = std::min(next, r.ready);
            if (next < INF) vanReady_[v] = next;
            else vanRetired_[v] = true;
            continue;
        }
        int req = findRequest(in.target, in.arrival);
        int pickupDone = in.arrival + sc_.emsLoadMin;

        // Loaded run to the earliest-reachable shelter with any room.
        Path out;
        if (!earliestPath(in.target, pickupDone, isOpenShelterWithRoom(1), out, [&](int u) { return shelterPenalty(u); })) {
            requests_[req].blocked = true;
            continue;
        }
        // A van may take only its seat capacity, the waiting request, available
        // shelter space, and (when active) the remaining fair-share quota.
        long long load = std::min<long long>({static_cast<long long>(sc_.emsCapacity), requests_[req].people,
                                               shelterRoom(out.target)});
        if (quotasOn_) {
            load = std::min(load, emsQuotaLeft_[in.target]);
            emsQuotaLeft_[in.target] -= load;
        }
        reserve(in.legs, 1);
        reserve(out.legs, 1);
        shelterUsed_[out.target] += load;
        requests_[req].people -= load;

        EmsTrip trip;
        trip.vehicle = v;
        trip.request = req;
        trip.zone = in.target;
        trip.people = load;
        trip.start = vanReady_[v];
        trip.inbound = in.legs;
        trip.pickupStart = in.arrival;
        trip.pickupDone = pickupDone;
        trip.outbound = out.legs;
        trip.shelter = out.target;
        trip.arrival = out.arrival;
        trips_.push_back(trip);
        vanNode_[v] = out.target;
        vanReady_[v] = out.arrival;
    }
}

// ============================== Events ==============================

void Planner::applyEvent(const Event& ev, int t, std::vector<std::string>& notes) {
    std::ostringstream os;
    // Update the relevant timeline or add new demand; detailed replanning and
    // capacity rollback happen together in releaseFrom after same-time events.
    if (ev.type == EventType::RoadCondition) {
        int r = sc_.roadIndex(ev.target);
        if (r < 0) {
            notes.push_back("Road " + ev.target + " not found; event ignored");
            return;
        }
        auto& s = sched_[r];
        while (!s.empty() && s.back().first >= t && s.size() > 1) s.pop_back();
        if (s.back().first == t) s.back().second = ev.value;
        else s.push_back({t, ev.value});
        os << "Road " << sc_.roads[r].id << " -> " << ev.label;
    } else if (ev.type == EventType::ShelterClosure) {
        auto it = sc_.nodeIndex.find(ev.target);
        if (it == sc_.nodeIndex.end() || !sc_.isShelter[it->second]) {
            notes.push_back("Shelter " + ev.target + " not found; event ignored");
            return;
        }
        closedFrom_[it->second] = std::min(closedFrom_[it->second], t);
        os << "Shelter " << ev.target << " closed to new arrivals";
    } else {
        auto it = sc_.nodeIndex.find(ev.target);
        long long people = std::llround(ev.value);
        if (it == sc_.nodeIndex.end() || people <= 0) return;
        if (addPopulation(it->second, t, people)) {
            // New cars bring tents in the same proportion (keeping the running total exact).
            Convoy& c = pending_.back();
            carsTotal_ += c.vehicles;
            long long total = static_cast<long long>(std::floor(carsTotal_ * sc_.tentCarShare + 1e-9));
            c.tents = total - tentsTotal_;
            tentsTotal_ = total;
        }
        os << people << " additional people must leave " << ev.target;
    }
    notes.push_back(os.str());
}

// Cancels every leg that has not started by minute t. Car groups and EMS vans
// become pending again at the node where they are (or will be) at minute t.
// Returns the number of cars released; EMS runs released go in emsReleased.
long long Planner::releaseFrom(int t, long long& emsReleased) {
    // --- Cars ---
    long long released = 0;
    std::vector<Convoy> keep;
    // Keep completed trips and groups already committed to their final road.
    // For other car groups, release unstarted reservations and resume from
    // the last node they had reached at event time.
    for (Convoy& c : committed_) {
        size_t j = 0;
        while (j < c.legs.size() && c.legs[j].enter < t) ++j;
        bool shelterLost = c.legs.size() == j && c.legs.empty() && c.arrival >= t && !shelterOpenAt(c.shelter, c.arrival);
        if (j == c.legs.size() && !shelterLost) {
            keep.push_back(c);  // already on its final road (or arrived): let it finish
            continue;
        }
        reserve(std::vector<Leg>(c.legs.begin() + j, c.legs.end()), c.vehicles, -1);
        int arrivedAt = j > 0 ? c.legs[j - 1].exit : c.start;
        c.node = j < c.legs.size() ? c.legs[j].from : c.shelter;
        c.ready = std::max(arrivedAt, t);
        c.legs.resize(j);
        shelterUsed_[c.shelter] -= c.people;
        shelterTents_[c.shelter] -= c.tents;
        c.shelter = c.arrival = -1;
        released += c.vehicles;
        pending_.push_back(c);
    }
    committed_.swap(keep);
    for (Convoy& c : pending_) c.ready = std::max(c.ready, t);

    // --- EMS --- (trips are in dispatch order, so each van's runs are in time order)
    emsReleased = 0;
    std::vector<EmsTrip> keepTrips;
    std::vector<bool> placed(vans_.size(), false);  // van position already set by an earlier cut
    for (EmsTrip& trip : trips_) {
        if (trip.stranded) {  // try again under the new conditions
            trip.stranded = false;
            trip.rerouting = true;
            trip.ready = std::max(trip.ready, t);
            placed[trip.vehicle] = true;
            vanBusy_[trip.vehicle] = true;
            keepTrips.push_back(trip);
            continue;
        }
        const size_t nin = trip.inbound.size(), nout = trip.outbound.size();
        size_t cut = 0;
        while (cut < nin + nout && (cut < nin ? trip.inbound[cut] : trip.outbound[cut - nin]).enter < t) ++cut;
        if (cut == nin + nout) {
            keepTrips.push_back(trip);
            continue;
        }
        ++emsReleased;
        shelterUsed_[trip.shelter] -= trip.people;
        // A van still on its way (or parked at the pickup but not yet loading) has nobody aboard.
        bool loaded = cut >= nin && (nin > 0 || trip.pickupStart < t);
        if (!loaded) {
            // The run is cancelled and the people wait again.
            if (cut < nin) reserve(std::vector<Leg>(trip.inbound.begin() + cut, trip.inbound.end()), 1, -1);
            reserve(trip.outbound, 1, -1);
            requests_[trip.request].people += trip.people;
            if (!placed[trip.vehicle]) {
                placed[trip.vehicle] = true;
                vanNode_[trip.vehicle] = cut < nin ? trip.inbound[cut].from : trip.zone;
                vanReady_[trip.vehicle] = std::max(cut > 0 ? trip.inbound[cut - 1].exit : trip.start, t);
            }
        } else {
            // Passengers aboard: keep the run, re-route the rest of the loaded leg.
            size_t k = cut - nin;
            reserve(std::vector<Leg>(trip.outbound.begin() + k, trip.outbound.end()), 1, -1);
            trip.node = trip.outbound[k].from;
            trip.ready = std::max(k > 0 ? trip.outbound[k - 1].exit : trip.pickupDone, t);
            trip.outbound.resize(k);
            trip.shelter = trip.arrival = -1;
            trip.rerouting = true;
            placed[trip.vehicle] = true;
            vanBusy_[trip.vehicle] = true;
            keepTrips.push_back(trip);
        }
    }
    trips_.swap(keepTrips);
    for (size_t v = 0; v < vans_.size(); ++v) {
        vanReady_[v] = std::max(vanReady_[v], t);
        vanRetired_[v] = false;
    }
    for (EmsRequest& r : requests_) r.blocked = false;
    return released;
}

// When more people still need a place than there could be places (free beds
// in open shelters plus every tent the waiting cars carry), share in
// proportion to need. Tents only exist for cars that get in, so with B free
// beds, car evacuees bringing r tent places per person and k = EMS demand /
// car demand, a fair split admits x = B / (k + 1 - r) car evacuees and k x
// EMS pickups (EMS uses beds only). EMS keeps its priority on the roads.
void Planner::shareShelterPlaces(int t) {
    const int n = static_cast<int>(sc_.nodes.size());
    long long beds = 0;
    std::vector<long long> cars(n, 0), tentPlaces(n, 0), ems(n, 0);
    for (int i = 0; i < n; ++i)
        if (sc_.isShelter[i] && shelterOpenAt(i, t)) beds += std::max(0LL, shelterRoom(i));
    for (const Convoy& c : pending_) {
        cars[c.origin] += c.people;
        tentPlaces[c.origin] += c.tents * sc_.tentCapacity;
    }
    for (const EmsRequest& r : requests_) ems[r.node] += r.people;
    for (const EmsTrip& tr : trips_)
        if (tr.rerouting) ems[tr.zone] += tr.people;
    long long demand = 0, allTents = 0;
    double bedsNeeded = 0;  // beds needed if everyone were admitted (tents cover part of car demand)
    for (int z = 0; z < n; ++z) {
        demand += cars[z] + ems[z];
        allTents += tentPlaces[z];
        bedsNeeded += ems[z] + std::max(0LL, cars[z] - tentPlaces[z]);
    }
    quotasOn_ = false;
    if (demand <= beds + allTents || bedsNeeded <= 0) return;

    // Every zone admits the same share f of its people, cars and EMS alike;
    // admitted cars bring their tents, so f = free beds / beds needed.
    const double f = std::min(1.0, beds / bedsNeeded);
    quotasOn_ = true;
    carQuotaLeft_.assign(n, 0);
    emsQuotaLeft_.assign(n, 0);
    std::vector<ZoneShare> zones;
    for (int z = 0; z < n; ++z) {
        if (cars[z] + ems[z] == 0) continue;
        carQuotaLeft_[z] = static_cast<long long>(std::floor(f * cars[z]));
        emsQuotaLeft_[z] = static_cast<long long>(std::floor(f * ems[z]));
        zones.push_back({z, cars[z] + ems[z], carQuotaLeft_[z] + emsQuotaLeft_[z]});
    }
    if (!shortfall_) {
        shortfall_ = true;
        shortfallMin_ = t;
        shortfallDemand_ = demand;
        shortfallBeds_ = beds;
        shortfallTentPlaces_ = allTents;
        shortfallShare_ = f;
        shortfallZones_ = zones;
    }
}

// One planning round: share scarce places, EMS (road priority), cars, then a
// last EMS pass so places nobody else could use still go to people waiting.
void Planner::planRound(int t) {
    shareShelterPlaces(t);
    planEms();
    planCars();
    quotasOn_ = false;  // leftovers: anyone still waiting may use places nobody else could
    planEms();
    planCars();
}

PlanResult Planner::run() {
    // Create initial car groups and EMS requests before assigning tent cars.
    for (size_t i = 0; i < sc_.nodes.size(); ++i) addPopulation(static_cast<int>(i), 0, sc_.population[i]);
    assignInitialTents();

    std::vector<EventLog> logs;
    size_t e = 0;
    const auto& evs = sc_.events;  // sorted by time in the parser

    // Events at or before t = 0, and every event in foresight mode, are known up front.
    // Foresight applies every known event before the first plan; reactive mode
    // applies only events at or before time zero here.
    while (e < evs.size() && (opt_.foresight || evs[e].time <= 0)) {
        std::vector<std::string> notes;
        applyEvent(evs[e], std::max(0, evs[e].time), notes);
        for (const std::string& n : notes)
            logs.push_back({evs[e].time, n + (opt_.foresight ? " (anticipated in plan)" : ""), 0, 0});
        ++e;
    }
    planRound(0);

    // Reactive mode: replay the remaining events in time order.
    // Process later events in batches so simultaneous changes trigger only one
    // reservation release and one replanning round.
    while (e < evs.size()) {
        int t = evs[e].time;
        std::vector<std::string> notes;
        while (e < evs.size() && evs[e].time == t) applyEvent(evs[e++], t, notes);
        long long emsReleased = 0;
        long long released = releaseFrom(t, emsReleased);
        planRound(t);
        std::string text;
        for (const std::string& n : notes) text += (text.empty() ? "" : "; ") + n;
        logs.push_back({t, text, released, emsReleased});
    }

    // Snapshot planner state for reporting; unresolved requests and stranded
    // passengers remain visible rather than being silently discarded.
    PlanResult res;
    res.committed = committed_;
    res.stranded = pending_;
    res.emsVehicles = vans_;
    res.emsTrips = trips_;
    for (const EmsRequest& r : requests_)
        if (r.people > 0) res.emsLeft.push_back(r);
    res.shelterUsed = shelterUsed_;
    res.shelterTents = shelterTents_;
    res.totalCars = carsTotal_;
    res.totalTents = tentsTotal_;
    res.events = logs;
    for (const Convoy& c : committed_) res.carCompletionMin = std::max(res.carCompletionMin, c.arrival);
    for (const EmsTrip& tr : trips_) res.emsCompletionMin = std::max(res.emsCompletionMin, tr.arrival);
    res.completionMin = std::max(res.carCompletionMin, res.emsCompletionMin);
    res.shortfall = shortfall_;
    res.shortfallMin = shortfallMin_;
    res.shortfallDemand = shortfallDemand_;
    res.shortfallBeds = shortfallBeds_;
    res.shortfallTentPlaces = shortfallTentPlaces_;
    res.shortfallShare = shortfallShare_;
    res.shortfallZones = shortfallZones_;
    return res;
}

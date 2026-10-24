// planner.cpp - CCRP evacuation planner. See planner.h for the approach.
#include "planner.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <functional>
#include <queue>
#include <sstream>

namespace {
const int INF = INT_MAX / 4;
}

Planner::Planner(const Scenario& sc, const PlannerOptions& opt) : sc_(sc), opt_(opt) {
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
    usage_.assign(opt.sharedCapacity ? m : 2 * m, {});
    shelterUsed_.assign(n, 0);
    shelterTentOwners_.assign(n, 0);
}

// Capacity channel for travelling along `road` starting at `fromNode`.
int Planner::channelOf(int road, int fromNode) const {
    if (opt_.sharedCapacity) return road;
    return 2 * road + (fromNode == sc_.roads[road].a ? 0 : 1);
}

double Planner::factorAt(int road, int t) const {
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

int Planner::used(int ch, int t) const {
    return t >= 0 && t < static_cast<int>(usage_[ch].size()) ? usage_[ch][t] : 0;
}

// First minute >= t at which at least one more vehicle may enter the road,
// or INF if the road stays closed for good.
int Planner::earliestEntry(int road, int from, int t) const {
    const int ch = channelOf(road, from);
    const int lastChange = sched_[road].back().first;
    for (int k = t; k < opt_.horizonMin; ++k) {
        if (k >= lastChange && factorAt(road, k) <= 0) return INF;
        if (slotCapacity(road, k) - used(ch, k) > 0) return k;
    }
    return INF;
}

// Minutes to traverse the road when entering at minute t. With BPR enabled the
// free-flow time grows with how full the road was over the preceding hour:
// t = t0 * (1 + alpha * (v/c)^beta).
int Planner::travelTime(int road, int ch, int t) const {
    const int t0 = sc_.roads[road].travelMin;
    if (!opt_.bpr) return t0;
    long long vol = 0, cap = 0;
    for (int k = std::max(0, t - 59); k <= t; ++k) {
        vol += used(ch, k);
        cap += slotCapacity(road, k);
    }
    double ratio = cap > 0 ? static_cast<double>(vol) / cap : 0.0;
    return static_cast<int>(std::lround(t0 * (1 + opt_.bprAlpha * std::pow(ratio, opt_.bprBeta))));
}

// People carried by the first `vehicles` vehicles of a convoy (the last
// vehicle of a convoy may be partly empty).
long long Planner::peopleFor(const Convoy& c, long long vehicles) {
    if (vehicles >= c.vehicles) return c.people;
    return std::llround(static_cast<double>(vehicles) * c.people / c.vehicles);
}

long long Planner::tentOwnersFor(const Convoy& c, long long people) {
    if (people >= c.people) return c.tentOwners;
    if (c.people <= 0) return 0;
    // Keep each tent with a partial convoy while the remainder retains the other owners.
    return static_cast<long long>(std::ceil(static_cast<double>(c.tentOwners) * people / c.people - 1e-9));
}

// How many of this convoy's vehicles the shelter still has room for.
long long Planner::vehiclesShelterAccepts(int shelter, const Convoy& c) const {
    const long long room = sc_.shelterCapacity[shelter] +
                           shelterTentOwners_[shelter] * opt_.tentCapacity -
                           shelterUsed_[shelter];
    long long best = 0;
    for (long long owners = 0; owners <= c.tentOwners; ++owners) {
        const long long maxPeople = room + owners * opt_.tentCapacity;
        if (maxPeople < 0) continue;
        long long vehicles = maxPeople >= c.people
                                ? c.vehicles
                                : static_cast<long long>(std::floor(
                                      (maxPeople + 0.5) * c.vehicles / c.people));
        vehicles = std::min(vehicles, c.vehicles);
        while (vehicles > 0 && peopleFor(c, vehicles) > maxPeople) --vehicles;
        const long long people = peopleFor(c, vehicles);
        const long long actualOwners = tentOwnersFor(c, people);
        const long long capacity = sc_.shelterCapacity[shelter] +
                                   (shelterTentOwners_[shelter] + actualOwners) * opt_.tentCapacity;
        if (shelterUsed_[shelter] + people <= capacity) best = std::max(best, vehicles);
    }
    return best;
}

// Time-dependent Dijkstra: earliest arrival from the convoy's position at any
// open shelter with room for it. Vehicles may wait at a node for road space.
bool Planner::findPath(const Convoy& c, Path& best) const {
    const int n = static_cast<int>(sc_.nodes.size());
    std::vector<int> dist(n, INF);
    std::vector<Leg> pred(n);
    using Item = std::pair<int, int>;  // (time, node)
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> pq;
    dist[c.node] = c.ready;
    pq.push({c.ready, c.node});

    while (!pq.empty()) {
        auto [t, u] = pq.top();
        pq.pop();
        if (t > dist[u]) continue;

        // Nodes pop in arrival order, so the first acceptable shelter is the earliest.
        if (sc_.isShelter[u] && shelterOpenAt(u, t) && vehiclesShelterAccepts(u, c) > 0) {
            best.arrival = t;
            best.shelter = u;
            best.legs.clear();
            for (int v = u; v != c.node; v = pred[v].from) best.legs.push_back(pred[v]);
            std::reverse(best.legs.begin(), best.legs.end());
            return true;
        }

        for (int r : adj_[u]) {
            const Road& road = sc_.roads[r];
            int v = road.a == u ? road.b : road.a;
            int enter = earliestEntry(r, u, t);
            if (enter >= INF) continue;
            int arrive = enter + travelTime(r, channelOf(r, u), enter);
            if (arrive < dist[v] && arrive < opt_.horizonMin) {
                dist[v] = arrive;
                pred[v] = Leg{r, u, v, enter, arrive};
                pq.push({arrive, v});
            }
        }
    }
    return false;
}

// Sends as many vehicles of pending convoy `idx` along `p` as every road slot
// and the shelter allow, and reserves that capacity.
void Planner::commit(size_t idx, const Path& p) {
    Convoy& c = pending_[idx];
    long long flow = std::min(c.vehicles, vehiclesShelterAccepts(p.shelter, c));
    for (const Leg& leg : p.legs) {
        int ch = channelOf(leg.road, leg.from);
        flow = std::min<long long>(flow, slotCapacity(leg.road, leg.enter) - used(ch, leg.enter));
    }
    if (flow <= 0) return;  // cannot happen: findPath only returns usable paths

    Convoy part = c;
    part.vehicles = flow;
    part.people = peopleFor(c, flow);
    part.tentOwners = tentOwnersFor(c, part.people);
    part.legs.insert(part.legs.end(), p.legs.begin(), p.legs.end());
    part.shelter = p.shelter;
    part.arrival = p.arrival;
    for (const Leg& leg : p.legs) {
        int ch = channelOf(leg.road, leg.from);
        if (static_cast<int>(usage_[ch].size()) <= leg.enter) usage_[ch].resize(leg.enter + 1, 0);
        usage_[ch][leg.enter] += static_cast<int>(flow);
    }
    shelterUsed_[p.shelter] += part.people;
    shelterTentOwners_[p.shelter] += part.tentOwners;
    committed_.push_back(part);

    c.vehicles -= flow;
    c.people -= part.people;
    c.tentOwners -= part.tentOwners;
    if (c.vehicles <= 0 || c.people <= 0) pending_.erase(pending_.begin() + idx);
}

// Core CCRP loop: always route the group that can reach safety soonest.
void Planner::planPending() {
    while (!pending_.empty()) {
        int bestIdx = -1;
        Path best;
        for (size_t i = 0; i < pending_.size(); ++i) {
            Path p;
            if (findPath(pending_[i], p) && (bestIdx < 0 || p.arrival < best.arrival)) {
                best = p;
                bestIdx = static_cast<int>(i);
            }
        }
        if (bestIdx < 0) break;  // nobody left can reach a shelter
        commit(bestIdx, best);
    }
}

void Planner::applyEvent(const Event& ev, int t, std::vector<std::string>& notes) {
    std::ostringstream os;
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
        Convoy c;
        c.origin = c.node = it->second;
        c.start = c.ready = t;
        c.people = people;
        c.vehicles = static_cast<long long>(std::ceil(people / sc_.occupancy - 1e-9));
        const long long previousOwners = tentOwnersTotal_;
        populationTotal_ += people;
        tentOwnersTotal_ = static_cast<long long>(std::floor(populationTotal_ * opt_.tentOwnerFraction + 1e-9));
        c.tentOwners = tentOwnersTotal_ - previousOwners;
        pending_.push_back(c);
        os << people << " additional people must leave " << ev.target;
    }
    notes.push_back(os.str());
}

// Cancels every leg that has not started by minute t. Affected groups become
// pending again at the node where they are (or will be) at minute t.
long long Planner::releaseFrom(int t) {
    long long released = 0;
    std::vector<Convoy> keep;
    for (Convoy& c : committed_) {
        size_t j = 0;
        while (j < c.legs.size() && c.legs[j].enter < t) ++j;
        bool shelterLost = c.legs.size() == j && c.legs.empty() && c.arrival >= t && !shelterOpenAt(c.shelter, c.arrival);
        if (j == c.legs.size() && !shelterLost) {
            keep.push_back(c);  // already on its final road (or arrived): let it finish
            continue;
        }
        for (size_t k = j; k < c.legs.size(); ++k) {
            int ch = channelOf(c.legs[k].road, c.legs[k].from);
            usage_[ch][c.legs[k].enter] -= static_cast<int>(c.vehicles);
        }
        int arrivedAt = j > 0 ? c.legs[j - 1].exit : c.start;
        c.node = j < c.legs.size() ? c.legs[j].from : c.shelter;
        c.ready = std::max(arrivedAt, t);
        c.legs.resize(j);
        shelterUsed_[c.shelter] -= c.people;
        shelterTentOwners_[c.shelter] -= c.tentOwners;
        c.shelter = c.arrival = -1;
        released += c.vehicles;
        pending_.push_back(c);
    }
    committed_.swap(keep);
    for (Convoy& c : pending_) c.ready = std::max(c.ready, t);
    return released;
}

PlanResult Planner::run() {
    populationTotal_ = 0;
    for (long long people : sc_.population) populationTotal_ += people;
    tentOwnersTotal_ = static_cast<long long>(
        std::floor(populationTotal_ * opt_.tentOwnerFraction + 1e-9));
    std::vector<long long> ownersByNode(sc_.population.size(), 0);
    std::vector<std::pair<double, size_t>> remainders;
    long long assignedOwners = 0;
    for (size_t i = 0; i < sc_.nodes.size(); ++i) {
        if (sc_.population[i] <= 0) continue;
        const double expectedOwners = sc_.population[i] * opt_.tentOwnerFraction;
        ownersByNode[i] = static_cast<long long>(std::floor(expectedOwners));
        assignedOwners += ownersByNode[i];
        remainders.push_back({expectedOwners - ownersByNode[i], i});
    }
    std::sort(remainders.begin(), remainders.end(), [](const auto& a, const auto& b) {
        return a.first == b.first ? a.second < b.second : a.first > b.first;
    });
    for (long long left = tentOwnersTotal_ - assignedOwners, i = 0; left > 0; --left, ++i)
        ++ownersByNode[remainders[static_cast<size_t>(i) % remainders.size()].second];

    for (size_t i = 0; i < sc_.nodes.size(); ++i) {
        if (sc_.population[i] <= 0) continue;
        Convoy c;
        c.origin = c.node = static_cast<int>(i);
        c.people = sc_.population[i];
        c.tentOwners = ownersByNode[i];
        c.vehicles = static_cast<long long>(std::ceil(c.people / sc_.occupancy - 1e-9));
        pending_.push_back(c);
    }

    std::vector<EventLog> logs;
    size_t e = 0;
    const auto& evs = sc_.events;  // sorted by time in the parser

    // Events at or before t = 0, and every event in foresight mode, are known up front.
    while (e < evs.size() && (opt_.foresight || evs[e].time <= 0)) {
        std::vector<std::string> notes;
        applyEvent(evs[e], std::max(0, evs[e].time), notes);
        for (const std::string& n : notes)
            logs.push_back({evs[e].time, n + (opt_.foresight ? " (anticipated in plan)" : ""), 0});
        ++e;
    }
    planPending();

    // Reactive mode: replay the remaining events in time order.
    while (e < evs.size()) {
        int t = evs[e].time;
        std::vector<std::string> notes;
        while (e < evs.size() && evs[e].time == t) applyEvent(evs[e++], t, notes);
        long long released = releaseFrom(t);
        planPending();
        std::string text;
        for (const std::string& n : notes) text += (text.empty() ? "" : "; ") + n;
        logs.push_back({t, text, released});
    }

    PlanResult res;
    res.committed = committed_;
    res.stranded = pending_;
    res.shelterUsed = shelterUsed_;
    res.shelterTentOwners = shelterTentOwners_;
    res.events = logs;
    for (const Convoy& c : committed_) res.completionMin = std::max(res.completionMin, c.arrival);
    return res;
}

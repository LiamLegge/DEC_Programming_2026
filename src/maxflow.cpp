// maxflow.cpp - Dinic max-flow / min-cut over the road network.
#include "maxflow.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <functional>
#include <queue>

namespace {

// Residual-network implementation of Dinic's algorithm. Each forward arc is
// immediately followed by its zero-capacity reverse arc, so id ^ 1 finds it.
struct Dinic {
    struct Arc { int to; double cap; int road; };
    std::vector<Arc> arcs;
    std::vector<std::vector<int>> g;
    std::vector<int> level, it;

    explicit Dinic(int n) : g(n), level(n), it(n) {}

    void addArc(int u, int v, double cap, int road) {
        // Store the road id only on the forward arc for later min-cut reporting.
        g[u].push_back(static_cast<int>(arcs.size()));
        arcs.push_back({v, cap, road});
        g[v].push_back(static_cast<int>(arcs.size()));
        arcs.push_back({u, 0, road});
    }

    bool bfs(int s, int t) {
        // Build a level graph containing only residual arcs with positive capacity.
        std::fill(level.begin(), level.end(), -1);
        std::queue<int> q;
        level[s] = 0;
        q.push(s);
        while (!q.empty()) {
            int u = q.front();
            q.pop();
            for (int id : g[u])
                if (arcs[id].cap > 1e-9 && level[arcs[id].to] < 0) {
                    level[arcs[id].to] = level[u] + 1;
                    q.push(arcs[id].to);
                }
        }
        return level[t] >= 0;
    }

    double dfs(int u, int t, double f) {
        // Push one blocking-flow path while respecting the BFS level ordering.
        if (u == t) return f;
        for (int& i = it[u]; i < static_cast<int>(g[u].size()); ++i) {
            Arc& a = arcs[g[u][i]];
            if (a.cap > 1e-9 && level[a.to] == level[u] + 1) {
                double d = dfs(a.to, t, std::min(f, a.cap));
                if (d > 1e-9) {
                    a.cap -= d;
                    arcs[g[u][i] ^ 1].cap += d;
                    return d;
                }
            }
        }
        return 0;
    }

    double maxFlow(int s, int t) {
        double total = 0;
        while (bfs(s, t)) {
            std::fill(it.begin(), it.end(), 0);
            while (double f = dfs(s, t, 1e18)) total += f;
        }
        return total;
    }
};

}  // namespace

FlowAnalysis analyzeNetwork(const Scenario& sc, const std::vector<double>& roadFactor,
                            const std::vector<bool>& shelterOpen) {
    const int n = static_cast<int>(sc.nodes.size());
    const int S = n, T = n + 1;
    const double BIG = 1e12;
    FlowAnalysis fa;

    // People who must drive: car owners at non-shelter nodes, plus anyone at a
    // shelter node beyond that shelter's capacity. The rest wait for EMS.
    std::vector<long long> mustTravel(n, 0), needEms(n, 0);
    for (int i = 0; i < n; ++i) {
        if (sc.isShelter[i] && shelterOpen[i]) {
            mustTravel[i] = std::max(0LL, sc.population[i] - sc.shelterCapacity[i]);
        } else {
            needEms[i] = sc.emsShare(sc.population[i]);
            mustTravel[i] = sc.population[i] - needEms[i];
        }
    }

    // Super-source and sink turn multiple origins/destinations into one
    // max-flow problem. Road arcs are directed both ways because roads are
    // physically two-way; the planner separately enforces minute-slot sharing.
    Dinic d(n + 2);
    for (size_t r = 0; r < sc.roads.size(); ++r) {
        double cap = sc.roads[r].capacityVehHr * roadFactor[r];
        if (cap <= 0) continue;
        d.addArc(sc.roads[r].a, sc.roads[r].b, cap, static_cast<int>(r));
        if (!sc.roads[r].oneWay) d.addArc(sc.roads[r].b, sc.roads[r].a, cap, static_cast<int>(r));
    }
    for (int i = 0; i < n; ++i) {
        if (mustTravel[i] > 0) d.addArc(S, i, BIG, -1);
        if (sc.isShelter[i] && shelterOpen[i] && sc.shelterCapacity[i] > 0) d.addArc(i, T, BIG, -1);
    }
    fa.maxFlowVehHr = d.maxFlow(S, T);

    // The residual-reachable set is the source side of a minimum cut. Report
    // original road arcs that cross from that set to its complement.
    std::vector<bool> seen(n + 2, false);
    std::queue<int> q;
    seen[S] = true;
    q.push(S);
    while (!q.empty()) {
        int u = q.front();
        q.pop();
        for (int id : d.g[u])
            if (d.arcs[id].cap > 1e-9 && !seen[d.arcs[id].to]) {
                seen[d.arcs[id].to] = true;
                q.push(d.arcs[id].to);
            }
    }
    for (int u = 0; u < n; ++u) {
        if (!seen[u]) continue;
        for (int id : d.g[u]) {
            const auto& a = d.arcs[id];
            if ((id % 2) == 0 && a.road >= 0 && a.to < n && !seen[a.to] &&
                std::find(fa.cutRoads.begin(), fa.cutRoads.end(), a.road) == fa.cutRoads.end())
                fa.cutRoads.push_back(a.road);
        }
    }

    // Travel bounds, from free-flow shortest paths:
    //  - every car needs at least its zone's shortest trip to a shelter;
    //  - every EMS pickup needs a van to drive in from the nearest base shelter,
    //    load, and drive out to the nearest shelter;
    //  - the fleet as a whole must do every run (each carries one zone's people,
    //    at most emsCapacity), so total van-minutes / vans bounds the EMS finish.
    // Only zones that can reach a shelter count toward the car total.
    double emsVanMinutes = 0;  // total van time needed, for the fleet bound
    for (int src = 0; src < n; ++src) {
        if (mustTravel[src] <= 0 && needEms[src] <= 0) continue;
        std::vector<int> dist(n, INT_MAX);
        using Item = std::pair<int, int>;
        std::priority_queue<Item, std::vector<Item>, std::greater<Item>> pq;
        dist[src] = 0;
        pq.push({0, src});
        while (!pq.empty()) {
            auto [t, u] = pq.top();
            pq.pop();
            if (t > dist[u]) continue;
            for (size_t r = 0; r < sc.roads.size(); ++r) {
                const Road& road = sc.roads[r];
                if (roadFactor[r] <= 0 || (road.a != u && road.b != u) || (road.oneWay && road.a != u)) continue;
                int v = road.a == u ? road.b : road.a;
                if (t + road.travelMin < dist[v]) {
                    dist[v] = t + road.travelMin;
                    pq.push({dist[v], v});
                }
            }
        }
        // `drop` is a legal destination, `base` can dispatch a van, and
        // `anyShelter` is used for the aggregate fleet-work estimate.
        int drop = INT_MAX, base = INT_MAX, anyShelter = INT_MAX;
        for (int s = 0; s < n; ++s) {
            if (dist[s] == INT_MAX) continue;
            if (sc.emsStationed[s] > 0) { base = std::min(base, dist[s]); anyShelter = std::min(anyShelter, dist[s]); }
            if (s == src || !sc.isShelter[s]) continue;
            if (shelterOpen[s] && sc.shelterCapacity[s] > 0) drop = std::min(drop, dist[s]);
            if (!sc.shelterClosed[s] && sc.emsPerShelter > 0) base = std::min(base, dist[s]);
            anyShelter = std::min(anyShelter, dist[s]);
        }
        if (drop == INT_MAX || (needEms[src] > 0 && base == INT_MAX)) {
            fa.unreachable.push_back(src);
            continue;
        }
        if (mustTravel[src] > 0) {
            fa.travelBoundMin = std::max(fa.travelBoundMin, drop);
            fa.vehicles += static_cast<long long>(std::ceil(mustTravel[src] / sc.occupancy - 1e-9));
        }
        if (needEms[src] > 0) {
            fa.emsBoundMin = std::max(fa.emsBoundMin, base + sc.emsLoadMin + drop);
            // Every run starts at a shelter or a van station (where vans park).
            long long runs = (needEms[src] + sc.emsCapacity - 1) / sc.emsCapacity;
            emsVanMinutes += static_cast<double>(runs) * (anyShelter + sc.emsLoadMin + drop);
        }
    }
    int vans = 0;
    for (int s = 0; s < n; ++s) {
        if (sc.isShelter[s] && !sc.shelterClosed[s]) vans += sc.emsPerShelter;
        vans += sc.emsStationed[s];
    }
    fa.emsFleetBoundMin = vans > 0 ? emsVanMinutes / vans : 0;

    fa.flowBoundMin = fa.maxFlowVehHr > 0 ? 60.0 * fa.vehicles / fa.maxFlowVehHr : 0;
    fa.lowerBoundMin = std::max({fa.flowBoundMin, static_cast<double>(fa.travelBoundMin),
                                 static_cast<double>(fa.emsBoundMin), fa.emsFleetBoundMin});
    return fa;
}

double zoneExitFlow(const Scenario& sc, const std::vector<double>& roadFactor, const std::vector<bool>& shelterOpen,
                    int zone, bool unitRoads) {
    const int n = static_cast<int>(sc.nodes.size());
    const int T = n;
    Dinic d(n + 1);
    for (size_t r = 0; r < sc.roads.size(); ++r) {
        if (roadFactor[r] <= 0) continue;
        double cap = unitRoads ? 1.0 : sc.roads[r].capacityVehHr * roadFactor[r];
        d.addArc(sc.roads[r].a, sc.roads[r].b, cap, static_cast<int>(r));
        if (!sc.roads[r].oneWay) d.addArc(sc.roads[r].b, sc.roads[r].a, cap, static_cast<int>(r));
    }
    // The zone itself is the source; every other reachable open shelter is a
    // destination. Unit road capacities make the flow count independent exits.
    for (int i = 0; i < n; ++i)
        if (i != zone && sc.isShelter[i] && shelterOpen[i] && sc.shelterCapacity[i] > 0) d.addArc(i, T, 1e12, -1);
    return d.maxFlow(zone, T);
}

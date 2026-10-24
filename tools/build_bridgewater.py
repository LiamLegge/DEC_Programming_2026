"""Builds the Bridgewater, NS demo scenario from real-world sources.

Writes scenarios/bridgewater/bridgewater.txt (planner case file),
scenarios/bridgewater/bridgewater_geo.json and docs/data/bridgewater_geo.js
(node coordinates and road shapes for the map). Travel times, distances and road shapes come from OSRM
(OpenStreetMap). Populations, capacities and shelters are fixed below with
their sources; rough estimates are fine here, this drives a tech demo.

    python tools/build_bridgewater.py
"""
import json
import os
import urllib.request

OUT = os.path.join(os.path.dirname(__file__), "..", "scenarios", "bridgewater")
DEMO_DATA = os.path.join(os.path.dirname(__file__), "..", "docs", "data", "bridgewater_geo.js")

# id: (name, lat, lon, population, shelter capacity or 0)
# Populations: Statistics Canada 2021 census, summed over the dissemination
# areas nearest each zone (Bridgewater town total 8,790; DA split ~8,350).
# In-town shelters: buildings on Lunenburg County REMO's comfort centre /
# emergency shelter list; beds = ~50% of OSM footprint / 3.7 m2 per cot
# (Red Cross short-term guideline), rounded.
# Reception areas (Lunenburg, Mahone Bay, New Germany, Liverpool): host towns
# where most evacuees stay with family, hotels or a reception centre; capacity
# is a rough guess of what each town can absorb.
NODES = {
    "BW_WEST":     ("Bridgewater West (downtown, south end)", 44.3735, -64.5200, 4890, 0),
    "BW_EAST":     ("Bridgewater East",                        44.3840, -64.5100, 3460, 0),
    "WILEVILLE":   ("Wileville",                                44.3717, -64.5550, 1030, 0),
    "HEBBVILLE":   ("Hebbville",                                44.3459, -64.5454, 1310, 0),
    "CONQUERALL":  ("Conquerall (Hwy 331 south)",                44.3630, -64.4634, 1060, 0),
    "COOKVILLE":   ("Cookville / Pine Grove",                   44.4100, -64.5300, 1570, 0),
    "OAK_HILL":    ("Oak Hill (Hwy 103 Exit 15)",               44.3984, -64.4889,  980, 0),
    "DAYSPRING":   ("Dayspring",                                44.3784, -64.4719,  420, 0),
    "EXIT13":      ("Hwy 103 Exit 13 / Hwy 10",                 44.3950, -64.5320,    0, 0),
    "NSCC":        ("NSCC Lunenburg Campus (shelter)",          44.3707, -64.5293,    0, 1000),
    "LCLC":        ("Lunenburg County Lifestyle Centre",        44.3753, -64.5030,    0, 600),
    "PARK_VIEW":   ("Park View Education Centre",               44.3970, -64.5448,    0, 760),
    "LUNENBURG":   ("Lunenburg (reception)",                    44.3770, -64.3090,    0, 4000),
    "MAHONE_BAY":  ("Mahone Bay (reception)",                   44.4490, -64.3810,    0, 3000),
    "NEW_GERMANY": ("New Germany (reception)",                  44.5550, -64.7180,    0, 2500),
    "LIVERPOOL":   ("Liverpool (reception)",                    44.0400, -64.7170,    0, 4000),
}

# (a, b, road, capacity veh/h). Capacities are rough planning values:
# Hwy 103 (2-lane controlled access) 2000; town arterials 1200; the two
# downtown LaHave bridges (Old Bridge NS 3 + Veterans Memorial NS 325) 1800
# combined; collectors 900; local/rural roads 600.
ROADS = [
    ("HEBBVILLE", "WILEVILLE", "Hwy 103", 2000),
    ("WILEVILLE", "EXIT13", "Hwy 103 (LaHave River bridge)", 2000),
    ("EXIT13", "OAK_HILL", "Hwy 103", 2000),
    ("OAK_HILL", "MAHONE_BAY", "Hwy 103 east", 2000),
    ("HEBBVILLE", "LIVERPOOL", "Hwy 103 west", 2000),
    ("WILEVILLE", "BW_WEST", "Victoria Rd (NS 325)", 900),
    ("HEBBVILLE", "BW_WEST", "Dufferin St (NS 3)", 1200),
    ("BW_WEST", "NSCC", "High St", 900),
    ("NSCC", "WILEVILLE", "Wile Lake Rd", 600),
    ("BW_WEST", "BW_EAST", "Downtown bridges (NS 3 / NS 325)", 1800),
    ("BW_WEST", "PARK_VIEW", "King St (NS 331)", 900),
    ("PARK_VIEW", "WILEVILLE", "Logan Rd", 600),
    ("BW_WEST", "CONQUERALL", "King St / Hwy 331 south", 900),
    ("CONQUERALL", "HEBBVILLE", "Conquerall Rd", 600),
    ("BW_EAST", "EXIT13", "North St (NS 10)", 1200),
    ("EXIT13", "COOKVILLE", "Hwy 10", 1200),
    ("COOKVILLE", "NEW_GERMANY", "Hwy 10 north", 1200),
    ("BW_EAST", "LCLC", "North Park St", 900),
    ("LCLC", "OAK_HILL", "Oakhill Rd", 600),
    ("BW_EAST", "DAYSPRING", "Hwy 3 east", 1200),
    ("LCLC", "DAYSPRING", "Jubilee Rd", 600),
    ("DAYSPRING", "OAK_HILL", "Hwy 325", 600),
    ("DAYSPRING", "LUNENBURG", "Hwy 3 / Hwy 324", 1000),
]


def osrm(a, b):
    la, lb = NODES[a], NODES[b]
    url = (f"https://router.project-osrm.org/route/v1/driving/{la[2]},{la[1]};{lb[2]},{lb[1]}"
           "?overview=simplified&geometries=geojson")
    req = urllib.request.Request(url, headers={"User-Agent": "DEC2026-evac-demo"})
    r = json.load(urllib.request.urlopen(req, timeout=60))["routes"][0]
    return r["distance"] / 1000, r["duration"] / 60, r["geometry"]["coordinates"]


def main():
    os.makedirs(OUT, exist_ok=True)
    zones = {k: v for k, v in NODES.items() if v[3] > 0}
    shelters = {k: v for k, v in NODES.items() if v[4] > 0}
    lines = [
        "# Bridgewater, Nova Scotia - demo scenario (built by tools/build_bridgewater.py)",
        "# Populations: StatCan 2021 census; roads: OpenStreetMap via OSRM; shelters: Lunenburg County REMO list",
        "================================================",
        f"NODES: {len(NODES)}",
        "LOCATIONS: " + ", ".join(NODES),
        "SHELTERS: " + ", ".join(shelters),
        "SHELTER_CAPACITIES: " + ", ".join(f"{k}:{v[4]}" for k, v in shelters.items()),
        "POPULATIONS: " + ", ".join(f"{k}:{v[3]}" for k, v in zones.items()),
        "VEHICLE_OCCUPANCY: 2.5",
        "",
        "# ROAD_ID, DISTANCE_KM, CAPACITY_VEH_HR, TRAVEL_TIME_MIN, CONDITION",
        "ROADS:",
    ]
    geo = {"nodes": {}, "roads": []}
    for k, v in NODES.items():
        geo["nodes"][k] = {"name": v[0], "lat": v[1], "lon": v[2], "population": v[3], "capacity": v[4]}
    for a, b, name, cap in ROADS:
        km, mins, shape = osrm(a, b)
        lines.append(f"{a}-{b}, {km:.1f}, {cap}, {max(1, round(mins))}, Normal")
        geo["roads"].append({"id": f"{a}-{b}", "name": name, "km": round(km, 2), "minutes": round(mins, 1),
                             "capacity": cap, "path": [[round(y, 5), round(x, 5)] for x, y in shape]})
        print(f"{a}-{b}: {km:.1f} km, {mins:.1f} min ({name})")
    with open(os.path.join(OUT, "bridgewater.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    with open(os.path.join(OUT, "bridgewater_geo.json"), "w") as f:
        json.dump(geo, f, indent=1)
    # Same data as a script so docs/demo.html also works when opened from disk.
    with open(DEMO_DATA, "w") as f:
        f.write("window.BRIDGEWATER_GEO = " + json.dumps(geo) + ";\n")


if __name__ == "__main__":
    main()

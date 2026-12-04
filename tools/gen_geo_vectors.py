#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Clive Blackledge
#
# Provenance: independent Python double-precision reference for the geo
# functions: haversine/bearing/destination on the 6,371 km sphere, WGS84
# ECEF/ENU/look angles, the closed-form spherical elevation, and a Vincenty
# (1975) inverse written from the published formulae.
#
# Usage: python3 gen_geo_vectors.py > testdata/golden/app/geo_vectors.csv
import math
import sys

R = 6371000.0
A = 6378137.0
F = 1.0 / 298.257223563
E2 = F * (2.0 - F)
B = A * (1.0 - F)


def rad(d):
    return d / 180.0 * math.pi


def deg(r):
    return r * 180.0 / math.pi


def haversine(lat1, lon1, lat2, lon2):
    p1, p2 = rad(lat1), rad(lat2)
    dp, dl = rad(lat2 - lat1), rad(lon2 - lon1)
    a = math.sin(dp / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl / 2) ** 2
    return R * 2 * math.atan2(math.sqrt(a), math.sqrt(1 - a))


def bearing(lat1, lon1, lat2, lon2):
    p1, p2 = rad(lat1), rad(lat2)
    dl = rad(lon2 - lon1)
    y = math.sin(dl) * math.cos(p2)
    x = math.cos(p1) * math.sin(p2) - math.sin(p1) * math.cos(p2) * math.cos(dl)
    b = deg(math.atan2(y, x))
    if b < 0:
        b += 360.0
    if b >= 360.0:
        b -= 360.0
    return b


def norm_lon(x):
    r = math.fmod(x + 540.0, 360.0)
    if r < 0:
        r += 360.0
    return r - 180.0


def destination(lat, lon, brg, dist):
    h = rad(brg)
    p1 = rad(lat)
    d = dist / R
    p2 = math.asin(math.sin(p1) * math.cos(d) + math.cos(p1) * math.sin(d) * math.cos(h))
    l2 = rad(lon) + math.atan2(math.sin(h) * math.sin(d) * math.cos(p1),
                               math.cos(d) - math.sin(p1) * math.sin(p2))
    return deg(p2), norm_lon(deg(l2))


def ecef(lat, lon, h):
    p, l = rad(lat), rad(lon)
    n = A / math.sqrt(1 - E2 * math.sin(p) ** 2)
    return ((n + h) * math.cos(p) * math.cos(l), (n + h) * math.cos(p) * math.sin(l),
            (n * (1 - E2) + h) * math.sin(p))


def enu(lat0, lon0, h0, lat, lon, h):
    ox, oy, oz = ecef(lat0, lon0, h0)
    px, py, pz = ecef(lat, lon, h)
    dx, dy, dz = px - ox, py - oy, pz - oz
    p, l = rad(lat0), rad(lon0)
    e = -math.sin(l) * dx + math.cos(l) * dy
    n = -math.sin(p) * math.cos(l) * dx - math.sin(p) * math.sin(l) * dy + math.cos(p) * dz
    u = math.cos(p) * math.cos(l) * dx + math.cos(p) * math.sin(l) * dy + math.sin(p) * dz
    return e, n, u


def look(ulat, ulon, uh, tlat, tlon, th):
    e, n, u = enu(ulat, ulon, uh, tlat, tlon, th)
    hz = math.hypot(e, n)
    rng = math.sqrt(hz * hz + u * u)
    el = deg(math.atan2(u, hz))
    az = deg(math.atan2(e, n)) % 360.0
    return el, az, rng


def el_sph(d, h1, h2):
    t = d / R
    r2 = R + h2
    # r2 cos t - (R + h1), written without cancellation.
    return deg(math.atan2((h2 - h1) - 2.0 * r2 * math.sin(t / 2) ** 2, r2 * math.sin(t)))


def vincenty(lat1, lon1, lat2, lon2):
    L = rad(lon2 - lon1)
    U1 = math.atan((1 - F) * math.tan(rad(lat1)))
    U2 = math.atan((1 - F) * math.tan(rad(lat2)))
    sU1, cU1, sU2, cU2 = math.sin(U1), math.cos(U1), math.sin(U2), math.cos(U2)
    lam = L
    for _ in range(200):
        sl, cl = math.sin(lam), math.cos(lam)
        ss = math.hypot(cU2 * sl, cU1 * sU2 - sU1 * cU2 * cl)
        if ss < 1e-15:
            return 0.0, 0.0, 0.0
        cs = sU1 * sU2 + cU1 * cU2 * cl
        sig = math.atan2(ss, cs)
        sa = cU1 * cU2 * sl / ss
        c2a = 1 - sa * sa
        c2sm = cs - 2 * sU1 * sU2 / c2a if c2a != 0 else 0.0
        C = F / 16 * c2a * (4 + F * (4 - 3 * c2a))
        prev = lam
        lam = L + (1 - C) * F * sa * (sig + C * ss * (c2sm + C * cs * (-1 + 2 * c2sm * c2sm)))
        if abs(lam - prev) < 1e-12:
            break
    else:
        raise ValueError("no convergence")
    sl, cl = math.sin(lam), math.cos(lam)
    u2 = c2a * (A * A - B * B) / (B * B)
    AA = 1 + u2 / 16384 * (4096 + u2 * (-768 + u2 * (320 - 175 * u2)))
    BB = u2 / 1024 * (256 + u2 * (-128 + u2 * (74 - 47 * u2)))
    ds = BB * ss * (c2sm + BB / 4 * (cs * (-1 + 2 * c2sm * c2sm) -
                                      BB / 6 * c2sm * (-3 + 4 * ss * ss) * (-3 + 4 * c2sm * c2sm)))
    s = B * AA * (sig - ds)
    a1 = deg(math.atan2(cU2 * sl, cU1 * sU2 - sU1 * cU2 * cl)) % 360.0
    a2 = deg(math.atan2(cU1 * sl, -sU1 * cU2 + cU1 * sU2 * cl)) % 360.0
    return s, a1, a2


def land(lat, lon, alt, spd, hdg, climb, lalt):
    secs = (alt - lalt) / -climb
    la, lo = destination(lat, lon, hdg, spd * secs)
    return la, lo, secs


PAIRS = [
    (51.5074, -0.1278, 48.8566, 2.3522),        # London - Paris, as in the apps' geodesy tests
    (50.0, 8.0, 51.0, 9.0),
    (50.0, 8.0, 50.0, 9.0),                      # due east
    (52.0, 0.0, 52.00009, 0.0),                  # ~10 m north
    (52.0, 0.0, 52.0, 0.00146),                  # ~100 m east
    (-33.9, 151.2, -33.95, 151.25),              # southern hemisphere, ~7 km
    (37.7749, -122.4194, 37.8044, -122.2712),    # ~13.5 km
    (64.0, -21.0, 65.0, -19.0),                  # high latitude ~140 km
    (0.0, 179.9, 0.0, -179.9),                   # across the antimeridian
    (89.9, 0.0, 89.9, 180.0),                    # over the pole
    (-0.5, 10.0, 0.5, 10.0),                     # across the equator
    (45.0, 7.0, 46.5, 9.5),                      # ~250 km
    (40.0, -105.0, 41.0, -100.0),                # ~440 km
    (35.0, 139.0, 35.0, 139.0),                  # coincident
]

LOOKS = [
    # user lat, lon, h ; target lat, lon, h
    (51.0, -1.0, 100.0, 51.1, -1.0, 30000.0),
    (51.0, -1.0, 100.0, 52.5, -1.0, 30000.0),    # ~167 km, high
    (51.0, -1.0, 100.0, 53.5, 0.5, 5000.0),      # far and low: below horizon
    (-34.0, 151.0, 50.0, -34.0, 151.001, 60.0),  # ~92 m, nearly level
    (40.0, -105.0, 1600.0, 40.2, -104.7, 25000.0),
    (0.0, 0.5, 0.0, 0.0, 0.6, 1000.0),
]

DESTS = [
    (51.0, -1.0, 0.0, 1000.0),
    (51.0, -1.0, 90.0, 10000.0),
    (51.0, -1.0, 225.0, 123456.0),
    (-45.0, 170.0, 300.0, 50000.0),
    (0.0, 179.99, 90.0, 5000.0),                 # wraps to -180
    (89.0, 0.0, 0.0, 200000.0),                  # over the pole
    (10.0, 20.0, 359.9, 1.0),
]

ECEFS = [(0.0, 0.0, 0.0), (51.0, -1.0, 100.0), (-34.0, 151.0, 30000.0), (89.999, 45.0, 10.0),
         (12.5, -170.25, -50.0)]

ELSPH = [(1000.0, 0.0, 100.0), (100000.0, 100.0, 30000.0), (300000.0, 2.0, 5000.0),
         (10.0, 1.0, 1.0)]

LANDS = [
    (50.0, 8.0, 25000.0, 8.0, 90.0, -5.0, 0.0),  # the apps' landing-prediction test case
    (51.0, -1.0, 12000.0, 12.5, 37.0, -9.3, 150.0),
    (-34.0, 151.0, 3000.0, 4.0, 200.0, -6.1, 30.0),
]

VINCS = [
    # Flinders Peak -> Buninyong (Vincenty 1975 / Geoscience Australia example)
    (-(37 + 57 / 60 + 3.72030 / 3600), 144 + 25 / 60 + 29.52440 / 3600,
     -(37 + 39 / 60 + 10.15610 / 3600), 143 + 55 / 60 + 35.38390 / 3600),
] + [p for p in PAIRS if not (p[0] == p[2] and p[1] == p[3]) and abs(p[1] - p[3]) < 180]


def g(x):
    return repr(float(x))


def main():
    out = sys.stdout
    out.write("# kind,inputs...,expected... (generated by tools/gen_geo_vectors.py)\n")
    for p in PAIRS:
        out.write(",".join(["dist"] + [g(v) for v in p] + [g(haversine(*p))]) + "\n")
        out.write(",".join(["brg"] + [g(v) for v in p] + [g(bearing(*p))]) + "\n")
    for d in DESTS:
        la, lo = destination(*d)
        out.write(",".join(["dest"] + [g(v) for v in d] + [g(la), g(lo)]) + "\n")
    for e in ECEFS:
        out.write(",".join(["ecef"] + [g(v) for v in e] + [g(v) for v in ecef(*e)]) + "\n")
    for lk in LOOKS:
        out.write(",".join(["enu"] + [g(v) for v in lk] + [g(v) for v in enu(*lk)]) + "\n")
        out.write(",".join(["look"] + [g(v) for v in lk] + [g(v) for v in look(*lk)]) + "\n")
    for s in ELSPH:
        out.write(",".join(["elsph"] + [g(v) for v in s] + [g(el_sph(*s))]) + "\n")
    for v in VINCS:
        out.write(",".join(["vinc"] + [g(x) for x in v] + [g(x) for x in vincenty(*v)]) + "\n")
    for ld in LANDS:
        out.write(",".join(["land"] + [g(v) for v in ld] + [g(v) for v in land(*ld)]) + "\n")


if __name__ == "__main__":
    main()

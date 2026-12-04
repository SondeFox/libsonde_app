// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: cases ported from the SondeFox apps' Kotlin GeoTest, plus tight
// vectors from the generator beside the tests (gen_geo_vectors.py, an
// independent Python double-precision reference) and the published Vincenty
// (1975) example.
#include "sonde_app/geo.h"

#include "test_harness.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace sonde_app::geo;

namespace {

bool rel_close(double got, double want, double rel, double abs_floor) {
    const double tol = std::fmax(std::fabs(want) * rel, abs_floor);
    return std::fabs(got - want) <= tol;
}

bool ang_close(double got, double want, double tol) {
    double d = std::fabs(got - want);
    if (d > 180.0) d = 360.0 - d;
    return d <= tol;
}

#define CHECK_REL(got, want, rel, floor_)                                                   \
    do {                                                                                    \
        if (!rel_close((got), (want), (rel), (floor_))) {                                   \
            std::fprintf(stderr, "  line %d: got %.17g want %.17g\n", __LINE__, (double)(got), \
                         (double)(want));                                                   \
            return false;                                                                   \
        }                                                                                   \
    } while (0)

#define CHECK_ANG(got, want, tol)                                                           \
    do {                                                                                    \
        if (!ang_close((got), (want), (tol))) {                                             \
            std::fprintf(stderr, "  line %d: got %.17g want %.17g\n", __LINE__, (double)(got), \
                         (double)(want));                                                   \
            return false;                                                                   \
        }                                                                                   \
    } while (0)

struct Row {
    std::string kind;
    std::vector<double> v;
};

std::vector<Row> load_vectors() {
    std::vector<Row> rows;
    std::string path = std::string(SONDE_GOLDEN_DIR) + "/app/geo_vectors.csv";
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return rows;
    char line[1024];
    while (std::fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        Row r;
        char* save = nullptr;
        char* tok = strtok_r(line, ",\n", &save);
        if (!tok) continue;
        r.kind = tok;
        while ((tok = strtok_r(nullptr, ",\n", &save))) r.v.push_back(std::strtod(tok, nullptr));
        rows.push_back(r);
    }
    std::fclose(f);
    return rows;
}

}  // namespace

// ---- GeoTest ports -------------------------------------------------------

SONDE_TEST(known_distance_london_paris) {
    SONDE_CHECK_NEAR(distance_m(51.5074, -0.1278, 48.8566, 2.3522), 343000.0, 5000.0);
    return true;
}

SONDE_TEST(distance_is_symmetric) {
    SONDE_CHECK_NEAR(distance_m(50.0, 8.0, 51.0, 9.0), distance_m(51.0, 9.0, 50.0, 8.0), 1e-3);
    return true;
}

SONDE_TEST(bearing_east_is_about_90) {
    SONDE_CHECK(std::fabs(bearing_deg(50.0, 8.0, 50.0, 9.0) - 90.0) < 1.0);
    return true;
}

SONDE_TEST(predict_landing_descends_forward) {
    LandingEstimate p{};
    SONDE_CHECK(predict_landing_linear(50.0, 8.0, 25000.0, 8.0, 90.0, -5.0, 0.0, &p));
    SONDE_CHECK_NEAR(p.seconds, 5000.0, 1.0);
    SONDE_CHECK(p.lon_deg > 8.0);
    SONDE_CHECK(std::fabs(p.lat_deg - 50.0) < 0.5);
    return true;
}

SONDE_TEST(predict_landing_null_if_not_descending) {
    LandingEstimate p{};
    SONDE_CHECK(!predict_landing_linear(0.0, 0.0, 1000.0, 5.0, 0.0, 1.0, 0.0, &p));
    SONDE_CHECK(!predict_landing_linear(0.0, 0.0, 1000.0, 5.0, 0.0, -0.1, 0.0, &p));
    SONDE_CHECK(!predict_landing_linear(0.0, 0.0, 1000.0, 5.0, 0.0, NAN, 0.0, &p));
    return true;
}

SONDE_TEST(relative_bearing_and_normalize) {
    SONDE_CHECK_NEAR(relative_bearing_deg(10.0, 350.0), 20.0, 1e-12);
    SONDE_CHECK_NEAR(relative_bearing_deg(350.0, 10.0), -20.0, 1e-12);
    SONDE_CHECK_NEAR(normalize180(-180.0), 180.0, 0.0);
    SONDE_CHECK_NEAR(normalize180(180.0), 180.0, 0.0);
    SONDE_CHECK_NEAR(normalize180(540.0), 180.0, 0.0);
    SONDE_CHECK_NEAR(normalize180(-190.0), 170.0, 1e-12);
    SONDE_CHECK_NEAR(normalize360(-10.0), 350.0, 1e-12);
    SONDE_CHECK_NEAR(normalize360(720.0), 0.0, 0.0);
    SONDE_CHECK_NEAR(normalize_lon(180.0), -180.0, 0.0);
    SONDE_CHECK_NEAR(normalize_lon(-181.0), 179.0, 1e-12);
    return true;
}

SONDE_TEST(position_validity) {
    SONDE_CHECK(position_valid(50.0, 8.0));
    SONDE_CHECK(position_valid(0.0, 8.0));
    SONDE_CHECK(position_valid(50.0, 0.0));
    SONDE_CHECK(!position_valid(0.0, 0.0));
    SONDE_CHECK(!position_valid(NAN, 8.0));
    SONDE_CHECK(!position_valid(50.0, INFINITY));
    SONDE_CHECK(!position_valid(90.1, 8.0));
    SONDE_CHECK(!position_valid(50.0, 180.1));
    SONDE_CHECK(position_valid(-90.0, -180.0));
    return true;
}

// ---- tight vectors -----------------------------------------------------------

SONDE_TEST(tight_vectors_match_python_reference) {
    const auto rows = load_vectors();
    SONDE_CHECK(rows.size() >= 60);
    int checked = 0;
    for (const Row& r : rows) {
        const auto& v = r.v;
        if (r.kind == "dist") {
            CHECK_REL(distance_m(v[0], v[1], v[2], v[3]), v[4], 1e-9, 1e-6);
        } else if (r.kind == "brg") {
            if (v[0] == v[2] && v[1] == v[3]) { ++checked; continue; }
            CHECK_ANG(bearing_deg(v[0], v[1], v[2], v[3]), v[4], 1e-9);
        } else if (r.kind == "dest") {
            LatLon p = destination(v[0], v[1], v[2], v[3]);
            CHECK_REL(p.lat_deg, v[4], 1e-9, 1e-9);
            CHECK_ANG(p.lon_deg, v[5], 1e-9);
        } else if (r.kind == "ecef") {
            Ecef e = geodetic_to_ecef(v[0], v[1], v[2]);
            CHECK_REL(e.x, v[3], 1e-12, 1e-6);
            CHECK_REL(e.y, v[4], 1e-12, 1e-6);
            CHECK_REL(e.z, v[5], 1e-12, 1e-6);
        } else if (r.kind == "enu") {
            Enu e = enu_offset(v[0], v[1], v[2], v[3], v[4], v[5]);
            CHECK_REL(e.east_m, v[6], 1e-9, 1e-6);
            CHECK_REL(e.north_m, v[7], 1e-9, 1e-6);
            CHECK_REL(e.up_m, v[8], 1e-9, 1e-6);
        } else if (r.kind == "look") {
            LookAngles l = look_angles(v[0], v[1], v[2], v[3], v[4], v[5]);
            CHECK_REL(l.elevation_deg, v[6], 1e-9, 1e-9);
            CHECK_ANG(l.azimuth_deg, v[7], 1e-9);
            CHECK_REL(l.slant_range_m, v[8], 1e-9, 1e-6);
        } else if (r.kind == "elsph") {
            CHECK_REL(elevation_deg_spherical(v[0], v[1], v[2]), v[3], 1e-9, 1e-9);
        } else if (r.kind == "vinc") {
            double a1 = 0, a2 = 0;
            const double s = vincenty_distance_m(v[0], v[1], v[2], v[3], &a1, &a2);
            CHECK_REL(s, v[4], 1e-9, 1e-6);
            CHECK_ANG(a1, v[5], 1e-9);
            CHECK_ANG(a2, v[6], 1e-9);
        } else if (r.kind == "land") {
            LandingEstimate p{};
            SONDE_CHECK(predict_landing_linear(v[0], v[1], v[2], v[3], v[4], v[5], v[6], &p));
            CHECK_REL(p.lat_deg, v[7], 1e-9, 1e-9);
            CHECK_ANG(p.lon_deg, v[8], 1e-9);
            CHECK_REL(p.seconds, v[9], 1e-12, 1e-9);
        } else {
            std::fprintf(stderr, "  unknown kind %s\n", r.kind.c_str());
            return false;
        }
        ++checked;
    }
    std::printf("  %d geo vectors checked\n", checked);
    return checked == static_cast<int>(rows.size());
}

SONDE_TEST(vincenty_published_flinders_peak_buninyong) {
    // Vincenty (1975) / Geoscience Australia worked example.
    const double lat1 = -(37 + 57 / 60.0 + 3.72030 / 3600.0);
    const double lon1 = 144 + 25 / 60.0 + 29.52440 / 3600.0;
    const double lat2 = -(37 + 39 / 60.0 + 10.15610 / 3600.0);
    const double lon2 = 143 + 55 / 60.0 + 35.38390 / 3600.0;
    double a1 = 0, a2 = 0;
    const double s = vincenty_distance_m(lat1, lon1, lat2, lon2, &a1, &a2);
    SONDE_CHECK_NEAR(s, 54972.271, 0.001);
    SONDE_CHECK_NEAR(a1, 306 + 52 / 60.0 + 5.37 / 3600.0, 0.01 / 3600.0);
    SONDE_CHECK_NEAR(normalize360(a2 + 180.0), 127 + 10 / 60.0 + 25.07 / 3600.0, 0.01 / 3600.0);
    return true;
}

SONDE_TEST(vincenty_antipodal_reports_nan) {
    const double s = vincenty_distance_m(0.0, 0.0, 0.5, 179.7);
    SONDE_CHECK(std::isnan(s) || s > 19000000.0);
    SONDE_CHECK_NEAR(vincenty_distance_m(10.0, 20.0, 10.0, 20.0), 0.0, 0.0);
    return true;
}

SONDE_TEST(spherical_vs_ellipsoid_within_one_percent) {
    // E2 gate: distance within 1 %. The 6,371 km sphere is within ~0.5 % of
    // the WGS84 geodesic anywhere.
    const double pts[][4] = {{51.0, -1.0, 52.0, 1.0}, {0.0, 10.0, 1.0, 11.0},
                             {64.0, -21.0, 65.0, -19.0}, {-34.0, 151.0, -35.0, 150.0},
                             {45.0, 7.0, 45.0, 7.001}};
    for (const auto& p : pts) {
        const double h = distance_m(p[0], p[1], p[2], p[3]);
        const double v = vincenty_distance_m(p[0], p[1], p[2], p[3]);
        SONDE_CHECK(std::fabs(h - v) / v < 0.006);
    }
    return true;
}

SONDE_TEST(destination_round_trip) {
    for (double brg = 0; brg < 360; brg += 37.5) {
        for (double d : {1.0, 100.0, 5000.0, 250000.0}) {
            LatLon p = destination(47.3, 8.5, brg, d);
            SONDE_CHECK_NEAR(distance_m(47.3, 8.5, p.lat_deg, p.lon_deg), d, d * 1e-9 + 1e-6);
            SONDE_CHECK(ang_close(bearing_deg(47.3, 8.5, p.lat_deg, p.lon_deg), brg, 1e-6));
        }
    }
    return true;
}

SONDE_TEST(ecef_round_trip) {
    const double pts[][3] = {{51.0, -1.0, 100.0}, {-89.5, 179.0, 3000.0}, {0.0, -179.999, -20.0},
                             {33.3, 44.4, 35000.0}, {89.99999, 10.0, 0.0}};
    for (const auto& p : pts) {
        Ecef e = geodetic_to_ecef(p[0], p[1], p[2]);
        double la = 0, lo = 0, h = 0;
        SONDE_CHECK(ecef_to_geodetic(e, &la, &lo, &h));
        SONDE_CHECK_NEAR(la, p[0], 1e-9);
        SONDE_CHECK(ang_close(lo, p[1], 1e-9));
        SONDE_CHECK_NEAR(h, p[2], 1e-3);
    }
    SONDE_CHECK(!ecef_to_geodetic(Ecef{0, 0, 0}, nullptr, nullptr, nullptr));
    SONDE_CHECK(!ecef_to_geodetic(Ecef{NAN, 0, 0}, nullptr, nullptr, nullptr));
    return true;
}

SONDE_TEST(elevation_includes_earth_curvature) {
    // A target at the observer's height far away sits BELOW the horizon.
    const double d = 100000.0;
    const double el = elevation_deg_spherical(d, 0.0, 0.0);
    // Exact: -d/(2R) radians.
    SONDE_CHECK_NEAR(el, -to_degrees(d / (2 * kEarthRadiusM)), 1e-9);
    // Closed form vs WGS84 look angles agree to ~0.05 deg at chase ranges.
    LookAngles l = look_angles(51.0, -1.0, 100.0, 51.5, -1.0, 20000.0);
    const double g = distance_m(51.0, -1.0, 51.5, -1.0);
    SONDE_CHECK(std::fabs(l.elevation_deg - elevation_deg_spherical(g, 100.0, 20000.0)) < 0.05);
    SONDE_CHECK(ang_close(l.azimuth_deg, 0.0, 1e-6));
    // Straight up.
    LookAngles up = look_angles(10.0, 10.0, 0.0, 10.0, 10.0, 1000.0);
    SONDE_CHECK_NEAR(up.elevation_deg, 90.0, 1e-9);
    SONDE_CHECK_NEAR(up.slant_range_m, 1000.0, 1e-6);
    return true;
}

SONDE_TEST(radio_horizon) {
    // 4/3 Earth: 30 km balloon and a 2 m antenna, ~719 km + ~5.8 km.
    const double d = radio_horizon_m(2.0, 30000.0);
    SONDE_CHECK(d > 720000.0 && d < 730000.0);
    SONDE_CHECK_NEAR(radio_horizon_m(-5.0, 0.0), 0.0, 0.0);
    return true;
}

SONDE_TEST(local_projection_small_error) {
    LocalProjection proj(51.0, -1.0);
    for (double brg = 0; brg < 360; brg += 30) {
        for (double d : {100.0, 10000.0, 50000.0}) {
            LatLon p = destination(51.0, -1.0, brg, d);
            double x = 0, y = 0;
            proj.project(p.lat_deg, p.lon_deg, &x, &y);
            const double r = std::sqrt(x * x + y * y);
            SONDE_CHECK(std::fabs(r - d) / d < 0.005);
            double la = 0, lo = 0;
            proj.unproject(x, y, &la, &lo);
            SONDE_CHECK_NEAR(la, p.lat_deg, 1e-9);
            SONDE_CHECK(ang_close(lo, p.lon_deg, 1e-9));
        }
    }
    // Antimeridian continuity.
    LocalProjection am(0.0, 179.99);
    double x = 0, y = 0;
    am.project(0.0, -179.99, &x, &y);
    SONDE_CHECK(x > 0 && x < 3000.0);
    float fx = 0, fy = 0;
    am.projectf(0.0, -179.99, &fx, &fy);
    SONDE_CHECK_NEAR(fx, x, 0.01);
    return true;
}

int main() { return sonde::test::runAll(); }

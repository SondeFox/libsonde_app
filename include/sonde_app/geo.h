// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written with the SondeFox apps' Kotlin geodesy (Geo,
// PositionValidity and Wgs84Math; first-party, not part of this repository) as
// the behavioural spec; Vincenty inverse from the published 1975 formulae.
//
// Geodesy helpers. Portable C++17, no heap, no
// exceptions. All functions are pure and thread-safe.
#pragma once

#include <stdint.h>

namespace sonde_app::geo {

// Spherical model radius used by Geo (metres). Distances, bearings and
// destination points use this sphere so they agree with the phone apps.
constexpr double kEarthRadiusM = 6371000.0;
// WGS84 ellipsoid (GeoMath Wgs84Math).
constexpr double kWgs84A = 6378137.0;
constexpr double kWgs84InvF = 298.257223563;

// Degree/radian conversion with the exact formulas Geo uses
// (deg / 180 * pi and rad * 180 / pi), so results match bit-for-bit where
// the platform libm agrees.
double to_radians(double deg);
double to_degrees(double rad);

// PositionValidity.isValid: finite, in range, and not the exact (0,0)
// "no fix" pair. A zero on only one axis is a real position.
bool position_valid(double lat_deg, double lon_deg);

// Great-circle (haversine) distance in metres on the kEarthRadiusM sphere.
double distance_m(double lat1, double lon1, double lat2, double lon2);

// Initial great-circle bearing from point 1 to point 2, degrees true [0,360).
double bearing_deg(double lat1, double lon1, double lat2, double lon2);

// Smallest signed angle normalised to (-180, 180] (Geo.normalize180).
double normalize180(double deg);
// Angle wrapped to [0, 360).
double normalize360(double deg);
// Longitude wrapped to [-180, 180) (+180 maps to -180 like Geo's
// ((x + 540) % 360) - 180 for finite input).
double normalize_lon(double lon_deg);

// Target bearing relative to the user's heading, (-180, 180]; negative =
// target is to the left (Geo.relativeBearing).
double relative_bearing_deg(double target_bearing_deg, double user_heading_deg);

struct LatLon {
    double lat_deg;
    double lon_deg;
};

// Destination point travelling `distance_m` along the initial great-circle
// bearing `bearing_deg` from (lat, lon) on the kEarthRadiusM sphere.
// Longitude is normalised to [-180, 180).
LatLon destination(double lat_deg, double lon_deg, double bearing_deg, double distance_m);

// Geo.predictLanding port: linear descent at the observed climb rate with
// constant wind drift (speed along heading) down to `landing_alt_m`.
// Returns false (no estimate) unless climb_mps < -0.1.
struct LandingEstimate {
    double lat_deg;
    double lon_deg;
    double seconds;  // time to landing
};
bool predict_landing_linear(double lat_deg, double lon_deg, double alt_m,
                            double speed_mps, double heading_deg, double climb_mps,
                            double landing_alt_m, LandingEstimate* out);

// ---------------------------------------------------------------- WGS84 --
struct Ecef {
    double x, y, z;
};
struct Enu {
    double east_m, north_m, up_m;
};

// Geodetic (height above the WGS84 ellipsoid) -> Earth-centred Earth-fixed.
Ecef geodetic_to_ecef(double lat_deg, double lon_deg, double h_m);
// ECEF -> geodetic using Bowring's single-iteration method, as
// Wgs84Math.ecefToGeodetic. Returns false for non-finite input or the
// Earth's centre.
bool ecef_to_geodetic(const Ecef& p, double* lat_deg, double* lon_deg, double* h_m);

// Exact local East/North/Up offset of `point` from `origin` (tangent plane on
// the ellipsoid normal at the origin).
Enu enu_offset(double lat0_deg, double lon0_deg, double h0_m,
               double lat_deg, double lon_deg, double h_m);

// Look angles from the user to a target, including Earth curvature (the
// target "drops" below the user's horizon with distance). Uses the WGS84
// ellipsoid normal at the user as "up". No atmospheric refraction.
struct LookAngles {
    double elevation_deg;   // -90..90; negative = below the geometric horizon
    double azimuth_deg;     // [0,360) true, from the ENU vector
    double slant_range_m;   // straight-line distance
};
LookAngles look_angles(double user_lat_deg, double user_lon_deg, double user_h_m,
                       double target_lat_deg, double target_lon_deg, double target_h_m);

// Closed-form elevation on the kEarthRadiusM sphere: observer at height h1,
// target at height h2, separated by great-circle ground distance d.
double elevation_deg_spherical(double ground_distance_m, double h1_m, double h2_m);

// Geometric radio horizon distance (metres) between two antennas at heights
// h1 and h2 above a smooth Earth with effective-radius factor k (4/3 is the
// standard-atmosphere value). Negative heights count as 0.
double radio_horizon_m(double h1_m, double h2_m, double k = 4.0 / 3.0);

// Vincenty (1975) inverse on the WGS84 ellipsoid. Returns the geodesic
// distance in metres and (optionally) the initial azimuth at point 1 and the
// final azimuth at point 2 (direction of travel on arrival; the "reverse
// azimuth" of the survey literature is final + 180), degrees [0,360).
// Returns NaN if the iteration does not converge (near-antipodal points);
// callers then fall back to distance_m().
double vincenty_distance_m(double lat1, double lon1, double lat2, double lon2,
                           double* initial_az_deg = nullptr, double* final_az_deg = nullptr);

// ---------------------------------------------------- local map projection --
// Fast equirectangular projection tangent at an origin, for drawing the chase
// vector map in metres. x = east, y = north. Error grows with distance from
// the origin (about 0.1 % of the offset at 100 km at mid latitudes); use
// distance_m()/bearing_deg() for readouts, this only for pixels.
class LocalProjection {
public:
    LocalProjection() = default;
    LocalProjection(double lat0_deg, double lon0_deg) { set_origin(lat0_deg, lon0_deg); }
    void set_origin(double lat0_deg, double lon0_deg);
    double origin_lat() const { return lat0_; }
    double origin_lon() const { return lon0_; }
    void project(double lat_deg, double lon_deg, double* x_east_m, double* y_north_m) const;
    void projectf(double lat_deg, double lon_deg, float* x_east_m, float* y_north_m) const;
    void unproject(double x_east_m, double y_north_m, double* lat_deg, double* lon_deg) const;

private:
    double lat0_ = 0.0;
    double lon0_ = 0.0;
    double m_per_deg_lat_ = 0.0;
    double m_per_deg_lon_ = 0.0;
};

} // namespace sonde_app::geo

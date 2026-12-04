// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written with the SondeFox apps' Kotlin Geo, PositionValidity and
// GeoMath as the behavioural spec; Vincenty inverse from the published 1975
// formulae.
#include "sonde_app/geo.h"

#include <math.h>

namespace sonde_app::geo {

namespace {
constexpr double kPi = 3.14159265358979323846;  // == java.lang.Math.PI
constexpr double kF = 1.0 / kWgs84InvF;
constexpr double kE2 = kF * (2.0 - kF);
constexpr double kB = kWgs84A * (1.0 - kF);
constexpr double kEp2 = (kWgs84A * kWgs84A - kB * kB) / (kB * kB);
}  // namespace

double to_radians(double deg) { return deg / 180.0 * kPi; }
double to_degrees(double rad) { return rad * 180.0 / kPi; }

bool position_valid(double lat, double lon) {
    return isfinite(lat) && isfinite(lon) && lat >= -90.0 && lat <= 90.0 &&
           lon >= -180.0 && lon <= 180.0 && !(lat == 0.0 && lon == 0.0);
}

double distance_m(double lat1, double lon1, double lat2, double lon2) {
    const double la1 = to_radians(lat1);
    const double la2 = to_radians(lat2);
    const double dLa = to_radians(lat2 - lat1);
    const double dLo = to_radians(lon2 - lon1);
    const double s1 = sin(dLa / 2);
    const double s2 = sin(dLo / 2);
    const double a = s1 * s1 + cos(la1) * cos(la2) * s2 * s2;
    const double c = 2 * atan2(sqrt(a), sqrt(1 - a));
    return kEarthRadiusM * c;
}

double bearing_deg(double lat1, double lon1, double lat2, double lon2) {
    const double la1 = to_radians(lat1);
    const double la2 = to_radians(lat2);
    const double dLo = to_radians(lon2 - lon1);
    const double y = sin(dLo) * cos(la2);
    const double x = cos(la1) * sin(la2) - sin(la1) * cos(la2) * cos(dLo);
    double b = to_degrees(atan2(y, x));
    if (b < 0) b += 360.0;
    // atan2 can return exactly -0.0 or a value that rounds to 360 after the
    // shift; keep the documented [0, 360) range.
    if (b >= 360.0) b -= 360.0;
    return b;
}

double normalize180(double diff) {
    double d = fmod(fmod(diff + 180.0, 360.0) + 360.0, 360.0) - 180.0;
    if (d == -180.0) d = 180.0;
    return d;
}

double normalize360(double deg) {
    double d = fmod(fmod(deg, 360.0) + 360.0, 360.0);
    if (d >= 360.0) d -= 360.0;
    return d;
}

double normalize_lon(double lon) {
    double r = fmod(lon + 540.0, 360.0);
    if (r < 0) r += 360.0;
    return r - 180.0;
}

double relative_bearing_deg(double target_bearing_deg, double user_heading_deg) {
    return normalize180(target_bearing_deg - user_heading_deg);
}

LatLon destination(double lat_deg, double lon_deg, double brg_deg, double dist_m) {
    const double hdg = to_radians(brg_deg);
    const double la1 = to_radians(lat_deg);
    const double d = dist_m / kEarthRadiusM;
    const double la2 = asin(sin(la1) * cos(d) + cos(la1) * sin(d) * cos(hdg));
    const double lo2 = to_radians(lon_deg) +
                       atan2(sin(hdg) * sin(d) * cos(la1), cos(d) - sin(la1) * sin(la2));
    return LatLon{to_degrees(la2), normalize_lon(to_degrees(lo2))};
}

bool predict_landing_linear(double lat, double lon, double alt, double speed_mps,
                            double heading_deg, double climb_mps, double landing_alt,
                            LandingEstimate* out) {
    if (!(climb_mps < -0.1)) return false;  // not descending (or NaN)
    const double seconds = (alt - landing_alt) / -climb_mps;
    const double dist = speed_mps * seconds;
    const LatLon p = destination(lat, lon, heading_deg, dist);
    if (out) *out = LandingEstimate{p.lat_deg, p.lon_deg, seconds};
    return true;
}

Ecef geodetic_to_ecef(double lat_deg, double lon_deg, double h) {
    const double lat = to_radians(lat_deg);
    const double lon = to_radians(lon_deg);
    const double sl = sin(lat);
    const double cl = cos(lat);
    const double n = kWgs84A / sqrt(1.0 - kE2 * sl * sl);
    return Ecef{(n + h) * cl * cos(lon), (n + h) * cl * sin(lon),
                (n * (1.0 - kE2) + h) * sl};
}

bool ecef_to_geodetic(const Ecef& v, double* lat_deg, double* lon_deg, double* h_m) {
    if (!isfinite(v.x) || !isfinite(v.y) || !isfinite(v.z)) return false;
    const double horizontal = sqrt(v.x * v.x + v.y * v.y);
    if (horizontal == 0.0 && v.z == 0.0) return false;
    const double lon = atan2(v.y, v.x);
    const double theta = atan2(v.z * kWgs84A, horizontal * kB);
    const double st = sin(theta);
    const double ct = cos(theta);
    const double lat = atan2(v.z + kEp2 * kB * st * st * st,
                             horizontal - kE2 * kWgs84A * ct * ct * ct);
    const double sl = sin(lat);
    const double n = kWgs84A / sqrt(1.0 - kE2 * sl * sl);
    double h;
    if (fabs(cos(lat)) > 1e-12) {
        h = horizontal / cos(lat) - n;
    } else {
        h = fabs(v.z) - n * (1.0 - kE2);
    }
    if (lat_deg) *lat_deg = to_degrees(lat);
    if (lon_deg) *lon_deg = normalize_lon(to_degrees(lon));
    if (h_m) *h_m = h;
    return true;
}

Enu enu_offset(double lat0, double lon0, double h0, double lat, double lon, double h) {
    const Ecef o = geodetic_to_ecef(lat0, lon0, h0);
    const Ecef p = geodetic_to_ecef(lat, lon, h);
    const double dx = p.x - o.x, dy = p.y - o.y, dz = p.z - o.z;
    const double la = to_radians(lat0);
    const double lo = to_radians(lon0);
    const double sla = sin(la), cla = cos(la), slo = sin(lo), clo = cos(lo);
    Enu r;
    r.east_m = -slo * dx + clo * dy;
    r.north_m = -sla * clo * dx - sla * slo * dy + cla * dz;
    r.up_m = cla * clo * dx + cla * slo * dy + sla * dz;
    return r;
}

LookAngles look_angles(double ulat, double ulon, double uh, double tlat, double tlon, double th) {
    const Enu e = enu_offset(ulat, ulon, uh, tlat, tlon, th);
    const double horiz = sqrt(e.east_m * e.east_m + e.north_m * e.north_m);
    LookAngles out;
    out.slant_range_m = sqrt(horiz * horiz + e.up_m * e.up_m);
    out.elevation_deg = (out.slant_range_m > 0.0) ? to_degrees(atan2(e.up_m, horiz)) : 0.0;
    out.azimuth_deg = (horiz > 0.0) ? normalize360(to_degrees(atan2(e.east_m, e.north_m))) : 0.0;
    return out;
}

double elevation_deg_spherical(double ground_distance_m, double h1, double h2) {
    const double theta = ground_distance_m / kEarthRadiusM;
    const double r2 = kEarthRadiusM + h2;
    // Observer at (0, r1); target at (r2 sin t, r2 cos t); up = +y. The
    // vertical component r2 cos t - r1 is rewritten as
    // (h2 - h1) - 2 r2 sin^2(t/2) to avoid cancellation at short range.
    const double s = sin(theta / 2.0);
    return to_degrees(atan2((h2 - h1) - 2.0 * r2 * s * s, r2 * sin(theta)));
}

double radio_horizon_m(double h1, double h2, double k) {
    const double re = k * kEarthRadiusM;
    const double a = h1 > 0 ? sqrt(2.0 * re * h1 + h1 * h1) : 0.0;
    const double b = h2 > 0 ? sqrt(2.0 * re * h2 + h2 * h2) : 0.0;
    return a + b;
}

double vincenty_distance_m(double lat1, double lon1, double lat2, double lon2,
                           double* initial_az_deg, double* final_az_deg) {
    const double L = to_radians(lon2 - lon1);
    const double U1 = atan((1.0 - kF) * tan(to_radians(lat1)));
    const double U2 = atan((1.0 - kF) * tan(to_radians(lat2)));
    const double sinU1 = sin(U1), cosU1 = cos(U1);
    const double sinU2 = sin(U2), cosU2 = cos(U2);
    double lambda = L;
    double sinSigma = 0, cosSigma = 0, sigma = 0, cos2Alpha = 0, cos2SigmaM = 0;
    double sinLambda = 0, cosLambda = 0;
    bool converged = false;
    for (int iter = 0; iter < 200; ++iter) {
        sinLambda = sin(lambda);
        cosLambda = cos(lambda);
        const double t1 = cosU2 * sinLambda;
        const double t2 = cosU1 * sinU2 - sinU1 * cosU2 * cosLambda;
        sinSigma = sqrt(t1 * t1 + t2 * t2);
        if (sinSigma < 1e-15) {  // coincident points
            if (initial_az_deg) *initial_az_deg = 0.0;
            if (final_az_deg) *final_az_deg = 0.0;
            return 0.0;
        }
        cosSigma = sinU1 * sinU2 + cosU1 * cosU2 * cosLambda;
        sigma = atan2(sinSigma, cosSigma);
        const double sinAlpha = cosU1 * cosU2 * sinLambda / sinSigma;
        cos2Alpha = 1.0 - sinAlpha * sinAlpha;
        cos2SigmaM = (cos2Alpha != 0.0) ? cosSigma - 2.0 * sinU1 * sinU2 / cos2Alpha : 0.0;
        const double C = kF / 16.0 * cos2Alpha * (4.0 + kF * (4.0 - 3.0 * cos2Alpha));
        const double prev = lambda;
        lambda = L + (1.0 - C) * kF * sinAlpha *
                         (sigma + C * sinSigma *
                                      (cos2SigmaM + C * cosSigma * (-1.0 + 2.0 * cos2SigmaM * cos2SigmaM)));
        if (fabs(lambda - prev) < 1e-12) {
            converged = true;
            break;
        }
    }
    if (!converged) return NAN;
    sinLambda = sin(lambda);
    cosLambda = cos(lambda);
    const double u2 = cos2Alpha * (kWgs84A * kWgs84A - kB * kB) / (kB * kB);
    const double A = 1.0 + u2 / 16384.0 * (4096.0 + u2 * (-768.0 + u2 * (320.0 - 175.0 * u2)));
    const double B = u2 / 1024.0 * (256.0 + u2 * (-128.0 + u2 * (74.0 - 47.0 * u2)));
    const double dSigma =
        B * sinSigma *
        (cos2SigmaM + B / 4.0 *
                          (cosSigma * (-1.0 + 2.0 * cos2SigmaM * cos2SigmaM) -
                           B / 6.0 * cos2SigmaM * (-3.0 + 4.0 * sinSigma * sinSigma) *
                               (-3.0 + 4.0 * cos2SigmaM * cos2SigmaM)));
    const double s = kB * A * (sigma - dSigma);
    if (initial_az_deg) {
        *initial_az_deg = normalize360(
            to_degrees(atan2(cosU2 * sinLambda, cosU1 * sinU2 - sinU1 * cosU2 * cosLambda)));
    }
    if (final_az_deg) {
        *final_az_deg = normalize360(
            to_degrees(atan2(cosU1 * sinLambda, -sinU1 * cosU2 + cosU1 * sinU2 * cosLambda)));
    }
    return s;
}

void LocalProjection::set_origin(double lat0, double lon0) {
    lat0_ = lat0;
    lon0_ = lon0;
    m_per_deg_lat_ = kEarthRadiusM * kPi / 180.0;
    m_per_deg_lon_ = m_per_deg_lat_ * cos(to_radians(lat0));
}

void LocalProjection::project(double lat, double lon, double* x, double* y) const {
    // Wrap the longitude difference so a map straddling the antimeridian
    // stays continuous.
    double dlon = lon - lon0_;
    if (dlon > 180.0) dlon -= 360.0;
    if (dlon < -180.0) dlon += 360.0;
    if (x) *x = dlon * m_per_deg_lon_;
    if (y) *y = (lat - lat0_) * m_per_deg_lat_;
}

void LocalProjection::projectf(double lat, double lon, float* x, float* y) const {
    double dx = 0, dy = 0;
    project(lat, lon, &dx, &dy);
    if (x) *x = static_cast<float>(dx);
    if (y) *y = static_cast<float>(dy);
}

void LocalProjection::unproject(double x, double y, double* lat, double* lon) const {
    if (lat) *lat = lat0_ + y / m_per_deg_lat_;
    if (lon) *lon = (m_per_deg_lon_ != 0.0) ? normalize_lon(lon0_ + x / m_per_deg_lon_) : lon0_;
}

}  // namespace sonde_app::geo

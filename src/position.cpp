/*
 * position.cpp - decimal degrees <-> APRS position report.
 */
#include "position.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

namespace position {

bool parseDegrees(const char *text, double *out) {
    if (!text || !out) return false;

    const char *p = text;
    while (*p && isspace((unsigned char)*p)) p++;

    const char *sign = p;
    if (*p == '+' || *p == '-') p++;

    bool digits = false;
    bool dot = false;
    while (*p) {
        if (*p == '.') {
            if (dot) return false;      // only one decimal point allowed
            dot = true;
        } else if (isdigit((unsigned char)*p)) {
            digits = true;
        } else {
            break;
        }
        p++;
    }
    if (!digits) return false;

    while (*p && isspace((unsigned char)*p)) p++;
    if (*p) return false;               // trailing junk

    *out = atof(sign);
    return true;
}

bool valid(double lat, double lon) {
    if (!(lat >= -90.0 && lat <= 90.0)) return false;
    if (!(lon >= -180.0 && lon <= 180.0)) return false;
    return true;
}

size_t formatAprs(double lat, double lon, char symbol_table, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    if (!valid(lat, lon)) return 0;
    if (symbol_table != '\\') symbol_table = '/';

    double alat = fabs(lat);
    double alon = fabs(lon);

    int lat_deg = (int)alat;
    int lon_deg = (int)alon;

    // Round the minutes to two decimals first, then carry 60.00 into the
    // degree field.  Doing it the other way round would produce 3859.99 for
    // a position of 38.99999.
    long lat_c = lround((alat - lat_deg) * 60.0 * 100.0);
    if (lat_c >= 6000) {
        lat_c -= 6000;
        lat_deg += 1;
    }
    long lon_c = lround((alon - lon_deg) * 60.0 * 100.0);
    if (lon_c >= 6000) {
        lon_c -= 6000;
        lon_deg += 1;
    }

    double lat_min = lat_c / 100.0;
    double lon_min = lon_c / 100.0;

    int n = snprintf(out, cap, "!%02d%05.2f%c/%03d%05.2f%c",
                     lat_deg, lat_min, lat >= 0.0 ? 'N' : 'S',
                     lon_deg, lon_min, lon >= 0.0 ? 'E' : 'W');
    if (n < 0 || (size_t)n >= cap) return 0;

    // The symbol table sits between the latitude and the longitude.
    if (symbol_table == '\\') {
        out[9] = '\\';
    }
    return (size_t)n;
}

}  // namespace position

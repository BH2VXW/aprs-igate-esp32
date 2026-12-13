/*
 * position.h - the gateway's own coordinates.
 *
 * The gateway no longer reads a GPS receiver: the position is entered on the
 * configuration web page (or filled in from the phone's browser location
 * service) and stored with the rest of the profile.  This module converts
 * between that decimal-degree form and the APRS position report format.
 *
 * The module is deliberately free of any Arduino dependency so that it can
 * be exercised by the host self test.
 */
#pragma once

#include <stddef.h>

namespace position {

/* Parse a decimal degree string ("38.9042", "-121.5321", "+12") into a
 * double.  Leading and trailing whitespace is ignored.  Returns false when
 * the text is empty or contains anything but digits, one sign and one dot. */
bool parseDegrees(const char *text, double *out);

/* True when the coordinates are inside the valid range. */
bool valid(double lat, double lon);

/* Format as an APRS uncompressed position report:
 *
 *     38.9042 N, 121.5321 W   ->   !3854.25N/12131.93W
 *
 * The symbol table goes between the latitude and the longitude ('/' is the
 * primary table, '\' the alternate one); the symbol code is left out
 * because the caller appends it after the longitude.
 *
 * Minutes are rounded to two decimals with the carry into the degree field
 * handled, so 38.9999999 becomes 3900.00 and not 3859.99.  Returns the
 * number of characters written, or 0 when the coordinates are out of range
 * or the buffer is too small. */
size_t formatAprs(double lat, double lon, char symbol_table, char *out, size_t cap);

}  // namespace position

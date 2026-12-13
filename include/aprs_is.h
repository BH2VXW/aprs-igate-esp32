/*
 * aprs_is.h - APRS-IS client and gateway gating rules.
 *
 * APRS-IS speaks the TNC2 text format: one packet per line, terminated by
 * CRLF, for example
 *
 *     BG5ESN-1>APRS,TCPIP*:>Hello from the gateway
 *
 * A gateway does two things:
 *
 *   RF -> APRS-IS   packets heard on the radio are relayed to the network.
 *                   The path is left alone except that ",qAR,<CALL>" is
 *                   appended, marking the packet as gated by this gateway.
 *   APRS-IS -> RF   packets from the network are transmitted to the radio,
 *                   but only those addressed to this gateway, and they are
 *                   re-framed in the third-party format so that other
 *                   gateways do not relay them again.
 *
 * The gating rules implemented here follow the published IGate guidance:
 *   - Do not relay to APRS-IS packets whose path contains TCPIP, TCPXX,
 *     NOGATE or RFONLY.
 *   - Do not relay generic queries (a payload starting with '?').
 *   - Third-party packets ('}') must have their third-party header stripped
 *     before being sent to APRS-IS.
 *   - Packets sent to the radio must not carry q constructs, and the
 *     APRS-IS path (TCPIP etc.) must be removed.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "ax25.h"

namespace aprsis {

/* One line of the APRS-IS conversation. */
enum class LineType {
    kPacket,     // a packet from the network
    kComment,    // a '#' comment (server chatter, login result)
    kNone
};

struct Line {
    LineType type = LineType::kNone;
    char text[256];
};

/* Decide whether a packet received on the radio may be relayed to the
 * network.  Returns false for packets that must be dropped. */
bool may_gate_to_network(const ax25::Frame &frame);

/* Build the APRS-IS text for a packet received on the radio.
 *
 * The path gains ",qAR,<CALL>" (or ",qAO,<CALL>" when the gateway cannot
 * transmit).  For third-party packets the '}' header is stripped.
 * Returns the length written, or 0 if the packet must not be relayed.
 */
size_t format_for_network(const ax25::Frame &frame, const char *gate_call,
                          bool transmit_capable, char *out, size_t cap);

/* Decide whether a packet from the network should be transmitted to the
 * radio.  Returns false to drop it. */
bool may_gate_to_radio(const char *tnc2, const char *gate_call);

/* Build the AX.25 frame for a packet from the network, ready to transmit.
 *
 * The source address becomes the gateway's own call, the APRS-IS path is
 * replaced by the gateway's digipeater path, and the payload is wrapped in
 * the third-party format.  Returns false if the packet must not be sent.
 */
bool build_for_radio(const char *tnc2, const char *gate_call, uint8_t ssid,
                     const char *digipeater_path, uint8_t *out, size_t cap,
                     size_t *out_len);

/* APRS-IS passcode for a call sign.
 *
 * The algorithm is the traditional one: strip the SSID, upper-case, then
 * XOR the characters in pairs into a 15-bit value seeded with 0x73E2.
 */
int passcode(const char *callsign);

/* Build the login line.
 *
 * The passcode is the value that goes into the "pass" keyword.  -1 asks for
 * a receive-only connection; a positive number is the passcode of the call
 * sign and makes the login "verified", which is what a gateway needs to
 * put the packets it hears on the radio into the network.
 *
 * The filter is an optional server command, for example
 * "filter r/38.90/-121.53/200" to ask for the traffic around the gateway.
 * Pass NULL or an empty string to leave it out.
 *
 * Returns the length written.
 */
size_t build_login(const char *callsign, int pass, const char *filter,
                   char *out, size_t cap);

}  // namespace aprsis

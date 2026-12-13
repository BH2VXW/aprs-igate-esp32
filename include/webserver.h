/*
 * webserver.h - the configuration web server.
 *
 * The server runs on two ports:
 *
 *   80   plain HTTP.  Used by the captive portal of the configuration AP,
 *        and handy when the browser refuses the self-signed certificate.
 *   443  HTTPS with a self-signed certificate.  Browsers only hand out the
 *        phone's location on a secure context, so this is the port that
 *        makes the "use the phone's location" button work.
 *
 * The page itself is rendered by webui.cpp.
 */
#pragma once

#include "settings.h"
#include "webui.h"

namespace webserver {

/* What the server needs from the rest of the firmware. */
struct Hooks {
    void *ctx = nullptr;

    /* Fill in the current status for the list page. */
    void (*status)(void *ctx, webui::Status *out) = nullptr;

    /* Apply the stored settings and restart the device. */
    void (*restart)(void *ctx) = nullptr;
};

/* Bring the servers up.  The store must stay valid for as long as the
 * servers run. */
bool start(settings::Store *store, const Hooks &hooks);

/* Shut the servers down. */
void stop();

bool running();

}  // namespace webserver

/*
 * webform.h - form handling for the configuration web page.
 *
 * The web server is built on the ESP-IDF http server, which hands the raw
 * request body to the handler.  This module turns that body into named
 * fields and provides the small helpers the page renderer needs.
 *
 * Pure C++ with no Arduino dependency, so the host self test covers it.
 */
#pragma once

#include <stddef.h>

#include <string>
#include <utility>
#include <vector>

namespace webform {

/* Decode an application/x-www-form-urlencoded string.
 * '+' becomes a space and "%XX" becomes the byte it stands for. */
std::string urlDecode(const char *text);

/* The fields of a submitted form. */
class Fields {
public:
    void clear();

    /* Parse an application/x-www-form-urlencoded body.  A key that appears
     * more than once keeps its first value. */
    void parse(const char *body);

    bool has(const char *key) const;

    /* The value of a field, or the fallback when the field is missing. */
    std::string get(const char *key, const char *fallback = "") const;

    int getInt(const char *key, int fallback) const;
    double getDouble(const char *key, double fallback) const;

    /* True when a checkbox is ticked.  Browsers send the value "on" for a
     * ticked box and nothing at all for an unticked one. */
    bool getBool(const char *key) const;

    size_t size() const { return items_.size(); }

private:
    std::vector<std::pair<std::string, std::string>> items_;
};

/* Escape the characters that matter in HTML text and attribute values. */
std::string escape(const std::string &text);

/* Remove the whitespace at both ends. */
std::string trim(const std::string &text);

/* True when the text starts with the prefix. */
bool startsWith(const std::string &text, const std::string &prefix);

/* Match a request address against a registered template.
 *
 * The ESP-IDF default matcher compares the whole request URI with
 * strncmp(), and the request URI carries the query string: "/p?id=0" does
 * not match the template "/p" and the page answers "not found".  This
 * matcher looks at the path only.
 *
 * The template "/*" matches everything; it is used for the catch-all
 * handler that answers the probes of the captive portal. */
bool uriMatch(const char *uriTemplate, const char *uriToMatch);

}  // namespace webform

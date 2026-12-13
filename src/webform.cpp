/*
 * webform.cpp - form handling for the configuration web page.
 */
#include "webform.h"

#include <cctype>
#include <cstdlib>
#include <cstring>

namespace webform {

namespace {

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

}  // namespace

std::string urlDecode(const char *text) {
    std::string out;
    if (!text) return out;
    for (const char *p = text; *p; p++) {
        if (*p == '+') {
            out.push_back(' ');
        } else if (*p == '%' && hexValue(p[1]) >= 0 && hexValue(p[2]) >= 0) {
            int hi = hexValue(p[1]);
            int lo = hexValue(p[2]);
            out.push_back((char)((hi << 4) | lo));
            p += 2;
        } else {
            out.push_back(*p);
        }
    }
    return out;
}

void Fields::clear() {
    items_.clear();
}

void Fields::parse(const char *body) {
    items_.clear();
    if (!body) return;

    const char *p = body;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strlen(p);

        // Split the pair at the first '='.
        const char *eq = (const char *)memchr(p, '=', len);
        if (eq) {
            std::string key = urlDecode(std::string(p, (size_t)(eq - p)).c_str());
            std::string value = urlDecode(std::string(eq + 1, len - (size_t)(eq - p) - 1).c_str());
            if (!key.empty()) items_.push_back(std::make_pair(key, value));
        }
        if (!amp) break;
        p = amp + 1;
    }
}

bool Fields::has(const char *key) const {
    if (!key) return false;
    for (size_t i = 0; i < items_.size(); i++) {
        if (items_[i].first == key) return true;
    }
    return false;
}

std::string Fields::get(const char *key, const char *fallback) const {
    if (!key) return fallback ? fallback : "";
    for (size_t i = 0; i < items_.size(); i++) {
        if (items_[i].first == key) return items_[i].second;
    }
    return fallback ? fallback : "";
}

int Fields::getInt(const char *key, int fallback) const {
    if (!has(key)) return fallback;
    const std::string v = get(key, "");
    if (v.empty()) return fallback;
    return atoi(v.c_str());
}

double Fields::getDouble(const char *key, double fallback) const {
    if (!has(key)) return fallback;
    const std::string v = get(key, "");
    if (v.empty()) return fallback;
    return atof(v.c_str());
}

bool Fields::getBool(const char *key) const {
    if (!has(key)) return false;
    std::string v = get(key, "");
    for (size_t i = 0; i < v.size(); i++) v[i] = (char)tolower((unsigned char)v[i]);
    return v == "on" || v == "1" || v == "true" || v == "yes";
}

std::string escape(const std::string &text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); i++) {
        switch (text[i]) {
            case '&':  out += "&amp;";  break;
            case '<':  out += "&lt;";   break;
            case '>':  out += "&gt;";   break;
            case '"':  out += "&quot;"; break;
            case '\'': out += "&#39;";  break;
            default:   out.push_back(text[i]); break;
        }
    }
    return out;
}

std::string trim(const std::string &text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && isspace((unsigned char)text[begin])) begin++;
    while (end > begin && isspace((unsigned char)text[end - 1])) end--;
    return text.substr(begin, end - begin);
}

bool startsWith(const std::string &text, const std::string &prefix) {
    if (prefix.size() > text.size()) return false;
    return text.compare(0, prefix.size(), prefix) == 0;
}

bool uriMatch(const char *uriTemplate, const char *uriToMatch) {
    if (!uriTemplate || !uriToMatch) return false;
    // The catch-all handler is registered last.
    if (strcmp(uriTemplate, "/*") == 0) return true;
    // Only the path counts; the query string is not part of the address.
    size_t len = 0;
    while (uriToMatch[len] && uriToMatch[len] != '?') len++;
    if (strlen(uriTemplate) != len) return false;
    return strncmp(uriTemplate, uriToMatch, len) == 0;
}

}  // namespace webform

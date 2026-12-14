#pragma once

// The certificate authorities curl checks a server against, as curl.se ships them (the
// Mozilla set), kept in the binary: see CaBundle.cpp. A NUL-terminated string of PEM
// blocks is what the trust store wants, so the literal is handed over as it is.
extern const char kCaBundle[];

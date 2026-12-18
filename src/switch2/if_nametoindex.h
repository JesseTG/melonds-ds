/* Switch 2 (libounce): the C library has no if_nametoindex; no interface is
 * known by name, as if_nametoindex reports for an unknown one. */
#pragma once

static inline unsigned int if_nametoindex(const char *ifname) {
    (void)ifname;
    return 0;
}

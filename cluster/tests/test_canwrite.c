/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Test helper: writes can_frame-shaped datagrams through write() on an AF_UNIX socket the shim
 * treats as CAN (CNSHIM_TEST_UNIX_IS_CAN), and prints every frame the peer received (v3: the shim
 * may add its clear frames before the one written). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
static void addr(struct sockaddr_un *a, const char *p) { memset(a, 0, sizeof(*a)); a->sun_family = AF_UNIX; strncpy(a->sun_path + 1, p, sizeof(a->sun_path) - 2); }   /* abstract */
int main(int argc, char **argv)
{
    struct sockaddr_un a, b;
    int rx = socket(AF_UNIX, SOCK_DGRAM, 0), tx = socket(AF_UNIX, SOCK_DGRAM, 0), i;
    char pa[200], pb[200];
    snprintf(pa, sizeof(pa), "cnshim-rx-%d-%s", (int)getpid(), argv[1]); snprintf(pb, sizeof(pb), "cnshim-tx-%d", (int)getpid());
    addr(&a, pa); addr(&b, pb);
    if (bind(rx, (void *)&a, sizeof(a)) || bind(tx, (void *)&b, sizeof(b)) || connect(tx, (void *)&a, sizeof(a))) return 2;
    for (i = 2; i < argc; i++) {
        uint8_t f[16] = {0}, got[16];
        unsigned id, j;
        sscanf(argv[i], "%x:", &id);
        memcpy(f, &id, 4); f[4] = 8;
        for (j = 0; j < 8; j++) sscanf(strchr(argv[i], ':') + 1 + 2 * j, "%2hhx", &f[8 + j]);
        if (write(tx, f, 16) != 16) return 3;
        usleep(20000);
        while (recv(rx, got, 16, MSG_DONTWAIT) == 16) {
            uint32_t gid;
            memcpy(&gid, got, 4);
            printf("%03X:", gid);
            for (j = 0; j < 8; j++) printf("%02X", got[8 + j]);
            printf("\n");
        }
    }
    return 0;
}

// SPDX-License-Identifier: MIT
#pragma once
#include <poll.h>

/* CV4L2Accel keeps one decoder open for the stream. */
struct decoder_ops {
    int (*start)(void);
    void (*stop)(void);
    int (*control)(int fd, unsigned long request, void *arg);
    int (*ready)(short events);
};

extern const struct decoder_ops decoder;

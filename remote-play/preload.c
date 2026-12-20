// SPDX-License-Identifier: MIT
// Keep host codecs out of Steam, the overlay and games. Only the native
// Remote Play executable can open the in-process video device.
#define _GNU_SOURCE
#include "bridge.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/videodev2.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

// A dependency's constructor can run before ours.
#define NEXT(name) (next_##name ? next_##name : (__typeof__(next_##name))dlsym(RTLD_NEXT, #name))
static int (*next_open)(const char *, int, ...);
static int (*next_close)(int);
static int (*next_ioctl)(int, unsigned long, ...);
static int (*next_poll)(struct pollfd *, nfds_t, int);
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int device = -1;
static atomic_bool slices, stateful;
static bool streaming;
static const struct decoder_ops *ops;

__attribute__((constructor)) static void init(void)
{
    next_open = dlsym(RTLD_NEXT, "open");
    next_close = dlsym(RTLD_NEXT, "close");
    next_ioctl = dlsym(RTLD_NEXT, "ioctl");
    next_poll = dlsym(RTLD_NEXT, "poll");
    const char suffix[] = "/steamrtarm64/streaming_client";
    char name[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", name, sizeof(name));
    streaming = n >= (ssize_t)sizeof(suffix) && n < PATH_MAX &&
                !memcmp(name + n - (sizeof(suffix) - 1), suffix, sizeof(suffix) - 1);
}

// On Linux AArch64 and x86-64, forward the third argument register
// unchanged. Callers of open and ioctl may omit it entirely.
int steam_open(const char *, int, mode_t) __asm__("open");
int steam_open(const char *path, int flags, mode_t mode)
{
    int fd = NEXT(open)(path, flags, mode);
    // Last slot in Steam's scan. Leave existing and inaccessible nodes alone.
    if (!streaming || fd >= 0 || errno != ENOENT || !slices || stateful ||
        (flags & O_ACCMODE) != O_RDWR || strcmp(path, "/dev/video-dec99"))
        return fd;

    pthread_mutex_lock(&lock);
    if (!ops) {
        void *lib = dlopen("$ORIGIN/remote-play-va.so", RTLD_NOW | RTLD_LOCAL);
        if (lib)
            ops = dlsym(lib, "decoder");
        if (!ops) {
            fprintf(stderr, "Remote Play could not load the H.264 backend (%s)\n", dlerror());
            if (lib)
                dlclose(lib);
        }
    }
    if (ops && device == -1) {
        fd = memfd_create("remote-play-h264", MFD_CLOEXEC);
        if (fd >= 0) {
            if (ops->start() == 0)
                device = fd;
            else {
                next_close(fd);
                fd = -1;
            }
        }
    }
    pthread_mutex_unlock(&lock);
    if (fd < 0)
        errno = ENOENT;
    return fd;
}

int close(int fd)
{
    if (fd >= 0 && fd == device) {
        pthread_mutex_lock(&lock);
        if (fd == device) {
            device = -1;
            ops->stop();
        }
        pthread_mutex_unlock(&lock);
    }
    return NEXT(close)(fd);
}

int steam_ioctl(int, unsigned long, unsigned long) __asm__("ioctl");
int steam_ioctl(int fd, unsigned long request, unsigned long arg)
{
    if (fd >= 0 && fd == device) {
        pthread_mutex_lock(&lock);
        int ret = fd == device ? ops->control(fd, request, (void *)arg) : -EBADF;
        pthread_mutex_unlock(&lock);
        if (ret < 0) {
            errno = -ret;
            return -1;
        }
        return ret;
    }
    int ret = NEXT(ioctl)(fd, request, arg);
    if (streaming && !ret && request == VIDIOC_ENUM_FMT) {
        struct v4l2_fmtdesc *fmt = (void *)arg;
        if (fmt->type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE) {
            if (fmt->pixelformat == V4L2_PIX_FMT_H264_SLICE)
                slices = true;
            if (fmt->pixelformat == V4L2_PIX_FMT_H264)
                stateful = true;
        }
    }
    return ret;
}

// Steam polls one queue at a time. A memfd itself would always appear ready.
int steam_poll(struct pollfd *, nfds_t, int) __asm__("poll");
int steam_poll(struct pollfd *fds, nfds_t count, int timeout)
{
    int fd = device;
    if (fd >= 0 && count == 1 && fds[0].fd == fd) {
        pthread_mutex_lock(&lock);
        int waitfd = fd == device ? ops->ready(fds[0].events) : -1;
        if (waitfd >= 0)
            waitfd = fcntl(waitfd, F_DUPFD_CLOEXEC, 0);
        pthread_mutex_unlock(&lock);
        if (waitfd < 0) {
            fds[0].revents = POLLERR;
            return 1;
        }
        struct pollfd p = {.fd = waitfd, .events = POLLIN};
        int ret = next_poll(&p, 1, timeout);
        next_close(waitfd);
        fds[0].revents = p.revents & POLLIN ? fds[0].events & (POLLIN | POLLOUT) : p.revents;
        return ret;
    }
    return NEXT(poll)(fds, count, timeout);
}

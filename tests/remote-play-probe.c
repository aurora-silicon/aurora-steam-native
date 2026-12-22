// SPDX-License-Identifier: MIT
// Supply just the physical device's ENUM_FMT result on a sentinel fd.
// All other ioctls, including VA-API and DMA_BUF_IOCTL_SYNC, are real.
#define _GNU_SOURCE
#include <linux/videodev2.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

int ioctl(int fd, unsigned long cmd, ...)
{
    va_list ap;
    va_start(ap, cmd);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (fd == -2 && cmd == VIDIOC_ENUM_FMT) {
        struct v4l2_fmtdesc *fmt = arg;
        fmt->pixelformat = fmt->index ? V4L2_PIX_FMT_H264 : V4L2_PIX_FMT_H264_SLICE;
        return 0;
    }
    return syscall(SYS_ioctl, fd, cmd, arg);
}

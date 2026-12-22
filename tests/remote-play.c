// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <gbm.h>
#include <linux/dma-buf.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define OUTPUT V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
#define CAPTURE V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE

static int video(void)
{
    return open("/dev/video-dec99", O_RDWR);
}

static void configure(int fd, unsigned type, unsigned memory, unsigned format, int w, int h)
{
    struct v4l2_format f = {.type = type,
                            .fmt.pix_mp = {.width = w, .height = h, .pixelformat = format}};
    assert(!ioctl(fd, VIDIOC_S_FMT, &f));
    assert(f.fmt.pix_mp.num_planes == 1);
    assert(!ioctl(fd, VIDIOC_G_FMT, &f));
    assert(f.fmt.pix_mp.pixelformat == format);
    struct v4l2_requestbuffers req = {.type = type, .memory = memory, .count = 16};
    assert(!ioctl(fd, VIDIOC_REQBUFS, &req));
    assert(!ioctl(fd, VIDIOC_STREAMON, &type));
}

static void decode(int fd, const char *filename)
{
    enum { stride = 384, height = 256, size = stride * height * 3 / 2 };
    unsigned out = OUTPUT, cap = CAPTURE;
    configure(fd, OUTPUT, V4L2_MEMORY_MMAP, V4L2_PIX_FMT_H264, 320, 240);
    configure(fd, CAPTURE, V4L2_MEMORY_DMABUF, V4L2_PIX_FMT_NV12, stride, height);
    struct v4l2_plane src, dst = {0};
    struct v4l2_buffer input = {
        .type = OUTPUT, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &src, .index = 16};
    struct v4l2_buffer capture = {
        .type = CAPTURE, .memory = V4L2_MEMORY_DMABUF, .length = 1, .m.planes = &dst, .index = 5};
    assert(ioctl(fd, VIDIOC_QUERYBUF, &input) == -1 && errno == EINVAL);
    input.index = 2;
    assert(!ioctl(fd, VIDIOC_QUERYBUF, &input));
    unsigned len = src.length;
    uint8_t *data = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, src.m.mem_offset);
    assert(data != MAP_FAILED);
    int drm = open("/dev/dri/renderD128", O_RDWR);
    struct gbm_device *gbm = gbm_create_device(drm);
    assert(gbm);
    struct gbm_bo *bo = gbm_bo_create(gbm, stride, height, GBM_FORMAT_XRGB8888, GBM_BO_USE_LINEAR);
    assert(bo);
    int dma = gbm_bo_get_fd(bo);
    uint8_t *pixels = mmap(NULL, size, PROT_READ, MAP_SHARED, dma, 0);
    assert(pixels != MAP_FAILED);

    struct pollfd readq = {.fd = fd, .events = POLLIN | POLLRDNORM};
    struct pollfd writeq = {.fd = fd, .events = POLLOUT | POLLWRNORM};
    assert(!poll(&readq, 1, 0) && !poll(&writeq, 1, 0));
    assert(ioctl(fd, VIDIOC_DQBUF, &capture) == -1 && errno == EAGAIN);
    dst.m.fd = -1;
    assert(ioctl(fd, VIDIOC_QBUF, &capture) == -1 && errno == EINVAL);
    FILE *stream = fopen(filename, "rb");
    assert(stream);
    uint8_t bytes[16384];
    size_t n = fread(bytes, 1, sizeof(bytes), stream);
    fclose(stream);
    uint8_t *au = bytes;
    for (int frame = 0; frame < 35; frame++) {
        // x264 emits one four-byte start code and AUD per access unit.
        assert(bytes + n - au >= 5 && !memcmp(au, "\0\0\0\1\x09", 5));
        uint8_t *end = memmem(au + 5, bytes + n - au - 5, "\0\0\0\1\x09", 5);
        if (!end)
            end = bytes + n;
        dst.m.fd = dma;
        assert(!ioctl(fd, VIDIOC_QBUF, &capture));
        assert(ioctl(fd, VIDIOC_QBUF, &capture) == -1 && errno == EINVAL);
        src.bytesused = 0;
        assert(ioctl(fd, VIDIOC_QBUF, &input) == -1 && errno == EINVAL);
        src.bytesused = len + 1;
        assert(ioctl(fd, VIDIOC_QBUF, &input) == -1 && errno == EINVAL);
        input.timestamp.tv_usec = 100 + frame;
        src.bytesused = end - au;
        memcpy(data, au, src.bytesused);
        au = end;
        assert(!ioctl(fd, VIDIOC_QBUF, &input));
        assert(poll(&readq, 1, 30) == 1 && (readq.revents & POLLIN));
        assert(poll(&writeq, 1, 0) == 1 && (writeq.revents & POLLOUT));
        assert(!ioctl(fd, VIDIOC_DQBUF, &capture) && capture.index == 5 && dst.m.fd == dma);
        assert(capture.timestamp.tv_usec == 100 + frame && dst.bytesused == size);
        assert(!ioctl(fd, VIDIOC_DQBUF, &input) && input.index == 2);
        assert(!poll(&readq, 1, 0) && !poll(&writeq, 1, 0));
        struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
        assert(!ioctl(dma, DMA_BUF_IOCTL_SYNC, &sync));
        unsigned uv = stride * height + stride * 119 + 318;
        assert(pixels[stride * 239 + 319] == 81 && pixels[uv] == 90 && pixels[uv + 1] == 240);
        sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
        assert(!ioctl(dma, DMA_BUF_IOCTL_SYNC, &sync));
    }
    assert(au == bytes + n);
    dst.m.fd = dma;
    assert(!ioctl(fd, VIDIOC_QBUF, &capture));
    assert(!ioctl(fd, VIDIOC_STREAMOFF, &cap));
    assert(!ioctl(fd, VIDIOC_STREAMOFF, &out));
    assert(!ioctl(fd, VIDIOC_STREAMON, &out));
    assert(!ioctl(fd, VIDIOC_STREAMON, &cap));
    assert(!poll(&readq, 1, 0) && !poll(&writeq, 1, 0));
    assert(!ioctl(fd, VIDIOC_QBUF, &capture));
    munmap(pixels, size);
    close(dma);
    gbm_bo_destroy(bo);
    gbm_device_destroy(gbm);
    close(drm);
    munmap(data, len);
}

int main(int argc, char **argv)
{
    assert(argc >= 2);
    assert(video() == -1 && errno == ENOENT);
    struct v4l2_fmtdesc fmt = {.type = OUTPUT};
    assert(!ioctl(-2, VIDIOC_ENUM_FMT, &fmt));
    assert(fmt.pixelformat == V4L2_PIX_FMT_H264_SLICE);
    if (!strcmp(argv[1], "stateful")) {
        fmt.index++;
        assert(!ioctl(-2, VIDIOC_ENUM_FMT, &fmt));
    }
    if (argc == 2) {
        assert(video() == -1 && errno == ENOENT);
        return 0;
    }
    for (int i = 0; i < 2; i++) {
        int fd = video();
        assert(fd >= 0);
        struct v4l2_capability caps;
        assert(!ioctl(fd, VIDIOC_QUERYCAP, &caps));
        assert(caps.device_caps == (V4L2_CAP_VIDEO_M2M_MPLANE | V4L2_CAP_STREAMING));
        assert(!ioctl(fd, VIDIOC_ENUM_FMT, &fmt) && fmt.pixelformat == V4L2_PIX_FMT_H264);
        fmt.index++;
        assert(ioctl(fd, VIDIOC_ENUM_FMT, &fmt) == -1 && errno == EINVAL);
        fmt.index = 0;
        if (i)
            decode(fd, argv[2]);
        assert(!close(fd));
    }
    return 0;
}

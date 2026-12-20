// SPDX-License-Identifier: MIT
// Stateful H.264 subset used by Steam's CV4L2Accel. libavcodec owns the
// parser, reference pictures and stateless controls via the host VA driver.
#include "bridge.h"
#include <errno.h>
#include <fcntl.h>
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext_vaapi.h>
#include <libavutil/imgutils.h>
#include <linux/dma-buf.h>
#include <linux/videodev2.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define OUTPUT V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
#define CAPTURE V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE

// Bound the per-stream memfd and keep each OUTPUT offset page aligned.
enum { MAX_DIM = 4096, MAX_SLOTS = 32, PACKET_SIZE = 4 << 20 };

struct slot {
    int fd, original_fd;
    bool queued;
    unsigned bytes;
    struct timeval timestamp;
};
struct queue {
    struct v4l2_pix_format_mplane fmt;
    bool running;
    int event;
    unsigned count, head, used, done;
    unsigned order[MAX_SLOTS];
    struct slot slot[MAX_SLOTS];
};
static struct queue out, cap;
static AVCodecContext *codec;
static AVFrame *picture, *nv12;
static AVPacket *packet;
static uint8_t *input;

static enum AVPixelFormat va_format(AVCodecContext *ctx, const enum AVPixelFormat *fmt)
{
    (void)ctx;
    for (; *fmt != AV_PIX_FMT_NONE; ++fmt)
        if (*fmt == AV_PIX_FMT_VAAPI)
            return *fmt;
    return AV_PIX_FMT_NONE;
}

static void reset(struct queue *q)
{
    for (unsigned i = 0; i < q->count; ++i) {
        if (q == &cap && q->slot[i].queued)
            close(q->slot[i].fd);
        q->slot[i].queued = false;
    }
    q->running = false;
    q->head = q->used = q->done = 0;
    eventfd_t value;
    while (q->event >= 0 && eventfd_read(q->event, &value) == 0)
        ;
}

static void stop(void)
{
    reset(&out);
    reset(&cap);
    if (out.event >= 0)
        close(out.event);
    if (cap.event >= 0)
        close(cap.event);
    if (input)
        munmap(input, out.count * PACKET_SIZE);
    input = NULL;
    avcodec_free_context(&codec);
    av_frame_free(&picture);
    av_frame_free(&nv12);
    av_packet_free(&packet);
}

static int start(void)
{
    const AVCodec *h264 = avcodec_find_decoder_by_name("h264");
    if (!h264)
        return -ENODEV;
    const AVCodecHWConfig *hw;
    for (int i = 0; (hw = avcodec_get_hw_config(h264, i)); ++i)
        if (hw->pix_fmt == AV_PIX_FMT_VAAPI &&
            (hw->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX))
            break;
    if (!hw)
        return -ENODEV;

    out = (struct queue){.event = eventfd(0, EFD_SEMAPHORE | EFD_NONBLOCK | EFD_CLOEXEC)};
    cap = (struct queue){.event = eventfd(0, EFD_SEMAPHORE | EFD_NONBLOCK | EFD_CLOEXEC)};
    codec = avcodec_alloc_context3(h264);
    picture = av_frame_alloc();
    nv12 = av_frame_alloc();
    packet = av_packet_alloc();
    if (!codec || !picture || !nv12 || !packet || out.event < 0 || cap.event < 0)
        goto fail;

    if (av_hwdevice_ctx_create(&codec->hw_device_ctx, AV_HWDEVICE_TYPE_VAAPI, NULL, NULL, 0) < 0)
        goto fail;
    AVHWDeviceContext *device = (void *)codec->hw_device_ctx->data;
    AVVAAPIDeviceContext *va = device->hwctx;
    // The request driver can describe a format even without a decoder.
    // Creating a config also checks the selected device and entry point.
    VAConfigID config;
    VAConfigAttrib attr = {.type = VAConfigAttribRTFormat, .value = VA_RT_FORMAT_YUV420};
    if (vaCreateConfig(va->display, VAProfileH264High, VAEntrypointVLD, &attr, 1, &config) !=
        VA_STATUS_SUCCESS)
        goto fail;
    vaDestroyConfig(va->display, config);
    codec->get_format = va_format;
    codec->thread_count = 1;
    codec->flags |= AV_CODEC_FLAG_LOW_DELAY;
    codec->max_pixels = MAX_DIM * MAX_DIM;
    if (avcodec_open2(codec, h264, NULL) == 0)
        return 0;
fail:
    stop();
    return -ENODEV;
}

static int sync_buffer(int fd, unsigned flags)
{
    struct dma_buf_sync sync = {.flags = flags | DMA_BUF_SYNC_WRITE};
    int rc;
    do {
        rc = ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
    } while (rc < 0 && (errno == EINTR || errno == EAGAIN));
    return rc < 0 ? -errno : 0;
}

static int copy_picture(int fd)
{
    unsigned stride = cap.fmt.width, height = cap.fmt.height;
    unsigned size = cap.fmt.plane_fmt[0].sizeimage;
    if (out.fmt.width > stride || out.fmt.height > height || picture->format != AV_PIX_FMT_VAAPI ||
        picture->width != (int)out.fmt.width || picture->height != (int)out.fmt.height)
        return -EINVAL;
    av_frame_unref(nv12);
    nv12->format = AV_PIX_FMT_NV12;
    if (av_hwframe_transfer_data(nv12, picture, 0) < 0)
        return -EIO;
    uint8_t *dst = mmap(NULL, size, PROT_WRITE, MAP_SHARED, fd, 0);
    if (dst == MAP_FAILED)
        return -errno;
    int ret = sync_buffer(fd, DMA_BUF_SYNC_START);
    if (!ret) {
        // Steam allocates one linear plane. Chroma follows the padded luma
        // height, even when the visible stream is e.g. 720 lines high.
        for (int i = 0; i < 2; ++i)
            av_image_copy_plane(dst + i * stride * height, stride, nv12->data[i], nv12->linesize[i],
                                picture->width, picture->height >> i);
        ret = sync_buffer(fd, DMA_BUF_SYNC_END);
    }
    munmap(dst, size);
    return ret;
}

static void complete(struct queue *q)
{
    q->done++;
    eventfd_write(q->event, 1);
}

// Remote Play queues one Annex B access unit, then waits for its picture.
static int submit(struct v4l2_buffer *b)
{
    struct v4l2_plane *p = b->m.planes;
    if (!out.running || !cap.running || cap.done == cap.used)
        return -EAGAIN;
    if (p->bytesused <= p->data_offset || p->bytesused > PACKET_SIZE || b->timestamp.tv_sec < 0 ||
        b->timestamp.tv_sec > INT32_MAX || b->timestamp.tv_usec < 0 ||
        b->timestamp.tv_usec >= 1000000)
        return -EINVAL;
    if (av_new_packet(packet, p->bytesused - p->data_offset) < 0)
        return -ENOMEM;
    memcpy(packet->data, input + b->index * PACKET_SIZE + p->data_offset, packet->size);
    packet->pts = b->timestamp.tv_sec * 1000000 + b->timestamp.tv_usec;
    int ret = avcodec_send_packet(codec, packet);
    av_packet_unref(packet);
    if (ret < 0)
        return -EIO;
    ret = avcodec_receive_frame(codec, picture);
    if (ret == AVERROR(EAGAIN))
        return 0;
    if (ret < 0)
        return -EIO;
    struct slot *dst = &cap.slot[cap.order[(cap.head + cap.done) % MAX_SLOTS]];
    ret = copy_picture(dst->fd);
    if (!ret) {
        dst->timestamp = (struct timeval){picture->pts / 1000000, picture->pts % 1000000};
        dst->bytes = cap.fmt.plane_fmt[0].sizeimage;
        complete(&cap);
    }
    av_frame_unref(picture);
    return ret;
}

static int queue_buffer(struct queue *q, struct v4l2_buffer *b)
{
    if (b->index >= q->count || q->slot[b->index].queued)
        return -EINVAL;
    struct slot *s = &q->slot[b->index];
    if (q == &cap) {
        int fd = b->m.planes->m.fd;
        struct stat st;
        if (b->m.planes->data_offset || fstat(fd, &st) ||
            st.st_size < cap.fmt.plane_fmt[0].sizeimage)
            return -EINVAL;
        s->original_fd = fd;
        s->fd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
        if (s->fd < 0)
            return -errno;
    } else {
        int ret = submit(b);
        if (ret)
            return ret;
        s->bytes = b->m.planes->bytesused;
        s->timestamp = b->timestamp;
        complete(q);
    }
    s->queued = true;
    q->order[(q->head + q->used++) % MAX_SLOTS] = b->index;
    return 0;
}

static int buffer(unsigned long cmd, struct v4l2_buffer *b)
{
    struct queue *q = b->type == OUTPUT ? &out : &cap;
    if ((b->type != OUTPUT && b->type != CAPTURE) || b->length < 1 || !b->m.planes ||
        b->memory != (q == &out ? V4L2_MEMORY_MMAP : V4L2_MEMORY_DMABUF))
        return -EINVAL;
    if (cmd == VIDIOC_QBUF)
        return queue_buffer(q, b);
    struct v4l2_plane *p = b->m.planes;
    *p = (struct v4l2_plane){.length = q->fmt.plane_fmt[0].sizeimage};
    b->length = 1;
    if (cmd == VIDIOC_QUERYBUF) {
        if (b->index >= q->count || q != &out)
            return -EINVAL;
        p->m.mem_offset = b->index * PACKET_SIZE;
        return 0;
    }
    if (!q->done)
        return -EAGAIN;
    eventfd_t value;
    if (eventfd_read(q->event, &value))
        return -errno;
    q->used--;
    q->done--;
    b->index = q->order[q->head];
    q->head = (q->head + 1) % MAX_SLOTS;
    struct slot *s = &q->slot[b->index];
    s->queued = false;
    b->flags = V4L2_BUF_FLAG_TIMESTAMP_COPY;
    b->timestamp = s->timestamp;
    p->bytesused = s->bytes;
    if (q == &cap) {
        p->m.fd = s->original_fd;
        close(s->fd);
    } else
        p->m.mem_offset = b->index * PACKET_SIZE;
    return 0;
}

static int request_buffers(int fd, struct v4l2_requestbuffers *r)
{
    struct queue *q = r->type == OUTPUT ? &out : &cap;
    if ((r->type != OUTPUT && r->type != CAPTURE) || !q->fmt.width || q->running ||
        r->count > MAX_SLOTS || r->memory != (q == &out ? V4L2_MEMORY_MMAP : V4L2_MEMORY_DMABUF))
        return -EINVAL;
    reset(q);
    if (q == &out) {
        if (input)
            munmap(input, q->count * PACKET_SIZE);
        input = NULL;
        q->count = 0;
        unsigned size = r->count * PACKET_SIZE;
        if (ftruncate(fd, size))
            return -errno;
        if (size) {
            void *map = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
            if (map == MAP_FAILED)
                return -errno;
            input = map;
        }
    }
    q->count = r->count;
    return 0;
}

static int format(unsigned long cmd, struct v4l2_format *f)
{
    struct queue *q = f->type == OUTPUT ? &out : &cap;
    if (f->type != OUTPUT && f->type != CAPTURE)
        return -EINVAL;
    if (cmd == VIDIOC_S_FMT) {
        struct v4l2_pix_format_mplane *p = &f->fmt.pix_mp;
        unsigned w = p->width, h = p->height;
        if (q->count || !w || !h || (w | h) & 1 || w > MAX_DIM || h > MAX_DIM ||
            p->pixelformat != (q == &out ? V4L2_PIX_FMT_H264 : V4L2_PIX_FMT_NV12))
            return -EINVAL;
        if (q == &cap && (w < out.fmt.width || h < out.fmt.height))
            return -EINVAL;
        q->fmt = (struct v4l2_pix_format_mplane){
            .width = w,
            .height = h,
            .pixelformat = p->pixelformat,
            .num_planes = 1,
            .field = V4L2_FIELD_NONE,
            .plane_fmt = {{.sizeimage = q == &out ? PACKET_SIZE : w * h * 3 / 2,
                           .bytesperline = q == &out ? 0 : w}}};
    }
    f->fmt.pix_mp = q->fmt;
    return q->fmt.width ? 0 : -EINVAL;
}

static int control(int fd, unsigned long cmd, void *arg)
{
    if (!arg)
        return -EFAULT;
    switch (cmd) {
    case VIDIOC_QUERYCAP: {
        unsigned caps = V4L2_CAP_VIDEO_M2M_MPLANE | V4L2_CAP_STREAMING;
        *(struct v4l2_capability *)arg =
            (struct v4l2_capability){.driver = "remote-play",
                                     .card = "VA-API H.264",
                                     .device_caps = caps,
                                     .capabilities = caps | V4L2_CAP_DEVICE_CAPS};
        return 0;
    }
    case VIDIOC_ENUM_FMT: {
        struct v4l2_fmtdesc *f = arg;
        if (f->index || (f->type != OUTPUT && f->type != CAPTURE))
            return -EINVAL;
        f->pixelformat = f->type == OUTPUT ? V4L2_PIX_FMT_H264 : V4L2_PIX_FMT_NV12;
        f->flags = f->type == OUTPUT ? V4L2_FMT_FLAG_COMPRESSED : 0;
        return 0;
    }
    case VIDIOC_S_FMT:
    case VIDIOC_G_FMT:
        return format(cmd, arg);
    case VIDIOC_REQBUFS:
        return request_buffers(fd, arg);
    case VIDIOC_QUERYBUF:
    case VIDIOC_QBUF:
    case VIDIOC_DQBUF:
        return buffer(cmd, arg);
    case VIDIOC_STREAMON:
    case VIDIOC_STREAMOFF: {
        unsigned type = *(unsigned *)arg;
        struct queue *q = type == OUTPUT ? &out : &cap;
        if ((type != OUTPUT && type != CAPTURE) || !q->count)
            return -EINVAL;
        if (cmd == VIDIOC_STREAMON) {
            if (q == &out && !q->running)
                fprintf(stderr, "Remote Play using VA-API H.264 at %ux%u\n", out.fmt.width,
                        out.fmt.height);
            q->running = true;
        } else {
            reset(q);
            avcodec_flush_buffers(codec);
        }
        return 0;
    }
    default:
        return -ENOTTY;
    }
}

static int ready(short events)
{
    return events & POLLIN ? cap.event : events & POLLOUT ? out.event : -1;
}

const struct decoder_ops decoder = {start, stop, control, ready};

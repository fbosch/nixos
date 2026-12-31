#include <fcntl.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libexif/exif-data.h>
#include <libswscale/swscale.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <turbojpeg.h>
#include <unistd.h>

static AVBufferRef *cuda;
static AVCodecContext *cached;
static struct SwsContext *scale;

// One packet per request: two big-endian dimensions followed by packed RGB.
static void reply(int socket, const AVFrame *frame) {
  int w = frame->width, h = frame->height;
  int width = w >= h ? 256 : (256 * w + h / 2) / h;
  int height = h >= w ? 256 : (256 * h + w / 2) / w;
  if (!width || !height)
    return;
  size_t size = 4 + width * height * 3;
  // swscale may write padding past the last pixel.
  uint8_t *data = av_malloc(size + AV_INPUT_BUFFER_PADDING_SIZE);
  if (!data)
    return;
  data[0] = width >> 8;
  data[1] = width;
  data[2] = height >> 8;
  data[3] = height;
  scale =
      sws_getCachedContext(scale, w, h, frame->format, width, height,
                           AV_PIX_FMT_RGB24, SWS_BILINEAR, NULL, NULL, NULL);
  uint8_t *planes[4] = {data + 4};
  int strides[4] = {width * 3};
  const int *matrix = sws_getCoefficients(
      frame->colorspace == AVCOL_SPC_BT709 ? SWS_CS_ITU709 : SWS_CS_DEFAULT);
  if (scale &&
      sws_setColorspaceDetails(scale, matrix,
                               frame->color_range == AVCOL_RANGE_JPEG, matrix,
                               1, 0, 1 << 16, 1 << 16) >= 0 &&
      sws_scale(scale, (const uint8_t *const *)frame->data, frame->linesize, 0,
                h, planes, strides) == height)
    send(socket, data, size, MSG_NOSIGNAL);
  av_free(data);
}

static void jpeg_preview(int fd, int socket) {
  unsigned char header[131072];
  ssize_t length = pread(fd, header, sizeof header, 0);
  if (length < 4 || header[0] != 255 || header[1] != 216)
    return;
  ExifData *exif = exif_data_new_from_data(header, length);
  if (!exif)
    return;
  int w, h, sub, cs, original_w, original_h;
  tjhandle decoder = NULL;
  AVFrame *rgb = NULL;
  if (!exif->data || exif->size < 4 || exif->size > 65535)
    goto done;
  for (int i = EXIF_IFD_0; i <= EXIF_IFD_1; i++) {
    ExifEntry *orientation =
        exif_content_get_entry(exif->ifd[i], EXIF_TAG_ORIENTATION);
    if (orientation &&
        (orientation->format != EXIF_FORMAT_SHORT || orientation->size != 2 ||
         exif_get_short(orientation->data, exif_data_get_byte_order(exif)) !=
             1))
      goto done;
  }
  decoder = tjInitDecompress();
  // Defer cropped, undersized and rotated previews to the normal JPEG loader.
  if (!decoder ||
      tjDecompressHeader3(decoder, header, length, &original_w, &original_h,
                          &sub, &cs) < 0 ||
      tjDecompressHeader3(decoder, exif->data, exif->size, &w, &h, &sub, &cs) <
          0 ||
      w > 1024 || h > 1024 || (w < 256 && h < 256) || w > original_w ||
      h > original_h ||
      abs(w * original_h - h * original_w) > FFMAX(original_w, original_h))
    goto done;
  rgb = av_frame_alloc();
  if (!rgb)
    goto done;
  rgb->width = w;
  rgb->height = h;
  rgb->format = AV_PIX_FMT_RGB24;
  rgb->color_range = AVCOL_RANGE_JPEG;
  if (av_frame_get_buffer(rgb, 32) == 0 &&
      tjDecompress2(decoder, exif->data, exif->size, rgb->data[0], w,
                    rgb->linesize[0], h, TJPF_RGB, TJFLAG_STOPONWARNING) == 0)
    reply(socket, rgb);
done:
  if (decoder)
    tjDestroy(decoder);
  av_frame_free(&rgb);
  exif_data_unref(exif);
}

static int input(void *ptr, uint8_t *buf, int size) {
  int n = read(*(int *)ptr, buf, size);
  return n > 0 ? n : n == 0 ? AVERROR_EOF : AVERROR(errno);
}
static int64_t seek(void *ptr, int64_t pos, int whence) {
  int fd = *(int *)ptr;
  struct stat st;
  if (whence == AVSEEK_SIZE)
    return fstat(fd, &st) ? AVERROR(errno) : st.st_size;
  off_t offset = lseek(fd, pos, whence);
  return offset < 0 ? AVERROR(errno) : offset;
}
static int reject_open(AVFormatContext *s, AVIOContext **p, const char *url,
                       int flags, AVDictionary **opts) {
  return AVERROR(EACCES);
}
static enum AVPixelFormat gpu_format(AVCodecContext *ctx,
                                     const enum AVPixelFormat *fmt) {
  for (; *fmt != AV_PIX_FMT_NONE; fmt++)
    if (*fmt == AV_PIX_FMT_CUDA)
      return *fmt;
  return AV_PIX_FMT_NONE;
}
static AVCodecContext *decoder_for(AVStream *stream) {
  const AVCodecParameters *p = stream->codecpar;
  if (cached && cached->extradata_size == p->extradata_size &&
      p->extradata_size > 0 &&
      !memcmp(cached->extradata, p->extradata, p->extradata_size) &&
      !av_cmp_q(cached->pkt_timebase, stream->time_base)) {
    AVCodecContext *dec = cached;
    cached = NULL;
    // Keep hardware surfaces, never delayed frames from a previous file.
    avcodec_flush_buffers(dec);
    return dec;
  }
  avcodec_free_context(&cached);
  if (!cuda &&
      av_hwdevice_ctx_create(&cuda, AV_HWDEVICE_TYPE_CUDA, NULL, NULL, 0) < 0)
    return NULL;
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
  if (!codec)
    return NULL;
  AVCodecContext *dec = avcodec_alloc_context3(codec);
  if (!dec || avcodec_parameters_to_context(dec, p) < 0)
    goto fail;
  dec->hw_device_ctx = av_buffer_ref(cuda);
  dec->pkt_timebase = stream->time_base;
  dec->flags |= AV_CODEC_FLAG_LOW_DELAY;
  dec->get_format = gpu_format;
  dec->thread_count = 1;
  dec->max_pixels = 8192 * 4320;
  if (dec->hw_device_ctx && avcodec_open2(dec, codec, NULL) == 0)
    return dec;
fail:
  avcodec_free_context(&dec);
  return NULL;
}

static void hevc(int fd, int socket, int still) {
  AVFormatContext *fmt = avformat_alloc_context();
  AVCodecContext *dec = NULL;
  AVPacket *pkt = av_packet_alloc();
  AVFrame *raw = av_frame_alloc(), *host = av_frame_alloc();
  uint8_t *buffer = av_malloc(32768);
  AVIOContext *io =
      buffer ? avio_alloc_context(buffer, 32768, 0, &fd, input, NULL, seek)
             : NULL;
  if (!io)
    av_free(buffer);
  if (!io || !fmt || !pkt || !raw || !host)
    goto done;
  fmt->pb = io;
  fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
  fmt->io_open = reject_open;
  fmt->max_streams = 16;
  const AVInputFormat *mov = av_find_input_format("mov");
  if (!mov || avformat_open_input(&fmt, NULL, mov, NULL) < 0 ||
      fmt->nb_stream_groups)
    goto done;
  int index = -1;
  for (unsigned i = 0; i < fmt->nb_streams; i++) {
    if (fmt->streams[i]->codecpar->codec_type != AVMEDIA_TYPE_VIDEO)
      continue;
    if (index >= 0)
      goto done;
    index = i;
  }
  if (index < 0)
    goto done;
  AVStream *v = fmt->streams[index];
  AVCodecParameters *p = v->codecpar;
  if (p->codec_id != AV_CODEC_ID_HEVC || p->width < 1 || p->height < 1 ||
      (int64_t)p->width * p->height < 3840 * 2160 || p->width > 8192 ||
      p->height > 8192 || (int64_t)p->width * p->height > 8192 * 4320 ||
      p->nb_coded_side_data || (v->disposition & AV_DISPOSITION_ATTACHED_PIC) ||
      (v->sample_aspect_ratio.num > 0 &&
       av_cmp_q(v->sample_aspect_ratio, (AVRational){1, 1})))
    goto done;
  if (still) {
    AVDictionaryEntry *brand =
        av_dict_get(fmt->metadata, "major_brand", NULL, 0);
    if (!brand || strcmp(brand->value, "heic") || fmt->nb_streams != 1 ||
        v->nb_frames != 1)
      goto done;
  } else {
    if (v->duration <= 0)
      goto done;
    int64_t seconds = av_rescale_q_rnd(v->duration, v->time_base,
                                       (AVRational){1, 1}, AV_ROUND_DOWN) /
                      10;
    if (av_seek_frame(fmt, index,
                      av_rescale_q(seconds, (AVRational){1, 1}, v->time_base),
                      0) < 0)
      goto done;
  }
  for (int i = 0; i < 64; i++) {
    if (av_read_frame(fmt, pkt) < 0)
      goto done;
    if (pkt->stream_index == index)
      break;
    av_packet_unref(pkt);
  }
  if (!pkt->size || !(pkt->flags & AV_PKT_FLAG_KEY))
    goto done;
  dec = decoder_for(v);
  if (!dec || avcodec_send_packet(dec, pkt) < 0)
    goto done;
  int ret = avcodec_receive_frame(dec, raw);
  if (ret == AVERROR(EAGAIN) && avcodec_send_packet(dec, NULL) == 0)
    ret = avcodec_receive_frame(dec, raw);
  if (ret < 0 || raw->format != AV_PIX_FMT_CUDA || raw->width != p->width ||
      raw->height != p->height || raw->decode_error_flags ||
      raw->color_trc == AVCOL_TRC_SMPTE2084 ||
      raw->color_trc == AVCOL_TRC_ARIB_STD_B67 ||
      av_frame_get_side_data(raw, AV_FRAME_DATA_DISPLAYMATRIX) ||
      av_frame_get_side_data(raw, AV_FRAME_DATA_ICC_PROFILE) ||
      av_hwframe_transfer_data(host, raw, 0) < 0 ||
      host->format != AV_PIX_FMT_NV12 || av_frame_copy_props(host, raw) < 0)
    goto done;
  reply(socket, host);
  cached = dec;
  dec = NULL;
done:
  av_packet_free(&pkt);
  av_frame_free(&raw);
  av_frame_free(&host);
  avcodec_free_context(&dec);
  avformat_close_input(&fmt);
  if (io)
    av_freep(&io->buffer);
  avio_context_free(&io);
}

static void handle(int sock) {
  struct ucred cred;
  socklen_t len = sizeof cred;
  if (getsockopt(sock, SOL_SOCKET, SO_PEERCRED, &cred, &len) ||
      cred.uid != getuid())
    return;
  char tag;
  struct iovec request = {&tag, 1};
  union {
    struct cmsghdr align;
    char bytes[CMSG_SPACE(sizeof(int))];
  } control = {0};
  struct msghdr msg = {.msg_iov = &request,
                       .msg_iovlen = 1,
                       .msg_control = control.bytes,
                       .msg_controllen = sizeof control.bytes};
  ssize_t n = recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
  if (n < 0)
    return;
  struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
  if (!c || c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
    return;
  // Close every received FD, including malformed requests with extra rights.
  int *fds = (int *)CMSG_DATA(c);
  size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
  if (n == 1 && count == 1 && !(msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC))) {
    int fd = fds[0];
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 &&
        (fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDONLY) {
      if (tag == 'J')
        jpeg_preview(fd, sock);
      else if (tag == 'T' || tag == 'H')
        hevc(fd, sock, tag == 'H');
    }
  }
  for (size_t i = 0; i < count; i++)
    close(fds[i]);
}

int main(void) {
  av_log_set_level(AV_LOG_QUIET);
  struct pollfd listener = {3, POLLIN, 0};
  while (poll(&listener, 1, 30000) > 0 && (listener.revents & POLLIN)) {
    int sock = accept4(3, NULL, NULL, SOCK_CLOEXEC);
    if (sock < 0)
      return 1;
    // The client falls back after two seconds; bound stalled decoders too.
    alarm(5);
    handle(sock);
    close(sock);
    alarm(0);
  }
  return 0;
}

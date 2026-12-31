#include <fcntl.h>
#include <libavcodec/avcodec.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libexif/exif-data.h>
#include <libswscale/swscale.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <turbojpeg.h>
#include <unistd.h>

static AVBufferRef *cuda;
static AVCodecContext *cached;
static struct SwsContext *scale;

static void thumbnail_size(const AVFrame *frame, int *width, int *height) {
  int w = frame->width, h = frame->height;
  *width = w >= h ? 256 : (256 * w + h / 2) / h;
  *height = h >= w ? 256 : (256 * h + w / 2) / w;
}

// One packet per request: two big-endian dimensions followed by packed RGB.
static void reply(int socket, const AVFrame *frame) {
  int w = frame->width, h = frame->height, width, height;
  thumbnail_size(frame, &width, &height);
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
// The source retains a reference to the decoder's CUDA frame pool. Reusing the
// graph across different pools can pin old surfaces or mix incompatible frames.
static AVFilterGraph *graph;
static AVFilterContext *source, *sink;
static const AVHWFramesContext *pool;

static int matches(const AVCodecContext *dec, const AVStream *stream) {
  const AVCodecParameters *p = stream->codecpar;
  // VP9 can have no extradata. Never reuse a decoder based on headers alone.
  return dec && dec->codec_id == p->codec_id && dec->width == p->width &&
         dec->height == p->height && dec->extradata_size == p->extradata_size &&
         (!p->extradata_size ||
          !memcmp(dec->extradata, p->extradata, p->extradata_size)) &&
         !av_cmp_q(dec->pkt_timebase, stream->time_base);
}

static AVCodecContext *decoder_for(AVStream *stream) {
  static AVCodecContext *pending;
  const AVCodecParameters *p = stream->codecpar;
  if (matches(cached, stream)) {
    avcodec_free_context(&pending);
    AVCodecContext *dec = cached;
    cached = NULL;
    // Keep hardware surfaces, never delayed frames from a previous file.
    avcodec_flush_buffers(dec);
    return dec;
  }
  // Opening NVDEC for every different file is slower than Nemo's CPU pool.
  // Let Nemo handle the first mismatch; only switch on a second matching file.
  if (cached && !matches(pending, stream)) {
    avcodec_free_context(&pending);
    pending = avcodec_alloc_context3(NULL);
    if (pending && avcodec_parameters_to_context(pending, p) == 0)
      pending->pkt_timebase = stream->time_base;
    else
      avcodec_free_context(&pending);
    return NULL;
  }
  avcodec_free_context(&pending);
  avfilter_graph_free(&graph);
  avcodec_free_context(&cached);
  if (!cuda &&
      av_hwdevice_ctx_create(&cuda, AV_HWDEVICE_TYPE_CUDA, NULL, NULL, 0) < 0)
    return NULL;
  // The default AV1 decoder may be dav1d, which cannot negotiate CUDA frames.
  const AVCodec *codec = p->codec_id == AV_CODEC_ID_AV1
                             ? avcodec_find_decoder_by_name("av1")
                             : avcodec_find_decoder(p->codec_id);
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

static int configure_scaler(const AVFrame *frame, int width, int height) {
  const AVFilter *scaler = avfilter_get_by_name("scale_cuda");
  if (!scaler || !(graph = avfilter_graph_alloc()))
    return -1;
  graph->nb_threads = 1;
  source =
      avfilter_graph_alloc_filter(graph, avfilter_get_by_name("buffer"), "in");
  AVBufferSrcParameters *params = av_buffersrc_parameters_alloc();
  if (!params)
    return -1;
  params->format = frame->format;
  params->width = frame->width;
  params->height = frame->height;
  params->time_base = (AVRational){1, 1};
  params->sample_aspect_ratio = (AVRational){1, 1};
  params->color_space = frame->colorspace;
  params->color_range = frame->color_range;
  params->chroma_location = frame->chroma_location;
  params->hw_frames_ctx = frame->hw_frames_ctx;
  int ret = source ? av_buffersrc_parameters_set(source, params) : -1;
  av_free(params);
  AVFilterContext *resize;
  char args[64];
  snprintf(args, sizeof args, "w=%d:h=%d:interp_algo=lanczos", width, height);
  if (ret < 0 || avfilter_init_str(source, NULL) < 0 ||
      avfilter_graph_create_filter(&resize, scaler, "resize", args, NULL,
                                   graph) < 0 ||
      avfilter_graph_create_filter(&sink, avfilter_get_by_name("buffersink"),
                                   "out", NULL, NULL, graph) < 0 ||
      avfilter_link(source, 0, resize, 0) < 0 ||
      avfilter_link(resize, 0, sink, 0) < 0 ||
      avfilter_graph_config(graph, NULL) < 0)
    return -1;
  pool = (const AVHWFramesContext *)frame->hw_frames_ctx->data;
  return 0;
}

// First-use CUDA JIT can block the entire device context for several seconds.
// Prime the private driver cache in a separate process, never on a request's
// critical path. A failed warm-up leaves this worker on software scaling.
static int scaler_ready(void) {
  static pid_t child;
  static int ready;
  if (!child) {
    const char *ffmpeg = getenv("FFMPEG");
    if (!ffmpeg)
      return 0;
    child = fork();
    if (!child) {
      close(3);
      execl(ffmpeg, ffmpeg, "-nostdin", "-v", "error", "-init_hw_device",
            "cuda=g:0", "-filter_hw_device", "g", "-filter_threads", "1", "-f",
            "lavfi", "-i", "nullsrc=s=128x128,format=nv12", "-vf",
            "hwupload,scale_cuda=32:32:interp_algo=lanczos", "-frames:v", "1",
            "-f", "null", "-", (char *)NULL);
      _exit(1);
    }
  }
  if (child > 0) {
    int status;
    if (waitpid(child, &status, WNOHANG) == child) {
      child = -1;
      ready = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }
  }
  return ready;
}

static int download_thumbnail(AVFrame *host, AVFrame *raw) {
  const AVHWFramesContext *frames =
      raw->hw_frames_ctx ? (const AVHWFramesContext *)raw->hw_frames_ctx->data
                         : NULL;
  if (!frames || frames->sw_format != AV_PIX_FMT_NV12)
    return -1;
  int width, height;
  thumbnail_size(raw, &width, &height);
  // Preserve exact dimensions when NV12 chroma alignment would round them.
  if (width && height && width % 2 == 0 && height % 2 == 0 && scaler_ready()) {
    if (graph && pool != frames)
      avfilter_graph_free(&graph);
    AVFrame *small = av_frame_alloc();
    if (small && (graph || configure_scaler(raw, width, height) == 0) &&
        av_buffersrc_write_frame(source, raw) == 0 &&
        av_buffersink_get_frame(sink, small) == 0 && small->width == width &&
        small->height == height &&
        av_hwframe_transfer_data(host, small, 0) == 0) {
      av_frame_free(&small);
      return 0;
    }
    // Never leave queued output for the next file. write_frame kept raw intact.
    av_frame_free(&small);
    avfilter_graph_free(&graph);
    av_frame_unref(host);
  }
  return av_hwframe_transfer_data(host, raw, 0);
}

static int seek_preview(AVFormatContext *fmt, AVStream *stream, int matroska) {
  // Matroska usually has a container duration but no per-track duration.
  int64_t duration = stream->duration > 0 ? stream->duration : fmt->duration;
  AVRational base = stream->duration > 0 ? stream->time_base : AV_TIME_BASE_Q;
  if (duration <= 0)
    return -1;
  int64_t seconds =
      av_rescale_q_rnd(duration, base, (AVRational){1, 1}, AV_ROUND_DOWN) / 10;
  int64_t target = av_rescale_q(seconds, (AVRational){1, 1}, stream->time_base);
  return av_seek_frame(fmt, stream->index, target,
                       matroska ? AVSEEK_FLAG_BACKWARD : 0);
}

static void media_preview(int fd, int socket, char tag) {
  int still = tag == 'H' || tag == 'A';
  int matroska = tag == 'M';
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
  const AVInputFormat *format =
      av_find_input_format(matroska ? "matroska" : "mov");
  if (!format || avformat_open_input(&fmt, NULL, format, NULL) < 0 ||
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
  int64_t pixels = (int64_t)p->width * p->height;
  int minimum = tag == 'H' ? 3840 * 2160 : still ? 1920 * 1080 : 1280 * 720;
  if (p->width < 1 || p->height < 1 || pixels < minimum || p->width > 8192 ||
      p->height > 8192 || pixels > 8192 * 4320 ||
      av_dict_get(v->metadata, "alpha_mode", NULL, 0) ||
      p->nb_coded_side_data || (v->disposition & AV_DISPOSITION_ATTACHED_PIC) ||
      (v->sample_aspect_ratio.num > 0 &&
       av_cmp_q(v->sample_aspect_ratio, (AVRational){1, 1})))
    goto done;
  if (still) {
    AVDictionaryEntry *brand =
        av_dict_get(fmt->metadata, "major_brand", NULL, 0);
    const char *expected = tag == 'H' ? "heic" : "avif";
    enum AVCodecID codec = tag == 'H' ? AV_CODEC_ID_HEVC : AV_CODEC_ID_AV1;
    if (!brand || strcmp(brand->value, expected) || p->codec_id != codec ||
        fmt->nb_streams != 1 || v->nb_frames != 1)
      goto done;
  } else {
    if (p->codec_id != AV_CODEC_ID_HEVC && p->codec_id != AV_CODEC_ID_H264 &&
        p->codec_id != AV_CODEC_ID_AV1 && p->codec_id != AV_CODEC_ID_VP9)
      goto done;
    if (seek_preview(fmt, v, matroska) < 0)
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
      download_thumbnail(host, raw) < 0 || host->format != AV_PIX_FMT_NV12 ||
      av_frame_copy_props(host, raw) < 0)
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
      else if (tag == 'T' || tag == 'M' || tag == 'H' || tag == 'A')
        media_preview(fd, sock, tag);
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

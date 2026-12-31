#include <errno.h>
#include <fcntl.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <poll.h>
#include <signal.h>
#include <spng.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

// Keep ancillary data and the decoded image bounded independently of Nemo's
// file-size preference. Unsupported images go back to the stock thumbnailer.
static GdkPixbuf *thumbnail(FILE *file, int size) {
  spng_ctx *ctx = spng_ctx_new(0);
  if (!ctx)
    return NULL;
  g_autofree guint8 *pixels = NULL;
  struct spng_ihdr hdr;
  struct spng_exif exif;
  struct spng_iccp profile;
  struct spng_trns trns;
  GdkPixbuf *image = NULL, *result = NULL;
  if (spng_set_image_limits(ctx, 8192, 8192) ||
      spng_set_chunk_limits(ctx, 8 << 20, 8 << 20) ||
      spng_set_png_file(ctx, file) || spng_get_ihdr(ctx, &hdr) ||
      hdr.bit_depth > 8 || hdr.width * hdr.height > 24 * 1024 * 1024 ||
      spng_get_exif(ctx, &exif) != SPNG_ECHUNKAVAIL ||
      spng_get_iccp(ctx, &profile) != SPNG_ECHUNKAVAIL)
    goto done;

  int transparency = spng_get_trns(ctx, &trns);
  if (transparency && transparency != SPNG_ECHUNKAVAIL)
    goto done;
  gboolean alpha = !transparency ||
                   hdr.color_type == SPNG_COLOR_TYPE_TRUECOLOR_ALPHA ||
                   hdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE_ALPHA;
  int format = alpha ? SPNG_FMT_RGBA8 : SPNG_FMT_RGB8;
  size_t bytes;
  if (spng_decoded_image_size(ctx, format, &bytes))
    goto done;
  // libspng writes tightly packed rows, unlike GDK's aligned RGB allocation.
  pixels = g_try_malloc(bytes);
  if (!pixels ||
      spng_decode_image(ctx, pixels, bytes, format, SPNG_DECODE_TRNS) ||
      spng_decode_chunks(ctx) || spng_get_exif(ctx, &exif) != SPNG_ECHUNKAVAIL)
    goto done;
  int w = hdr.width, h = hdr.height;
  image = gdk_pixbuf_new_from_data(pixels, GDK_COLORSPACE_RGB, alpha, 8, w, h,
                                   w * (alpha ? 4 : 3), NULL, NULL);
  if (image)
    result = gdk_pixbuf_scale_simple(
        image, w >= h ? size : MAX(1, (w * size + h / 2) / h),
        h >= w ? size : MAX(1, (h * size + w / 2) / w), GDK_INTERP_BILINEAR);
done:
  g_clear_object(&image);
  spng_ctx_free(ctx);
  return result;
}

static void respond(int sock, int fd) {
  struct stat st;
  if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
      st.st_size > 128 * 1024 * 1024 ||
      (fcntl(fd, F_GETFL) & O_ACCMODE) != O_RDONLY)
    return;
  int copy = dup(fd);
  if (copy < 0)
    return;
  FILE *file = fdopen(copy, "rb");
  if (!file) {
    close(copy);
    return;
  }
  GdkPixbuf *pix = thumbnail(file, 256);
  fclose(file);
  if (!pix)
    return;
  int w = gdk_pixbuf_get_width(pix), h = gdk_pixbuf_get_height(pix);
  int channels = gdk_pixbuf_get_n_channels(pix);
  guint8 header[] = {w >> 8, w, h >> 8, h, channels};
  struct iovec rows[257] = {{header, sizeof header}};
  for (int y = 0; y < h; y++)
    rows[y + 1] = (struct iovec){gdk_pixbuf_get_pixels(pix) +
                                     y * gdk_pixbuf_get_rowstride(pix),
                                 w * channels};
  struct msghdr response = {.msg_iov = rows, .msg_iovlen = h + 1};
  // A partial stream reply is rejected by Nemo and retried via Cinnamon.
  sendmsg(sock, &response, MSG_NOSIGNAL);
  g_object_unref(pix);
}

static void handle(int sock) {
  struct ucred peer;
  socklen_t len = sizeof peer;
  if (getsockopt(sock, SOL_SOCKET, SO_PEERCRED, &peer, &len) ||
      peer.uid != getuid())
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
  if (recvmsg(sock, &msg, MSG_CMSG_CLOEXEC) != 1)
    return;
  struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
  if (!c || c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
    return;
  int *fds = (int *)CMSG_DATA(c);
  size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
  if (count == 1 && !(msg.msg_flags & MSG_CTRUNC) && tag == 'P')
    respond(sock, fds[0]);
  for (size_t i = 0; i < count; i++)
    close(fds[i]);
}

static int serve(void) {
  struct pollfd listener = {3, POLLIN, 0};
  while (poll(&listener, 1, 30000) > 0 && (listener.revents & POLLIN)) {
    int sock = accept4(3, NULL, NULL, SOCK_CLOEXEC);
    if (sock < 0) {
      if (errno == EAGAIN || errno == EINTR)
        continue;
      return 1;
    }
    alarm(5);
    handle(sock);
    close(sock);
    alarm(0);
  }
  return 0;
}

int main(int argc, char **argv) {
  // The RPG Maker helper is already sandboxed and cannot reach the user socket.
  if (argc == 4) {
    int size = atoi(argv[1]);
    if (size < 1 || size > 256)
      return 1;
    FILE *file = fopen(argv[2], "rb");
    if (!file)
      return 1;
    GdkPixbuf *pix = thumbnail(file, size);
    fclose(file);
    int ok = pix && gdk_pixbuf_save(pix, argv[3], "png", NULL, NULL);
    g_clear_object(&pix);
    return !ok;
  }
  if (argc != 1 || fcntl(3, F_SETFL, O_NONBLOCK) < 0)
    return 1;
  // Four processes match Nemo's request limit and isolate decoder failures.
  for (int i = 0; i < 4; i++) {
    pid_t child = fork();
    if (child == 0)
      return serve();
    if (child < 0)
      return 1;
  }
  int status;
  while (wait(&status) > 0) {
    if (!WIFEXITED(status) || WEXITSTATUS(status))
      return 1;
  }
  return 0;
}

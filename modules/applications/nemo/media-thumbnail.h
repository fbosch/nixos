#pragma once

#include <fcntl.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

// Called on a thumbnail thread. NULL delegates to the original Cinnamon
// factory.
static GdkPixbuf *media_thumbnail(const char *uri, const char *mime) {
  char tag;
  if (g_strcmp0(mime, "image/png") == 0)
    tag = 'P';
  else if (g_strcmp0(mime, "image/jpeg") == 0)
    tag = 'J';
  else if (g_strcmp0(mime, "image/heic") == 0 ||
           g_strcmp0(mime, "image/heif") == 0)
    tag = 'H';
  else if (g_strcmp0(mime, "image/avif") == 0)
    tag = 'A';
  else if (g_strcmp0(mime, "video/mp4") == 0)
    tag = 'T';
  else if (g_strcmp0(mime, "video/matroska") == 0 ||
           g_strcmp0(mime, "video/x-matroska") == 0 ||
           g_strcmp0(mime, "video/webm") == 0)
    tag = 'M';
  else
    return NULL;

  g_autofree char *path = g_filename_from_uri(uri, NULL, NULL);
  if (!path)
    return NULL;
  g_autofd int input =
      open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  struct stat st;
  if (input < 0 || fstat(input, &st) || !S_ISREG(st.st_mode))
    return NULL;

  struct sockaddr_un addr = {.sun_family = AF_UNIX};
  // A 256-square RGBA response exceeds the default Unix packet size.
  gboolean png = tag == 'P';
  const char *endpoint = png ? "nemo-png.sock" : "nemo-media.sock";
  g_autofree char *name =
      g_build_filename(g_get_user_runtime_dir(), endpoint, NULL);
  if (g_strlcpy(addr.sun_path, name, sizeof addr.sun_path) >=
      sizeof addr.sun_path)
    return NULL;
  int type = png ? SOCK_STREAM : SOCK_SEQPACKET;
  g_autofd int sock = socket(AF_UNIX, type | SOCK_CLOEXEC, 0);
  struct timeval timeout = {.tv_sec = 2};
  if (sock < 0 ||
      setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) ||
      setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout) ||
      connect(sock, (struct sockaddr *)&addr, sizeof addr))
    return NULL;

  struct iovec request = {&tag, 1};
  union {
    struct cmsghdr align;
    char bytes[CMSG_SPACE(sizeof(int))];
  } control = {0};
  struct msghdr msg = {.msg_iov = &request,
                       .msg_iovlen = 1,
                       .msg_control = control.bytes,
                       .msg_controllen = sizeof control.bytes};
  struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
  c->cmsg_level = SOL_SOCKET;
  c->cmsg_type = SCM_RIGHTS;
  c->cmsg_len = CMSG_LEN(sizeof input);
  memcpy(CMSG_DATA(c), &input, sizeof input);
  if (sendmsg(sock, &msg, MSG_NOSIGNAL) != 1)
    return NULL;

  // Never run an image decoder in Nemo on a response from the media sandbox.
  int header = png ? 5 : 4;
  const gsize limit = header + 256 * 256 * (png ? 4 : 3);
  g_autofree guint8 *reply = g_malloc(limit);
  ssize_t n = recv(sock, reply, limit, png ? MSG_WAITALL : MSG_TRUNC);
  if (n < header || n > (ssize_t)limit)
    return NULL;
  int w = reply[0] * 256 + reply[1], h = reply[2] * 256 + reply[3];
  int channels = png ? reply[4] : 3;
  if (!w || !h || w > 256 || h > 256 || (channels != 3 && channels != 4) ||
      n != header + w * h * channels)
    return NULL;
  GdkPixbuf *pixbuf =
      gdk_pixbuf_new(GDK_COLORSPACE_RGB, channels == 4, 8, w, h);
  if (pixbuf) {
    for (int y = 0; y < h; y++)
      memcpy(gdk_pixbuf_get_pixels(pixbuf) +
                 y * gdk_pixbuf_get_rowstride(pixbuf),
             reply + header + y * w * channels, w * channels);
  }
  return pixbuf;
}

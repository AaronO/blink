#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

static void die(const char *msg) {
  fprintf(stderr, "%s: %s\n", msg, strerror(errno));
  _exit(1);
}

int main(void) {
  int fd;
  int out;
  int wd;
  int rc;
  int saw_create = 0;
  char buf[4096];
  char *p;
  char *end;
  struct pollfd pfd;
  const char *dir = "/watched";
  const char *file = "/watched/created.txt";

  if (mkdir(dir, 0700) && errno != EEXIST) die("mkdir");

  fd = inotify_init1(IN_CLOEXEC);
  if (fd < 0) die("inotify_init1");
  wd = inotify_add_watch(fd, dir, IN_CREATE | IN_MODIFY | IN_CLOSE_WRITE |
                                  IN_DELETE | IN_ATTRIB);
  if (wd < 0) die("inotify_add_watch");

  out = open(file, O_CREAT | O_WRONLY | O_TRUNC, 0600);
  if (out < 0) die("open watched file");
  if (write(out, "x", 1) != 1) die("write watched file");
  if (close(out)) die("close watched file");

  pfd.fd = fd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  rc = poll(&pfd, 1, 1000);
  if (rc != 1) {
    fprintf(stderr, "poll returned %d revents=%#x errno=%d\n", rc,
            pfd.revents, errno);
    return 1;
  }

  rc = read(fd, buf, sizeof(buf));
  if (rc < 0) die("read");
  p = buf;
  end = buf + rc;
  while (p + sizeof(struct inotify_event) <= end) {
    struct inotify_event *ev = (struct inotify_event *)p;
    if (ev->wd == wd && (ev->mask & IN_CREATE) && ev->len &&
        !strcmp(ev->name, "created.txt")) {
      saw_create = 1;
    }
    p += sizeof(struct inotify_event) + ev->len;
  }
  if (!saw_create) {
    fprintf(stderr, "missing IN_CREATE event, read %d bytes\n", rc);
    return 1;
  }

  printf("inotify ok wd=%d\n", wd);
  return 0;
}

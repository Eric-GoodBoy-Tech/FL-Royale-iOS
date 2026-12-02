/*
 * shim_epoll.c -- epoll_* and eventfd on top of Darwin kqueue/pipe.
 *
 * REAL implementations: a level-triggered epoll is emulated with a kqueue per
 * epoll instance (kqueue without EV_CLEAR is level-triggered, exactly the
 * epoll LT contract; EV_CLEAR gives EPOLLET, EV_ONESHOT gives EPOLLONESHOT).
 * eventfd is a pipe; the divergence (counter accumulation) is documented in
 * README.md and in the comment at eventfd().
 */
#include "shim_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <sys/event.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

/* ---- android/linux uapi values ------------------------------------------- */
#define SHIM_EPOLLIN      0x001
#define SHIM_EPOLLPRI     0x002
#define SHIM_EPOLLOUT     0x004
#define SHIM_EPOLLERR     0x008
#define SHIM_EPOLLHUP     0x010
#define SHIM_EPOLLRDNORM  0x040
#define SHIM_EPOLLRDBAND  0x080
#define SHIM_EPOLLWRNORM  0x100
#define SHIM_EPOLLWRBAND  0x200
#define SHIM_EPOLLMSG     0x400
#define SHIM_EPOLLRDHUP   0x2000
#define SHIM_EPOLLEXCLUSIVE (1u << 28)
#define SHIM_EPOLLWAKEUP   (1u << 29)
#define SHIM_EPOLLONESHOT  (1u << 30)
#define SHIM_EPOLLET       (1u << 31)

#define SHIM_EPOLL_CTL_ADD 1
#define SHIM_EPOLL_CTL_DEL 2
#define SHIM_EPOLL_CTL_MOD 3

#define SHIM_EPOLL_CLOEXEC 0x80000

/* bionic declares this struct __attribute__((packed)): size 12, data at
 * offset 4 and therefore UNALIGNED.  Matching the layout matters because the
 * engine's compiled code indexes it with stride 12. */
struct shim_epoll_event {
    uint32_t events;
    uint64_t data;
} __attribute__((packed));

#define EFD_SEMAPHORE 0x400
#define EFD_NONBLOCK  0x800
#define EFD_CLOEXEC   0x80000

/* ---- instance table ------------------------------------------------------- */
#define SHIM_EPOLL_MAX_INSTANCES 32
#define SHIM_EPOLL_MAX_WATCH 256

typedef struct {
    int fd;
    uint32_t events;
    uint64_t data;
    uint32_t registered;    /* bit0 = EVFILT_READ armed, bit1 = EVFILT_WRITE armed */
} ShimWatch;

typedef struct {
    int used;
    int kq;
    int nw;
    ShimWatch w[SHIM_EPOLL_MAX_WATCH];
} ShimEpoll;

static ShimEpoll g_eps[SHIM_EPOLL_MAX_INSTANCES];
static pthread_mutex_t g_eps_lock = PTHREAD_MUTEX_INITIALIZER;

static ShimEpoll *find_epoll(int kq) {
    int i;
    for (i = 0; i < SHIM_EPOLL_MAX_INSTANCES; i++)
        if (g_eps[i].used && g_eps[i].kq == kq) return &g_eps[i];
    return NULL;
}

static ShimWatch *find_watch(ShimEpoll *e, int fd) {
    int i;
    for (i = 0; i < e->nw; i++)
        if (e->w[i].fd == fd) return &e->w[i];
    return NULL;
}

static int arm(ShimEpoll *e, ShimWatch *w, int fd) {
    struct kevent kev[2];
    int n = 0;
    uint16_t base = EV_ADD;
    int want_read = (w->events & (SHIM_EPOLLIN | SHIM_EPOLLRDNORM | SHIM_EPOLLRDBAND |
                                  SHIM_EPOLLPRI | SHIM_EPOLLRDHUP)) != 0;
    int want_write = (w->events & (SHIM_EPOLLOUT | SHIM_EPOLLWRNORM |
                                   SHIM_EPOLLWRBAND)) != 0;

    if (w->events & SHIM_EPOLLET) base |= EV_CLEAR;
    if (w->events & SHIM_EPOLLONESHOT) base |= EV_ONESHOT;

    if (want_read) {
        EV_SET(&kev[n], (uintptr_t)fd, EVFILT_READ, base, 0, 0, (void *)(uintptr_t)w->data);
        n++;
    } else if (w->registered & 1) {
        EV_SET(&kev[n], (uintptr_t)fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
        n++;
    }
    if (want_write) {
        EV_SET(&kev[n], (uintptr_t)fd, EVFILT_WRITE, base, 0, 0, (void *)(uintptr_t)w->data);
        n++;
    } else if (w->registered & 2) {
        EV_SET(&kev[n], (uintptr_t)fd, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
        n++;
    }

    if (n > 0 && kevent(e->kq, kev, n, NULL, 0, NULL) != 0) {
        /* EV_DELETE of a filter that is not armed is harmless */
        if (errno == ENOENT && !(want_read || want_write)) return 0;
        if (errno == EBADF) return -1;
        return -1;
    }
    w->registered = (uint32_t)((want_read ? 1 : 0) | (want_write ? 2 : 0));
    return 0;
}

SHIM_EXPORT int epoll_create(int size) {
    int kq;
    int i;
    if (size <= 0) { errno = EINVAL; return -1; }
    kq = kqueue();
    if (kq < 0) return -1;
    pthread_mutex_lock(&g_eps_lock);
    for (i = 0; i < SHIM_EPOLL_MAX_INSTANCES; i++) {
        if (!g_eps[i].used) {
            memset(&g_eps[i], 0, sizeof(g_eps[i]));
            g_eps[i].used = 1;
            g_eps[i].kq = kq;
            pthread_mutex_unlock(&g_eps_lock);
            return kq;
        }
    }
    pthread_mutex_unlock(&g_eps_lock);
    close(kq);
    errno = ENOMEM;
    return -1;
}

SHIM_EXPORT int epoll_create1(int flags) {
    int kq = epoll_create(1);
    if (kq < 0) return -1;
    if (flags & ~SHIM_EPOLL_CLOEXEC) { close(kq); errno = EINVAL; return -1; }
    if (flags & SHIM_EPOLL_CLOEXEC) fcntl(kq, F_SETFD, FD_CLOEXEC);
    return kq;
}

SHIM_EXPORT int epoll_ctl(int epfd, int op, int fd,
                          struct shim_epoll_event *event) {
    ShimEpoll *e;
    ShimWatch *w;
    int rc = 0;

    if (fd < 0) { errno = EBADF; return -1; }
    pthread_mutex_lock(&g_eps_lock);
    e = find_epoll(epfd);
    if (!e) { pthread_mutex_unlock(&g_eps_lock); errno = EBADF; return -1; }

    switch (op) {
    case SHIM_EPOLL_CTL_ADD:
        if (!event) { rc = -1; errno = EFAULT; break; }
        if (find_watch(e, fd)) { rc = -1; errno = EEXIST; break; }
        if (e->nw >= SHIM_EPOLL_MAX_WATCH) { rc = -1; errno = ENOSPC; break; }
        w = &e->w[e->nw];
        w->fd = fd;
        w->events = event->events;
        w->data = event->data;
        w->registered = 0;
        if (arm(e, w, fd) != 0) { rc = -1; break; }
        e->nw++;
        break;

    case SHIM_EPOLL_CTL_MOD:
        if (!event) { rc = -1; errno = EFAULT; break; }
        w = find_watch(e, fd);
        if (!w) { rc = -1; errno = ENOENT; break; }
        w->events = event->events;
        w->data = event->data;
        if (arm(e, w, fd) != 0) rc = -1;
        break;

    case SHIM_EPOLL_CTL_DEL: {
        int i;
        w = find_watch(e, fd);
        if (!w) { rc = -1; errno = ENOENT; break; }
        w->events = 0;
        if (w->registered && arm(e, w, fd) != 0) { rc = -1; break; }
        i = (int)(w - e->w);
        memmove(&e->w[i], &e->w[i + 1], (size_t)(e->nw - i - 1) * sizeof(ShimWatch));
        e->nw--;
        break;
    }

    default:
        rc = -1;
        errno = EINVAL;
        break;
    }

    pthread_mutex_unlock(&g_eps_lock);
    return rc;
}

SHIM_EXPORT int epoll_wait(int epfd, struct shim_epoll_event *events,
                           int maxevents, int timeout) {
    ShimEpoll *e;
    struct kevent kev[64];
    struct timespec ts, *tsp = NULL;
    int n, i, cap;

    if (!events || maxevents <= 0) { errno = EINVAL; return -1; }

    pthread_mutex_lock(&g_eps_lock);
    e = find_epoll(epfd);
    pthread_mutex_unlock(&g_eps_lock);
    if (!e) { errno = EBADF; return -1; }

    cap = maxevents > 64 ? 64 : maxevents;
    if (timeout >= 0) {
        ts.tv_sec = timeout / 1000;
        ts.tv_nsec = (long)(timeout % 1000) * 1000000L;
        tsp = &ts;
    }

    n = kevent(e->kq, NULL, 0, kev, cap, tsp);
    if (n < 0) return -1;

    for (i = 0; i < n; i++) {
        uint32_t ev = 0;
        if (kev[i].filter == EVFILT_READ) ev |= SHIM_EPOLLIN;
        if (kev[i].filter == EVFILT_WRITE) ev |= SHIM_EPOLLOUT;
        if (kev[i].flags & EV_ERROR) ev |= SHIM_EPOLLERR;
        if (kev[i].flags & EV_EOF) {
            ev |= SHIM_EPOLLHUP;
            if (kev[i].fflags) ev |= SHIM_EPOLLERR;
        }
        events[i].events = ev;
        events[i].data = (uint64_t)(uintptr_t)kev[i].udata;
    }
    return n;
}

/* ---- eventfd -------------------------------------------------------------- */

/* Backed by a FIFO opened O_RDWR and unlinked immediately.
 *
 * Why a FIFO and not a pipe: eventfd hands out ONE fd that is both readable and
 * writable, and a write must be visible to a later read on the *same* fd.  A
 * pipe cannot do that (its two ends are different fds; writing to the read end
 * is EBADF).  open(fifo, O_RDWR) can: data written by the fd lands in the FIFO
 * buffer and is read back by the same fd, the fd is pollable by kqueue/select,
 * read blocks while empty, and O_NONBLOCK gives EAGAIN.  Verified on macOS 26
 *
 * Faithful: one pollable read/write fd, blocking and EFD_NONBLOCK reads,
 * wakeup-on-write, EFD_CLOEXEC, 8-byte little-endian values, EAGAIN on a full
 * buffer (our "counter overflow").
 * Downgraded (documented in README.md): the kernel eventfd *accumulates* the
 * counter and read() returns the sum; here every write() is one record and
 * every read() consumes one record, because the application calls plain
 * read()/write() on the fd and the shim never sees those calls.  EFD_SEMAPHORE
 * therefore behaves like the default mode.  fstat() reports S_IFIFO rather than
 * an anonymous inode.  A caller that uses eventfd as a wakeup channel (the
 * usual pattern) is unaffected. */

static unsigned g_efd_seq;
static pthread_mutex_t g_efd_seq_lock = PTHREAD_MUTEX_INITIALIZER;

static int make_eventfd_fd(void) {
    const char *dirs[2];
    char path[PATH_MAX];
    int i, attempt;

    dirs[0] = getenv("TMPDIR");
    dirs[1] = "/tmp";
    for (i = 0; i < 2; i++) {
        if (!dirs[i] || !dirs[i][0]) continue;
        for (attempt = 0; attempt < 8; attempt++) {
            unsigned seq;
            int fd, saved;
            pthread_mutex_lock(&g_efd_seq_lock);
            seq = ++g_efd_seq;
            pthread_mutex_unlock(&g_efd_seq_lock);
            snprintf(path, sizeof(path), "%s/bionic_shim_eventfd.%d.%u", dirs[i], (int)getpid(), seq);
            if (mkfifo(path, 0600) != 0) continue;
            fd = open(path, O_RDWR);
            saved = errno;
            unlink(path);                       /* the fd stays valid */
            if (fd >= 0) return fd;
            errno = saved;
        }
    }
    errno = EMFILE;
    return -1;
}

SHIM_EXPORT int eventfd(unsigned int initval, int flags) {
    int fd;
    uint64_t v = (uint64_t)initval;

    if (flags & ~(EFD_SEMAPHORE | EFD_NONBLOCK | EFD_CLOEXEC)) { errno = EINVAL; return -1; }
    fd = make_eventfd_fd();
    if (fd < 0) return -1;
    if (flags & EFD_NONBLOCK) fcntl(fd, F_SETFL, O_NONBLOCK);
    if (flags & EFD_CLOEXEC) fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (v != 0) {
        if (write(fd, &v, sizeof(v)) != (ssize_t)sizeof(v)) {
            int saved = errno;
            close(fd);
            errno = saved;
            return -1;
        }
    }
    return fd;
}

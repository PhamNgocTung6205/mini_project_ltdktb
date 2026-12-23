// SPDX-License-Identifier: GPL-2.0
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define DEV0 "/dev/sbpipe0"
#define DEV1 "/dev/sbpipe1"
#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "FAIL line %d: %s (errno=%d %s)\n", \
            __LINE__, #expr, errno, strerror(errno)); exit(1); } } while (0)
#define ERROR_IS(call, code) do { errno = 0; CHECK((call) == -1 && errno == (code)); } while (0)

static unsigned char data[4097], out[4097];

static int device(const char *name, int flags)
{
    int fd = open(name, flags);
    CHECK(fd >= 0);
    return fd;
}

static void put(int fd, const void *src, size_t n)
{
    CHECK(write(fd, src, n) == (ssize_t)n);
}

static void take(int fd, const void *src, size_t n)
{
    CHECK(read(fd, out, n) == (ssize_t)n);
    CHECK(!memcmp(out, src, n));
}

static void check_capacity(int cap)
{
    int fd = device(DEV0, O_RDWR | O_NONBLOCK);
    CHECK(cap == 4096 || cap == 128);
    CHECK(write(fd, data, cap + 1) == cap);
    ERROR_IS(write(fd, data, 1), EAGAIN);
    take(fd, data, cap);
    printf("capacity=%d verified by fill, EAGAIN and drain\n", cap);
    CHECK(!close(fd));
}

enum operation { READ, WRITE, POLL_READ, POLL_WRITE };
struct job {
    int fd, error;
    enum operation op;
    size_t n;
    unsigned char buf[64];
    ssize_t result;
    pthread_t thread;
    atomic_int tid, done;
};

static void *worker(void *arg)
{
    struct job *j = arg;
    struct pollfd p = { .fd = j->fd, .events = j->op == POLL_READ ? POLLIN : POLLOUT };

    atomic_store(&j->tid, gettid());
    if (j->op == READ)
        j->result = read(j->fd, j->buf, j->n);
    else if (j->op == WRITE)
        j->result = write(j->fd, j->buf, j->n);
    else {
        j->result = poll(&p, 1, 5000);
        if (j->result == 1)
            j->result = p.revents;
    }
    j->error = errno;
    atomic_store(&j->done, 1);
    return NULL;
}

/* Confirm interruptible sleep, instead of assuming a thread ran after usleep. */
static void sleeping(struct job *j)
{
    for (int retry = 0; retry < 300; retry++) {
        int tid = atomic_load(&j->tid);
        CHECK(!atomic_load(&j->done));
        if (tid) {
            char path[80], line[256];
            snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
            FILE *file = fopen(path, "r");
            CHECK(file && fgets(line, sizeof(line), file));
            fclose(file);
            char *end = strrchr(line, ')');
            if (end && end[2] == 'S') {
                usleep(50000);
                CHECK(!atomic_load(&j->done));
                return;
            }
        }
        usleep(10000);
    }
    fprintf(stderr, "FAIL worker did not enter interruptible sleep\n");
    exit(1);
}

static void start(struct job *j, int fd, enum operation op, size_t n)
{
    j->fd = fd;
    j->op = op;
    j->n = n;
    memset(j->buf, 'W', sizeof(j->buf));
    atomic_init(&j->tid, 0);
    atomic_init(&j->done, 0);
    CHECK(!pthread_create(&j->thread, NULL, worker, j));
    sleeping(j);
}

static void finish(struct job *j, ssize_t expected)
{
    CHECK(!pthread_join(j->thread, NULL));
    CHECK(j->result == expected);
}

static void check_eof(void)
{
    struct job j;
    int r = device(DEV0, O_RDONLY);
    int a = device(DEV0, O_WRONLY);
    int b = device(DEV0, O_RDWR);

    start(&j, r, READ, 1);
    CHECK(!close(a));
    sleeping(&j);
    CHECK(!close(b));
    finish(&j, 0);
    a = device(DEV0, O_WRONLY);
    put(a, "end", 3);
    CHECK(!close(a));
    take(r, "end", 3);
    CHECK(!fcntl(r, F_SETFL, O_NONBLOCK));
    CHECK(read(r, out, 1) == 0);
    CHECK(!close(r));
    puts("reader slept until last writer closed, drained bytes before EOF");
}

/* Two processes share the device, not a file description. A pipe is the gate. */
static int atomic_pair(void)
{
    int gate[2], ready[2], status;
    pid_t child[2];
    int r = device(DEV0, O_RDONLY | O_NONBLOCK);
    CHECK(!pipe(gate) && !pipe(ready));
    for (int i = 0; i < 2; i++) {
        child[i] = fork();
        CHECK(child[i] >= 0);
        if (!child[i]) {
            unsigned char block[64], token;
            int w = device(DEV0, O_WRONLY);
            close(gate[1]);
            close(ready[0]);
            memset(block, 'A' + i, sizeof(block));
            put(ready[1], "R", 1);
            CHECK(read(gate[0], &token, 1) == 1);
            put(w, block, sizeof(block));
            CHECK(!close(w));
            _exit(0);
        }
    }
    close(gate[0]);
    close(ready[1]);
    take(ready[0], "R", 1);
    take(ready[0], "R", 1);
    put(gate[1], "GG", 2);
    for (int i = 0; i < 2; i++) {
        CHECK(waitpid(child[i], &status, 0) == child[i]);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    CHECK(read(r, out, 128) == 128);
    CHECK(!close(r));
    close(gate[1]);
    close(ready[0]);
    printf("TC12 wrote A*64 + B*64, read blocks begin 0x%02x 0x%02x\n", out[0], out[64]);
    unsigned char a[64], b[64];
    memset(a, 'A', sizeof(a));
    memset(b, 'B', sizeof(b));
    if ((!memcmp(out, a, 64) && !memcmp(out + 64, b, 64)) ||
        (!memcmp(out, b, 64) && !memcmp(out + 64, a, 64)))
        return 0;
    puts("TC12 FAIL: duplicate, missing or mixed block");
    return 12; /* Only this observed data mismatch proves the mutation. */
}

static void handle_signal(int sig)
{
    (void)sig;
}

static void signal_test(int fd, int writing)
{
    struct sigaction sa = { .sa_handler = handle_signal };
    struct job j;
    sigemptyset(&sa.sa_mask);
    CHECK(!sigaction(SIGUSR1, &sa, NULL));
    if (writing)
        put(fd, data, 128);
    start(&j, fd, writing ? WRITE : READ, 1);
    CHECK(!pthread_kill(j.thread, SIGUSR1));
    finish(&j, -1);
    CHECK(j.error == EINTR);
    if (writing)
        take(fd, data, 128);
    else {
        put(fd, "S", 1);
        take(fd, "S", 1);
    }
    printf("SIGUSR1: %s=-1 errno=EINTR\n", writing ? "write" : "read");
}

static void fault_test(int fd)
{
    long page = sysconf(_SC_PAGESIZE);
    CHECK(page > 0);
    char *mem = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(mem != MAP_FAILED && !mprotect(mem + page, page, PROT_NONE));
    put(fd, data, 120);
    take(fd, data, 120);
    put(fd, data, 32);  /* head=120: first eight bytes fit before wrap. */
    for (int valid = 0; valid <= 8; valid += 8) {
        char *bad = mem + page - valid;
        ERROR_IS(read(fd, bad, 32), EFAULT);
        ERROR_IS(write(fd, bad, 32), EFAULT);
    }
    put(fd, data + 32, 96);
    take(fd, data, 128);
    CHECK(!munmap(mem, 2 * page));
    puts("EFAULT: PROT_NONE and 8/32 accessible bytes, FIFO unchanged");
}

static void mask(int fd, int expected)
{
    struct pollfd p = { .fd = fd, .events = POLLIN | POLLOUT };
    CHECK(poll(&p, 1, 0) == 1 && p.revents == expected);
}

static void poll_test(int fd)
{
    struct job j;
    mask(fd, POLLOUT);
    start(&j, fd, POLL_READ, 0);
    put(fd, data, 1);
    finish(&j, POLLIN);
    mask(fd, POLLIN | POLLOUT);
    put(fd, data + 1, 127);
    mask(fd, POLLIN);
    start(&j, fd, POLL_WRITE, 0);
    take(fd, data, 1);
    finish(&j, POLLOUT);
    mask(fd, POLLIN | POLLOUT);
    take(fd, data + 1, 127);
    mask(fd, POLLOUT);
    puts("poll: OUT -> IN|OUT -> IN -> IN|OUT -> OUT, both wakeups");
}

int main(int argc, char **argv)
{
    struct job j;
    int fd, other;
    CHECK(argc == 2 || argc == 3);
    int tc = atoi(argv[1]);
    for (size_t i = 0; i < sizeof(data); i++)
        data[i] = (unsigned char)(i * 37 + 11);

    if (tc == 2 && argc == 3) {
        check_capacity(atoi(argv[2]));
        return 0;
    }
    if (tc == 9) {
        check_eof();
        return 0;
    }
    if (tc == 12)
        return atomic_pair();

    fd = device(DEV0, O_RDWR | ((tc == 14 || tc == 15) ? O_NONBLOCK : 0));
    switch (tc) {
    case 3:
        CHECK(read(fd, out, 0) == 0);
        put(fd, "", 0);
        put(fd, "ABC\0xyz", 7);
        take(fd, "ABC\0xyz", 7);
        break;
    case 4:
        put(fd, "ABC", 3);
        put(fd, "DEF", 3);
        take(fd, "AB", 2);
        CHECK(read(fd, out, 10) == 4 && !memcmp(out, "CDEF", 4));
        break;
    case 5:
        put(fd, data, 100);
        take(fd, data, 80);
        put(fd, data + 100, 70);
        take(fd, data + 80, 90);
        break;
    case 6:
        other = device(DEV1, O_RDONLY | O_NONBLOCK);
        CHECK(read(other, out, 1) == 0);
        close(other);
        start(&j, fd, READ, 1);
        other = device(DEV1, O_RDWR);
        put(other, data, 128);
        sleeping(&j);
        put(fd, "0", 1);
        finish(&j, 1);
        CHECK(j.buf[0] == '0');
        take(other, data, 128);
        CHECK(!close(other));
        break;
    case 7:
        ERROR_IS(lseek(fd, 0, SEEK_SET), ESPIPE);
        break;
    case 8:
        start(&j, fd, READ, 5);
        put(fd, "HELLO", 5);
        finish(&j, 5);
        CHECK(!memcmp(j.buf, "HELLO", 5));
        break;
    case 10:
        put(fd, data, 128);
        start(&j, fd, WRITE, 1);
        take(fd, data, 1);
        finish(&j, 1);
        take(fd, data + 1, 127);
        take(fd, "W", 1);
        break;
    case 11:
        put(fd, data, 125);
        CHECK(write(fd, data + 125, 65) == 3);
        take(fd, data, 128);
        break;
    case 13:
        put(fd, data, 100);
        start(&j, fd, WRITE, 64);
        mask(fd, POLLIN | POLLOUT);
        take(fd, data, 20);
        sleeping(&j);
        mask(fd, POLLIN | POLLOUT);
        take(fd, data + 20, 16);
        finish(&j, 64);
        take(fd, data + 36, 64);
        take(fd, j.buf, 64);
        puts("free=28,48: asleep, free=64: write=64");
        break;
    case 14:
        ERROR_IS(read(fd, out, 1), EAGAIN);
        break;
    case 15:
        put(fd, data, 100);
        ERROR_IS(write(fd, data, 64), EAGAIN);
        put(fd, data + 100, 28);
        ERROR_IS(write(fd, data, 1), EAGAIN);
        ERROR_IS(write(fd, data, 65), EAGAIN);
        take(fd, data, 128);
        break;
    case 16: case 17:
        signal_test(fd, tc == 17);
        break;
    case 18:
        fault_test(fd);
        break;
    case 19:
        poll_test(fd);
        break;
    default:
        return 2;
    }
    CHECK(!close(fd));
    fd = device(DEV0, O_RDONLY | O_NONBLOCK);
    CHECK(read(fd, out, 1) == 0);
    CHECK(!close(fd));
    return 0;
}

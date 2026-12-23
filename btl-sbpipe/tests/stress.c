// SPDX-License-Identifier: GPL-2.0
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { N = 4, SECONDS = 60 };
struct record {
    uint32_t magic, writer;
    uint64_t seq;
    unsigned char payload[40];
    uint64_t checksum;
};
_Static_assert(sizeof(struct record) == 64, "record must be an atomic write");

struct stream {
    int fd;
    uint64_t sent;
    unsigned char *seen;
    size_t bytes;
    uint64_t unique, duplicates;
};
static struct stream streams[N];
static pthread_barrier_t ready;
static pthread_mutex_t guard = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool stop;
static uint64_t received[N], corrupt;
static int readers[N];

static void fatal(const char *what)
{
    perror(what);
    exit(1);
}

static void check_thread(int rc)
{
    if (rc) {
        errno = rc;
        fatal("pthread");
    }
}

static void wait_start(void)
{
    int rc = pthread_barrier_wait(&ready);
    if (rc != PTHREAD_BARRIER_SERIAL_THREAD)
        check_thread(rc);
}

static struct record make_record(unsigned int id, uint64_t seq)
{
    struct record r = { .magic = 0x53425050, .writer = id, .seq = seq };
    uint64_t sum = seq ^ ((uint64_t)id << 32) ^ r.magic;

    for (size_t i = 0; i < sizeof(r.payload); i++) {
        r.payload[i] = (seq >> (8 * (i % 8))) + 37 * i + 53 * id;
        sum = sum * 131 + r.payload[i];
    }
    r.checksum = sum;
    return r;
}

static void *produce(void *arg)
{
    unsigned int id = *(unsigned int *)arg;
    struct stream *s = &streams[id];

    wait_start();
    while (!atomic_load(&stop)) {
        struct record r = make_record(id, s->sent);
        ssize_t n = write(s->fd, &r, sizeof(r));
        if (n < 0)
            fatal("write");
        if (n != sizeof(r)) {
            fprintf(stderr, "short write: %zd/64\n", n);
            exit(1);
        }
        s->sent++;
    }
    if (close(s->fd))
        fatal("close writer");
    return NULL;
}

/* Readers may validate out of order. Only the bitmap is shared among them. */
static void mark(const struct record *r)
{
    struct stream *s = &streams[r->writer];
    size_t byte = r->seq / 8;
    unsigned char bit = 1u << (r->seq % 8);

    if (byte >= s->bytes) {
        size_t size = s->bytes ? 2 * s->bytes : 4096;
        while (byte >= size)
            size *= 2;
        unsigned char *map = realloc(s->seen, size);
        if (!map)
            fatal("bitmap");
        memset(map + s->bytes, 0, size - s->bytes);
        s->seen = map;
        s->bytes = size;
    }
    if (s->seen[byte] & bit) {
        s->duplicates++;
    } else {
        s->seen[byte] |= bit;
        s->unique++;
    }
}

static void *consume(void *arg)
{
    unsigned int id = *(unsigned int *)arg;
    struct record r;

    wait_start();
    for (;;) {
        ssize_t n = read(readers[id], &r, sizeof(r));
        if (n < 0)
            fatal("read");
        if (!n)
            break;
        received[id]++;
        int valid = n == sizeof(r) && r.writer < N && r.seq < (1ULL << 32);
        if (valid) {
            struct record expected = make_record(r.writer, r.seq);
            valid = !memcmp(&r, &expected, sizeof(r));
        }
        check_thread(pthread_mutex_lock(&guard));
        if (valid)
            mark(&r);
        else
            corrupt++;
        check_thread(pthread_mutex_unlock(&guard));
    }
    if (close(readers[id]))
        fatal("close reader");
    return NULL;
}

int main(int argc, char **argv)
{
    const char *path = argc == 2 ? argv[1] : "/dev/sbpipe0";
    pthread_t wr[N], rd[N];
    unsigned int ids[N];
    struct timespec start, end, deadline;
    uint64_t sent = 0, got = 0, missing = 0, duplicates = 0, extra = 0;
    int idle = 0, rc;

    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("TC20 device=%s writers=%d readers=%d record=64 duration>=%ds\n",
           path, N, N, SECONDS);
    check_thread(pthread_barrier_init(&ready, NULL, 2 * N + 1));
    for (unsigned int i = 0; i < N; i++) {
        ids[i] = i;
        streams[i].fd = open(path, O_WRONLY);
        readers[i] = open(path, O_RDONLY);
        if (streams[i].fd < 0 || readers[i] < 0)
            fatal("open");
    }
    for (int i = 0; i < N; i++) {
        check_thread(pthread_create(&wr[i], NULL, produce, &ids[i]));
        check_thread(pthread_create(&rd[i], NULL, consume, &ids[i]));
    }
    wait_start();
    if (clock_gettime(CLOCK_MONOTONIC, &start))
        fatal("clock_gettime");
    deadline = start;
    deadline.tv_sec += SECONDS;
    do {
        rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, NULL);
    } while (rc == EINTR);
    if (rc) {
        errno = rc;
        fatal("clock_nanosleep");
    }
    atomic_store(&stop, 1);
    if (clock_gettime(CLOCK_MONOTONIC, &end))
        fatal("clock_gettime");
    for (int i = 0; i < N; i++) {
        check_thread(pthread_join(wr[i], NULL));
        check_thread(pthread_join(rd[i], NULL));
    }
    check_thread(pthread_barrier_destroy(&ready));
    for (int i = 0; i < N; i++) {
        struct stream *s = &streams[i];
        uint64_t found = 0;
        for (uint64_t seq = 0; seq < s->sent; seq++)
            if (seq / 8 < s->bytes && (s->seen[seq / 8] & (1u << (seq % 8))))
                found++;
        printf("writer[%d]=%" PRIu64 " verified=%" PRIu64 " reader[%d]=%" PRIu64 "\n",
               i, s->sent, found, i, received[i]);
        idle += !s->sent + !received[i];
        sent += s->sent;
        got += received[i];
        missing += s->sent - found;
        extra += s->unique - found;
        duplicates += s->duplicates;
        free(s->seen);
    }
    double elapsed = end.tv_sec - start.tv_sec + (end.tv_nsec - start.tv_nsec) / 1e9;
    printf("elapsed=%.3fs written=%" PRIu64 " read=%" PRIu64 " idle=%d\n",
           elapsed, sent, got, idle);
    printf("missing=%" PRIu64 " duplicate=%" PRIu64 " corrupt=%" PRIu64
           " unexpected=%" PRIu64 "\n", missing, duplicates, corrupt, extra);
    return elapsed < SECONDS || sent != got || idle || missing || duplicates || corrupt || extra;
}

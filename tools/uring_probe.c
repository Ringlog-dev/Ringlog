/* CI probe: does one real io_uring read work on this machine?
 * Writes a small file, reads it back through a ring, and compares the bytes.
 * Not part of Ringlog itself; .github/workflows/ci.yml compiles and runs it. */
#include <liburing.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    static const char want[] = "hello from io_uring\n";
    const size_t len = sizeof want - 1;

    char path[] = "/tmp/uring_probe_XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) { perror("mkstemp"); return 1; }
    unlink(path);
    if (write(fd, want, len) != (ssize_t)len) { perror("write"); close(fd); return 1; }

    struct io_uring ring;
    int r = io_uring_queue_init(8, &ring, 0);
    if (r < 0) {
        fprintf(stderr, "io_uring_queue_init failed: %s\n", strerror(-r));
        close(fd);
        return 1;
    }

    char buf[64] = {0};
    struct io_uring_sqe *sqe = io_uring_get_sqe(&ring);
    if (!sqe) {
        fprintf(stderr, "no submission slot\n");
        io_uring_queue_exit(&ring);
        close(fd);
        return 1;
    }
    io_uring_prep_read(sqe, fd, buf, (unsigned)len, 0);

    r = io_uring_submit(&ring);
    if (r < 0) {
        fprintf(stderr, "io_uring_submit failed: %s\n", strerror(-r));
        io_uring_queue_exit(&ring);
        close(fd);
        return 1;
    }

    struct io_uring_cqe *cqe;
    r = io_uring_wait_cqe(&ring, &cqe);
    if (r < 0) {
        fprintf(stderr, "io_uring_wait_cqe failed: %s\n", strerror(-r));
        io_uring_queue_exit(&ring);
        close(fd);
        return 1;
    }
    int n = cqe->res;
    io_uring_cqe_seen(&ring, cqe);

    io_uring_queue_exit(&ring);
    close(fd);

    if (n < 0) {
        fprintf(stderr, "io_uring read failed: %s\n", strerror(-n));
        return 1;
    }
    if ((size_t)n != len || memcmp(buf, want, len) != 0) {
        fprintf(stderr, "io_uring read returned %d bytes, expected %zu, or wrong content\n", n, len);
        return 1;
    }
    printf("io_uring read ok: %d bytes\n", n);
    return 0;
}

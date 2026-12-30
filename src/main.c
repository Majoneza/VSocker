#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <poll.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <linux/vm_sockets.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/eventfd.h>
#include <err.h>
#include <errno.h>
#include <signal.h>
#include <liburing.h>

#define BUFFER_SIZE 8192
#define QUEUE_DEPTH 5

static int check_io_uring_splice_supported(struct io_uring *ring)
{
    struct io_uring_probe *probe;
    int ret;

    probe = io_uring_get_probe_ring(ring);
    if (probe == NULL)
    {
        return 0;
    }

    ret = io_uring_opcode_supported(probe, IORING_OP_SPLICE);

    io_uring_free_probe(probe);

    return ret;
}

#ifdef VSOCKER_HOST
static int create_host_socket(unsigned port)
{
    int sock;
    int ret;
    struct sockaddr_vm addr;

    sock = socket(AF_VSOCK, SOCK_STREAM, 0);
    if (sock == -1)
    {
        warn("socket");
        return -1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.svm_family = AF_VSOCK;
    addr.svm_port = port;
    addr.svm_cid = VMADDR_CID_ANY;

    ret = bind(sock, (struct sockaddr *)&addr, sizeof(addr));
    if (ret == -1)
    {
        warn("bind");
        close(sock);
        return -1;
    }

    ret = listen(sock, 1);
    if (ret == -1)
    {
        warn("listen");
        close(sock);
        return -1;
    }

    int client_sock;
    struct sockaddr_vm client_addr;
    socklen_t client_socklen;

    client_socklen = sizeof(client_addr);

    client_sock = accept(sock, (struct sockaddr *)&client_addr, &client_socklen);
    if (client_sock == -1)
    {
        warn("accept");
        close(sock);
        return -1;
    }

    ret = close(sock);
    if (ret == -1)
    {
        warn("close");
        close(client_sock);
        return -1;
    }

    return client_sock;
}
#else
static int create_guest_socket(unsigned port)
{
    int sock;
    int ret;
    struct sockaddr_vm addr;

    sock = socket(AF_VSOCK, SOCK_STREAM, 0);
    if (sock == -1)
    {
        warn("socket");
        return -1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.svm_family = AF_VSOCK;
    addr.svm_port = port;
    addr.svm_cid = VMADDR_CID_HOST;

    ret = connect(sock, (struct sockaddr *)&addr, sizeof(addr));
    if (ret == -1)
    {
        warn("connect");
        close(sock);
        return -1;
    }

    return sock;
}
#endif

static int register_io_uring_eventfd(struct io_uring *ring)
{
    int fd;
    int ret;

    fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (fd == -1)
    {
        warn("eventfd");
        return -1;
    }

    ret = io_uring_register_eventfd(ring, fd);
    if (ret < 0)
    {
        warn("io_uring_register_eventfd");
        close(fd);
        return -1;
    }

    return fd;
}

static long get_port(void)
{
    const char *env;

    env = getenv("VSOCKER_PORT");
    if (env == NULL)
    {
        return 0;
    }

    char *end;
    errno = 0;

    long value = strtol(env, &end, 10);

    if (errno == ERANGE || end == env || *end != '\0')
    {
        warnx("invalid socket port");
        return -1;
    }

    if (value < 1024 || value > UINT_MAX)
    {
        warnx("invalid socket port range");
        return -1;
    }

    return value;
}

enum vfd_type
{
    VFD_RING = 0,
    VFD_STDIN = 1,
    VFD_SOCK = 2,
    VFD_COUNT = 3
};

enum transfer_type
{
    TT_STDIN,
    TT_SOCK
};

enum transfer_stage
{
    TS_INVALID,
    TS_SPLICE,
    TS_READ,
    TS_WRITE,
    TS_POLL_READ,
    TS_POLL_WRITE
};

struct transfer
{
    enum transfer_type type;
    int fd_in;
    int fd_out;
    int splice_supported;

    int open;
    int in_progress;
    uint8_t *buffer;

    enum transfer_stage stage;

    size_t offset;
    size_t total;
};

static int transfer_ready(struct transfer *tf)
{
    return tf->open && !tf->in_progress;
}

static int prepare_transfer(struct io_uring *ring, struct transfer *tf)
{
    struct io_uring_sqe *sqe;

    if (tf->stage == TS_SPLICE)
    {
        // no checks
    }
    else if (tf->stage == TS_READ)
    {
        if (tf->buffer == NULL)
        {
            tf->buffer = calloc(1, BUFFER_SIZE);
        }
        if (tf->buffer == NULL)
        {
            warnx("heap alloc fail");
            return -1;
        }
    }
    else if (tf->stage == TS_WRITE)
    {
        if (tf->total <= tf->offset)
        {
            warnx("invalid transfer offset");
            return -1;
        }
        if (tf->buffer == NULL)
        {
            warnx("invalid transfer buffer");
            return -1;
        }
    }
    else if (tf->stage == TS_POLL_READ)
    {
        // no checks
    }
    else if (tf->stage == TS_POLL_WRITE)
    {
        // no checks
    }
    else
    {
        warnx("invalid transfer stage");
        return -1;
    }

    sqe = io_uring_get_sqe(ring);
    if (sqe == NULL)
    {
        warnx("io_uring queue full");
        return -1;
    }

    if (tf->stage == TS_SPLICE)
    {
        io_uring_prep_splice(sqe, tf->fd_in, -1, tf->fd_out, -1, BUFFER_SIZE, 0);
    }
    else if (tf->stage == TS_READ)
    {
        io_uring_prep_read(sqe, tf->fd_in, tf->buffer, BUFFER_SIZE, -1);
    }
    else if (tf->stage == TS_WRITE)
    {
        io_uring_prep_write(sqe, tf->fd_out, tf->buffer + tf->offset, (tf->total - tf->offset), -1);
    }
    else if (tf->stage == TS_POLL_READ)
    {
        io_uring_prep_poll_add(sqe, tf->fd_in, POLLIN);
    }
    else if (tf->stage == TS_POLL_WRITE)
    {
        io_uring_prep_poll_add(sqe, tf->fd_out, POLLOUT);
    }

    io_uring_sqe_set_data(sqe, tf);

    return 0;
}

static int start_data_copy(struct io_uring *ring, struct transfer *tf)
{
    int ret;

    tf->stage = tf->splice_supported ? TS_SPLICE : TS_READ;
    tf->offset = 0;
    tf->total = BUFFER_SIZE;

    ret = prepare_transfer(ring, tf);
    if (ret == -1)
    {
        warnx("prepare_transfer");
        return -1;
    }

    ret = io_uring_submit(ring);
    if (ret < 0)
    {
        warn("io_uring_submit");
        return -1;
    }

    tf->in_progress = 1;

    return 0;
}

static int process_io_uring_completions(struct io_uring *ring)
{
    struct io_uring_cqe *cqe;
    struct transfer *tf;
    unsigned head;
    unsigned count;
    int submitted;
    int ret;

    submitted = 0;
    count = 0;

    io_uring_for_each_cqe(ring, head, cqe)
    {
        ret = cqe->res;

        tf = io_uring_cqe_get_data(cqe);
        if (tf == NULL)
        {
            warnx("io_uring_cqe_get_data");
            return -1;
        }

        // splice unsupported
        if (tf->stage == TS_SPLICE && (ret == -EINVAL || ret == -ENOSYS || ret == -EOPNOTSUPP || ret == -EXDEV))
        {
            tf->splice_supported = 0;
            tf->stage = TS_READ;

            ret = prepare_transfer(ring, tf);
            if (ret == -1)
            {
                return -1;
            }

            submitted = 1;
        }
        // non-blocking descriptor
        else if ((tf->stage == TS_READ || tf->stage == TS_WRITE) && (ret == -EAGAIN || ret == -EWOULDBLOCK))
        {
            if (tf->stage == TS_READ)
            {
                tf->stage = TS_POLL_READ;
            }
            else if (tf->stage == TS_WRITE)
            {
                tf->stage = TS_POLL_WRITE;
            }
            else
            {
                warnx("transfer stage");
                return -1;
            }

            ret = prepare_transfer(ring, tf);
            if (ret == -1)
            {
                return -1;
            }

            submitted = 1;
        }
        // retry
        else if (ret == -EINTR)
        {
            ret = prepare_transfer(ring, tf);
            if (ret == -1)
            {
                return -1;
            }

            submitted = 1;
        }
        // other errors
        else if (ret < 0)
        {
            warnx("complete error");
            return -1;
        }
        // poll (ret >= 0)
        else if (tf->stage == TS_POLL_READ || tf->stage == TS_POLL_WRITE)
        {
            if (tf->stage == TS_POLL_READ)
            {
                tf->stage = TS_READ;
            }
            else if (tf->stage == TS_POLL_WRITE)
            {
                tf->stage = TS_WRITE;
            }
            else
            {
                warnx("transfer poll stage");
                return -1;
            }

            ret = prepare_transfer(ring, tf);
            if (ret == -1)
            {
                return -1;
            }

            submitted = 1;
        }
        // EOF
        else if (ret == 0)
        {
            if (tf->stage == TS_WRITE)
            {
                warnx("transfer EOF");
                return -1;
            }

            if (tf->type == TT_STDIN)
            {
                ret = shutdown(tf->fd_out, SHUT_WR);
                if (ret == -1)
                {
                    warn("shutdown");
                    return -1;
                }
            }

            tf->open = 0;
            tf->in_progress = 0;
        }
        // ret > 0
        else
        {
            if (tf->stage == TS_SPLICE)
            {
                tf->in_progress = 0;
            }
            else if (tf->stage == TS_READ)
            {
                tf->stage = TS_WRITE;
                tf->offset = 0;
                tf->total = ret;

                ret = prepare_transfer(ring, tf);
                if (ret == -1)
                {
                    return -1;
                }

                submitted = 1;
            }
            else if (tf->stage == TS_WRITE)
            {
                tf->offset += ret;

                if (tf->offset != tf->total)
                {
                    ret = prepare_transfer(ring, tf);
                    if (ret == -1)
                    {
                        return -1;
                    }

                    submitted = 1;
                }
                else
                {
                    tf->in_progress = 0;
                }
            }
            else
            {
                warnx("invalid transfer stage");
                return -1;
            }
        }

        ++count;
    }

    io_uring_cq_advance(ring, count);

    if (submitted)
    {
        ret = io_uring_submit(ring);
        if (ret < 0)
        {
            warn("io_uring_submit");
            return -1;
        }
    }

    return 0;
}

int main(void)
{
    int sock;
    long port;
    struct io_uring ring;
    int ring_fd;
    int ret;

    port = get_port();
    if (port == -1)
    {
        errx(EXIT_FAILURE, "get_port");
    }
    else if (port == 0)
    {
        // default port
        port = 5000;
    }

#ifdef VSOCKER_HOST
    sock = create_host_socket((unsigned)port);
#else
    sock = create_guest_socket((unsigned)port);
#endif
    if (sock == -1)
    {
        err(EXIT_FAILURE, "create_socket");
    }

    ret = io_uring_queue_init(QUEUE_DEPTH, &ring, 0);
    if (ret < 0)
    {
        close(sock);
        err(EXIT_FAILURE, "io_uring_queue_init");
    }

    ring_fd = register_io_uring_eventfd(&ring);
    if (ring_fd == -1)
    {
        close(sock);
        io_uring_queue_exit(&ring);
        err(EXIT_FAILURE, "register_io_uring_eventfd");
    }

    int splice_supported;
    splice_supported = check_io_uring_splice_supported(&ring);

    struct transfer tf_stdin;
    tf_stdin.type = TT_STDIN;
    tf_stdin.fd_in = STDIN_FILENO;
    tf_stdin.fd_out = sock;
    tf_stdin.splice_supported = splice_supported;
    tf_stdin.open = 1;
    tf_stdin.in_progress = 0;
    tf_stdin.buffer = NULL;
    tf_stdin.stage = TS_INVALID;
    tf_stdin.offset = 0;
    tf_stdin.total = 0;

    struct transfer tf_sock;
    tf_sock.type = TT_SOCK;
    tf_sock.fd_in = sock;
    tf_sock.fd_out = STDOUT_FILENO;
    tf_sock.splice_supported = splice_supported;
    tf_sock.open = 1;
    tf_sock.in_progress = 0;
    tf_sock.buffer = NULL;
    tf_sock.stage = TS_INVALID;
    tf_sock.offset = 0;
    tf_sock.total = 0;

    struct pollfd fds[3];
    memset(&fds, 0, sizeof(fds));
    fds[VFD_RING].fd = ring_fd;
    fds[VFD_RING].events = POLLIN;
    fds[VFD_STDIN].fd = STDIN_FILENO;
    fds[VFD_STDIN].events = POLLIN;
    fds[VFD_SOCK].fd = sock;
    fds[VFD_SOCK].events = POLLIN;

    int error_encountered;
    error_encountered = 0;

    int poll_timeout;

    signal(SIGPIPE, SIG_IGN);

    while (tf_stdin.open || tf_sock.open)
    {
        fds[VFD_STDIN].fd = transfer_ready(&tf_stdin) ? STDIN_FILENO : -1;
        fds[VFD_SOCK].fd = transfer_ready(&tf_sock) ? sock : -1;

        if (io_uring_sq_ready(&ring) > 0)
        {
            ret = io_uring_submit(&ring);
            if (ret <= 0)
            {
                warn("io_uring_submit");
                error_encountered = 1;
                break;
            }

            poll_timeout = 0;
        }
        else
        {
            poll_timeout = -1;
        }

        ret = poll(fds, VFD_COUNT, poll_timeout);
        if (ret == -1)
        {
            if (errno == EINTR)
            {
                continue;
            }
            warn("poll");
            error_encountered = 1;
            break;
        }

        // RING
        if (fds[VFD_RING].revents & POLLIN)
        {
            uint64_t count;
            while (read(ring_fd, &count, sizeof(count)) == sizeof(count));

            ret = process_io_uring_completions(&ring);
            if (ret < 0)
            {
                warn("process_io_uring_completions");
                error_encountered = 1;
                break;
            }
        }
        if (fds[VFD_RING].revents & POLLHUP)
        {
            warnx("eventfd POLLHUP");
            error_encountered = 1;
            break;
        }
        if (fds[VFD_RING].revents & POLLERR)
        {
            warnx("eventfd POLLERR");
            error_encountered = 1;
            break;
        }
        if (fds[VFD_RING].revents & POLLNVAL)
        {
            warnx("eventfd POLLNVAL");
            error_encountered = 1;
            break;
        }

        // STDIN
        if (fds[VFD_STDIN].revents & (POLLIN | POLLHUP))
        {
            if (transfer_ready(&tf_stdin))
            {
                ret = start_data_copy(&ring, &tf_stdin);
                if (ret == -1)
                {
                    warn("start_data_copy");
                    error_encountered = 1;
                    break;
                }
            }
        }
        if (fds[VFD_STDIN].revents & POLLERR)
        {
            warnx("STDIN POLLERR");
            error_encountered = 1;
            break;
        }
        if (fds[VFD_STDIN].revents & POLLNVAL)
        {
            warnx("STDIN POLLNVAL");
            error_encountered = 1;
            break;
        }

        // SOCK
        if (fds[VFD_SOCK].revents & (POLLIN | POLLHUP))
        {
            if (transfer_ready(&tf_sock))
            {
                ret = start_data_copy(&ring, &tf_sock);
                if (ret == -1)
                {
                    warn("start_data_copy");
                    error_encountered = 1;
                    break;
                }
            }
        }
        if (fds[VFD_SOCK].revents & POLLERR)
        {
            warnx("socket POLLERR");
            error_encountered = 1;
            break;
        }
        if (fds[VFD_SOCK].revents & POLLNVAL)
        {
            warnx("socket POLLNVAL");
            error_encountered = 1;
            break;
        }
    }

    ret = close(ring_fd);
    if (ret == -1)
    {
        warn("close");
        error_encountered = 1;
    }

    io_uring_queue_exit(&ring);

    ret = close(sock);
    if (ret == -1)
    {
        warn("close");
        error_encountered = 1;
    }

    if (tf_stdin.buffer != NULL)
    {
        free(tf_stdin.buffer);
    }

    if (tf_sock.buffer != NULL)
    {
        free(tf_sock.buffer);
    }

    return error_encountered ? EXIT_FAILURE : EXIT_SUCCESS;
}

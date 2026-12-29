#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64

#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <poll.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <linux/vm_sockets.h>
#include <err.h>
#include <errno.h>

#define BUFFER_SIZE 4096

static int is_fd_fifo(int fd)
{
    struct stat st;

    if (fstat(fd, &st) == -1)
    {
        return -1;
    }

    return S_ISFIFO(st.st_mode) ? 1 : 0;
}

static void copy_data_via_splice(int fd_in, int fd_out)
{
    ssize_t ret;

    while (1)
    {
        ret = splice(fd_in, NULL, fd_out, NULL, BUFFER_SIZE, SPLICE_F_MOVE);
        if (ret == -1)
        {
            err(EXIT_FAILURE, "splice");
        }
        else if (ret == 0)
        {
            break;
        }
    }
}

static void copy_data_via_loop(int fd_in, int fd_out)
{
    uint8_t buffer[BUFFER_SIZE];
    ssize_t size;
    ssize_t offset;
    ssize_t written;

    while (1)
    {
        size = read(fd_in, buffer, sizeof(buffer));

        if (size == -1)
        {
            if (errno == EINTR)
            {
                continue;
            }

            err(EXIT_FAILURE, "read");
        }
        else if (size == 0)
        {
            break;
        }

        offset = 0;

        while (offset < size)
        {
            written = write(fd_out, buffer + offset, size - offset);

            if (written == -1)
            {
                if (errno == EINTR)
                {
                    continue;
                }

                err(EXIT_FAILURE, "write");
            }
            else if (written == 0)
            {
                errx(EXIT_FAILURE, "write");
            }

            offset += written;
        }
    }
}

static void copy_data_left(int fd_in, int fd_out)
{
    int ret;

    ret = is_fd_fifo(fd_in);
    if (ret == -1)
    {
        // sensible fallback
        ret = 0;
    }

    if (ret == 1)
    {
        copy_data_via_splice(fd_in, fd_out);
    }
    else
    {
        copy_data_via_loop(fd_in, fd_out);
    }
}

static void copy_data_right(int fd_in, int fd_out)
{
    int ret;

    ret = is_fd_fifo(fd_out);
    if (ret == -1)
    {
        // sensible fallback
        ret = 0;
    }

    if (ret == 1)
    {
        copy_data_via_splice(fd_in, fd_out);
    }
    else
    {
        copy_data_via_loop(fd_in, fd_out);
    }
}

static void copy_data_from_stdin_to_socket(int sock)
{
    copy_data_left(STDIN_FILENO, sock);
}

static void copy_data_from_socket_to_stdout(int sock)
{
    copy_data_right(sock, STDOUT_FILENO);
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
        err(EXIT_FAILURE, "socket");
    }

    memset(&addr, 0, sizeof(addr));
    addr.svm_family = AF_VSOCK;
    addr.svm_port = port;
    addr.svm_cid = VMADDR_CID_ANY;

    ret = bind(sock, (struct sockaddr *)&addr, sizeof(addr));
    if (ret == -1)
    {
        err(EXIT_FAILURE, "bind");
    }

    ret = listen(sock, 1);
    if (ret == -1)
    {
        err(EXIT_FAILURE, "listen");
    }

    int client_sock;
    struct sockaddr_vm client_addr;
    socklen_t client_socklen;

    client_socklen = sizeof(client_addr);

    client_sock = accept(sock, (struct sockaddr *)&client_addr, &client_socklen);
    if (client_sock == -1)
    {
        err(EXIT_FAILURE, "accept");
    }

    ret = close(sock);
    if (ret == -1)
    {
        err(EXIT_FAILURE, "close");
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
        err(EXIT_FAILURE, "socket");
    }

    memset(&addr, 0, sizeof(addr));
    addr.svm_family = AF_VSOCK;
    addr.svm_port = port;
    addr.svm_cid = VMADDR_CID_HOST;

    ret = connect(sock, (struct sockaddr *)&addr, sizeof(addr));
    if (ret == -1)
    {
        err(EXIT_FAILURE, "connect");
    }

    return sock;
}
#endif

static int get_port(void)
{
    const char *env;

    env = getenv("VSOCKER_PORT");
    if (env == NULL)
    {
        return -1;
    }

    char *end;
    errno = 0;

    long value = strtol(env, &end, 10);

    if (errno == ERANGE || end == env || *end != '\0')
    {
        return -1;
    }

    if (value < INT_MIN || value > INT_MAX)
    {
        return -1;
    }

    return (int)value;
}

int main(void)
{
    int sock;
    int port;
    int ret;

    port = get_port();
    if (port <= 0)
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

    struct pollfd fds[2];
    memset(&fds, 0, sizeof(fds));
    fds[0].fd = STDIN_FILENO;
    fds[0].events = POLLIN;
    fds[1].fd = sock;
    fds[1].events = POLLIN;

    while (1)
    {
        ret = poll(fds, 2, -1);
        if (ret == -1)
        {
            err(EXIT_FAILURE, "poll");
        }

        if (fds[0].revents != 0)
        {
            if (fds[0].revents & POLLIN)
            {
                copy_data_from_stdin_to_socket(sock);
            }
            else
            {
                break;
            }
        }

        if (fds[1].revents != 0)
        {
            if (fds[1].revents & POLLIN)
            {
                copy_data_from_socket_to_stdout(sock);
            }
            else
            {
                break;
            }
        }
    }

    ret = close(sock);
    if (ret == -1)
    {
        err(EXIT_FAILURE, "close");
    }

    return EXIT_SUCCESS;
}

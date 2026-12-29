#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64

#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <linux/vm_sockets.h>
#include <err.h>
#include <errno.h>

#include "lib.h"

#define BUFFER_SIZE 4096

int copy_data_from_stdin_to_socket(int sock)
{
    return copy_data_left(STDIN_FILENO, sock);
}

int copy_data_from_socket_to_stdout(int sock)
{
    return copy_data_right(sock, STDOUT_FILENO);
}

int copy_data_left(int fd_in, int fd_out)
{
    int ret;

    ret = is_fd_fifo(fd_in);
    if (ret == -1)
    {
        // sensible fallback
        ret = 0;
    }

    return ret == 1 ? copy_data_via_splice(fd_in, fd_out) : copy_data_via_loop(fd_in, fd_out);
}

int copy_data_right(int fd_in, int fd_out)
{
    int ret;

    ret = is_fd_fifo(fd_out);
    if (ret == -1)
    {
        // sensible fallback
        ret = 0;
    }

    return ret == 1 ? copy_data_via_splice(fd_in, fd_out) : copy_data_via_loop(fd_in, fd_out);
}

int copy_data_via_splice(int fd_in, int fd_out)
{
    ssize_t ret;

    while (1)
    {
        ret = splice(fd_in, NULL, fd_out, NULL, BUFFER_SIZE, SPLICE_F_MOVE);
        if (ret == -1)
        {
            return -1;
        }
        else if (ret == 0)
        {
            break;
        }
    }

    return 0;
}

int copy_data_via_loop(int fd_in, int fd_out)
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

            return -1;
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

                return -1;
            }
            else if (written == 0)
            {
                return -2;
            }

            offset += written;
        }
    }

    return 0;
}

int is_fd_fifo(int fd)
{
    struct stat st;

    if (fstat(fd, &st) == -1)
    {
        return -1;
    }

    return S_ISFIFO(st.st_mode) ? 1 : 0;
}

int is_fd_non_empty(int fd)
{
    struct pollfd fds[1];
    int ret;

    memset(&fds, 0, sizeof(fd));
    fds[0].fd = fd;
    fds[0].events = POLLIN;

    ret = poll(fds, 1, 0);
    if (ret == -1)
    {
        return -1;
    }

    return (ret > 0 && (fds[0].revents & POLLIN)) ? 1 : 0;
}

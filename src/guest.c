#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <linux/vm_sockets.h>
#include <err.h>

#include "lib.h"

int main(void)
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
    addr.svm_port = 5000;
    addr.svm_cid = VMADDR_CID_HOST;

    ret = connect(sock, (struct sockaddr *)&addr, sizeof(addr));
    if (ret == -1)
    {
        err(EXIT_FAILURE, "connect");
    }

    ret = is_fd_non_empty(STDIN_FILENO);
    if (ret == -1)
    {
        err(EXIT_FAILURE, "is_stdin_non_empty");
    }

    if (ret == 1)
    {
        ret = copy_data_from_stdin_to_socket(sock);
    }
    else
    {
        ret = copy_data_from_socket_to_stdout(sock);
    }

    if (ret == -1)
    {
        err(EXIT_FAILURE, "copy_data");
    }

    ret = close(sock);
    if (ret == -1)
    {
        err(EXIT_FAILURE, "close");
    }

    return EXIT_SUCCESS;
}

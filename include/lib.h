#ifndef LIB_H
#define LIB_H

int copy_data_from_stdin_to_socket(int sock);

int copy_data_from_socket_to_stdout(int sock);

int copy_data_left(int fd_in, int fd_out);

int copy_data_right(int fd_in, int fd_out);

int copy_data_via_splice(int fd_in, int fd_out);

int copy_data_via_loop(int fd_in, int fd_out);

int is_fd_fifo(int fd);

int is_fd_non_empty(int fd);

#endif // LIB_H

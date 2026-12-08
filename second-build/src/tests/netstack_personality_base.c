/*
 * Minimal netstack personality for seL4 Linux Integration second build.
 * Provides basic socket communication primitives for testing.
 */
#include <string.h>

struct netstack_state {
    int sock_fd;
    char buffer[256];
    int initialized;
};

void netstack_init(void) {
    // Create a local socket pair for localhost communication
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
        return;  // initialization failed
    }
    // Close the unused ends; keep sv[0] for sending, sv[1] for receiving
    close(sv[1]);
    // Store the file descriptor for later use
    // (In a full implementation, this would be stored in a global state)
    (void)sv;  // placeholder for future state storage
}

void netstack_send(const char* msg, int len) {
    // Write message to the socket
    if (msg && len > 0 && sock_fd >= 0) {
        write(sock_fd, msg, len);
    }
}

void netstack_recv(char* buf, int max) {
    // Read from socket into buffer
    if (buf && max > 0 && sock_fd >= 0) {
        int n = read(sock_fd, buf, max - 1);
        if (n > 0) {
            buf[n] = '\0';
        }
    }
}
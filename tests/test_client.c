// Test client: resolves a domain (exercising the FakeIP hook), connects
// (exercising the proxy hook), and sends a minimal HTTP request.
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char** argv) {
    const char* host = argc > 1 ? argv[1] : "httpbin.org";
    const char* service = argc > 2 ? argv[2] : "80";

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo* result = NULL;
    int rc = getaddrinfo(host, service, &hints, &result);
    if (rc != 0 || result == NULL) {
        fprintf(stderr, "getaddrinfo(%s) failed: %s\n", host, gai_strerror(rc));
        return 1;
    }

    char resolved[INET_ADDRSTRLEN] = {0};
    inet_ntop(AF_INET, &((struct sockaddr_in*)result->ai_addr)->sin_addr, resolved, sizeof(resolved));
    printf("resolved %s -> %s\n", host, resolved);

    int fd = socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (fd < 0) {
        perror("socket");
        return 1;
    }
    if (connect(fd, result->ai_addr, result->ai_addrlen) != 0) {
        perror("connect");
        return 1;
    }

    const char* request = "GET / HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
    if (send(fd, request, strlen(request), 0) < 0) {
        perror("send");
        return 1;
    }

    char buffer[4096];
    ssize_t n = recv(fd, buffer, sizeof(buffer) - 1, 0);
    if (n <= 0) {
        perror("recv");
        return 1;
    }
    buffer[n] = '\0';
    printf("response: %s\n", buffer);

    close(fd);
    freeaddrinfo(result);
    return strstr(buffer, "200 OK") != NULL ? 0 : 1;
}

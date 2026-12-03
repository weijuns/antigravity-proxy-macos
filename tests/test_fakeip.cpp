#include <arpa/inet.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "core/Config.hpp"
#include "network/FakeIP.hpp"

using namespace agp;

int main() {
    const std::string runtime = std::string("/tmp/agp-fakeip-test-") + std::to_string(getpid());
    ::setenv("AGP_RUNTIME_DIR", runtime.c_str(), 1);

    Config::Instance().fakeIp.enabled = true;
    Config::Instance().fakeIp.cidr = "198.18.0.0/15";

    FakeIP& fake = FakeIP::Instance();
    fake.Reset();

    const uint32_t first = fake.Alloc("api.example.com");
    const uint32_t second = fake.Alloc("cdn.example.net");
    assert(first != 0);
    assert(second != 0);
    assert(first != second);
    assert(fake.IsFakeIp(first));
    assert(fake.IsFakeIp(second));
    assert(fake.Lookup(first) == "api.example.com");
    assert(fake.Lookup(second) == "cdn.example.net");

    // Repeated allocation must be stable.
    assert(fake.Alloc("api.example.com") == first);

    // A real address is not in the fake range.
    in_addr real {};
    ::inet_pton(AF_INET, "8.8.8.8", &real);
    assert(!fake.IsFakeIp(real.s_addr));

    // Cross-process allocation: the shared cursor must hand out a distinct IP,
    // and the parent must be able to recover the child's domain.
    int pipe_fds[2];
    assert(::pipe(pipe_fds) == 0);
    pid_t child = ::fork();
    assert(child >= 0);
    if (child == 0) {
        ::close(pipe_fds[0]);
        const uint32_t child_ip = fake.Alloc("child.example.org");
        (void)::write(pipe_fds[1], &child_ip, sizeof(child_ip));
        ::close(pipe_fds[1]);
        ::_exit(child_ip != 0 ? 0 : 1);
    }
    ::close(pipe_fds[1]);
    uint32_t child_ip = 0;
    assert(::read(pipe_fds[0], &child_ip, sizeof(child_ip)) == static_cast<ssize_t>(sizeof(child_ip)));
    ::close(pipe_fds[0]);
    int status = 0;
    assert(::waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(child_ip != 0);
    assert(fake.IsFakeIp(child_ip));
    assert(fake.Lookup(child_ip) == "child.example.org");

    std::printf("test_fakeip: OK (%s -> %s)\n", "api.example.com",
                FakeIP::IpToString(first).c_str());
    return 0;
}

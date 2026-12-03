// Lazily-resolved references to the original libc/libsystem functions.
//
// DYLD_INTERPOSE only rewrites bindings in *other* images, so calling the
// symbol directly from this dylib would reach the original function. Using
// dlsym(RTLD_NEXT, ...) is explicit and keeps the hook implementations immune
// to future linker behaviour changes.
#pragma once

#include <dlfcn.h>
#include <netdb.h>
#include <spawn.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstddef>

namespace agp::real {

template <typename Fn>
inline Fn Resolve(const char* name) {
    return reinterpret_cast<Fn>(::dlsym(RTLD_NEXT, name));
}

#define AGP_DECLARE_REAL(name, type)              \
    inline type name() {                          \
        static type fn = Resolve<type>(#name);    \
        return fn;                                \
    }

using ConnectFn = int (*)(int, const struct sockaddr*, socklen_t);
using SocketFn = int (*)(int, int, int);
using CloseFn = int (*)(int);
using ShutdownFn = int (*)(int, int);
using GetsockoptFn = int (*)(int, int, int, void*, socklen_t*);
using SetsockoptFn = int (*)(int, int, int, const void*, socklen_t);
using GetpeernameFn = int (*)(int, struct sockaddr*, socklen_t*);
using GetsocknameFn = int (*)(int, struct sockaddr*, socklen_t*);
using FcntlFn = int (*)(int, int, ...);
using SendFn = ssize_t (*)(int, const void*, size_t, int);
using RecvFn = ssize_t (*)(int, void*, size_t, int);
using SendtoFn = ssize_t (*)(int, const void*, size_t, int, const struct sockaddr*, socklen_t);
using RecvfromFn = ssize_t (*)(int, void*, size_t, int, struct sockaddr*, socklen_t*);
using SendmsgFn = ssize_t (*)(int, const struct msghdr*, int);
using RecvmsgFn = ssize_t (*)(int, struct msghdr*, int);
using GetaddrinfoFn = int (*)(const char*, const char*, const struct addrinfo*, struct addrinfo**);
using GethostbynameFn = struct hostent* (*)(const char*);
using Gethostbyname2Fn = struct hostent* (*)(const char*, int);
using PosixSpawnFn = int (*)(pid_t*, const char*, const posix_spawn_file_actions_t*,
                             const posix_spawnattr_t*, char* const[], char* const[]);
using ExecveFn = int (*)(const char*, char* const[], char* const[]);
using DupFn = int (*)(int);
using Dup2Fn = int (*)(int, int);

AGP_DECLARE_REAL(connect, ConnectFn)
AGP_DECLARE_REAL(socket, SocketFn)
AGP_DECLARE_REAL(close, CloseFn)
AGP_DECLARE_REAL(shutdown, ShutdownFn)
AGP_DECLARE_REAL(getsockopt, GetsockoptFn)
AGP_DECLARE_REAL(setsockopt, SetsockoptFn)
AGP_DECLARE_REAL(getpeername, GetpeernameFn)
AGP_DECLARE_REAL(getsockname, GetsocknameFn)
AGP_DECLARE_REAL(fcntl, FcntlFn)
AGP_DECLARE_REAL(send, SendFn)
AGP_DECLARE_REAL(recv, RecvFn)
AGP_DECLARE_REAL(sendto, SendtoFn)
AGP_DECLARE_REAL(recvfrom, RecvfromFn)
AGP_DECLARE_REAL(sendmsg, SendmsgFn)
AGP_DECLARE_REAL(recvmsg, RecvmsgFn)
AGP_DECLARE_REAL(getaddrinfo, GetaddrinfoFn)
AGP_DECLARE_REAL(gethostbyname, GethostbynameFn)
AGP_DECLARE_REAL(gethostbyname2, Gethostbyname2Fn)
AGP_DECLARE_REAL(posix_spawn, PosixSpawnFn)
AGP_DECLARE_REAL(posix_spawnp, PosixSpawnFn)
AGP_DECLARE_REAL(execve, ExecveFn)
AGP_DECLARE_REAL(dup, DupFn)
AGP_DECLARE_REAL(dup2, Dup2Fn)

#undef AGP_DECLARE_REAL

}  // namespace agp::real

// The console cannot exec, but curl 8.17 and later insist on marking every socket
// close-on-exec before it connects: it asks fcntl(F_SETFD, FD_CLOEXEC) and treats a
// refusal as a failed connection — "fcntl set CLOEXEC: ..." then CURLE_COULDNT_CONNECT,
// closing the socket it just opened (curl's lib/cf-socket.c, socket_open). wut's fcntl()
// does not know F_SETFD for sockets, so every request died two milliseconds in with code
// 7 while a plain socket, a name lookup and a connect all worked.
//
// The flag means nothing here, so this answers it with success and forwards every other
// command untouched. Built with -Wl,--wrap=fcntl, which redirects every fcntl() call in
// the app — libcurl's included — to __wrap_fcntl.

#include <cstdarg>
#include <fcntl.h>

extern "C" int __real_fcntl(int fd, int cmd, ...);

extern "C" int __wrap_fcntl(int fd, int cmd, ...) {
    switch (cmd) {
        case F_SETFD:
            // Close-on-exec cannot apply to a title that never execs.
            return 0;
        case F_GETFD:
        case F_GETFL:
            // No argument of their own: pass them straight through.
            return __real_fcntl(fd, cmd);
        default:
            break;
    }

    va_list args;
    va_start(args, cmd);
    void *argument = va_arg(args, void *);
    va_end(args);
    return __real_fcntl(fd, cmd, argument);
}

#include <cstdarg>

#include <fcntl.h>
#include <whb/log.h>

extern "C" int __real_fcntl(int fd, int command, ...);

extern "C" int __wrap_fcntl(int fd, int command, ...) {
    va_list arguments;
    va_start(arguments, command);
    void *third = va_arg(arguments, void *);
    va_end(arguments);

    const int answer = __real_fcntl(fd, command, third);
    switch (command) {
    case F_GETFD:
    case F_SETFD:
    case F_GETFL:
    case F_SETFL:
        if (answer < 0) {
            static bool reported = false;
            if (!reported) {
                reported = true;
                WHBLogPrintf("[store] network: socket options answered here "
                             "(command %d)",
                             command);
            }
            return 0;
        }
        return answer;
    default:
        return answer;
    }
}

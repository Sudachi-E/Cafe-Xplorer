#include <sys/stat.h>
#include <sys/types.h>

extern "C" {

__attribute__((weak)) mode_t umask(mode_t mask) {
    (void)mask;
    return 0;
}

__attribute__((weak)) int flock(int fileDescriptor, int operation) {
    (void)fileDescriptor;
    (void)operation;
    return 0;
}

__attribute__((weak)) int lchown(const char* path, uid_t owner, gid_t group) {
    (void)path;
    (void)owner;
    (void)group;
    return 0;
}

struct passwd;
struct group;

__attribute__((weak)) struct passwd* getpwnam(const char* name) {
    (void)name;
    return nullptr;
}

__attribute__((weak)) struct group* getgrnam(const char* name) {
    (void)name;
    return nullptr;
}

}

#include "FileIoLock.hpp"

std::recursive_mutex& FileIoMutex() {
    static std::recursive_mutex mutex;
    return mutex;
}

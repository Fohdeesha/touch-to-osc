#include "core/fd.h"

#include <cerrno>
#include <sys/eventfd.h>
#include <system_error>

namespace tto {

UniqueFd needed(int fd, const char* what) {
    if (fd < 0) throw std::system_error(errno, std::generic_category(), what);
    return UniqueFd(fd);
}

UniqueFd event_handle() { return needed(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC), "an event handle"); }

}

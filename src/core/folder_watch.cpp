#include "core/folder_watch.h"

#include <sys/inotify.h>

namespace tto {

FolderWatch::FolderWatch(std::string folder) : folder_(std::move(folder)), fd_(inotify_init1(IN_NONBLOCK | IN_CLOEXEC)) { look_again(); }

void FolderWatch::look_again() {
    if (!fd_) return;
    drain(fd_.get());
    inotify_add_watch(fd_.get(), folder_.c_str(), IN_CREATE | IN_DELETE | IN_ATTRIB | IN_MOVED_TO);
}

}

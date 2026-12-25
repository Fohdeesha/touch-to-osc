#pragma once

#include "core/fd.h"

#include <string>

namespace tto {

// The folder may not be there yet, or be replaced by a new one of the same name: look_again() watches whichever has the name.
class FolderWatch {
public:
    explicit FolderWatch(std::string folder);
    int fd() const { return fd_.get(); }
    void look_again();

private:
    std::string folder_;
    UniqueFd fd_;
};

}

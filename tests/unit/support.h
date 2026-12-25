#pragma once

#include <doctest.h>

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

struct TempDir {
    std::string path;
    TempDir() {
        char name[] = "/tmp/tto-test-XXXXXX";
        char* d = mkdtemp(name);
        REQUIRE(d);
        path = d;
    }
    ~TempDir() {
        int rc = std::system(("rm -rf " + path).c_str());
        (void)rc;
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

inline std::string slurp(const std::string& path) {
    std::ifstream in(path);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

inline void spill(const std::string& path, const std::string& text) { std::ofstream(path) << text; }

#define CHECK_HAS(text, part)                                                                                                                                  \
    do {                                                                                                                                                       \
        const std::string tto_text = (text);                                                                                                                   \
        CHECK_MESSAGE(tto_text.find(part) != std::string::npos, tto_text);                                                                                     \
    } while (0)

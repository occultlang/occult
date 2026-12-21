#pragma once
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace occult {
    // Removes an existing file first, as ld does, so a running program can be
    // rebuilt in place. Throws when the file can't be created.
    inline std::ofstream open_output(const std::string& path) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(path, ec)) {
            std::filesystem::remove(path, ec);
        }
        std::ofstream f(path, std::ios::binary);
        if (!f) {
            throw std::runtime_error("cannot write " + path + ": " + std::strerror(errno));
        }
        return f;
    }
}

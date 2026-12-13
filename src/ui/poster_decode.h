#pragma once

#include <cstdlib>
#include <memory>
#include <string>

namespace lunar::ui {

struct DecodedPoster {
    int width = 0;
    int height = 0;
    std::unique_ptr<unsigned char, decltype(&std::free)> rgba{nullptr, &std::free};
};

// Called only by the serial poster worker. No views or GPU context required.
DecodedPoster decodePoster(const std::string& bytes);

} // namespace lunar::ui

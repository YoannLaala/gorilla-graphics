#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Gorilla::Graphics
{
    bool cook_shader(const std::filesystem::path& source, std::vector<uint8_t>& bytes, std::string& error);
}

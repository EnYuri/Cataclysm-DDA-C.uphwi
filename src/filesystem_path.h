#pragma once

#include <filesystem>
#include <string>

inline std::string generic_utf8_path( const std::filesystem::path &path )
{
    const auto utf8 = path.generic_u8string();
    return { utf8.begin(), utf8.end() };
}

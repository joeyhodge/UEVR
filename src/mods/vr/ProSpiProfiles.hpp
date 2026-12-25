#pragma once

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string_view>
#include "../GameSpecific.hpp"

namespace uevr::prospi::profiles {
namespace fs = std::filesystem;

enum class Edition { unknown, baseball, spirits };
inline Edition identify(const fs::path& exe) {
    const auto name = games::lowercase_path(exe.filename().wstring());
    if (name != L"prospi-win64-shipping.exe" && name != L"prospi24-win64-shipping.exe") {
        return Edition::unknown;
    }
    const auto dir = games::lowercase_path(exe.parent_path().wstring());
    const auto baseball = dir.find(L"ebaseball pro spirit") != std::wstring::npos;
    const auto spirits = dir.find(L"prospi_2024") != std::wstring::npos ||
        dir.find(L"professional baseball spirits") != std::wstring::npos;
    return baseball == spirits ? Edition::unknown : (baseball ? Edition::baseball : Edition::spirits);
}
inline constexpr const char* files[] = {"config.txt", "cameras.txt", "camera_calibration.json", "camera_presets.json"};
inline fs::path folder(Edition edition) { return edition == Edition::baseball ? "ebaseball" : "2025"; }

// A failed initialization must not select a partial profile, or overwrite a
// previous edition. Only publish after both copies have finished.
inline bool snapshot(const fs::path& from, const fs::path& to) noexcept try {
    if (!fs::is_regular_file(from/files[0]) || fs::exists(to) || !fs::create_directories(to)) { return false; }
    for (auto file : files) {
        if (fs::exists(from/file) && (!fs::is_regular_file(from/file) ||
            !fs::copy_file(from/file,to/file,fs::copy_options::none))) { return false; }
    }
    return true;
} catch (...) { return false; }
inline std::string stamp() {
    return std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
}
inline bool stage(const fs::path& root) noexcept try {
    const auto stage = root/("prospi_setup_" + stamp());
    if (fs::exists(root/"prospi_editions") ||
        !snapshot(root,stage/folder(Edition::baseball)) ||
        !snapshot(root,stage/folder(Edition::spirits))) { return false; }
    std::ofstream flag{stage/"enabled"};
    flag << "v1\n";
    flag.close();
    if (!flag) { return false; }
    fs::rename(stage,root/"prospi_editions");
    return true;
} catch (...) { return false; }
inline fs::path select(const fs::path& root, Edition edition) {
    if (edition == Edition::unknown) { return root; }
    const auto split = root/"prospi_editions";
    std::error_code ec;
    if (!fs::is_regular_file(split/"enabled",ec)) { return root; }
    const auto dir = split/folder(edition);
    return fs::is_regular_file(dir/files[0],ec) ? dir : root;
}

Edition current();
const fs::path& active();
} // namespace uevr::prospi::profiles

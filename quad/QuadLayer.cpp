#include <Windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include "QuadLayer.hpp"

namespace uevr::quadview {
namespace {
constexpr auto path_key = L"XR_API_LAYER_PATH";
// The embedded manifest is explicit. Only suppress mbucchia's implicit
// duplicate, not the runtime's other (e.g. tracking) API layers.
constexpr auto mask_key = L"DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated";
constexpr auto manifest = L"XR_APILAYER_MBUCCHIA_quad_views_foveated.json";
constexpr auto library = L"XR_APILAYER_MBUCCHIA_quad_views_foveated.dll";
#ifdef UEVR_QV_CLIENT_PREVIEW
constexpr auto manifest_hash = QV_JSON_SHA;
constexpr auto library_hash = QV_DLL_SHA;
#else
constexpr auto manifest_hash = "c0a3ba2e48f2741f2ea9ff35cd5338d0c8a90a8f2871065d3ed6f02a8e41edd1";
constexpr auto library_hash = "39a260b57c5440280117fd6ddcf3fb20c5cf304f0d2002a0ea4d8f3940822de0";
#endif

bool matches(const std::filesystem::path& path, std::string_view expected) {
    const auto flags = GetFileAttributesW(path.c_str());
    if (flags == INVALID_FILE_ATTRIBUTES || flags & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) {
        return false;
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) { return false; }
    BCRYPT_HASH_HANDLE hash{};
    if (!BCRYPT_SUCCESS(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0))) { return false; }
    struct Cleanup { BCRYPT_HASH_HANDLE h; ~Cleanup() { BCryptDestroyHash(h); } } cleanup{hash};
    std::array<unsigned char, 16384> buffer{};
    size_t total{};
    while (stream.read(reinterpret_cast<char*>(buffer.data()), buffer.size()) || stream.gcount()) {
        total += size_t(stream.gcount());
        if (total > 64u * 1024 * 1024 ||
            !BCRYPT_SUCCESS(BCryptHashData(hash, buffer.data(), ULONG(stream.gcount()), 0))) { return false; }
    }
    std::array<unsigned char,32> digest{};
    if (!stream.eof() || !BCRYPT_SUCCESS(BCryptFinishHash(hash, digest.data(), ULONG(digest.size()), 0))) { return false; }
    char text[65]{};
    for (size_t i=0; i<digest.size(); ++i) { std::snprintf(text+2*i, 3, "%02x", unsigned(digest[i])); }
    return text == expected;
}

bool unset(const wchar_t* key) {
    return GetEnvironmentVariableW(key, nullptr, 0) == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND;
}

bool our_mask() {
    wchar_t value[2]{};
    return GetEnvironmentVariableW(mask_key, value, 2) == 1 && value[0] == L'1';
}

bool medium_integrity() {
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) { return false; }
    TOKEN_ELEVATION elevation{};
    DWORD size{};
    const bool ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) != FALSE;
    CloseHandle(token);
    return ok && !elevation.TokenIsElevated;
}
} // namespace

const Runtime& loader() {
    static const Runtime api{xrEnumerateViewConfigurations, xrEnumerateViewConfigurationViews, xrBeginSession, xrLocateViews};
    return api;
}

LayerScope::~LayerScope() { reset(); }

static bool same_path(const std::wstring& path) noexcept {
    if (path.empty()) { return false; }
    wchar_t current[1024]{};
    const auto length = GetEnvironmentVariableW(path_key, current, DWORD(std::size(current)));
    return length == path.size() && path == current;
}

bool LayerScope::owns_path() const noexcept {
    return same_path(m_path) && (m_owns_mask ? our_mask() : GetEnvironmentVariableW(mask_key, nullptr, 0) != 0);
}

void LayerScope::reset() noexcept {
    if (same_path(m_path)) { SetEnvironmentVariableW(path_key, nullptr); }
    if (m_owns_mask && our_mask()) { SetEnvironmentVariableW(mask_key, nullptr); }
    m_owns_mask = false;
    m_path.clear();
}

bool LayerScope::prepare(const std::filesystem::path& directory) noexcept try {
    if (!m_path.empty() || !directory.is_absolute() || directory.native().size() >= 1024 ||
        directory.native().find(L';') != std::wstring::npos || GetModuleHandleW(library) ||
        !medium_integrity() || !unset(path_key) || !unset(L"XR_ENABLE_API_LAYERS") ||
        (GetFileAttributesW(directory.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !matches(directory/manifest, manifest_hash) || !matches(directory/library, library_hash)) { return false; }
    const auto settings = directory / L"settings-quadviews.cfg";
#ifdef UEVR_QV_CLIENT_PREVIEW
    if (!matches(settings, QV_SETTINGS_SHA)) { return false; }
#else
    if (std::filesystem::exists(settings)) { return false; }
#endif
    for (const auto& f : std::filesystem::directory_iterator(directory)) {
        if (_wcsicmp(f.path().extension().c_str(), L".json") == 0 && f.path().filename() != manifest) { return false; }
    }
    auto path = directory.native();
    if (unset(mask_key)) {
        if (!SetEnvironmentVariableW(mask_key, L"1")) { return false; }
        m_owns_mask = true;
    }
    if (!unset(path_key) || !unset(L"XR_ENABLE_API_LAYERS") || !SetEnvironmentVariableW(path_key, path.c_str())) {
        reset();
        return false;
    }
    m_path.swap(path);
    if (!owns_path()) { reset(); return false; }
    return true;
} catch (...) { return false; }

LayerSupport LayerScope::discover() const {
    if (!owns_path() || !unset(L"XR_ENABLE_API_LAYERS")) { return {}; }
    std::array<XrApiLayerProperties, 64> layers{};
    layers.fill({XR_TYPE_API_LAYER_PROPERTIES});
    uint32_t count{};
    if (xrEnumerateApiLayerProperties(uint32_t(layers.size()), &count, layers.data()) != XR_SUCCESS ||
        count > layers.size()) { return {}; }
    unsigned matches{};
    for (uint32_t i=0; i<count; ++i) {
        if (std::strncmp(layers[i].layerName, layer_name, sizeof(layers[i].layerName)) == 0) {
            if (layers[i].layerVersion != 1) { return {}; }
            ++matches;
        }
    }
    if (matches != 1) { return {}; }
    std::array<XrExtensionProperties, 16> extensions{};
    extensions.fill({XR_TYPE_EXTENSION_PROPERTIES});
    if (xrEnumerateInstanceExtensionProperties(layer_name, uint32_t(extensions.size()), &count, extensions.data()) != XR_SUCCESS ||
        count > extensions.size()) { return {}; }
    return support(std::span{extensions}.first(count));
}

std::optional<Candidate> create_candidate(LayerScope& scope, const XrInstanceCreateInfo& stereo, bool simulator) {
    struct Restore { LayerScope& scope; ~Restore() { scope.reset(); } } restore{scope};
    std::array<const char*,64> extensions{};
    if (stereo.enabledApiLayerCount || !stereo.enabledExtensionNames ||
        stereo.enabledExtensionCount >= extensions.size()) { return {}; }
    const auto supported = scope.discover();
    if (!supported.quad || stereo.enabledExtensionCount + 1u + unsigned(supported.view_changes) > extensions.size()) { return {}; }
    bool direct{};
    for (uint32_t i=0; i<stereo.enabledExtensionCount; ++i) {
        const auto name = stereo.enabledExtensionNames[i];
        if (!name || std::string_view(name).starts_with("XR_VARJO_") ||
            std::string_view(name) == view_change_name) { return {}; }
        direct |= std::string_view(name) == "XR_KHR_D3D12_enable";
        extensions[i] = name;
    }
    if (!direct || !scope.owns_path()) { return {}; }
    XrInstanceCreateInfo info = stereo;
    // Simulator 1.7.1 rejects the loader's already-consumed layer name (-36).
    // For that opt-in test only, let the loader enable it by name instead.
    constexpr auto enable = "XR_ENABLE_API_LAYERS";
    if (simulator) {
        if (!unset(L"XR_ENABLE_API_LAYERS") || !SetEnvironmentVariableA(enable, layer_name)) { return {}; }
    } else {
        info.enabledApiLayerCount = 1;
        info.enabledApiLayerNames = &layer_name;
    }
    extensions[info.enabledExtensionCount++] = XR_VARJO_QUAD_VIEWS_EXTENSION_NAME;
    if (supported.view_changes) { extensions[info.enabledExtensionCount++] = view_change_name; }
    info.enabledExtensionNames = extensions.data();
    Candidate c{};
    c.view_changes = supported.view_changes;
    const auto created = xrCreateInstance(&info, &c.instance);
    if (simulator) {
        char value[128]{};
        if (GetEnvironmentVariableA(enable, value, sizeof(value)) == std::string_view(layer_name).size() &&
            value == std::string_view(layer_name)) { SetEnvironmentVariableA(enable, nullptr); }
    }
    if (created != XR_SUCCESS || !c.instance) { return {}; }
    scope.reset();
    XrSystemGetInfo request{XR_TYPE_SYSTEM_GET_INFO};
    request.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (xrGetSystem(c.instance, &request, &c.system) == XR_SUCCESS && c.system) {
        if (auto cfg = query(loader(), c.instance, c.system)) {
            c.config = *cfg;
            return c;
        }
    }
    xrDestroyInstance(c.instance);
    return {};
}
} // namespace uevr::quadview

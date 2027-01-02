#include <sdk/ReflectedNameCall.hpp>
#define NOMINMAX

#include "vr/ProSpiNativeFocusGuard.hpp"
#include "vr/ProSpiAuthoredTargetGuard.hpp"
#include "vr/ProSpiNativeCameraLayout.hpp"
#include "vr/ProSpiPlayerFocus.hpp"
#include "vr/ProSpiCrowdViews.hpp"
#include "vr/ProSpiTickTiming.hpp"
#include "vr/ProSpiSubjectFraming.hpp"
#include "vr/NativeOpenXRArrayPolicy.hpp"
#include "vr/ControllerTouchBindings.hpp"
#include "vr/StockFrameBindingMigration.hpp"
#include "vr/DispatchMovie.hpp"

#include <fstream>
#include <cmath>
#include <algorithm>
#include <cstddef>
#include <cwctype>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <optional>
#include <sstream>
#include <string_view>
#include <vector>

#include <windows.h>
#include <dbt.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <safetyhook.hpp>
#include <utility/Module.hpp>
#include <utility/Registry.hpp>
#include <utility/Scan.hpp>
#include <utility/ScopeGuard.hpp>

#include <sdk/Globals.hpp>
#include <sdk/GalacticRacerRuntime.hpp>
#include <sdk/CVar.hpp>
#include <sdk/ConsoleManager.hpp>
#include <sdk/threading/GameThreadWorker.hpp>
#include <sdk/UGameplayStatics.hpp>
#include <sdk/APlayerController.hpp>
#include <sdk/APlayerCameraManager.hpp>
#include <sdk/UEngine.hpp>
#include <sdk/UClass.hpp>
#include <sdk/UFunction.hpp>
#include <sdk/FName.hpp>
#include <sdk/FBoolProperty.hpp>
#include <sdk/FStructProperty.hpp>
#include <sdk/TArray.hpp>
#include <sdk/UObjectArray.hpp>
#include <sdk/Utility.hpp>

#include <tracy/Tracy.hpp>
#include "utility/SupportDiagnostics.hpp"
#include "utility/SceneStateImagePages.hpp"
#include "utility/BuildIdentity.hpp"
#include "utility/PacingRecorder.hpp"
#include "utility/PacingRecorderJson.hpp"
#include "utility/SupportHealth.hpp"

#include "Framework.hpp"
#include "frameworkConfig.hpp"

#include "utility/Logging.hpp"

#include "VR.hpp"
#include "vr/UECompatibility.hpp"
#include "vr/GalacticRacerPanini.hpp"
#include "vr/GalacticRacerLetterboxing.hpp"
#include "vr/Stalker2NativePolicy.hpp"
#include "UObjectHook.hpp"
#include "GameSpecific.hpp"
#include "vr/ProSpiProfiles.hpp"
#include <charconv>
#include "vr/KtjLOpenXRFactory.hpp"

#if defined(UEVR_ENABLE_QUAD_VIEWS)
#include "PluginLoader.hpp"
#include <QuadEngine.hpp>
#include <QuadShadow52.hpp>
#endif

namespace {
bool is_stalker2_executable_cached();
bool is_dune_awakening_executable_cached();

// Only copies from a live game's native player callback. Unlike IsBadReadPtr,
// this cannot turn a cached page check into authority over a later allocation.
bool read_prospi_player_bytes(uintptr_t address, void* out, size_t size) noexcept {
    if (address < 0x10000 || !size || address > 0x0000800000000000ull-size) { return false; }
    __try { std::memcpy(out, reinterpret_cast<const void*>(address), size); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}

std::shared_ptr<VR>& VR::get() {
    //static std::shared_ptr<VR> instance = std::make_shared<VR>();
    return g_framework->vr();
}

VR::~VR() {
    uevr::dispatch_movie::shutdown();
    shutdown_native_openxr_async_wait_worker();
    uevr::swgr_panini::shutdown();
    uevr::swgr_letterbox::shutdown();
    restore_prospi_frame_pace_override();
    restore_1666amsterdam_native_postprocess_cvars();
    restore_daysgone_gbuffer_cvar();
    stop_hitch_snapshot_writer();
}

bool VR::on_openxr_resolution_scale_changed(
    uint32_t old_width,
    uint32_t old_height,
    uint32_t new_width,
    uint32_t new_height) {
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (m_openxr && m_openxr->quad && !m_openxr->quad->begin_native_resize()) { return false; }
#endif
    bool ue57_invalidated = false;

    if (m_fake_stereo_hook != nullptr) {
        ue57_invalidated = m_fake_stereo_hook->invalidate_ue57_resolution_dependent_state(old_width, old_height, new_width, new_height);
    }

    struct OpenXRResolutionReconfigurePolicy {
        bool live_allowed{false};
        std::string version{"0.00"};
        const char* reason{"unknown_version"};
    };

    const auto legacy_live_policy = []() {
        static const auto result = []() {
            if (sdk::get_engine_version().major == 6) {
                const auto& profile = uevr::compat::get();
                return OpenXRResolutionReconfigurePolicy{
                    .live_allowed = profile.supports_live_openxr_resize,
                    .version = utility::narrow(sdk::format_engine_version(profile.version, true)),
                    .reason = "ue6_source_profile"
                };
            }
            const auto disk_version = sdk::get_file_version_info();
            const auto str_version = utility::narrow(sdk::search_for_version(utility::get_executable()).value_or(L"0.00"));

            if (str_version != "0.00") {
                const auto live_allowed =
                    str_version.starts_with("4.27") ||
                    str_version.starts_with("5.3") ||
                    str_version.starts_with("5.4") ||
                    str_version.starts_with("5.5") ||
                    str_version.starts_with("5.6") ||
                    str_version.starts_with("5.7") ||
                    str_version.starts_with("5.8") ||
                    str_version.starts_with("5.9");

                return OpenXRResolutionReconfigurePolicy{
                    .live_allowed = live_allowed,
                    .version = str_version,
                    .reason = live_allowed ? "legacy_safe_band" : "blocked_ue50_52_or_unknown"
                };
            }

            const auto major = (disk_version.dwFileVersionMS >> 16) & 0xFFFF;
            const auto minor = disk_version.dwFileVersionMS & 0xFFFF;
            const auto live_allowed = (major == 4 && minor == 27) || (major == 5 && minor >= 3);
            std::ostringstream version{};
            version << "file_version_" << major << "." << minor;

            return OpenXRResolutionReconfigurePolicy{
                .live_allowed = live_allowed,
                .version = version.str(),
                .reason = live_allowed ? "legacy_safe_file_version_band" : "blocked_file_version"
            };
        }();

        return result;
    }();

    if (!ue57_invalidated && !legacy_live_policy.live_allowed) {
        if (is_stalker2_executable_cached()) {
            SPDLOG_WARN(
                "[Stalker2][OpenXR] Live resolution-scale reconfigure is intentionally disabled for UE5.1/Stalker2; saved value will apply after reinject/restart [{}x{}]->[{}x{}]",
                old_width,
                old_height,
                new_width,
                new_height);
        } else {
            SPDLOG_WARN(
                "[OpenXR] Live resolution-scale reconfigure is disabled for this engine path; version={} reason={} saved value will apply after reinject/restart [{}x{}]->[{}x{}]",
                legacy_live_policy.version,
                legacy_live_policy.reason,
                old_width,
                old_height,
                new_width,
                new_height);
        }
        return false;
    }

    SPDLOG_INFO(
        "[OpenXR] Live resolution-scale reconfigure is allowed; version={} reason={} ue57_invalidated={} [{}x{}]->[{}x{}]",
        legacy_live_policy.version,
        ue57_invalidated ? "ue57_resolution_state_invalidated" : legacy_live_policy.reason,
        ue57_invalidated,
        old_width,
        old_height,
        new_width,
        new_height);

    if (m_fake_stereo_hook != nullptr) {
        m_fake_stereo_hook->set_should_recreate_textures(true);
    }

    if (m_openxr != nullptr && get_runtime() != nullptr && get_runtime()->is_openxr()) {
        m_openxr->prepare_resolution_scale_reconfigure(
            ue57_invalidated ? "ue57_resolution_scale_reconfigure" : "legacy_resolution_scale_reconfigure");
    }

    reinitialize_renderer();
    return true;
}

namespace {
using json = nlohmann::json;

constexpr bool STALKER2_TRANSITION_OPENXR_DEFERS_ENABLED = false;

int64_t hitch_age_ms(std::chrono::steady_clock::time_point now, std::chrono::steady_clock::time_point then) {
    if (then.time_since_epoch().count() == 0) {
        return -1;
    }

    return std::chrono::duration_cast<std::chrono::milliseconds>(now - then).count();
}

int64_t steady_clock_ms(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
}

struct alignas(16) ProSpiWorldCullUniformBuffer {
    std::array<std::array<float, 4>, 8> min_z{};
    std::array<std::array<float, 4>, 8> max_z{};
    std::array<float, 16> view_projection_matrix{};
    std::array<float, 2> cot_fov{};
    float near_z{};
    float lod_slope{};
    float lod_bias{};
    float offset_y{};
    uint32_t num_instances{};
    uint32_t num_views{};
    uint32_t num_lods{};
    uint32_t state_mask{};
    uint32_t state_condition{};
    uint32_t padding_16c{};
    std::array<float, 3> light_source{};
    uint32_t current_bone_page{};
};

static_assert(sizeof(ProSpiWorldCullUniformBuffer) == 0x180);
static_assert(offsetof(ProSpiWorldCullUniformBuffer, view_projection_matrix) == 0x100);
static_assert(offsetof(ProSpiWorldCullUniformBuffer, cot_fov) == 0x140);
static_assert(offsetof(ProSpiWorldCullUniformBuffer, lod_slope) == 0x14c);
static_assert(offsetof(ProSpiWorldCullUniformBuffer, lod_bias) == 0x150);
static_assert(offsetof(ProSpiWorldCullUniformBuffer, num_instances) == 0x158);
static_assert(offsetof(ProSpiWorldCullUniformBuffer, num_lods) == 0x160);
static_assert(offsetof(ProSpiWorldCullUniformBuffer, current_bone_page) == 0x17c);

const char* get_prospi_game_variant_name() {
    static const auto variant = []() -> const char* {
        const auto module_path = utility::get_module_pathw(utility::get_executable());
        if (!module_path) {
            return "ProSpi family";
        }

        const auto lowered = uevr::games::lowercase_path(*module_path);
        if (lowered.find(L"ebaseball pro spirit") != std::wstring::npos) {
            return "eBaseball PRO SPIRIT";
        }

        if (lowered.find(L"prospi_2024") != std::wstring::npos ||
            lowered.find(L"professional baseball spirits") != std::wstring::npos)
        {
            return "Professional Baseball Spirits 2024-2025";
        }

        return "ProSpi family";
    }();

    return variant;
}

bool is_ebaseball_pro_spirit_variant() {
    static const auto is_ebaseball = []() {
        const auto module_path = utility::get_module_pathw(utility::get_executable());
        if (!module_path) {
            return false;
        }

        const auto lowered = uevr::games::lowercase_path(*module_path);
        return lowered.find(L"ebaseball pro spirit") != std::wstring::npos;
    }();

    return is_ebaseball;
}

bool is_plausible_prospi_world_cull_uniform(const ProSpiWorldCullUniformBuffer& uniform) {
    constexpr float MAX_REASONABLE_COT_FOV = 1.0e6f;
    constexpr uint32_t MAX_REASONABLE_INSTANCES = 10'000'000;
    constexpr uint32_t MAX_REASONABLE_LODS = 256;

    return uniform.num_views >= 1 &&
           uniform.num_views <= uniform.min_z.size() &&
           uniform.num_instances <= MAX_REASONABLE_INSTANCES &&
           uniform.num_lods <= MAX_REASONABLE_LODS &&
           std::isfinite(uniform.cot_fov[0]) &&
           std::isfinite(uniform.cot_fov[1]) &&
           std::isfinite(uniform.lod_slope) &&
           std::isfinite(uniform.lod_bias) &&
           std::abs(uniform.cot_fov[0]) <= MAX_REASONABLE_COT_FOV &&
           std::abs(uniform.cot_fov[1]) <= MAX_REASONABLE_COT_FOV &&
           std::abs(uniform.lod_slope) <= MAX_REASONABLE_COT_FOV &&
           std::abs(uniform.lod_bias) <= MAX_REASONABLE_COT_FOV;
}

std::string hitch_timestamp_suffix() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    localtime_s(&tm, &time);

    std::ostringstream out{};
    out << std::put_time(&tm, "%Y%m%d_%H%M%S");
    return out.str();
}

bool is_ue_5_7_or_newer_for_ui_layer_pose() {
    if (sdk::get_engine_version().major == 6) { return uevr::compat::get().supports_ui_layer_pose; }
    static const auto result = []() {
        const auto disk_version = sdk::get_file_version_info();
        const auto str_version = utility::narrow(sdk::search_for_version(utility::get_executable()).value_or(L"0.00"));

        if (str_version != "0.00") {
            return str_version.starts_with("5.7") || str_version.starts_with("5.8") || str_version.starts_with("5.9");
        }

        return disk_version.dwFileVersionMS >= 0x50007;
    }();

    return result;
}

double quat_delta_degrees(const glm::quat& a, const glm::quat& b) {
    const auto dot = std::clamp(std::abs(glm::dot(glm::normalize(a), glm::normalize(b))), 0.0f, 1.0f);
    return (double)glm::degrees(2.0f * std::acos(dot));
}

bool is_stalker2_executable_cached() {
    static const bool is_stalker2 = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        return exe_path && uevr::games::is_stalker2_executable_path(*exe_path);
    }();

    return is_stalker2;
}

bool is_stalker2_legacy_ue51_runtime_cached() {
    static const bool result = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        if (!exe_path) {
            return false;
        }

        const auto detected_version = sdk::search_for_version(utility::get_executable()).value_or(L"0.00");
        const auto file_version = sdk::get_file_version_info();
        return uevr::games::is_stalker2_legacy_ue51_runtime(
            *exe_path,
            detected_version,
            file_version.dwFileVersionMS);
    }();

    return result;
}

bool stalker2_native_fix_requires_same_pass_cached() {
    static const bool result = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        if (!exe_path) {
            return false;
        }

        const auto detected_version = sdk::search_for_version(utility::get_executable()).value_or(L"0.00");
        const auto file_version = sdk::get_file_version_info();
        return uevr::games::stalker2_native_fix_requires_same_pass(
            *exe_path,
            detected_version,
            file_version.dwFileVersionMS);
    }();

    return result;
}

bool is_dune_awakening_executable_cached() {
    static const bool is_dune = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        return uevr::games::dune_experimental_rendering_enabled &&
               exe_path && uevr::games::is_dune_awakening_executable_path(*exe_path);
    }();

    return is_dune;
}

bool is_dead_island_2_ue425_executable_cached() {
    static const bool result = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        if (!exe_path) {
            return false;
        }

        const auto lowered = uevr::games::lowercase_path(*exe_path);
        const bool matching_executable =
            lowered.ends_with(L"\\deadisland-win64-shipping.exe") ||
            lowered.ends_with(L"/deadisland-win64-shipping.exe") ||
            lowered == L"deadisland-win64-shipping.exe";

        if (!matching_executable) {
            return false;
        }

        const auto version = sdk::get_file_version_info();
        return HIWORD(version.dwFileVersionMS) == 4 &&
            LOWORD(version.dwFileVersionMS) == 25;
    }();

    return result;
}

bool is_everspace2_executable_cached() {
    static const bool is_everspace2 = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        return exe_path && uevr::games::is_everspace2_executable_path(*exe_path);
    }();

    return is_everspace2;
}

bool is_directive8020_executable_cached() {
    static const bool is_directive8020 = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        if (!exe_path) {
            return false;
        }

        auto lowered = *exe_path;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](wchar_t c) {
            return (wchar_t)std::towlower(c);
        });

        return lowered.find(L"directive8020") != std::wstring::npos;
    }();

    return is_directive8020;
}

bool should_defer_game_specific_very_late_openxr_wait(const VRRuntime* runtime, bool is_d3d12) {
    if (runtime == nullptr || !is_d3d12 || !runtime->is_openxr()) {
        return false;
    }

    const auto game_needs_deferred_wait =
        is_stalker2_legacy_ue51_runtime_cached() ||
        is_dune_awakening_executable_cached();

    if (!game_needs_deferred_wait) {
        return false;
    }

    // Some D3D12 titles stall if VERY_LATE xrWaitFrame is held across a
    // gameplay-load/render handoff. After valid poses exist, let D3D12 copy/submit
    // own wait/begin/end so the frame loop stays local to the actual HMD submit.
    return runtime->got_first_sync && runtime->got_first_valid_poses;
}

struct GameFovResolver {
    int32_t read_camera_cache_offset{-1};
    int32_t camera_cache_offset{-1};
    int32_t last_frame_camera_cache_offset{-1};
    int32_t camera_cache_private_offset{-1};
    int32_t last_frame_camera_cache_private_offset{-1};
    int32_t pov_offset{-1};
    int32_t fov_offset{-1};
    int32_t location_offset{-1};
    int32_t rotation_offset{-1};
    int32_t default_fov_offset{-1};
    int32_t aspect_ratio_offset{-1};
    int32_t overscan_resolution_fraction_offset{-1};
    int32_t crop_fraction_offset{-1};
    int32_t default_aspect_ratio_offset{-1};
    sdk::FBoolProperty* constrain_aspect_ratio_property{nullptr};
    sdk::FBoolProperty* default_constrain_aspect_ratio_property{nullptr};
    bool attempted{false};
    bool valid{false};
};

GameFovResolver g_game_fov_resolver{};

bool is_ue418_executable() {
    static const auto result = []() {
        const auto version = sdk::search_for_version(utility::get_executable()).value_or(L"");
        return version.starts_with(L"4.18");
    }();

    return result;
}

enum class ProSpiCameraPreset : int32_t {
    None = 0,
    GameplayBehindPlate,
    HomePlateWaistHigh,
    HomePlateWaistHighReverse,
    BehindPlateWideTelephoto,
    BehindPlateElevatedSweep,
    OpeningAerialTelephoto,
    TVBroadcast,
    PlateHighTelephoto,
    HomePlateOverheadTelephoto,
    CenterFieldTelephoto,
    CenterFieldHighTelephoto,
    OffsetCenterFieldTelephoto,
    DeepOutfieldTelephoto,
    HomePlateSkyAerial,
    UpperDeckTelephoto,
    UpperDeckHomeSkyTelephoto,
    ThirdBaseTelephoto,
    ThirdBaseRelayLow,
    ThirdBaseOutfieldLineLow,
    ThirdBaseFoulTerritoryLow,
    ThirdBaseCornerLow,
    ThirdBaseWideTelephoto,
    FirstBaseTelephoto,
    FirstBaseWideTelephoto,
    FirstBaseOutfieldLineLow,
    FirstBaseCornerLow,
    FirstBaseInfieldLow,
    LowInfieldSideCloseUp,
    BackstopHighTelephoto,
    RightFieldCornerTelephoto,
    RightFieldLineTelephoto,
    RightCenterFieldTelephoto,
    GenericTelephoto,
};

enum class ProSpiCameraSafetyZone : int32_t {
    None,
    FieldFloor,
    BaselineDugout,
    StandCrowd,
    OutfieldLow
};

enum class ProSpiPlayCameraMode : int32_t {
    Unknown,
    PitchBatterView,
    TelephotoBaseline,
    CrowdStandRisk,
    BallFollow,
    ReplayCutscene,
    AerialEstablishing
};

enum class ProSpiAutoCameraSource : int32_t {
    None,
    ObserveOnly,
    RuleAssist,
    LearnedNearest,
    ExactCalibration
};

enum class ProSpiCrowdCullingTriageMode : int32_t {
    Off,
    OcclusionQueries,
    HZBOcclusion,
    PrecomputedVisibility,
    CullDistance,
    FoliageCulling,
    InstanceCulling,
    CombinedSafe,
};

const char* get_prospi_camera_preset_name(ProSpiCameraPreset preset) {
    switch (preset) {
    case ProSpiCameraPreset::GameplayBehindPlate:
        return "ProSpi: Gameplay Behind Plate";
    case ProSpiCameraPreset::HomePlateWaistHigh:
        return "ProSpi: Home Plate Waist High";
    case ProSpiCameraPreset::HomePlateWaistHighReverse:
        return "ProSpi: Home Plate Waist High Reverse";
    case ProSpiCameraPreset::BehindPlateWideTelephoto:
        return "ProSpi: Behind Plate Wide Telephoto";
    case ProSpiCameraPreset::BehindPlateElevatedSweep:
        return "ProSpi: Behind Plate Elevated Sweep";
    case ProSpiCameraPreset::OpeningAerialTelephoto:
        return "ProSpi: Opening Aerial Telephoto";
    case ProSpiCameraPreset::TVBroadcast:
        return "ProSpi: TV Broadcast";
    case ProSpiCameraPreset::PlateHighTelephoto:
        return "ProSpi: High Plate Telephoto";
    case ProSpiCameraPreset::HomePlateOverheadTelephoto:
        return "ProSpi: Home Plate Overhead Telephoto";
    case ProSpiCameraPreset::CenterFieldTelephoto:
        return "ProSpi: Center Field Telephoto";
    case ProSpiCameraPreset::CenterFieldHighTelephoto:
        return "ProSpi: Center Field High Telephoto";
    case ProSpiCameraPreset::OffsetCenterFieldTelephoto:
        return "ProSpi: Offset Center Field Telephoto";
    case ProSpiCameraPreset::DeepOutfieldTelephoto:
        return "ProSpi: Deep Outfield Telephoto";
    case ProSpiCameraPreset::HomePlateSkyAerial:
        return "ProSpi: Home Plate Sky Aerial";
    case ProSpiCameraPreset::UpperDeckTelephoto:
        return "ProSpi: Upper Deck Third Base Telephoto";
    case ProSpiCameraPreset::UpperDeckHomeSkyTelephoto:
        return "ProSpi: Upper Deck Home Sky Telephoto";
    case ProSpiCameraPreset::ThirdBaseTelephoto:
        return "ProSpi: Third Base Line Telephoto";
    case ProSpiCameraPreset::ThirdBaseRelayLow:
        return "ProSpi: Third Base Relay Low";
    case ProSpiCameraPreset::ThirdBaseOutfieldLineLow:
        return "ProSpi: Third Base Outfield Line Low";
    case ProSpiCameraPreset::ThirdBaseFoulTerritoryLow:
        return "ProSpi: Third Base Foul Territory Low";
    case ProSpiCameraPreset::ThirdBaseCornerLow:
        return "ProSpi: Third Base Corner Low";
    case ProSpiCameraPreset::ThirdBaseWideTelephoto:
        return "ProSpi: Third Base Wide Telephoto";
    case ProSpiCameraPreset::FirstBaseTelephoto:
        return "ProSpi: First Base Line Telephoto";
    case ProSpiCameraPreset::FirstBaseWideTelephoto:
        return "ProSpi: First Base Wide Telephoto";
    case ProSpiCameraPreset::FirstBaseOutfieldLineLow:
        return "ProSpi: First Base Outfield Line Low";
    case ProSpiCameraPreset::FirstBaseCornerLow:
        return "ProSpi: First Base Corner Low";
    case ProSpiCameraPreset::FirstBaseInfieldLow:
        return "ProSpi: First Base Infield Low";
    case ProSpiCameraPreset::LowInfieldSideCloseUp:
        return "ProSpi: Low Infield Side Close-Up";
    case ProSpiCameraPreset::BackstopHighTelephoto:
        return "ProSpi: Backstop High Telephoto";
    case ProSpiCameraPreset::RightFieldCornerTelephoto:
        return "ProSpi: Right Field Corner Telephoto";
    case ProSpiCameraPreset::RightFieldLineTelephoto:
        return "ProSpi: Right Field Line Telephoto";
    case ProSpiCameraPreset::RightCenterFieldTelephoto:
        return "ProSpi: Right Center Field Telephoto";
    case ProSpiCameraPreset::GenericTelephoto:
        return "ProSpi: Generic Telephoto";
    case ProSpiCameraPreset::None:
    default:
        return "None";
    }
}

const char* get_prospi_camera_safety_zone_name(int32_t zone) {
    switch ((ProSpiCameraSafetyZone)zone) {
    case ProSpiCameraSafetyZone::FieldFloor:
        return "Field Floor";
    case ProSpiCameraSafetyZone::BaselineDugout:
        return "Baseline/Dugout";
    case ProSpiCameraSafetyZone::StandCrowd:
        return "Stand/Crowd";
    case ProSpiCameraSafetyZone::OutfieldLow:
        return "Outfield Low";
    case ProSpiCameraSafetyZone::None:
    default:
        return "None";
    }
}

const char* get_prospi_play_camera_mode_name(int32_t mode) {
    switch ((ProSpiPlayCameraMode)mode) {
    case ProSpiPlayCameraMode::PitchBatterView:
        return "Pitch/Batter View";
    case ProSpiPlayCameraMode::TelephotoBaseline:
        return "Telephoto Baseline";
    case ProSpiPlayCameraMode::CrowdStandRisk:
        return "Crowd/Stand Risk";
    case ProSpiPlayCameraMode::BallFollow:
        return "Ball Follow";
    case ProSpiPlayCameraMode::ReplayCutscene:
        return "Replay/Cutscene";
    case ProSpiPlayCameraMode::AerialEstablishing:
        return "Aerial/Establishing";
    case ProSpiPlayCameraMode::Unknown:
    default:
        return "Unknown";
    }
}

const char* get_prospi_auto_camera_source_name(int32_t source) {
    switch ((ProSpiAutoCameraSource)source) {
    case ProSpiAutoCameraSource::ObserveOnly:
        return "Observe Only";
    case ProSpiAutoCameraSource::RuleAssist:
        return "Rule Assist";
    case ProSpiAutoCameraSource::LearnedNearest:
        return "Learned Nearest";
    case ProSpiAutoCameraSource::ExactCalibration:
        return "Exact Calibration";
    case ProSpiAutoCameraSource::None:
    default:
        return "None";
    }
}

const char* get_prospi_crowd_culling_triage_mode_name(int32_t mode) {
    switch ((ProSpiCrowdCullingTriageMode)mode) {
    case ::ProSpiCrowdCullingTriageMode::OcclusionQueries:
        return "Disable Occlusion Queries";
    case ::ProSpiCrowdCullingTriageMode::HZBOcclusion:
        return "Disable HZB Occlusion";
    case ::ProSpiCrowdCullingTriageMode::PrecomputedVisibility:
        return "Disable Precomputed Visibility";
    case ::ProSpiCrowdCullingTriageMode::CullDistance:
        return "Relax Cull Distance";
    case ::ProSpiCrowdCullingTriageMode::FoliageCulling:
        return "Relax Foliage Culling";
    case ::ProSpiCrowdCullingTriageMode::InstanceCulling:
        return "Disable Instance/GPU Culling";
    case ::ProSpiCrowdCullingTriageMode::CombinedSafe:
        return "Combined UE4 Conservative";
    case ::ProSpiCrowdCullingTriageMode::Off:
    default:
        return "Off / Restore";
    }
}

constexpr auto get_prospi_camera_preset_choices() {
    return std::array{
        ProSpiCameraPreset::None,
        ProSpiCameraPreset::GameplayBehindPlate,
        ProSpiCameraPreset::HomePlateWaistHigh,
        ProSpiCameraPreset::HomePlateWaistHighReverse,
        ProSpiCameraPreset::BehindPlateWideTelephoto,
        ProSpiCameraPreset::BehindPlateElevatedSweep,
        ProSpiCameraPreset::OpeningAerialTelephoto,
        ProSpiCameraPreset::TVBroadcast,
        ProSpiCameraPreset::PlateHighTelephoto,
        ProSpiCameraPreset::HomePlateOverheadTelephoto,
        ProSpiCameraPreset::CenterFieldTelephoto,
        ProSpiCameraPreset::CenterFieldHighTelephoto,
        ProSpiCameraPreset::OffsetCenterFieldTelephoto,
        ProSpiCameraPreset::DeepOutfieldTelephoto,
        ProSpiCameraPreset::HomePlateSkyAerial,
        ProSpiCameraPreset::UpperDeckTelephoto,
        ProSpiCameraPreset::UpperDeckHomeSkyTelephoto,
        ProSpiCameraPreset::ThirdBaseTelephoto,
        ProSpiCameraPreset::ThirdBaseRelayLow,
        ProSpiCameraPreset::ThirdBaseOutfieldLineLow,
        ProSpiCameraPreset::ThirdBaseFoulTerritoryLow,
        ProSpiCameraPreset::ThirdBaseCornerLow,
        ProSpiCameraPreset::ThirdBaseWideTelephoto,
        ProSpiCameraPreset::FirstBaseTelephoto,
        ProSpiCameraPreset::FirstBaseWideTelephoto,
        ProSpiCameraPreset::FirstBaseOutfieldLineLow,
        ProSpiCameraPreset::FirstBaseCornerLow,
        ProSpiCameraPreset::FirstBaseInfieldLow,
        ProSpiCameraPreset::LowInfieldSideCloseUp,
        ProSpiCameraPreset::BackstopHighTelephoto,
        ProSpiCameraPreset::RightFieldCornerTelephoto,
        ProSpiCameraPreset::RightFieldLineTelephoto,
        ProSpiCameraPreset::RightCenterFieldTelephoto,
        ProSpiCameraPreset::GenericTelephoto
    };
}

int prospi_preset_index(ProSpiCameraPreset preset) {
    const auto choices = get_prospi_camera_preset_choices();
    for (int i = 0; i < (int)choices.size(); ++i) {
        if (choices[i] == preset) {
            return i;
        }
    }

    return 0;
}

std::optional<ProSpiCameraPreset> prospi_preset_from_name(std::string_view name) {
    const auto choices = get_prospi_camera_preset_choices();
    for (const auto preset : choices) {
        if (name == get_prospi_camera_preset_name(preset)) {
            return preset;
        }
    }

    return std::nullopt;
}

ProSpiCameraPreset prospi_preset_from_value(int32_t value) {
    const auto choices = get_prospi_camera_preset_choices();
    for (const auto preset : choices) {
        if ((int32_t)preset == value) {
            return preset;
        }
    }

    return ProSpiCameraPreset::None;
}

bool are_prospi_presets_in_same_sticky_family(ProSpiCameraPreset a, ProSpiCameraPreset b) {
    if (a == b) {
        return true;
    }

    const auto in_behind_plate = [](ProSpiCameraPreset preset) {
        return preset == ProSpiCameraPreset::BehindPlateWideTelephoto ||
               preset == ProSpiCameraPreset::BehindPlateElevatedSweep ||
               preset == ProSpiCameraPreset::PlateHighTelephoto ||
               preset == ProSpiCameraPreset::HomePlateOverheadTelephoto ||
               preset == ProSpiCameraPreset::BackstopHighTelephoto;
    };
    const auto in_center_outfield = [](ProSpiCameraPreset preset) {
        return preset == ProSpiCameraPreset::CenterFieldTelephoto ||
               preset == ProSpiCameraPreset::CenterFieldHighTelephoto ||
               preset == ProSpiCameraPreset::OffsetCenterFieldTelephoto ||
               preset == ProSpiCameraPreset::DeepOutfieldTelephoto ||
               preset == ProSpiCameraPreset::RightCenterFieldTelephoto;
    };
    const auto in_first_base = [](ProSpiCameraPreset preset) {
        return preset == ProSpiCameraPreset::FirstBaseTelephoto ||
               preset == ProSpiCameraPreset::FirstBaseWideTelephoto ||
               preset == ProSpiCameraPreset::FirstBaseOutfieldLineLow ||
               preset == ProSpiCameraPreset::FirstBaseCornerLow ||
               preset == ProSpiCameraPreset::FirstBaseInfieldLow ||
               preset == ProSpiCameraPreset::RightFieldCornerTelephoto ||
               preset == ProSpiCameraPreset::RightFieldLineTelephoto;
    };
    const auto in_third_base = [](ProSpiCameraPreset preset) {
        return preset == ProSpiCameraPreset::ThirdBaseTelephoto ||
               preset == ProSpiCameraPreset::ThirdBaseRelayLow ||
               preset == ProSpiCameraPreset::ThirdBaseOutfieldLineLow ||
               preset == ProSpiCameraPreset::ThirdBaseFoulTerritoryLow ||
               preset == ProSpiCameraPreset::ThirdBaseCornerLow ||
               preset == ProSpiCameraPreset::ThirdBaseWideTelephoto;
    };

    return (in_behind_plate(a) && in_behind_plate(b)) ||
           (in_center_outfield(a) && in_center_outfield(b)) ||
           (in_first_base(a) && in_first_base(b)) ||
           (in_third_base(a) && in_third_base(b));
}

bool is_specific_prospi_preset(ProSpiCameraPreset preset) {
    return preset != ProSpiCameraPreset::None && preset != ProSpiCameraPreset::GenericTelephoto;
}

float normalize_angle_delta(float a, float b) {
    auto delta = std::fmod(a - b, 360.0f);
    if (delta > 180.0f) {
        delta -= 360.0f;
    } else if (delta < -180.0f) {
        delta += 360.0f;
    }

    return std::abs(delta);
}

float get_prospi_sticky_location_tolerance(ProSpiCameraPreset preset) {
    switch (preset) {
    case ProSpiCameraPreset::OpeningAerialTelephoto:
        return 35000.0f;
    case ProSpiCameraPreset::TVBroadcast:
        return 2500.0f;
    case ProSpiCameraPreset::CenterFieldTelephoto:
    case ProSpiCameraPreset::CenterFieldHighTelephoto:
    case ProSpiCameraPreset::OffsetCenterFieldTelephoto:
    case ProSpiCameraPreset::RightCenterFieldTelephoto:
        return 2500.0f;
    case ProSpiCameraPreset::HomePlateSkyAerial:
        return 2200.0f;
    case ProSpiCameraPreset::BehindPlateElevatedSweep:
        return 3200.0f;
    case ProSpiCameraPreset::ThirdBaseRelayLow:
    case ProSpiCameraPreset::ThirdBaseOutfieldLineLow:
    case ProSpiCameraPreset::ThirdBaseFoulTerritoryLow:
    case ProSpiCameraPreset::ThirdBaseCornerLow:
    case ProSpiCameraPreset::FirstBaseOutfieldLineLow:
    case ProSpiCameraPreset::FirstBaseCornerLow:
        return 1800.0f;
    case ProSpiCameraPreset::HomePlateOverheadTelephoto:
    case ProSpiCameraPreset::BackstopHighTelephoto:
        return 1800.0f;
    case ProSpiCameraPreset::GameplayBehindPlate:
    case ProSpiCameraPreset::HomePlateWaistHigh:
    case ProSpiCameraPreset::HomePlateWaistHighReverse:
    case ProSpiCameraPreset::LowInfieldSideCloseUp:
        return 1400.0f;
    default:
        return 2000.0f;
    }
}

bool should_keep_prospi_sticky_preset(
    ProSpiCameraPreset sticky_preset,
    const glm::vec3& sticky_location,
    const glm::vec3& sticky_rotation,
    float sticky_raw_fov,
    ProSpiCameraPreset candidate_preset,
    const glm::vec3& candidate_location,
    const glm::vec3& candidate_rotation,
    float candidate_raw_fov
) {
    if (sticky_preset == ProSpiCameraPreset::None) {
        return false;
    }

    if (candidate_preset == sticky_preset) {
        return true;
    }

    if (candidate_preset != ProSpiCameraPreset::None &&
        candidate_preset != ProSpiCameraPreset::GenericTelephoto &&
        !are_prospi_presets_in_same_sticky_family(sticky_preset, candidate_preset)) {
        return false;
    }

    const auto location_delta = glm::distance(candidate_location, sticky_location);
    const auto yaw_delta = normalize_angle_delta(candidate_rotation.y, sticky_rotation.y);
    const auto pitch_delta = std::abs(candidate_rotation.x - sticky_rotation.x);
    const auto fov_delta = std::abs(candidate_raw_fov - sticky_raw_fov);

    return location_delta <= get_prospi_sticky_location_tolerance(sticky_preset) &&
           yaw_delta <= 22.5f &&
           pitch_delta <= 12.5f &&
           fov_delta <= 18.0f;
}

bool is_prospi_nontelephoto_preset(ProSpiCameraPreset preset) {
    switch (preset) {
    case ProSpiCameraPreset::GameplayBehindPlate:
    case ProSpiCameraPreset::HomePlateWaistHigh:
    case ProSpiCameraPreset::HomePlateWaistHighReverse:
    case ProSpiCameraPreset::BehindPlateWideTelephoto:
    case ProSpiCameraPreset::BehindPlateElevatedSweep:
    case ProSpiCameraPreset::ThirdBaseOutfieldLineLow:
    case ProSpiCameraPreset::ThirdBaseFoulTerritoryLow:
    case ProSpiCameraPreset::FirstBaseOutfieldLineLow:
    case ProSpiCameraPreset::FirstBaseInfieldLow:
    case ProSpiCameraPreset::LowInfieldSideCloseUp:
        return true;
    default:
        return false;
    }
}

bool is_prospi_home_plate_pitch_view(
    const glm::vec3& location,
    const glm::vec3& rotation,
    ProSpiCameraPreset preset,
    float raw_fov
) {
    switch (preset) {
    case ProSpiCameraPreset::GameplayBehindPlate:
    case ProSpiCameraPreset::HomePlateWaistHigh:
    case ProSpiCameraPreset::HomePlateWaistHighReverse:
        return true;
    default:
        break;
    }

    const auto plate_family =
        preset == ProSpiCameraPreset::BehindPlateWideTelephoto ||
        preset == ProSpiCameraPreset::BehindPlateElevatedSweep ||
        preset == ProSpiCameraPreset::PlateHighTelephoto ||
        preset == ProSpiCameraPreset::HomePlateOverheadTelephoto ||
        preset == ProSpiCameraPreset::BackstopHighTelephoto;
    const auto near_home_plate =
        std::abs(location.x) <= 1500.0f &&
        location.y >= -750.0f &&
        location.y <= (plate_family ? 3500.0f : 2250.0f);
    const auto looking_from_plate = normalize_angle_delta(rotation.y, -90.0f) <= (plate_family ? 30.0f : 25.0f);
    return near_home_plate && looking_from_plate && raw_fov >= (plate_family ? 15.0f : 18.0f);
}

constexpr float prospi_outfield_pan_focus = 6500.0f;

float get_prospi_outfield_ball_follow_min_dolly(float raw_fov) {
    if (raw_fov > 35.0f) {
        return 4400.0f;
    }

    if (raw_fov > 20.0f) {
        return 5500.0f;
    }

    if (raw_fov > 8.0f) {
        return prospi_outfield_pan_focus;
    }

    // ProSpi's ultra-telephoto outfield/gameplay cameras report tiny raw FOVs.
    // Keep enough dolly to face home, but avoid the large vertical safety lift
    // that makes center/deep outfield shots feel floaty.
    return 7600.0f;
}

float get_prospi_stand_crowd_preserved_dolly(float raw_fov) {
    if (raw_fov <= 5.0f) {
        return 4200.0f;
    }

    if (raw_fov <= 12.0f) {
        return 3800.0f;
    }

    return 3200.0f;
}

float get_prospi_outfield_safety_preserved_dolly(float raw_fov) {
    return std::max(2200.0f, get_prospi_outfield_ball_follow_min_dolly(raw_fov) * 0.55f);
}

bool is_prospi_field_floor_tracking_dolly_preserve_camera(
    const glm::vec3& location,
    const glm::vec3& rotation,
    float raw_fov,
    ProSpiCameraPreset preset
) {
    const auto shallow_side_follow =
        location.y >= -4500.0f &&
        location.y <= -1400.0f &&
        std::abs(location.x) <= 2200.0f &&
        std::abs(location.z) <= 1000.0f &&
        rotation.x >= -12.0f &&
        rotation.x <= 14.0f &&
        raw_fov <= 36.0f;

    if (!shallow_side_follow) {
        return false;
    }

    switch (preset) {
    case ProSpiCameraPreset::ThirdBaseWideTelephoto:
    case ProSpiCameraPreset::FirstBaseWideTelephoto:
    case ProSpiCameraPreset::ThirdBaseOutfieldLineLow:
    case ProSpiCameraPreset::FirstBaseOutfieldLineLow:
    case ProSpiCameraPreset::None:
    case ProSpiCameraPreset::GenericTelephoto:
        return true;
    default:
        return raw_fov <= 18.0f;
    }
}

float get_prospi_field_safety_preserved_dolly(
    ProSpiCameraPreset preset,
    float current_dolly,
    const glm::vec3& location,
    const glm::vec3& rotation,
    float raw_fov
) {
    switch (preset) {
    case ProSpiCameraPreset::PlateHighTelephoto:
    case ProSpiCameraPreset::LowInfieldSideCloseUp:
        return std::min(current_dolly, std::max(650.0f, current_dolly * 0.45f));
    default:
        break;
    }

    if (is_prospi_field_floor_tracking_dolly_preserve_camera(location, rotation, raw_fov, preset)) {
        return std::min(current_dolly, raw_fov >= 20.0f ? 3200.0f : 2800.0f);
    }

    return 0.0f;
}

float get_prospi_baseline_ball_follow_min_dolly(float raw_fov) {
    if (raw_fov >= 20.0f) {
        return 2800.0f;
    }

    if (raw_fov >= 12.0f) {
        return 3400.0f;
    }

    if (raw_fov >= 7.0f) {
        return 4200.0f;
    }

    return 4600.0f;
}

float get_prospi_baseline_telephoto_min_dolly(float raw_fov) {
    if (raw_fov <= 3.0f) {
        return 3000.0f;
    }

    if (raw_fov <= 8.0f) {
        return 2600.0f;
    }

    if (raw_fov <= 14.0f) {
        return 2200.0f;
    }

    return 1800.0f;
}

float get_prospi_baseline_telephoto_preserved_dolly(float raw_fov) {
    return std::max(1400.0f, get_prospi_baseline_telephoto_min_dolly(raw_fov) * 0.70f);
}

bool is_prospi_line_telephoto_perf_preset(ProSpiCameraPreset preset) {
    switch (preset) {
    case ProSpiCameraPreset::ThirdBaseTelephoto:
    case ProSpiCameraPreset::ThirdBaseRelayLow:
    case ProSpiCameraPreset::ThirdBaseOutfieldLineLow:
    case ProSpiCameraPreset::ThirdBaseFoulTerritoryLow:
    case ProSpiCameraPreset::ThirdBaseCornerLow:
    case ProSpiCameraPreset::ThirdBaseWideTelephoto:
    case ProSpiCameraPreset::FirstBaseTelephoto:
    case ProSpiCameraPreset::FirstBaseWideTelephoto:
    case ProSpiCameraPreset::FirstBaseOutfieldLineLow:
    case ProSpiCameraPreset::FirstBaseCornerLow:
    case ProSpiCameraPreset::FirstBaseInfieldLow:
    case ProSpiCameraPreset::RightFieldLineTelephoto:
        return true;
    default:
        return false;
    }
}

bool is_prospi_line_telephoto_perf_location(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    if (raw_fov > 32.0f || std::abs(location.z) > 900.0f) {
        return false;
    }

    const auto near_first_or_third_line = std::abs(location.x) >= 1800.0f && std::abs(location.y) <= 2600.0f;
    const auto low_outfield_line = std::abs(location.x) <= 1200.0f && std::abs(location.y) >= 3000.0f;
    const auto looking_along_line = std::abs(rotation.y) >= 35.0f || std::abs(rotation.y) <= 15.0f;

    return (near_first_or_third_line || low_outfield_line) && looking_along_line;
}

bool is_prospi_first_base_low_line_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    const auto first_base_low_location =
        location.x >= 1400.0f &&
        location.x <= 4800.0f &&
        location.y >= -1800.0f &&
        location.y <= 1600.0f &&
        std::abs(location.z) <= 1000.0f;
    const auto first_base_low_rotation =
        rotation.x >= -16.0f &&
        rotation.x <= 16.0f &&
        (rotation.y <= -95.0f || rotation.y >= 120.0f);

    return first_base_low_location && first_base_low_rotation && raw_fov <= 18.0f;
}

bool is_prospi_dugout_celebration_tracking_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    if (raw_fov > 24.0f ||
        std::abs(location.z) > 1200.0f ||
        location.y < -2500.0f ||
        location.y > 1800.0f ||
        rotation.x < -18.0f ||
        rotation.x > 16.0f) {
        return false;
    }

    const auto first_base_dugout_facing =
        location.x >= 1200.0f &&
        location.x <= 4200.0f &&
        (rotation.y >= 125.0f || rotation.y <= -170.0f);
    const auto first_base_reverse_celebration =
        location.x >= 1600.0f &&
        location.x <= 3200.0f &&
        location.y >= -1200.0f &&
        location.y <= 500.0f &&
        raw_fov <= 8.0f &&
        rotation.y >= -165.0f &&
        rotation.y <= -135.0f;
    const auto third_base_dugout_facing =
        location.x >= -4200.0f &&
        location.x <= -1200.0f &&
        rotation.y >= -45.0f &&
        rotation.y <= 75.0f;

    return first_base_dugout_facing || first_base_reverse_celebration || third_base_dugout_facing;
}

bool is_prospi_pre_celebration_line_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    if (raw_fov > 24.0f ||
        std::abs(location.z) > 900.0f ||
        location.y < -2200.0f ||
        location.y > 1200.0f ||
        rotation.x < -12.0f ||
        rotation.x > 12.0f) {
        return false;
    }

    const auto first_base_line =
        location.x >= 1300.0f &&
        location.x <= 3200.0f &&
        ((rotation.y >= -175.0f && rotation.y <= -120.0f) ||
         (rotation.y >= -115.0f && rotation.y <= -70.0f) ||
         (rotation.y >= 75.0f && rotation.y <= 110.0f));
    const auto third_base_line =
        location.x >= -3200.0f &&
        location.x <= -1300.0f &&
        raw_fov <= 12.0f &&
        rotation.y >= -115.0f &&
        rotation.y <= -45.0f;

    return first_base_line || third_base_line;
}

bool is_prospi_close_cutscene_focus_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    if (raw_fov < 8.0f ||
        raw_fov > 36.0f ||
        std::abs(location.z) > 1200.0f ||
        rotation.x < -30.0f ||
        rotation.x > 16.0f) {
        return false;
    }

    const auto home_side_close =
        std::abs(location.x) <= 1800.0f &&
        location.y >= -2800.0f &&
        location.y <= 1800.0f &&
        rotation.y >= 25.0f &&
        rotation.y <= 65.0f;
    const auto infield_reverse_close =
        location.x >= 500.0f &&
        location.x <= 2200.0f &&
        location.y >= -200.0f &&
        location.y <= 1700.0f &&
        rotation.y >= -155.0f &&
        rotation.y <= -125.0f &&
        raw_fov >= 26.0f;
    const auto home_reverse_close =
        std::abs(location.x) <= 1000.0f &&
        location.y >= -1200.0f &&
        location.y <= 500.0f &&
        rotation.x >= -5.0f &&
        rotation.x <= 12.0f &&
        raw_fov <= 24.0f &&
        rotation.y >= 115.0f &&
        rotation.y <= 140.0f;
    const auto first_base_short_pan =
        location.x >= 1300.0f &&
        location.x <= 1800.0f &&
        location.y >= -1800.0f &&
        location.y <= 1200.0f &&
        std::abs(location.z) <= 500.0f &&
        rotation.x >= -10.0f &&
        rotation.x <= 12.0f &&
        raw_fov >= 12.0f &&
        raw_fov <= 26.0f &&
        ((rotation.y >= -5.0f && rotation.y <= 15.0f) ||
         (rotation.y >= 45.0f && rotation.y <= 70.0f));
    const auto third_base_short_pan =
        location.x >= -2200.0f &&
        location.x <= -1300.0f &&
        location.y >= -2200.0f &&
        location.y <= 500.0f &&
        std::abs(location.z) <= 500.0f &&
        rotation.x >= -10.0f &&
        rotation.x <= 12.0f &&
        raw_fov >= 12.0f &&
        raw_fov <= 30.0f &&
        rotation.y >= 15.0f &&
        rotation.y <= 45.0f;

    return home_side_close ||
        infield_reverse_close ||
        home_reverse_close ||
        first_base_short_pan ||
        third_base_short_pan;
}

bool is_prospi_upper_deck_crowd_overshoot_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    const auto upper_deck_location =
        std::abs(location.x) >= 2600.0f &&
        std::abs(location.x) <= 4400.0f &&
        location.y >= 2000.0f &&
        location.y <= 4000.0f &&
        location.z >= 1000.0f &&
        location.z <= 2200.0f &&
        rotation.x >= -20.0f &&
        rotation.x <= -12.0f &&
        raw_fov <= 18.0f;
    const auto third_base_crowd = location.x < 0.0f && rotation.y >= -70.0f && rotation.y <= -45.0f;
    const auto first_base_crowd = location.x > 0.0f && rotation.y >= -145.0f && rotation.y <= -110.0f;

    return upper_deck_location && (third_base_crowd || first_base_crowd);
}

bool is_prospi_home_dugout_wide_cutscene_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    const auto home_first_base_pan =
        location.x >= 900.0f &&
        location.x <= 1900.0f &&
        location.y >= -600.0f &&
        location.y <= 600.0f &&
        std::abs(location.z) <= 600.0f &&
        rotation.x >= 0.0f &&
        rotation.x <= 10.0f &&
        rotation.y >= 70.0f &&
        rotation.y <= 105.0f &&
        raw_fov >= 16.0f &&
        raw_fov <= 28.0f;
    const auto first_base_dugout_reverse =
        location.x >= 1400.0f &&
        location.x <= 2600.0f &&
        location.y >= -1200.0f &&
        location.y <= 200.0f &&
        std::abs(location.z) <= 600.0f &&
        rotation.x >= -5.0f &&
        rotation.x <= 8.0f &&
        rotation.y >= 158.0f &&
        rotation.y <= 180.0f &&
        raw_fov >= 28.0f &&
        raw_fov <= 42.0f;
    const auto first_base_dugout_high_reverse =
        location.x >= 1400.0f &&
        location.x <= 2600.0f &&
        location.y >= 500.0f &&
        location.y <= 1500.0f &&
        std::abs(location.z) <= 600.0f &&
        rotation.x >= 8.0f &&
        rotation.x <= 20.0f &&
        rotation.y >= -150.0f &&
        rotation.y <= -130.0f &&
        raw_fov >= 45.0f &&
        raw_fov <= 60.0f;
    const auto home_reverse_pan =
        std::abs(location.x) <= 750.0f &&
        location.y >= -250.0f &&
        location.y <= 750.0f &&
        location.z >= 250.0f &&
        location.z <= 750.0f &&
        rotation.x >= -20.0f &&
        rotation.x <= -10.0f &&
        std::abs(rotation.y) >= 160.0f &&
        raw_fov >= 28.0f &&
        raw_fov <= 42.0f;

    return home_first_base_pan ||
        first_base_dugout_reverse ||
        first_base_dugout_high_reverse ||
        home_reverse_pan;
}

bool is_prospi_home_backstop_crowd_overshoot_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    return
        std::abs(location.x) <= 1000.0f &&
        location.y >= 2500.0f &&
        location.y <= 3500.0f &&
        location.z >= 250.0f &&
        location.z <= 1000.0f &&
        rotation.x >= -15.0f &&
        rotation.x <= -5.0f &&
        rotation.y >= -120.0f &&
        rotation.y <= -90.0f &&
        raw_fov <= 20.0f;
}

bool is_prospi_outfield_facing_home_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    if (location.y < -14000.0f ||
        location.y > -4500.0f ||
        std::abs(location.x) > 9500.0f ||
        location.z < -250.0f ||
        location.z > 4200.0f ||
        rotation.x < -30.0f ||
        rotation.x > 18.0f ||
        raw_fov > 65.0f) {
        return false;
    }

    // Home-facing outfield cameras cover LF/CF/RF, wrapping through +/-180 on the RF line.
    return (rotation.y >= 20.0f && rotation.y <= 180.0f) ||
        rotation.y <= -145.0f ||
        normalize_angle_delta(rotation.y, 180.0f) <= 35.0f;
}

bool is_prospi_close_home_line_tracking_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    if (raw_fov > 28.0f ||
        std::abs(location.z) > 1300.0f ||
        location.y < -2800.0f ||
        location.y > 2200.0f ||
        rotation.x < -22.0f ||
        rotation.x > 20.0f) {
        return false;
    }

    if (is_prospi_dugout_celebration_tracking_camera(location, rotation, raw_fov)) {
        return true;
    }

    const auto near_home_tracking =
        std::abs(location.x) <= 1700.0f &&
        location.y >= -1200.0f &&
        location.y <= 1800.0f &&
        normalize_angle_delta(rotation.y, -90.0f) <= 45.0f;

    return near_home_tracking;
}

bool is_prospi_left_field_stadium_back_risk_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    return
        location.x <= -2500.0f &&
        location.x >= -6500.0f &&
        location.y >= -3200.0f &&
        location.y <= 800.0f &&
        location.z >= 600.0f &&
        location.z <= 2200.0f &&
        rotation.x >= -28.0f &&
        rotation.x <= 4.0f &&
        rotation.y >= -135.0f &&
        rotation.y <= -80.0f &&
        raw_fov >= 35.0f &&
        raw_fov <= 65.0f;
}

bool is_prospi_elevated_transition_sweep_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    return
        std::abs(location.x) <= 6000.0f &&
        location.y >= -6500.0f &&
        location.y <= 2500.0f &&
        location.z >= 800.0f &&
        location.z <= 1800.0f &&
        rotation.x >= -30.0f &&
        rotation.x <= -10.0f &&
        normalize_angle_delta(rotation.y, -90.0f) <= 45.0f &&
        raw_fov >= 32.0f &&
        raw_fov <= 60.0f;
}

bool is_prospi_near_home_side_tracking_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    return
        std::abs(location.x) <= 900.0f &&
        location.y >= -950.0f &&
        location.y <= 100.0f &&
        std::abs(location.z) <= 500.0f &&
        rotation.x >= -2.0f &&
        rotation.x <= 12.0f &&
        rotation.y >= 110.0f &&
        rotation.y <= 140.0f &&
        raw_fov >= 10.0f &&
        raw_fov <= 22.0f;
}

bool is_prospi_low_outfield_under_stands_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    return
        std::abs(location.x) >= 2500.0f &&
        std::abs(location.x) <= 6000.0f &&
        location.y >= -8000.0f &&
        location.y <= -4500.0f &&
        location.z >= -300.0f &&
        location.z <= 450.0f &&
        rotation.x >= -8.0f &&
        rotation.x <= 8.0f &&
        raw_fov <= 8.0f &&
        ((location.x < 0.0f && rotation.y >= 15.0f && rotation.y <= 65.0f) ||
         (location.x > 0.0f && (rotation.y >= 115.0f || rotation.y <= -150.0f)));
}

bool is_prospi_center_field_pitch_up_under_stands_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    return
        std::abs(location.x) <= 2500.0f &&
        location.y >= -13500.0f &&
        location.y <= -9500.0f &&
        location.z >= 500.0f &&
        location.z <= 1700.0f &&
        rotation.x >= 6.0f &&
        rotation.x <= 16.0f &&
        rotation.y >= 65.0f &&
        rotation.y <= 115.0f &&
        raw_fov >= 18.0f &&
        raw_fov <= 40.0f;
}

bool is_prospi_baseline_telephoto_floor_preset(ProSpiCameraPreset preset) {
    switch (preset) {
    case ProSpiCameraPreset::ThirdBaseTelephoto:
    case ProSpiCameraPreset::ThirdBaseRelayLow:
    case ProSpiCameraPreset::ThirdBaseOutfieldLineLow:
    case ProSpiCameraPreset::ThirdBaseFoulTerritoryLow:
    case ProSpiCameraPreset::ThirdBaseCornerLow:
    case ProSpiCameraPreset::ThirdBaseWideTelephoto:
    case ProSpiCameraPreset::FirstBaseTelephoto:
    case ProSpiCameraPreset::FirstBaseWideTelephoto:
    case ProSpiCameraPreset::FirstBaseOutfieldLineLow:
    case ProSpiCameraPreset::FirstBaseCornerLow:
    case ProSpiCameraPreset::FirstBaseInfieldLow:
    case ProSpiCameraPreset::RightFieldCornerTelephoto:
    case ProSpiCameraPreset::RightFieldLineTelephoto:
        return true;
    default:
        return false;
    }
}

bool is_prospi_third_base_outfield_line_replay_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    return
        location.x >= -5000.0f &&
        location.x <= -2200.0f &&
        location.y >= -5000.0f &&
        location.y <= -2000.0f &&
        location.z >= 500.0f &&
        location.z <= 2200.0f &&
        rotation.x >= -35.0f &&
        rotation.x <= 5.0f &&
        rotation.y >= -150.0f &&
        rotation.y <= -85.0f &&
        raw_fov >= 28.0f &&
        raw_fov <= 65.0f;
}

bool is_prospi_third_base_low_line_telephoto_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    return
        location.x >= -3500.0f &&
        location.x <= -1500.0f &&
        location.y >= -1600.0f &&
        location.y <= 500.0f &&
        std::abs(location.z) <= 700.0f &&
        rotation.x >= -10.0f &&
        rotation.x <= 10.0f &&
        rotation.y >= -55.0f &&
        rotation.y <= -10.0f &&
        raw_fov <= 18.0f;
}

bool is_prospi_first_base_crowd_side_facing_field_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    return
        location.x >= 1500.0f &&
        location.x <= 3500.0f &&
        location.y >= -1800.0f &&
        location.y <= -350.0f &&
        std::abs(location.z) <= 900.0f &&
        rotation.x >= -12.0f &&
        rotation.x <= 10.0f &&
        rotation.y >= 120.0f &&
        rotation.y <= 170.0f &&
        raw_fov <= 25.0f;
}

bool is_prospi_first_base_crowd_side_wide_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    const auto first_base_rail_wide =
        location.x >= 2500.0f &&
        location.x <= 4200.0f &&
        location.y >= 600.0f &&
        location.y <= 1900.0f &&
        location.z >= 250.0f &&
        location.z <= 900.0f &&
        rotation.x >= -30.0f &&
        rotation.x <= 6.0f &&
        rotation.y >= 115.0f &&
        rotation.y <= 155.0f &&
        raw_fov >= 45.0f &&
        raw_fov <= 80.0f;

    const auto first_base_line_wide =
        location.x >= -3500.0f &&
        location.x <= -1500.0f &&
        location.y >= -1800.0f &&
        location.y <= -350.0f &&
        std::abs(location.z) <= 900.0f &&
        rotation.x >= -10.0f &&
        rotation.x <= 10.0f &&
        rotation.y >= 15.0f &&
        rotation.y <= 55.0f &&
        raw_fov <= 45.0f;

    return first_base_rail_wide || first_base_line_wide;
}

bool is_ebaseball_center_field_pitcher_view(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    return
        std::abs(location.x) <= 2500.0f &&
        location.y >= -13500.0f &&
        location.y <= -8500.0f &&
        location.z >= 250.0f &&
        location.z <= 2600.0f &&
        rotation.x >= -18.0f &&
        rotation.x <= 8.0f &&
        rotation.y >= 65.0f &&
        rotation.y <= 115.0f &&
        raw_fov <= 12.0f;
}

bool is_ebaseball_right_outfield_facing_home_camera(const glm::vec3& location, const glm::vec3& rotation, float raw_fov) {
    return
        location.x >= 5000.0f &&
        location.x <= 9000.0f &&
        location.y >= -9500.0f &&
        location.y <= -5500.0f &&
        location.z >= 900.0f &&
        location.z <= 3000.0f &&
        rotation.x >= -25.0f &&
        rotation.x <= 5.0f &&
        normalize_angle_delta(rotation.y, 170.0f) <= 20.0f &&
        raw_fov <= 12.0f;
}

bool is_prospi_executable() {
    static const bool is_prospi = []() {
        const auto module_path = utility::get_module_pathw(utility::get_executable());
        return module_path.has_value() && uevr::games::is_prospi_executable_path(*module_path);
    }();

    return is_prospi;
}

bool nearly_equal(float value, float target, float tolerance) {
    return std::abs(value - target) <= tolerance;
}

int quantize_camera_value(float value, float step) {
    return static_cast<int>(std::round(value / step) * step);
}

std::string build_camera_calibration_id(const glm::vec3& location, const glm::vec3& rotation) {
    return std::format(
        "L({},{},{})_R({},{},{})",
        quantize_camera_value(location.x, 500.0f),
        quantize_camera_value(location.y, 500.0f),
        quantize_camera_value(location.z, 500.0f),
        quantize_camera_value(rotation.x, 5.0f),
        quantize_camera_value(rotation.y, 5.0f),
        quantize_camera_value(rotation.z, 5.0f)
    );
}

std::string build_generic_camera_preset_id(const glm::vec3& location, const glm::vec3& rotation, float fov) {
    return std::format(
        "L({},{},{})_R({},{},{})_F({})",
        quantize_camera_value(location.x, 500.0f),
        quantize_camera_value(location.y, 500.0f),
        quantize_camera_value(location.z, 500.0f),
        quantize_camera_value(rotation.x, 5.0f),
        quantize_camera_value(rotation.y, 5.0f),
        quantize_camera_value(rotation.z, 5.0f),
        quantize_camera_value(fov, 2.0f)
    );
}

std::filesystem::path get_camera_calibration_path() {
    return uevr::prospi::profiles::active() / "camera_calibration.json";
}

std::filesystem::path get_generic_camera_presets_path() {
    return uevr::prospi::profiles::active() / "camera_presets.json";
}

float smoothstep01(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float lerp_float(float a, float b, float t) {
    return a + (b - a) * t;
}

std::optional<float> get_runtime_cvar_float(std::wstring_view name) {
    static constexpr std::wstring_view modules[]{
        L"Renderer",
        L"Engine",
        L"Core",
        L"SlateRHIRenderer",
        L"Slate"
    };

    for (const auto module : modules) {
        if (auto value = sdk::get_cvar_float(module, name); value.has_value()) {
            return value;
        }
    }

    return std::nullopt;
}

std::optional<int> get_runtime_cvar_int(std::wstring_view name) {
    static constexpr std::wstring_view modules[]{
        L"Renderer",
        L"Engine",
        L"Core",
        L"SlateRHIRenderer",
        L"Slate"
    };

    for (const auto module : modules) {
        if (auto value = sdk::get_cvar_int(module, name); value.has_value()) {
            return value;
        }
    }

    return std::nullopt;
}

bool set_runtime_cvar_float(std::wstring_view name, float value) {
    static constexpr std::wstring_view modules[]{
        L"Renderer",
        L"Engine",
        L"Core",
        L"SlateRHIRenderer",
        L"Slate"
    };

    for (const auto module : modules) {
        if (sdk::set_cvar_float(module, name, value)) {
            return true;
        }
    }

    return false;
}

bool set_runtime_cvar_int(std::wstring_view name, int value) {
    static constexpr std::wstring_view modules[]{
        L"Renderer",
        L"Engine",
        L"Core",
        L"SlateRHIRenderer",
        L"Slate"
    };

    for (const auto module : modules) {
        if (sdk::set_cvar_int(module, name, value)) {
            return true;
        }
    }

    return false;
}

ProSpiCameraPreset classify_prospi_camera_preset(const glm::vec3& location, const glm::vec3& rotation, float raw_fov = 0.0f) {
    if (nearly_equal(location.x, 0.0f, 1200.0f) &&
        nearly_equal(location.y, 700.0f, 1400.0f) &&
        nearly_equal(location.z, 50.0f, 350.0f) &&
        nearly_equal(rotation.y, -85.0f, 22.0f) &&
        raw_fov >= 25.0f) {
        return ProSpiCameraPreset::GameplayBehindPlate;
    }

    if (nearly_equal(location.x, 0.0f, 1200.0f) &&
        nearly_equal(location.y, -500.0f, 1000.0f) &&
        nearly_equal(location.z, 0.0f, 450.0f) &&
        nearly_equal(rotation.x, -5.0f, 10.0f) &&
        rotation.y >= 50.0f && rotation.y <= 100.0f &&
        raw_fov >= 45.0f) {
        return ProSpiCameraPreset::HomePlateWaistHigh;
    }

    if (nearly_equal(location.x, 0.0f, 1200.0f) &&
        nearly_equal(location.y, -500.0f, 1000.0f) &&
        nearly_equal(location.z, 0.0f, 450.0f) &&
        rotation.x >= -10.0f && rotation.x <= 15.0f &&
        rotation.y >= -120.0f && rotation.y <= -60.0f &&
        raw_fov >= 30.0f) {
        return ProSpiCameraPreset::HomePlateWaistHighReverse;
    }

    if (nearly_equal(location.x, 0.0f, 2200.0f) &&
        nearly_equal(location.y, -3000.0f, 2600.0f) &&
        nearly_equal(location.z, 950.0f, 700.0f) &&
        nearly_equal(rotation.y, -95.0f, 20.0f) &&
        raw_fov >= 35.0f && raw_fov <= 55.0f) {
        return ProSpiCameraPreset::BehindPlateWideTelephoto;
    }

    if (location.x >= -1500.0f && location.x <= 3500.0f &&
        location.y >= -2000.0f && location.y <= 2500.0f &&
        nearly_equal(location.z, 1000.0f, 650.0f) &&
        rotation.x >= -35.0f && rotation.x <= 5.0f &&
        rotation.y >= -120.0f && rotation.y <= -35.0f &&
        raw_fov >= 40.0f && raw_fov <= 60.0f) {
        return ProSpiCameraPreset::BehindPlateElevatedSweep;
    }

    if (std::abs(location.x) >= 100000.0f &&
        std::abs(location.y) >= 5000.0f &&
        location.z >= 45000.0f &&
        raw_fov >= 50.0f &&
        (nearly_equal(rotation.y, -162.0f, 18.0f) || nearly_equal(rotation.y, 168.0f, 18.0f))) {
        return ProSpiCameraPreset::OpeningAerialTelephoto;
    }

    const auto is_tv_broadcast_yaw =
        (rotation.y >= 15.0f && rotation.y <= 70.0f) ||
        (rotation.y >= -140.0f && rotation.y <= -90.0f);

    const auto is_tv_close_cluster =
        raw_fov >= 55.0f && raw_fov <= 80.0f &&
        std::abs(location.x) >= 5000.0f &&
        nearly_equal(location.y, -2500.0f, 2200.0f) &&
        nearly_equal(location.z, 1000.0f, 900.0f) &&
        rotation.x >= -20.0f && rotation.x <= 15.0f &&
        is_tv_broadcast_yaw;

    const auto is_tv_far_cluster =
        raw_fov >= 55.0f && raw_fov <= 80.0f &&
        std::abs(location.x) >= 5000.0f &&
        location.y <= -7000.0f &&
        nearly_equal(location.z, 900.0f, 1200.0f) &&
        rotation.x >= -20.0f && rotation.x <= 15.0f &&
        is_tv_broadcast_yaw;

    if (is_tv_close_cluster || is_tv_far_cluster) {
        return ProSpiCameraPreset::TVBroadcast;
    }

    if (nearly_equal(location.x, 300.0f, 1800.0f) &&
        nearly_equal(location.y, 2600.0f, 1800.0f) &&
        nearly_equal(location.z, 900.0f, 900.0f) &&
        nearly_equal(rotation.y, -90.0f, 25.0f)) {
        return ProSpiCameraPreset::PlateHighTelephoto;
    }

    if (nearly_equal(location.x, 50.0f, 1800.0f) &&
        nearly_equal(location.y, 4050.0f, 1800.0f) &&
        nearly_equal(location.z, 2100.0f, 1000.0f) &&
        nearly_equal(rotation.y, -90.0f, 15.0f)) {
        return ProSpiCameraPreset::HomePlateOverheadTelephoto;
    }

    if (std::abs(location.x) <= 2500.0f &&
        nearly_equal(location.y, -11000.0f, 2400.0f) &&
        nearly_equal(location.z, 900.0f, 1200.0f) &&
        nearly_equal(rotation.y, 83.0f, 15.0f)) {
        return ProSpiCameraPreset::CenterFieldTelephoto;
    }

    if (std::abs(location.x) <= 2500.0f &&
        nearly_equal(location.y, -11000.0f, 2400.0f) &&
        nearly_equal(location.z, 2000.0f, 1200.0f) &&
        nearly_equal(rotation.y, 90.0f, 15.0f)) {
        return ProSpiCameraPreset::CenterFieldHighTelephoto;
    }

    if (nearly_equal(location.x, -1500.0f, 1800.0f) &&
        nearly_equal(location.y, -12000.0f, 2200.0f) &&
        nearly_equal(location.z, 1000.0f, 900.0f) &&
        rotation.x >= -5.0f && rotation.x <= 20.0f &&
        ((rotation.y >= 25.0f && rotation.y <= 70.0f) ||
         (rotation.y >= 110.0f && rotation.y <= 160.0f)) &&
        raw_fov >= 20.0f && raw_fov <= 45.0f) {
        return ProSpiCameraPreset::OffsetCenterFieldTelephoto;
    }

    if (is_ebaseball_pro_spirit_variant() &&
        is_ebaseball_right_outfield_facing_home_camera(location, rotation, raw_fov)) {
        return ProSpiCameraPreset::RightFieldLineTelephoto;
    }

    if (nearly_equal(std::abs(location.x), 6640.0f, 3000.0f) &&
        nearly_equal(location.y, -8200.0f, 3400.0f) &&
        nearly_equal(location.z, 1900.0f, 1200.0f) &&
        (nearly_equal(rotation.y, 0.0f, 24.0f) ||
         nearly_equal(rotation.y, 41.0f, 30.0f) ||
         nearly_equal(rotation.y, 140.0f, 24.0f) ||
         nearly_equal(rotation.y, -160.0f, 24.0f))) {
        return ProSpiCameraPreset::DeepOutfieldTelephoto;
    }

    if (nearly_equal(location.x, 0.0f, 1600.0f) &&
        nearly_equal(location.y, -3500.0f, 1800.0f) &&
        nearly_equal(location.z, 5000.0f, 1800.0f) &&
        nearly_equal(rotation.x, -65.0f, 12.0f) &&
        (nearly_equal(rotation.y, 142.0f, 15.0f) || nearly_equal(rotation.y, -142.0f, 15.0f))) {
        return ProSpiCameraPreset::HomePlateSkyAerial;
    }

    if (nearly_equal(std::abs(location.x), 3400.0f, 1800.0f) &&
        nearly_equal(location.y, 2800.0f, 2200.0f) &&
        nearly_equal(location.z, 1350.0f, 800.0f) &&
        (nearly_equal(rotation.y, -56.0f, 22.0f) ||
         nearly_equal(rotation.y, -75.0f, 18.0f))) {
        return ProSpiCameraPreset::UpperDeckTelephoto;
    }

    if (nearly_equal(location.x, 3400.0f, 1800.0f) &&
        nearly_equal(location.y, 2800.0f, 2200.0f) &&
        nearly_equal(location.z, 1350.0f, 800.0f) &&
        (nearly_equal(rotation.y, -125.0f, 22.0f) ||
         nearly_equal(rotation.y, -135.0f, 18.0f))) {
        return ProSpiCameraPreset::UpperDeckHomeSkyTelephoto;
    }

    if (nearly_equal(location.x, -3230.0f, 2200.0f) &&
        nearly_equal(location.y, -540.0f, 1600.0f) &&
        nearly_equal(location.z, 30.0f, 500.0f) &&
        (nearly_equal(rotation.y, 0.0f, 16.0f) ||
         nearly_equal(rotation.y, -20.0f, 18.0f) ||
         nearly_equal(rotation.y, -45.0f, 18.0f))) {
        return ProSpiCameraPreset::ThirdBaseTelephoto;
    }

    if (nearly_equal(location.x, -3670.0f, 1800.0f) &&
        nearly_equal(location.y, -1010.0f, 1400.0f) &&
        nearly_equal(location.z, 30.0f, 500.0f) &&
        rotation.y >= -90.0f && rotation.y <= -55.0f &&
        raw_fov <= 24.0f) {
        return ProSpiCameraPreset::ThirdBaseRelayLow;
    }

    if (is_prospi_third_base_outfield_line_replay_camera(location, rotation, raw_fov)) {
        return ProSpiCameraPreset::ThirdBaseOutfieldLineLow;
    }

    if (nearly_equal(location.x, -500.0f, 1800.0f) &&
        nearly_equal(location.y, -3500.0f, 2000.0f) &&
        nearly_equal(location.z, 250.0f, 800.0f) &&
        nearly_equal(rotation.x, -15.0f, 16.0f) &&
        nearly_equal(rotation.y, -52.0f, 18.0f) &&
        raw_fov >= 35.0f && raw_fov <= 75.0f) {
        return ProSpiCameraPreset::ThirdBaseOutfieldLineLow;
    }

    if (nearly_equal(location.x, -250.0f, 1250.0f) &&
        nearly_equal(location.y, 0.0f, 1000.0f) &&
        nearly_equal(location.z, 0.0f, 550.0f) &&
        rotation.x >= -12.0f && rotation.x <= 8.0f &&
        nearly_equal(rotation.y, 140.0f, 18.0f) &&
        raw_fov >= 35.0f && raw_fov <= 75.0f) {
        return ProSpiCameraPreset::ThirdBaseFoulTerritoryLow;
    }

    if (nearly_equal(location.x, -4000.0f, 1600.0f) &&
        nearly_equal(location.y, -6000.0f, 2200.0f) &&
        nearly_equal(location.z, 0.0f, 550.0f) &&
        rotation.x >= -10.0f && rotation.x <= 15.0f &&
        rotation.y >= 35.0f && rotation.y <= 80.0f &&
        raw_fov <= 22.0f) {
        return ProSpiCameraPreset::ThirdBaseCornerLow;
    }

    if (is_prospi_first_base_crowd_side_wide_camera(location, rotation, raw_fov)) {
        return ProSpiCameraPreset::FirstBaseWideTelephoto;
    }

    if (nearly_equal(location.x, -3230.0f, 2200.0f) &&
        nearly_equal(location.y, -540.0f, 1600.0f) &&
        nearly_equal(location.z, 30.0f, 500.0f) &&
        (nearly_equal(rotation.y, 25.0f, 18.0f) ||
         nearly_equal(rotation.y, 30.0f, 18.0f) ||
         nearly_equal(rotation.y, 45.0f, 18.0f))) {
        return ProSpiCameraPreset::ThirdBaseWideTelephoto;
    }

    if (nearly_equal(location.x, 3230.0f, 2200.0f) &&
        nearly_equal(location.y, -540.0f, 1600.0f) &&
        nearly_equal(location.z, 30.0f, 500.0f) &&
        (nearly_equal(rotation.y, -114.0f, 18.0f) ||
         nearly_equal(rotation.y, -100.0f, 18.0f) ||
         nearly_equal(rotation.y, -170.0f, 18.0f))) {
        return ProSpiCameraPreset::FirstBaseTelephoto;
    }

    if (nearly_equal(location.x, 3230.0f, 2200.0f) &&
        nearly_equal(location.y, -540.0f, 1600.0f) &&
        nearly_equal(location.z, 30.0f, 500.0f) &&
        (nearly_equal(rotation.y, -135.0f, 18.0f) ||
         nearly_equal(rotation.y, 170.0f, 18.0f) ||
         nearly_equal(rotation.y, 180.0f, 18.0f))) {
        return ProSpiCameraPreset::FirstBaseWideTelephoto;
    }

    if (nearly_equal(location.x, 4250.0f, 1400.0f) &&
        nearly_equal(location.y, -7750.0f, 1800.0f) &&
        nearly_equal(location.z, 0.0f, 650.0f) &&
        rotation.x >= 5.0f && rotation.x <= 28.0f &&
        rotation.y >= -150.0f && rotation.y <= -95.0f &&
        raw_fov >= 40.0f && raw_fov <= 75.0f) {
        return ProSpiCameraPreset::FirstBaseOutfieldLineLow;
    }

    if ((((nearly_equal(location.x, 2500.0f, 2200.0f) &&
           nearly_equal(location.y, 0.0f, 1200.0f)) ||
          (nearly_equal(location.x, 4000.0f, 1800.0f) &&
           nearly_equal(location.y, -6000.0f, 2200.0f))) &&
         nearly_equal(location.z, 0.0f, 550.0f) &&
         rotation.x >= -10.0f && rotation.x <= 15.0f &&
         rotation.y >= 105.0f && rotation.y <= 165.0f &&
         raw_fov <= 40.0f)) {
        return ProSpiCameraPreset::FirstBaseCornerLow;
    }

    if (location.x >= -500.0f && location.x <= 1200.0f &&
        location.y >= -800.0f && location.y <= 1200.0f &&
        nearly_equal(location.z, 0.0f, 450.0f) &&
        rotation.x >= -5.0f && rotation.x <= 20.0f &&
        rotation.y >= -180.0f && rotation.y <= -140.0f &&
        raw_fov >= 45.0f) {
        return ProSpiCameraPreset::FirstBaseInfieldLow;
    }

    if (location.x >= -200.0f && location.x <= 2200.0f &&
        location.y >= -100.0f && location.y <= 1700.0f &&
        nearly_equal(location.z, 0.0f, 350.0f) &&
        rotation.x >= 0.0f && rotation.x <= 20.0f &&
        rotation.y >= -155.0f && rotation.y <= -120.0f &&
        raw_fov >= 30.0f) {
        return ProSpiCameraPreset::LowInfieldSideCloseUp;
    }

    if (nearly_equal(location.x, 0.0f, 1200.0f) &&
        nearly_equal(location.y, 4000.0f, 1200.0f) &&
        nearly_equal(location.z, 2000.0f, 900.0f) &&
        nearly_equal(rotation.y, -110.0f, 12.0f) &&
        raw_fov <= 24.0f) {
        return ProSpiCameraPreset::BackstopHighTelephoto;
    }

    if (nearly_equal(location.x, 3000.0f, 1600.0f) &&
        nearly_equal(location.y, -500.0f, 1200.0f) &&
        nearly_equal(location.z, 0.0f, 700.0f) &&
        nearly_equal(rotation.y, 138.0f, 12.0f) &&
        raw_fov <= 24.0f) {
        return ProSpiCameraPreset::RightFieldCornerTelephoto;
    }

    if (nearly_equal(location.x, 7000.0f, 1800.0f) &&
        nearly_equal(location.y, -2500.0f, 1800.0f) &&
        nearly_equal(location.z, 1500.0f, 1000.0f) &&
        nearly_equal(rotation.x, -10.0f, 14.0f) &&
        nearly_equal(rotation.y, 160.0f, 20.0f) &&
        raw_fov <= 24.0f) {
        return ProSpiCameraPreset::RightFieldLineTelephoto;
    }

    if (nearly_equal(location.x, 4000.0f, 1800.0f) &&
        nearly_equal(location.y, -11500.0f, 1800.0f) &&
        nearly_equal(location.z, 1000.0f, 900.0f) &&
        nearly_equal(rotation.y, 110.0f, 12.0f) &&
        raw_fov <= 24.0f) {
        return ProSpiCameraPreset::RightCenterFieldTelephoto;
    }

    return ProSpiCameraPreset::None;
}

bool resolve_game_fov_offsets() {
    if (g_game_fov_resolver.attempted) {
        return g_game_fov_resolver.valid;
    }

    g_game_fov_resolver.attempted = true;

    auto pcm_class = sdk::APlayerCameraManager::static_class();
    if (pcm_class == nullptr) {
        return false;
    }

    auto find_cache_prop = [&](const wchar_t* name, int32_t& offset_out) -> sdk::FStructProperty* {
        auto prop = (sdk::FStructProperty*)pcm_class->find_property(name);
        if (prop != nullptr) {
            offset_out = prop->get_offset();
        }

        return prop;
    };

    auto cache_private_prop = find_cache_prop(L"CameraCachePrivate", g_game_fov_resolver.camera_cache_private_offset);
    auto cache_prop_public = find_cache_prop(L"CameraCache", g_game_fov_resolver.camera_cache_offset);
    auto last_frame_cache_private_prop = find_cache_prop(L"LastFrameCameraCachePrivate", g_game_fov_resolver.last_frame_camera_cache_private_offset);
    auto last_frame_cache_prop = find_cache_prop(L"LastFrameCameraCache", g_game_fov_resolver.last_frame_camera_cache_offset);

    sdk::FStructProperty* cache_prop = cache_private_prop;
    if (cache_prop == nullptr) {
        cache_prop = cache_prop_public;
    }

    if (cache_prop == nullptr) {
        cache_prop = last_frame_cache_private_prop;
    }

    if (cache_prop == nullptr) {
        cache_prop = last_frame_cache_prop;
    }

    if (cache_prop == nullptr) {
        return false;
    }

    g_game_fov_resolver.read_camera_cache_offset = cache_prop->get_offset();

    auto cache_struct = cache_prop->get_struct();
    if (cache_struct == nullptr) {
        return false;
    }

    auto pov_prop = (sdk::FStructProperty*)cache_struct->find_property(L"POV");
    if (pov_prop == nullptr) {
        return false;
    }

    auto pov_struct = pov_prop->get_struct();
    if (pov_struct == nullptr) {
        return false;
    }

    auto fov_prop = pov_struct->find_property(L"FOV");
    auto location_prop = pov_struct->find_property(L"Location");
    auto rotation_prop = pov_struct->find_property(L"Rotation");
    if (fov_prop == nullptr || location_prop == nullptr || rotation_prop == nullptr) {
        return false;
    }

    g_game_fov_resolver.pov_offset = pov_prop->get_offset();
    g_game_fov_resolver.fov_offset = fov_prop->get_offset();
    g_game_fov_resolver.location_offset = location_prop->get_offset();
    g_game_fov_resolver.rotation_offset = rotation_prop->get_offset();

    if (auto aspect_prop = pov_struct->find_property(L"AspectRatio"); aspect_prop != nullptr && aspect_prop->get_class() != nullptr &&
        aspect_prop->get_class()->get_name().to_string() == L"FloatProperty")
    {
        g_game_fov_resolver.aspect_ratio_offset = aspect_prop->get_offset();
    }

    if (auto overscan_fraction_prop = pov_struct->find_property(L"OverscanResolutionFraction"); overscan_fraction_prop != nullptr && overscan_fraction_prop->get_class() != nullptr &&
        overscan_fraction_prop->get_class()->get_name().to_string() == L"FloatProperty")
    {
        g_game_fov_resolver.overscan_resolution_fraction_offset = overscan_fraction_prop->get_offset();
    }

    if (auto crop_fraction_prop = pov_struct->find_property(L"CropFraction"); crop_fraction_prop != nullptr && crop_fraction_prop->get_class() != nullptr &&
        crop_fraction_prop->get_class()->get_name().to_string() == L"FloatProperty")
    {
        g_game_fov_resolver.crop_fraction_offset = crop_fraction_prop->get_offset();
    }

    if (auto constrain_prop = pov_struct->find_property(L"bConstrainAspectRatio"); constrain_prop != nullptr && constrain_prop->get_class() != nullptr &&
        constrain_prop->get_class()->get_name().to_string() == L"BoolProperty")
    {
        g_game_fov_resolver.constrain_aspect_ratio_property = (sdk::FBoolProperty*)constrain_prop;
    }

    if (auto default_prop = pcm_class->find_property(L"DefaultFOV"); default_prop != nullptr) {
        g_game_fov_resolver.default_fov_offset = default_prop->get_offset();
    }

    if (auto default_aspect_prop = pcm_class->find_property(L"DefaultAspectRatio"); default_aspect_prop != nullptr &&
        default_aspect_prop->get_class() != nullptr && default_aspect_prop->get_class()->get_name().to_string() == L"FloatProperty")
    {
        g_game_fov_resolver.default_aspect_ratio_offset = default_aspect_prop->get_offset();
    }

    if (auto default_constrain_prop = pcm_class->find_property(L"bDefaultConstrainAspectRatio"); default_constrain_prop != nullptr &&
        default_constrain_prop->get_class() != nullptr && default_constrain_prop->get_class()->get_name().to_string() == L"BoolProperty")
    {
        g_game_fov_resolver.default_constrain_aspect_ratio_property = (sdk::FBoolProperty*)default_constrain_prop;
    }

    g_game_fov_resolver.valid = true;
    return true;
}

std::optional<float> read_game_fov(sdk::APlayerCameraManager* pcm) {
    if (pcm == nullptr) {
        return std::nullopt;
    }

    if (!resolve_game_fov_offsets()) {
        return std::nullopt;
    }

    const auto base = (uint8_t*)pcm;
    const auto fov_ptr = (float*)(base + g_game_fov_resolver.read_camera_cache_offset +
                                  g_game_fov_resolver.pov_offset +
                                  g_game_fov_resolver.fov_offset);
    const auto fov = *fov_ptr;

    if (!std::isfinite(fov)) {
        return std::nullopt;
    }

    return fov;
}

std::optional<glm::vec3> read_game_camera_vector(sdk::APlayerCameraManager* pcm, int32_t field_offset) {
    if (pcm == nullptr) {
        return std::nullopt;
    }

    if (!resolve_game_fov_offsets() || field_offset < 0) {
        return std::nullopt;
    }

    const auto base = (uint8_t*)pcm;
    const auto vec_ptr = (float*)(base + g_game_fov_resolver.read_camera_cache_offset +
                                  g_game_fov_resolver.pov_offset +
                                  field_offset);

    const glm::vec3 value{vec_ptr[0], vec_ptr[1], vec_ptr[2]};
    if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)) {
        return std::nullopt;
    }

    return value;
}

std::optional<glm::vec3> read_game_camera_location(sdk::APlayerCameraManager* pcm) {
    return read_game_camera_vector(pcm, g_game_fov_resolver.location_offset);
}

std::optional<glm::vec3> read_game_camera_rotation(sdk::APlayerCameraManager* pcm) {
    return read_game_camera_vector(pcm, g_game_fov_resolver.rotation_offset);
}

bool write_game_fov(sdk::APlayerCameraManager* pcm, float fov) {
    if (pcm == nullptr || !std::isfinite(fov)) {
        return false;
    }

    if (!resolve_game_fov_offsets()) {
        return false;
    }

    const auto base = (uint8_t*)pcm;
    const auto write_cache_fov = [&](int32_t cache_offset) {
        if (cache_offset < 0) {
            return;
        }

        auto fov_ptr = (float*)(base + cache_offset +
                                g_game_fov_resolver.pov_offset +
                                g_game_fov_resolver.fov_offset);
        *fov_ptr = fov;
    };

    write_cache_fov(g_game_fov_resolver.camera_cache_offset);
    write_cache_fov(g_game_fov_resolver.last_frame_camera_cache_offset);
    write_cache_fov(g_game_fov_resolver.camera_cache_private_offset);
    write_cache_fov(g_game_fov_resolver.last_frame_camera_cache_private_offset);

    return true;
}

bool write_game_camera_aspect_constraints(sdk::APlayerCameraManager* pcm, float aspect_ratio) {
    if (pcm == nullptr || !std::isfinite(aspect_ratio) || aspect_ratio <= 0.1f) {
        return false;
    }

    if (!resolve_game_fov_offsets()) {
        return false;
    }

    bool wrote = false;
    const auto base = (uint8_t*)pcm;

    const auto write_cache_aspect = [&](int32_t cache_offset) {
        if (cache_offset < 0) {
            return;
        }

        const auto pov_base = base + cache_offset + g_game_fov_resolver.pov_offset;

        if (g_game_fov_resolver.aspect_ratio_offset >= 0) {
            *(float*)(pov_base + g_game_fov_resolver.aspect_ratio_offset) = aspect_ratio;
            wrote = true;
        }

        if (g_game_fov_resolver.constrain_aspect_ratio_property != nullptr) {
            const auto prop_base = pov_base + g_game_fov_resolver.constrain_aspect_ratio_property->get_offset();
            g_game_fov_resolver.constrain_aspect_ratio_property->set_value_in_propbase(prop_base, false);
            wrote = true;
        }

        if (g_game_fov_resolver.overscan_resolution_fraction_offset >= 0) {
            *(float*)(pov_base + g_game_fov_resolver.overscan_resolution_fraction_offset) = 1.0f;
            wrote = true;
        }

        if (g_game_fov_resolver.crop_fraction_offset >= 0) {
            *(float*)(pov_base + g_game_fov_resolver.crop_fraction_offset) = 1.0f;
            wrote = true;
        }
    };

    write_cache_aspect(g_game_fov_resolver.camera_cache_offset);
    write_cache_aspect(g_game_fov_resolver.last_frame_camera_cache_offset);
    write_cache_aspect(g_game_fov_resolver.camera_cache_private_offset);
    write_cache_aspect(g_game_fov_resolver.last_frame_camera_cache_private_offset);

    if (g_game_fov_resolver.default_aspect_ratio_offset >= 0) {
        *(float*)(base + g_game_fov_resolver.default_aspect_ratio_offset) = aspect_ratio;
        wrote = true;
    }

    if (g_game_fov_resolver.default_constrain_aspect_ratio_property != nullptr) {
        g_game_fov_resolver.default_constrain_aspect_ratio_property->set_value_in_object(pcm, false);
        wrote = true;
    }

    return wrote;
}


std::optional<float> read_default_fov(sdk::APlayerCameraManager* pcm) {
    if (pcm == nullptr) {
        return std::nullopt;
    }

    if (!resolve_game_fov_offsets()) {
        return std::nullopt;
    }

    if (g_game_fov_resolver.default_fov_offset < 0) {
        return std::nullopt;
    }

    const auto base = (uint8_t*)pcm;
    const auto fov_ptr = (float*)(base + g_game_fov_resolver.default_fov_offset);
    const auto fov = *fov_ptr;

    if (!std::isfinite(fov)) {
        return std::nullopt;
    }

    return fov;
}

bool is_shf_executable() {
    static const bool is_shf = []() {
        const auto module_path = utility::get_module_pathw(utility::get_executable());
        if (!module_path.has_value()) {
            return false;
        }

        auto lowered = *module_path;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towlower(ch));
        });

        return lowered.find(L"shf-win64-shipping") != std::wstring::npos;
    }();

    return is_shf;
}

bool is_avowed_executable() {
    static const bool is_avowed = []() {
        const auto module_path = utility::get_module_pathw(utility::get_executable());
        if (!module_path.has_value()) {
            return false;
        }

        return uevr::games::is_avowed_executable_path(*module_path);
    }();

    return is_avowed;
}

bool is_dispatch_executable() {
    static const bool is_dispatch = []() {
        const auto module_path = utility::get_module_pathw(utility::get_executable());
        if (!module_path.has_value()) {
            return false;
        }

        auto lowered = *module_path;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towlower(ch));
        });

        return lowered.find(L"dispatch-win64-shipping") != std::wstring::npos;
    }();

    return is_dispatch;
}

bool is_mixtape_executable() {
    static const bool is_mixtape = []() {
        const auto module_path = utility::get_module_pathw(utility::get_executable());
        if (!module_path.has_value()) {
            return false;
        }

        auto lowered = *module_path;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towlower(ch));
        });

        return lowered.find(L"mixtape-win64-shipping") != std::wstring::npos;
    }();

    return is_mixtape;
}

bool is_the_sinking_city_2_executable() {
    static const bool is_the_sinking_city_2 = []() {
        const auto module_path = utility::get_module_pathw(utility::get_executable());
        return module_path.has_value() && uevr::games::is_the_sinking_city_2_executable_path(*module_path);
    }();

    return is_the_sinking_city_2;
}

bool is_halo_campaign_evolved_executable() {
    static const bool is_halo = []() {
        const auto module_path = utility::get_module_pathw(utility::get_executable());
        if (!module_path.has_value()) {
            return false;
        }

        auto filename = std::filesystem::path{*module_path}.filename().wstring();
        std::transform(filename.begin(), filename.end(), filename.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towlower(ch));
        });

        return filename == L"halocampaignevolved.exe";
    }();

    return is_halo;
}

bool is_subnautica2_executable() {
    static const bool is_subnautica2 = []() {
        const auto module_path = utility::get_module_pathw(utility::get_executable());
        if (!module_path.has_value()) {
            return false;
        }

        auto lowered = *module_path;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towlower(ch));
        });

        return lowered.find(L"subnautica2-win64-shipping") != std::wstring::npos ||
               lowered.find(L"subnautica2-wingdk-shipping") != std::wstring::npos;
    }();

    return is_subnautica2;
}

bool is_1666amsterdam_executable() {
    static const bool is_1666amsterdam = []() {
        const auto module_path = utility::get_module_pathw(utility::get_executable());
        if (!module_path.has_value()) {
            return false;
        }

        auto filename = std::filesystem::path{*module_path}.filename().wstring();
        std::transform(filename.begin(), filename.end(), filename.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towlower(ch));
        });

        return filename == L"1666amsterdam.exe";
    }();

    return is_1666amsterdam;
}

bool is_daysgone_executable() {
    static const bool is_daysgone = []() {
        const auto module_path = utility::get_module_pathw(utility::get_executable());
        if (!module_path.has_value()) {
            return false;
        }

        return uevr::games::is_daysgone_executable_path(*module_path);
    }();

    return is_daysgone;
}

bool is_windrose_executable() {
    static const bool is_windrose = []() {
        const auto module_path = utility::get_module_pathw(utility::get_executable());
        if (!module_path.has_value()) {
            return false;
        }

        auto filename = std::filesystem::path{*module_path}.filename().wstring();
        std::transform(filename.begin(), filename.end(), filename.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towlower(ch));
        });

        return filename == L"windrose-win64-shipping.exe";
    }();

    return is_windrose;
}

bool contains_case_insensitive(std::wstring_view value, std::wstring_view needle) {
    auto value_lower = std::wstring{value};
    auto needle_lower = std::wstring{needle};

    std::transform(value_lower.begin(), value_lower.end(), value_lower.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::towlower(ch));
    });
    std::transform(needle_lower.begin(), needle_lower.end(), needle_lower.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::towlower(ch));
    });

    return value_lower.find(needle_lower) != std::wstring::npos;
}

std::optional<std::wstring> read_object_text_property(sdk::UObject* object, std::wstring_view name) try {
    if (object == nullptr || IsBadReadPtr(object, sizeof(void*))) {
        return std::nullopt;
    }

    const auto klass = object->get_class();
    if (klass == nullptr) {
        return std::nullopt;
    }

    const auto prop = klass->find_property(name);
    if (prop == nullptr || prop->get_class() == nullptr) {
        return std::nullopt;
    }

    const auto prop_type = prop->get_class()->get_name().to_string();
    const auto prop_addr = (uint8_t*)object + prop->get_offset();

    if (prop_type == L"NameProperty") {
        return ((sdk::FName*)prop_addr)->to_string();
    }

    if (prop_type == L"StrProperty") {
        const auto str = (sdk::TArray<wchar_t>*)prop_addr;
        if (str->data == nullptr || str->count <= 0 || str->count > 4096 || str->capacity < str->count) {
            return std::wstring{};
        }

        if (IsBadReadPtr(str->data, (size_t)str->count * sizeof(wchar_t))) {
            return std::nullopt;
        }

        auto count = (size_t)str->count;
        while (count > 0 && str->data[count - 1] == L'\0') {
            --count;
        }

        return std::wstring{str->data, count};
    }

    return std::nullopt;
} catch (...) {
    return std::nullopt;
}

std::optional<sdk::UObject*> read_object_property(sdk::UObject* object, std::wstring_view name) try {
    if (object == nullptr || IsBadReadPtr(object, sizeof(void*))) {
        return std::nullopt;
    }

    const auto klass = object->get_class();
    if (klass == nullptr) {
        return std::nullopt;
    }

    const auto prop = klass->find_property(name);
    if (prop == nullptr || prop->get_class() == nullptr) {
        return std::nullopt;
    }

    const auto prop_type = prop->get_class()->get_name().to_string();
    if (prop_type != L"ObjectProperty") {
        return std::nullopt;
    }

    auto value = *(sdk::UObject**)((uint8_t*)object + prop->get_offset());
    if (value == nullptr || IsBadReadPtr(value, sizeof(void*))) {
        return std::nullopt;
    }

    return value;
} catch (...) {
    return std::nullopt;
}

bool is_live_uobject_identity(sdk::UObject* object, int32_t expected_index = -1, int32_t expected_serial = 0) try {
    if (object == nullptr || IsBadReadPtr(object, sizeof(void*))) {
        return false;
    }

    const auto objects = sdk::FUObjectArray::get();
    if (objects == nullptr) {
        return false;
    }

    const auto index = expected_index >= 0 ? expected_index : (int32_t)object->get_internal_index();
    if (index < 0 || index >= objects->get_object_count()) {
        return false;
    }

    const auto item = objects->get_object(index);
    if (item == nullptr || item->get_object() != object) {
        return false;
    }

    return expected_serial == 0 || item->get_serial_number() == expected_serial;
} catch (...) {
    return false;
}

std::optional<std::pair<int32_t, int32_t>> capture_live_uobject_identity(sdk::UObject* object) try {
    if (!is_live_uobject_identity(object)) {
        return std::nullopt;
    }

    const auto objects = sdk::FUObjectArray::get();
    const auto index = (int32_t)object->get_internal_index();
    if (objects == nullptr || index < 0 || index >= objects->get_object_count()) {
        return std::nullopt;
    }

    const auto item = objects->get_object(index);
    if (item == nullptr || item->get_object() != object) {
        return std::nullopt;
    }

    return std::pair{index, item->get_serial_number()};
} catch (...) {
    return std::nullopt;
}

bool is_everspace2_cinematic_bar(sdk::UObject* object, std::wstring_view expected_name) try {
    if (!is_live_uobject_identity(object) || object->get_name_safe() != expected_name) {
        return false;
    }

    const auto klass = object->get_class();
    return klass != nullptr && klass->get_full_name() == L"Class /Script/UMG.Image";
} catch (...) {
    return false;
}

bool remove_everspace2_cinematic_bars(sdk::UObject* hud) try {
    if (!is_live_uobject_identity(hud)) {
        return false;
    }

    const auto top = read_object_property(hud, L"BarImageTop");
    const auto bottom = read_object_property(hud, L"BarImageBottom");
    if (!top.has_value() || !bottom.has_value() ||
        !is_everspace2_cinematic_bar(*top, L"BarImageTop") ||
        !is_everspace2_cinematic_bar(*bottom, L"BarImageBottom")) {
        return false;
    }

    const auto top_function = (*top)->get_class()->find_function(L"RemoveFromParent");
    const auto bottom_function = (*bottom)->get_class()->find_function(L"RemoveFromParent");
    if (top_function == nullptr || bottom_function == nullptr ||
        top_function->get_full_name() != L"Function /Script/UMG.Widget.RemoveFromParent" ||
        bottom_function->get_full_name() != L"Function /Script/UMG.Widget.RemoveFromParent") {
        return false;
    }

    (*top)->process_event(top_function, nullptr);
    (*bottom)->process_event(bottom_function, nullptr);
    return true;
} catch (...) {
    return false;
}

bool is_valid_uobject_basic(sdk::UObject* object) try {
    if (object == nullptr || IsBadReadPtr(object, sizeof(void*))) {
        return false;
    }

    const auto klass = object->get_class();
    return klass != nullptr && !IsBadReadPtr(klass, sizeof(void*));
} catch (...) {
    return false;
}

bool object_or_class_name_contains(sdk::UObject* object, std::wstring_view needle) try {
    if (!is_valid_uobject_basic(object)) {
        return false;
    }

    const auto full_name = object->get_full_name();
    if (contains_case_insensitive(full_name, needle)) {
        return true;
    }

    const auto klass = object->get_class();
    if (klass == nullptr) {
        return false;
    }

    return contains_case_insensitive(klass->get_full_name(), needle) ||
           contains_case_insensitive(klass->get_name_safe(), needle);
} catch (...) {
    return false;
}

std::wstring get_object_full_name_safe_wide(sdk::UObject* object) {
    if (!is_valid_uobject_basic(object)) {
        return {};
    }

    try {
        return object->get_full_name();
    } catch (...) {
        return {};
    }
}

bool is_runtime_object_full_name(std::wstring_view full_name) {
    if (full_name.empty()) {
        return false;
    }

    return full_name.rfind(L"Class ", 0) != 0 &&
           full_name.rfind(L"ScriptStruct ", 0) != 0 &&
           !contains_case_insensitive(full_name, L"Default__");
}

bool is_prospi_runtime_spectator_controller(sdk::UObject* object) {
    const auto full_name = get_object_full_name_safe_wide(object);
    return is_runtime_object_full_name(full_name) &&
           contains_case_insensitive(full_name, L"GfxSpectatorControllerUE_");
}

bool is_prospi_runtime_spectator_mesh_component(sdk::UObject* object) {
    const auto full_name = get_object_full_name_safe_wide(object);
    return is_runtime_object_full_name(full_name) &&
           contains_case_insensitive(full_name, L"SpectatorMeshComponent");
}

bool is_prospi_runtime_spectator_material(sdk::UObject* object) {
    const auto full_name = get_object_full_name_safe_wide(object);
    return is_runtime_object_full_name(full_name) &&
           contains_case_insensitive(full_name, L"GfxSpectatorControllerUE_") &&
           contains_case_insensitive(full_name, L"MaterialInstanceDynamic");
}

bool is_prospi_runtime_line_mesh_intersection(sdk::UObject* object) {
    const auto full_name = get_object_full_name_safe_wide(object);
    return is_runtime_object_full_name(full_name) &&
           contains_case_insensitive(full_name, L"LineMeshIntersection");
}

bool is_memory_writable(void* ptr, size_t size) {
    if (ptr == nullptr || size == 0 || IsBadReadPtr(ptr, size)) {
        return false;
    }

    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(ptr, &mbi, sizeof(mbi)) == 0) {
        return false;
    }

    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
        return false;
    }

    const auto protect = mbi.Protect & 0xff;
    return protect == PAGE_READWRITE ||
           protect == PAGE_WRITECOPY ||
           protect == PAGE_EXECUTE_READWRITE ||
           protect == PAGE_EXECUTE_WRITECOPY;
}

std::optional<uint8_t> read_object_byte_at(sdk::UObject* object, uintptr_t offset) try {
    if (!is_valid_uobject_basic(object)) {
        return std::nullopt;
    }

    const auto ptr = (uint8_t*)object + offset;
    if (IsBadReadPtr(ptr, sizeof(uint8_t))) {
        return std::nullopt;
    }

    return *ptr;
} catch (...) {
    return std::nullopt;
}

bool write_object_byte_at(sdk::UObject* object, uintptr_t offset, uint8_t value) try {
    if (!is_valid_uobject_basic(object)) {
        return false;
    }

    const auto ptr = (uint8_t*)object + offset;
    if (!is_memory_writable(ptr, sizeof(uint8_t))) {
        return false;
    }

    *ptr = value;
    return true;
} catch (...) {
    return false;
}

std::optional<sdk::UObject*> read_object_pointer_at(sdk::UObject* object, uintptr_t offset) try {
    if (!is_valid_uobject_basic(object)) {
        return std::nullopt;
    }

    const auto ptr = (sdk::UObject**)((uint8_t*)object + offset);
    if (IsBadReadPtr(ptr, sizeof(sdk::UObject*))) {
        return std::nullopt;
    }

    const auto value = *ptr;
    if (!is_valid_uobject_basic(value)) {
        return std::nullopt;
    }

    return value;
} catch (...) {
    return std::nullopt;
}

std::optional<float> read_object_float_property(sdk::UObject* object, std::wstring_view name) try {
    if (!is_valid_uobject_basic(object)) {
        return std::nullopt;
    }

    const auto klass = object->get_class();
    const auto prop = klass->find_property(name);
    if (prop == nullptr || prop->get_class() == nullptr) {
        return std::nullopt;
    }

    const auto prop_type = prop->get_class()->get_name().to_string();
    if (prop_type != L"FloatProperty") {
        return std::nullopt;
    }

    const auto value = *(float*)((uint8_t*)object + prop->get_offset());
    if (!std::isfinite(value)) {
        return std::nullopt;
    }

    return value;
} catch (...) {
    return std::nullopt;
}

std::optional<bool> read_object_bool_property(sdk::UObject* object, std::wstring_view name) try {
    if (!is_valid_uobject_basic(object)) {
        return std::nullopt;
    }

    const auto klass = object->get_class();
    const auto prop = klass->find_property(name);
    if (prop == nullptr || prop->get_class() == nullptr) {
        return std::nullopt;
    }

    const auto prop_type = prop->get_class()->get_name().to_string();
    if (prop_type != L"BoolProperty") {
        return std::nullopt;
    }

    return ((sdk::FBoolProperty*)prop)->get_value_from_object(object);
} catch (...) {
    return std::nullopt;
}

std::optional<int32_t> read_object_array_count_property(sdk::UObject* object, std::wstring_view name) try {
    if (!is_valid_uobject_basic(object)) {
        return std::nullopt;
    }

    const auto klass = object->get_class();
    const auto prop = klass->find_property(name);
    if (prop == nullptr || prop->get_class() == nullptr) {
        return std::nullopt;
    }

    const auto prop_type = prop->get_class()->get_name().to_string();
    if (prop_type != L"ArrayProperty") {
        return std::nullopt;
    }

    struct TArrayHeader {
        void* data{nullptr};
        int32_t count{0};
        int32_t capacity{0};
    };

    const auto array = (TArrayHeader*)((uint8_t*)object + prop->get_offset());
    if (array->count < 0 || array->count > 1'000'000 || array->capacity < array->count) {
        return std::nullopt;
    }

    return array->count;
} catch (...) {
    return std::nullopt;
}

std::vector<sdk::UObject*> read_object_array_object_property(sdk::UObject* object, std::wstring_view name, int32_t max_items = 64) try {
    std::vector<sdk::UObject*> result{};

    if (!is_valid_uobject_basic(object) || max_items <= 0) {
        return result;
    }

    const auto klass = object->get_class();
    if (klass == nullptr) {
        return result;
    }

    const auto prop = klass->find_property(name);
    if (prop == nullptr || prop->get_class() == nullptr) {
        return result;
    }

    const auto prop_type = prop->get_class()->get_name().to_string();
    if (prop_type != L"ArrayProperty") {
        return result;
    }

    struct TArrayHeader {
        sdk::UObject** data{nullptr};
        int32_t count{0};
        int32_t capacity{0};
    };

    const auto array = (TArrayHeader*)((uint8_t*)object + prop->get_offset());
    if (array->count <= 0 || array->count > max_items || array->capacity < array->count || array->data == nullptr) {
        return result;
    }

    if (IsBadReadPtr(array->data, sizeof(sdk::UObject*) * (size_t)array->count)) {
        return result;
    }

    result.reserve((size_t)array->count);
    for (int32_t i = 0; i < array->count; ++i) {
        const auto item = array->data[i];
        if (is_valid_uobject_basic(item)) {
            result.emplace_back(item);
        }
    }

    return result;
} catch (...) {
    return {};
}

std::optional<sdk::UObject*> call_object_object_function(sdk::UObject* object, std::wstring_view function_name) try {
    if (object == nullptr || IsBadReadPtr(object, sizeof(void*))) {
        return std::nullopt;
    }

    const auto klass = object->get_class();
    if (klass == nullptr) {
        return std::nullopt;
    }

    const auto fn = klass->find_function(function_name);
    if (fn == nullptr) {
        return std::nullopt;
    }

    struct ObjectReturnParams {
        sdk::UObject* ret{nullptr};
    } params{};

    object->process_event(fn, &params);
    if (params.ret == nullptr || IsBadReadPtr(params.ret, sizeof(void*))) {
        return std::nullopt;
    }

    return params.ret;
} catch (...) {
    return std::nullopt;
}

bool write_object_bool_property(sdk::UObject* object, std::wstring_view name, bool value) try {
    if (object == nullptr || IsBadReadPtr(object, sizeof(void*))) {
        return false;
    }

    const auto klass = object->get_class();
    if (klass == nullptr) {
        return false;
    }

    const auto prop = klass->find_property(name);
    if (prop == nullptr || prop->get_class() == nullptr) {
        return false;
    }

    const auto prop_type = prop->get_class()->get_name().to_string();
    if (prop_type != L"BoolProperty") {
        return false;
    }

    ((sdk::FBoolProperty*)prop)->set_value_in_object(object, value);
    return true;
} catch (...) {
    return false;
}

bool call_material_instance_set_scalar_parameter(sdk::UObject* material, std::wstring_view parameter_name, float value) try {
    if (!is_valid_uobject_basic(material) || parameter_name.empty() || !std::isfinite(value)) {
        return false;
    }

    const auto klass = material->get_class();
    if (klass == nullptr) {
        return false;
    }

    const auto fn = klass->find_function(L"SetScalarParameterValue");
    if (fn == nullptr) {
        return false;
    }

    sdk::ReflectedNameCall params{fn};
    params.write_name(L"ParameterName", sdk::OwnedFName{parameter_name});
    params.write(L"Value", value);
    return params.invoke(material);
} catch (...) {
    return false;
}

bool write_object_float_property(sdk::UObject* object, std::wstring_view name, float value) try {
    if (object == nullptr || IsBadReadPtr(object, sizeof(void*)) || !std::isfinite(value)) {
        return false;
    }

    const auto klass = object->get_class();
    if (klass == nullptr) {
        return false;
    }

    const auto prop = klass->find_property(name);
    if (prop == nullptr || prop->get_class() == nullptr) {
        return false;
    }

    const auto prop_type = prop->get_class()->get_name().to_string();
    if (prop_type != L"FloatProperty") {
        return false;
    }

    *(float*)((uint8_t*)object + prop->get_offset()) = value;
    return true;
} catch (...) {
    return false;
}

bool write_struct_float_property(sdk::UObject* object, std::wstring_view struct_property, std::wstring_view field_name, float value) try {
    if (object == nullptr || IsBadReadPtr(object, sizeof(void*)) || !std::isfinite(value)) {
        return false;
    }

    const auto klass = object->get_class();
    if (klass == nullptr) {
        return false;
    }

    const auto prop = (sdk::FStructProperty*)klass->find_property(struct_property);
    if (prop == nullptr || prop->get_class() == nullptr || prop->get_class()->get_name().to_string() != L"StructProperty") {
        return false;
    }

    const auto structure = prop->get_struct();
    if (structure == nullptr) {
        return false;
    }

    const auto field = structure->find_property(field_name);
    if (field == nullptr || field->get_class() == nullptr || field->get_class()->get_name().to_string() != L"FloatProperty") {
        return false;
    }

    *(float*)((uint8_t*)object + prop->get_offset() + field->get_offset()) = value;
    return true;
} catch (...) {
    return false;
}

std::optional<sdk::UObject*> read_struct_object_field(sdk::UObject* object, std::wstring_view struct_property, size_t field_offset) try {
    if (object == nullptr || IsBadReadPtr(object, sizeof(void*))) {
        return std::nullopt;
    }

    const auto klass = object->get_class();
    if (klass == nullptr) {
        return std::nullopt;
    }

    const auto prop = klass->find_property(struct_property);
    if (prop == nullptr || prop->get_class() == nullptr) {
        return std::nullopt;
    }

    const auto prop_type = prop->get_class()->get_name().to_string();
    if (prop_type != L"StructProperty") {
        return std::nullopt;
    }

    const auto value_addr = (uint8_t*)object + prop->get_offset() + field_offset;
    if (IsBadReadPtr(value_addr, sizeof(sdk::UObject*))) {
        return std::nullopt;
    }

    const auto value = *(sdk::UObject**)value_addr;
    if (value == nullptr || IsBadReadPtr(value, sizeof(void*))) {
        return std::nullopt;
    }

    return value;
} catch (...) {
    return std::nullopt;
}

std::optional<bool> call_object_bool_function(sdk::UObject* object, std::wstring_view function_name) try {
    if (object == nullptr || IsBadReadPtr(object, sizeof(void*))) {
        return std::nullopt;
    }

    const auto klass = object->get_class();
    if (klass == nullptr) {
        return std::nullopt;
    }

    const auto fn = klass->find_function(function_name);
    if (fn == nullptr) {
        return std::nullopt;
    }

    struct BoolReturnParams {
        bool ret{false};
    } params{};

    object->process_event(fn, &params);
    return params.ret;
} catch (...) {
    return std::nullopt;
}

std::string get_log_object_name(sdk::UObject* object) {
    if (object == nullptr || IsBadReadPtr(object, sizeof(void*))) {
        return "null";
    }

    try {
        return utility::narrow(object->get_full_name());
    } catch (...) {
        return "unresolved";
    }
}

bool has_property_named(sdk::UClass* klass, std::wstring_view name) try {
    return klass != nullptr && klass->find_property(name) != nullptr;
} catch (...) {
    return false;
}

sdk::FBoolProperty* get_bool_property_descriptor(sdk::UClass* klass, std::wstring_view name) try {
    if (klass == nullptr || IsBadReadPtr(klass, sizeof(void*))) {
        return nullptr;
    }

    const auto prop = klass->find_property(name);
    if (prop == nullptr || prop->get_class() == nullptr) {
        return nullptr;
    }

    if (prop->get_class()->get_name().to_string() != L"BoolProperty") {
        return nullptr;
    }

    return (sdk::FBoolProperty*)prop;
} catch (...) {
    return nullptr;
}

bool is_subnautica2_save_thumbnail_settings_class(sdk::UClass* klass) try {
    const auto thumbnails_enabled = get_bool_property_descriptor(klass, L"ThumbnailsEnabled");
    if (thumbnails_enabled == nullptr) {
        return false;
    }

    // Keep the guard narrow to the UWE save-thumbnail settings shape instead
    // of mutating any random class that happens to expose ThumbnailsEnabled.
    return has_property_named(klass, L"ThumbnailWidth") ||
           has_property_named(klass, L"ThumbnailHeight") ||
           has_property_named(klass, L"ScreenShotTimeout") ||
           has_property_named(klass, L"AutoSaveThumbnailFrequency");
} catch (...) {
    return false;
}

bool disable_subnautica2_save_thumbnails_on_object(sdk::UObject* object) try {
    if (object == nullptr || IsBadReadPtr(object, sizeof(void*))) {
        return false;
    }

    const auto klass = object->get_class();
    if (!is_subnautica2_save_thumbnail_settings_class(klass)) {
        return false;
    }

    const auto thumbnails_enabled = get_bool_property_descriptor(klass, L"ThumbnailsEnabled");
    if (thumbnails_enabled == nullptr) {
        return false;
    }

    if (thumbnails_enabled->get_value_from_object(object)) {
        thumbnails_enabled->set_value_in_object(object, false);
    }

    SPDLOG_INFO(
        "[Subnautica2][SaveThumbnailGuard] Disabled save thumbnails on {}",
        get_log_object_name(object));
    return true;
} catch (...) {
    return false;
}

std::vector<sdk::UObject*> get_live_objects_by_class_name(const std::wstring& class_name) {
    std::vector<sdk::UObject*> result{};

    const auto klass = sdk::find_uobject<sdk::UClass>(class_name);
    if (klass == nullptr) {
        return result;
    }

    auto& object_hook = UObjectHook::get();
    object_hook->activate();

    const auto cdo = klass->get_class_default_object();
    for (auto object_base : object_hook->get_objects_by_class(klass)) {
        if (object_base == nullptr || object_base == cdo) {
            continue;
        }

        auto object = (sdk::UObject*)object_base;
        if (object_hook->exists(object)) {
            result.push_back(object);
        }
    }

    return result;
}

bool write_camera_component_fullscreen_aspect(sdk::UObject* camera_component, float aspect_ratio) {
    if (camera_component == nullptr || !std::isfinite(aspect_ratio) || aspect_ratio <= 0.1f) {
        return false;
    }

    bool wrote = false;
    wrote |= write_object_bool_property(camera_component, L"bConstrainAspectRatio", false);
    wrote |= write_object_bool_property(camera_component, L"bOverrideAspectRatioAxisConstraint", false);
    wrote |= write_object_bool_property(camera_component, L"bScaleResolutionWithOverscan", false);
    wrote |= write_object_bool_property(camera_component, L"bCropOverscan", false);
    wrote |= write_object_float_property(camera_component, L"AspectRatio", aspect_ratio);
    wrote |= write_object_float_property(camera_component, L"Overscan", 0.0f);
    wrote |= write_struct_float_property(camera_component, L"CropSettings", L"AspectRatio", aspect_ratio);
    return wrote;
}

sdk::UObject* get_first_live_object_by_class_name(const std::wstring& class_name) {
    const auto objects = get_live_objects_by_class_name(class_name);
    return objects.empty() ? nullptr : objects.front();
}

std::optional<sdk::UObject*> read_pcm_view_target(sdk::APlayerCameraManager* pcm) try {
    struct ViewTargetResolver {
        bool attempted{false};
        bool valid{false};
        int32_t view_target_offset{-1};
        int32_t target_offset{-1};
    };

    static ViewTargetResolver resolver{};

    if (pcm == nullptr) {
        return std::nullopt;
    }

    if (!resolver.attempted) {
        resolver.attempted = true;

        const auto pcm_class = sdk::APlayerCameraManager::static_class();
        if (pcm_class != nullptr) {
            if (const auto view_target_prop = (sdk::FStructProperty*)pcm_class->find_property(L"ViewTarget"); view_target_prop != nullptr) {
                if (const auto view_target_struct = view_target_prop->get_struct(); view_target_struct != nullptr) {
                    if (const auto target_prop = view_target_struct->find_property(L"Target"); target_prop != nullptr) {
                        resolver.view_target_offset = view_target_prop->get_offset();
                        resolver.target_offset = target_prop->get_offset();
                        resolver.valid = true;
                    }
                }
            }
        }
    }

    if (!resolver.valid) {
        return std::nullopt;
    }

    const auto target = *(sdk::UObject**)((uint8_t*)pcm + resolver.view_target_offset + resolver.target_offset);
    if (target == nullptr || IsBadReadPtr(target, sizeof(void*))) {
        return std::nullopt;
    }

    return target;
} catch (...) {
    return std::nullopt;
}

sdk::APlayerCameraManager* get_primary_player_camera_manager(sdk::UGameEngine* engine) {
    auto world = engine != nullptr ? engine->get_world() : nullptr;
    auto gameplay = sdk::UGameplayStatics::get();

    if (world == nullptr || gameplay == nullptr) {
        return nullptr;
    }

    auto pc = gameplay->get_player_controller(world, 0);
    return pc != nullptr ? pc->get_player_camera_manager() : nullptr;
}

std::optional<std::wstring> find_shf_bink_url() {
    static const std::wstring tool_class_name = L"BlueprintGeneratedClass /Game/Cinematic/Asset/BinkPlayer/CS_BinkPlayTool.CS_BinkPlayTool_C";
    static const std::wstring player_class_name = L"Class /Script/BinkMediaPlayer.BinkMediaPlayer";

    constexpr std::wstring_view target_movie = L"noce_prerender_sc0101_l1_bk";

    for (auto* tool : get_live_objects_by_class_name(tool_class_name)) {
        for (const auto property_name : {L"CurrentBinkLinkUrl", L"BinkLinkUrl"}) {
            if (const auto url = read_object_text_property(tool, property_name); url.has_value() && contains_case_insensitive(*url, target_movie)) {
                return url;
            }
        }

        if (const auto player = read_object_property(tool, L"CurrentBinkPlayerSource"); player.has_value() && *player != nullptr) {
            if (const auto url = read_object_text_property(*player, L"URL"); url.has_value() && contains_case_insensitive(*url, target_movie)) {
                return url;
            }
        }
    }

    for (auto* player : get_live_objects_by_class_name(player_class_name)) {
        if (const auto url = read_object_text_property(player, L"URL"); url.has_value() && contains_case_insensitive(*url, target_movie)) {
            return url;
        }
    }

    return std::nullopt;
}

struct ShfAuto2DDecision {
    bool should_force{false};
    std::wstring cutscene{};
    std::wstring url{};
    std::wstring target{};
    std::optional<float> fov{};
};

ShfAuto2DDecision evaluate_shf_auto_2d(sdk::UGameEngine* engine) {
    static const std::wstring widget_class_name = L"WidgetBlueprintGeneratedClass /Game/UI/Cutscene/WBP_Cutscene.WBP_Cutscene_C";

    ShfAuto2DDecision decision{};

    sdk::UObject* widget = nullptr;
    for (auto* candidate : get_live_objects_by_class_name(widget_class_name)) {
        const auto candidate_cutscene = read_object_text_property(candidate, L"CutsceneName");
        if (candidate_cutscene.has_value() && *candidate_cutscene == L"LS_SC0101_L1_M") {
            widget = candidate;
            decision.cutscene = *candidate_cutscene;
            break;
        }
    }

    if (widget == nullptr) {
        return decision;
    }

    const auto bink_url = find_shf_bink_url();
    if (!bink_url.has_value()) {
        return decision;
    }

    decision.url = *bink_url;

    auto* pcm = get_primary_player_camera_manager(engine);
    decision.fov = read_game_fov(pcm);
    if (!decision.fov.has_value() || *decision.fov < 37.3f || *decision.fov > 37.7f) {
        return decision;
    }

    if (const auto target = read_pcm_view_target(pcm); target.has_value() && *target != nullptr) {
        decision.target = (*target)->get_full_name();
        if (!contains_case_insensitive(decision.target, L"CineCameraActor")) {
            return decision;
        }
    }

    decision.should_force = true;
    return decision;
}

struct MixtapeAuto2DDecision {
    bool should_force{false};
    std::string reason{};
    std::string player{};
    std::string url{};
    std::optional<bool> playing{};
    std::optional<bool> preparing{};
    std::optional<bool> buffering{};
    std::optional<bool> ready{};
};

bool looks_like_mixtape_bink_url(std::wstring_view value) {
    return contains_case_insensitive(value, L".bk2") ||
           contains_case_insensitive(value, L".bik") ||
           contains_case_insensitive(value, L"/movies/") ||
           contains_case_insensitive(value, L"\\movies\\");
}

std::optional<std::wstring> read_mixtape_bink_url(sdk::UObject* player) {
    for (const auto property_name : {L"URL", L"Url", L"MediaUrl", L"MediaURL"}) {
        const auto url = read_object_text_property(player, property_name);
        if (url.has_value() && !url->empty()) {
            return url;
        }
    }

    return std::nullopt;
}

bool is_mixtape_bink_media_player_active(sdk::UObject* player, MixtapeAuto2DDecision& decision) {
    decision.playing = call_object_bool_function(player, L"IsPlaying");
    decision.preparing = call_object_bool_function(player, L"IsPreparing");
    decision.buffering = call_object_bool_function(player, L"IsBuffering");
    decision.ready = call_object_bool_function(player, L"IsReady");

    if (decision.playing.value_or(false)) {
        decision.reason = "bink-playing";
        return true;
    }

    if (decision.preparing.value_or(false) || decision.buffering.value_or(false)) {
        decision.reason = "bink-loading";
        return true;
    }

    return false;
}

MixtapeAuto2DDecision evaluate_mixtape_auto_2d(sdk::UGameEngine* engine) {
    (void)engine;

    static const std::wstring bink_player_class_name = L"Class /Script/BinkMediaPlayer.BinkMediaPlayer";

    for (auto* player : get_live_objects_by_class_name(bink_player_class_name)) {
        MixtapeAuto2DDecision decision{};
        decision.player = get_log_object_name(player);

        const auto url = read_mixtape_bink_url(player);
        if (url.has_value()) {
            decision.url = utility::narrow(*url);
        }

        if (!url.has_value() || !looks_like_mixtape_bink_url(*url)) {
            continue;
        }

        if (is_mixtape_bink_media_player_active(player, decision)) {
            decision.should_force = true;
            return decision;
        }
    }

    return {};
}

struct TheSinkingCity2BinkUiDecision {
    bool active{false};
    std::string widget{};
    std::string player{};
    std::string url{};
    std::optional<bool> initialized{};
    std::optional<bool> playing{};
    std::optional<bool> paused{};
};

TheSinkingCity2BinkUiDecision evaluate_the_sinking_city_2_bink_ui(sdk::UGameEngine* engine) try {
    (void)engine;

    static const std::wstring widget_class_name =
        L"WidgetBlueprintGeneratedClass /Game/Blueprints/UI/Widgets/Cinematics/BinkVideoWidget.BinkVideoWidget_C";
    static const std::wstring player_class_name = L"Class /Script/BinkMediaPlayer.BinkMediaPlayer";
    static constexpr std::wstring_view expected_player_name =
        L"/NarrationFeatures/VideoStarterBinkPlayer.VideoStarterBinkPlayer";

    sdk::UObject* visible_widget{};
    for (auto* widget : get_live_objects_by_class_name(widget_class_name)) {
        const auto in_viewport = call_object_bool_function(widget, L"IsInViewport");
        const auto visible = call_object_bool_function(widget, L"IsVisible");
        const bool is_visible = visible.has_value() ? *visible : in_viewport.value_or(false);

        if (is_visible) {
            visible_widget = widget;
            break;
        }
    }

    if (visible_widget == nullptr) {
        return {};
    }

    for (auto* player : get_live_objects_by_class_name(player_class_name)) {
        const auto player_name = player->get_full_name();
        if (player_name.find(expected_player_name) == std::wstring::npos) {
            continue;
        }

        TheSinkingCity2BinkUiDecision decision{};
        decision.widget = get_log_object_name(visible_widget);
        decision.player = utility::narrow(player_name);
        decision.initialized = call_object_bool_function(player, L"IsInitialized");
        decision.playing = call_object_bool_function(player, L"IsPlaying");
        decision.paused = call_object_bool_function(player, L"IsPaused");

        const auto url = read_mixtape_bink_url(player);
        if (url.has_value()) {
            decision.url = utility::narrow(*url);
        }

        // Visibility and initialization intentionally keep the layer active
        // while Bink is paused; IsPlaying alone drops out on pause screens.
        decision.active = decision.initialized.value_or(false) &&
                          url.has_value() && contains_case_insensitive(*url, L".bk2");
        return decision;
    }

    return {};
} catch (...) {
    SPDLOG_WARNING_EVERY_N_SEC(
        5,
        "[TheSinkingCity2][BinkUI] Failed closed while validating the movie widget/player");
    return {};
}

safetyhook::InlineHook g_the_sinking_city_2_bink_per_frame_info_hook{};
std::once_flag g_the_sinking_city_2_bink_per_frame_info_hook_once{};
std::atomic_bool g_the_sinking_city_2_bink_per_frame_info_hook_ready{false};

// UE5.8.2 Bink's overlay path passes this 32-byte packet immediately before
// drawing to the viewport target. Redirecting this one packet keeps Bink's
// decode, timing, pause, and aspect-ratio behavior intact while moving the
// actual draw into UEVR's dedicated UI texture.
struct TheSinkingCity2BinkPerFrameInfo {
    void* rhi_command_list{};
    void* render_target{};
    int32_t target_kind{};
    int32_t width{};
    int32_t height{};
    int32_t hdr_output{};
};

static_assert(sizeof(TheSinkingCity2BinkPerFrameInfo) == 0x20);
static_assert(offsetof(TheSinkingCity2BinkPerFrameInfo, render_target) == 0x8);
static_assert(offsetof(TheSinkingCity2BinkPerFrameInfo, width) == 0x14);

void the_sinking_city_2_bink_set_per_frame_info(const TheSinkingCity2BinkPerFrameInfo* frame_info) {
    if (frame_info == nullptr || frame_info->rhi_command_list == nullptr ||
        frame_info->render_target == nullptr || frame_info->target_kind != 4 ||
        frame_info->width <= 0 || frame_info->height <= 0)
    {
        g_the_sinking_city_2_bink_per_frame_info_hook.call<void>(frame_info);
        return;
    }

    auto& vr = VR::get();
    if (vr == nullptr || !vr->is_the_sinking_city_2_bink_ui_active()) {
        g_the_sinking_city_2_bink_per_frame_info_hook.call<void>(frame_info);
        return;
    }

    auto& fake_stereo_hook = vr->get_fake_stereo_hook();
    auto* const render_target_manager =
        fake_stereo_hook != nullptr ? fake_stereo_hook->get_render_target_manager() : nullptr;
    auto* const dedicated_ui_target =
        render_target_manager != nullptr ? render_target_manager->get_dedicated_ui_target() : nullptr;
    const auto dedicated_ui_width =
        render_target_manager != nullptr ? render_target_manager->get_dedicated_ui_width() : 0;
    const auto dedicated_ui_height =
        render_target_manager != nullptr ? render_target_manager->get_dedicated_ui_height() : 0;

    if (dedicated_ui_target == nullptr || dedicated_ui_width == 0 || dedicated_ui_height == 0 ||
        dedicated_ui_width > 16384 || dedicated_ui_height > 16384 ||
        frame_info->render_target == dedicated_ui_target)
    {
        g_the_sinking_city_2_bink_per_frame_info_hook.call<void>(frame_info);
        return;
    }

    auto redirected = *frame_info;
    redirected.render_target = dedicated_ui_target;
    redirected.width = static_cast<int32_t>(dedicated_ui_width);
    redirected.height = static_cast<int32_t>(dedicated_ui_height);
    redirected.hdr_output = 0;

    SPDLOG_INFO_ONCE(
        "[TheSinkingCity2][BinkUI] Redirecting the native Bink overlay from the viewport target {:x} "
        "({}x{}) to the dedicated UI target {:x} ({}x{})",
        reinterpret_cast<uintptr_t>(frame_info->render_target),
        frame_info->width,
        frame_info->height,
        reinterpret_cast<uintptr_t>(dedicated_ui_target),
        dedicated_ui_width,
        dedicated_ui_height);
    g_the_sinking_city_2_bink_per_frame_info_hook.call<void>(&redirected);
}

bool ensure_the_sinking_city_2_bink_target_hook() {
    std::call_once(g_the_sinking_city_2_bink_per_frame_info_hook_once, []() {
        const auto module = utility::get_executable();
        const auto module_size = utility::get_module_size(module).value_or(0);
        const auto module_base = reinterpret_cast<uintptr_t>(module);
        const auto module_end = module_base + module_size;

        if (module == nullptr || module_size == 0 || module_end < module_base) {
            SPDLOG_WARN("[TheSinkingCity2][BinkUI] Executable image was unavailable; leaving Bink rendering untouched");
            return;
        }

        // BinkPluginSetPerFrameInfo in the shipped UE5.8.0 executable. The
        // complete two-MOVUPS body is unique and an update fails open if it
        // changes rather than falling back to an RVA.
        static constexpr std::string_view pattern =
            "0F 10 01 0F 11 05 ? ? ? ? 0F 10 49 10 0F 11 0D ? ? ? ? C3";
        const auto target = utility::scan(module_base, module_size, std::string{pattern});

        if (!target.has_value()) {
            SPDLOG_WARN("[TheSinkingCity2][BinkUI] Native Bink target signature was not found; leaving Bink rendering untouched");
            return;
        }

        const auto next = *target + 1;
        if (next >= module_end ||
            utility::scan(next, module_end - next, std::string{pattern}).has_value())
        {
            SPDLOG_WARN("[TheSinkingCity2][BinkUI] Native Bink target signature was ambiguous; leaving Bink rendering untouched");
            return;
        }

        auto hook = safetyhook::create_inline(
            reinterpret_cast<void*>(*target),
            &the_sinking_city_2_bink_set_per_frame_info,
            safetyhook::InlineHook::StartDisabled);
        if (!hook) {
            SPDLOG_WARN("[TheSinkingCity2][BinkUI] Failed to create the native Bink target hook; leaving Bink rendering untouched");
            return;
        }

        g_the_sinking_city_2_bink_per_frame_info_hook = std::move(hook);
        const auto enabled = g_the_sinking_city_2_bink_per_frame_info_hook.enable();
        if (!enabled.has_value()) {
            (void)g_the_sinking_city_2_bink_per_frame_info_hook.disable();
            SPDLOG_WARN("[TheSinkingCity2][BinkUI] Failed to enable the native Bink target hook; leaving Bink rendering untouched");
            return;
        }

        g_the_sinking_city_2_bink_per_frame_info_hook_ready.store(true, std::memory_order_release);
        SPDLOG_INFO("[TheSinkingCity2][BinkUI] Native Bink dedicated-UI redirect armed at {:x}", *target);
    });

    return g_the_sinking_city_2_bink_per_frame_info_hook_ready.load(std::memory_order_acquire);
}

safetyhook::InlineHook g_halo_electra_present_video_frame_hook{};
safetyhook::InlineHook g_halo_electra_video_flush_hook{};
safetyhook::InlineHook g_halo_electra_open_hook{};
std::once_flag g_halo_electra_hook_once{};
std::atomic_bool g_halo_electra_hooks_ready{false};
std::atomic<uintptr_t> g_halo_electra_active_player{};
std::atomic<uint64_t> g_halo_electra_present_count{};
std::atomic<uint64_t> g_halo_electra_flush_count{};
std::atomic<uint64_t> g_halo_electra_open_count{};
std::array<std::atomic<uintptr_t>, 8> g_halo_electra_cinematic_players{};

constexpr uintptr_t HALO_ELECTRA_ADAPTER_OFFSET = 0x28;

struct HaloNativeFString {
    const wchar_t* data{};
    int32_t count{};
    int32_t capacity{};
};

bool halo_native_string_contains(const wchar_t* value, size_t length, std::wstring_view needle) {
    if (value == nullptr || needle.empty() || length < needle.size()) {
        return false;
    }

    for (size_t i = 0; i + needle.size() <= length; ++i) {
        bool matched = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            if (std::towlower(value[i + j]) != std::towlower(needle[j])) {
                matched = false;
                break;
            }
        }

        if (matched) {
            return true;
        }
    }

    return false;
}

bool halo_is_prerender_url(const HaloNativeFString* url) {
    if (url == nullptr || url->data == nullptr || url->count <= 1 ||
        url->count > 32768 || url->capacity < url->count)
    {
        return false;
    }

    auto length = static_cast<size_t>(url->count);
    if (url->data[length - 1] == L'\0') {
        --length;
    }

    return halo_native_string_contains(url->data, length, L"cinematic") &&
           halo_native_string_contains(url->data, length, L"prerender") &&
           halo_native_string_contains(url->data, length, L".mp4");
}

bool halo_is_classified_cinematic_player(uintptr_t player) {
    for (const auto& slot : g_halo_electra_cinematic_players) {
        if (slot.load(std::memory_order_acquire) == player) {
            return true;
        }
    }

    return false;
}

bool halo_set_cinematic_player(uintptr_t player, bool cinematic) {
    if (player == 0) {
        return false;
    }

    if (!cinematic) {
        for (auto& slot : g_halo_electra_cinematic_players) {
            auto expected = player;
            slot.compare_exchange_strong(expected, 0, std::memory_order_release, std::memory_order_relaxed);
        }

        auto active_player = player;
        g_halo_electra_active_player.compare_exchange_strong(
            active_player,
            0,
            std::memory_order_release,
            std::memory_order_relaxed);
        return true;
    }

    if (halo_is_classified_cinematic_player(player)) {
        return true;
    }

    for (auto& slot : g_halo_electra_cinematic_players) {
        uintptr_t empty{};
        if (slot.compare_exchange_strong(empty, player, std::memory_order_release, std::memory_order_relaxed)) {
            return true;
        }
    }

    return false;
}

bool halo_electra_open(void* player, const HaloNativeFString* url, const void* options, const void* player_options) {
    const auto adapter = reinterpret_cast<uintptr_t>(player) + HALO_ELECTRA_ADAPTER_OFFSET;
    const auto cinematic = halo_is_prerender_url(url);
    const auto tracked = halo_set_cinematic_player(adapter, cinematic);

    const auto result = g_halo_electra_open_hook.call<bool>(player, url, options, player_options);
    if (!result) {
        halo_set_cinematic_player(adapter, false);
    }

    const auto open_count = g_halo_electra_open_count.fetch_add(1, std::memory_order_relaxed) + 1;
    try {
        std::string logged_url{"<invalid>"};
        if (url != nullptr && url->data != nullptr && url->count > 0 && url->count <= 32768 && url->capacity >= url->count) {
            auto length = static_cast<size_t>(url->count);
            if (length > 0 && url->data[length - 1] == L'\0') {
                --length;
            }
            logged_url = utility::narrow(std::wstring_view{url->data, length});
        }

        SPDLOG_INFO(
            "[Halo][Electra] Open count={} player={:x} adapter={:x} cinematic={} tracked={} result={} url={}",
            open_count,
            reinterpret_cast<uintptr_t>(player),
            adapter,
            cinematic,
            tracked,
            result,
            logged_url);
    } catch (...) {
        SPDLOG_INFO(
            "[Halo][Electra] Open count={} player={:x} adapter={:x} cinematic={} tracked={} result={} url=<log-failed>",
            open_count,
            reinterpret_cast<uintptr_t>(player),
            adapter,
            cinematic,
            tracked,
            result);
    }
    return result;
}

void halo_electra_present_video_frame(void* player, const void* video_frame) {
    // This runs on an Electra decoder thread. Keep it allocation-, lock-, and log-free.
    const auto player_address = reinterpret_cast<uintptr_t>(player);
    if (halo_is_classified_cinematic_player(player_address)) {
        g_halo_electra_active_player.store(player_address, std::memory_order_release);
        g_halo_electra_present_count.fetch_add(1, std::memory_order_relaxed);
    }
    g_halo_electra_present_video_frame_hook.call<void>(player, video_frame);
}

void halo_electra_video_flush(void* player) {
    g_halo_electra_video_flush_hook.call<void>(player);

    auto active_player = reinterpret_cast<uintptr_t>(player);
    g_halo_electra_active_player.compare_exchange_strong(
        active_player,
        0,
        std::memory_order_release,
        std::memory_order_relaxed);
    g_halo_electra_flush_count.fetch_add(1, std::memory_order_relaxed);
}

bool ensure_halo_electra_native_hooks() {
    std::call_once(g_halo_electra_hook_once, []() {
        const auto module = utility::get_executable();
        if (module == nullptr) {
            SPDLOG_WARN("[Halo][Electra] Executable module was unavailable; native cinematic detection is disabled");
            return;
        }

        // UE5.5 FElectraPlayerPlugin::PresentVideoFrame. An update that changes
        // this complete prologue safely disables the game-specific path.
        const auto present_video_frame = utility::scan(
            module,
            "48 8B C4 48 89 48 08 53 48 81 EC 80 00 00 00 "
            "48 89 68 F0 48 8D 99 88 00 00 00 48 89 70 E8");

        // FElectraPlayerPlugin::Open(const FString&, const IMediaOptions*,
        // const FMediaPlayerOptions*). This lets us distinguish the menu's
        // Electra background from Halo's CinematicsPreRenders MP4s.
        const auto open = utility::scan(
            module,
            "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 48 FD FF FF "
            "48 81 EC B8 03 00 00 C5 F8");

        // OnVideoFlush, OnAudioFlush, and OnSubtitleFlush share a prologue.
        // The FetchVideo vcall at +0x98 uniquely identifies OnVideoFlush; the
        // hook starts 0x88 bytes before this internal signature.
        const auto video_flush_body = utility::scan(
            module,
            "40 00 89 6C 24 41 66 89 74 24 45 40 88 7C 24 47 "
            "FF 50 48 84 C0 75 A4 48 8B 5C 24 28");

        if (!present_video_frame || !open || !video_flush_body ||
            *video_flush_body < reinterpret_cast<uintptr_t>(module) + 0x88)
        {
            SPDLOG_WARN(
                "[Halo][Electra] Native signatures were not found (open={} present={} flush={}); leaving Halo rendering untouched",
                open.has_value(),
                present_video_frame.has_value(),
                video_flush_body.has_value());
            return;
        }

        const auto video_flush = *video_flush_body - 0x88;
        auto present_hook = safetyhook::create_inline(
            reinterpret_cast<void*>(*present_video_frame),
            &halo_electra_present_video_frame,
            safetyhook::InlineHook::StartDisabled);
        auto flush_hook = safetyhook::create_inline(
            reinterpret_cast<void*>(video_flush),
            &halo_electra_video_flush,
            safetyhook::InlineHook::StartDisabled);
        auto open_hook = safetyhook::create_inline(
            reinterpret_cast<void*>(*open),
            &halo_electra_open,
            safetyhook::InlineHook::StartDisabled);

        if (!present_hook || !flush_hook || !open_hook) {
            SPDLOG_WARN(
                "[Halo][Electra] Failed to create native hooks (open={} present={} flush={}); leaving Halo rendering untouched",
                static_cast<bool>(open_hook),
                static_cast<bool>(present_hook),
                static_cast<bool>(flush_hook));
            return;
        }

        g_halo_electra_present_video_frame_hook = std::move(present_hook);
        g_halo_electra_video_flush_hook = std::move(flush_hook);
        g_halo_electra_open_hook = std::move(open_hook);

        const auto open_enable = g_halo_electra_open_hook.enable();
        if (!open_enable.has_value()) {
            (void)g_halo_electra_open_hook.disable();
            SPDLOG_WARN(
                "[Halo][Electra] Failed to enable the native Open hook; leaving Halo rendering untouched");
            return;
        }

        const auto flush_enable = g_halo_electra_video_flush_hook.enable();
        if (!flush_enable.has_value()) {
            (void)g_halo_electra_open_hook.disable();
            (void)g_halo_electra_video_flush_hook.disable();
            SPDLOG_WARN(
                "[Halo][Electra] Failed to enable the native flush hook; leaving Halo rendering untouched");
            return;
        }

        const auto present_enable = g_halo_electra_present_video_frame_hook.enable();
        if (!present_enable.has_value()) {
            (void)g_halo_electra_open_hook.disable();
            (void)g_halo_electra_video_flush_hook.disable();
            (void)g_halo_electra_present_video_frame_hook.disable();
            SPDLOG_WARN(
                "[Halo][Electra] Failed to enable the native frame hook; leaving Halo rendering untouched");
            return;
        }

        g_halo_electra_hooks_ready.store(true, std::memory_order_release);
        SPDLOG_INFO(
            "[Halo][Electra] Native URL filter armed at open={:x} present={:x} flush={:x}; frame callbacks only update atomics",
            *open,
            *present_video_frame,
            video_flush);
    });

    return g_halo_electra_hooks_ready.load(std::memory_order_acquire);
}
}

bool VR::should_ignore_native_stereo_fix_for_avowed_sync() const {
    if (!is_avowed_executable() || !m_native_stereo_fix->value()) {
        return false;
    }

    if (m_rendering_method->value() != RenderingMethod::SYNCHRONIZED) {
        return false;
    }

    SPDLOG_INFO_ONCE("[Avowed][NativeStereoFix] Ignoring Native Stereo Fix while Synced Sequential rendering is active");
    return true;
}

bool VR::should_force_native_stereo_fix_same_pass() const {
    if (is_using_mono()) { return false; }
    if (!m_native_stereo_fix->value() || is_using_afr() || !stalker2_native_fix_requires_same_pass_cached()) {
        return false;
    }

    // Both validated Stalker2 layouts tear down renderer-owned allocations if
    // Native Fix preserves a synthetic SECONDARY renderer transaction. Keep
    // the original same-pass handoff for Native Fix only; Native and Synced
    // rendering remain unchanged.
    SPDLOG_INFO_ONCE("[Stalker2][NativeStereoFix] Forcing Same Stereo Pass for the validated runtime");
    return true;
}

bool VR::is_stalker2_native_fix_experiment_enabled() const {
    if (!m_stalker2_native_pair_experiment->value() || !is_native_stereo_fix_enabled() ||
        !g_framework || !g_framework->is_dx12()) { return false; }
    static const bool target = [] {
        const auto path = utility::get_module_pathw(utility::get_executable());
        return path && uevr::stalker2_native::is_executable(*path) &&
            uevr::games::should_use_stalker2_ue55_native_fix_capture_layout(*path,
            sdk::search_for_version(utility::get_executable()).value_or(L"0.00"),
            sdk::get_file_version_info().dwFileVersionMS, true, true);
    }();
    const auto* runtime = get_runtime();
    return uevr::stalker2_native::Scope{m_stalker2_native_pair_experiment->value(), target,
        g_framework != nullptr && g_framework->is_dx12(), is_native_stereo_fix_enabled(),
        runtime != nullptr && runtime->is_openxr() && runtime->loaded, is_native_stereo_fix_texture_array_submit_enabled(),
        is_using_2d_screen()}.enabled();
}

bool VR::is_stalker2_openvr_pair_experiment_enabled() const {
    const auto* runtime = get_runtime();
    if (!runtime || !runtime->is_openvr() || !runtime->ready() ||
        !m_stalker2_native_pair_experiment->value() || !is_native_stereo_fix_enabled() ||
        !g_framework || !g_framework->is_dx12() || !is_using_native_stereo() || is_using_2d_screen() ||
        is_extreme_compatibility_mode_enabled() || is_stereo_emulation_enabled() ||
        is_splitscreen_compatibility_enabled() || is_sceneview_compatibility_enabled()) { return false; }
    static const bool target = [] {
        const auto path = utility::get_module_pathw(utility::get_executable());
        return path && uevr::stalker2_native::is_executable(*path) &&
            uevr::games::should_use_stalker2_ue55_native_fix_capture_layout(*path,
                sdk::search_for_version(utility::get_executable()).value_or(L"0.00"),
                sdk::get_file_version_info().dwFileVersionMS, true, true);
    }();
    return target;
}

bool VR::can_use_native_rhi_command_page_checks() const {
    return g_framework && g_framework->is_dx12() && is_using_native_stereo() && !is_mono_transition_pending() &&
        !is_using_2d_screen() && !is_stereo_emulation_enabled() && !is_splitscreen_compatibility_enabled();
}

void VR::draw_native_rhi_command_page_checks() {
    m_native_rhi_command_page_checks.draw("RHI command image page checks (Experimental)");
    if (!native_rhi_command_page_checks_requested()) { return; }
    if (!can_use_native_rhi_command_page_checks()) {
        ImGui::TextDisabled("Requires D3D12 Native Stereo without 2D, emulation or split screen.");
    } else if (!utility::scene_state_validation::ImagePages::for_main_executable(true).query) {
        ImGui::TextDisabled("Unsupported process or OS. Using standard checks.");
    } else {
        ImGui::TextWrapped("Checks eligible game EXE pages on the vtable-based RHI path, with or without Native Fix. Other addresses use standard checks.");
    }
}

bool VR::is_native_stereo_fix_texture_array_submit_enabled() const {
    const auto* runtime = get_runtime();
    // Config loads before the first on_frame assignment to m_is_d3d12.
    return uevr::native_array::Scope{m_native_stereo_fix_texture_array_submit->value(),
        is_native_stereo_fix_enabled(), is_native_stereo_fix_same_pass_enabled(),
        g_framework != nullptr && g_framework->is_dx12(), runtime != nullptr && runtime->is_openxr(),
        m_rendering_method->value() == RenderingMethod::NATIVE_STEREO, is_using_afr(), uevr::nascar::is_target()}.enabled();
}

bool VR::is_native_stereo_array_ready() const {
    return m_openxr != nullptr && get_runtime() == m_openxr.get() &&
        m_d3d12.openxr().native_array_ready(m_openxr->session, get_hmd_width(), get_hmd_height());
}

bool VR::is_native_openxr_async_wait_active() const {
    return !m_native_openxr_async_worker.closed() && !m_native_openxr_async_worker.failed() &&
        is_native_stereo_fix_async_openxr_wait_enabled() &&
        m_openxr != nullptr &&
        get_runtime() != nullptr &&
        get_runtime()->is_openxr() && is_native_stereo_array_ready() && m_d3d12.openxr().native_array_last_copy_ok();
}

uevr::openxr_wait::Scope VR::native_openxr_wait_only_scope() const {
    if (!m_native_openxr_wait_only->value()) { return {}; }
    const auto* runtime = get_runtime();
    return {true, g_framework != nullptr && g_framework->is_dx12(),
        runtime != nullptr && runtime == m_openxr.get() && runtime->is_openxr() && runtime->loaded,
        is_using_native_stereo(), static_cast<SynchronizeStage>(m_sync_mode->value()) == SynchronizeStage::VERY_LATE,
        m_native_stereo_fix_async_openxr_wait->value(), m_native_stereo_fix_texture_array_submit->value(),
        m_disable_vr || is_using_afr() || m_extreme_compat_mode->value() || m_sceneview_compatibility_mode->value() ||
        is_using_2d_screen() || is_stereo_emulation_enabled() || is_splitscreen_compatibility_enabled() ||
        is_mono_transition_pending() || uevr::nascar::is_target() ||
        is_dune_awakening_executable_cached() || is_stalker2_legacy_ue51_runtime_cached()};
}

const char* VR::native_openxr_wait_only_status() const {
    const auto scope = native_openxr_wait_only_scope();
    if (!scope.enabled()) { return uevr::openxr_wait::text(scope.blocked()); }
    if (m_native_openxr_async_worker.closed()) { return "unavailable: worker is shutting down"; }
    if (m_openxr->native_wait_only_handoff.faulted()) { return "fell back: uncertain frame wait; OpenXR reinitialization required"; }
    if (m_native_openxr_async_worker.failed()) { return "fell back: worker failed; reinitialize OpenXR to retry"; }
    return uevr::openxr_wait::text(m_openxr->native_wait_only_handoff.progress());
}

void VR::stop_native_openxr_async_wait_worker() {
    m_native_openxr_async_worker.stop();
}

void VR::shutdown_native_openxr_async_wait_worker() {
    m_native_openxr_async_worker.shutdown();
}

bool VR::request_native_openxr_async_wait() {
    using uevr::openxr_wait::Operation;
    const bool wait_only_requested = m_native_openxr_wait_only->value();
    if (m_native_openxr_wait_only_was_requested && !wait_only_requested && m_openxr) {
        m_openxr->native_wait_only_handoff.rearm();
    }
    m_native_openxr_wait_only_was_requested = wait_only_requested;
    if (m_native_openxr_async_worker.closed()) { return false; }
    if (m_native_openxr_async_worker.failed()) {
        SPDLOG_WARNING_EVERY_N_SEC(5, "[OpenXR][native] Async worker failed; using normal frame pacing");
        return false;
    }
    const bool array_active = is_native_openxr_async_wait_active();
    const bool wait_only_active = native_openxr_wait_only_scope().enabled();
    const auto operation = array_active ? Operation::array_pre_acquire : Operation::wait_only;
    const bool was_wait_only = m_native_openxr_async_operation.load(std::memory_order_acquire) == Operation::wait_only;
    if (!array_active && !wait_only_active) {
        m_native_openxr_async_worker.cancel_pending();
        // Turning an option/mode off cannot cancel an xrWaitFrame already in progress.
        return was_wait_only && m_native_openxr_async_worker.busy();
    }
    if (m_native_openxr_async_worker.busy() && operation != m_native_openxr_async_operation.load(std::memory_order_acquire)) {
        m_native_openxr_async_worker.cancel_pending();
        return m_native_openxr_async_worker.busy();
    }
    // The existing request owns the wait. Do not fall back to a second,
    // synchronous post-present wait just because its worker is still busy.
    if (m_native_openxr_async_worker.busy()) {
        utility::pacing::decision(utility::pacing::Reason::worker_busy);
        return true;
    }
    const auto openxr = m_openxr;
    NativeOpenXRAsyncRequest request{};
    request.runtime = openxr;
    request.operation = operation;
    if (!openxr) { return false; }
    if (operation == Operation::wait_only) {
        const auto reservation = openxr->native_wait_only_request();
        if (!reservation) { return false; }
        request.frame = reservation->before;
        request.wait_only = *reservation;
    } else {
        const auto frame = openxr->native_async_wait_request();
        if (!frame) { return false; }
        request.frame = *frame;
        request.array_generation = m_d3d12.openxr().native_array_generation();
    }
    try {
        m_native_openxr_async_operation.store(operation, std::memory_order_release);
        return m_native_openxr_async_worker.submit(
            std::move(request),
            [this](const NativeOpenXRAsyncRequest& request, const auto& cancellation) {
                try {
                    thread_local const auto named = SetThreadDescription(GetCurrentThread(), L"UEVR Native OpenXR Wait");
                    (void)named;
                    uevr::openxr_wait::run_operation(request.operation,
                        [&] { request.runtime->synchronize_native_wait_only(request.wait_only); },
                        [&] { return request.runtime->synchronize_native_async_frame(request.frame); },
                        [&](const auto& frame) { m_d3d12.openxr().pre_acquire_native_array(*request.runtime, frame, request.array_generation); },
                        [&] { return cancellation.cancelled(); });
                } catch (...) {
                    // An exception can leave acquisition ownership unproven.
                    // Do not reuse that generation or poison a replacement one.
                    if (request.operation == Operation::array_pre_acquire) {
                        m_d3d12.openxr().fault_native_array(request.array_generation);
                    } else {
                        request.runtime->fail_native_wait_only(request.wait_only);
                    }
                    spdlog::error("[OpenXR][native] Async worker failed; preserving owned frame/resources and using normal pacing");
                    throw;
                }
            });
    } catch (...) {
        SPDLOG_WARNING_EVERY_N_SEC(5, "[OpenXR][native] Could not start async worker; using normal frame pacing");
        return false;
    }
}

bool VR::is_controller_camera_conflict_guard_active() const {
    if (!is_controller_camera_conflict_guard_enabled() || !is_hmd_active()) {
        return false;
    }

    static const bool is_supported_title = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        return exe_path && uevr::games::is_controller_camera_guard_candidate_path(*exe_path);
    }();

    if (!is_supported_title || !is_xinput_gamepad_active_within(std::chrono::seconds(2))) {
        return false;
    }

    // Keep the guard out of menus/loading screens. It is intended for gameplay
    // controller/camera conflicts after a pawn is actually possessed.
    try {
        const auto engine = sdk::UGameEngine::get();
        const auto world = engine != nullptr ? engine->get_world() : nullptr;
        const auto player_controller = world != nullptr && sdk::UGameplayStatics::get() != nullptr
            ? sdk::UGameplayStatics::get()->get_player_controller(world, 0)
            : nullptr;

        if (player_controller == nullptr || player_controller->get_acknowledged_pawn() == nullptr) {
            return false;
        }
    } catch (...) {
        return false;
    }

    SPDLOG_INFO_ONCE("[ControllerCameraGuard] Active: preserving game camera/control rotation while gamepad is active");
    return true;
}

// Called when the mod is initialized
std::optional<std::string> VR::clean_initialize() try {
    ZoneScopedN(__FUNCTION__);

    auto openvr_error = initialize_openvr();

    if (openvr_error || !m_openvr->loaded) {
        if (m_openvr->error) {
            spdlog::info("OpenVR failed to load: {}", *m_openvr->error);
        }

        m_openvr->is_hmd_active = false;
        m_openvr->was_hmd_active = false;
        m_openvr->needs_pose_update = false;

        // Attempt to load OpenXR instead
        auto openxr_error = initialize_openxr();

        if (openxr_error || !m_openxr->loaded) {
            m_openxr->needs_pose_update = false;
        }
    } else {
        m_openxr->error = "OpenVR loaded first.";
    }

    if (!get_runtime()->loaded) {
        // this is okay. we're not going to fail the whole thing entirely
        // so we're just going to return OK, but
        // when the VR mod draws its menu, it'll say "VR is not available"
        return Mod::on_initialize();
    }

    // Check whether the user has Hardware accelerated GPU scheduling enabled
    const auto hw_schedule_value = utility::get_registry_dword(
        HKEY_LOCAL_MACHINE,
        "SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers",
        "HwSchMode");

    if (hw_schedule_value) {
        m_has_hw_scheduling = *hw_schedule_value == 2;
    }

    m_init_finished = true;

    // all OK
    return Mod::on_initialize();
} catch(...) {
    spdlog::error("Exception occurred in VR::on_initialize()");

    m_runtime->error = "Exception occurred in VR::on_initialize()";
    m_openxr->dll_missing = false;
    m_openvr->dll_missing = false;
    m_openxr->error = "Exception occurred in VR::on_initialize()";
    m_openvr->error = "Exception occurred in VR::on_initialize()";
    m_openvr->loaded = false;
    m_openvr->is_hmd_active = false;
    m_openxr->loaded = false;
    m_init_finished = false;

    return Mod::on_initialize();
}

std::optional<std::string> VR::initialize_openvr() {
    ZoneScopedN(__FUNCTION__);

    spdlog::info("Attempting to load OpenVR");

    m_openvr = std::make_shared<runtimes::OpenVR>();
    m_openvr->loaded = false;

    const auto wants_openxr = m_requested_runtime_name->value() == "openxr_loader.dll";

    SPDLOG_INFO("[VR] Requested runtime: {}", m_requested_runtime_name->value());

    if (wants_openxr && GetModuleHandleW(L"openxr_loader.dll") != nullptr) {
        // pre-injected
        m_openvr->dll_missing = true;
        m_openvr->error = "OpenXR already loaded";
        return Mod::on_initialize();
    }

    if (GetModuleHandleW(L"openvr_api.dll") == nullptr) {
        // pre-injected
        if (GetModuleHandleW(L"openxr_loader.dll") != nullptr) {
            m_openvr->dll_missing = true;
            m_openvr->error = "OpenXR already loaded";
            return Mod::on_initialize();
        }


        if (utility::load_module_from_current_directory(L"openvr_api.dll") == nullptr) {
            spdlog::info("[VR] Could not load openvr_api.dll");

            m_openvr->dll_missing = true;
            m_openvr->error = "Could not load openvr_api.dll";
            return Mod::on_initialize();
        }
    }

    if (g_framework->is_dx12()) {
        m_d3d12.on_reset(this);
    } else {
        m_d3d11.on_reset(this);
    }

    m_openvr->needs_pose_update = true;
    m_openvr->got_first_poses = false;
    m_openvr->is_hmd_active = true;
    m_openvr->was_hmd_active = true;

    spdlog::info("Attempting to call vr::VR_Init");

    auto error = vr::VRInitError_None;
	m_openvr->hmd = vr::VR_Init(&error, vr::VRApplication_Scene);

    // check if error
    if (error != vr::VRInitError_None) {
        m_openvr->error = "VR_Init failed: " + std::string{vr::VR_GetVRInitErrorAsEnglishDescription(error)};
        return Mod::on_initialize();
    }

    if (m_openvr->hmd == nullptr) {
        m_openvr->error = "VR_Init failed: HMD is null";
        return Mod::on_initialize();
    }

    // get render target size
    m_openvr->update_render_target_size();

    if (vr::VRCompositor() == nullptr) {
        m_openvr->error = "VRCompositor failed to initialize.";
        return Mod::on_initialize();
    }

    auto input_error = initialize_openvr_input();

    if (input_error) {
        m_openvr->error = *input_error;
        return Mod::on_initialize();
    }

    auto overlay_error = m_overlay_component.on_initialize_openvr();

    if (overlay_error) {
        m_openvr->error = *overlay_error;
        return Mod::on_initialize();
    }
    
    m_openvr->loaded = true;
    m_openvr->error = std::nullopt;
    m_runtime = m_openvr;

    return Mod::on_initialize();
}

std::optional<std::string> VR::initialize_openvr_input() {
    ZoneScopedN(__FUNCTION__);

    {
        std::scoped_lock _{m_gamepad_recovery_mtx};
        m_gamepad_recovery.reset();
    }
    const auto module_directory = Framework::get_persistent_dir();

    // write default actions and bindings with the static strings we have
    for (auto& it : m_binding_files) {
        if (it.first == uevr::steam_frame::binding_file) {
            const auto result = uevr::steam_frame::migrate_stock_defaults(module_directory / it.first, it.second);
            using Result = uevr::steam_frame::MigrationResult;
            if (result == Result::Upgraded) {
                spdlog::info("Upgraded stock Steam Frame binding file {} with optional touch actions", it.first);
            } else if (result == Result::Created) {
                spdlog::info("Writing default binding file {}", it.first);
            } else if (result == Result::Failed) {
                spdlog::warn("Could not safely publish Steam Frame binding file {}; existing file was not overwritten", it.first);
            } else if (result == Result::Preserved) {
                spdlog::info("Keeping customized or unreadable Steam Frame binding file {}", it.first);
            }
            continue;
        }
        if (it.first == uevr::controller_touch::openvr_file && std::filesystem::exists(module_directory / it.first) &&
            !uevr::controller_touch::can_upgrade_saved_defaults(module_directory / it.first, it.second)) {
            spdlog::info("Keeping customized Touch binding file {}; bind the optional touch actions manually if needed", it.first);
            continue;
        }
        if (!uevr::steam_frame::write_default_binding(it.first, std::filesystem::exists(module_directory / it.first))) {
            spdlog::info("Keeping customized Steam Frame binding file {}", it.first);
            continue;
        }
        spdlog::info("Writing default binding file {}", it.first);

        std::ofstream file{ module_directory / it.first };
        file << it.second;
    }

    const auto actions_path = module_directory / "actions.json";
    auto input_error = vr::VRInput()->SetActionManifestPath(actions_path.string().c_str());

    if (input_error != vr::VRInputError_None) {
        return "VRInput failed to set action manifest path: " + std::to_string((uint32_t)input_error);
    }

    // get action set
    auto action_set_error = vr::VRInput()->GetActionSetHandle("/actions/default", &m_action_set);

    if (action_set_error != vr::VRInputError_None) {
        return "VRInput failed to get action set: " + std::to_string((uint32_t)action_set_error);
    }

    if (m_action_set == vr::k_ulInvalidActionSetHandle) {
        return "VRInput failed to get action set handle.";
    }

    for (auto& it : m_action_handles) {
        auto error = vr::VRInput()->GetActionHandle(it.first.c_str(), &it.second.get());

        if (error != vr::VRInputError_None) {
            return "VRInput failed to get action handle: (" + it.first + "): " + std::to_string((uint32_t)error);
        }

        if (it.second == vr::k_ulInvalidActionHandle) {
            return "VRInput failed to get action handle: (" + it.first + ")";
        }
    }

    m_active_action_set.ulActionSet = m_action_set;
    m_active_action_set.ulRestrictedToDevice = vr::k_ulInvalidInputValueHandle;
    m_active_action_set.nPriority = 0;

    m_openvr->pose_action = m_action_pose;
    m_openvr->grip_pose_action = m_action_grip_pose;

    detect_controllers();

    return std::nullopt;
}

#if defined(UEVR_ENABLE_QUAD_VIEWS)
const char* VR::quad_blocker(bool presenting_shf_movie) const {
    if (!quad_observing() || !m_quad_views->value()) { return "Not requested at startup"; }
    if (uevr::quadview::planar_conflict()) { return "Native: renderer wrote a conflicting planar eye slot"; }
    if (uevr::quadview::linked_lighting() == uevr::quadview::Lighting::rejected) {
        return "Native: linked renderer contract changed. Disable linked lighting and restart.";
    }
    if (!g_framework->is_dx12()) { return "Requires D3D12"; }
    if (!is_using_native_stereo() || m_native_stereo_fix->value()) { return "Requires Native with Native Fix off"; }
    if (is_using_mono() || is_dibr_rendering_method_selected() || is_mono_transition_pending()) {
        return "Requires a settled Native rendering method";
    }
    if (is_sceneview_compatibility_enabled()) { return "Disable SceneView Compatibility before starting Quad"; }
    // Only the presentation owner can keep a running session during a movie.
    // Draw and admission must still treat this as a non-Quad interval.
    if (is_stereo_emulation_enabled() || is_splitscreen_compatibility_enabled() ||
        is_extreme_compatibility_mode_enabled()) {
        return "Incompatible stereo, screen or split-screen setting";
    }
    if (is_using_2d_screen()) {
        if (!quad_shf_movie()) { return "Incompatible stereo, screen or split-screen setting"; }
        if (!presenting_shf_movie) { return "SHf: automatic 2D movie; waiting for fresh 3D views"; }
    }
    if (m_native_openxr_wait_only->value() || m_native_stereo_fix_async_openxr_wait->value() ||
        m_native_stereo_fix_texture_array_submit->value()) { return "Requires the normal OpenXR wait and image path"; }
    if (m_horizontal_projection_override->value() || m_vertical_projection_override->value() ||
        m_grow_rectangle_for_projection_cropping->value() || m_disable_projection_matrix_override) {
        return "Requires raw projections without rectangle growth";
    }
    if (is_any_aim_method_active() || is_roomscale_enabled()) { return "Requires Game aim and roomscale off"; }
    if (PluginLoader::quad_unverified_callbacks.load(std::memory_order_acquire)) {
        return "Native plugin callbacks not validated for four views; plugins left loaded";
    }
    return nullptr;
}

void VR::quad_status(const char* reason) {
    if (m_quad_status.load(std::memory_order_relaxed) != reason && m_quad_status.exchange(reason) != reason) {
        SPDLOG_INFO_EVERY_N_SEC(1, "[QuadViews] {}", reason);
    }
}
#endif

std::optional<std::string> VR::initialize_openxr() {
    ZoneScopedN(__FUNCTION__);

#if defined(UEVR_ENABLE_QUAD_VIEWS)
    m_quad_attached.store(false, std::memory_order_release);
#endif
    m_openxr.reset();
    m_openxr = std::make_shared<runtimes::OpenXR>();

    spdlog::info("[VR] Initializing OpenXR");

    if (GetModuleHandleW(L"openxr_loader.dll") == nullptr) {
        if (utility::load_module_from_current_directory(L"openxr_loader.dll") == nullptr) {
            spdlog::info("[VR] Could not load openxr_loader.dll");

            m_openxr->loaded = false;
            m_openxr->error = "Could not load openxr_loader.dll";

            return std::nullopt;
        }
    }

    if (g_framework->is_dx12()) {
        m_d3d12.on_reset(this);
    } else {
        m_d3d11.on_reset(this);
    }

    m_openxr->needs_pose_update = true;
    m_openxr->got_first_poses = false;

    // Step 1: Create an instance
    spdlog::info("[VR] Creating OpenXR instance");

    XrResult result{XR_SUCCESS};

    // We may just be restarting OpenXR, so try to find an existing instance first
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    // The layer must be present at instance creation. The first session is
    // always Native, with a live change possible after viewport verification.
    std::optional<uevr::quadview::LayerScope> layer;
    bool quad_shared_exposure{};
    bool quad_defer_settings{};
    int quad_aa{};
    uevr::quadview::temporal::Config quad_temporal{};
    bool quad_linked52{};
    bool quad_legacy427{};
    bool quad_slate_load{};
    bool quad_cold_target{};
    if (quad_observing() && !m_init_finished && !m_quad_attempted.exchange(true)) {
        const auto file = sdk::get_file_version_info();
        if (const auto* blocker = quad_blocker()) {
            quad_status(blocker);
        } else if (const auto* blocker = uevr::quadview::version_blocker(HIWORD(file.dwFileVersionMS),
                       LOWORD(file.dwFileVersionMS), HIWORD(file.dwFileVersionLS))) {
            quad_status(blocker);
        } else if (const auto* adapter = uevr::quadview::verified_engine_adapter(); m_openxr->instance || !adapter) {
            quad_status("Native: existing XR instance or unverified engine image");
        } else if (const auto* blocker = adapter->deferred_settings() ? nullptr :
                       uevr::quadview::settings_blocker(*adapter, quad_shared_exposure, &quad_aa)) {
            quad_status(blocker);
        } else if (const auto* blocker = uevr::quadview::presentation_blocker(*adapter)) {
            quad_status(blocker);
        } else {
            const auto module = utility::get_module_pathw(g_framework->get_framework_module());
            if (!module || !layer.emplace().prepare(std::filesystem::path(*module).parent_path() / "quad-views-layer")) {
                layer.reset();
                quad_status("Native: embedded layer missing, conflicting, elevated or not verified");
            } else if (const auto* reason = adapter->deferred_settings() ? nullptr : uevr::quadview::project_blocker(
                adapter->image == uevr::quadview::Image::shipping52 ? m_quad_linked_lighting52->value() :
                    !adapter->direct_bootstrap() && m_quad_linked_lighting->value(), quad_shared_exposure)) {
                layer.reset();
                quad_status(reason);
            } else {
                quad_cold_target = adapter->direct_bootstrap();
                quad_defer_settings = adapter->deferred_settings();
                quad_legacy427 = adapter->legacy_passes();
                quad_slate_load = adapter->loading_slate();
                const auto method = uevr::quadview::temporal::mode(quad_aa);
                if (!quad_defer_settings && adapter->temporal_capable() && method) {
                    quad_temporal = {adapter,method,reinterpret_cast<uintptr_t>(utility::get_executable())};
                }
                if (quad_temporal.enabled()) {
                    SPDLOG_INFO("[QuadViews] Checking built-in {} at 100% on both threads",quad_aa == 2 ? "TAA" : "TSR");
                }
                quad_linked52 = adapter->image == uevr::quadview::Image::shipping52 &&
                    uevr::quadview::linked_lighting() == uevr::quadview::Lighting::observing;
            }
        }
    }
#endif
    if (m_openxr->instance == XR_NULL_HANDLE) {
        std::vector<const char*> extensions{};

        if (g_framework->is_dx12()) {
            extensions.push_back(XR_KHR_D3D12_ENABLE_EXTENSION_NAME);
        } else {
            extensions.push_back(XR_KHR_D3D11_ENABLE_EXTENSION_NAME);
        }

        // Enumerate available extensions and enable depth extension if available
        uint32_t extension_count{};
        result = xrEnumerateInstanceExtensionProperties(nullptr, 0, &extension_count, nullptr);

        std::vector<XrExtensionProperties> extension_properties(extension_count, {XR_TYPE_EXTENSION_PROPERTIES});

        if (!XR_FAILED(result)) try {
            result = xrEnumerateInstanceExtensionProperties(nullptr, extension_count, &extension_count, extension_properties.data());

            if (!XR_FAILED(result)) {
                for (const auto& extension_property : extension_properties) {
                    spdlog::info("[VR] Found OpenXR extension: {}", extension_property.extensionName);
                }

                std::unordered_set<std::string> wanted_extensions {
                    XR_KHR_COMPOSITION_LAYER_DEPTH_EXTENSION_NAME,
                    XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME,
                    uevr::steam_frame::extension
                    // To be seen if we need more!
                };

                if (is_prospi_executable() && m_matchday.comfort.dim.load() && g_framework->is_dx12()) {
                    wanted_extensions.insert(XR_KHR_COMPOSITION_LAYER_COLOR_SCALE_BIAS_EXTENSION_NAME);
                }
                for (const auto& extension_property : extension_properties) {
                    if (wanted_extensions.contains(extension_property.extensionName)) {
                        spdlog::info("[VR] Enabling {} extension", extension_property.extensionName);
                        m_openxr->enabled_extensions.insert(extension_property.extensionName);
                        extensions.push_back(extension_property.extensionName);
                    }
                }
            }
        } catch(...) {
            spdlog::error("[VR] Unknown error while enumerating OpenXR extensions");
        }

        XrInstanceCreateInfo instance_create_info{XR_TYPE_INSTANCE_CREATE_INFO};
        instance_create_info.next = nullptr;
        instance_create_info.enabledExtensionCount = (uint32_t)extensions.size();
        instance_create_info.enabledExtensionNames = extensions.data();

        std::string application_name{"UEVR"};

        // Append the current executable name to the application base name
        {
            const auto exe = utility::get_executable();
            const auto full_path = utility::get_module_pathw(exe);

            if (full_path) {
                const auto fs_path = std::filesystem::path(*full_path);
                const auto filename = fs_path.stem().string();

                application_name += "_" + filename;

                // Trim the name to 127 characters
                if (application_name.length() >= XR_MAX_APPLICATION_NAME_SIZE) {
                    application_name = application_name.substr(0, XR_MAX_APPLICATION_NAME_SIZE - 1);
                }
            }
        }

        spdlog::info("[VR] Application name: {}", application_name);

        strcpy(instance_create_info.applicationInfo.applicationName, application_name.c_str());
        instance_create_info.applicationInfo.applicationName[XR_MAX_APPLICATION_NAME_SIZE - 1] = '\0';
        instance_create_info.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;
        
        std::unique_ptr<uevr::ktjl::openxr_factory::Repair> ktjl_factory_repair;
        if (m_ktjl_openxr_factory_repair->value() && g_framework->is_dx12()) {
            const auto path = utility::get_module_pathw(utility::get_executable());
            if (path) {
                ktjl_factory_repair = std::make_unique<uevr::ktjl::openxr_factory::Repair>(true, true,
                    *path, m_requested_runtime_name->value());
            }
        }

#if defined(UEVR_ENABLE_QUAD_VIEWS)
        if (layer) {
            wchar_t manifest[1024]{};
            const auto length = GetEnvironmentVariableW(L"XR_RUNTIME_JSON", manifest, 1024);
            const bool simulator = length && length < 1024 &&
                std::filesystem::path(manifest).filename() == L"openxr_simulator.json";
            auto trial = std::make_shared<uevr::quadview::Session>();
            if (const auto c = uevr::quadview::create_candidate(*layer, instance_create_info, simulator)) {
                m_openxr->instance = c->instance;
                m_openxr->system = c->system;
                trial->prepared_instance = c->instance;
                trial->prepared_system = c->system;
                trial->shared_exposure = quad_shared_exposure;
                trial->temporal_config = quad_temporal;
                trial->settings_pending.store(quad_defer_settings, std::memory_order_relaxed);
                trial->linked52 = quad_linked52;
                trial->legacy427 = quad_legacy427;
                trial->slate_load = quad_slate_load;
                trial->cold_native_target.store(quad_cold_target, std::memory_order_relaxed);
                trial->view_changes.enabled = c->view_changes;
                trial->journal.configure(c->config);
            trial->candidate = false; // Begin in Native. Only the user may request a four-view session.
                // m_quad_attempted admits one attachment per VR lifetime.
                m_quad_render_session = trial;
                m_openxr->quad = std::move(trial);
                m_quad_attached.store(true, std::memory_order_release);
                result = XR_SUCCESS;
                quad_status("Quad capable: verifying the Native viewport");
            } else {
                quad_status("Native: layer or four-view configuration unavailable");
            }
        }
        if (!m_openxr->quad)
#endif
        result = xrCreateInstance(&instance_create_info, &m_openxr->instance);
        if (result==XR_SUCCESS && is_prospi_executable()) {
            m_openxr->prospi_seat_dim=m_openxr->enabled_extensions.contains(XR_KHR_COMPOSITION_LAYER_COLOR_SCALE_BIAS_EXTENSION_NAME);
        }
        if (ktjl_factory_repair && ktjl_factory_repair->retry_after_failure(
                static_cast<int32_t>(result), m_openxr->instance == XR_NULL_HANDLE)) {
            // Same embedded loader, arguments, extensions, and thread; only WMR's
            // validated Factory1 import differs during this one bounded retry.
            result = xrCreateInstance(&instance_create_info, &m_openxr->instance);
            spdlog::info("[KTJL][OpenXR][FactoryRepair] Corrected create result={}, instance={}",
                static_cast<int32_t>(result), (void*)m_openxr->instance);
            ktjl_factory_repair->finish(result == XR_SUCCESS && m_openxr->instance != XR_NULL_HANDLE);
        }

        // we can't convert the result to a string here
        // because the function requires the instance to be valid
        if (result != XR_SUCCESS) {
            m_openxr->error = "Could not create openxr instance: " + std::to_string((int32_t)result);
            if (result == XR_ERROR_LIMIT_REACHED) {
                m_openxr->error = "Could not create openxr instance: XR_ERROR_LIMIT_REACHED\n"
                    "Ensure that the OpenXR plugin has been renamed or deleted from the game's binaries folder.";
            }
            spdlog::error("[VR] {}", m_openxr->error.value());

            return std::nullopt;
        }
    } else {
        spdlog::info("[VR] Found existing openxr instance");
    }
    
    // Step 2: Create a system
    spdlog::info("[VR] Creating OpenXR system");

    // We may just be restarting OpenXR, so try to find an existing system first
    if (m_openxr->system == XR_NULL_SYSTEM_ID) {
        XrSystemGetInfo system_info{XR_TYPE_SYSTEM_GET_INFO};
        system_info.formFactor = m_openxr->form_factor;

        result = xrGetSystem(m_openxr->instance, &system_info, &m_openxr->system);

        if (result != XR_SUCCESS) {
            m_openxr->error = "Could not create openxr system: " + m_openxr->get_result_string(result);
            spdlog::error("[VR] {}", m_openxr->error.value());

            return std::nullopt;
        }
    } else {
        spdlog::info("[VR] Found existing openxr system");
    }

    // Step 3: Create a session
    spdlog::info("[VR] Initializing graphics info");

    XrSessionCreateInfo session_create_info{XR_TYPE_SESSION_CREATE_INFO};

    if (g_framework->is_dx12()) {
        m_d3d12.openxr().initialize(session_create_info);
    } else {
        m_d3d11.openxr().initialize(session_create_info);
    }

    spdlog::info("[VR] Creating OpenXR session");
    session_create_info.systemId = m_openxr->system;
    result = xrCreateSession(m_openxr->instance, &session_create_info, &m_openxr->session);

    if (result != XR_SUCCESS) {
        m_openxr->error = "Could not create openxr session: " + m_openxr->get_result_string(result);
        spdlog::error("[VR] {}", m_openxr->error.value());

        return std::nullopt;
    }

    // Step 4: Create a space
    spdlog::info("[VR] Creating OpenXR space");

    // We may just be restarting OpenXR, so try to find an existing space first

    if (m_openxr->stage_space == XR_NULL_HANDLE) {
        XrReferenceSpaceCreateInfo space_create_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        space_create_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        space_create_info.poseInReferenceSpace = {};
        space_create_info.poseInReferenceSpace.orientation.w = 1.0f;

        result = xrCreateReferenceSpace(m_openxr->session, &space_create_info, &m_openxr->stage_space);

        if (result != XR_SUCCESS) {
            m_openxr->error = "Could not create openxr stage space: " + m_openxr->get_result_string(result);
            spdlog::error("[VR] {}", m_openxr->error.value());

            return std::nullopt;
        }
    }

    if (m_openxr->view_space == XR_NULL_HANDLE) {
        XrReferenceSpaceCreateInfo space_create_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        space_create_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        space_create_info.poseInReferenceSpace = {};
        space_create_info.poseInReferenceSpace.orientation.w = 1.0f;

        result = xrCreateReferenceSpace(m_openxr->session, &space_create_info, &m_openxr->view_space);

        if (result != XR_SUCCESS) {
            m_openxr->error = "Could not create openxr view space: " + m_openxr->get_result_string(result);
            spdlog::error("[VR] {}", m_openxr->error.value());

            return std::nullopt;
        }
    }

    // Step 5: Get the system properties
    spdlog::info("[VR] Getting OpenXR system properties");

    XrSystemProperties system_properties{XR_TYPE_SYSTEM_PROPERTIES};
    result = xrGetSystemProperties(m_openxr->instance, m_openxr->system, &system_properties);

    if (result != XR_SUCCESS) {
        m_openxr->error = "Could not get system properties: " + m_openxr->get_result_string(result);
        spdlog::error("[VR] {}", m_openxr->error.value());

        return std::nullopt;
    }

    m_openxr->on_system_properties_acquired(system_properties);

    // Step 6: Get the view configuration properties
    m_openxr->update_render_target_size();

    // Step 7: Create a view
    if (!m_openxr->view_configs.empty()){
        m_openxr->views.resize(m_openxr->view_configs.size(), {XR_TYPE_VIEW});
        m_openxr->stage_views.resize(m_openxr->view_configs.size(), {XR_TYPE_VIEW});
    }

    if (m_openxr->view_configs.empty()) {
        m_openxr->error = "No view configurations found";
        spdlog::error("[VR] {}", m_openxr->error.value());

        return std::nullopt;
    }

    m_openxr->loaded = true;
    m_runtime = m_openxr;

    if (auto err = initialize_openxr_input()) {
        m_openxr->error = err.value();
        m_openxr->loaded = false;
        spdlog::error("[VR] {}", m_openxr->error.value());

        return std::nullopt;
    }

    detect_controllers();

    if (m_init_finished) {
        // This is usually done in on_config_load
        // but the runtime can be reinitialized, so we do it here instead
        initialize_openxr_swapchains();
    }

    return std::nullopt;
}

std::optional<std::string> VR::initialize_openxr_input() {
    ZoneScopedN(__FUNCTION__);

    {
        std::scoped_lock _{m_gamepad_recovery_mtx};
        m_gamepad_recovery.reset();
    }
    if (auto err = m_openxr->initialize_actions(VR::actions_json)) {
        m_openxr->error = err.value();
        spdlog::error("[VR] {}", m_openxr->error.value());

        return std::nullopt;
    }
    
    for (auto& it : m_action_handles) {
        auto openxr_action_name = m_openxr->translate_openvr_action_name(it.first);

        if (m_openxr->action_set.action_map.contains(openxr_action_name)) {
            it.second.get() = (decltype(it.second)::type)m_openxr->action_set.action_map[openxr_action_name];
            spdlog::info("[VR] Successfully mapped action {} to {}", it.first, openxr_action_name);
        }
    }

    m_left_joystick = (decltype(m_left_joystick))VRRuntime::Hand::LEFT;
    m_right_joystick = (decltype(m_right_joystick))VRRuntime::Hand::RIGHT;

    return std::nullopt;
}

std::optional<std::string> VR::initialize_openxr_swapchains() {
    ZoneScopedN(__FUNCTION__);

    // This depends on the config being loaded.
    if (!m_init_finished) {
        return std::nullopt;
    }

    spdlog::info("[VR] Creating OpenXR swapchain");

    const auto supported_swapchain_formats = m_openxr->get_supported_swapchain_formats();

    // Log
    for (auto f : supported_swapchain_formats) {
        spdlog::info("[VR] Supported swapchain format: {}", (uint32_t)f);
    }

    if (g_framework->is_dx12()) {
        auto err = m_d3d12.openxr().create_swapchains();

        if (err) {
            m_openxr->error = err.value();
            m_openxr->loaded = false;
            spdlog::error("[VR] {}", m_openxr->error.value());

            return m_openxr->error;
        }
    } else {
        auto err = m_d3d11.openxr().create_swapchains();

        if (err) {
            m_openxr->error = err.value();
            m_openxr->loaded = false;
            spdlog::error("[VR] {}", m_openxr->error.value());
            return m_openxr->error;
        }
    }

    return std::nullopt;
}

bool VR::detect_controllers() {
    ZoneScopedN(__FUNCTION__);

    // already detected
    if (!m_controllers.empty()) {
        return true;
    }

    if (get_runtime()->is_openvr()) {
        auto left_joystick_origin_error = vr::EVRInputError::VRInputError_None;
        auto right_joystick_origin_error = vr::EVRInputError::VRInputError_None;

        vr::InputOriginInfo_t left_joystick_origin_info{};
        vr::InputOriginInfo_t right_joystick_origin_info{};

        // Get input origin info for the joysticks
        // get the source input device handles for the joysticks
        auto left_joystick_error = vr::VRInput()->GetInputSourceHandle("/user/hand/left", &m_left_joystick);

        if (left_joystick_error != vr::VRInputError_None) {
            return false;
        }

        auto right_joystick_error = vr::VRInput()->GetInputSourceHandle("/user/hand/right", &m_right_joystick);

        if (right_joystick_error != vr::VRInputError_None) {
            return false;
        }

        m_openvr->left_controller_handle = m_left_joystick;
        m_openvr->right_controller_handle = m_right_joystick;

        left_joystick_origin_info = {};
        right_joystick_origin_info = {};

        left_joystick_origin_error = vr::VRInput()->GetOriginTrackedDeviceInfo(m_left_joystick, &left_joystick_origin_info, sizeof(left_joystick_origin_info));
        right_joystick_origin_error = vr::VRInput()->GetOriginTrackedDeviceInfo(m_right_joystick, &right_joystick_origin_info, sizeof(right_joystick_origin_info));
        if (left_joystick_origin_error != vr::EVRInputError::VRInputError_None || right_joystick_origin_error != vr::EVRInputError::VRInputError_None) {
            return false;
        }

        // Instead of manually going through the devices,
        // We do this. The order of the devices isn't always guaranteed to be
        // Left, and then right. Using the input state handles will always
        // Get us the correct device indices.
        m_controllers.push_back(left_joystick_origin_info.trackedDeviceIndex);
        m_controllers.push_back(right_joystick_origin_info.trackedDeviceIndex);
        m_controllers_set.insert(left_joystick_origin_info.trackedDeviceIndex);
        m_controllers_set.insert(right_joystick_origin_info.trackedDeviceIndex);

        spdlog::info("Left Hand: {}", left_joystick_origin_info.trackedDeviceIndex);
        spdlog::info("Right Hand: {}", right_joystick_origin_info.trackedDeviceIndex);

        m_openvr->left_controller_index = left_joystick_origin_info.trackedDeviceIndex;
        m_openvr->right_controller_index = right_joystick_origin_info.trackedDeviceIndex;
    } else if (get_runtime()->is_openxr()) {
        // ezpz
        m_controllers.push_back(1);
        m_controllers.push_back(2);
        m_controllers_set.insert(1);
        m_controllers_set.insert(2);

        spdlog::info("Left Hand: {}", 1);
        spdlog::info("Right Hand: {}", 2);
    }


    return true;
}

bool VR::is_any_action_down() {
    ZoneScopedN(__FUNCTION__);

    if (!m_runtime->ready()) {
        return false;
    }

    const auto left_axis = get_left_stick_axis();
    const auto right_axis = get_right_stick_axis();

    if (glm::length(left_axis) >= m_joystick_deadzone->value()) {
        return true;
    }

    if (glm::length(right_axis) >= m_joystick_deadzone->value()) {
        return true;
    }

    const auto left_joystick = get_left_joystick();
    const auto right_joystick = get_right_joystick();

    for (auto& it : m_action_handles) {
        // Passive sensors and the newly exposed grip axis do not steal gamepad focus.
        if (uevr::steam_frame::passive_input_action(it.first)) { continue; }
        if (it.second == m_action_trigger_axis || it.second == m_action_bumper ||
            it.second == m_action_start_button || it.second == m_action_back_button) {
            const auto frame_mask = get_runtime()->get_frame_controller_mask();
            for (unsigned hand = 0; hand < 2; ++hand) {
                if ((frame_mask & (1u << hand)) == 0) { continue; }
                const auto source = hand == 0 ? m_left_joystick : m_right_joystick;
                if (it.second == m_action_trigger_axis) {
                    const auto axis = read_trigger_axis(source);
                    if (axis.active && std::isfinite(axis.value) && axis.value > 0.05f) { return true; }
                } else if (is_action_active(it.second, source)) { return true; }
            }
            continue;
        }
        // These are too easy to trigger
        if (it.second == m_action_thumbrest_touch_left || it.second == m_action_thumbrest_touch_right) {
            continue;
        }

        if (it.second == m_action_a_button_touch_left || it.second == m_action_a_button_touch_right) {
            continue;
        }

        if (it.second == m_action_b_button_touch_left || it.second == m_action_b_button_touch_right) {
            continue;
        }

        if (is_action_active(it.second, left_joystick) || is_action_active(it.second, right_joystick)) {
            return true;
        }
    }

    return false;
}

bool VR::on_message(HWND wnd, UINT message, WPARAM w_param, LPARAM l_param) {
    ZoneScopedN(__FUNCTION__);

    if (message == WM_DEVICECHANGE && !m_spoofed_gamepad_connection) {
        spdlog::info("[VR] Received WM_DEVICECHANGE");
        m_last_xinput_spoof_sent.store(std::chrono::steady_clock::now(), std::memory_order_relaxed);
    }

    return true;
}

void VR::on_xinput_get_state(uint32_t* retval, uint32_t user_index, XINPUT_STATE* state) {
    ZoneScopedN(__FUNCTION__);

    m_has_observed_xinput.store(true, std::memory_order_relaxed);

    const auto now = std::chrono::steady_clock::now();
    if (const auto mapping=m_matchday.shortcuts.bindings.load(std::memory_order_relaxed); user_index==0 && mapping>>28) {
        const bool usable=*retval==ERROR_SUCCESS && state && g_framework && !g_framework->is_drawing_ui();
        m_matchday.shortcuts.input(mapping,usable ? state->Gamepad.wButtons : 0,usable,
            uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count()));
    }

    const auto last_engine_tick = m_last_engine_tick.load(std::memory_order_relaxed);
    if (now - last_engine_tick > uevr::input_recovery::GamepadRecovery::engine_stale_after) {
        const auto mod_frame_delta_ms = m_last_mod_frame.time_since_epoch().count() == 0
            ? -1ll
            : std::chrono::duration_cast<std::chrono::milliseconds>(now - m_last_mod_frame).count();
        const auto tick_delta_ms = last_engine_tick.time_since_epoch().count() == 0
            ? -1ll
            : std::chrono::duration_cast<std::chrono::milliseconds>(now - last_engine_tick).count();

        if (const auto runtime = get_runtime(); runtime != nullptr && runtime->is_openxr()) {
            if (const auto openxr = get_openxr_runtime(); openxr != nullptr) {
                SPDLOG_INFO_EVERY_N_SEC(
                    1,
                    "[VR] XInputGetState called, but engine tick hasn't been called in over a second. tick_delta_ms={} mod_frame_delta_ms={} session_state={} session_ready={} frame_synced={} frame_began={} got_first_poses={} got_first_valid_poses={}",
                    tick_delta_ms,
                    mod_frame_delta_ms,
                    openxr->get_session_state_string(openxr->session_state),
                    openxr->session_ready,
                    openxr->frame_synced,
                    openxr->frame_began,
                    openxr->got_first_poses,
                    openxr->got_first_valid_poses
                );
            } else {
                SPDLOG_INFO_EVERY_N_SEC(1, "[VR] XInputGetState called, but engine tick hasn't been called in over a second. tick_delta_ms={} mod_frame_delta_ms={}", tick_delta_ms, mod_frame_delta_ms);
            }
        } else {
            SPDLOG_INFO_EVERY_N_SEC(1, "[VR] XInputGetState called, but engine tick hasn't been called in over a second. tick_delta_ms={} mod_frame_delta_ms={}", tick_delta_ms, mod_frame_delta_ms);
        }

        update_action_states(true);
    }

    if (*retval == ERROR_SUCCESS) {
        // Once here for normal gamepads, and once for the spoofed gamepad at the end
        update_imgui_state_from_xinput_state(*state, false);
        gamepad_snapturn(*state);
    }

    {
        std::scoped_lock _{m_gamepad_recovery_mtx};
        if (now - m_last_xinput_update.load(std::memory_order_relaxed) > std::chrono::seconds(2)) {
            m_lowest_xinput_user_index = user_index;
        }

        if (user_index < m_lowest_xinput_user_index) {
            m_lowest_xinput_user_index = user_index;
            spdlog::info("[VR] Changed lowest XInput user index to {}", user_index);
        }

        if (user_index != m_lowest_xinput_user_index) {
            if (!m_spoofed_gamepad_connection && is_using_controllers()) {
                spdlog::info("[VR] XInputGetState called, but user index is {}", user_index);
            }

            return;
        }

        if (!m_spoofed_gamepad_connection) {
            spdlog::info("[VR] Successfully spoofed gamepad connection @ {}", user_index);
        }

        m_last_xinput_update.store(now, std::memory_order_relaxed);
        m_spoofed_gamepad_connection = true;
        m_gamepad_recovery.observe_xinput_poll();
    }

    auto runtime = get_runtime();

    auto do_pause_select = [&]() {
        if (!runtime->ready()) {
            return;
        }

        if (runtime->handle_pause) {
            // Spoof the start button being pressed
            state->Gamepad.wButtons |= XINPUT_GAMEPAD_START;
            *retval = ERROR_SUCCESS;
            runtime->handle_pause = false;
            runtime->handle_select_button = false;
        }

        if (runtime->handle_select_button) {
            // Spoof the back button being pressed
            state->Gamepad.wButtons |= XINPUT_GAMEPAD_BACK;
            *retval = ERROR_SUCCESS;
            runtime->handle_select_button = false;
            runtime->handle_pause = false;
        }
    };

    do_pause_select();

    if (is_using_controllers_within(std::chrono::minutes(5))) {
        *retval = ERROR_SUCCESS;
    }

    if (!is_using_controllers()) {
        return;
    }

    // Clear button state for VR controllers
    if (is_using_controllers_within(std::chrono::seconds(5))) {
        state->Gamepad.wButtons = 0;
        state->Gamepad.bLeftTrigger = 0;
        state->Gamepad.bRightTrigger = 0;
        state->Gamepad.sThumbLX = 0;
        state->Gamepad.sThumbLY = 0;
        state->Gamepad.sThumbRX = 0;
        state->Gamepad.sThumbRY = 0;
    }

    const auto left_joystick = get_left_joystick();
    const auto right_joystick = get_right_joystick();
    const auto wants_swap = m_swap_controllers->value();

    runtime->handle_pause_select(is_action_active_any_joystick(m_action_system_button));
    do_pause_select();

    const auto is_right_a_button_down = is_gamepad_face_action_active(m_action_a_button_right, m_action_a_button_left);
    const auto is_left_a_button_down = is_gamepad_face_action_active(m_action_a_button_left, m_action_a_button_right);

    if (is_right_a_button_down) {
        state->Gamepad.wButtons |= XINPUT_GAMEPAD_A;
    }

    if (is_left_a_button_down) {
        state->Gamepad.wButtons |= XINPUT_GAMEPAD_B;
    }

    const auto is_right_b_button_down = is_gamepad_face_action_active(m_action_b_button_right, m_action_b_button_left);
    const auto is_left_b_button_down = is_gamepad_face_action_active(m_action_b_button_left, m_action_b_button_right);

    if (is_right_b_button_down) {
        state->Gamepad.wButtons |= XINPUT_GAMEPAD_X;
    }

    if (is_left_b_button_down) {
        state->Gamepad.wButtons |= XINPUT_GAMEPAD_Y;
    }

    const auto is_left_joystick_click_down = is_action_active(m_action_joystick_click, left_joystick);
    const auto is_right_joystick_click_down = is_action_active(m_action_joystick_click, right_joystick);

    if (is_left_joystick_click_down) {
        state->Gamepad.wButtons |= XINPUT_GAMEPAD_LEFT_THUMB;
    }

    if (is_right_joystick_click_down) {
        state->Gamepad.wButtons |= XINPUT_GAMEPAD_RIGHT_THUMB;
    }

    state->Gamepad.bLeftTrigger = gamepad_trigger_value(left_joystick, state->Gamepad.bLeftTrigger);
    state->Gamepad.bRightTrigger = gamepad_trigger_value(right_joystick, state->Gamepad.bRightTrigger);

    const auto frame_grips_as_bumpers = m_steam_frame_grips_as_bumpers.value();
    const auto is_right_shoulder_down = is_gamepad_shoulder_pressed(right_joystick, frame_grips_as_bumpers);
    const auto is_left_shoulder_down = is_gamepad_shoulder_pressed(left_joystick, frame_grips_as_bumpers);

    if (is_right_shoulder_down) {
        state->Gamepad.wButtons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
    }

    if (is_left_shoulder_down) {
        state->Gamepad.wButtons |= XINPUT_GAMEPAD_LEFT_SHOULDER;
    }

    apply_frame_gamepad_input(state->Gamepad);

    const auto is_dpad_up_down = is_action_active_any_joystick(m_action_dpad_up);

    if (is_dpad_up_down) {
        state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_UP;
    }

    const auto is_dpad_right_down = is_action_active_any_joystick(m_action_dpad_right);

    if (is_dpad_right_down) {
        state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_RIGHT;
    }

    const auto is_dpad_down_down = is_action_active_any_joystick(m_action_dpad_down);

    if (is_dpad_down_down) {
        state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_DOWN;
    }

    const auto is_dpad_left_down = is_action_active_any_joystick(m_action_dpad_left);

    if (is_dpad_left_down) {
        state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_LEFT;
    }

    const auto left_joystick_axis = get_joystick_axis(left_joystick);
    const auto right_joystick_axis = get_joystick_axis(right_joystick);

    const auto true_left_joystick_axis = get_joystick_axis(m_left_joystick);
    const auto true_right_joystick_axis = get_joystick_axis(m_right_joystick);

    state->Gamepad.sThumbLX = (int16_t)std::clamp<float>(((float)state->Gamepad.sThumbLX + left_joystick_axis.x * 32767.0f), -32767.0f, 32767.0f);
    state->Gamepad.sThumbLY = (int16_t)std::clamp<float>(((float)state->Gamepad.sThumbLY + left_joystick_axis.y * 32767.0f), -32767.0f, 32767.0f);

    state->Gamepad.sThumbRX = (int16_t)std::clamp<float>(((float)state->Gamepad.sThumbRX + right_joystick_axis.x * 32767.0f), -32767.0f, 32767.0f);
    state->Gamepad.sThumbRY = (int16_t)std::clamp<float>(((float)state->Gamepad.sThumbRY + right_joystick_axis.y * 32767.0f), -32767.0f, 32767.0f);

    bool already_dpad_shifted{false};
    bool true_left_joystick_as_dpad{false}; 
    bool true_right_joystick_as_dpad{false}; 

    if (m_dpad_gesture_state.direction != DPadGestureState::Direction::NONE) {
        already_dpad_shifted = true;

        if ((m_dpad_gesture_state.direction & DPadGestureState::Direction::UP) != 0) {
            state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_UP;
        }

        if ((m_dpad_gesture_state.direction & DPadGestureState::Direction::RIGHT) != 0) {
            state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_RIGHT;
        }

        if ((m_dpad_gesture_state.direction & DPadGestureState::Direction::DOWN) != 0) {
            state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_DOWN;
        }

        if ((m_dpad_gesture_state.direction & DPadGestureState::Direction::LEFT) != 0) {
            state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_LEFT;
        }

        DPadMethod dpad_method = get_dpad_method();
        if (dpad_method == DPadMethod::GESTURE_HEAD){
            true_left_joystick_as_dpad = true;
        }
        else if (dpad_method == DPadMethod::GESTURE_HEAD_RIGHT) {
            true_right_joystick_as_dpad = true;
        }


        std::scoped_lock _{m_dpad_gesture_state.mtx};
        m_dpad_gesture_state.direction = DPadGestureState::Direction::NONE;
    }

    // Touching the thumbrest allows us to use the thumbstick as a dpad.  Additional options are for controllers without capacitives/games that rely solely on DPad
    if (!already_dpad_shifted && m_dpad_shifting->value()) {
        bool button_touch_inactive{true};
        bool thumbrest_check{false};

        DPadMethod dpad_method = get_dpad_method();
        if (dpad_method == DPadMethod::RIGHT_TOUCH) {
            thumbrest_check = is_action_active_any_joystick(m_action_thumbrest_touch_right);
            button_touch_inactive = !is_action_active_any_joystick(m_action_a_button_touch_right) && !is_action_active_any_joystick(m_action_b_button_touch_right);
        }
        if (dpad_method == DPadMethod::LEFT_TOUCH) {
            thumbrest_check = is_action_active_any_joystick(m_action_thumbrest_touch_left);
            button_touch_inactive = !is_action_active_any_joystick(m_action_a_button_touch_left) && !is_action_active_any_joystick(m_action_b_button_touch_left);
        }

        // Toggling UEVR menu using L3 + R3 has higher priority 
        const auto dpad_active = (is_right_joystick_click_down &&  (dpad_method == DPadMethod::RIGHT_JOYSTICK_CLICK) && (! is_left_joystick_click_down)) 
        || (is_left_joystick_click_down &&  (dpad_method == DPadMethod::LEFT_JOYSTICK_CLICK) && (! is_right_joystick_click_down)) 
        || (button_touch_inactive && thumbrest_check) || dpad_method == DPadMethod::LEFT_JOYSTICK || dpad_method == DPadMethod::RIGHT_JOYSTICK;

        if (dpad_active) {
            float ty{0.0f};
            float tx{0.0f};
            //SHORT ThumbY{0};
            //SHORT ThumbX{0};
            // If someone is accidentally touching both thumbrests while also moving a joystick, this will default to left joystick.
            if (dpad_method == DPadMethod::RIGHT_TOUCH || dpad_method == DPadMethod::LEFT_JOYSTICK || dpad_method == DPadMethod::RIGHT_JOYSTICK_CLICK) {
                //ThumbY = state->Gamepad.sThumbLY;
                //ThumbX = state->Gamepad.sThumbLX;
                ty = true_left_joystick_axis.y;
                tx = true_left_joystick_axis.x;
                true_left_joystick_as_dpad = true;
            }
            else if (dpad_method == DPadMethod::LEFT_TOUCH || dpad_method == DPadMethod::RIGHT_JOYSTICK || dpad_method == DPadMethod::LEFT_JOYSTICK_CLICK) {
                //ThumbY = state->Gamepad.sThumbRY;
                //ThumbX = state->Gamepad.sThumbRX;
                ty = true_right_joystick_axis.y;
                tx = true_right_joystick_axis.x;
                true_right_joystick_as_dpad = true;
            }
            
            if (ty >= 0.5f) {
                state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_UP;
            }

            if (ty <= -0.5f) {
                state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_DOWN;
            }

            if (tx >= 0.5f) {
                state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_RIGHT;
            }

            if (tx <= -0.5f) {
                state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_LEFT;
            }

            if(dpad_method == DPadMethod::RIGHT_JOYSTICK_CLICK)
            {
                state->Gamepad.wButtons &= ~XINPUT_GAMEPAD_RIGHT_THUMB;
            }
            else if(dpad_method == DPadMethod::LEFT_JOYSTICK_CLICK) 
            {
                state->Gamepad.wButtons &= ~XINPUT_GAMEPAD_LEFT_THUMB;
            }

        }
    }

    // Zero out the thumbstick values
    if (true_left_joystick_as_dpad) {
        if (!wants_swap) {
            state->Gamepad.sThumbLY = 0;
            state->Gamepad.sThumbLX = 0;
        } else {
            state->Gamepad.sThumbRY = 0;
            state->Gamepad.sThumbRX = 0;
        }
    }
    else if (true_right_joystick_as_dpad) {
        if (!wants_swap) {
            state->Gamepad.sThumbRY = 0;
            state->Gamepad.sThumbRX = 0;
        } else {
            state->Gamepad.sThumbLY = 0;
            state->Gamepad.sThumbLX = 0;
        }
    }



    // Determine if snapturn should be run on frame
    if (m_snapturn->value()) {
        DPadMethod dpad_method = get_dpad_method();
        const auto snapturn_deadzone = get_snapturn_js_deadzone();
        float stick_axis{};

        if (!m_was_snapturn_run_on_input) {
            if (dpad_method == RIGHT_JOYSTICK) {
                stick_axis = true_left_joystick_axis.x;
                if (glm::abs(stick_axis) >= snapturn_deadzone) {
                    if (stick_axis < 0) {
                        m_snapturn_left = true;
                    }
                    m_snapturn_on_frame = true;
                    m_was_snapturn_run_on_input = true;
                }
            }
            else {
                stick_axis = right_joystick_axis.x;
                const auto& thumbrest_touch_left = !wants_swap ? m_action_thumbrest_touch_left : m_action_thumbrest_touch_right;
                const auto& stick_as_dpad = (!wants_swap) ? true_right_joystick_as_dpad : true_left_joystick_as_dpad;
                if (glm::abs(stick_axis) >= snapturn_deadzone){
                    if(!stick_as_dpad) {
                        if (stick_axis < 0) {
                            m_snapturn_left = true;
                        }
                        m_snapturn_on_frame = true;
                    }
                    // Requiring the joystick returning to its natrual position at least once before another snapturn,
                    // even if no snapturn is actually run
                    m_was_snapturn_run_on_input = true; 
                }
            }
        }
        else {
            if (dpad_method == RIGHT_JOYSTICK) {
                if (glm::abs(true_left_joystick_axis.x) < snapturn_deadzone) {
                    m_was_snapturn_run_on_input = false;
                } else {
                    state->Gamepad.sThumbLY = 0;
                    state->Gamepad.sThumbLX = 0;
                }
            }
            else {
                if (glm::abs(right_joystick_axis.x) < snapturn_deadzone) {
                    m_was_snapturn_run_on_input = false;
                } else {
                    state->Gamepad.sThumbRY = 0;
                    state->Gamepad.sThumbRX = 0;
                }
            }
        }
    }
    
    // Do it again after all the VR buttons have been spoofed
    update_imgui_state_from_xinput_state(*state, true);
}

void VR::on_xinput_set_state(uint32_t* retval, uint32_t user_index, XINPUT_VIBRATION* vibration) {
    ZoneScopedN(__FUNCTION__);

    if (user_index != m_lowest_xinput_user_index) {
        return;
    }

    if (!is_using_controllers()) {
        return;
    }

    if (!vibration) { return; }
    // Preserve the game's own rumble timing. Never infer contact from camera movement.
    const bool short_pulses = m_matchday.haptics.load(std::memory_order_relaxed);
    const auto gain = short_pulses ? float(m_matchday.strength.load(std::memory_order_relaxed)) * .01f : 5.0f;
    const auto duration = short_pulses ? .035f : .1f;
    const auto left_amplitude = ((float)vibration->wLeftMotorSpeed / 65535.0f) * gain;
    const auto right_amplitude = ((float)vibration->wRightMotorSpeed / 65535.0f) * gain;

    if (left_amplitude > 0.0f) {
        trigger_haptic_vibration(0.0f, duration, 1.0f, left_amplitude, get_left_joystick());
    }

    if (right_amplitude > 0.0f) {
        trigger_haptic_vibration(0.0f, duration, 1.0f, right_amplitude, get_right_joystick());
    }
}

// Allows imgui navigation to work with the controllers
void VR::update_imgui_state_from_xinput_state(XINPUT_STATE& state, bool is_vr_controller) {
    ZoneScopedN(__FUNCTION__);

    bool is_using_this_controller = true;

    const auto is_using_vr_controller_recently = is_using_controllers_within(std::chrono::seconds(1));
    const auto is_gamepad = !is_vr_controller;

    if (is_vr_controller && !is_using_vr_controller_recently) {
        is_using_this_controller = false;
    } else if (is_gamepad && is_using_vr_controller_recently) { // dont allow gamepad navigation if using vr controllers
        is_using_this_controller = false;
    }

    // L3 + R3 to open the menu
    if ((state.Gamepad.wButtons & XINPUT_GAMEPAD_LEFT_THUMB) != 0 && (state.Gamepad.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0) {
        if (!FrameworkConfig::get()->is_enable_l3_r3_toggle()) {
            return;
        }

        bool should_open = true;

        const auto now = std::chrono::steady_clock::now();

        if (FrameworkConfig::get()->is_l3_r3_long_press() && !g_framework->is_drawing_ui()) {
            if (!m_xinput_context.menu_longpress_begin_held) {
                m_xinput_context.menu_longpress_begin = now;
            }

            m_xinput_context.menu_longpress_begin_held = true;
            should_open = (now - m_xinput_context.menu_longpress_begin) >= std::chrono::seconds(1);
        } else {
            m_xinput_context.menu_longpress_begin_held = false;
        }

        if (should_open && now - m_last_xinput_l3_r3_menu_open >= std::chrono::seconds(1)) {
            m_last_xinput_l3_r3_menu_open = std::chrono::steady_clock::now();
            g_framework->set_draw_ui(!g_framework->is_drawing_ui());

            state.Gamepad.wButtons &= ~(XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB); // so input doesn't go through to the game
        }
    } else if (is_using_this_controller) {
        m_xinput_context.headlocked_begin_held = false;
        m_xinput_context.menu_longpress_begin_held = false;
    }

    // We need to adjust the stick values based on the selected movement orientation value if the user wants to do this
    // It will either need to be adjusted by the HMD rotation or one of the controllers.
    if (is_using_this_controller && m_movement_orientation->value() != VR::AimMethod::GAME && m_movement_orientation->value() != m_aim_method->value()) {
        const auto left_stick_og = glm::vec2((float)state.Gamepad.sThumbLX, (float)state.Gamepad.sThumbLY );
        const auto left_stick_magnitude = glm::clamp(glm::length(left_stick_og), -32767.0f, 32767.0f);
        const auto left_stick = glm::normalize(left_stick_og);
        const auto left_stick_angle = glm::atan2(left_stick.y, left_stick.x);

        if (this->is_controller_movement_enabled() && is_vr_controller) {
            const auto controller_index = this->get_movement_orientation() == VR::AimMethod::LEFT_CONTROLLER ? get_left_controller_index() : get_right_controller_index();
            const auto controller_rotation = utility::math::flatten(m_rotation_offset * glm::quat{get_rotation(controller_index)});
            const auto controller_forward = controller_rotation * glm::vec3(0.0f, 0.0f, 1.0f);
            const auto controller_angle = glm::atan2(controller_forward.x, controller_forward.z);

            // Normalize angles to [0, 2π]
            const auto normalized_left_stick_angle = left_stick_angle < 0 ? left_stick_angle + 2 * glm::pi<float>() : left_stick_angle;
            const auto normalized_controller_angle = controller_angle < 0 ? controller_angle + 2 * glm::pi<float>() : controller_angle;

            // Add the angles together
            const auto new_left_stick_angle = utility::math::fix_angle(normalized_left_stick_angle + normalized_controller_angle);
            const auto new_left_stick = glm::vec2(glm::cos(new_left_stick_angle), glm::sin(new_left_stick_angle)) * left_stick_magnitude;

            state.Gamepad.sThumbLX = (int16_t)new_left_stick.x;
            state.Gamepad.sThumbLY = (int16_t)new_left_stick.y;
        } else { // Fallback to head aim
            // Rotate the left stick by the HMD rotation
            const auto hmd_rotation = utility::math::flatten(m_rotation_offset * glm::quat{get_rotation(0)});
            const auto hmd_forward = hmd_rotation * glm::vec3(0.0f, 0.0f, 1.0f);
            const auto hmd_angle = glm::atan2(hmd_forward.x, hmd_forward.z);

            // Normalize angles to [0, 2π]
            const auto normalized_left_stick_angle = left_stick_angle < 0 ? left_stick_angle + 2 * glm::pi<float>() : left_stick_angle;
            const auto normalized_hmd_angle = hmd_angle < 0 ? hmd_angle + 2 * glm::pi<float>() : hmd_angle;

            // Add the angles together
            const auto new_left_stick_angle = utility::math::fix_angle(normalized_left_stick_angle + normalized_hmd_angle);
            const auto new_left_stick = glm::vec2{glm::cos(new_left_stick_angle), glm::sin(new_left_stick_angle)} * left_stick_magnitude;

            state.Gamepad.sThumbLX = (int16_t)new_left_stick.x;
            state.Gamepad.sThumbLY = (int16_t)new_left_stick.y;
        }
    }

    if (!g_framework->is_drawing_ui()) {
        m_rt_modifier.draw = false;
        return;
    }

    if (!is_using_this_controller) {
        return;
    }

    // Gamepad navigation when the menu is open
    m_xinput_context.enqueue(is_vr_controller, state, [this](const XINPUT_STATE& state, bool is_vr_controller){
        static auto last_time = std::chrono::high_resolution_clock::now();

        const auto delta = std::chrono::duration<float>((std::chrono::high_resolution_clock::now() - last_time)).count();
        last_time = std::chrono::high_resolution_clock::now();

        auto& io = ImGui::GetIO();
        auto& gamepad = state.Gamepad;

        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

        // Headlocked aim toggle
        if (!FrameworkConfig::get()->is_l3_r3_long_press()) {
            if ((state.Gamepad.wButtons & XINPUT_GAMEPAD_LEFT_THUMB) != 0 && (state.Gamepad.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0) {
                if (!m_xinput_context.headlocked_begin_held) {
                    m_xinput_context.headlocked_begin = std::chrono::steady_clock::now();
                    m_xinput_context.headlocked_begin_held = true;
                }
            } else {
                m_xinput_context.headlocked_begin_held = false;
            }
        }

        // Now that we're drawing the UI, check for special button combos the user can use as shortcuts
        // like recenter view, set standing origin, camera offset modification, etc.
        m_rt_modifier.draw = gamepad.bRightTrigger >= 128;

        if (!m_rt_modifier.draw) {
            m_rt_modifier.page = 0;
            m_rt_modifier.was_moving_left = false;
            m_rt_modifier.was_moving_right = false;
        }

        // If user holding down RT with menu open...
        if (m_rt_modifier.draw) {
            // Camera offset modification
            const auto right_ratio = (float)gamepad.sThumbLX / 32767.0f;
            const auto forward_ratio = (float)gamepad.sThumbLY / 32767.0f;
            const auto up_ratio = (float)gamepad.sThumbRY / 32767.0f;

            if (right_ratio <= -0.25f || right_ratio >= 0.25f) {
                const auto right_offset = right_ratio * delta * 150.0f;
                m_camera_right_offset->value() += right_offset;
            }

            if (forward_ratio <= -0.25f || forward_ratio >= 0.25f) {
                const auto forward_offset = forward_ratio * delta * 150.0f;
                m_camera_forward_offset->value() += forward_offset;
            }

            if (up_ratio <= -0.25f || up_ratio >= 0.25f) {
                const auto up_offset = up_ratio * delta * 150.0f;
                m_camera_up_offset->value() += up_offset;
            }

            if (gamepad.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) {
                if (!m_rt_modifier.was_moving_left) {
                    if (m_rt_modifier.page > 0) {
                        m_rt_modifier.page--;
                    } else {
                        m_rt_modifier.page = m_rt_modifier.num_pages - 1;
                    }

                    m_rt_modifier.was_moving_left = true;
                }
            } else {
                m_rt_modifier.was_moving_left = false;
            }

            if (gamepad.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) {
                if (!m_rt_modifier.was_moving_right) {
                    if (m_rt_modifier.page < m_rt_modifier.num_pages - 1) {
                        m_rt_modifier.page++;
                    } else {
                        m_rt_modifier.page = 0;
                    }

                    m_rt_modifier.was_moving_right = true;
                }
            } else {
                m_rt_modifier.was_moving_right = false;
            }

            // Reset camera offset
            switch (m_rt_modifier.page) {
            case 2:
                if (gamepad.wButtons & XINPUT_GAMEPAD_B) {
                    save_camera(2);
                }

                // Recenter
                if (gamepad.wButtons & XINPUT_GAMEPAD_Y) {
                    save_camera(1);
                }

                // Reset standing origin
                if (gamepad.wButtons & XINPUT_GAMEPAD_X) {
                    save_camera(0);
                }
                break;
            
            case 1:
                if (gamepad.wButtons & XINPUT_GAMEPAD_B) {
                    load_camera(2);
                }

                // Recenter
                if (gamepad.wButtons & XINPUT_GAMEPAD_Y) {
                    load_camera(1);
                }

                // Reset standing origin
                if (gamepad.wButtons & XINPUT_GAMEPAD_X) {
                    load_camera(0);
                }

                break; 
            case 0:
            default:
                if (gamepad.wButtons & XINPUT_GAMEPAD_B) {
                    m_camera_right_offset->value() = 0.0f;
                    m_camera_forward_offset->value() = 0.0f;
                    m_camera_up_offset->value() = 0.0f;
                }

                // Recenter
                if (gamepad.wButtons & XINPUT_GAMEPAD_Y) {
                    this->recenter_view();
                }

                // Reset standing origin
                if (gamepad.wButtons & XINPUT_GAMEPAD_X) {
                    this->set_standing_origin(this->get_position(0));
                }
                
                break;
            }

            // ignore everything else
            return;
        }

        // From imgui_impl_win32.cpp
        #define IM_SATURATE(V)                      (V < 0.0f ? 0.0f : V > 1.0f ? 1.0f : V)
        #define MAP_BUTTON(KEY_NO, BUTTON_ENUM)     { io.AddKeyEvent(KEY_NO, (gamepad.wButtons & BUTTON_ENUM) != 0); }
        #define MAP_ANALOG(KEY_NO, VALUE, V0, V1)   { float vn = (float)(VALUE - V0) / (float)(V1 - V0); io.AddKeyAnalogEvent(KEY_NO, vn > 0.10f, IM_SATURATE(vn)); }

        MAP_BUTTON(ImGuiKey_GamepadStart,           XINPUT_GAMEPAD_START);
        MAP_BUTTON(ImGuiKey_GamepadBack,            XINPUT_GAMEPAD_BACK);
        MAP_BUTTON(ImGuiKey_GamepadFaceLeft,        XINPUT_GAMEPAD_X);
        MAP_BUTTON(ImGuiKey_GamepadFaceRight,       XINPUT_GAMEPAD_B);
        MAP_BUTTON(ImGuiKey_GamepadFaceUp,          XINPUT_GAMEPAD_Y);
        MAP_BUTTON(ImGuiKey_GamepadFaceDown,        XINPUT_GAMEPAD_A);
        MAP_BUTTON(ImGuiKey_GamepadDpadLeft,        XINPUT_GAMEPAD_DPAD_LEFT);
        MAP_BUTTON(ImGuiKey_GamepadDpadRight,       XINPUT_GAMEPAD_DPAD_RIGHT);
        MAP_BUTTON(ImGuiKey_GamepadDpadUp,          XINPUT_GAMEPAD_DPAD_UP);
        MAP_BUTTON(ImGuiKey_GamepadDpadDown,        XINPUT_GAMEPAD_DPAD_DOWN);
        MAP_ANALOG(ImGuiKey_GamepadL2,              gamepad.bLeftTrigger, XINPUT_GAMEPAD_TRIGGER_THRESHOLD, 255);
        MAP_ANALOG(ImGuiKey_GamepadR2,              gamepad.bRightTrigger, XINPUT_GAMEPAD_TRIGGER_THRESHOLD, 255);
        MAP_BUTTON(ImGuiKey_GamepadL3,              XINPUT_GAMEPAD_LEFT_THUMB);
        MAP_BUTTON(ImGuiKey_GamepadR3,              XINPUT_GAMEPAD_RIGHT_THUMB);

        if (!is_vr_controller) {
            MAP_ANALOG(ImGuiKey_GamepadLStickLeft,      gamepad.sThumbLX, -XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, -32768);
            MAP_ANALOG(ImGuiKey_GamepadLStickRight,     gamepad.sThumbLX, +XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, +32767);
            MAP_ANALOG(ImGuiKey_GamepadLStickUp,        gamepad.sThumbLY, +XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, +32767);
            MAP_ANALOG(ImGuiKey_GamepadLStickDown,      gamepad.sThumbLY, -XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, -32768);
            MAP_BUTTON(ImGuiKey_GamepadL1,              XINPUT_GAMEPAD_LEFT_SHOULDER);
            MAP_BUTTON(ImGuiKey_GamepadR1,              XINPUT_GAMEPAD_RIGHT_SHOULDER);
        } else {
            // Map it to the dpad
            const auto left_stick_left = gamepad.sThumbLX < -XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE * 2;
            if (m_xinput_context.vr.left_stick_left.was_pressed(left_stick_left)) {
                io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, true);
            } else if (!left_stick_left) {
                io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, false);
            }

            const auto left_stick_right = gamepad.sThumbLX > +XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE * 2;
            if (m_xinput_context.vr.left_stick_right.was_pressed(left_stick_right)) {
                io.AddKeyEvent(ImGuiKey_GamepadDpadRight, true);
            } else if (!left_stick_right) {
                io.AddKeyEvent(ImGuiKey_GamepadDpadRight, false);
            }

            const auto left_stick_up = gamepad.sThumbLY > +XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE * 2;
            if (m_xinput_context.vr.left_stick_up.was_pressed(left_stick_up)) {
                io.AddKeyEvent(ImGuiKey_GamepadDpadUp, true);
            } else if (!left_stick_up) {
                io.AddKeyEvent(ImGuiKey_GamepadDpadUp, false);
            }

            const auto left_stick_down = gamepad.sThumbLY < -XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE * 2;
            if (m_xinput_context.vr.left_stick_down.was_pressed(left_stick_down)) {
                io.AddKeyEvent(ImGuiKey_GamepadDpadDown, true);
            } else if (!left_stick_down) {
                io.AddKeyEvent(ImGuiKey_GamepadDpadDown, false);
            }
        }

        MAP_ANALOG(ImGuiKey_GamepadRStickLeft,      gamepad.sThumbRX, -XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, -32768);
        MAP_ANALOG(ImGuiKey_GamepadRStickRight,     gamepad.sThumbRX, +XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, +32767);
        MAP_ANALOG(ImGuiKey_GamepadRStickUp,        gamepad.sThumbRY, +XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, +32767);
        MAP_ANALOG(ImGuiKey_GamepadRStickDown,      gamepad.sThumbRY, -XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, -32768);
    });

    // Zero out the state so we don't send input to the game.
    ZeroMemory(&state.Gamepad, sizeof(XINPUT_GAMEPAD));
}

vrmod::UILayerPoseBasis VR::build_ui_layer_pose_basis(uint32_t render_frame_count) {
    vrmod::UILayerPoseBasis basis{};
    basis.render_frame_count = render_frame_count;
    basis.capture_time = std::chrono::steady_clock::now();
    basis.rotation_offset = get_rotation_offset();
    basis.pre_flattened_rotation = get_pre_flattened_rotation();
    basis.standing_origin = get_standing_origin();

    if (m_openxr == nullptr || get_runtime() == nullptr || !get_runtime()->is_openxr()) {
        return basis;
    }

    {
        std::scoped_lock lock{m_openxr->sync_assignment_mtx};
        basis.openxr_internal_frame_count = m_openxr->internal_frame_count;
        basis.openxr_internal_render_frame_count = m_openxr->internal_render_frame_count;

        const auto& state = m_openxr->pipeline_states[render_frame_count % runtimes::OpenXR::QUEUE_SIZE];
        basis.predicted_display_time = state.frame_state.predictedDisplayTime != 0
            ? state.frame_state.predictedDisplayTime
            : m_openxr->frame_state.predictedDisplayTime;
    }

    basis.pose_update_frame_count = m_openxr->last_pose_update_frame_count;
    basis.pose_update_time = m_openxr->last_successful_pose_update;
    basis.valid = m_openxr->got_first_poses && m_openxr->got_first_valid_poses;
    basis.stabilizer_allowed =
        basis.valid &&
        is_ui_layer_pose_stabilizer_enabled() &&
        is_ue_5_7_or_newer_for_ui_layer_pose() &&
        m_openxr->stage_space != XR_NULL_HANDLE &&
        m_openxr->view_space != XR_NULL_HANDLE;

    return basis;
}

VR::UILayerPoseTelemetrySnapshot VR::get_ui_layer_pose_telemetry_snapshot() {
    std::scoped_lock lock{m_ui_layer_pose_telemetry_mtx};
    return m_ui_layer_pose_snapshot;
}

void VR::record_ui_layer_pose_sample(
    const vrmod::UILayerPoseBasis* basis,
    runtimes::OpenXR::SwapchainIndex swapchain,
    XrEyeVisibility eye,
    bool follow_view,
    bool stabilizer_used,
    const glm::quat& hmd_rotation,
    const glm::quat& live_ui_rotation,
    const glm::quat& applied_rotation,
    const char* refusal_reason)
{
    if (!is_ui_layer_pose_telemetry_enabled() && !is_ui_layer_pose_stabilizer_enabled()) {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    const auto basis_valid = basis != nullptr && basis->valid;
    const auto swapchain_index = (uint32_t)swapchain;
    const auto last_ui_frame = m_is_d3d12 ? m_d3d12.openxr().get_last_acquired_frame(swapchain_index) : 0;
    const auto ui_image_age_frames = last_ui_frame == 0 ? -1 : std::max<int>(0, m_frame_count - (int)last_ui_frame);
    const auto pose_age_ms = basis != nullptr ? hitch_age_ms(now, basis->pose_update_time) : -1;
    const auto orientation_delta_deg = quat_delta_degrees(live_ui_rotation, applied_rotation);
    double hmd_angular_velocity_deg_s = 0.0;

    std::scoped_lock lock{m_ui_layer_pose_telemetry_mtx};

    if (m_ui_layer_pose_last_rotation_time.time_since_epoch().count() != 0) {
        const auto elapsed = std::chrono::duration<double>{now - m_ui_layer_pose_last_rotation_time}.count();
        if (elapsed > 0.0001) {
            hmd_angular_velocity_deg_s = quat_delta_degrees(m_ui_layer_pose_last_live_rotation, hmd_rotation) / elapsed;
        }
    }

    m_ui_layer_pose_last_live_rotation = hmd_rotation;
    m_ui_layer_pose_last_rotation_time = now;

    auto& sample = m_ui_layer_pose_samples[m_ui_layer_pose_cursor];
    sample = {};
    sample.timestamp = now;
    sample.sequence = ++m_ui_layer_pose_sequence;
    sample.render_frame_count = basis != nullptr ? basis->render_frame_count : (uint32_t)m_render_frame_count;
    sample.openxr_internal_frame_count = basis != nullptr ? basis->openxr_internal_frame_count : 0;
    sample.openxr_internal_render_frame_count = basis != nullptr ? basis->openxr_internal_render_frame_count : 0;
    sample.pose_update_frame_count = basis != nullptr ? basis->pose_update_frame_count : 0;
    sample.swapchain_index = swapchain_index;
    sample.eye = (int)eye;
    sample.basis_valid = basis_valid;
    sample.stabilizer_allowed = basis != nullptr && basis->stabilizer_allowed;
    sample.stabilizer_used = stabilizer_used;
    sample.follow_view = follow_view;
    sample.ui_image_age_frames = ui_image_age_frames;
    sample.pose_age_ms = pose_age_ms;
    sample.orientation_delta_deg = orientation_delta_deg;
    sample.hmd_angular_velocity_deg_s = hmd_angular_velocity_deg_s;
    sample.refusal_reason = refusal_reason != nullptr ? refusal_reason : "none";
    m_ui_layer_pose_cursor = (m_ui_layer_pose_cursor + 1) % UI_LAYER_POSE_TELEMETRY_RING_SIZE;

    auto& snapshot = m_ui_layer_pose_snapshot;
    ++snapshot.sample_count;
    if (stabilizer_used) {
        ++snapshot.stabilizer_used_count;
    }
    if (!basis_valid) {
        ++snapshot.invalid_basis_count;
    }
    if (follow_view) {
        ++snapshot.follow_view_count;
    }

    snapshot.last_render_frame_count = sample.render_frame_count;
    snapshot.last_openxr_internal_frame_count = sample.openxr_internal_frame_count;
    snapshot.last_openxr_internal_render_frame_count = sample.openxr_internal_render_frame_count;
    snapshot.last_pose_update_frame_count = sample.pose_update_frame_count;
    snapshot.last_swapchain_index = sample.swapchain_index;
    snapshot.last_eye = sample.eye;
    snapshot.last_basis_valid = sample.basis_valid;
    snapshot.last_stabilizer_used = sample.stabilizer_used;
    snapshot.last_follow_view = sample.follow_view;
    snapshot.last_ui_image_age_frames = sample.ui_image_age_frames;
    snapshot.last_pose_age_ms = sample.pose_age_ms;
    snapshot.last_orientation_delta_deg = sample.orientation_delta_deg;
    snapshot.last_hmd_angular_velocity_deg_s = sample.hmd_angular_velocity_deg_s;
    snapshot.max_orientation_delta_deg = std::max(snapshot.max_orientation_delta_deg, sample.orientation_delta_deg);
    snapshot.max_hmd_angular_velocity_deg_s = std::max(snapshot.max_hmd_angular_velocity_deg_s, sample.hmd_angular_velocity_deg_s);

    if (is_ui_layer_pose_telemetry_enabled() &&
        (m_ui_layer_pose_last_log.time_since_epoch().count() == 0 || now - m_ui_layer_pose_last_log >= std::chrono::seconds(5)))
    {
        SPDLOG_INFO(
            "[OpenXR][ui-layer-pose] samples={} stabilizer_used={} invalid_basis={} follow_view={} last_frame={} pose_age_ms={} ui_image_age_frames={} orient_delta_deg={:.2f} hmd_ang_vel_deg_s={:.2f} max_delta_deg={:.2f} max_hmd_ang_vel_deg_s={:.2f}",
            snapshot.sample_count,
            snapshot.stabilizer_used_count,
            snapshot.invalid_basis_count,
            snapshot.follow_view_count,
            snapshot.last_render_frame_count,
            snapshot.last_pose_age_ms,
            snapshot.last_ui_image_age_frames,
            snapshot.last_orientation_delta_deg,
            snapshot.last_hmd_angular_velocity_deg_s,
            snapshot.max_orientation_delta_deg,
            snapshot.max_hmd_angular_velocity_deg_s);
        m_ui_layer_pose_last_log = now;
    }
}

nlohmann::json VR::get_support_diagnostics() {
    auto cvars = m_cvar_manager->get_diagnostic_snapshot();
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    cvars["snapshot_age_ms"] = cvars.contains("sample_steady_ms")
        ? nlohmann::json(std::max<int64_t>(0, now_ms - cvars["sample_steady_ms"].get<int64_t>())) : nlohmann::json(nullptr);
    std::optional<double> cap;
    if (cvars.contains("values") && cvars["values"].contains("t.MaxFPS") && cvars["values"]["t.MaxFPS"].is_number()) {
        cap = cvars["values"]["t.MaxFPS"].get<double>();
    }

    int64_t display_period{};
    nlohmann::json xr{{"sampled", false}};
    {
        // Export must neither race runtime replacement nor wait for render callbacks.
        std::unique_lock lifetime{m_openvr_mtx, std::try_to_lock};
        if (!lifetime.owns_lock()) {
            xr["unavailable_reason"] = "Runtime busy; refresh later";
        } else if (m_runtime == nullptr || !m_runtime->is_openxr() || m_openxr == nullptr) {
            xr["unavailable_reason"] = "OpenXR is not the active runtime";
        } else {
            const auto& runtime = m_openxr;
            const auto& wait_only = runtime->native_wait_only_handoff;
            nlohmann::json wait_only_info{{"requested", m_native_openxr_wait_only->value()},
                {"status", native_openxr_wait_only_status()}, {"worker_waits", wait_only.worker_waits()},
                {"cooperative_waits", wait_only.cooperative_waits()}};
            std::unique_lock events{runtime->event_mtx, std::try_to_lock};
            std::unique_lock assignment{runtime->sync_assignment_mtx, std::try_to_lock};
            if (events.owns_lock() && assignment.owns_lock()) {
                display_period = runtime->frame_state.predictedDisplayPeriod;
                xr = {{"sampled", true}, {"internal_frame", runtime->internal_frame_count},
                    {"internal_render_frame", runtime->internal_render_frame_count},
                    {"pose_age_ms", runtime->get_pose_update_age_ms()},
                    {"session_state", static_cast<int>(runtime->session_state)}};
            } else {
                xr["unavailable_reason"] = "XR state busy; refresh later";
            }
            xr["native_wait_only"] = std::move(wait_only_info);
        }
    }
    std::optional<UILayerPoseTelemetrySnapshot> ui;
    {
        std::unique_lock lock{m_ui_layer_pose_telemetry_mtx, std::try_to_lock};
        if (lock.owns_lock()) { ui = m_ui_layer_pose_snapshot; }
    }
    nlohmann::json result{
        {"rendering_method", {{"requested", requested_rendering_method()}, {"effective", requests_synced_draw() && !supports_synced_draw() ?
            static_cast<int>(RenderingMethod::ALTERNATING) : m_rendering_method->value()},
            {"mono_generation", mono_generation()}, {"mono_status", mono_status()}, {"transition_pending", is_mono_transition_pending()}}},
        {"read_only", true}, {"cvars", std::move(cvars)}, {"openxr", std::move(xr)},
        {"pacing", utility::support::pacing(display_period, cap)},
        {"ui_pose_telemetry", {{"snapshot_read", ui.has_value()}, {"sampled", ui && ui->sample_count > 0},
            {"sample_count", ui ? nlohmann::json(ui->sample_count) : nlohmann::json(nullptr)},
            {"last_pose_age_ms", ui ? nlohmann::json(ui->last_pose_age_ms) : nlohmann::json(nullptr)},
            {"last_image_age_frames", ui ? nlohmann::json(ui->last_ui_image_age_frames) : nlohmann::json(nullptr)},
            {"note", "Ages belong to the last telemetry sample, not necessarily this export; zero samples means unavailable."}}},
        {"native_fix_same_pass", is_native_stereo_fix_same_pass_enabled()},
        {"native_fix_preserve_secondary_pass", is_native_stereo_fix_preserve_secondary_pass_enabled()},
        {"native_fix_page_checks_requested", native_stereo_fix_page_checks_requested()},
        {"native_rhi_command_page_checks_requested", native_rhi_command_page_checks_requested()},
    };
    if (m_fake_stereo_hook != nullptr) {
        if (const auto rtm = m_fake_stereo_hook->get_render_target_manager(); rtm != nullptr) {
            const auto capture = rtm->get_scene_capture_target_snapshot();
            result["native_capture"] = {{"published", capture != nullptr}, {"current_generation", rtm->get_scene_capture_generation()}};
            if (capture) {
                result["native_capture"]["published_generation"] = capture->generation;
                result["native_capture"]["width"] = capture->width;
                result["native_capture"]["height"] = capture->height;
            }
        }
    }
    return result;
}

void VR::record_hitch_snapshot_sample(std::chrono::steady_clock::time_point now) {
    auto& sample = m_hitch_snapshot_samples[m_hitch_snapshot_cursor];
    sample = {};
    sample.timestamp = now;
    sample.sequence = ++m_hitch_snapshot_sequence;
    sample.frame_count = m_frame_count;
    sample.render_frame_count = m_render_frame_count;
    sample.rendering_method = m_rendering_method != nullptr ? m_rendering_method->value() : -1;
    sample.hmd_active = is_hmd_active();
    sample.runtime_loaded = get_runtime() != nullptr && get_runtime()->loaded;
    sample.runtime_ready = get_runtime() != nullptr && get_runtime()->ready();
    sample.using_controllers = is_using_controllers();
    sample.using_afr = is_using_afr();
    sample.native_stereo_fix = is_native_stereo_fix_enabled();
    sample.submitted = m_submitted;
    sample.framework_frame_age_ms = g_framework == nullptr ? -1 : hitch_age_ms(now, g_framework->get_last_framework_on_frame_time());
    sample.mod_frame_age_ms = hitch_age_ms(now, m_last_mod_frame);
    sample.d3d12_frame_age_ms = hitch_age_ms(now, m_d3d12.get_last_on_frame_time());
    sample.cvar_change = m_cvar_manager != nullptr ? m_cvar_manager->get_change_snapshot() : CVarManager::ChangeSnapshot{};
    sample.d3d12 = m_is_d3d12 ? m_d3d12.get_hitch_frame_snapshot(this) : vrmod::D3D12Component::HitchFrameSnapshot{};
    sample.ui_layer_pose = get_ui_layer_pose_telemetry_snapshot();

    if (const auto runtime = get_runtime(); runtime != nullptr && runtime->is_openxr()) {
        if (const auto openxr = get_openxr_runtime(); openxr != nullptr) {
            sample.xr_wait_age_ms = hitch_age_ms(now, openxr->last_successful_wait_frame);
            sample.xr_begin_age_ms = hitch_age_ms(now, openxr->last_successful_begin_frame);
            sample.xr_end_age_ms = hitch_age_ms(now, openxr->last_successful_end_frame);
            sample.pose_update_age_ms = hitch_age_ms(now, openxr->last_successful_pose_update);
            sample.session_state = (int)openxr->session_state;
            sample.session_ready = openxr->session_ready;
            sample.frame_synced = openxr->frame_synced;
            sample.frame_began = openxr->frame_began;
            sample.got_first_poses = openxr->got_first_poses;
            sample.got_first_valid_poses = openxr->got_first_valid_poses;
            sample.accepted_relaxed_startup_poses = openxr->accepted_relaxed_startup_poses;
        }
    }

    m_hitch_snapshot_cursor = (m_hitch_snapshot_cursor + 1) % HITCH_SNAPSHOT_RING_SIZE;
    if (m_hitch_snapshot_cursor == 0) {
        m_hitch_snapshot_wrapped = true;
    }
}

void VR::enqueue_hitch_snapshot_dump(HitchSnapshotDumpRequest&& request) {
    {
        std::scoped_lock lock{m_hitch_snapshot_writer_mutex};

        if (!m_hitch_snapshot_writer_thread.joinable()) {
            m_hitch_snapshot_writer_thread = std::jthread([this](std::stop_token stop_token) {
                hitch_snapshot_writer_loop(stop_token);
            });
        }

        while (m_hitch_snapshot_dump_queue.size() >= HITCH_SNAPSHOT_MAX_PENDING_DUMPS) {
            m_hitch_snapshot_dump_queue.pop_front();
        }

        m_hitch_snapshot_dump_queue.emplace_back(std::move(request));
    }

    m_hitch_snapshot_writer_cv.notify_one();
}

void VR::hitch_snapshot_writer_loop(std::stop_token stop_token) {
    while (true) {
        HitchSnapshotDumpRequest request{};

        {
            std::unique_lock lock{m_hitch_snapshot_writer_mutex};
            m_hitch_snapshot_writer_cv.wait(lock, [this, &stop_token]() {
                return stop_token.stop_requested() || !m_hitch_snapshot_dump_queue.empty();
            });

            if (stop_token.stop_requested()) {
                m_hitch_snapshot_dump_queue.clear();
                return;
            }

            request = std::move(m_hitch_snapshot_dump_queue.front());
            m_hitch_snapshot_dump_queue.pop_front();
        }

        write_hitch_snapshot_request(std::move(request));
    }
}

void VR::stop_hitch_snapshot_writer() {
    if (!m_hitch_snapshot_writer_thread.joinable()) {
        return;
    }

    m_hitch_snapshot_writer_thread.request_stop();
    m_hitch_snapshot_writer_cv.notify_all();
    m_hitch_snapshot_writer_thread.join();

    std::scoped_lock lock{m_hitch_snapshot_writer_mutex};
    m_hitch_snapshot_dump_queue.clear();
}
void VR::write_hitch_snapshot_request(HitchSnapshotDumpRequest&& request) try {
    std::filesystem::create_directories(request.path.parent_path());

    json samples = json::array();

    for (const auto& sample : request.samples) {
        if (sample.timestamp.time_since_epoch().count() == 0) {
            continue;
        }

        const auto& d3d12 = sample.d3d12;
        const auto& ui_layer_pose = sample.ui_layer_pose;
        samples.push_back({
            {"age_ms", hitch_age_ms(request.dump_time, sample.timestamp)},
            {"sequence", sample.sequence},
            {"frame_count", sample.frame_count},
            {"render_frame_count", sample.render_frame_count},
            {"rendering_method", sample.rendering_method},
            {"hmd_active", sample.hmd_active},
            {"runtime_loaded", sample.runtime_loaded},
            {"runtime_ready", sample.runtime_ready},
            {"using_controllers", sample.using_controllers},
            {"using_afr", sample.using_afr},
            {"native_stereo_fix", sample.native_stereo_fix},
            {"submitted", sample.submitted},
            {"framework_frame_age_ms", sample.framework_frame_age_ms},
            {"mod_frame_age_ms", sample.mod_frame_age_ms},
            {"d3d12_frame_age_ms", sample.d3d12_frame_age_ms},
            {"xr_wait_age_ms", sample.xr_wait_age_ms},
            {"xr_begin_age_ms", sample.xr_begin_age_ms},
            {"xr_end_age_ms", sample.xr_end_age_ms},
            {"pose_update_age_ms", sample.pose_update_age_ms},
            {"session_state", sample.session_state},
            {"session_ready", sample.session_ready},
            {"frame_synced", sample.frame_synced},
            {"frame_began", sample.frame_began},
            {"got_first_poses", sample.got_first_poses},
            {"got_first_valid_poses", sample.got_first_valid_poses},
            {"accepted_relaxed_startup_poses", sample.accepted_relaxed_startup_poses},
            {"last_cvar_change", {
                {"counter", sample.cvar_change.counter},
                {"name", sample.cvar_change.name},
                {"value", sample.cvar_change.value},
                {"source", sample.cvar_change.source},
            }},
            {"d3d12", {
                {"sample_available", d3d12.sample_available},
                {"sample_busy", d3d12.sample_busy},
                {"captured_steady_ns", d3d12.captured_steady_ns},
                {"sample_age_ms", d3d12.sample_available && d3d12.captured_steady_ns > 0
                    ? hitch_age_ms(sample.timestamp, std::chrono::steady_clock::time_point{
                        std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                            std::chrono::nanoseconds{d3d12.captured_steady_ns})}) : -1},
                {"ui_extent_source", "last_rendered_allocation"},
                {"swapchain_stats_available", d3d12.swapchain_stats_available},
                {"swapchain_stats_busy", d3d12.swapchain_stats_busy},
                {"initialized", d3d12.initialized},
                {"force_reset", d3d12.force_reset},
                {"last_afr_state", d3d12.last_afr_state},
                {"has_prev_backbuffer", d3d12.has_prev_backbuffer},
                {"has_game_tex", d3d12.has_game_tex},
                {"has_ui_tex", d3d12.has_ui_tex},
                {"has_scene_capture_tex", d3d12.has_scene_capture_tex},
                {"backbuffer_width", d3d12.backbuffer_width},
                {"backbuffer_height", d3d12.backbuffer_height},
                {"ui_extent_width", d3d12.ui_extent_width},
                {"ui_extent_height", d3d12.ui_extent_height},
                {"hmd_width", d3d12.hmd_width},
                {"hmd_height", d3d12.hmd_height},
                {"openxr_swapchain_count", d3d12.openxr_swapchain_count},
                {"ui_swapchain_width", d3d12.ui_swapchain_width},
                {"ui_swapchain_height", d3d12.ui_swapchain_height},
                {"eye_swapchain_width", d3d12.eye_swapchain_width},
                {"eye_swapchain_height", d3d12.eye_swapchain_height},
                {"depth_swapchain_width", d3d12.depth_swapchain_width},
                {"depth_swapchain_height", d3d12.depth_swapchain_height},
                {"swapchain_recreate_count", d3d12.swapchain_recreate_count},
                {"last_swapchain_recreate_reasons", d3d12.last_swapchain_recreate_reasons},
                {"perf_on_frame_count", d3d12.perf_on_frame_count},
                {"perf_on_frame_avg_ms", d3d12.perf_on_frame_avg_ms},
                {"perf_on_frame_max_ms", d3d12.perf_on_frame_max_ms},
                {"perf_ui_copy_count", d3d12.perf_ui_copy_count},
                {"perf_ui_copy_avg_ms", d3d12.perf_ui_copy_avg_ms},
                {"perf_ui_copy_max_ms", d3d12.perf_ui_copy_max_ms},
                {"perf_swapchain_copy_count", d3d12.perf_swapchain_copy_count},
                {"perf_swapchain_copy_avg_ms", d3d12.perf_swapchain_copy_avg_ms},
                {"perf_swapchain_copy_max_ms", d3d12.perf_swapchain_copy_max_ms},
                {"perf_openxr_submit_count", d3d12.perf_openxr_submit_count},
                {"perf_openxr_submit_avg_ms", d3d12.perf_openxr_submit_avg_ms},
                {"perf_openxr_submit_max_ms", d3d12.perf_openxr_submit_max_ms},
            }},
            {"ui_layer_pose", {
                {"sample_count", ui_layer_pose.sample_count},
                {"stabilizer_used_count", ui_layer_pose.stabilizer_used_count},
                {"invalid_basis_count", ui_layer_pose.invalid_basis_count},
                {"follow_view_count", ui_layer_pose.follow_view_count},
                {"last_render_frame_count", ui_layer_pose.last_render_frame_count},
                {"last_openxr_internal_frame_count", ui_layer_pose.last_openxr_internal_frame_count},
                {"last_openxr_internal_render_frame_count", ui_layer_pose.last_openxr_internal_render_frame_count},
                {"last_pose_update_frame_count", ui_layer_pose.last_pose_update_frame_count},
                {"last_swapchain_index", ui_layer_pose.last_swapchain_index},
                {"last_eye", ui_layer_pose.last_eye},
                {"last_basis_valid", ui_layer_pose.last_basis_valid},
                {"last_stabilizer_used", ui_layer_pose.last_stabilizer_used},
                {"last_follow_view", ui_layer_pose.last_follow_view},
                {"last_ui_image_age_frames", ui_layer_pose.last_ui_image_age_frames},
                {"last_pose_age_ms", ui_layer_pose.last_pose_age_ms},
                {"last_orientation_delta_deg", ui_layer_pose.last_orientation_delta_deg},
                {"max_orientation_delta_deg", ui_layer_pose.max_orientation_delta_deg},
                {"last_hmd_angular_velocity_deg_s", ui_layer_pose.last_hmd_angular_velocity_deg_s},
                {"max_hmd_angular_velocity_deg_s", ui_layer_pose.max_hmd_angular_velocity_deg_s},
            }},
        });
    }

    const auto& latest_cvar_change = request.latest_cvar_change;
    json root{
        {"type", "uevr_hitch_snapshot"},
        {"tick_gap_ms", request.tick_gap_ms},
        {"suspected_stall", request.suspected_stall},
        {"sample_count", samples.size()},
        {"latest_cvar_change", {
            {"counter", latest_cvar_change.counter},
            {"name", latest_cvar_change.name},
            {"value", latest_cvar_change.value},
            {"source", latest_cvar_change.source},
        }},
        {"samples", std::move(samples)},
    };

    std::ofstream file{request.path};
    file << root.dump(2);
    SPDLOG_INFO("[VR][hitch-snapshot] Wrote {}", request.path.string());
} catch (const std::exception& e) {
    SPDLOG_WARN("[VR][hitch-snapshot] Failed to write snapshot: {}", e.what());
} catch (...) {
    SPDLOG_WARN("[VR][hitch-snapshot] Failed to write snapshot");
}

void VR::dump_hitch_snapshot(std::chrono::steady_clock::duration tick_gap, const char* suspected_stall, bool bypass_cooldown) try {
    if (!m_enable_hitch_diagnostics->value()) {
        return;
    }

    const auto now = std::chrono::steady_clock::now();

    if (!bypass_cooldown &&
        m_last_hitch_snapshot_dump.time_since_epoch().count() != 0 &&
        now - m_last_hitch_snapshot_dump < std::chrono::seconds(30))
    {
        return;
    }

    m_last_hitch_snapshot_dump = now;
    const auto dir = Framework::get_persistent_dir("hitch_snapshots");
    const auto path = dir / std::format(
        "hitch_snapshot_{}_{}.json",
        hitch_timestamp_suffix(),
        ++m_hitch_snapshot_dump_count);

    const auto count = m_hitch_snapshot_wrapped ? HITCH_SNAPSHOT_RING_SIZE : m_hitch_snapshot_cursor;
    const auto start = m_hitch_snapshot_wrapped ? m_hitch_snapshot_cursor : 0;
    HitchSnapshotDumpRequest request{};
    request.path = path;
    request.dump_time = now;
    request.tick_gap_ms = std::chrono::duration_cast<std::chrono::milliseconds>(tick_gap).count();
    request.suspected_stall = suspected_stall != nullptr ? suspected_stall : "unknown";
    request.latest_cvar_change = m_cvar_manager != nullptr ? m_cvar_manager->get_change_snapshot() : CVarManager::ChangeSnapshot{};
    request.samples.reserve(count);

    for (size_t i = 0; i < count; ++i) {
        const auto& sample = m_hitch_snapshot_samples[(start + i) % HITCH_SNAPSHOT_RING_SIZE];

        if (sample.timestamp.time_since_epoch().count() == 0) {
            continue;
        }

        request.samples.push_back(sample);
    }

    enqueue_hitch_snapshot_dump(std::move(request));
} catch (const std::exception& e) {
    SPDLOG_WARN("[VR][hitch-snapshot] Failed to queue snapshot: {}", e.what());
} catch (...) {
    SPDLOG_WARN("[VR][hitch-snapshot] Failed to queue snapshot");
}

void VR::note_stalker2_transition_stress(const char* reason) {
    if (!m_is_d3d12 || m_openxr == nullptr || get_runtime() == nullptr ||
        !get_runtime()->is_openxr() || !is_stalker2_legacy_ue51_runtime_cached() ||
        !m_openxr->got_first_valid_poses)
    {
        return;
    }

    constexpr auto STRESS_HOLD = std::chrono::milliseconds{350};
    constexpr auto NEW_BURST_GAP_MS = 1000LL;

    const auto now = std::chrono::steady_clock::now();
    const auto now_ms = steady_clock_ms(now);
    const auto previous_stress_ms = m_stalker2_transition_last_stress_ms.exchange(now_ms);

    if (previous_stress_ms == 0 || now_ms - previous_stress_ms > NEW_BURST_GAP_MS) {
        m_stalker2_transition_first_stress_ms.store(now_ms);
        m_stalker2_transition_last_defer_ms.store(0);
        m_stalker2_transition_deferred_frames.store(0);
    }

    const auto until_ms = steady_clock_ms(now + STRESS_HOLD);
    auto current_until_ms = m_stalker2_transition_stress_until_ms.load();

    while (until_ms > current_until_ms &&
        !m_stalker2_transition_stress_until_ms.compare_exchange_weak(current_until_ms, until_ms))
    {
    }

    const auto events = m_stalker2_transition_stress_events.fetch_add(1) + 1;

    SPDLOG_INFO_EVERY_N_SEC(
        2,
        "[Stalker2][OpenXR] Transition stress noted reason={} events={} hold_until_ms={}",
        reason != nullptr ? reason : "unknown",
        events,
        m_stalker2_transition_stress_until_ms.load());
}

bool VR::should_defer_stalker2_openxr_frame_for_transition(const char* reason) {
    if (!m_is_d3d12 || m_openxr == nullptr || get_runtime() == nullptr ||
        !get_runtime()->is_openxr() || !is_stalker2_legacy_ue51_runtime_cached() ||
        !m_openxr->can_run_frame_loop() || !m_openxr->got_first_valid_poses)
    {
        return false;
    }

    if (!STALKER2_TRANSITION_OPENXR_DEFERS_ENABLED) {
        SPDLOG_INFO_ONCE(
            "[Stalker2][OpenXR] Transition defer guard disabled for A/B; leaving stable RT copy and stress diagnostics active");
        return false;
    }

    // Never interfere with an already-open or already-waited frame. The guard is
    // only for avoiding a new blocking xrWaitFrame while UE5.1 is in a known
    // Stalker2 cutscene/gameplay render-target transition.
    if (m_openxr->frame_began || m_openxr->frame_synced) {
        return false;
    }

    constexpr auto MAX_BURST_DEFER_MS = 700LL;
    constexpr auto MIN_DEFER_SPACING_MS = 16LL;
    constexpr auto MAX_DEFERRED_FRAMES_PER_BURST = 1u;
    constexpr auto MAX_LAST_END_AGE_MS = 250LL;

    const auto now_ms = steady_clock_ms();
    const auto until_ms = m_stalker2_transition_stress_until_ms.load();
    const auto now = std::chrono::steady_clock::now();

    if (until_ms == 0 || now_ms > until_ms) {
        return false;
    }

    if (!m_openxr->ever_submitted ||
        m_openxr->last_successful_end_frame.time_since_epoch().count() == 0 ||
        std::chrono::duration_cast<std::chrono::milliseconds>(now - m_openxr->last_successful_end_frame).count() > MAX_LAST_END_AGE_MS)
    {
        return false;
    }

    const auto first_stress_ms = m_stalker2_transition_first_stress_ms.load();

    if (first_stress_ms == 0 || now_ms - first_stress_ms > MAX_BURST_DEFER_MS) {
        return false;
    }

    if (m_stalker2_transition_deferred_frames.load() >= MAX_DEFERRED_FRAMES_PER_BURST) {
        return false;
    }

    const auto previous_defer_ms = m_stalker2_transition_last_defer_ms.exchange(now_ms);

    if (previous_defer_ms != 0 && now_ms - previous_defer_ms < MIN_DEFER_SPACING_MS) {
        return false;
    }

    const auto deferred = m_stalker2_transition_deferred_frames.fetch_add(1) + 1;

    SPDLOG_WARNING_EVERY_N_SEC(
        1,
        "[Stalker2][OpenXR] Deferring one D3D12 OpenXR submit during transition stress reason={} deferred={} until_ms={} first_stress_age_ms={}",
        reason != nullptr ? reason : "unknown",
        deferred,
        until_ms,
        now_ms - first_stress_ms);

    return true;
}

namespace {
namespace crowd = uevr::prospi::crowd;

struct CrowdProxy {
    safetyhook::MidHook binding;
    safetyhook::InlineHook gather;
    uintptr_t table{};
    std::atomic<uintptr_t> viewport{};
    std::atomic<uint64_t> quad_epoch{};
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    std::atomic<uintptr_t> aligned_viewport{};
#endif
    std::atomic<unsigned> observed{};
    bool attempted{}, available{};
};
CrowdProxy crowd_proxy{};
thread_local crowd::Binding* crowd_call{};

// This is the proxy's own AddMesh call, not the global mesh collector.
// Only a synchronous call from the verified proxy may supply an index.
void crowd_index(safetyhook::Context& ctx) {
    auto* current = crowd_call;
    uintptr_t collector{};
    if (current && read_prospi_player_bytes(ctx.rsp+0x110,&collector,sizeof(collector)) &&
        current->accepts(ctx.rbp,collector,ctx.rdx,ctx.r8,ctx.rsi)) {
        ++current->batches;
        ctx.rdx = current->index;
    }
}

void gather_crowd(uintptr_t proxy, uintptr_t views, uintptr_t family, uint32_t visibility, uintptr_t collector) {
    auto& hook = crowd_proxy;
    const auto original = [&] { hook.gather.unsafe_call<void>(proxy,views,family,visibility,collector); };
    const auto viewport = hook.viewport.load(std::memory_order_acquire);
    uintptr_t table{};
    auto* previous = std::exchange(crowd_call,nullptr);
    utility::ScopeGuard restore{[&] { crowd_call = previous; }};
    if (!viewport || previous || !read_prospi_player_bytes(proxy,&table,sizeof(table)) || table != hook.table) {
        original();
        return;
    }
    const auto epoch = hook.quad_epoch.load(std::memory_order_acquire);
    const auto extra = crowd::destinations(read_prospi_player_bytes,viewport,family,views,collector,visibility,epoch != 0);
    if (!extra) { original(); return; }

    // A collector mutates MeshIdInPrimitive and the dynamic primitive-data
    // index per view. Have the proxy allocate its own independent batches;
    // never share or memcpy an already submitted FMeshBatch.
    crowd::Binding call{proxy,collector};
    crowd_call = &call;
    original();
    const auto original_batches = call.batches;
    if (!original_batches) { return; }
    unsigned observed = 1;
    for (unsigned i=1; i<4; ++i) {
        if (!(extra & (1u<<i))) { continue; }
        if (hook.viewport.load(std::memory_order_acquire) != viewport ||
            hook.quad_epoch.load(std::memory_order_acquire) != epoch) { break; }
        call.index = i;
        call.batches = 0;
        original();
        if (call.batches != original_batches) { break; }
        observed |= 1u<<i;
    }
    // Only report a full mask if one collector actually received every batch.
    const auto bit = 1u << observed;
    if (!(hook.observed.load(std::memory_order_relaxed) & bit)) {
        hook.observed.fetch_or(bit,std::memory_order_relaxed);
    }
}

bool install_crowd_proxy() {
    auto& hook = crowd_proxy;
    const auto module = utility::get_executable();
    const auto base = reinterpret_cast<uintptr_t>(module);
    const auto size = utility::get_module_size(module);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!size || !read_prospi_player_bytes(base,&dos,sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew <= 0 || dos.e_lfanew >= 0x1000 ||
        !read_prospi_player_bytes(base+dos.e_lfanew,&nt,sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.OptionalHeader.SizeOfImage != *size ||
        !crowd::verified(read_prospi_player_bytes,base,nt.OptionalHeader.SizeOfImage,nt.FileHeader.TimeDateStamp)) {
        return false;
    }
    hook.table = base+crowd::proxy_table;
    hook.binding = safetyhook::create_mid(reinterpret_cast<void*>(base+crowd::bind_index),
        crowd_index,safetyhook::MidHook::StartDisabled);
    hook.gather = safetyhook::create_inline(reinterpret_cast<void*>(base+crowd::gather),
        gather_crowd,safetyhook::InlineHook::StartDisabled);
    return hook.binding && hook.gather && hook.binding.enable() && hook.gather.enable();
}
} // namespace

#if defined(UEVR_ENABLE_QUAD_VIEWS)
bool VR::prospi_quad_alignment(uintptr_t viewport) const {
    // Only the verified eBaseball 2.4.0 proxy publishes a main viewport.
    return viewport && viewport == crowd_proxy.aligned_viewport.load(std::memory_order_acquire) &&
        viewport == crowd_proxy.viewport.load(std::memory_order_acquire);
}
#endif

void VR::publish_prospi_world_cull_settings() {
    if (m_prospi_per_view_crowd->value() || crowd_proxy.attempted) {
        auto& hook = crowd_proxy;
        uintptr_t viewport{};
        uint64_t epoch{};
        if (m_prospi_per_view_crowd->value() && is_prospi_executable() && is_ebaseball_pro_spirit_variant() &&
            g_framework->is_dx12() && is_hmd_active() && is_using_native_stereo() && !is_native_stereo_fix_enabled() &&
            !is_using_2d_screen() && !is_stereo_emulation_enabled() && !is_splitscreen_compatibility_enabled() &&
            !is_sceneview_compatibility_enabled() && m_fake_stereo_hook) {
            if (!hook.attempted) {
                hook.attempted = true;
                hook.available = install_crowd_proxy();
                SPDLOG_INFO("[ProSpi][Crowd] Verified per-view proxy: {}", hook.available);
            }
            if (hook.available) {
                if (auto* rtm = m_fake_stereo_hook->get_render_target_manager()) {
                    viewport = reinterpret_cast<uintptr_t>(rtm->get_viewport());
                }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                // Preparing the layer does not authorize a four-view gather.
                // Match the draw's live session and native-pair proof, then
                // re-validate the actual view family inside the callback.
                if (viewport && quad_attached()) {
                    const auto& session = m_quad_render_session;
                    if (session && !session->suspended.load() &&
                        session->change.phase() == uevr::quadview::Change::idle &&
                        session->verified_pair.load()) {
                        epoch = session->lifecycle.epoch();
                    }
                }
#endif
            }
        }
        if (hook.viewport.load(std::memory_order_relaxed) != viewport || hook.quad_epoch.load(std::memory_order_relaxed) != epoch) {
            hook.quad_epoch.store(epoch,std::memory_order_release);
            hook.viewport.store(viewport,std::memory_order_release);
        }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        const auto aligned = viewport && quad_attached() && m_prospi_quad_alignment->value() ? viewport : uintptr_t{};
        if (hook.aligned_viewport.load(std::memory_order_relaxed) != aligned) {
            hook.aligned_viewport.store(aligned,std::memory_order_release);
        }
#endif
        static unsigned reported{};
        const auto now = hook.observed.load(std::memory_order_relaxed);
        if (now != reported) {
            for (unsigned mask = 1; mask < 16; ++mask) {
                if ((now & ~reported) & (1u << mask)) {
                    SPDLOG_INFO("[ProSpi][Crowd] Observed mesh submission mask=0x{:x}",mask);
                }
            }
            reported = now;
        }
    }
    using uevr::prospi::bookkeeping::WorldCullValues;
    const bool enabled = is_prospi_executable() && m_match_game_fov_prospi_spectator_world_cull_override->value();
    m_prospi_world_cull_changes.update(enabled, [&] {
        return WorldCullValues{
            m_match_game_fov_prospi_spectator_world_cull_horizontal_scale->value(),
            m_match_game_fov_prospi_spectator_world_cull_vertical_scale->value(),
            m_match_game_fov_prospi_spectator_world_cull_horizontal_cap->value(),
            m_match_game_fov_prospi_spectator_world_cull_vertical_cap->value(),
            m_match_game_fov_prospi_spectator_world_cull_lod_slope_scale->value(),
            m_match_game_fov_prospi_spectator_world_cull_lod_bias_offset->value(),
            m_match_game_fov_prospi_spectator_world_cull_horizontal_cap_enabled->value(),
            m_match_game_fov_prospi_spectator_world_cull_vertical_cap_enabled->value(),
            m_match_game_fov_prospi_spectator_world_cull_expand_depth->value(),
            m_match_game_fov_prospi_spectator_world_cull_lod_override->value(),
        };
    }, [&](const std::optional<WorldCullValues>& settings) {
        if (settings) {
            m_prospi_spectator_world_cull_horizontal_scale.store(settings->horizontal_scale, std::memory_order_relaxed);
            m_prospi_spectator_world_cull_vertical_scale.store(settings->vertical_scale, std::memory_order_relaxed);
            m_prospi_spectator_world_cull_horizontal_cap.store(settings->horizontal_cap, std::memory_order_relaxed);
            m_prospi_spectator_world_cull_vertical_cap.store(settings->vertical_cap, std::memory_order_relaxed);
            m_prospi_spectator_world_cull_horizontal_cap_enabled.store(settings->horizontal_cap_enabled, std::memory_order_relaxed);
            m_prospi_spectator_world_cull_vertical_cap_enabled.store(settings->vertical_cap_enabled, std::memory_order_relaxed);
            m_prospi_spectator_world_cull_expand_depth_enabled.store(settings->expand_depth, std::memory_order_relaxed);
            m_prospi_spectator_world_cull_lod_override_enabled.store(settings->lod_override, std::memory_order_relaxed);
            m_prospi_spectator_world_cull_lod_slope_scale.store(settings->lod_slope_scale, std::memory_order_relaxed);
            m_prospi_spectator_world_cull_lod_bias_offset.store(settings->lod_bias_offset, std::memory_order_relaxed);
        }
        m_prospi_spectator_world_cull_override_enabled.store(settings.has_value(), std::memory_order_release);
    });
    if (enabled && !m_prospi_spectator_world_cull_hook_attempted) {
        attempt_hook_prospi_spectator_world_cull();
    }
}

void VR::attempt_hook_prospi_spectator_world_cull() {
    if (m_prospi_spectator_world_cull_hook_attempted || !is_prospi_executable()) {
        return;
    }

    m_prospi_spectator_world_cull_hook_attempted = true;

    // FWorldCullUniformBuffer is passed in r8 immediately before the spectator
    // module creates its uniform buffer for /Spectator/worldcull.usf.
    constexpr const char* WORLD_CULL_UNIFORM_CREATE_PATTERN =
        "4C 8D 85 ? ? ? ? 41 BE 01 00 00 00 48 8D 55 ? 48 8B 01 "
        "44 89 74 24 28 89 74 24 20 FF 90 00 01 00 00";

    const auto sequence = utility::scan(utility::get_executable(), WORLD_CULL_UNIFORM_CREATE_PATTERN);
    if (!sequence) {
        SPDLOG_WARN("[PROSPI_WORLD_CULL] Failed to find spectator FWorldCullUniformBuffer creation sequence");
        return;
    }

    constexpr uintptr_t CALL_OFFSET = 0x1d;
    const auto hook_address = *sequence + CALL_OFFSET;
    auto hook = safetyhook::create_mid((void*)hook_address, &VR::prospi_spectator_world_cull_hook);
    if (!hook) {
        SPDLOG_WARN("[PROSPI_WORLD_CULL] Failed to hook spectator world-cull uniform creation at 0x{:x}", hook_address);
        return;
    }

    m_prospi_spectator_world_cull_hook = std::move(hook);
    m_prospi_spectator_world_cull_hook_address.store(hook_address, std::memory_order_relaxed);
    m_prospi_spectator_world_cull_hooked.store(true, std::memory_order_relaxed);

    const auto module_base = reinterpret_cast<uintptr_t>(utility::get_executable());
    SPDLOG_INFO(
        "[PROSPI_WORLD_CULL] Hooked /Spectator/worldcull.usf uniform creation for {} at 0x{:x} (RVA 0x{:x})",
        get_prospi_game_variant_name(),
        hook_address,
        hook_address - module_base);
}

void VR::prospi_spectator_world_cull_hook(safetyhook::Context& ctx) {
    if (g_framework == nullptr || g_framework->vr() == nullptr) {
        return;
    }

    auto* vr = g_framework->vr().get();
    if (!vr->m_prospi_spectator_world_cull_override_enabled.load(std::memory_order_acquire)) {
        return;
    }

    auto* uniform = reinterpret_cast<ProSpiWorldCullUniformBuffer*>(ctx.r8);
    if (uniform == nullptr) {
        return;
    }

    if (!is_plausible_prospi_world_cull_uniform(*uniform)) {
        const auto rejected = vr->m_prospi_spectator_world_cull_rejected_count.fetch_add(1, std::memory_order_relaxed) + 1;
        SPDLOG_WARNING_EVERY_N_SEC(
            1,
            "[PROSPI_WORLD_CULL] Rejected implausible {} uniform layout at 0x{:x}: rejected={} instances={} views={} lods={} cot_h={} cot_v={}",
            get_prospi_game_variant_name(),
            reinterpret_cast<uintptr_t>(uniform),
            rejected,
            uniform->num_instances,
            uniform->num_views,
            uniform->num_lods,
            uniform->cot_fov[1],
            uniform->cot_fov[0]);
        return;
    }

    vr->m_prospi_spectator_world_cull_layout_validated.store(true, std::memory_order_relaxed);

    const auto horizontal_scale =
        std::clamp(vr->m_prospi_spectator_world_cull_horizontal_scale.load(std::memory_order_relaxed), 0.001f, 128.0f);
    const auto vertical_scale =
        std::clamp(vr->m_prospi_spectator_world_cull_vertical_scale.load(std::memory_order_relaxed), 0.001f, 128.0f);
    const auto horizontal_cap =
        std::clamp(vr->m_prospi_spectator_world_cull_horizontal_cap.load(std::memory_order_relaxed), 0.01f, 64.0f);
    const auto vertical_cap =
        std::clamp(vr->m_prospi_spectator_world_cull_vertical_cap.load(std::memory_order_relaxed), 0.01f, 64.0f);
    const auto horizontal_before = uniform->cot_fov[1];
    const auto vertical_before = uniform->cot_fov[0];
    const auto lod_slope_before = uniform->lod_slope;
    const auto lod_bias_before = uniform->lod_bias;
    bool horizontal_capped = false;
    bool vertical_capped = false;

    if (std::isfinite(horizontal_before)) {
        auto horizontal_after = horizontal_before * horizontal_scale;
        if (vr->m_prospi_spectator_world_cull_horizontal_cap_enabled.load(std::memory_order_relaxed)) {
            horizontal_capped = std::abs(horizontal_after) > horizontal_cap;
            horizontal_after = std::copysign(std::min(std::abs(horizontal_after), horizontal_cap), horizontal_after);
        }
        uniform->cot_fov[1] = horizontal_after;
    }

    if (std::isfinite(vertical_before)) {
        auto vertical_after = vertical_before * vertical_scale;
        if (vr->m_prospi_spectator_world_cull_vertical_cap_enabled.load(std::memory_order_relaxed)) {
            vertical_capped = std::abs(vertical_after) > vertical_cap;
            vertical_after = std::copysign(std::min(std::abs(vertical_after), vertical_cap), vertical_after);
        }
        uniform->cot_fov[0] = vertical_after;
    }

    const auto lod_override_enabled =
        vr->m_prospi_spectator_world_cull_lod_override_enabled.load(std::memory_order_relaxed);
    if (lod_override_enabled) {
        constexpr float MAX_REASONABLE_LOD_VALUE = 1.0e6f;
        auto lod_slope_scale =
            std::clamp(vr->m_prospi_spectator_world_cull_lod_slope_scale.load(std::memory_order_relaxed), 0.0625f, 4.0f);
        if (vr->m_matchday.relief.load(std::memory_order_relaxed)) {
            lod_slope_scale = uevr::prospi::matchday::CrowdBudget::slope(lod_slope_scale);
        }
        const auto lod_bias_offset =
            std::clamp(vr->m_prospi_spectator_world_cull_lod_bias_offset.load(std::memory_order_relaxed), -8.0f, 8.0f);

        uniform->lod_slope =
            std::clamp(lod_slope_before * lod_slope_scale, -MAX_REASONABLE_LOD_VALUE, MAX_REASONABLE_LOD_VALUE);
        uniform->lod_bias =
            std::clamp(lod_bias_before + lod_bias_offset, -MAX_REASONABLE_LOD_VALUE, MAX_REASONABLE_LOD_VALUE);
    }

    const auto num_views = std::clamp<uint32_t>(uniform->num_views, 0u, 8u);
    if (vr->m_prospi_spectator_world_cull_expand_depth_enabled.load(std::memory_order_relaxed)) {
        constexpr float DEPTH_MIN = -1.0e9f;
        constexpr float DEPTH_MAX = 1.0e9f;

        for (uint32_t i = 0; i < num_views; ++i) {
            uniform->min_z[i][0] = DEPTH_MIN;
            uniform->max_z[i][0] = DEPTH_MAX;
        }
    }

    const auto calls = vr->m_prospi_spectator_world_cull_call_count.fetch_add(1, std::memory_order_relaxed) + 1;
    vr->m_prospi_spectator_world_cull_last_horizontal_before.store(horizontal_before, std::memory_order_relaxed);
    vr->m_prospi_spectator_world_cull_last_horizontal_after.store(uniform->cot_fov[1], std::memory_order_relaxed);
    vr->m_prospi_spectator_world_cull_last_vertical_before.store(vertical_before, std::memory_order_relaxed);
    vr->m_prospi_spectator_world_cull_last_vertical_after.store(uniform->cot_fov[0], std::memory_order_relaxed);
    vr->m_prospi_spectator_world_cull_last_lod_slope_before.store(lod_slope_before, std::memory_order_relaxed);
    vr->m_prospi_spectator_world_cull_last_lod_slope_after.store(uniform->lod_slope, std::memory_order_relaxed);
    vr->m_prospi_spectator_world_cull_last_lod_bias_before.store(lod_bias_before, std::memory_order_relaxed);
    vr->m_prospi_spectator_world_cull_last_lod_bias_after.store(uniform->lod_bias, std::memory_order_relaxed);
    vr->m_prospi_spectator_world_cull_last_num_instances.store((int32_t)uniform->num_instances, std::memory_order_relaxed);
    vr->m_prospi_spectator_world_cull_last_num_views.store((int32_t)uniform->num_views, std::memory_order_relaxed);
    vr->m_prospi_spectator_world_cull_last_num_lods.store((int32_t)uniform->num_lods, std::memory_order_relaxed);

    const auto now_ms = steady_clock_ms();
    auto last_ms = vr->m_prospi_spectator_world_cull_last_log_ms.load(std::memory_order_relaxed);
    // This callback runs on a render hot path. Keep diagnostics available
    // without forcing a synchronous file write every second during gameplay.
    if ((last_ms == 0 || now_ms - last_ms >= 5000) &&
        vr->m_prospi_spectator_world_cull_last_log_ms.compare_exchange_strong(last_ms, now_ms, std::memory_order_relaxed))
    {
        SPDLOG_INFO(
            "[PROSPI_WORLD_CULL] game={} calls={} uniform=0x{:x} instances={} views={} lods={} cot_h={:.6f}->{:.6f} scale_h={:.4f} cap_h={}:{:.4f}:hit={} cot_v={:.6f}->{:.6f} scale_v={:.4f} cap_v={}:{:.4f}:hit={} depth_expand={} min0={:.3f} max0={:.3f} lod_override={} slope={:.6f}->{:.6f} bias={:.6f}->{:.6f}",
            get_prospi_game_variant_name(),
            calls,
            (uintptr_t)uniform,
            uniform->num_instances,
            uniform->num_views,
            uniform->num_lods,
            horizontal_before,
            uniform->cot_fov[1],
            horizontal_scale,
            vr->m_prospi_spectator_world_cull_horizontal_cap_enabled.load(std::memory_order_relaxed),
            horizontal_cap,
            horizontal_capped,
            vertical_before,
            uniform->cot_fov[0],
            vertical_scale,
            vr->m_prospi_spectator_world_cull_vertical_cap_enabled.load(std::memory_order_relaxed),
            vertical_cap,
            vertical_capped,
            vr->m_prospi_spectator_world_cull_expand_depth_enabled.load(std::memory_order_relaxed),
            uniform->min_z[0][0],
            uniform->max_z[0][0],
            lod_override_enabled,
            lod_slope_before,
            uniform->lod_slope,
            lod_bias_before,
            uniform->lod_bias);
    }
}

void VR::attempt_hook_prospi_player_visibility() {
    if (m_prospi_player_visibility_hook_attempted || !is_prospi_executable()) {
        return;
    }

    m_prospi_player_visibility_hook_attempted = true;

    // ProSpi's player renderer computes a visibility bit in R12B, then passes
    // it to the renderer backend in R8D. The adjacent object-enabled flag at
    // +0x6e0 lets the guard preserve intentional PLAYEROFF transitions.
    constexpr const char* PLAYER_VISIBILITY_HANDOFF_PATTERN =
        "E8 ? ? ? ? 4C 8B 08 45 0F B6 C4 48 8B 57 08 48 8B C8 "
        "41 FF 91 E8 00 00 00 F3 0F 10 8F 70 07 00 00";
    constexpr uintptr_t HOOK_OFFSET = 0x8;
    constexpr std::array<uint8_t, 4> EXPECTED_HOOK_BYTES{0x45, 0x0F, 0xB6, 0xC4};

    const auto module = utility::get_executable();
    const auto module_size = utility::get_module_size(module);
    const auto module_base = reinterpret_cast<uintptr_t>(module);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (module_size && read_prospi_player_bytes(module_base, &dos, sizeof(dos)) &&
        dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew > 0 && dos.e_lfanew < 0x1000 &&
        read_prospi_player_bytes(module_base+dos.e_lfanew, &nt, sizeof(nt)) &&
        nt.Signature == IMAGE_NT_SIGNATURE && nt.OptionalHeader.SizeOfImage == *module_size) {
        m_prospi_player_layout = uevr::prospi::players::verified_layout(
            read_prospi_player_bytes, module_base, nt.OptionalHeader.SizeOfImage, nt.FileHeader.TimeDateStamp);
    }
    if (m_prospi_player_layout) {
        const auto address = module_base+m_prospi_player_layout->handoff;
        DWORD64 image{};
        const auto function = RtlLookupFunctionEntry(address, &image, nullptr);
        if (!function || image != module_base || address < image+function->BeginAddress ||
            address+4 > image+function->EndAddress) {
            m_prospi_player_layout.reset();
        } else {
            auto hook = safetyhook::create_mid(reinterpret_cast<void*>(address), &VR::prospi_player_visibility_hook);
            if (!hook) {
                m_prospi_player_visibility_hook_status.store(-4);
                return;
            }
            m_prospi_player_visibility_hook = std::move(hook);
            m_prospi_player_visibility_hook_address.store(address);
            m_prospi_player_visibility_hook_status.store(1);
            m_matchday.plate_supported = uevr::prospi::plate::verify_roles(read_prospi_player_bytes, *m_prospi_player_layout);
            m_prospi_player_native_ready.store(true, std::memory_order_release);
            SPDLOG_INFO("[PROSPI_PLAYER_VISIBILITY] Validated {} native player bounds/transform/enabled/handoff contract; fixed 256-state cache, no object scan (RVA 0x{:x})",
                get_prospi_game_variant_name(), m_prospi_player_layout->handoff);
            return;
        }
    }
    const auto sequence = utility::scan(module, PLAYER_VISIBILITY_HANDOFF_PATTERN);
    if (!module_size || !sequence) {
        m_prospi_player_visibility_hook_status.store(-1, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_PLAYER_VISIBILITY] Failed to find the guarded player-renderer visibility handoff");
        return;
    }

    const auto module_end = module_base + *module_size;
    if (*sequence < module_base || *sequence + HOOK_OFFSET + EXPECTED_HOOK_BYTES.size() > module_end) {
        m_prospi_player_visibility_hook_status.store(-3, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_PLAYER_VISIBILITY] Rejected out-of-range signature at 0x{:x}", *sequence);
        return;
    }

    const auto second_start = *sequence + 1;
    if (second_start < module_end) {
        const auto second = utility::scan(second_start, module_end - second_start, PLAYER_VISIBILITY_HANDOFF_PATTERN);
        if (second) {
            m_prospi_player_visibility_hook_status.store(-2, std::memory_order_relaxed);
            SPDLOG_WARN(
                "[PROSPI_PLAYER_VISIBILITY] Refusing ambiguous signature matches at 0x{:x} and 0x{:x}",
                *sequence,
                *second);
            return;
        }
    }

    const auto hook_address = *sequence + HOOK_OFFSET;
    const auto* hook_bytes = reinterpret_cast<const uint8_t*>(hook_address);
    if (!std::equal(EXPECTED_HOOK_BYTES.begin(), EXPECTED_HOOK_BYTES.end(), hook_bytes)) {
        m_prospi_player_visibility_hook_status.store(-3, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_PLAYER_VISIBILITY] Rejected unexpected instruction bytes at 0x{:x}", hook_address);
        return;
    }

    auto hook = safetyhook::create_mid((void*)hook_address, &VR::prospi_player_visibility_hook);
    if (!hook) {
        m_prospi_player_visibility_hook_status.store(-4, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_PLAYER_VISIBILITY] Failed to install guarded hook at 0x{:x}", hook_address);
        return;
    }

    m_prospi_player_visibility_hook = std::move(hook);
    m_prospi_player_visibility_hook_address.store(hook_address, std::memory_order_relaxed);
    m_prospi_player_visibility_hook_status.store(1, std::memory_order_relaxed);
    SPDLOG_INFO(
        "[PROSPI_PLAYER_VISIBILITY] Hooked player-renderer visibility handoff for {} at 0x{:x} (RVA 0x{:x})",
        get_prospi_game_variant_name(),
        hook_address,
        hook_address - module_base);
}

bool VR::preserve_prospi_plate_actor(const uevr::prospi::players::Layout& layout,
    const uevr::prospi::players::State& state, uint64_t scope, uint64_t generation, int64_t now,
    safetyhook::Context& ctx) {
    using namespace uevr::prospi;
    auto& md = m_matchday;
    const auto pinned = [&] {
        return md.stand.active.load(std::memory_order_acquire) &&
            md.stand.command.load(std::memory_order_acquire) == matchday::Command::none;
    };
    if (!md.plate_supported || !pinned() || GetCurrentThreadId() != m_prospi_player_thread.load()) { return false; }
    const auto tick = m_prospi_player_tick.load(std::memory_order_relaxed);
    auto& window = md.plate_window;
    if (!window.ready(tick, now, scope, generation, md.stand.park.load())) { return false; }

    const auto actor = plate::identify(read_prospi_player_bytes, layout, state);
    if (!actor || !window.observe(tick, actor->role, state.identity)) { return false; }
    std::array<players::View, 2> views{};
    {
        std::unique_lock lock{m_prospi_player_views_mutex, std::try_to_lock};
        if (!lock.owns_lock()) { return false; }
        views = m_prospi_player_views;
    }
    if (!window.in_view(views, actor->bounds, now) || !uses_prospi_camera_cut_guard() || m_disable_vr) { return false; }
    const auto current = players::read_state(read_prospi_player_bytes, layout, state.identity.state);
    if (!current || *current != state || !md.preserve_plate.load() || !pinned() ||
        !m_prospi_player_visibility_guard_enabled.load(std::memory_order_acquire) ||
        m_prospi_player_visibility_mode.load() != uint8_t(ProSpiPlayerVisibilityMode::BALANCED) ||
        m_prospi_player_scope.load() != scope || m_prospi_player_visibility_balanced_generation.load() != generation) {
        return false;
    }
    // Change only this renderer handoff. Never edit +0x6e0 or teach the
    // normal player cache that an intentionally hidden model was visible.
    players::restore_visibility(ctx, layout.r15);
    md.plate_restores[actor->role == 3 ? 0 : 1].fetch_add(1, std::memory_order_relaxed);
    return true;
}

void VR::prospi_player_visibility_hook(safetyhook::Context& ctx) {
    if (g_framework == nullptr || g_framework->vr() == nullptr) {
        return;
    }

    auto* vr = g_framework->vr().get();
    if (!vr->m_prospi_player_visibility_guard_enabled.load(std::memory_order_acquire)) {
        return;
    }

    const auto mode = static_cast<ProSpiPlayerVisibilityMode>(
        vr->m_prospi_player_visibility_mode.load(std::memory_order_relaxed));
    if (mode == ProSpiPlayerVisibilityMode::OFF) {
        return;
    }

    struct PendingCounters {
        uint64_t observed{};
        uint64_t forced{};
        uint64_t intentional_off{};
        uint64_t rejected{};
        uint64_t learned{};
        uint64_t evicted{};
        uint64_t expired{};
        uint64_t skipped{};
    };
    struct RecentVisibleState {
        uintptr_t state_address{};
        int64_t last_visible_ms{};
        uint64_t generation{};
    };
    static thread_local PendingCounters pending{};
    static thread_local ProSpiPlayerVisibilityMode cached_mode{ProSpiPlayerVisibilityMode::OFF};
    static thread_local std::array<uintptr_t, 256> aggressive_validated_states{};
    static thread_local size_t aggressive_validated_state_next{};
    static thread_local std::array<RecentVisibleState, PROSPI_RECENT_PLAYER_HISTORY_COUNT>
        recent_visible_states{};

    const auto flush_pending_counters = [&]() {
        const auto flush = [](std::atomic<uint64_t>& target, uint64_t& value) {
            if (value != 0) {
                target.fetch_add(value, std::memory_order_relaxed);
                value = 0;
            }
        };

        flush(vr->m_prospi_player_visibility_call_count, pending.observed);
        flush(vr->m_prospi_player_visibility_forced_count, pending.forced);
        flush(vr->m_prospi_player_visibility_intentional_off_count, pending.intentional_off);
        flush(vr->m_prospi_player_visibility_rejected_count, pending.rejected);
        flush(vr->m_prospi_player_visibility_balanced_learned_count, pending.learned);
        flush(vr->m_prospi_player_visibility_balanced_evicted_count, pending.evicted);
        flush(vr->m_prospi_player_visibility_balanced_expired_count, pending.expired);
        flush(vr->m_prospi_player_visibility_balanced_skipped_count, pending.skipped);
    };

    if (cached_mode != mode) {
        flush_pending_counters();
        aggressive_validated_states.fill(0);
        aggressive_validated_state_next = 0;
        recent_visible_states = {};
        cached_mode = mode;
    }

    ++pending.observed;
    if (pending.observed >= 256) {
        flush_pending_counters();
    }

    const auto layout = vr->m_prospi_player_native_ready.load(std::memory_order_acquire) ? vr->m_prospi_player_layout : std::nullopt;
    const auto visible = static_cast<uint8_t>((layout && layout->r15 ? ctx.r15 : ctx.r12) & 0xff);
    if (visible > 1) {
        ++pending.rejected;
        return;
    }

    constexpr uintptr_t PLAYER_ENABLED_OFFSET = 0x6e0;
    const auto state_address = static_cast<uintptr_t>(ctx.rdi);
    if (state_address < 0x10000 || (state_address & (alignof(void*) - 1)) != 0) {
        ++pending.rejected;
        return;
    }

    const auto now_ms = vr->m_prospi_player_visibility_now_ms.load(std::memory_order_relaxed);
    const auto generation =
        vr->m_prospi_player_visibility_balanced_generation.load(std::memory_order_acquire);

    if (layout) {
        if (visible && mode == ProSpiPlayerVisibilityMode::AGGRESSIVE) { return; }
        using namespace uevr::prospi::players;
        static thread_local Cache cache;
        static thread_local const VR* owner{};
        static thread_local uint64_t scope{};
        const auto current_scope = vr->m_prospi_player_scope.load(std::memory_order_acquire);
        if (owner != vr || scope != current_scope) {
            cache.clear(); owner = vr; scope = current_scope;
        }
        const auto time_ms = mode == ProSpiPlayerVisibilityMode::AGGRESSIVE ? now_ms : steady_clock_ms();
        const auto state = read_state(read_prospi_player_bytes, *layout, state_address);
        if (!state) { ++pending.rejected; return; }
        const auto& id = state->identity;
        const auto enabled = state->enabled;
        std::optional<bool> in_view;
        if (!visible && enabled == 1 && mode == ProSpiPlayerVisibilityMode::BALANCED) {
            std::array<float, 6> bounds{};
            Matrix matrix{}, after{};
            if (!id.valid() || !read_prospi_player_bytes(state_address+layout->bounds, bounds.data(), sizeof(bounds)) ||
                !read_prospi_player_bytes(id.transform+0x110, matrix.data(), sizeof(matrix))) {
                ++pending.rejected; return;
            }
            const auto sphere = player_bounds(bounds, matrix);
            if (!sphere || !read_prospi_player_bytes(id.transform+0x110, after.data(), sizeof(after)) || matrix != after) {
                ++pending.rejected; return;
            }
            std::array<View, 2> views{};
            {
                std::unique_lock lock{vr->m_prospi_player_views_mutex, std::try_to_lock};
                if (lock.owns_lock()) { views = vr->m_prospi_player_views; }
            }
            in_view = relevance(views, *sphere, time_ms, generation);
        }
        const auto decision = cache.consider(id, enabled, visible,
            mode == ProSpiPlayerVisibilityMode::AGGRESSIVE, in_view, time_ms, generation,
            vr->m_prospi_player_tick.load(std::memory_order_relaxed));
        if (decision == Decision::natural) { ++pending.learned; }
        else if (decision == Decision::intentional_off) {
            ++pending.intentional_off;
            if (!visible && mode == ProSpiPlayerVisibilityMode::BALANCED &&
                vr->m_matchday.preserve_plate.load(std::memory_order_relaxed) &&
                vr->preserve_prospi_plate_actor(*layout, *state, current_scope, generation, time_ms, ctx)) {
                ++pending.forced;
            }
        }
        else if (decision == Decision::rejected) { ++pending.rejected; }
        else if (decision == Decision::unchanged) { ++pending.skipped; }
        if ((pending.observed & 63) == 0) { vr->m_prospi_player_tracked.store(static_cast<uint32_t>(cache.count(time_ms))); }
        if (decision != Decision::restore) { return; }

        // No game call occurs between sampling and this identity recheck. The
        // hook owns no native objects and never retains permission to a page.
        const auto current = read_state(read_prospi_player_bytes, *layout, state_address);
        if (!current || *current != *state || current->enabled != 1 ||
            !vr->m_prospi_player_visibility_guard_enabled.load(std::memory_order_acquire) ||
            vr->m_prospi_player_scope.load(std::memory_order_acquire) != current_scope) {
            ++pending.rejected; return;
        }
        restore_visibility(ctx, layout->r15);
        ++pending.forced;
        auto last = vr->m_prospi_player_visibility_last_log_ms.load(std::memory_order_relaxed);
        if ((last == 0 || time_ms-last >= 5000) &&
            vr->m_prospi_player_visibility_last_log_ms.compare_exchange_strong(last, time_ms, std::memory_order_relaxed)) {
            flush_pending_counters();
            SPDLOG_INFO("[PROSPI_PLAYER_VISIBILITY] native_players mode={} tracked={} restored={} observed={} intentional_off={} rejected={} outside_or_unproven={} callback_thread={} engine_thread={}",
                mode == ProSpiPlayerVisibilityMode::BALANCED ? "balanced_hmd" : "heavy",
                cache.count(time_ms), vr->m_prospi_player_visibility_forced_count.load(),
                vr->m_prospi_player_visibility_call_count.load(), vr->m_prospi_player_visibility_intentional_off_count.load(),
                vr->m_prospi_player_visibility_rejected_count.load(), vr->m_prospi_player_visibility_balanced_skipped_count.load(),
                GetCurrentThreadId(), vr->m_prospi_player_thread.load());
        }
        return;
    }
    ProSpiBalancedPlayerVisibilitySlot* balanced_slot = nullptr;
    RecentVisibleState* recent_visible_state = nullptr;
    bool promote_to_balanced_slot = false;

    if (mode == ProSpiPlayerVisibilityMode::BALANCED) {
        static_assert(
            (PROSPI_RECENT_PLAYER_HISTORY_COUNT & (PROSPI_RECENT_PLAYER_HISTORY_COUNT - 1)) == 0,
            "Recent-player history must be a power of two");
        const auto history_index =
            ((state_address >> 4) ^ (state_address >> 17)) &
            (PROSPI_RECENT_PLAYER_HISTORY_COUNT - 1);
        recent_visible_state = &recent_visible_states[history_index];

        size_t empty_slot = PROSPI_BALANCED_PLAYER_SLOT_COUNT;
        size_t oldest_slot = 0;
        int64_t oldest_relevant_ms = (std::numeric_limits<int64_t>::max)();

        for (size_t i = 0; i < vr->m_prospi_balanced_player_visibility_slots.size(); ++i) {
            auto& slot = vr->m_prospi_balanced_player_visibility_slots[i];
            auto cached_state = slot.state_address.load(std::memory_order_acquire);
            const auto slot_generation = slot.generation.load(std::memory_order_relaxed);
            const auto relevant_ms = slot.last_relevant_ms.load(std::memory_order_relaxed);

            if (cached_state != 0 &&
                (slot_generation != generation ||
                 relevant_ms <= 0 ||
                 now_ms - relevant_ms > PROSPI_BALANCED_PLAYER_HOLD_MS))
            {
                auto expected_state = cached_state;
                if (slot.state_address.compare_exchange_strong(
                        expected_state,
                        0,
                        std::memory_order_acq_rel,
                        std::memory_order_relaxed))
                {
                    ++pending.expired;
                    cached_state = 0;
                } else {
                    cached_state = expected_state;
                }
            }

            if (cached_state == state_address) {
                balanced_slot = &slot;
            }

            if (cached_state == 0 && empty_slot == PROSPI_BALANCED_PLAYER_SLOT_COUNT) {
                empty_slot = i;
            }

            if (cached_state != 0 && relevant_ms < oldest_relevant_ms) {
                oldest_relevant_ms = relevant_ms;
                oldest_slot = i;
            }
        }

        if (visible != 0) {
            recent_visible_state->state_address = state_address;
            recent_visible_state->last_visible_ms = now_ms;
            recent_visible_state->generation = generation;

            if (balanced_slot != nullptr) {
                balanced_slot->generation.store(generation, std::memory_order_relaxed);
                balanced_slot->last_relevant_ms.store(now_ms, std::memory_order_relaxed);
            }

            return;
        }

        if (balanced_slot == nullptr) {
            const auto recent_age_ms =
                now_ms - recent_visible_state->last_visible_ms;
            const auto current_shot_candidate =
                recent_visible_state->generation == generation &&
                recent_age_ms <= PROSPI_RECENT_PLAYER_HISTORY_MS;
            const auto previous_shot_handoff =
                recent_visible_state->generation != 0 &&
                recent_visible_state->generation + 1 == generation &&
                recent_age_ms <= PROSPI_PREVIOUS_SHOT_HANDOFF_MS;
            const auto was_recently_visible =
                recent_visible_state->state_address == state_address &&
                recent_visible_state->last_visible_ms > 0 &&
                recent_age_ms >= 0 &&
                (current_shot_candidate || previous_shot_handoff);
            if (!was_recently_visible) {
                ++pending.skipped;
                return;
            }

            if (empty_slot != PROSPI_BALANCED_PLAYER_SLOT_COUNT) {
                balanced_slot = &vr->m_prospi_balanced_player_visibility_slots[empty_slot];
            } else {
                // Keep a stable four-player set instead of replacing one slot
                // for every visibility callback in crowded shots.
                if (oldest_relevant_ms > 0 &&
                    now_ms - oldest_relevant_ms < PROSPI_BALANCED_REPLACEMENT_GUARD_MS)
                {
                    ++pending.skipped;
                    return;
                }

                balanced_slot = &vr->m_prospi_balanced_player_visibility_slots[oldest_slot];
            }

            promote_to_balanced_slot = true;
        }
    } else if (visible != 0) {
        return;
    }

    if (mode == ProSpiPlayerVisibilityMode::AGGRESSIVE) {
        const auto validated = std::find(
            aggressive_validated_states.begin(),
            aggressive_validated_states.end(),
            state_address) != aggressive_validated_states.end();
        if (!validated) {
            if (IsBadReadPtr(
                    reinterpret_cast<const void*>(state_address + PLAYER_ENABLED_OFFSET),
                    sizeof(uint8_t)) != FALSE)
            {
                ++pending.rejected;
                return;
            }

            aggressive_validated_states[aggressive_validated_state_next] = state_address;
            aggressive_validated_state_next =
                (aggressive_validated_state_next + 1) % aggressive_validated_states.size();
        }
    }

    const auto player_enabled = *reinterpret_cast<const uint8_t*>(state_address + PLAYER_ENABLED_OFFSET);
    if (player_enabled > 1) {
        ++pending.rejected;
        return;
    }

    if (player_enabled == 0) {
        if (balanced_slot != nullptr && !promote_to_balanced_slot) {
            auto expected_state = state_address;
            balanced_slot->state_address.compare_exchange_strong(
                expected_state,
                0,
                std::memory_order_acq_rel,
                std::memory_order_relaxed);
        }

        if (recent_visible_state != nullptr &&
            recent_visible_state->state_address == state_address)
        {
            *recent_visible_state = {};
        }

        ++pending.intentional_off;
        return;
    }

    if (promote_to_balanced_slot) {
        const auto previous_state =
            balanced_slot->state_address.load(std::memory_order_acquire);
        if (previous_state != 0 && previous_state != state_address) {
            ++pending.evicted;
        }

        balanced_slot->state_address.store(0, std::memory_order_release);
        balanced_slot->generation.store(generation, std::memory_order_relaxed);
        balanced_slot->last_relevant_ms.store(now_ms, std::memory_order_relaxed);
        balanced_slot->state_address.store(state_address, std::memory_order_release);
        *recent_visible_state = {};
        ++pending.learned;
    } else if (balanced_slot != nullptr) {
        balanced_slot->last_relevant_ms.store(now_ms, std::memory_order_relaxed);
    }

    ctx.r12 = (ctx.r12 & ~uint64_t{0xff}) | uint64_t{1};
    ++pending.forced;

    auto last_ms = vr->m_prospi_player_visibility_last_log_ms.load(std::memory_order_relaxed);
    if ((last_ms == 0 || now_ms - last_ms >= 5000) &&
        vr->m_prospi_player_visibility_last_log_ms.compare_exchange_strong(
            last_ms,
            now_ms,
            std::memory_order_relaxed))
    {
        flush_pending_counters();
        SPDLOG_INFO(
            "[PROSPI_PLAYER_VISIBILITY] mode={} restored={} observed={} intentional_off={} rejected={} "
            "promoted={} evicted={} expired={} skipped={} state=0x{:x}",
            mode == ProSpiPlayerVisibilityMode::BALANCED ? "balanced" : "aggressive_heavy",
            vr->m_prospi_player_visibility_forced_count.load(std::memory_order_relaxed),
            vr->m_prospi_player_visibility_call_count.load(std::memory_order_relaxed),
            vr->m_prospi_player_visibility_intentional_off_count.load(std::memory_order_relaxed),
            vr->m_prospi_player_visibility_rejected_count.load(std::memory_order_relaxed),
            vr->m_prospi_player_visibility_balanced_learned_count.load(std::memory_order_relaxed),
            vr->m_prospi_player_visibility_balanced_evicted_count.load(std::memory_order_relaxed),
            vr->m_prospi_player_visibility_balanced_expired_count.load(std::memory_order_relaxed),
            vr->m_prospi_player_visibility_balanced_skipped_count.load(std::memory_order_relaxed),
            state_address);
    }
}

void VR::clear_prospi_balanced_player_visibility_cache() {
    for (auto& slot : m_prospi_balanced_player_visibility_slots) {
        slot.state_address.store(0, std::memory_order_release);
        slot.last_relevant_ms.store(0, std::memory_order_relaxed);
        slot.generation.store(0, std::memory_order_relaxed);
    }

    m_prospi_player_visibility_balanced_generation.fetch_add(1, std::memory_order_acq_rel);
}

void VR::update_prospi_player_visibility_guard(sdk::UGameEngine* engine) {
    ZoneScopedN("ProSpi/Player preservation");
    auto mode = ProSpiPlayerVisibilityMode::OFF;
    if (is_prospi_executable() && get_runtime()->loaded && is_hmd_active() && !m_disable_vr && !is_using_2d_screen()) {
        // Preserve the existing config key and behavior as the explicit heavy
        // fallback. It wins if both default-off controls are selected.
        if (m_prospi_preserve_enabled_player_models->value()) {
            mode = ProSpiPlayerVisibilityMode::AGGRESSIVE;
        } else if (m_prospi_balanced_player_preservation->value()) {
            mode = ProSpiPlayerVisibilityMode::BALANCED;
        }
    }

    if (mode != ProSpiPlayerVisibilityMode::OFF) {
        struct WorldFields {
            const VR* owner{};
            sdk::object_liveness::Identity engine_class{}, viewport_class{};
            uint32_t viewport_offset{}, world_offset{};
            int64_t retry_ms{};
        };
        static thread_local WorldFields fields;
        if (fields.owner != this) { fields = {}; fields.owner = this; }
        const auto now = steady_clock_ms();
        // Cache positive field offsets by live class identity. The general
        // GetWorld helper also probes an absent UE5.8-only field on UE4.27,
        // which would otherwise cause a negative property walk every tick.
        const auto object_field = [](sdk::UClass* cls, const wchar_t* name) -> uint32_t {
            const auto prop = cls ? cls->find_property(name) : nullptr;
            if (!prop || !prop->get_class() || prop->get_class()->get_name().to_string() != L"ObjectProperty") { return 0; }
            const auto offset = prop->get_offset();
            const auto size = cls->get_properties_size();
            return offset >= 0x28 && !(offset & 7) && size > 0 && size <= 0x10000 && offset <= size-8
                ? static_cast<uint32_t>(offset) : 0;
        };
        const auto engine_id = engine ? sdk::observe_uobject(engine) : std::nullopt;
        const auto engine_class = engine_id ? sdk::observe_uobject(engine->get_class()) : std::nullopt;
        sdk::UObject* viewport{};
        if (engine_class) {
            const auto changed = !sdk::object_liveness::matches(fields.engine_class, engine_class->identity);
            if (changed || (!fields.viewport_offset && now >= fields.retry_ms)) {
                fields.engine_class = engine_class->identity;
                fields.viewport_offset = object_field(engine->get_class(), L"GameViewport");
                fields.retry_ms = now+2000;
                if (changed) { fields.viewport_class = {}; fields.world_offset = 0; }
            }
            if (fields.viewport_offset) {
                if (!read_prospi_player_bytes(reinterpret_cast<uintptr_t>(engine)+fields.viewport_offset, &viewport, sizeof(viewport))) { viewport = nullptr; }
            }
        }
        const auto viewport_id = sdk::observe_uobject(viewport);
        const auto viewport_class = viewport_id ? sdk::observe_uobject(viewport->get_class()) : std::nullopt;
        sdk::UObject* world_ptr{};
        if (viewport_class) {
            if (!sdk::object_liveness::matches(fields.viewport_class, viewport_class->identity) || (!fields.world_offset && now >= fields.retry_ms)) {
                fields.viewport_class = viewport_class->identity;
                fields.world_offset = object_field(viewport->get_class(), L"World");
                fields.retry_ms = now+2000;
            }
            if (fields.world_offset) {
                if (!read_prospi_player_bytes(reinterpret_cast<uintptr_t>(viewport)+fields.world_offset, &world_ptr, sizeof(world_ptr))) { world_ptr = nullptr; }
            }
        }
        const auto world = sdk::observe_uobject(world_ptr);
        if (!world || !sdk::is_current_object(world->identity)) {
            mode = ProSpiPlayerVisibilityMode::OFF;
        } else if (world->identity.object != m_prospi_player_world || world->identity.index != m_prospi_player_world_index ||
                   world->identity.serial != m_prospi_player_world_serial) {
            m_prospi_player_visibility_guard_enabled.store(false, std::memory_order_release);
            m_prospi_player_world = world->identity.object;
            m_prospi_player_world_index = world->identity.index;
            m_prospi_player_world_serial = world->identity.serial;
            m_prospi_player_scope.fetch_add(1, std::memory_order_acq_rel);
            clear_prospi_balanced_player_visibility_cache();
        }
    }

    const auto mode_value = static_cast<uint8_t>(mode);
    const auto previous_mode = static_cast<ProSpiPlayerVisibilityMode>(
        m_prospi_player_visibility_mode.exchange(mode_value, std::memory_order_acq_rel));
    const auto enabled = mode != ProSpiPlayerVisibilityMode::OFF;
    m_prospi_player_thread.store(enabled ? GetCurrentThreadId() : 0, std::memory_order_relaxed);
    m_prospi_player_visibility_guard_enabled.store(enabled, std::memory_order_release);

    if (enabled) {
        m_prospi_player_tick.fetch_add(1, std::memory_order_relaxed);
        m_prospi_player_visibility_now_ms.store(steady_clock_ms(), std::memory_order_relaxed);
    }

    if (previous_mode != mode) {
        m_prospi_player_scope.fetch_add(1, std::memory_order_acq_rel);
        m_prospi_player_tracked.store(0);
        if (previous_mode == ProSpiPlayerVisibilityMode::BALANCED ||
            mode == ProSpiPlayerVisibilityMode::BALANCED)
        {
            clear_prospi_balanced_player_visibility_cache();
        }

        m_prospi_player_visibility_last_cut_generation =
            m_prospi_cut_cadence_guard_generation.load(std::memory_order_relaxed);
        m_prospi_player_visibility_last_camera_sample =
            mode == ProSpiPlayerVisibilityMode::BALANCED ?
                get_last_detected_prospi_camera_sample() :
                ProSpiFieldMapSample{};
        m_prospi_player_visibility_last_cache_reset_ms = 0;
        m_prospi_player_visibility_last_log_ms.store(0, std::memory_order_relaxed);
        SPDLOG_INFO(
            "[PROSPI_PLAYER_VISIBILITY] mode={} balanced_slots={} recent_history={} recent_ms={} "
            "handoff_ms={} idle_ms={} cut_debounce_ms={}",
            mode == ProSpiPlayerVisibilityMode::BALANCED ? "balanced" :
            mode == ProSpiPlayerVisibilityMode::AGGRESSIVE ? "aggressive_heavy" :
            "off",
            PROSPI_BALANCED_PLAYER_SLOT_COUNT,
            PROSPI_RECENT_PLAYER_HISTORY_COUNT,
            PROSPI_RECENT_PLAYER_HISTORY_MS,
            PROSPI_PREVIOUS_SHOT_HANDOFF_MS,
            PROSPI_BALANCED_PLAYER_HOLD_MS,
            PROSPI_BALANCED_CAMERA_RESET_DEBOUNCE_MS);
    }

    if (mode == ProSpiPlayerVisibilityMode::BALANCED) {
        bool camera_cut = false;
        const auto cut_generation =
            m_prospi_cut_cadence_guard_generation.load(std::memory_order_relaxed);
        if (cut_generation != m_prospi_player_visibility_last_cut_generation) {
            camera_cut = true;
            m_prospi_player_visibility_last_cut_generation = cut_generation;
        }

        const auto camera_sample = get_last_detected_prospi_camera_sample();
        if (camera_sample.valid) {
            if (m_prospi_player_visibility_last_camera_sample.valid &&
                camera_sample.timestamp_ms != m_prospi_player_visibility_last_camera_sample.timestamp_ms)
            {
                const auto& previous = m_prospi_player_visibility_last_camera_sample;
                const auto location_delta = glm::distance(camera_sample.location, previous.location);
                const auto pitch_delta = normalize_angle_delta(camera_sample.rotation.x, previous.rotation.x);
                const auto yaw_delta = normalize_angle_delta(camera_sample.rotation.y, previous.rotation.y);
                const auto roll_delta = normalize_angle_delta(camera_sample.rotation.z, previous.rotation.z);
                const auto rotation_delta =
                    (std::max)(pitch_delta, (std::max)(yaw_delta, roll_delta));
                const auto fov_delta = std::abs(camera_sample.raw_fov - previous.raw_fov);

                camera_cut =
                    camera_cut ||
                    location_delta >= std::clamp(
                        m_match_game_fov_camera_cut_stabilizer_location_delta->value(),
                        25.0f,
                        10000.0f) ||
                    rotation_delta >= std::clamp(
                        m_match_game_fov_camera_cut_stabilizer_rotation_delta->value(),
                        1.0f,
                        90.0f) ||
                    fov_delta >= std::clamp(
                        m_match_game_fov_camera_cut_stabilizer_fov_delta->value(),
                        1.0f,
                        45.0f);
            }

            m_prospi_player_visibility_last_camera_sample = camera_sample;
        }

        if (camera_cut) {
            const auto now_ms =
                m_prospi_player_visibility_now_ms.load(std::memory_order_relaxed);
            const auto since_last_reset_ms =
                now_ms - m_prospi_player_visibility_last_cache_reset_ms;
            const auto duplicate_cut =
                m_prospi_player_visibility_last_cache_reset_ms > 0 &&
                since_last_reset_ms >= 0 &&
                since_last_reset_ms < PROSPI_BALANCED_CAMERA_RESET_DEBOUNCE_MS;

            if (!duplicate_cut) {
                clear_prospi_balanced_player_visibility_cache();
                m_prospi_player_visibility_last_cache_reset_ms = now_ms;
                const auto resets =
                    m_prospi_player_visibility_camera_reset_count.fetch_add(1, std::memory_order_relaxed) + 1;
                if (!m_prospi_player_native_ready.load(std::memory_order_acquire) || resets == 1 || resets % 25 == 0) {
                    SPDLOG_INFO("[PROSPI_PLAYER_VISIBILITY] balanced view generation reset for camera cut (count={})", resets);
                }
            } else {
                const auto debounced =
                    m_prospi_player_visibility_debounced_reset_count.fetch_add(
                        1,
                        std::memory_order_relaxed) + 1;
                if (debounced == 1 || (debounced % 25) == 0) {
                    SPDLOG_INFO(
                        "[PROSPI_PLAYER_VISIBILITY] ignored duplicate camera-cut reset "
                        "(age_ms={} count={})",
                        since_last_reset_ms,
                        debounced);
                }
            }
        }
    }

    if (enabled) {
        attempt_hook_prospi_player_visibility();
    }
}

void VR::attempt_hook_prospi_frame_pace() {
    if (m_prospi_frame_pace_hook_attempted || !is_prospi_executable()) {
        return;
    }

    m_prospi_frame_pace_hook_attempted = true;

    // r.SetFramePace parses its requested rate into RBX immediately before
    // validating that it is zero or a divisor of 60.
    constexpr const char* FRAME_PACE_PARSE_PATTERN =
        "65 48 8B 04 25 58 00 00 00 8B 0D ? ? ? ? BA 08 01 00 00 "
        "F2 48 0F 2C D8 48 8B 0C C8 8B 04 0A 39 05 ? ? ? ? "
        "0F 8F ? ? ? ? 85 DB";
    constexpr uintptr_t HOOK_OFFSET = 0x19;
    constexpr std::array<uint8_t, 7> EXPECTED_HOOK_BYTES{0x48, 0x8B, 0x0C, 0xC8, 0x8B, 0x04, 0x0A};

    const auto module = utility::get_executable();
    const auto module_size = utility::get_module_size(module);
    const auto sequence = utility::scan(module, FRAME_PACE_PARSE_PATTERN);
    if (!module_size || !sequence) {
        m_prospi_frame_pace_hook_status.store(-1, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_FRAME_PACE] Failed to find the guarded r.SetFramePace parse sequence");
        return;
    }

    const auto module_base = reinterpret_cast<uintptr_t>(module);
    const auto module_end = module_base + *module_size;
    if (*sequence < module_base || *sequence + HOOK_OFFSET + EXPECTED_HOOK_BYTES.size() > module_end) {
        m_prospi_frame_pace_hook_status.store(-3, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_FRAME_PACE] Rejected out-of-range r.SetFramePace signature at 0x{:x}", *sequence);
        return;
    }

    const auto second_start = *sequence + 1;
    if (second_start < module_end) {
        const auto second = utility::scan(second_start, module_end - second_start, FRAME_PACE_PARSE_PATTERN);
        if (second) {
            m_prospi_frame_pace_hook_status.store(-2, std::memory_order_relaxed);
            SPDLOG_WARN(
                "[PROSPI_FRAME_PACE] Refusing ambiguous r.SetFramePace signature matches at 0x{:x} and 0x{:x}",
                *sequence,
                *second);
            return;
        }
    }

    const auto hook_address = *sequence + HOOK_OFFSET;
    const auto* hook_bytes = reinterpret_cast<const uint8_t*>(hook_address);
    if (!std::equal(EXPECTED_HOOK_BYTES.begin(), EXPECTED_HOOK_BYTES.end(), hook_bytes)) {
        m_prospi_frame_pace_hook_status.store(-3, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_FRAME_PACE] Rejected unexpected instruction bytes at 0x{:x}", hook_address);
        return;
    }

    auto hook = safetyhook::create_mid((void*)hook_address, &VR::prospi_frame_pace_hook);
    if (!hook) {
        m_prospi_frame_pace_hook_status.store(-4, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_FRAME_PACE] Failed to install guarded hook at 0x{:x}", hook_address);
        return;
    }

    m_prospi_frame_pace_hook = std::move(hook);
    m_prospi_frame_pace_hook_address.store(hook_address, std::memory_order_relaxed);
    m_prospi_frame_pace_hook_status.store(1, std::memory_order_relaxed);
    SPDLOG_INFO(
        "[PROSPI_FRAME_PACE] Hooked r.SetFramePace parsed-rate handoff at 0x{:x} (RVA 0x{:x})",
        hook_address,
        hook_address - module_base);
}

void VR::prospi_frame_pace_hook(safetyhook::Context& ctx) {
    if (g_framework == nullptr || g_framework->vr() == nullptr) {
        return;
    }

    auto* vr = g_framework->vr().get();
    if (!vr->m_prospi_frame_pace_override_enabled.load(std::memory_order_relaxed)) {
        return;
    }

    const auto requested = static_cast<int64_t>(ctx.rbx);
    vr->m_prospi_frame_pace_last_native_request.store(requested, std::memory_order_relaxed);
    if (requested != 0) {
        ctx.rbx = 0;
        vr->m_prospi_frame_pace_native_override_count.fetch_add(1, std::memory_order_relaxed);
    }
}

void VR::attempt_hook_prospi_frame_end_vsync() {
    if (m_prospi_frame_end_vsync_hook_attempted || !is_prospi_executable()) {
        return;
    }

    m_prospi_frame_end_vsync_hook_attempted = true;

    // FRenderCommandFence::BeginFence queries r.VSync immediately before
    // selecting its RHI/GPU sync path. ProSpi restores the cvar after our
    // normal console update, so bypass this one decision without changing the
    // user's persistent game setting.
    constexpr const char* FRAME_END_VSYNC_PATTERN =
        "48 8B 0D ? ? ? ? 48 8B 01 FF 90 90 00 00 00 "
        "85 C0 0F 84 ? ? ? ? 4C 89 BC 24 80 00 00 00 "
        "E8 ? ? ? ? 84 C0 74 ?";
    constexpr uintptr_t HOOK_OFFSET = 0x10;
    constexpr std::array<uint8_t, 4> EXPECTED_HOOK_BYTES{0x85, 0xC0, 0x0F, 0x84};

    const auto module = utility::get_executable();
    const auto module_size = utility::get_module_size(module);
    const auto sequence = utility::scan(module, FRAME_END_VSYNC_PATTERN);
    if (!module_size || !sequence) {
        m_prospi_frame_end_vsync_hook_status.store(-1, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_FRAME_PACE] Failed to find the guarded frame-end VSync fence sequence");
        return;
    }

    const auto module_base = reinterpret_cast<uintptr_t>(module);
    const auto module_end = module_base + *module_size;
    if (*sequence < module_base || *sequence + HOOK_OFFSET + EXPECTED_HOOK_BYTES.size() > module_end) {
        m_prospi_frame_end_vsync_hook_status.store(-3, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_FRAME_PACE] Rejected out-of-range frame-end VSync sequence at 0x{:x}", *sequence);
        return;
    }

    const auto second_start = *sequence + 1;
    if (second_start < module_end) {
        const auto second = utility::scan(second_start, module_end - second_start, FRAME_END_VSYNC_PATTERN);
        if (second) {
            m_prospi_frame_end_vsync_hook_status.store(-2, std::memory_order_relaxed);
            SPDLOG_WARN(
                "[PROSPI_FRAME_PACE] Refusing ambiguous frame-end VSync signatures at 0x{:x} and 0x{:x}",
                *sequence,
                *second);
            return;
        }
    }

    const auto hook_address = *sequence + HOOK_OFFSET;
    const auto* hook_bytes = reinterpret_cast<const uint8_t*>(hook_address);
    if (!std::equal(EXPECTED_HOOK_BYTES.begin(), EXPECTED_HOOK_BYTES.end(), hook_bytes)) {
        m_prospi_frame_end_vsync_hook_status.store(-3, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_FRAME_PACE] Rejected unexpected frame-end VSync bytes at 0x{:x}", hook_address);
        return;
    }

    auto hook = safetyhook::create_mid((void*)hook_address, &VR::prospi_frame_end_vsync_hook);
    if (!hook) {
        m_prospi_frame_end_vsync_hook_status.store(-4, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_FRAME_PACE] Failed to install frame-end VSync hook at 0x{:x}", hook_address);
        return;
    }

    m_prospi_frame_end_vsync_hook = std::move(hook);
    m_prospi_frame_end_vsync_hook_address.store(hook_address, std::memory_order_relaxed);
    m_prospi_frame_end_vsync_hook_status.store(1, std::memory_order_relaxed);
    SPDLOG_INFO(
        "[PROSPI_FRAME_PACE] Hooked frame-end VSync fence decision at 0x{:x} (RVA 0x{:x})",
        hook_address,
        hook_address - module_base);
}

void VR::prospi_frame_end_vsync_hook(safetyhook::Context& ctx) {
    if (g_framework == nullptr || g_framework->vr() == nullptr) {
        return;
    }

    auto* vr = g_framework->vr().get();
    if (!vr->m_prospi_frame_pace_override_enabled.load(std::memory_order_relaxed)) {
        return;
    }

    const auto native_vsync = static_cast<int32_t>(ctx.rax);
    vr->m_prospi_frame_end_vsync_last_native.store(native_vsync, std::memory_order_relaxed);
    vr->m_prospi_frame_end_vsync_observed_count.fetch_add(1, std::memory_order_relaxed);

    if (native_vsync == 0) {
        return;
    }

    ctx.rax = 0;
    vr->m_prospi_frame_end_vsync_bypass_count.fetch_add(1, std::memory_order_relaxed);
}

void VR::attempt_hook_prospi_max_tick_rate() {
    if (m_prospi_max_tick_rate_hook_attempted || !is_prospi_executable()) {
        return;
    }

    m_prospi_max_tick_rate_hook_attempted = true;

    // UGameEngine::GetMaxTickRate falls back to its network-derived rate only
    // when UEngine::GetMaxTickRate returns zero. Observe the final XMM0 value
    // at the common epilogue and make zero mean uncapped while this ProSpi-only
    // option is enabled.
    constexpr const char* MAX_TICK_RATE_PATTERN =
        "E8 ? ? ? ? 44 0F 28 44 24 20 48 8B 7C 24 50 "
        "48 8B 74 24 68 0F 2E C7 0F 28 7C 24 30 75 03 "
        "0F 28 C6 0F 28 74 24 40 48 83 C4 58 C3";
    constexpr uintptr_t HOOK_OFFSET = 0x22;
    constexpr std::array<uint8_t, 5> EXPECTED_HOOK_BYTES{0x0F, 0x28, 0x74, 0x24, 0x40};

    const auto module = utility::get_executable();
    const auto module_size = utility::get_module_size(module);
    const auto sequence = utility::scan(module, MAX_TICK_RATE_PATTERN);
    if (!module_size || !sequence) {
        m_prospi_max_tick_rate_hook_status.store(-1, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_FRAME_PACE] Failed to find the guarded UGameEngine::GetMaxTickRate epilogue");
        return;
    }

    const auto module_base = reinterpret_cast<uintptr_t>(module);
    const auto module_end = module_base + *module_size;
    if (*sequence < module_base || *sequence + HOOK_OFFSET + EXPECTED_HOOK_BYTES.size() > module_end) {
        m_prospi_max_tick_rate_hook_status.store(-3, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_FRAME_PACE] Rejected out-of-range GetMaxTickRate signature at 0x{:x}", *sequence);
        return;
    }

    const auto second_start = *sequence + 1;
    if (second_start < module_end) {
        const auto second = utility::scan(second_start, module_end - second_start, MAX_TICK_RATE_PATTERN);
        if (second) {
            m_prospi_max_tick_rate_hook_status.store(-2, std::memory_order_relaxed);
            SPDLOG_WARN(
                "[PROSPI_FRAME_PACE] Refusing ambiguous GetMaxTickRate signatures at 0x{:x} and 0x{:x}",
                *sequence,
                *second);
            return;
        }
    }

    const auto hook_address = *sequence + HOOK_OFFSET;
    const auto* hook_bytes = reinterpret_cast<const uint8_t*>(hook_address);
    if (!std::equal(EXPECTED_HOOK_BYTES.begin(), EXPECTED_HOOK_BYTES.end(), hook_bytes)) {
        m_prospi_max_tick_rate_hook_status.store(-3, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_FRAME_PACE] Rejected unexpected GetMaxTickRate bytes at 0x{:x}", hook_address);
        return;
    }

    auto hook = safetyhook::create_mid((void*)hook_address, &VR::prospi_max_tick_rate_hook);
    if (!hook) {
        m_prospi_max_tick_rate_hook_status.store(-4, std::memory_order_relaxed);
        SPDLOG_WARN("[PROSPI_FRAME_PACE] Failed to install GetMaxTickRate hook at 0x{:x}", hook_address);
        return;
    }

    m_prospi_max_tick_rate_hook = std::move(hook);
    m_prospi_max_tick_rate_hook_address.store(hook_address, std::memory_order_relaxed);
    m_prospi_max_tick_rate_hook_status.store(1, std::memory_order_relaxed);
    SPDLOG_INFO(
        "[PROSPI_FRAME_PACE] Hooked UGameEngine::GetMaxTickRate result at 0x{:x} (RVA 0x{:x})",
        hook_address,
        hook_address - module_base);
}

void VR::prospi_max_tick_rate_hook(safetyhook::Context& ctx) {
    if (g_framework == nullptr || g_framework->vr() == nullptr) {
        return;
    }

    auto* vr = g_framework->vr().get();
    if (!vr->m_prospi_frame_pace_override_enabled.load(std::memory_order_relaxed)) {
        return;
    }

    const auto native_tick_rate = ctx.xmm0.f32[0];
    vr->m_prospi_max_tick_rate_last_native.store(native_tick_rate, std::memory_order_relaxed);
    vr->m_prospi_max_tick_rate_observed_count.fetch_add(1, std::memory_order_relaxed);

    if (!std::isfinite(native_tick_rate) ||
        native_tick_rate <= 0.0f)
    {
        return;
    }

    ctx.xmm0.f32[0] = 0.0f;
    vr->m_prospi_max_tick_rate_override_count.fetch_add(1, std::memory_order_relaxed);
}

void VR::restore_prospi_frame_pace_override() {
    m_prospi_frame_pace_override_enabled.store(false, std::memory_order_relaxed);
    m_prospi_frame_pace_active.store(false, std::memory_order_relaxed);

    const auto clear_cached_state = [&]() {
        m_prospi_frame_pace_baselines_valid = false;
        m_prospi_frame_pace_engine = nullptr;
        m_prospi_frame_pace_engine_index = -1;
        m_prospi_frame_pace_engine_serial = 0;
        m_prospi_use_fixed_frame_rate_baseline = false;
        m_prospi_fixed_frame_rate_baseline = 0.0f;
        m_prospi_set_frame_pace_command = nullptr;
        m_prospi_sync_interval_cvar = nullptr;
        m_prospi_vsync_cvar = nullptr;
        m_prospi_max_fps_cvar = nullptr;
        m_prospi_frame_pace_next_check = {};
    };

    if (!m_prospi_frame_pace_baselines_valid) {
        m_prospi_frame_pace_next_check = {};
        return;
    }

    if (!is_live_uobject_identity(
            (sdk::UObject*)m_prospi_frame_pace_engine,
            m_prospi_frame_pace_engine_index,
            m_prospi_frame_pace_engine_serial))
    {
        SPDLOG_WARN(
            "[PROSPI_FRAME_PACE] Original GameEngine identity is stale; discarding cached baselines without writing");
        clear_cached_state();
        return;
    }

    const auto console_manager = sdk::FConsoleManager::get();
    if (console_manager == nullptr) {
        SPDLOG_WARN(
            "[PROSPI_FRAME_PACE] Console manager is unavailable during restore; discarding cached baselines without writing");
        clear_cached_state();
        return;
    }

    const auto current_command_object = console_manager->find(L"r.SetFramePace");
    const auto current_sync_object = console_manager->find(L"rhi.SyncInterval");
    const auto current_vsync_object = console_manager->find(L"r.VSync");
    const auto current_max_fps_object = console_manager->find(L"t.MaxFPS");
    const auto controls_still_match =
        current_command_object != nullptr &&
        current_command_object->AsCommand() == m_prospi_set_frame_pace_command &&
        current_sync_object != nullptr &&
        current_sync_object->AsCommand() == nullptr &&
        (sdk::IConsoleVariable*)current_sync_object == m_prospi_sync_interval_cvar &&
        current_vsync_object != nullptr &&
        current_vsync_object->AsCommand() == nullptr &&
        (sdk::IConsoleVariable*)current_vsync_object == m_prospi_vsync_cvar &&
        current_max_fps_object != nullptr &&
        current_max_fps_object->AsCommand() == nullptr &&
        (sdk::IConsoleVariable*)current_max_fps_object == m_prospi_max_fps_cvar;

    if (!controls_still_match) {
        SPDLOG_WARN(
            "[PROSPI_FRAME_PACE] Console control identities changed; discarding cached baselines without writing");
        clear_cached_state();
        return;
    }

    bool fixed_frame_rate_restored = false;
    const auto use_fixed_before =
        read_object_bool_property((sdk::UObject*)m_prospi_frame_pace_engine, L"bUseFixedFrameRate");
    const auto fixed_rate =
        read_object_float_property((sdk::UObject*)m_prospi_frame_pace_engine, L"FixedFrameRate");

    if (use_fixed_before && fixed_rate) {
        fixed_frame_rate_restored =
            *use_fixed_before == m_prospi_use_fixed_frame_rate_baseline ||
            write_object_bool_property(
                (sdk::UObject*)m_prospi_frame_pace_engine,
                L"bUseFixedFrameRate",
                m_prospi_use_fixed_frame_rate_baseline);

        const auto use_fixed_after =
            read_object_bool_property((sdk::UObject*)m_prospi_frame_pace_engine, L"bUseFixedFrameRate");
        fixed_frame_rate_restored =
            fixed_frame_rate_restored &&
            use_fixed_after &&
            *use_fixed_after == m_prospi_use_fixed_frame_rate_baseline;

        m_prospi_frame_pace_current_use_fixed_frame_rate.store(
            use_fixed_after ? (int32_t)*use_fixed_after : -1,
            std::memory_order_relaxed);
        m_prospi_frame_pace_current_fixed_frame_rate.store(*fixed_rate, std::memory_order_relaxed);
    }

    if (!fixed_frame_rate_restored) {
        SPDLOG_WARN(
            "[PROSPI_FRAME_PACE] Could not restore bUseFixedFrameRate={} on the original live GameEngine; "
            "no stale object was written",
            m_prospi_use_fixed_frame_rate_baseline);
    }

    auto sync_before = m_prospi_sync_interval_cvar->GetInt();
    const auto vsync_before = m_prospi_vsync_cvar->GetInt();
    const auto max_fps_before = m_prospi_max_fps_cvar->GetFloat();
    bool sync_restored = sync_before != 0;
    bool vsync_restored = vsync_before != 0;
    bool max_fps_restored = std::abs(max_fps_before - 500.0f) > 0.01f;

    if (sync_before == 0) {
        bool command_restored = false;
        if (m_prospi_set_frame_pace_command != nullptr &&
            m_prospi_sync_interval_baseline >= 0 &&
            (m_prospi_sync_interval_baseline == 0 ||
                (m_prospi_sync_interval_baseline > 0 && 60 % m_prospi_sync_interval_baseline == 0)))
        {
            const auto baseline_rate = m_prospi_sync_interval_baseline == 0
                ? 0
                : 60 / m_prospi_sync_interval_baseline;
            command_restored = m_prospi_set_frame_pace_command->Execute(std::to_wstring(baseline_rate));
        }

        sync_before = m_prospi_sync_interval_cvar->GetInt();
        if (sync_before != m_prospi_sync_interval_baseline) {
            command_restored =
                m_prospi_sync_interval_cvar->Set(std::to_wstring(m_prospi_sync_interval_baseline).c_str()) &&
                m_prospi_sync_interval_cvar->GetInt() == m_prospi_sync_interval_baseline;
        }

        sync_restored = command_restored || m_prospi_sync_interval_cvar->GetInt() == m_prospi_sync_interval_baseline;
    }

    if (vsync_before == 0) {
        vsync_restored =
            m_prospi_vsync_cvar->Set(std::to_wstring(m_prospi_vsync_baseline).c_str()) &&
            m_prospi_vsync_cvar->GetInt() == m_prospi_vsync_baseline;
    }

    if (std::abs(max_fps_before - 500.0f) <= 0.01f) {
        max_fps_restored =
            m_prospi_max_fps_cvar->Set(std::to_wstring(m_prospi_max_fps_baseline).c_str()) &&
            std::abs(m_prospi_max_fps_cvar->GetFloat() - m_prospi_max_fps_baseline) <= 0.01f;
    }

    m_prospi_frame_pace_current_sync_interval.store(m_prospi_sync_interval_cvar->GetInt(), std::memory_order_relaxed);
    m_prospi_frame_pace_current_vsync.store(m_prospi_vsync_cvar->GetInt(), std::memory_order_relaxed);
    m_prospi_frame_pace_current_max_fps.store(m_prospi_max_fps_cvar->GetFloat(), std::memory_order_relaxed);

    if (!fixed_frame_rate_restored || !sync_restored || !vsync_restored || !max_fps_restored) {
        SPDLOG_WARN(
            "[PROSPI_FRAME_PACE] Restore incomplete: sync={} vsync={} max_fps={} baselines={}/{}/{:.2f}",
            sync_restored,
            vsync_restored,
            max_fps_restored,
            m_prospi_sync_interval_baseline,
            m_prospi_vsync_baseline,
            m_prospi_max_fps_baseline);
        m_prospi_frame_pace_next_check = {};
        return;
    }

    SPDLOG_INFO(
        "[PROSPI_FRAME_PACE] Restored baselines fixed={} ({:.2f} FPS) sync_interval={} vsync={} max_fps={:.2f}",
        fixed_frame_rate_restored,
        m_prospi_fixed_frame_rate_baseline,
        m_prospi_sync_interval_baseline,
        m_prospi_vsync_baseline,
        m_prospi_max_fps_baseline);

    clear_cached_state();
}

void VR::update_prospi_frame_pace_override(sdk::UGameEngine* engine) {
    if (!is_prospi_executable()) {
        return;
    }

    const auto requested = m_prospi_remove_frame_pace->value();
    if (!requested) {
        if (m_prospi_frame_pace_baselines_valid ||
            m_prospi_frame_pace_override_enabled.load(std::memory_order_relaxed) ||
            m_prospi_frame_pace_active.load(std::memory_order_relaxed))
        {
            restore_prospi_frame_pace_override();
        }
        return;
    }

    if (m_prospi_frame_pace_baselines_valid &&
        (engine != m_prospi_frame_pace_engine ||
            !is_live_uobject_identity(
                (sdk::UObject*)m_prospi_frame_pace_engine,
                m_prospi_frame_pace_engine_index,
                m_prospi_frame_pace_engine_serial)))
    {
        SPDLOG_WARN("[PROSPI_FRAME_PACE] GameEngine identity changed; restoring and relearning guarded baselines");
        restore_prospi_frame_pace_override();
    }

    attempt_hook_prospi_frame_pace();
    attempt_hook_prospi_frame_end_vsync();
    attempt_hook_prospi_max_tick_rate();
    if (m_prospi_frame_pace_hook_status.load(std::memory_order_relaxed) != 1 ||
        m_prospi_frame_end_vsync_hook_status.load(std::memory_order_relaxed) != 1 ||
        m_prospi_max_tick_rate_hook_status.load(std::memory_order_relaxed) != 1)
    {
        m_prospi_frame_pace_override_enabled.store(false, std::memory_order_relaxed);
        m_prospi_frame_pace_active.store(false, std::memory_order_relaxed);
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (m_prospi_frame_pace_next_check.time_since_epoch().count() != 0 &&
        now < m_prospi_frame_pace_next_check)
    {
        return;
    }
    m_prospi_frame_pace_next_check = now + std::chrono::seconds(1);

    const auto engine_identity = capture_live_uobject_identity((sdk::UObject*)engine);
    const auto use_fixed_before = read_object_bool_property((sdk::UObject*)engine, L"bUseFixedFrameRate");
    const auto fixed_rate_before = read_object_float_property((sdk::UObject*)engine, L"FixedFrameRate");
    if (!engine_identity ||
        !use_fixed_before ||
        !fixed_rate_before ||
        *fixed_rate_before < 15.0f ||
        *fixed_rate_before > 1000.0f)
    {
        m_prospi_frame_pace_override_enabled.store(false, std::memory_order_relaxed);
        m_prospi_frame_pace_active.store(false, std::memory_order_relaxed);
        m_prospi_frame_pace_current_use_fixed_frame_rate.store(-1, std::memory_order_relaxed);
        m_prospi_frame_pace_current_fixed_frame_rate.store(-1.0f, std::memory_order_relaxed);
        SPDLOG_WARNING_EVERY_N_SEC(
            5,
            "[PROSPI_FRAME_PACE] Missing or implausible GameEngine fixed-rate state; override remains fail-closed");
        return;
    }

    m_prospi_frame_pace_current_use_fixed_frame_rate.store(
        (int32_t)*use_fixed_before,
        std::memory_order_relaxed);
    m_prospi_frame_pace_current_fixed_frame_rate.store(*fixed_rate_before, std::memory_order_relaxed);

    const auto console_manager = sdk::FConsoleManager::get();
    if (console_manager == nullptr) {
        m_prospi_frame_pace_override_enabled.store(false, std::memory_order_relaxed);
        m_prospi_frame_pace_active.store(false, std::memory_order_relaxed);
        m_prospi_frame_pace_command_status.store(-1, std::memory_order_relaxed);
        return;
    }

    bool controls_changed = false;
    if (auto* object = console_manager->find(L"r.SetFramePace"); object != nullptr) {
        auto* current_command = object->AsCommand();
        controls_changed =
            m_prospi_frame_pace_baselines_valid &&
            m_prospi_set_frame_pace_command != nullptr &&
            current_command != m_prospi_set_frame_pace_command;
        if (!controls_changed) {
            m_prospi_set_frame_pace_command = current_command;
        }
    } else {
        m_prospi_set_frame_pace_command = nullptr;
    }
    m_prospi_frame_pace_command_status.store(
        m_prospi_set_frame_pace_command != nullptr ? 1 : -1,
        std::memory_order_relaxed);

    const auto resolve_variable = [&](sdk::IConsoleVariable*& destination, const wchar_t* name) {
        auto* object = console_manager->find(name);
        if (object == nullptr || object->AsCommand() != nullptr) {
            destination = nullptr;
            return false;
        }

        auto* current = (sdk::IConsoleVariable*)object;
        if (m_prospi_frame_pace_baselines_valid && destination != nullptr && current != destination) {
            controls_changed = true;
            return false;
        }

        destination = current;
        return true;
    };

    const auto have_sync = resolve_variable(m_prospi_sync_interval_cvar, L"rhi.SyncInterval");
    const auto have_vsync = resolve_variable(m_prospi_vsync_cvar, L"r.VSync");
    const auto have_max_fps = resolve_variable(m_prospi_max_fps_cvar, L"t.MaxFPS");
    if (controls_changed) {
        SPDLOG_WARN("[PROSPI_FRAME_PACE] Runtime controls changed; discarding stale baselines before relearning");
        restore_prospi_frame_pace_override();
        return;
    }

    if (m_prospi_set_frame_pace_command == nullptr || !have_sync || !have_vsync || !have_max_fps) {
        m_prospi_frame_pace_override_enabled.store(false, std::memory_order_relaxed);
        m_prospi_frame_pace_active.store(false, std::memory_order_relaxed);
        SPDLOG_WARNING_EVERY_N_SEC(
            5,
            "[PROSPI_FRAME_PACE] Missing runtime controls: command={} sync={} vsync={} max_fps={}; override remains fail-closed",
            m_prospi_set_frame_pace_command != nullptr,
            have_sync,
            have_vsync,
            have_max_fps);
        return;
    }

    const auto sync_before = m_prospi_sync_interval_cvar->GetInt();
    const auto vsync_before = m_prospi_vsync_cvar->GetInt();
    const auto max_fps_before = m_prospi_max_fps_cvar->GetFloat();
    m_prospi_frame_pace_current_sync_interval.store(sync_before, std::memory_order_relaxed);
    m_prospi_frame_pace_current_vsync.store(vsync_before, std::memory_order_relaxed);
    m_prospi_frame_pace_current_max_fps.store(max_fps_before, std::memory_order_relaxed);

    if (!m_prospi_frame_pace_baselines_valid) {
        if (sync_before < 0 || sync_before > 60 ||
            vsync_before < 0 || vsync_before > 4 ||
            !std::isfinite(max_fps_before) ||
            max_fps_before < 0.0f ||
            max_fps_before > 10000.0f)
        {
            m_prospi_frame_pace_active.store(false, std::memory_order_relaxed);
            m_prospi_frame_pace_override_enabled.store(false, std::memory_order_relaxed);
            SPDLOG_WARNING_EVERY_N_SEC(
                5,
                "[PROSPI_FRAME_PACE] Rejected implausible baselines sync={} vsync={} max_fps={}; override remains fail-closed",
                sync_before,
                vsync_before,
                max_fps_before);
            return;
        }

        m_prospi_sync_interval_baseline = sync_before;
        m_prospi_vsync_baseline = vsync_before;
        m_prospi_max_fps_baseline = max_fps_before;
        m_prospi_frame_pace_engine = engine;
        m_prospi_frame_pace_engine_index = engine_identity->first;
        m_prospi_frame_pace_engine_serial = engine_identity->second;
        m_prospi_use_fixed_frame_rate_baseline = *use_fixed_before;
        m_prospi_fixed_frame_rate_baseline = *fixed_rate_before;
        m_prospi_frame_pace_baselines_valid = true;
    }

    m_prospi_frame_pace_override_enabled.store(true, std::memory_order_relaxed);
    const auto was_active = m_prospi_frame_pace_active.load(std::memory_order_relaxed);
    const auto drifted =
        *use_fixed_before ||
        sync_before != 0 ||
        vsync_before != 0 ||
        std::abs(max_fps_before - 500.0f) > 0.01f;
    if (was_active && !drifted) {
        return;
    }

    bool fixed_rate_ok = true;
    if (*use_fixed_before) {
        fixed_rate_ok = write_object_bool_property((sdk::UObject*)engine, L"bUseFixedFrameRate", false);
    }

    const auto command_ok = m_prospi_set_frame_pace_command->Execute(L"0");
    m_prospi_frame_pace_command_count.fetch_add(1, std::memory_order_relaxed);
    if (!command_ok) {
        m_prospi_frame_pace_command_status.store(-2, std::memory_order_relaxed);
    } else {
        m_prospi_frame_pace_command_status.store(1, std::memory_order_relaxed);
    }

    bool vsync_ok = true;
    if (vsync_before != 0) {
        vsync_ok = m_prospi_vsync_cvar->Set(L"0");
    }

    bool max_fps_ok = true;
    if (std::abs(max_fps_before - 500.0f) > 0.01f) {
        max_fps_ok = m_prospi_max_fps_cvar->Set(L"500");
    }

    const auto sync_after = m_prospi_sync_interval_cvar->GetInt();
    const auto vsync_after = m_prospi_vsync_cvar->GetInt();
    const auto max_fps_after = m_prospi_max_fps_cvar->GetFloat();
    const auto use_fixed_after = read_object_bool_property((sdk::UObject*)engine, L"bUseFixedFrameRate");
    const auto fixed_rate_after = read_object_float_property((sdk::UObject*)engine, L"FixedFrameRate");
    const auto active =
        fixed_rate_ok &&
        use_fixed_after &&
        !*use_fixed_after &&
        fixed_rate_after &&
        *fixed_rate_after >= 15.0f &&
        *fixed_rate_after <= 1000.0f &&
        command_ok &&
        vsync_ok &&
        max_fps_ok &&
        sync_after == 0 &&
        vsync_after == 0 &&
        std::abs(max_fps_after - 500.0f) <= 0.01f;

    m_prospi_frame_pace_current_sync_interval.store(sync_after, std::memory_order_relaxed);
    m_prospi_frame_pace_current_vsync.store(vsync_after, std::memory_order_relaxed);
    m_prospi_frame_pace_current_max_fps.store(max_fps_after, std::memory_order_relaxed);
    m_prospi_frame_pace_current_use_fixed_frame_rate.store(
        use_fixed_after ? (int32_t)*use_fixed_after : -1,
        std::memory_order_relaxed);
    m_prospi_frame_pace_current_fixed_frame_rate.store(
        fixed_rate_after ? *fixed_rate_after : -1.0f,
        std::memory_order_relaxed);
    m_prospi_frame_pace_active.store(active, std::memory_order_relaxed);

    if (*use_fixed_before && use_fixed_after && !*use_fixed_after) {
        m_prospi_fixed_frame_rate_override_count.fetch_add(1, std::memory_order_relaxed);
    }

    if (!active) {
        m_prospi_frame_pace_override_enabled.store(false, std::memory_order_relaxed);
        restore_prospi_frame_pace_override();
        m_prospi_frame_pace_next_check = now + std::chrono::seconds(1);
    }

    if (was_active && drifted) {
        m_prospi_frame_pace_reassert_count.fetch_add(1, std::memory_order_relaxed);
    }

    SPDLOG_INFO(
        "[PROSPI_FRAME_PACE] apply={} reassert={} hook_status={}/{}/{} command={} sync={}->{} vsync={}->{} "
        "max_fps={:.2f}->{:.2f} fixed={}->{} ({:.2f} FPS) fixed_clears={} "
        "fence_native={} fence_bypasses={} max_tick={:.2f} tick_overrides={}",
        active,
        was_active && drifted,
        m_prospi_frame_pace_hook_status.load(std::memory_order_relaxed),
        m_prospi_frame_end_vsync_hook_status.load(std::memory_order_relaxed),
        m_prospi_max_tick_rate_hook_status.load(std::memory_order_relaxed),
        command_ok,
        sync_before,
        sync_after,
        vsync_before,
        vsync_after,
        max_fps_before,
        max_fps_after,
        *use_fixed_before,
        use_fixed_after.value_or(true),
        fixed_rate_after.value_or(-1.0f),
        m_prospi_fixed_frame_rate_override_count.load(std::memory_order_relaxed),
        m_prospi_frame_end_vsync_last_native.load(std::memory_order_relaxed),
        m_prospi_frame_end_vsync_bypass_count.load(std::memory_order_relaxed),
        m_prospi_max_tick_rate_last_native.load(std::memory_order_relaxed),
        m_prospi_max_tick_rate_override_count.load(std::memory_order_relaxed));
}

static bool supports_prospi_automatic_window(const VR& vr);

void VR::on_pre_engine_tick(sdk::UGameEngine* engine, float delta) {
    service_mono_transition_game_thread();
    ZoneScopedN(__FUNCTION__);
    flush_prospi_subject_observation();
    update_prospi_player_visibility_guard(engine);

    // Exact Native selection excludes optional Mono/DIBR modes on every branch.
    const auto letterbox_runtime = get_runtime();
    uevr::swgr_letterbox::update(m_compatibility_swgr_letterboxing->value(),
        letterbox_runtime && letterbox_runtime->loaded && is_hmd_active() && !m_disable_vr &&
        is_using_native_stereo() && !is_using_2d_screen() && !is_splitscreen_compatibility_enabled());

    const auto now = std::chrono::steady_clock::now();
    const auto previous_engine_tick = m_last_engine_tick.load(std::memory_order_relaxed);
    const bool hitch_diagnostics_enabled = m_enable_hitch_diagnostics->value();
    static uevr::prospi::TickTiming timing{};
    if (m_prospi_tick_timing->value() && is_prospi_executable()) {
        int mode = m_rendering_method->value();
        if (is_native_stereo_fix_enabled()) { mode = 100; }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        if (quad_attached() && m_quad_render_session && m_quad_render_session->active()) { mode = 101; }
#endif
        if (auto w = timing.sample(now,mode,delta)) {
            SPDLOG_INFO("[ProSpi][Tick] mode={} ticks={} elapsed={:.4f} engine={:.4f} rate={:.2f} ratio={:.4f}",
                w->mode,w->ticks,w->real,w->engine,w->ticks/w->real,w->engine/w->real);
        }
    } else if (timing.primed) { timing = {}; }

    m_cvar_manager->on_pre_engine_tick(engine, delta);
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    const bool spot_requested = m_quad_spot_wanted52.load(std::memory_order_acquire);
    if (spot_requested || m_quad_spot_servicing52) {
        // The render session is published once. Never call console setters from XR or Present.
        m_quad_spot_servicing52 = uevr::quadview::shadow52::tick(spot_requested && quad_attached() &&
            m_quad_render_session->using_linked52() &&
            uevr::quadview::linked_lighting() == uevr::quadview::Lighting::ready);
    }
#endif
    if (!hitch_diagnostics_enabled) {
        if (m_hitch_diagnostics_enabled_last_frame) {
            stop_hitch_snapshot_writer();
            m_hitch_snapshot_cursor = 0;
            m_hitch_snapshot_wrapped = false;
        }

        m_hitch_diagnostics_enabled_last_frame = false;
    } else {
        m_hitch_diagnostics_enabled_last_frame = true;
        record_hitch_snapshot_sample(now);
    }
    m_last_engine_tick.store(now, std::memory_order_relaxed);

    if (hitch_diagnostics_enabled && previous_engine_tick.time_since_epoch().count() != 0) {
        const auto tick_gap = now - previous_engine_tick;

        if (tick_gap > std::chrono::milliseconds(250) &&
            (m_last_tick_gap_log.time_since_epoch().count() == 0 || now - m_last_tick_gap_log >= std::chrono::seconds(1)))
        {
            m_last_tick_gap_log = now;

            if (const auto runtime = get_runtime(); runtime != nullptr && runtime->is_openxr()) {
                if (const auto openxr = get_openxr_runtime(); openxr != nullptr) {
                    const auto mod_frame_gap_ms = m_last_mod_frame.time_since_epoch().count() == 0
                        ? -1ll
                        : std::chrono::duration_cast<std::chrono::milliseconds>(now - m_last_mod_frame).count();
                    const auto framework_frame_gap_ms = (g_framework == nullptr || g_framework->get_last_framework_on_frame_time().time_since_epoch().count() == 0)
                        ? -1ll
                        : std::chrono::duration_cast<std::chrono::milliseconds>(now - g_framework->get_last_framework_on_frame_time()).count();
                    const auto d3d12_frame_gap_ms = m_d3d12.get_last_on_frame_time().time_since_epoch().count() == 0
                        ? -1ll
                        : std::chrono::duration_cast<std::chrono::milliseconds>(now - m_d3d12.get_last_on_frame_time()).count();
                    const auto xr_begin_gap_ms = openxr->last_successful_begin_frame.time_since_epoch().count() == 0
                        ? -1ll
                        : std::chrono::duration_cast<std::chrono::milliseconds>(now - openxr->last_successful_begin_frame).count();
                    const auto xr_end_gap_ms = openxr->last_successful_end_frame.time_since_epoch().count() == 0
                        ? -1ll
                        : std::chrono::duration_cast<std::chrono::milliseconds>(now - openxr->last_successful_end_frame).count();
                    const auto xr_wait_gap_ms = openxr->last_successful_wait_frame.time_since_epoch().count() == 0
                        ? -1ll
                        : std::chrono::duration_cast<std::chrono::milliseconds>(now - openxr->last_successful_wait_frame).count();
                    const auto pose_update_gap_ms = openxr->last_successful_pose_update.time_since_epoch().count() == 0
                        ? -1ll
                        : std::chrono::duration_cast<std::chrono::milliseconds>(now - openxr->last_successful_pose_update).count();

                    if (openxr->session_state == XR_SESSION_STATE_FOCUSED) {
                        ++m_post_focus_tick_gap_count;

                        if (tick_gap > std::chrono::seconds(1)) {
                            ++m_post_focus_long_tick_gap_count;
                        }
                    }

                    spdlog::warn(
                        "[VR] Large engine tick gap detected: {} ms. mod_frame={}ms framework_frame={}ms d3d12_frame={}ms xrBegin={}ms xrEnd={}ms session_state={} session_ready={} frame_synced={} frame_began={} got_first_poses={} got_first_valid_poses={} post_focus_gaps={} post_focus_long_gaps={}",
                        std::chrono::duration_cast<std::chrono::milliseconds>(tick_gap).count(),
                        mod_frame_gap_ms,
                        framework_frame_gap_ms,
                        d3d12_frame_gap_ms,
                        xr_begin_gap_ms,
                        xr_end_gap_ms,
                        openxr->get_session_state_string(openxr->session_state),
                        openxr->session_ready,
                        openxr->frame_synced,
                        openxr->frame_began,
                        openxr->got_first_poses,
                        openxr->got_first_valid_poses,
                        m_post_focus_tick_gap_count,
                        m_post_focus_long_tick_gap_count
                    );

                    if (openxr->session_state == XR_SESSION_STATE_FOCUSED) {
                        const char* suspected_stall = "mixed_or_unknown";

                        if (mod_frame_gap_ms > 500 && framework_frame_gap_ms <= 250 && d3d12_frame_gap_ms <= 250 && xr_wait_gap_ms <= 250 && xr_begin_gap_ms <= 250 && xr_end_gap_ms <= 250) {
                            suspected_stall = "game_tick_starved_mod_frame_only";
                        } else if (mod_frame_gap_ms > 500 && framework_frame_gap_ms > 500 && d3d12_frame_gap_ms <= 250 && xr_wait_gap_ms <= 250 && xr_begin_gap_ms <= 250 && xr_end_gap_ms <= 250) {
                            suspected_stall = "game_or_framework_tick_starved_while_render_runtime_still_advancing";
                        } else if (d3d12_frame_gap_ms > 500 && xr_begin_gap_ms <= 250 && xr_end_gap_ms <= 250) {
                            suspected_stall = "d3d12_component_not_advancing";
                        } else if (xr_wait_gap_ms > 500 && xr_begin_gap_ms > 500 && xr_end_gap_ms > 500) {
                            suspected_stall = "openxr_frame_loop_not_advancing";
                        } else if (pose_update_gap_ms > 500 && xr_wait_gap_ms <= 250) {
                            suspected_stall = "pose_updates_not_advancing";
                        }

                        spdlog::warn(
                            "[VR][stall-detail] tick={}ms mod_frame={}ms framework_frame={}ms d3d12_frame={}ms xrWait={}ms xrBegin={}ms xrEnd={}ms pose_update={}ms accepted_relaxed_startup_poses={} suspected={}",
                            std::chrono::duration_cast<std::chrono::milliseconds>(tick_gap).count(),
                            mod_frame_gap_ms,
                            framework_frame_gap_ms,
                            d3d12_frame_gap_ms,
                            xr_wait_gap_ms,
                            xr_begin_gap_ms,
                            xr_end_gap_ms,
                            pose_update_gap_ms,
                            openxr->accepted_relaxed_startup_poses,
                            suspected_stall
                        );

                        if (is_prospi_executable() && tick_gap <= std::chrono::seconds(1)) {
                            constexpr auto rolling_window = std::chrono::seconds{10};
                            constexpr size_t rolling_threshold = 3;

                            m_prospi_rolling_hitch_gaps[m_prospi_rolling_hitch_gap_cursor] = now;
                            m_prospi_rolling_hitch_gap_cursor = (m_prospi_rolling_hitch_gap_cursor + 1) % PROSPI_ROLLING_HITCH_GAP_RING_SIZE;
                            if (m_prospi_rolling_hitch_gap_cursor == 0) {
                                m_prospi_rolling_hitch_gap_wrapped = true;
                            }

                            size_t rolling_count = 0;
                            const auto rolling_sample_count = m_prospi_rolling_hitch_gap_wrapped
                                ? PROSPI_ROLLING_HITCH_GAP_RING_SIZE
                                : m_prospi_rolling_hitch_gap_cursor;

                            for (size_t i = 0; i < rolling_sample_count; ++i) {
                                const auto& sample_time = m_prospi_rolling_hitch_gaps[i];
                                if (sample_time.time_since_epoch().count() != 0 && now - sample_time <= rolling_window) {
                                    ++rolling_count;
                                }
                            }

                            if (rolling_count >= rolling_threshold &&
                                (m_last_prospi_rolling_hitch_snapshot.time_since_epoch().count() == 0 ||
                                    now - m_last_prospi_rolling_hitch_snapshot >= rolling_window))
                            {
                                m_last_prospi_rolling_hitch_snapshot = now;
                                spdlog::warn(
                                    "[PROSPI_HITCH] rolling tick-gap trigger: count={} window={}s latest={}ms suspected={}",
                                    rolling_count,
                                    std::chrono::duration_cast<std::chrono::seconds>(rolling_window).count(),
                                    std::chrono::duration_cast<std::chrono::milliseconds>(tick_gap).count(),
                                    suspected_stall);
                                dump_hitch_snapshot(tick_gap, "prospi_rolling_tick_gaps", true);
                            }
                        }

                        if (tick_gap > std::chrono::seconds(1)) {
                            dump_hitch_snapshot(tick_gap, suspected_stall);
                        }
                    } else if (tick_gap > std::chrono::seconds(2)) {
                        dump_hitch_snapshot(tick_gap, "non_focused_or_unknown");
                    }
                }
            }
        }
    }

    if (!get_runtime()->loaded || !is_hmd_active()) {
        if (prospi_shadows_pending()) {
            update_prospi_shot_shadows({}, 0);
        }
        if (is_prospi_executable()) {
            m_matchday.stand.reset();
            m_matchday.tick(uevr::prospi::slow_shots::Rig::none,0,uevr::prospi::slow_shots::Status::idle);
        }
        return;
    }

    SPDLOG_INFO_ONCE("VR: Pre-engine tick");

    m_render_target_pool_hook->on_pre_engine_tick(engine, delta);
    update_subnautica2_save_thumbnail_guard(engine);
    update_subnautica2_native_water_compatibility(engine);
    update_1666amsterdam_native_postprocess_compatibility(engine);
    update_daysgone_gbuffer_compatibility(engine);
    uevr::swgr_panini::update(m_compatibility_swgr_disable_panini->value(),
        m_compatibility_swgr_panini_component->value(), is_hmd_active() && !m_disable_vr);
    update_everspace2_cinematic_bars(engine);

    update_statistics_overlay(engine);
    update_prospi_frame_pace_override(engine);

    publish_prospi_world_cull_settings();

    update_prospi_camera_trace_control();
    if (m_matchday.shortcuts.pending.load(std::memory_order_relaxed)) {
        namespace day=uevr::prospi::matchday;
        using A=day::Shortcuts::Action;
        const auto time=uevr::prospi::trace::Recorder::clock_ns();
        const auto action=m_matchday.shortcuts.take(time);
        auto& stand=m_matchday.stand;
        if (action==A::broadcast) { stand.command.store(day::Command::release); }
        else if (action==A::mark && m_matchday.recorder.enabled.load()) {
            m_matchday.recorder.mark(day::Mark::automatic);
        } else if (action!=A::none && uses_prospi_camera_cut_guard() && !m_disable_vr &&
            m_prospi_subject_edition.load()>0 && supports_prospi_automatic_window(*this)) {
            if (action==A::recenter && stand.active.load()) {
                const auto position=get_position(0);
                if (std::isfinite(position.y)) {
                    auto origin=get_standing_origin(); origin.y=position.y;
                    set_standing_origin(origin); recenter_view();
                }
            } else {
                const auto cmd=action==A::next ? day::Command::next : action==A::previous ? day::Command::previous :
                    action==A::favorite ? day::Command::favorite : action==A::pin ? day::Command::pin : day::Command::none;
                if (cmd!=day::Command::none) {
                    std::unique_lock lock{stand.edit,std::try_to_lock};
                    if (lock && stand.command.load()==day::Command::none) {
                        stand.pending={time,day::seats::unknown};
                        stand.command.store(cmd);
                    }
                }
            }
        }
    }
    uevr::prospi::slow_shots::Shot shadow_shot{};
    update_game_fov(shadow_shot);
    if (is_prospi_executable() || prospi_shadows_pending()) {
        const auto elapsed = std::chrono::duration<double, std::milli>(now - previous_engine_tick).count();
        const auto shadow = m_prospi_slow_shot_shadows->value() ? shadow_shot : uevr::prospi::slow_shots::Shot{};
        if (shadow.rig != uevr::prospi::slow_shots::Rig::none || prospi_shadows_pending()) {
            update_prospi_shot_shadows(shadow, elapsed);
        }
        const auto& sample = m_matchday.pending;
        const auto stamp = sample.ns;
        if (m_matchday.tick(shadow_shot.rig,elapsed,m_prospi_shadow_status.load(std::memory_order_relaxed),
                shadow_shot.scope.pinned)) {
            SPDLOG_INFO("[ProSpi][SlowWindow] pid={} sample_ns={} frame={} pinned={} preset={} rig={} shadows={} pre={} source={:.0f},{:.0f},{:.0f} player_restores={} instances={} cot={:.2f}->{:.2f}",
                GetCurrentProcessId(),stamp,sample.frame,int(sample.pinned),sample.preset,sample.rig,sample.shadows,
                sample.preshadows,sample.source_pos[0],sample.source_pos[1],sample.source_pos[2],
                sample.restored,sample.instances,sample.cot_in,sample.cot_out);
        }
    }
    update_shf_auto_2d_mode(engine);
    update_dispatch_movie_state(engine);
    update_mixtape_auto_2d_mode(engine);
    update_the_sinking_city_2_bink_ui_state(engine);
    update_halo_electra_cinematic_state(engine);
    update_windrose_meta_ui_auto_2d_mode();

    // Dont update action states on AFR frames
    // TODO: fix this for actual AFR, but we dont really care about pure AFR since synced beats it most of the time
    if (m_fake_stereo_hook != nullptr && !m_fake_stereo_hook->is_ignoring_next_viewport_draw()) {
        update_action_states();
        update_imgui_state_from_vr_controller_fallback();
    }
}

void VR::update_imgui_state_from_vr_controller_fallback() {
    // A few games only delay-load XInput when a physical gamepad is first
    // queried. Their normal VR controller path therefore never reaches
    // on_xinput_get_state. Feed UEVR's ImGui navigation directly from the
    // already-synchronized OpenXR actions until a real XInput callback arrives.
    if (m_has_observed_xinput.load(std::memory_order_relaxed) ||
        g_framework == nullptr ||
        !is_using_controllers())
    {
        return;
    }

    XINPUT_STATE state{};
    const auto left_joystick = get_left_joystick();
    const auto right_joystick = get_right_joystick();

    if (is_gamepad_face_action_active(m_action_a_button_right, m_action_a_button_left)) {
        state.Gamepad.wButtons |= XINPUT_GAMEPAD_A;
    }

    if (is_gamepad_face_action_active(m_action_a_button_left, m_action_a_button_right)) {
        state.Gamepad.wButtons |= XINPUT_GAMEPAD_B;
    }

    if (is_gamepad_face_action_active(m_action_b_button_right, m_action_b_button_left)) {
        state.Gamepad.wButtons |= XINPUT_GAMEPAD_X;
    }

    if (is_gamepad_face_action_active(m_action_b_button_left, m_action_b_button_right)) {
        state.Gamepad.wButtons |= XINPUT_GAMEPAD_Y;
    }

    if (is_action_active(m_action_joystick_click, left_joystick)) {
        state.Gamepad.wButtons |= XINPUT_GAMEPAD_LEFT_THUMB;
    }

    if (is_action_active(m_action_joystick_click, right_joystick)) {
        state.Gamepad.wButtons |= XINPUT_GAMEPAD_RIGHT_THUMB;
    }

    state.Gamepad.bLeftTrigger = gamepad_trigger_value(left_joystick, state.Gamepad.bLeftTrigger);
    state.Gamepad.bRightTrigger = gamepad_trigger_value(right_joystick, state.Gamepad.bRightTrigger);

    const auto frame_grips_as_bumpers = m_steam_frame_grips_as_bumpers.value();
    if (is_gamepad_shoulder_pressed(left_joystick, frame_grips_as_bumpers)) {
        state.Gamepad.wButtons |= XINPUT_GAMEPAD_LEFT_SHOULDER;
    }

    if (is_gamepad_shoulder_pressed(right_joystick, frame_grips_as_bumpers)) {
        state.Gamepad.wButtons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
    }

    apply_frame_gamepad_input(state.Gamepad);

    if (is_action_active_any_joystick(m_action_dpad_up)) {
        state.Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_UP;
    }

    if (is_action_active_any_joystick(m_action_dpad_right)) {
        state.Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_RIGHT;
    }

    if (is_action_active_any_joystick(m_action_dpad_down)) {
        state.Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_DOWN;
    }

    if (is_action_active_any_joystick(m_action_dpad_left)) {
        state.Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_LEFT;
    }

    const auto left_axis = get_joystick_axis(left_joystick);
    const auto right_axis = get_joystick_axis(right_joystick);
    state.Gamepad.sThumbLX = (int16_t)std::clamp(left_axis.x * 32767.0f, -32767.0f, 32767.0f);
    state.Gamepad.sThumbLY = (int16_t)std::clamp(left_axis.y * 32767.0f, -32767.0f, 32767.0f);
    state.Gamepad.sThumbRX = (int16_t)std::clamp(right_axis.x * 32767.0f, -32767.0f, 32767.0f);
    state.Gamepad.sThumbRY = (int16_t)std::clamp(right_axis.y * 32767.0f, -32767.0f, 32767.0f);

    update_imgui_state_from_xinput_state(state, true);
}

void VR::update_subnautica2_save_thumbnail_guard(sdk::UGameEngine* engine) {
    if (!is_subnautica2_executable() || m_subnautica2_save_thumbnail_guard_done) {
        return;
    }

    if (!m_subnautica2_save_thumbnail_fallback_logged) {
        m_subnautica2_save_thumbnail_fallback_logged = true;
        SPDLOG_INFO("[Subnautica2][SaveThumbnailGuard] Skipping save-thumbnail byte patch path and forcing UObject thumbnail-disable fallback");
    }

    if (engine == nullptr) {
        return;
    }

    const auto object_array = sdk::FUObjectArray::get();
    if (object_array == nullptr || IsBadReadPtr(object_array, sizeof(void*))) {
        return;
    }

    const auto object_count = object_array->get_object_count();
    if (object_count <= 0) {
        return;
    }

    if (m_subnautica2_save_thumbnail_guard_cursor < 0 || m_subnautica2_save_thumbnail_guard_cursor >= object_count) {
        m_subnautica2_save_thumbnail_guard_cursor = 0;
    }

    // Subnautica 2 save thumbnails use a UWE screenshot readback path that can
    // overrun its thumbnail crop allocation in VR. Scan incrementally and only
    // touch the narrow UWE settings shape to avoid a startup hitch.
    constexpr int32_t SCAN_BUDGET_PER_TICK = 2048;
    constexpr uint32_t MAX_FULL_SWEEPS = 3;

    int32_t scanned = 0;
    while (scanned < SCAN_BUDGET_PER_TICK && m_subnautica2_save_thumbnail_guard_full_sweeps < MAX_FULL_SWEEPS) {
        auto* item = object_array->get_object(m_subnautica2_save_thumbnail_guard_cursor);
        ++scanned;

        m_subnautica2_save_thumbnail_guard_cursor++;
        if (m_subnautica2_save_thumbnail_guard_cursor >= object_count) {
            m_subnautica2_save_thumbnail_guard_cursor = 0;
            ++m_subnautica2_save_thumbnail_guard_full_sweeps;
        }

        if (item == nullptr || IsBadReadPtr(item, sizeof(void*))) {
            continue;
        }

        auto* object = (sdk::UObject*)item->get_object();
        if (object == nullptr || IsBadReadPtr(object, sizeof(void*))) {
            continue;
        }

        sdk::UClass* klass = nullptr;
        try {
            klass = object->get_class();
        } catch (...) {
            klass = nullptr;
        }

        if (klass == nullptr || IsBadReadPtr(klass, sizeof(void*))) {
            continue;
        }

        const auto key = (uintptr_t)klass;
        auto it = m_subnautica2_save_thumbnail_guard_class_cache.find(key);
        const bool candidate = it != m_subnautica2_save_thumbnail_guard_class_cache.end()
            ? it->second
            : is_subnautica2_save_thumbnail_settings_class(klass);

        if (it == m_subnautica2_save_thumbnail_guard_class_cache.end()) {
            m_subnautica2_save_thumbnail_guard_class_cache.emplace(key, candidate);
        }

        if (!candidate) {
            continue;
        }

        bool patched = false;
        if (disable_subnautica2_save_thumbnails_on_object(object)) {
            ++m_subnautica2_save_thumbnail_guard_patched_objects;
            patched = true;
        }

        if (auto* cdo = klass->get_class_default_object(); cdo != nullptr && cdo != object && !IsBadReadPtr(cdo, sizeof(void*))) {
            if (disable_subnautica2_save_thumbnails_on_object(cdo)) {
                ++m_subnautica2_save_thumbnail_guard_patched_objects;
                patched = true;
            }
        }

        if (patched) {
            m_subnautica2_save_thumbnail_guard_done = true;
            m_subnautica2_save_thumbnail_guard_found_candidate = true;
            SPDLOG_INFO(
                "[Subnautica2][SaveThumbnailGuard] Applied after scanning {} objects over {} full sweeps; patched_objects={}",
                scanned,
                m_subnautica2_save_thumbnail_guard_full_sweeps,
                m_subnautica2_save_thumbnail_guard_patched_objects);
            return;
        }
    }

    if (m_subnautica2_save_thumbnail_guard_full_sweeps >= MAX_FULL_SWEEPS && !m_subnautica2_save_thumbnail_guard_warned_exhausted) {
        m_subnautica2_save_thumbnail_guard_warned_exhausted = true;
        m_subnautica2_save_thumbnail_guard_done = true;
        SPDLOG_WARN(
            "[Subnautica2][SaveThumbnailGuard] Did not find a UWE save-thumbnail settings object after {} FUObjectArray sweeps; save-thumbnail readback remains enabled",
            m_subnautica2_save_thumbnail_guard_full_sweeps);
    }
}

void VR::restore_subnautica2_native_water_cvars() {
    if (!m_subnautica2_native_water_cvars_applied || m_subnautica2_native_water_previous_ints.empty()) {
        m_subnautica2_native_water_cvars_applied = false;
        m_subnautica2_native_water_cvars_logged = false;
        m_subnautica2_native_water_cvar_attempts = 0;
        m_subnautica2_native_water_last_mode = -1;
        m_subnautica2_native_water_next_apply = {};
        return;
    }

    const auto console_manager = sdk::FConsoleManager::get();
    if (console_manager == nullptr) {
        return;
    }

    uint32_t restored{};
    uint32_t missing{};
    uint32_t failed{};

    for (const auto& [name, value] : m_subnautica2_native_water_previous_ints) {
        auto* object = console_manager->find(name);
        if (object == nullptr || object->AsCommand() != nullptr) {
            ++missing;
            continue;
        }

        auto* variable = (sdk::IConsoleVariable*)object;
        bool ok{};

        try {
            ok = variable->Set(std::to_wstring(value).c_str());
        } catch (...) {
            ok = false;
        }

        if (ok) {
            ++restored;
        } else {
            ++failed;
        }
    }

    SPDLOG_INFO(
        "[Subnautica2][NativeWaterCompat] Restored water cvars restored={} missing={} failed={}",
        restored,
        missing,
        failed);

    m_subnautica2_native_water_previous_ints.clear();
    m_subnautica2_native_water_cvars_applied = false;
    m_subnautica2_native_water_cvars_logged = false;
    m_subnautica2_native_water_cvar_attempts = 0;
    m_subnautica2_native_water_last_mode = -1;
    m_subnautica2_native_water_next_apply = {};
}

void VR::update_subnautica2_native_water_compatibility(sdk::UGameEngine* engine) {
    (void)engine;

    const bool active =
        is_subnautica2_executable() &&
        g_framework != nullptr &&
        g_framework->is_dx12() &&
        is_hmd_active() &&
        m_compatibility_subnautica2_native_water->value() &&
        m_rendering_method->value() == RenderingMethod::NATIVE_STEREO &&
        !m_native_stereo_fix->value();

    if (!active) {
        restore_subnautica2_native_water_cvars();
        return;
    }

    auto selected_mode = static_cast<int32_t>(m_subnautica2_native_water_mode->value());
    if (selected_mode < SUBNAUTICA2_NATIVE_WATER_SAFE_REFLECTIONS ||
        selected_mode > SUBNAUTICA2_NATIVE_WATER_DISABLE_SINGLE_LAYER) {
        selected_mode = SUBNAUTICA2_NATIVE_WATER_SAFE_REFLECTIONS;
    }

    const bool mode_changed = selected_mode != m_subnautica2_native_water_last_mode;
    if (mode_changed && m_subnautica2_native_water_cvars_applied) {
        // Switching modes must not retain disables from the previous mode.
        restore_subnautica2_native_water_cvars();
    }

    if (mode_changed) {
        m_subnautica2_native_water_cvars_logged = false;
    }

    const auto now = std::chrono::steady_clock::now();
    if (m_subnautica2_native_water_next_apply != std::chrono::steady_clock::time_point{} &&
        now < m_subnautica2_native_water_next_apply &&
        !mode_changed) {
        return;
    }

    // This is not a per-frame hammer path. It only corrects drift occasionally,
    // with immediate reapply when the user changes modes.
    m_subnautica2_native_water_next_apply = now + std::chrono::seconds(5);
    ++m_subnautica2_native_water_cvar_attempts;

    const auto console_manager = sdk::FConsoleManager::get();
    if (console_manager == nullptr) {
        if (m_subnautica2_native_water_cvar_attempts == 1 || (m_subnautica2_native_water_cvar_attempts % 120) == 0) {
            SPDLOG_WARN("[Subnautica2][NativeWaterCompat] FConsoleManager unavailable; cannot apply water cvars yet");
        }
        return;
    }

    struct ForcedCVar {
        const wchar_t* name;
        int value;
    };

    // UE5.6 SingleLayerWater uses per-view scene-color/reflection inputs that can
    // diverge in Subnautica 2 native stereo. Keep the water system enabled and
    // disable the native-stereo-sensitive subpaths first; fall back to disabling
    // SingleLayerWater only when the user explicitly chooses that mode.
    static constexpr std::array<ForcedCVar, 9> safe_reflections_cvars{{
        ForcedCVar{L"r.Water.Enabled", 1},
        ForcedCVar{L"r.Water.WaterMesh.Enabled", 1},
        ForcedCVar{L"r.Water.SingleLayer", 1},
        ForcedCVar{L"r.ParallelSingleLayerWaterPass", 0},
        ForcedCVar{L"r.Water.SingleLayer.TiledSceneColorCopy", 0},
        ForcedCVar{L"r.Water.SingleLayer.TiledComposite", 0},
        ForcedCVar{L"r.Water.SingleLayer.Reflection", 2},
        ForcedCVar{L"r.Water.SingleLayer.SSRTAA", 0},
        ForcedCVar{L"r.NGX.DLSS.WaterReflections.TemporalAA", 0},
    }};

    static constexpr std::array<ForcedCVar, 9> no_reflections_cvars{{
        ForcedCVar{L"r.Water.Enabled", 1},
        ForcedCVar{L"r.Water.WaterMesh.Enabled", 1},
        ForcedCVar{L"r.Water.SingleLayer", 1},
        ForcedCVar{L"r.ParallelSingleLayerWaterPass", 0},
        ForcedCVar{L"r.Water.SingleLayer.TiledSceneColorCopy", 0},
        ForcedCVar{L"r.Water.SingleLayer.TiledComposite", 0},
        ForcedCVar{L"r.Water.SingleLayer.Reflection", 0},
        ForcedCVar{L"r.Water.SingleLayer.SSRTAA", 0},
        ForcedCVar{L"r.NGX.DLSS.WaterReflections.TemporalAA", 0},
    }};

    static constexpr std::array<ForcedCVar, 9> disable_single_layer_cvars{{
        ForcedCVar{L"r.Water.Enabled", 1},
        ForcedCVar{L"r.Water.WaterMesh.Enabled", 1},
        ForcedCVar{L"r.Water.SingleLayer", 0},
        ForcedCVar{L"r.ParallelSingleLayerWaterPass", 0},
        ForcedCVar{L"r.Water.SingleLayer.TiledSceneColorCopy", 0},
        ForcedCVar{L"r.Water.SingleLayer.TiledComposite", 0},
        ForcedCVar{L"r.Water.SingleLayer.Reflection", 0},
        ForcedCVar{L"r.Water.SingleLayer.SSRTAA", 0},
        ForcedCVar{L"r.NGX.DLSS.WaterReflections.TemporalAA", 0},
    }};

    const char* mode_name = "Native Water Safe Reflections";
    const ForcedCVar* forced_cvars = safe_reflections_cvars.data();
    size_t forced_cvar_count = safe_reflections_cvars.size();

    switch (selected_mode) {
    case SUBNAUTICA2_NATIVE_WATER_NO_REFLECTIONS:
        mode_name = "Native Water No Reflections";
        forced_cvars = no_reflections_cvars.data();
        forced_cvar_count = no_reflections_cvars.size();
        break;
    case SUBNAUTICA2_NATIVE_WATER_DISABLE_SINGLE_LAYER:
        mode_name = "Disable SingleLayerWater Fallback";
        forced_cvars = disable_single_layer_cvars.data();
        forced_cvar_count = disable_single_layer_cvars.size();
        break;
    default:
        break;
    };

    uint32_t found{};
    uint32_t set_ok{};
    uint32_t set_failed{};
    uint32_t already_ok{};
    uint32_t missing{};

    for (size_t i = 0; i < forced_cvar_count; ++i) {
        const auto& forced = forced_cvars[i];
        const std::wstring cvar_name{forced.name};
        auto* object = console_manager->find(cvar_name);
        if (object == nullptr || object->AsCommand() != nullptr) {
            ++missing;
            continue;
        }

        ++found;
        auto* variable = (sdk::IConsoleVariable*)object;
        int before{};
        int after{};
        bool ok{};

        try {
            before = variable->GetInt();
            if (!m_subnautica2_native_water_previous_ints.contains(cvar_name)) {
                m_subnautica2_native_water_previous_ints.emplace(cvar_name, before);
            }

            if (before == forced.value) {
                ok = true;
                ++already_ok;
            } else {
                ok = variable->Set(std::to_wstring(forced.value).c_str());
            }

            after = variable->GetInt();
        } catch (...) {
            ok = false;
        }

        if (!ok) {
            ++set_failed;
        } else if (before != forced.value) {
            ++set_ok;
        }

        if (!m_subnautica2_native_water_cvars_logged) {
            SPDLOG_INFO(
                "[Subnautica2][NativeWaterCompat] forced {}: before={} requested={} after={} ok={}",
                utility::narrow(forced.name),
                before,
                forced.value,
                after,
                ok);
        }
    }

    if (found == 0) {
        if (!m_subnautica2_native_water_cvars_logged || (m_subnautica2_native_water_cvar_attempts % 120) == 0) {
            SPDLOG_WARN(
                "[Subnautica2][NativeWaterCompat] No SingleLayerWater cvars found attempt={} missing={}",
                m_subnautica2_native_water_cvar_attempts,
                missing);
        }
        return;
    }

    if (!m_subnautica2_native_water_cvars_logged) {
        SPDLOG_INFO(
            "[Subnautica2][NativeWaterCompat] Applied native water cvar guard mode=\"{}\" found={} missing={} already_ok={} set_ok={} set_failed={}",
            mode_name,
            found,
            missing,
            already_ok,
            set_ok,
            set_failed);
        m_subnautica2_native_water_cvars_logged = true;
    }

    m_subnautica2_native_water_cvars_applied = true;
    m_subnautica2_native_water_last_mode = selected_mode;
}

void VR::restore_1666amsterdam_native_postprocess_cvars() {
    if (!m_1666amsterdam_native_postprocess_cvars_applied ||
        m_1666amsterdam_native_postprocess_previous_ints.empty()) {
        m_1666amsterdam_native_postprocess_cvars_applied = false;
        m_1666amsterdam_native_postprocess_cvars_logged = false;
        m_1666amsterdam_native_postprocess_cvar_attempts = 0;
        m_1666amsterdam_native_postprocess_next_apply = {};
        return;
    }

    const auto console_manager = sdk::FConsoleManager::get();
    if (console_manager == nullptr) {
        return;
    }

    uint32_t restored{};
    uint32_t missing{};
    uint32_t failed{};

    for (const auto& [name, value] : m_1666amsterdam_native_postprocess_previous_ints) {
        auto* object = console_manager->find(name);
        if (object == nullptr || object->AsCommand() != nullptr) {
            ++missing;
            continue;
        }

        auto* variable = (sdk::IConsoleVariable*)object;
        bool ok{};

        try {
            ok = variable->Set(std::to_wstring(value).c_str());
        } catch (...) {
            ok = false;
        }

        if (ok) {
            ++restored;
        } else {
            ++failed;
        }
    }

    SPDLOG_INFO(
        "[1666Amsterdam][NativePostProcess] Restored cvars restored={} missing={} failed={}",
        restored,
        missing,
        failed);

    m_1666amsterdam_native_postprocess_previous_ints.clear();
    m_1666amsterdam_native_postprocess_cvars_applied = false;
    m_1666amsterdam_native_postprocess_cvars_logged = false;
    m_1666amsterdam_native_postprocess_cvar_attempts = 0;
    m_1666amsterdam_native_postprocess_next_apply = {};
}

void VR::update_1666amsterdam_native_postprocess_compatibility(sdk::UGameEngine* engine) {
    (void)engine;

    const bool active =
        is_1666amsterdam_executable() &&
        g_framework != nullptr &&
        g_framework->is_dx12() &&
        is_hmd_active() &&
        m_compatibility_1666amsterdam_native_postprocess->value() &&
        m_rendering_method->value() == RenderingMethod::NATIVE_STEREO &&
        !m_native_stereo_fix->value();

    if (!active) {
        restore_1666amsterdam_native_postprocess_cvars();
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (m_1666amsterdam_native_postprocess_next_apply != std::chrono::steady_clock::time_point{} &&
        now < m_1666amsterdam_native_postprocess_next_apply) {
        return;
    }

    // Amsterdam's full temporal path can replace the secondary-eye scene with
    // black while its geometry, HUD, and gamma-only path remain valid.
    m_1666amsterdam_native_postprocess_next_apply = now + std::chrono::seconds(5);
    ++m_1666amsterdam_native_postprocess_cvar_attempts;

    const auto console_manager = sdk::FConsoleManager::get();
    if (console_manager == nullptr) {
        if (m_1666amsterdam_native_postprocess_cvar_attempts == 1 ||
            (m_1666amsterdam_native_postprocess_cvar_attempts % 120) == 0) {
            SPDLOG_WARN("[1666Amsterdam][NativePostProcess] FConsoleManager unavailable");
        }
        return;
    }

    struct ForcedCVar {
        const wchar_t* name;
        int value;
    };

    // Preserve the full tonemap/exposure chain, but bypass temporal history and
    // temporal upscaling. FXAA is spatial and therefore cannot consume a stale
    // or primary-eye-only history texture.
    static constexpr std::array<ForcedCVar, 3> forced_cvars{{
        ForcedCVar{L"r.AntiAliasingMethod", 1},
        ForcedCVar{L"r.TemporalAA.Upsampling", 0},
        ForcedCVar{L"r.TemporalAA.Upscaler", 0},
    }};

    uint32_t found{};
    uint32_t already_ok{};
    uint32_t set_ok{};
    uint32_t set_failed{};
    uint32_t missing{};

    for (const auto& forced : forced_cvars) {
        const std::wstring cvar_name{forced.name};
        auto* object = console_manager->find(cvar_name);
        if (object == nullptr || object->AsCommand() != nullptr) {
            ++missing;
            continue;
        }

        ++found;
        auto* variable = (sdk::IConsoleVariable*)object;
        int before{};
        int after{};
        bool ok{};

        try {
            before = variable->GetInt();
            if (!m_1666amsterdam_native_postprocess_previous_ints.contains(cvar_name)) {
                m_1666amsterdam_native_postprocess_previous_ints.emplace(cvar_name, before);
            }

            if (before == forced.value) {
                ok = true;
                ++already_ok;
            } else {
                ok = variable->Set(std::to_wstring(forced.value).c_str());
            }

            after = variable->GetInt();
        } catch (...) {
            ok = false;
        }

        if (!ok || after != forced.value) {
            ++set_failed;
        } else if (before != forced.value) {
            ++set_ok;
        }

        if (!m_1666amsterdam_native_postprocess_cvars_logged) {
            SPDLOG_INFO(
                "[1666Amsterdam][NativePostProcess] forced {}: before={} requested={} after={} ok={}",
                utility::narrow(forced.name),
                before,
                forced.value,
                after,
                ok && after == forced.value);
        }
    }

    if (found == 0) {
        if (!m_1666amsterdam_native_postprocess_cvars_logged ||
            (m_1666amsterdam_native_postprocess_cvar_attempts % 120) == 0) {
            SPDLOG_WARN(
                "[1666Amsterdam][NativePostProcess] No target cvars found attempt={} missing={}",
                m_1666amsterdam_native_postprocess_cvar_attempts,
                missing);
        }
        return;
    }

    if (!m_1666amsterdam_native_postprocess_cvars_logged) {
        SPDLOG_INFO(
            "[1666Amsterdam][NativePostProcess] Applied FXAA temporal bypass found={} missing={} already_ok={} set_ok={} set_failed={}",
            found,
            missing,
            already_ok,
            set_ok,
            set_failed);
        m_1666amsterdam_native_postprocess_cvars_logged = true;
    }

    m_1666amsterdam_native_postprocess_cvars_applied = true;
}

void VR::restore_daysgone_gbuffer_cvar() {
    if (!m_daysgone_gbuffer_cvar_applied) {
        m_daysgone_gbuffer_cvar_logged = false;
        m_daysgone_gbuffer_previous_valid = false;
        m_daysgone_gbuffer_previous_value = 1;
        m_daysgone_gbuffer_cvar_attempts = 0;
        m_daysgone_gbuffer_next_apply = {};
        return;
    }

    const auto console_manager = sdk::FConsoleManager::get();
    if (console_manager == nullptr) {
        return;
    }

    auto* object = console_manager->find(L"r.GBuffer");
    bool restored{};
    bool failed{};

    if (object != nullptr && object->AsCommand() == nullptr && m_daysgone_gbuffer_previous_valid) {
        auto* variable = (sdk::IConsoleVariable*)object;

        try {
            restored = variable->Set(std::to_wstring(m_daysgone_gbuffer_previous_value).c_str());
        } catch (...) {
            restored = false;
        }

        failed = !restored;
    }

    SPDLOG_INFO(
        "[DaysGone][GBufferSafeMode] Restored r.GBuffer previous={} restored={} failed={} had_previous={}",
        m_daysgone_gbuffer_previous_value,
        restored,
        failed,
        m_daysgone_gbuffer_previous_valid);

    m_daysgone_gbuffer_cvar_applied = false;
    m_daysgone_gbuffer_cvar_logged = false;
    m_daysgone_gbuffer_previous_valid = false;
    m_daysgone_gbuffer_previous_value = 1;
    m_daysgone_gbuffer_cvar_attempts = 0;
    m_daysgone_gbuffer_next_apply = {};
}

void VR::update_daysgone_gbuffer_compatibility(sdk::UGameEngine* engine) {
    (void)engine;

    const bool active =
        is_daysgone_executable() &&
        g_framework != nullptr &&
        g_framework->is_dx11() &&
        is_hmd_active() &&
        m_compatibility_daysgone_gbuffer_safe_mode->value();

    if (!active) {
        restore_daysgone_gbuffer_cvar();
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (m_daysgone_gbuffer_next_apply != std::chrono::steady_clock::time_point{} &&
        now < m_daysgone_gbuffer_next_apply) {
        return;
    }

    // Days Gone's black road/terrain patches were narrowed to the deferred
    // GBuffer path. Reapply sparingly to correct drift without touching a hot path.
    m_daysgone_gbuffer_next_apply = now + std::chrono::seconds(5);
    ++m_daysgone_gbuffer_cvar_attempts;

    const auto console_manager = sdk::FConsoleManager::get();
    if (console_manager == nullptr) {
        if (m_daysgone_gbuffer_cvar_attempts == 1 || (m_daysgone_gbuffer_cvar_attempts % 120) == 0) {
            SPDLOG_WARN("[DaysGone][GBufferSafeMode] FConsoleManager unavailable; cannot apply r.GBuffer yet");
        }
        return;
    }

    auto* object = console_manager->find(L"r.GBuffer");
    if (object == nullptr || object->AsCommand() != nullptr) {
        if (!m_daysgone_gbuffer_cvar_logged || (m_daysgone_gbuffer_cvar_attempts % 120) == 0) {
            SPDLOG_WARN("[DaysGone][GBufferSafeMode] r.GBuffer cvar not found");
        }
        return;
    }

    auto* variable = (sdk::IConsoleVariable*)object;
    int before{};
    int after{};
    bool ok{};

    try {
        before = variable->GetInt();

        if (!m_daysgone_gbuffer_previous_valid) {
            m_daysgone_gbuffer_previous_valid = true;
            m_daysgone_gbuffer_previous_value = before;
        }

        if (before == 0) {
            ok = true;
        } else {
            ok = variable->Set(L"0");
            CVarManager::record_global_change(L"r.GBuffer", L"0", "daysgone_gbuffer_safe_mode");
        }

        after = variable->GetInt();
    } catch (...) {
        ok = false;
    }

    if (!m_daysgone_gbuffer_cvar_logged) {
        SPDLOG_INFO(
            "[DaysGone][GBufferSafeMode] Applied r.GBuffer=0 before={} after={} ok={} previous={}",
            before,
            after,
            ok,
            m_daysgone_gbuffer_previous_value);
        m_daysgone_gbuffer_cvar_logged = true;
    } else if (!ok && (m_daysgone_gbuffer_cvar_attempts % 120) == 0) {
        SPDLOG_WARN(
            "[DaysGone][GBufferSafeMode] Failed to maintain r.GBuffer=0 attempt={} before={} after={}",
            m_daysgone_gbuffer_cvar_attempts,
            before,
            after);
    }

    if (ok) {
        m_daysgone_gbuffer_cvar_applied = true;
    }
}

void VR::update_everspace2_cinematic_bars(sdk::UGameEngine* engine) {
    (void)engine;

    auto& state = m_everspace2_cinematic_bars;
    const bool enabled =
        is_everspace2_executable_cached() &&
        m_compatibility_everspace2_remove_cinematic_bars->value();

    if (!enabled) {
        if (state.was_enabled) {
            state = {};
        }
        return;
    }

    if (!state.was_enabled) {
        state = {};
        state.was_enabled = true;
        SPDLOG_INFO("[Everspace2][CinematicBars] Compatibility enabled; waiting for WG_Ingame_HUD");
    }

    if (state.processed_hud != nullptr &&
        is_live_uobject_identity(
            (sdk::UObject*)state.processed_hud,
            state.processed_index,
            state.processed_serial)) {
        return;
    }

    state.processed_hud = nullptr;
    state.processed_index = -1;
    state.processed_serial = 0;

    const auto now = std::chrono::steady_clock::now();
    if (state.hud_class == nullptr) {
        if (state.next_class_lookup != std::chrono::steady_clock::time_point{} &&
            now < state.next_class_lookup) {
            return;
        }

        state.next_class_lookup = now + std::chrono::seconds(2);
        state.hud_class = sdk::find_uobject<sdk::UClass>(
            L"WidgetBlueprintGeneratedClass /Game/Blueprints/UI/HUD/WG_Ingame_HUD.WG_Ingame_HUD_C",
            true);
        if (state.hud_class == nullptr) {
            return;
        }

        state.scan_cursor = -1;
    }

    const auto hud_class = (sdk::UClass*)state.hud_class;
    const auto objects = sdk::FUObjectArray::get();
    if (objects == nullptr) {
        return;
    }

    if (state.next_scan != std::chrono::steady_clock::time_point{} && now < state.next_scan) {
        return;
    }

    const auto object_count = objects->get_object_count();
    const auto try_remove_from_hud = [&](sdk::UObject* object, int32_t index, int32_t serial) {
        if (object == nullptr || object == hud_class->get_class_default_object() ||
            !is_live_uobject_identity(object, index, serial) ||
            object->get_class() != hud_class) {
            return false;
        }

        if (!remove_everspace2_cinematic_bars(object)) {
            if (!state.invalid_layout_logged) {
                SPDLOG_WARN(
                    "[Everspace2][CinematicBars] Exact WG_Ingame_HUD bar layout/function validation failed; leaving UI unchanged");
                state.invalid_layout_logged = true;
            }
            return false;
        }

        state.processed_hud = object;
        state.processed_index = index;
        state.processed_serial = serial;
        ++state.removed_instances;
        SPDLOG_INFO(
            "[Everspace2][CinematicBars] Removed BarImageTop/BarImageBottom from {} instance={} index={} serial={}",
            get_log_object_name(object),
            state.removed_instances,
            state.processed_index,
            state.processed_serial);
        return true;
    };

    // UObjectHook already maintains this exact class set in normal ES2 runs.
    // Use it first so enabling the checkbox in-game reacts immediately.
    if (const auto object_hook = UObjectHook::get();
        object_hook != nullptr && object_hook->is_fully_hooked() && !object_hook->is_disabled()) {
        for (const auto object_base : object_hook->get_objects_by_class(hud_class)) {
            auto object = (sdk::UObject*)object_base;
            if (object == nullptr || !object_hook->exists(object)) {
                continue;
            }

            const auto index = (int32_t)object->get_internal_index();
            const auto item = index >= 0 && index < object_count ? objects->get_object(index) : nullptr;
            if (item != nullptr && try_remove_from_hud(object, index, item->get_serial_number())) {
                return;
            }
        }
    }

    // Fail-safe fallback searches newest objects first. Runtime HUD instances
    // live near the end of GUObjectArray, so a live toggle should not wait for
    // a full 600k-object ascending sweep.
    constexpr int32_t OBJECTS_PER_TICK = 4096;
    if (state.scan_cursor <= 0 || state.scan_cursor > object_count) {
        state.scan_cursor = object_count;
    }
    const auto scan_start = std::max(0, state.scan_cursor - OBJECTS_PER_TICK);

    for (auto index = state.scan_cursor - 1; index >= scan_start; --index) {
        const auto item = objects->get_object(index);
        if (item == nullptr) {
            continue;
        }

        auto object = (sdk::UObject*)item->get_object();
        if (try_remove_from_hud(object, index, item->get_serial_number())) {
            return;
        }
    }

    state.scan_cursor = scan_start;
    if (state.scan_cursor == 0) {
        state.scan_cursor = object_count;
        state.next_scan = now + std::chrono::milliseconds(500);
    }
}

void VR::on_post_engine_tick(sdk::UGameEngine* engine, float delta) {
    ZoneScopedN(__FUNCTION__);

    if (!get_runtime()->loaded || !is_hmd_active()) {
        return;
    }

    // Some Supermassive camera paths rewrite crop/aspect state during engine
    // tick. Reapply the opt-in compatibility after game tick, but keep it to
    // the active camera only; broad object sweeps caused cadence/flicker issues.
    update_fullscreen_16x9_camera_compatibility(engine);
    if (m_prospi_camera_trace.active()) {
        m_prospi_camera_trace_probe.post_tick(m_prospi_camera_trace, GetCurrentThreadId());
    }
}

void VR::update_shf_auto_2d_mode(sdk::UGameEngine* engine) {
    if (!is_shf_executable()) {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (m_shf_auto_2d_last_sample.time_since_epoch().count() != 0 &&
        now - m_shf_auto_2d_last_sample < std::chrono::milliseconds(250)) {
        return;
    }

    m_shf_auto_2d_last_sample = now;

    const auto decision = evaluate_shf_auto_2d(engine);

    if (decision.should_force) {
        if (!m_shf_auto_2d_active) {
            m_shf_auto_2d_previous_mode = m_2d_screen_mode->value();
            m_shf_auto_2d_active = true;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            m_quad_shf_movie.store(!m_shf_auto_2d_previous_mode, std::memory_order_release);
#endif
            spdlog::info(
                "[SHf][Auto2D] active=true previous={} cutscene={} fov={:.3f} url={} target={}",
                m_shf_auto_2d_previous_mode,
                utility::narrow(decision.cutscene),
                decision.fov.value_or(0.0f),
                utility::narrow(decision.url),
                decision.target.empty() ? "unresolved" : utility::narrow(decision.target));
        }

        m_2d_screen_mode->value() = true;
        return;
    }

    if (m_shf_auto_2d_active) {
        m_2d_screen_mode->value() = m_shf_auto_2d_previous_mode;
        m_shf_auto_2d_active = false;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        m_quad_shf_movie.store(false, std::memory_order_release);
#endif
        spdlog::info(
            "[SHf][Auto2D] active=false restored={} cutscene={} fov={} url={} target={}",
            m_shf_auto_2d_previous_mode,
            utility::narrow(decision.cutscene),
            decision.fov.has_value() ? std::format("{:.3f}", *decision.fov) : "unresolved",
            decision.url.empty() ? "unresolved" : utility::narrow(decision.url),
            decision.target.empty() ? "unresolved" : utility::narrow(decision.target));
    }
}

bool VR::wants_dispatch_openvr_movie() const {
    return m_compatibility_dispatch_world_locked_movies->value() && is_dispatch_executable() &&
        is_openvr_native_layer_mode() && !m_disable_overlay && is_hmd_active();
}

bool VR::wants_dune_openvr_world_off_menu() const {
    return m_compatibility_dune_openvr_world_off_menu->value() && m_is_d3d12 &&
        is_dune_awakening_executable_cached() && is_openvr_native_layer_mode() &&
        is_hmd_active() && is_gui_enabled() && !m_disable_overlay;
}

void VR::update_dispatch_movie_state(sdk::UGameEngine* engine) {
    if (!is_dispatch_executable()) { return; }
    const auto runtime = get_runtime();
    uevr::dispatch_movie::update({
        true, m_compatibility_dispatch_world_locked_movies->value(),
        runtime && runtime->is_openxr(), is_using_native_stereo(), is_using_2d_screen(),
        is_using_mono() || is_dibr_rendering_method_selected() || is_stereo_emulation_enabled(),
        g_framework->is_dx11(), g_framework->is_dx12(), wants_dispatch_openvr_movie()},
        engine ? engine->get_world() : nullptr);
}

void VR::update_mixtape_auto_2d_mode(sdk::UGameEngine* engine) {
    if (!is_mixtape_executable()) {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (m_mixtape_auto_2d_last_sample.time_since_epoch().count() != 0 &&
        now - m_mixtape_auto_2d_last_sample < std::chrono::milliseconds(250)) {
        return;
    }

    m_mixtape_auto_2d_last_sample = now;

    const auto decision = evaluate_mixtape_auto_2d(engine);

    if (decision.should_force) {
        if (!m_mixtape_auto_2d_active.load(std::memory_order_relaxed)) {
            m_mixtape_auto_2d_previous_mode = m_2d_screen_mode->value();
            m_mixtape_auto_2d_active.store(true, std::memory_order_relaxed);
            spdlog::info(
                "[Mixtape][Auto2D] active=true previous={} reason={} player={} url={} playing={} preparing={} buffering={} ready={}",
                m_mixtape_auto_2d_previous_mode,
                decision.reason,
                decision.player.empty() ? "unresolved" : decision.player,
                decision.url.empty() ? "unresolved" : decision.url,
                decision.playing.has_value() ? (*decision.playing ? "true" : "false") : "unresolved",
                decision.preparing.has_value() ? (*decision.preparing ? "true" : "false") : "unresolved",
                decision.buffering.has_value() ? (*decision.buffering ? "true" : "false") : "unresolved",
                decision.ready.has_value() ? (*decision.ready ? "true" : "false") : "unresolved");
        }

        m_2d_screen_mode->value() = true;
        return;
    }

    if (m_mixtape_auto_2d_active.exchange(false, std::memory_order_relaxed)) {
        m_2d_screen_mode->value() = m_mixtape_auto_2d_previous_mode;
        spdlog::info("[Mixtape][Auto2D] active=false restored={}", m_mixtape_auto_2d_previous_mode);
    }
}

void VR::update_the_sinking_city_2_bink_ui_state(sdk::UGameEngine* engine) {
    if (!is_the_sinking_city_2_executable()) {
        return;
    }

    (void)ensure_the_sinking_city_2_bink_target_hook();

    const auto now = std::chrono::steady_clock::now();
    if (m_the_sinking_city_2_bink_ui_last_sample.time_since_epoch().count() != 0 &&
        now - m_the_sinking_city_2_bink_ui_last_sample < std::chrono::milliseconds(250))
    {
        return;
    }

    m_the_sinking_city_2_bink_ui_last_sample = now;
    const auto decision = evaluate_the_sinking_city_2_bink_ui(engine);
    const bool was_active = m_the_sinking_city_2_bink_ui_active.exchange(decision.active, std::memory_order_acq_rel);

    if (was_active == decision.active) {
        return;
    }

    if (decision.active) {
        spdlog::info(
            "[TheSinkingCity2][BinkUI] active=true widget={} player={} url={} initialized={} playing={} paused={}",
            decision.widget.empty() ? "unresolved" : decision.widget,
            decision.player.empty() ? "unresolved" : decision.player,
            decision.url.empty() ? "unresolved" : decision.url,
            decision.initialized.has_value() ? (*decision.initialized ? "true" : "false") : "unresolved",
            decision.playing.has_value() ? (*decision.playing ? "true" : "false") : "unresolved",
            decision.paused.has_value() ? (*decision.paused ? "true" : "false") : "unresolved");
    } else {
        spdlog::info("[TheSinkingCity2][BinkUI] active=false; native overlay routing is idle");
    }
}

void VR::update_halo_electra_cinematic_state(sdk::UGameEngine* engine) {
    (void)engine;

    if (!is_halo_campaign_evolved_executable() ||
        g_framework == nullptr ||
        !g_framework->is_dx12())
    {
        return;
    }

    if (!ensure_halo_electra_native_hooks()) {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    const auto active_player = g_halo_electra_active_player.load(std::memory_order_acquire);

    if (active_player != 0) {
        m_halo_electra_restore_after = {};

        if (!m_halo_electra_cinematic_active.exchange(true, std::memory_order_relaxed)) {
            spdlog::info(
                "[Halo][Electra] renderer-quad=true reason=classified-prerender player={:x} frames={} flushes={}",
                active_player,
                g_halo_electra_present_count.load(std::memory_order_relaxed),
                g_halo_electra_flush_count.load(std::memory_order_relaxed));
        }
        return;
    }

    if (!m_halo_electra_cinematic_active.load(std::memory_order_relaxed)) {
        return;
    }

    constexpr auto RESTORE_DEBOUNCE = std::chrono::milliseconds(750);
    if (m_halo_electra_restore_after.time_since_epoch().count() == 0) {
        m_halo_electra_restore_after = now + RESTORE_DEBOUNCE;
    }

    if (now < m_halo_electra_restore_after) {
        return;
    }

    if (m_halo_electra_cinematic_active.exchange(false, std::memory_order_relaxed)) {
        m_halo_electra_restore_after = {};
        spdlog::info(
            "[Halo][Electra] renderer-quad=false frames={} flushes={}",
            g_halo_electra_present_count.load(std::memory_order_relaxed),
            g_halo_electra_flush_count.load(std::memory_order_relaxed));
    }
}

void VR::set_windrose_meta_ui_2d_state_active(
    std::string_view state_name,
    uintptr_t state_id,
    std::string_view source,
    bool force_2d,
    bool active)
{
    if (m_rendering_method->value() != RenderingMethod::NATIVE_STEREO) {
        return;
    }

    std::scoped_lock _{m_windrose_meta_ui_auto_2d_mtx};

    const std::string key{state_name};
    const std::string source_key{source};

    if (active && force_2d) {
        m_windrose_meta_ui_auto_2d_tokens[state_id] = WindroseMetaUiToken{
            key,
            source_key,
            std::chrono::steady_clock::now()};
        m_windrose_meta_ui_auto_2d_last_state = key;
        m_windrose_meta_ui_auto_2d_last_source = source_key;
        m_windrose_meta_ui_auto_2d_restore_after = {};

        if (!m_windrose_meta_ui_auto_2d_active) {
            m_windrose_meta_ui_auto_2d_previous_mode = m_2d_screen_mode->value();
            m_windrose_meta_ui_auto_2d_active = true;
            spdlog::info(
                "[Windrose][MetaUI2D] active=true previous={} state={} source={} tokens={}",
                m_windrose_meta_ui_auto_2d_previous_mode,
                key,
                source_key,
                m_windrose_meta_ui_auto_2d_tokens.size());
        }

        if (!m_2d_screen_mode->value()) {
            m_2d_screen_mode->value() = true;
        }
        return;
    }

    if (active && !force_2d) {
        // Windrose sends Adventure/NPC/cutscene transitions through the same HFSM path
        // as fullscreen menus. Treat them as a hard boundary so stale menu tokens cannot
        // keep the whole scene forced into 2D after dialogue or cutscene playback.
        if (m_windrose_meta_ui_auto_2d_active || !m_windrose_meta_ui_auto_2d_tokens.empty()) {
            const auto cleared = m_windrose_meta_ui_auto_2d_tokens.size();
            m_windrose_meta_ui_auto_2d_tokens.clear();
            m_windrose_meta_ui_auto_2d_last_state = key;
            m_windrose_meta_ui_auto_2d_last_source = source_key;
            m_windrose_meta_ui_auto_2d_restore_after = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
            ++m_windrose_meta_ui_auto_2d_stale_clears;
            spdlog::info(
                "[Windrose][MetaUI2D] stale clear state={} source={} cleared={} pending_restore_ms=150 stale_clears={}",
                key,
                source_key,
                cleared,
                m_windrose_meta_ui_auto_2d_stale_clears);
        }
        return;
    }

    if (!force_2d) {
        return;
    }

    auto erased = m_windrose_meta_ui_auto_2d_tokens.erase(state_id);
    if (erased == 0 && !key.empty()) {
        for (auto it = m_windrose_meta_ui_auto_2d_tokens.begin(); it != m_windrose_meta_ui_auto_2d_tokens.end(); ++it) {
            if (it->second.name == key && it->second.source == source_key) {
                m_windrose_meta_ui_auto_2d_tokens.erase(it);
                erased = 1;
                break;
            }
        }
    }

    if (m_windrose_meta_ui_auto_2d_tokens.empty()) {
        // Tab switches can emit Exit then Enter in the same tick; defer restore a touch
        // so we do not flap 2D mode while R5 swaps HFSM states.
        m_windrose_meta_ui_auto_2d_restore_after = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
        m_windrose_meta_ui_auto_2d_last_state = key;
        m_windrose_meta_ui_auto_2d_last_source = source_key;
        spdlog::info(
            "[Windrose][MetaUI2D] pending restore state={} source={} erased={}",
            key,
            source_key,
            erased);
    }
}

void VR::update_windrose_meta_ui_auto_2d_mode() {
    std::scoped_lock _{m_windrose_meta_ui_auto_2d_mtx};

    if (!m_windrose_meta_ui_auto_2d_active) {
        return;
    }

    if (!m_windrose_meta_ui_auto_2d_tokens.empty()) {
        if (!m_2d_screen_mode->value()) {
            m_2d_screen_mode->value() = true;
        }
        return;
    }

    if (m_windrose_meta_ui_auto_2d_restore_after.time_since_epoch().count() == 0 ||
        std::chrono::steady_clock::now() < m_windrose_meta_ui_auto_2d_restore_after)
    {
        if (!m_2d_screen_mode->value()) {
            m_2d_screen_mode->value() = true;
        }
        return;
    }

    m_2d_screen_mode->value() = m_windrose_meta_ui_auto_2d_previous_mode;
    spdlog::info(
        "[Windrose][MetaUI2D] active=false restored={} last_state={} last_source={} stale_clears={}",
        m_windrose_meta_ui_auto_2d_previous_mode,
        m_windrose_meta_ui_auto_2d_last_state,
        m_windrose_meta_ui_auto_2d_last_source,
        m_windrose_meta_ui_auto_2d_stale_clears);

    m_windrose_meta_ui_auto_2d_active = false;
    m_windrose_meta_ui_auto_2d_previous_mode = false;
    m_windrose_meta_ui_auto_2d_restore_after = {};
    m_windrose_meta_ui_auto_2d_last_state.clear();
    m_windrose_meta_ui_auto_2d_last_source.clear();
}

void VR::clear_windrose_meta_ui_2d_state(std::string_view reason) {
    std::scoped_lock _{m_windrose_meta_ui_auto_2d_mtx};

    if (!m_windrose_meta_ui_auto_2d_active && m_windrose_meta_ui_auto_2d_tokens.empty()) {
        return;
    }

    const auto cleared = m_windrose_meta_ui_auto_2d_tokens.size();
    m_windrose_meta_ui_auto_2d_tokens.clear();
    m_windrose_meta_ui_auto_2d_restore_after = {};
    m_2d_screen_mode->value() = m_windrose_meta_ui_auto_2d_previous_mode;
    spdlog::info(
        "[Windrose][MetaUI2D] manual clear reason={} restored={} cleared={}",
        std::string{reason},
        m_windrose_meta_ui_auto_2d_previous_mode,
        cleared);

    m_windrose_meta_ui_auto_2d_active = false;
    m_windrose_meta_ui_auto_2d_previous_mode = false;
    m_windrose_meta_ui_auto_2d_last_state.clear();
    m_windrose_meta_ui_auto_2d_last_source.clear();
}

std::string VR::get_windrose_meta_ui_2d_status_text() const {
    std::scoped_lock _{m_windrose_meta_ui_auto_2d_mtx};

    std::ostringstream out;
    out << (m_windrose_meta_ui_auto_2d_active ? "active" : "inactive")
        << " tokens=" << m_windrose_meta_ui_auto_2d_tokens.size();

    if (m_windrose_meta_ui_auto_2d_restore_after.time_since_epoch().count() != 0) {
        const auto now = std::chrono::steady_clock::now();
        if (now < m_windrose_meta_ui_auto_2d_restore_after) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                m_windrose_meta_ui_auto_2d_restore_after - now).count();
            out << " restore_in_ms=" << remaining;
        }
    }

    if (!m_windrose_meta_ui_auto_2d_last_state.empty()) {
        out << " last=" << m_windrose_meta_ui_auto_2d_last_state;
    }

    if (!m_windrose_meta_ui_auto_2d_last_source.empty()) {
        out << " source=" << m_windrose_meta_ui_auto_2d_last_source;
    }

    out << " stale_clears=" << m_windrose_meta_ui_auto_2d_stale_clears;
    return out.str();
}

void VR::update_fullscreen_16x9_camera_compatibility(sdk::UGameEngine* engine) {
    if (!m_compatibility_fullscreen_16x9_cameras->value()) {
        m_fullscreen_16x9_camera_compat = {};
        return;
    }

    constexpr auto camera_poll_interval = std::chrono::milliseconds(100);
    constexpr auto transition_burst_duration = std::chrono::milliseconds(500);
    constexpr auto keepalive_interval = std::chrono::milliseconds(1000);
    const auto now = std::chrono::steady_clock::now();

    auto world = engine != nullptr ? engine->get_world() : nullptr;
    auto gameplay = sdk::UGameplayStatics::get();

    if (world == nullptr || gameplay == nullptr) {
        return;
    }

    auto pc = gameplay->get_player_controller(world, 0);
    if (pc == nullptr) {
        return;
    }

    auto pcm = pc->get_player_camera_manager();
    if (pcm == nullptr) {
        return;
    }

    auto aspect_ratio = m_compatibility_fullscreen_16x9_camera_aspect->value();
    if (!std::isfinite(aspect_ratio) || aspect_ratio <= 0.1f) {
        const auto runtime = get_runtime();
        if (runtime != nullptr && runtime->get_height() > 0) {
            aspect_ratio = (float)runtime->get_width() / (float)runtime->get_height();
        } else {
            aspect_ratio = 16.0f / 9.0f;
        }
    }

    aspect_ratio = std::clamp(aspect_ratio, 0.5f, 4.0f);

    auto& state = m_fullscreen_16x9_camera_compat;
    const bool just_enabled = !state.was_enabled;
    const bool pcm_changed = state.last_pcm != pcm;
    const bool aspect_changed = std::abs(state.last_aspect - aspect_ratio) > 0.001f;
    const bool should_poll_camera =
        just_enabled ||
        pcm_changed ||
        aspect_changed ||
        state.last_camera_poll.time_since_epoch().count() == 0 ||
        now - state.last_camera_poll >= camera_poll_interval ||
        now < state.burst_until;

    sdk::UObject* current_camera = (sdk::UObject*)state.last_camera;
    sdk::UObject* camera_component = (sdk::UObject*)state.last_camera_component;

    if (should_poll_camera) {
        state.last_camera_poll = now;

        if (auto camera = call_object_object_function((sdk::UObject*)pcm, L"GetCurrentCamera"); camera.has_value()) {
            current_camera = *camera;
        } else {
            current_camera = nullptr;
        }

        if (current_camera != nullptr) {
            if (auto component = read_object_property(current_camera, L"CameraComponent"); component.has_value()) {
                camera_component = *component;
            } else {
                camera_component = nullptr;
            }
        } else {
            camera_component = nullptr;
        }
    }

    const bool camera_changed = state.last_camera != current_camera;
    const bool component_changed = state.last_camera_component != camera_component;
    const bool keepalive_due =
        state.last_apply.time_since_epoch().count() == 0 ||
        now - state.last_apply >= keepalive_interval;
    const bool in_transition_burst = now < state.burst_until;

    if (just_enabled || pcm_changed || camera_changed || component_changed || aspect_changed) {
        state.burst_until = now + transition_burst_duration;
    }

    const bool should_apply =
        just_enabled ||
        pcm_changed ||
        camera_changed ||
        component_changed ||
        aspect_changed ||
        in_transition_burst ||
        keepalive_due;

    state.was_enabled = true;
    state.last_pcm = pcm;
    state.last_camera = current_camera;
    state.last_camera_component = camera_component;
    state.last_aspect = aspect_ratio;

    if (!should_apply) {
        return;
    }

    bool wrote_any = false;
    wrote_any |= write_object_bool_property((sdk::UObject*)pcm, L"bUse16_9CamerasAsFullscreen", true);
    wrote_any |= write_object_bool_property((sdk::UObject*)pcm, L"bForceOutputToConstraintXFov", false);
    wrote_any |= write_game_camera_aspect_constraints(pcm, aspect_ratio);

    if (current_camera != nullptr) {
        wrote_any |= write_object_bool_property(current_camera, L"bEnableCameraViewportRemapPPMI", false);

        if (camera_component != nullptr) {
            wrote_any |= write_camera_component_fullscreen_aspect(camera_component, aspect_ratio);
        }
    }

    state.last_apply = now;

    if (is_directive8020_executable_cached()) {
        if (wrote_any &&
            (state.last_log.time_since_epoch().count() == 0 || now - state.last_log >= std::chrono::seconds(5))) {
            state.last_log = now;
            SPDLOG_INFO(
                "[Directive8020][AspectCompat] aspect={:.3f} reason={}{}{}{}{}{} current_camera={} component={}",
                aspect_ratio,
                just_enabled ? "enabled " : "",
                pcm_changed ? "pcm " : "",
                camera_changed ? "camera " : "",
                component_changed ? "component " : "",
                aspect_changed ? "aspect " : "",
                keepalive_due ? "keepalive" : (in_transition_burst ? "burst" : "apply"),
                current_camera != nullptr,
                camera_component != nullptr);
        }
    }

    if (wrote_any) {
        SPDLOG_INFO_ONCE("[Compatibility] Fullscreen 16:9 Cameras active; aspect={:.3f}, camera constraints/remap disabled where available", aspect_ratio);
    } else {
        SPDLOG_WARN_ONCE("[Compatibility] Fullscreen 16:9 Cameras is enabled, but no supported camera/aspect fields were found");
    }
}

void VR::update_prospi_camera_trace_control() {
    if (!is_prospi_executable()) { return; }
    uint32_t keys{};
    if (GetForegroundWindow() == g_framework->get_window() &&
        (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_MENU) & 0x8000)) {
        for (size_t i = 0; i < m_prospi_camera_trace_keys.size(); ++i) {
            const auto key = m_prospi_camera_trace_keys[i].load(std::memory_order_relaxed);
            if (key > 0 && key < 256 && (GetAsyncKeyState(key) & 0x8000)) { keys |= 1u << i; }
        }
    }
    const auto pressed = keys & ~m_prospi_camera_trace_key_edges;
    m_prospi_camera_trace_key_edges = keys;
    if (pressed & 4) {
        m_prospi_camera_trace_requested.store(!m_prospi_camera_trace_requested.load());
    }
    const auto requested = m_prospi_camera_trace_requested.load(std::memory_order_acquire);
    if (!requested) {
        if (m_prospi_camera_trace.active()) { m_prospi_camera_trace.stop(); }
        m_prospi_camera_trace_sampling.reset();
        m_prospi_camera_trace_start_attempted = false;
        m_prospi_camera_trace_markers.store(0);
        return;
    }
    if (!m_prospi_camera_trace_start_attempted) {
        try {
            nlohmann::json options = nlohmann::json::object();
            for (const IModValue& option : m_options) {
                const auto name = option.get_config_name();
                if (name.find("MatchGameFOV") != std::string::npos || name.find("Camera") != std::string::npos ||
                    name == "VR_RenderingMethod" || name == "VR_WorldScale" || name == "VR_DecoupledPitch") {
                    options[name] = option.get();
                }
            }
            const auto exe = utility::get_module_pathw(utility::get_executable());
            const nlohmann::json metadata = {
                {"build", utility::support::current_build_identity()}, {"executable", exe ? utility::narrow(*exe) : "unknown"},
                {"variant", get_prospi_game_variant_name()}, {"rhi", m_is_d3d12 ? "D3D12" : "D3D11"},
                {"runtime", get_runtime()->is_openxr() ? "OpenXR" : "OpenVR"},
                {"stadium", m_prospi_camera_trace_stadium->value()}, {"options", options},
                {"record_only", true},
                {"ball_follow_policy", "Preserve game-authored ball-follow cuts only; never retarget other shots to the ball."},
                {"cache_provenance", "Pre-tick cache may contain the previous assist write. Post-tick and stereo-input observations are separately labelled."}
            };
            const auto detail = m_prospi_camera_trace_detail->value() == 1 ?
                uevr::prospi::trace::Detail::detailed : uevr::prospi::trace::Detail::light;
            if (m_prospi_camera_trace.start(Framework::get_persistent_dir("camera_traces"), metadata.dump(), detail)) {
                m_prospi_camera_trace_start_attempted = true;
                m_prospi_camera_trace_previous_write = false;
                m_prospi_camera_trace_sampling.reset();
                m_prospi_camera_trace_probe.reset();
                spdlog::info("[ProSpiCameraTrace] Record-only session started; no camera settings or calibrations changed");
            } else if (m_prospi_camera_trace.counters().status == uevr::prospi::trace::Status::io_error) {
                m_prospi_camera_trace_start_attempted = true;
            }
        } catch (...) {
            m_prospi_camera_trace_start_attempted = true;
            spdlog::warn("[ProSpiCameraTrace] Could not start recorder; camera assist is unchanged");
        }
    }
    const auto markers = m_prospi_camera_trace_markers.exchange(0) | pressed;
    if (markers & 1) { m_prospi_camera_trace.mark(uevr::prospi::trace::Marker::bad, "manual bad cut", GetCurrentThreadId()); }
    if (markers & 2) { m_prospi_camera_trace.mark(uevr::prospi::trace::Marker::good, "manual good cut", GetCurrentThreadId()); }
}

static bool supports_prospi_automatic_window(const VR& vr) {
    const auto runtime = vr.get_runtime();
    return g_framework && g_framework->is_dx12() && runtime &&
        (runtime->is_openxr() || (runtime->is_openvr() && runtime->ready())) &&
        vr.is_using_native_stereo() && vr.is_hmd_active() && !vr.is_mono_transition_pending() &&
        !vr.is_using_2d_screen() && !vr.is_stereo_emulation_enabled() &&
        !vr.is_splitscreen_compatibility_enabled() && !vr.is_sceneview_compatibility_enabled();
}

void VR::update_prospi_shot_shadows(uevr::prospi::slow_shots::Shot shot, double elapsed_ms) {
    namespace shots = uevr::prospi::slow_shots;
    // Resolve the exact name only at entry/exit, never keep a callable pointer
    // across ticks, and never enqueue a write that could arrive on another cut.
    const auto lookup = [](const wchar_t* name = L"r.Shadow.TexelsPerPixel") -> sdk::IConsoleVariable* {
        auto* manager = sdk::FConsoleManager::get();
        return manager ? static_cast<sdk::IConsoleVariable*>(manager->find(name)) : nullptr;
    };
    const auto read = [&]() -> shots::Binding {
        try {
            if (auto* variable = lookup()) {
                // Initialize the SDK's checked getter before the fallible read.
                (void)variable->GetFloat();
                const auto value = variable->TryGetFloat();
                if (value && std::isfinite(*value)) { return {reinterpret_cast<uintptr_t>(variable), *value}; }
            }
        } catch (...) {}
        return {};
    };
    const auto write = [&](uintptr_t owner, float expected, float target) {
        try {
            auto* variable = lookup();
            if (!variable || reinterpret_cast<uintptr_t>(variable) != owner || variable->TryGetFloat() != expected) { return false; }
            // Constructor priority only. Never override scalability, INI, user or console settings.
            return variable->Set(target == shots::stock ? L"1.27324" : L"0.64", 0) && variable->TryGetFloat() == target;
        } catch (...) { return false; }
    };
    const auto status = m_prospi_shadow_budget.update(shot.rig, elapsed_ms, read, write, shot.scope);
    if (status != m_prospi_shadow_status.load(std::memory_order_relaxed)) {
        m_prospi_shadow_status.store(status, std::memory_order_relaxed);
        SPDLOG_INFO("[ProSpi][ShotShadows] rig={} status={} tick_ms={:.2f}", int(shot.rig), int(status), elapsed_ms);
    }

    const auto pre_rig = status == shots::Status::active && m_matchday.preshadows.load(std::memory_order_relaxed)
        ? shot.rig : shots::Rig::none;
    if (pre_rig == shots::Rig::none && !m_prospi_preshadow_budget.pending()) { return; }
    // Keep the cache allocation, resolution factor and fade endpoint intact.
    // Only move the low end of the stock 8..16 texel fade, never a user override.
    constexpr auto minimum = L"r.Shadow.MinPreShadowResolution";
    const auto read_pre = [&]() -> shots::Binding {
        try {
            if (auto* var = lookup(minimum)) {
                (void)var->GetInt();
                if (auto v = var->TryGetInt()) { return {reinterpret_cast<uintptr_t>(var),float(*v)}; }
            }
        } catch (...) {}
        return {};
    };
    const auto write_pre = [&](uintptr_t owner, float expected, float target) {
        try {
            if (target == 12) {
                if (!m_prospi_shadow_budget.owns(read())) { return false; }
                auto* fade = lookup(L"r.Shadow.PreShadowFadeResolution");
                if (!fade || fade->TryGetInt() != 16) { return false; }
            }
            auto* var = lookup(minimum);
            return var && reinterpret_cast<uintptr_t>(var) == owner && var->TryGetInt() == int(expected) &&
                var->Set(target == 12 ? L"12" : L"8", 0) && var->TryGetInt() == int(target);
        } catch (...) { return false; }
    };
    const auto pre = m_prospi_preshadow_budget.update(pre_rig, elapsed_ms, read_pre, write_pre, shot.scope);
    if (pre != m_matchday.pre_status.load(std::memory_order_relaxed)) {
        m_matchday.pre_status.store(pre, std::memory_order_relaxed);
        SPDLOG_INFO("[ProSpi][Preshadows] rig={} status={} tick_ms={:.2f}",int(pre_rig),int(pre),elapsed_ms);
    }
}

void VR::update_game_fov(uevr::prospi::slow_shots::Shot& shadow_shot) {
    ZoneScopedN("ProSpi/Update game FOV and cut framing");
    uint64_t prospi_cut_epoch{};
    if (m_match_game_fov_prospi_native_focus_guard->value() &&
        m_match_game_fov_prospi_auto_camera_sequencer_mode->value() == 3 && is_prospi_executable()) {
        prospi_cut_epoch = m_prospi_camera_cut_offsets.invalidate();
    }
    auto framing_status = uevr::prospi::framing::Status::not_selected;
    uevr::prospi::focus_guard::Decision native_focus_decision{};
    uevr::prospi::focus_guard::ViewCorrection native_focus_view{};
    uevr::prospi::trace::NativeSource prospi_authored_source{};
    uevr::prospi::trace::native::Layout prospi_native_layout{};
    uevr::prospi::focus_guard::Request prospi_presentation_request{};
    uevr::prospi::repair::Request prospi_framing_repair{};
    utility::ScopeGuard framing_repair_finish{[&] {
        if (!uevr::prospi::repair::candidate(prospi_framing_repair)) { m_prospi_framing_repair.reset(); }
    }};
    bool prospi_presentation{};
    bool prospi_identity_allowed{};
    bool prospi_framing_identity_only{};
    auto prospi_authored_scope = uevr::prospi::focus_guard::AuthoredScope::presentation;
    float native_focus_dolly_before{}, native_focus_lift_before{};
    utility::ScopeGuard native_focus_finish{[&] {
        if (native_focus_decision.status == uevr::prospi::focus_guard::Status::off &&
            m_prospi_native_focus_status.load(std::memory_order_relaxed) == (int32_t)uevr::prospi::focus_guard::Status::off) { return; }
        m_prospi_native_focus_dolly_before.store(native_focus_dolly_before, std::memory_order_relaxed);
        m_prospi_native_focus_dolly_after.store(native_focus_decision.dolly, std::memory_order_relaxed);
        m_prospi_native_focus_lift_before.store(native_focus_lift_before, std::memory_order_relaxed);
        m_prospi_native_focus_lift_after.store(native_focus_decision.lift, std::memory_order_relaxed);
        m_prospi_native_focus_status.store((int32_t)native_focus_decision.status, std::memory_order_relaxed);
    }};
    std::optional<float> framing_base_fov;
    bool celebration_observed{};
    utility::ScopeGuard celebration_finish{[&] {
        if (!celebration_observed) {
            m_prospi_celebration_focus.reset();
            m_prospi_celebration_identity_probe.reset();
        }
    }};
    utility::ScopeGuard framing_status_finish{[&] {
        m_prospi_calibrated_framing_status.store((int32_t)framing_status, std::memory_order_relaxed);
    }};
    std::optional<uevr::prospi::trace::Camera> trace_camera;
    bool trace_camera_available{};
    const auto trace_start = m_prospi_camera_trace.active() ? uevr::prospi::trace::Recorder::clock_ns() : 0;
    // No recorder observer may affect the assist's math, classification, or writes.
    utility::ScopeGuard trace_finish{[&] {
        if (!m_prospi_camera_trace.active()) { return; }
        if (!trace_camera) {
            if (!trace_camera_available) {
                m_prospi_camera_trace.invalidate(0, "camera/MatchGameFOV unavailable", GetCurrentThreadId());
                m_prospi_camera_trace_sampling.reset();
                m_prospi_camera_trace_previous_write = false;
            }
            return;
        }
        const auto elapsed = uevr::prospi::trace::Recorder::clock_ns() - trace_start;
        m_prospi_camera_trace.camera(*trace_camera, GetCurrentThreadId(), (float)elapsed / 1000.0f);
    }};
    struct ProSpiTelephotoPerfTarget {
        float view_distance_scale{1.0f};
        float static_mesh_lod_distance_scale{1.0f};
        int skeletal_mesh_lod_bias{0};
        bool line_mode{false};
    };

    struct ProSpiCrowdVisibilityTarget {
        float view_distance_scale{1.0f};
        float static_mesh_lod_distance_scale{1.0f};
        int skeletal_mesh_lod_bias{0};
        float skeletal_mesh_lod_radius_scale{1.0f};
        bool line_mode{false};
    };

    const auto update_prospi_telephoto_perf_override = [&](bool should_apply, const ProSpiTelephotoPerfTarget& target, bool force = false) {
        const auto restore = [&]() {
            m_prospi_telephoto_perf_pending_valid = false;
            m_prospi_telephoto_perf_target_valid = false;
            m_prospi_telephoto_perf_line_mode = false;

            if (!m_prospi_telephoto_perf_override_applied) {
                m_match_game_fov_prospi_telephoto_perf_active.store(false, std::memory_order_relaxed);
                return;
            }

            set_runtime_cvar_float(L"r.ViewDistanceScale", m_prospi_telephoto_perf_baseline_view_distance_scale);
            set_runtime_cvar_float(L"r.StaticMeshLODDistanceScale", m_prospi_telephoto_perf_baseline_static_mesh_lod_distance_scale);
            set_runtime_cvar_int(L"r.SkeletalMeshLODBias", m_prospi_telephoto_perf_baseline_skeletal_mesh_lod_bias);
            m_prospi_telephoto_perf_override_applied = false;
            m_match_game_fov_prospi_telephoto_perf_active.store(false, std::memory_order_relaxed);
            spdlog::info(
                "[PROSPI_TELEPHOTO_PERF] active=false view_distance={:.2f} static_mesh_lod_scale={:.2f} skeletal_lod_bias={}",
                m_prospi_telephoto_perf_baseline_view_distance_scale,
                m_prospi_telephoto_perf_baseline_static_mesh_lod_distance_scale,
                m_prospi_telephoto_perf_baseline_skeletal_mesh_lod_bias
            );
        };

        if (!is_prospi_executable() ||
            !m_match_game_fov_prospi_telephoto_perf_override->value() ||
            !m_match_game_fov_prospi_runtime_lod_cvar_switching->value()) {
            restore();
            return;
        }

        const auto now = std::chrono::steady_clock::now();
        constexpr auto debounce_window = std::chrono::milliseconds{750};

        if (m_prospi_telephoto_perf_override_applied != should_apply) {
            if (!m_prospi_telephoto_perf_pending_valid ||
                m_prospi_telephoto_perf_pending_state != should_apply)
            {
                m_prospi_telephoto_perf_pending_valid = true;
                m_prospi_telephoto_perf_pending_state = should_apply;
                m_prospi_telephoto_perf_pending_since = now;
            }

            if (!force && now - m_prospi_telephoto_perf_pending_since < debounce_window) {
                return;
            }
        } else {
            m_prospi_telephoto_perf_pending_valid = false;
        }

        if (!should_apply) {
            restore();
            return;
        }

        if (!m_prospi_telephoto_perf_baselines_valid) {
            m_prospi_telephoto_perf_baseline_view_distance_scale = get_runtime_cvar_float(L"r.ViewDistanceScale").value_or(1.0f);
            m_prospi_telephoto_perf_baseline_static_mesh_lod_distance_scale = get_runtime_cvar_float(L"r.StaticMeshLODDistanceScale").value_or(1.0f);
            m_prospi_telephoto_perf_baseline_skeletal_mesh_lod_bias = get_runtime_cvar_int(L"r.SkeletalMeshLODBias").value_or(0);
            m_prospi_telephoto_perf_baselines_valid = true;
        }

        const auto target_view_distance_scale = std::clamp(target.view_distance_scale, 0.10f, 2.0f);
        const auto target_static_mesh_lod_distance_scale = std::clamp(target.static_mesh_lod_distance_scale, 0.10f, 4.0f);
        const auto target_skeletal_mesh_lod_bias = std::clamp(target.skeletal_mesh_lod_bias, 0, 4);
        const auto target_changed =
            !m_prospi_telephoto_perf_target_valid ||
            std::abs(m_prospi_telephoto_perf_target_view_distance_scale - target_view_distance_scale) > 0.001f ||
            std::abs(m_prospi_telephoto_perf_target_static_mesh_lod_distance_scale - target_static_mesh_lod_distance_scale) > 0.001f ||
            m_prospi_telephoto_perf_target_skeletal_mesh_lod_bias != target_skeletal_mesh_lod_bias ||
            m_prospi_telephoto_perf_line_mode != target.line_mode;

        if (!m_prospi_telephoto_perf_override_applied || target_changed || force) {
            set_runtime_cvar_float(L"r.ViewDistanceScale", target_view_distance_scale);
            set_runtime_cvar_float(L"r.StaticMeshLODDistanceScale", target_static_mesh_lod_distance_scale);
            set_runtime_cvar_int(L"r.SkeletalMeshLODBias", target_skeletal_mesh_lod_bias);

            spdlog::info(
                "[PROSPI_TELEPHOTO_PERF] active=true mode={} view_distance={:.2f} static_mesh_lod_scale={:.2f} skeletal_lod_bias={}",
                target.line_mode ? "line" : "telephoto",
                target_view_distance_scale,
                target_static_mesh_lod_distance_scale,
                target_skeletal_mesh_lod_bias
            );

            m_prospi_telephoto_perf_target_valid = true;
            m_prospi_telephoto_perf_target_view_distance_scale = target_view_distance_scale;
            m_prospi_telephoto_perf_target_static_mesh_lod_distance_scale = target_static_mesh_lod_distance_scale;
            m_prospi_telephoto_perf_target_skeletal_mesh_lod_bias = target_skeletal_mesh_lod_bias;
            m_prospi_telephoto_perf_line_mode = target.line_mode;
        }

        m_prospi_telephoto_perf_override_applied = true;
        m_match_game_fov_prospi_telephoto_perf_active.store(true, std::memory_order_relaxed);
    };

    const auto update_prospi_crowd_visibility_guard = [&](bool should_apply, const ProSpiCrowdVisibilityTarget& target, bool force = false) {
        const auto restore = [&]() {
            m_prospi_crowd_visibility_target_valid = false;
            m_prospi_crowd_visibility_hold_until = {};

            if (!m_prospi_crowd_visibility_applied) {
                m_match_game_fov_prospi_crowd_visibility_active.store(false, std::memory_order_relaxed);
                return;
            }

            if (m_prospi_crowd_visibility_baseline_view_distance_valid) {
                set_runtime_cvar_float(L"r.ViewDistanceScale", m_prospi_crowd_visibility_baseline_view_distance_scale);
            }

            if (m_prospi_crowd_visibility_baseline_static_mesh_lod_valid) {
                set_runtime_cvar_float(L"r.StaticMeshLODDistanceScale", m_prospi_crowd_visibility_baseline_static_mesh_lod_distance_scale);
            }

            if (m_prospi_crowd_visibility_baseline_skeletal_lod_bias_valid) {
                set_runtime_cvar_int(L"r.SkeletalMeshLODBias", m_prospi_crowd_visibility_baseline_skeletal_mesh_lod_bias);
            }

            if (m_prospi_crowd_visibility_baseline_skeletal_radius_valid) {
                set_runtime_cvar_float(L"r.SkeletalMeshLODRadiusScale", m_prospi_crowd_visibility_baseline_skeletal_mesh_lod_radius_scale);
            }

            if (m_prospi_crowd_visibility_baseline_fov_affects_hlod_valid) {
                set_runtime_cvar_int(L"r.ViewDistanceScale.FieldOfViewAffectsHLOD", m_prospi_crowd_visibility_baseline_fov_affects_hlod);
            }

            m_prospi_crowd_visibility_applied = false;
            m_prospi_crowd_visibility_baselines_valid = false;
            m_match_game_fov_prospi_crowd_visibility_active.store(false, std::memory_order_relaxed);
            spdlog::info(
                "[PROSPI_CROWD_GUARD] active=false view_distance={} static_mesh_lod={} skeletal_lod_bias={} skeletal_radius={} fov_affects_hlod={}",
                m_prospi_crowd_visibility_baseline_view_distance_valid ? std::format("{:.2f}", m_prospi_crowd_visibility_baseline_view_distance_scale) : "missing",
                m_prospi_crowd_visibility_baseline_static_mesh_lod_valid ? std::format("{:.2f}", m_prospi_crowd_visibility_baseline_static_mesh_lod_distance_scale) : "missing",
                m_prospi_crowd_visibility_baseline_skeletal_lod_bias_valid ? std::format("{}", m_prospi_crowd_visibility_baseline_skeletal_mesh_lod_bias) : "missing",
                m_prospi_crowd_visibility_baseline_skeletal_radius_valid ? std::format("{:.2f}", m_prospi_crowd_visibility_baseline_skeletal_mesh_lod_radius_scale) : "missing",
                m_prospi_crowd_visibility_baseline_fov_affects_hlod_valid ? std::format("{}", m_prospi_crowd_visibility_baseline_fov_affects_hlod) : "missing");
        };

        if (!is_prospi_executable() || !m_match_game_fov_prospi_crowd_visibility_guard->value()) {
            restore();
            return;
        }

        if (!should_apply) {
            restore();
            return;
        }

        if (!m_prospi_crowd_visibility_baselines_valid) {
            if (const auto value = get_runtime_cvar_float(L"r.ViewDistanceScale"); value.has_value()) {
                m_prospi_crowd_visibility_baseline_view_distance_scale = *value;
                m_prospi_crowd_visibility_baseline_view_distance_valid = true;
            } else {
                m_prospi_crowd_visibility_baseline_view_distance_valid = false;
            }

            if (const auto value = get_runtime_cvar_float(L"r.StaticMeshLODDistanceScale"); value.has_value()) {
                m_prospi_crowd_visibility_baseline_static_mesh_lod_distance_scale = *value;
                m_prospi_crowd_visibility_baseline_static_mesh_lod_valid = true;
            } else {
                m_prospi_crowd_visibility_baseline_static_mesh_lod_valid = false;
            }

            if (const auto value = get_runtime_cvar_int(L"r.SkeletalMeshLODBias"); value.has_value()) {
                m_prospi_crowd_visibility_baseline_skeletal_mesh_lod_bias = *value;
                m_prospi_crowd_visibility_baseline_skeletal_lod_bias_valid = true;
            } else {
                m_prospi_crowd_visibility_baseline_skeletal_lod_bias_valid = false;
            }

            if (const auto value = get_runtime_cvar_float(L"r.SkeletalMeshLODRadiusScale"); value.has_value()) {
                m_prospi_crowd_visibility_baseline_skeletal_mesh_lod_radius_scale = *value;
                m_prospi_crowd_visibility_baseline_skeletal_radius_valid = true;
            } else {
                m_prospi_crowd_visibility_baseline_skeletal_radius_valid = false;
            }

            if (const auto value = get_runtime_cvar_int(L"r.ViewDistanceScale.FieldOfViewAffectsHLOD"); value.has_value()) {
                m_prospi_crowd_visibility_baseline_fov_affects_hlod = *value;
                m_prospi_crowd_visibility_baseline_fov_affects_hlod_valid = true;
            } else {
                m_prospi_crowd_visibility_baseline_fov_affects_hlod_valid = false;
            }

            m_prospi_crowd_visibility_baselines_valid = true;
        }

        const auto target_view_distance_scale = std::clamp(target.view_distance_scale, 0.10f, 4.0f);
        const auto target_static_mesh_lod_distance_scale = std::clamp(target.static_mesh_lod_distance_scale, 0.10f, 4.0f);
        const auto target_skeletal_mesh_lod_bias = std::clamp(target.skeletal_mesh_lod_bias, 0, 4);
        const auto target_skeletal_mesh_lod_radius_scale = std::clamp(target.skeletal_mesh_lod_radius_scale, 0.25f, 8.0f);
        const auto target_changed =
            !m_prospi_crowd_visibility_target_valid ||
            std::abs(m_prospi_crowd_visibility_target_view_distance_scale - target_view_distance_scale) > 0.001f ||
            std::abs(m_prospi_crowd_visibility_target_static_mesh_lod_distance_scale - target_static_mesh_lod_distance_scale) > 0.001f ||
            m_prospi_crowd_visibility_target_skeletal_mesh_lod_bias != target_skeletal_mesh_lod_bias ||
            std::abs(m_prospi_crowd_visibility_target_skeletal_mesh_lod_radius_scale - target_skeletal_mesh_lod_radius_scale) > 0.001f ||
            m_prospi_crowd_visibility_target_line_mode != target.line_mode;

        if (!m_prospi_crowd_visibility_applied || target_changed || force) {
            const auto view_distance_set = set_runtime_cvar_float(L"r.ViewDistanceScale", target_view_distance_scale);
            const auto static_mesh_lod_set = set_runtime_cvar_float(L"r.StaticMeshLODDistanceScale", target_static_mesh_lod_distance_scale);
            const auto skeletal_lod_bias_set = set_runtime_cvar_int(L"r.SkeletalMeshLODBias", target_skeletal_mesh_lod_bias);
            const auto skeletal_radius_set = set_runtime_cvar_float(L"r.SkeletalMeshLODRadiusScale", target_skeletal_mesh_lod_radius_scale);
            const auto fov_affects_hlod_set = set_runtime_cvar_int(L"r.ViewDistanceScale.FieldOfViewAffectsHLOD", 0);

            spdlog::info(
                "[PROSPI_CROWD_GUARD] active=true mode={} view_distance={:.2f}({}) static_mesh_lod_scale={:.2f}({}) skeletal_lod_bias={}({}) skeletal_radius={:.2f}({}) fov_affects_hlod=0({})",
                target.line_mode ? "line" : "telephoto",
                target_view_distance_scale,
                view_distance_set ? "set" : "missing",
                target_static_mesh_lod_distance_scale,
                static_mesh_lod_set ? "set" : "missing",
                target_skeletal_mesh_lod_bias,
                skeletal_lod_bias_set ? "set" : "missing",
                target_skeletal_mesh_lod_radius_scale,
                skeletal_radius_set ? "set" : "missing",
                fov_affects_hlod_set ? "set" : "missing");

            m_prospi_crowd_visibility_target_valid = true;
            m_prospi_crowd_visibility_target_view_distance_scale = target_view_distance_scale;
            m_prospi_crowd_visibility_target_static_mesh_lod_distance_scale = target_static_mesh_lod_distance_scale;
            m_prospi_crowd_visibility_target_skeletal_mesh_lod_bias = target_skeletal_mesh_lod_bias;
            m_prospi_crowd_visibility_target_skeletal_mesh_lod_radius_scale = target_skeletal_mesh_lod_radius_scale;
            m_prospi_crowd_visibility_target_line_mode = target.line_mode;
        }

        m_prospi_crowd_visibility_applied = true;
        m_match_game_fov_prospi_crowd_visibility_active.store(true, std::memory_order_relaxed);
    };

    struct ProSpiCrowdCullingTriageCVar {
        std::wstring_view name{};
        bool is_int{true};
        int int_value{0};
        float float_value{0.0f};
    };

    const auto update_prospi_crowd_culling_triage = [&](bool should_apply, int32_t requested_mode, bool force = false) {
        auto restore = [&](bool clear_timers = true) {
            if (clear_timers) {
                m_prospi_crowd_culling_triage_hold_until = {};
                m_prospi_crowd_culling_triage_next_cycle = {};
            }

            if (!m_prospi_crowd_culling_triage_applied) {
                m_prospi_crowd_culling_triage_active.store(false, std::memory_order_relaxed);
                m_prospi_crowd_culling_triage_mode_active.store(0, std::memory_order_relaxed);
                return;
            }

            int restored_count = 0;
            int missing_count = 0;

            for (const auto& [name, baseline] : m_prospi_crowd_culling_triage_baselines) {
                if (!baseline.valid) {
                    ++missing_count;
                    continue;
                }

                const auto restored = baseline.is_int
                    ? set_runtime_cvar_int(name, baseline.int_value)
                    : set_runtime_cvar_float(name, baseline.float_value);

                if (restored) {
                    ++restored_count;
                } else {
                    ++missing_count;
                }
            }

            spdlog::info(
                "[PROSPI_CROWD_TRIAGE] active=false previous_mode={} restored={} missing={}",
                get_prospi_crowd_culling_triage_mode_name(m_prospi_crowd_culling_triage_last_mode),
                restored_count,
                missing_count);

            m_prospi_crowd_culling_triage_baselines.clear();
            m_prospi_crowd_culling_triage_applied = false;
            m_prospi_crowd_culling_triage_last_mode = 0;
            m_prospi_crowd_culling_triage_active.store(false, std::memory_order_relaxed);
            m_prospi_crowd_culling_triage_mode_active.store(0, std::memory_order_relaxed);
            m_prospi_crowd_culling_triage_set_count.store(restored_count, std::memory_order_relaxed);
            m_prospi_crowd_culling_triage_missing_count.store(missing_count, std::memory_order_relaxed);
        };

        if (!is_prospi_executable() || !m_match_game_fov_prospi_crowd_culling_triage->value()) {
            restore();
            return;
        }

        auto mode = std::clamp(requested_mode, 0, (int32_t)::ProSpiCrowdCullingTriageMode::CombinedSafe);

        if (!should_apply) {
            restore();
            return;
        }

        const auto triage_now = std::chrono::steady_clock::now();

        if (m_match_game_fov_prospi_crowd_culling_triage_auto_cycle->value()) {
            const auto cycle_seconds = std::clamp(m_match_game_fov_prospi_crowd_culling_triage_cycle_seconds->value(), 1.0f, 10.0f);

            if (m_prospi_crowd_culling_triage_next_cycle.time_since_epoch().count() == 0 ||
                triage_now >= m_prospi_crowd_culling_triage_next_cycle) {
                mode = m_prospi_crowd_culling_triage_last_mode + 1;

                if (mode <= 0 || mode > (int32_t)::ProSpiCrowdCullingTriageMode::CombinedSafe) {
                    mode = (int32_t)::ProSpiCrowdCullingTriageMode::OcclusionQueries;
                }

                m_match_game_fov_prospi_crowd_culling_triage_mode->value() = mode;
                m_prospi_crowd_culling_triage_next_cycle =
                    triage_now + std::chrono::milliseconds{(int64_t)std::lround(cycle_seconds * 1000.0f)};
            }
        } else {
            m_prospi_crowd_culling_triage_next_cycle = {};
        }

        if (mode == (int32_t)::ProSpiCrowdCullingTriageMode::Off) {
            restore();
            return;
        }

        if (m_prospi_crowd_culling_triage_applied &&
            m_prospi_crowd_culling_triage_last_mode == mode &&
            !force) {
            m_prospi_crowd_culling_triage_active.store(true, std::memory_order_relaxed);
            m_prospi_crowd_culling_triage_mode_active.store(mode, std::memory_order_relaxed);
            return;
        }

        if (m_prospi_crowd_culling_triage_applied) {
            restore(false);
        }

        auto remember_baseline = [&](std::wstring_view name, bool is_int) {
            const auto key = std::wstring{name};

            if (m_prospi_crowd_culling_triage_baselines.find(key) != m_prospi_crowd_culling_triage_baselines.end()) {
                return;
            }

            ProSpiCrowdCullingTriageBaseline baseline{};
            baseline.is_int = is_int;

            if (is_int) {
                if (const auto value = get_runtime_cvar_int(name); value.has_value()) {
                    baseline.valid = true;
                    baseline.int_value = *value;
                }
            } else {
                if (const auto value = get_runtime_cvar_float(name); value.has_value()) {
                    baseline.valid = true;
                    baseline.float_value = *value;
                }
            }

            m_prospi_crowd_culling_triage_baselines.emplace(std::move(key), baseline);
        };

        int set_count = 0;
        int missing_count = 0;

        auto apply_target = [&](const ProSpiCrowdCullingTriageCVar& target) {
            remember_baseline(target.name, target.is_int);
            const auto set = target.is_int
                ? set_runtime_cvar_int(target.name, target.int_value)
                : set_runtime_cvar_float(target.name, target.float_value);

            if (set) {
                ++set_count;
            } else {
                ++missing_count;
            }
        };

        auto apply_targets = [&](std::initializer_list<ProSpiCrowdCullingTriageCVar> targets) {
            for (const auto& target : targets) {
                apply_target(target);
            }
        };

        switch ((::ProSpiCrowdCullingTriageMode)mode) {
        case ::ProSpiCrowdCullingTriageMode::OcclusionQueries:
            apply_targets({
                {L"r.AllowOcclusionQueries", true, 0, 0.0f},
            });
            break;
        case ::ProSpiCrowdCullingTriageMode::HZBOcclusion:
            apply_targets({
                {L"r.HZBOcclusion", true, 0, 0.0f},
            });
            break;
        case ::ProSpiCrowdCullingTriageMode::PrecomputedVisibility:
            apply_targets({
                {L"r.AllowPrecomputedVisibility", true, 0, 0.0f},
            });
            break;
        case ::ProSpiCrowdCullingTriageMode::CullDistance:
            apply_targets({
                {L"r.CullDistanceScale", false, 0, 10.0f},
                {L"r.ViewDistanceScale", false, 0, 2.0f},
                {L"r.ViewDistanceScale.FieldOfViewAffectsHLOD", true, 0, 0.0f},
            });
            break;
        case ::ProSpiCrowdCullingTriageMode::FoliageCulling:
            apply_targets({
                {L"foliage.CullDistanceScale", false, 0, 10.0f},
                {L"foliage.ForceLOD", true, 0, 0.0f},
                {L"grass.CullDistanceScale", false, 0, 10.0f},
            });
            break;
        case ::ProSpiCrowdCullingTriageMode::InstanceCulling:
            apply_targets({
                {L"r.InstanceCulling", true, 0, 0.0f},
                {L"r.InstanceCulling.OcclusionCull", true, 0, 0.0f},
                {L"r.InstanceCulling.DrawParamsGPUCulling", true, 0, 0.0f},
            });
            break;
        case ::ProSpiCrowdCullingTriageMode::CombinedSafe:
            apply_targets({
                {L"r.AllowOcclusionQueries", true, 0, 0.0f},
                {L"r.HZBOcclusion", true, 0, 0.0f},
                {L"r.AllowPrecomputedVisibility", true, 0, 0.0f},
                {L"r.CullDistanceScale", false, 0, 10.0f},
                {L"r.ViewDistanceScale", false, 0, 2.0f},
                {L"r.StaticMeshLODDistanceScale", false, 0, 0.50f},
                {L"r.SkeletalMeshLODBias", true, 0, 0.0f},
                {L"r.SkeletalMeshLODRadiusScale", false, 0, 2.0f},
                {L"r.ViewDistanceScale.FieldOfViewAffectsHLOD", true, 0, 0.0f},
                {L"foliage.CullDistanceScale", false, 0, 10.0f},
                {L"grass.CullDistanceScale", false, 0, 10.0f},
            });
            break;
        case ::ProSpiCrowdCullingTriageMode::Off:
        default:
            restore();
            return;
        }

        m_prospi_crowd_culling_triage_applied = true;
        m_prospi_crowd_culling_triage_last_mode = mode;
        m_prospi_crowd_culling_triage_active.store(true, std::memory_order_relaxed);
        m_prospi_crowd_culling_triage_mode_active.store(mode, std::memory_order_relaxed);
        m_prospi_crowd_culling_triage_set_count.store(set_count, std::memory_order_relaxed);
        m_prospi_crowd_culling_triage_missing_count.store(missing_count, std::memory_order_relaxed);

        spdlog::info(
            "[PROSPI_CROWD_TRIAGE] active=true mode={} set={} missing={}",
            get_prospi_crowd_culling_triage_mode_name(mode),
            set_count,
            missing_count);
    };

    static constexpr uintptr_t PROSPI_LINE_MESH_INTERSECTION_ACTIVE_OFFSET = 0x2d0;

    const auto reset_prospi_line_mesh_writable_cache = [&]() {
        m_prospi_spectator_line_mesh_writable_object = nullptr;
        m_prospi_spectator_line_mesh_writable_checked = false;
        m_prospi_spectator_line_mesh_writable = false;
    };

    const auto prospi_line_mesh_active_is_writable = [&](sdk::UObject* object) {
        if (!is_valid_uobject_basic(object)) {
            return false;
        }

        if (m_prospi_spectator_line_mesh_writable_object != object) {
            m_prospi_spectator_line_mesh_writable_object = object;
            m_prospi_spectator_line_mesh_writable_checked = false;
            m_prospi_spectator_line_mesh_writable = false;
        }

        if (!m_prospi_spectator_line_mesh_writable_checked) {
            const auto ptr = (uint8_t*)object + PROSPI_LINE_MESH_INTERSECTION_ACTIVE_OFFSET;
            m_prospi_spectator_line_mesh_writable = is_memory_writable(ptr, sizeof(uint8_t));
            m_prospi_spectator_line_mesh_writable_checked = true;

            spdlog::info(
                "[PROSPI_LINE_MESH] writable_check line=0x{:x} writable={}",
                (uintptr_t)object,
                m_prospi_spectator_line_mesh_writable);
        }

        return m_prospi_spectator_line_mesh_writable;
    };

    const auto write_prospi_line_mesh_active = [&](sdk::UObject* object, uint8_t value) {
        if (!prospi_line_mesh_active_is_writable(object)) {
            return false;
        }

        const auto ptr = (uint8_t*)object + PROSPI_LINE_MESH_INTERSECTION_ACTIVE_OFFSET;
        if (IsBadReadPtr(ptr, sizeof(uint8_t))) {
            reset_prospi_line_mesh_writable_cache();
            return false;
        }

        *ptr = value;
        return true;
    };

    const auto restore_prospi_line_mesh_freeze = [&]() {
        if (!m_prospi_spectator_line_mesh_freeze_applied) {
            return std::pair{0, 0};
        }

        int restored_count = 0;
        int missing_count = 0;
        const auto object = m_prospi_spectator_line_mesh_freeze_object;

        if (m_prospi_spectator_line_mesh_original_active_valid && is_valid_uobject_basic(object)) {
            if (write_prospi_line_mesh_active(object, m_prospi_spectator_line_mesh_original_active)) {
                ++restored_count;
                m_prospi_spectator_line_mesh_active_value.store((int32_t)m_prospi_spectator_line_mesh_original_active, std::memory_order_relaxed);
            } else {
                ++missing_count;
            }
        } else {
            ++missing_count;
        }

        spdlog::info(
            "[PROSPI_LINE_MESH] freeze=false line=0x{:x} restored={} missing={}",
            (uintptr_t)object,
            restored_count,
            missing_count);

        m_prospi_spectator_line_mesh_freeze_applied = false;
        m_prospi_spectator_line_mesh_freeze_object = nullptr;
        m_prospi_spectator_line_mesh_original_active = 0;
        m_prospi_spectator_line_mesh_original_active_valid = false;
        reset_prospi_line_mesh_writable_cache();
        return std::pair{restored_count, missing_count};
    };

    const auto restore_prospi_spectator_mesh_triage = [&]() {
        int restored_count = 0;
        int missing_count = 0;

        const auto line_restore = restore_prospi_line_mesh_freeze();
        restored_count += line_restore.first;
        missing_count += line_restore.second;

        auto restore_float = [&](std::wstring_view name, bool valid, float value) {
            if (!valid) {
                return;
            }

            if (write_object_float_property(m_prospi_spectator_mesh_baseline.mesh, name, value)) {
                ++restored_count;
            } else {
                ++missing_count;
            }
        };

        auto restore_bool = [&](std::wstring_view name, bool valid, bool value) {
            if (!valid) {
                return;
            }

            if (write_object_bool_property(m_prospi_spectator_mesh_baseline.mesh, name, value)) {
                ++restored_count;
            } else {
                ++missing_count;
            }
        };

        const auto had_applied = m_prospi_spectator_mesh_applied;
        if (had_applied && is_valid_uobject_basic(m_prospi_spectator_mesh_baseline.mesh)) {
            restore_float(L"BoundsScale", m_prospi_spectator_mesh_baseline.bounds_scale_valid, m_prospi_spectator_mesh_baseline.bounds_scale);
            restore_float(L"LDMaxDrawDistance", m_prospi_spectator_mesh_baseline.ld_max_draw_distance_valid, m_prospi_spectator_mesh_baseline.ld_max_draw_distance);
            restore_float(L"CachedMaxDrawDistance", m_prospi_spectator_mesh_baseline.cached_max_draw_distance_valid, m_prospi_spectator_mesh_baseline.cached_max_draw_distance);
            restore_float(L"MinDrawDistance", m_prospi_spectator_mesh_baseline.min_draw_distance_valid, m_prospi_spectator_mesh_baseline.min_draw_distance);
            restore_bool(L"bNeverDistanceCull", m_prospi_spectator_mesh_baseline.never_distance_cull_valid, m_prospi_spectator_mesh_baseline.never_distance_cull);
            restore_bool(L"bAllowCullDistanceVolume", m_prospi_spectator_mesh_baseline.allow_cull_distance_volume_valid, m_prospi_spectator_mesh_baseline.allow_cull_distance_volume);
            restore_bool(L"bVisible", m_prospi_spectator_mesh_baseline.visible_valid, m_prospi_spectator_mesh_baseline.visible);
            restore_bool(L"bHiddenInGame", m_prospi_spectator_mesh_baseline.hidden_in_game_valid, m_prospi_spectator_mesh_baseline.hidden_in_game);
        }

        if (had_applied) {
            spdlog::info(
                "[PROSPI_SPECTATOR_MESH] active=false restored={} missing={}",
                restored_count,
                missing_count);
        }

        m_prospi_spectator_mesh_baseline = {};
        m_prospi_spectator_mesh_applied = false;
        m_prospi_spectator_mesh_last_inflate_bounds = false;
        m_prospi_spectator_mesh_last_disable_distance_cull = false;
        m_prospi_spectator_mesh_last_force_visibility = false;
        m_prospi_spectator_mesh_last_bounds_scale = 1.0f;
        m_prospi_spectator_material_last_override = false;
        m_prospi_spectator_material_last_alpha = 1.0f;
        m_prospi_spectator_material_last_fade = 1.0f;
        m_prospi_spectator_material_last_lod = 0.0f;
        m_prospi_spectator_mesh_applied_status.store(false, std::memory_order_relaxed);
        m_prospi_spectator_mesh_write_count.store(restored_count, std::memory_order_relaxed);
        m_prospi_spectator_mesh_missing_count.store(missing_count, std::memory_order_relaxed);
        m_prospi_spectator_line_mesh_write_count.store(line_restore.first, std::memory_order_relaxed);
        m_prospi_spectator_line_mesh_missing_count.store(line_restore.second, std::memory_order_relaxed);
        m_prospi_spectator_material_param_attempt_count.store(0, std::memory_order_relaxed);
        m_prospi_spectator_material_param_write_count.store(0, std::memory_order_relaxed);
        reset_prospi_line_mesh_writable_cache();
    };

    const auto scan_prospi_spectator_mesh = [&](bool force_log = false) {
        sdk::UObject* controller = nullptr;
        sdk::UObject* mesh_component = nullptr;
        sdk::UObject* line_mesh_intersection = nullptr;
        std::vector<sdk::UObject*> material_objects{};
        int32_t assets_count = -1;
        int32_t materials_count = -1;
        int32_t motion_count = -1;
        int32_t spectator_mesh_present = -1;
        int32_t line_active = -1;
        int32_t line_offset = -1;

        if (const auto objects = sdk::FUObjectArray::get(); objects != nullptr) {
            const auto object_count = std::clamp(objects->get_object_count(), 0, 2'000'000);

            for (int32_t i = 0; i < object_count; ++i) {
                const auto item = objects->get_object(i);
                if (item == nullptr) {
                    continue;
                }

                const auto object = (sdk::UObject*)item->get_object();
                if (!is_valid_uobject_basic(object)) {
                    continue;
                }

                if ((object->get_object_flags() & 0x10) != 0) { // RF_ClassDefaultObject
                    continue;
                }

                if (!is_prospi_runtime_spectator_controller(object)) {
                    continue;
                }

                controller = object;

                if (const auto mesh = read_object_property(object, L"MeshComponent"); mesh.has_value() && is_valid_uobject_basic(*mesh)) {
                    mesh_component = *mesh;
                }

                if (const auto line = read_object_property(object, L"LineMeshIntersection");
                    line.has_value() && is_prospi_runtime_line_mesh_intersection(*line)) {
                    line_mesh_intersection = *line;
                    line_offset = -2; // reflected property
                }

                if (line_mesh_intersection == nullptr) {
                    for (const auto offset : {0x40ull, 0x70ull}) {
                        const auto line = read_object_pointer_at(object, offset);
                        if (line.has_value() && is_prospi_runtime_line_mesh_intersection(*line)) {
                            line_mesh_intersection = *line;
                            line_offset = (int32_t)offset;
                            break;
                        }
                    }
                }

                break;
            }

            if (mesh_component == nullptr) {
                for (int32_t i = 0; i < object_count; ++i) {
                    const auto item = objects->get_object(i);
                    if (item == nullptr) {
                        continue;
                    }

                    const auto object = (sdk::UObject*)item->get_object();
                    if (!is_valid_uobject_basic(object)) {
                        continue;
                    }

                    if ((object->get_object_flags() & 0x10) != 0) {
                        continue;
                    }

                    if (is_prospi_runtime_spectator_mesh_component(object)) {
                        mesh_component = object;
                        break;
                    }
                }
            }

            if (material_objects.empty()) {
                for (int32_t i = 0; i < object_count; ++i) {
                    const auto item = objects->get_object(i);
                    if (item == nullptr) {
                        continue;
                    }

                    const auto object = (sdk::UObject*)item->get_object();
                    if (!is_valid_uobject_basic(object)) {
                        continue;
                    }

                    if ((object->get_object_flags() & 0x10) != 0) {
                        continue;
                    }

                    if (is_prospi_runtime_spectator_material(object)) {
                        material_objects.emplace_back(object);
                        if (material_objects.size() >= 16) {
                            break;
                        }
                    }
                }
            }

            if (line_mesh_intersection == nullptr) {
                for (int32_t i = 0; i < object_count; ++i) {
                    const auto item = objects->get_object(i);
                    if (item == nullptr) {
                        continue;
                    }

                    const auto object = (sdk::UObject*)item->get_object();
                    if (!is_valid_uobject_basic(object)) {
                        continue;
                    }

                    if ((object->get_object_flags() & 0x10) != 0) {
                        continue;
                    }

                    if (is_prospi_runtime_line_mesh_intersection(object)) {
                        line_mesh_intersection = object;
                        line_offset = -3; // object-array fallback
                        break;
                    }
                }
            }
        }

        if (is_valid_uobject_basic(controller)) {
            assets_count = read_object_array_count_property(controller, L"Assets").value_or(-1);
            materials_count = read_object_array_count_property(controller, L"Materials").value_or(-1);
            auto controller_materials = read_object_array_object_property(controller, L"Materials", 16);
            if (!controller_materials.empty()) {
                material_objects = std::move(controller_materials);
            }
        }

        if (is_valid_uobject_basic(mesh_component)) {
            motion_count = read_object_array_count_property(mesh_component, L"MotionArray").value_or(-1);
            spectator_mesh_present = read_object_property(mesh_component, L"SpectatorMesh").has_value() ? 1 : 0;
        }

        if (is_valid_uobject_basic(line_mesh_intersection)) {
            line_active = read_object_byte_at(line_mesh_intersection, PROSPI_LINE_MESH_INTERSECTION_ACTIVE_OFFSET).value_or(-1);
        }

        const auto old_controller = m_prospi_spectator_controller;
        const auto old_mesh = m_prospi_spectator_mesh_component;
        const auto old_line = m_prospi_spectator_line_mesh_intersection;
        const auto old_assets = m_prospi_spectator_mesh_assets_count.load(std::memory_order_relaxed);
        const auto old_materials = m_prospi_spectator_mesh_materials_count.load(std::memory_order_relaxed);
        const auto old_motion = m_prospi_spectator_mesh_motion_count.load(std::memory_order_relaxed);
        const auto old_spectator_mesh = m_prospi_spectator_mesh_spectator_mesh_present.load(std::memory_order_relaxed);
        const auto old_line_active = m_prospi_spectator_line_mesh_active_value.load(std::memory_order_relaxed);
        const auto old_material_object_count = (int32_t)m_prospi_spectator_materials.size();

        m_prospi_spectator_controller = controller;
        m_prospi_spectator_mesh_component = mesh_component;
        m_prospi_spectator_line_mesh_intersection = line_mesh_intersection;
        m_prospi_spectator_materials = std::move(material_objects);
        if (old_line != line_mesh_intersection) {
            reset_prospi_line_mesh_writable_cache();
        }
        m_prospi_spectator_mesh_found.store(mesh_component != nullptr || line_mesh_intersection != nullptr || !m_prospi_spectator_materials.empty(), std::memory_order_relaxed);
        m_prospi_spectator_controller_address.store((uintptr_t)controller, std::memory_order_relaxed);
        m_prospi_spectator_mesh_address.store((uintptr_t)mesh_component, std::memory_order_relaxed);
        m_prospi_spectator_line_mesh_address.store((uintptr_t)line_mesh_intersection, std::memory_order_relaxed);
        m_prospi_spectator_line_mesh_active_value.store(line_active, std::memory_order_relaxed);
        m_prospi_spectator_mesh_assets_count.store(assets_count, std::memory_order_relaxed);
        m_prospi_spectator_mesh_materials_count.store(materials_count, std::memory_order_relaxed);
        m_prospi_spectator_mesh_motion_count.store(motion_count, std::memory_order_relaxed);
        m_prospi_spectator_mesh_spectator_mesh_present.store(spectator_mesh_present, std::memory_order_relaxed);
        m_prospi_spectator_mesh_scan_count.fetch_add(1, std::memory_order_relaxed);

        const auto changed =
            old_controller != controller ||
            old_mesh != mesh_component ||
            old_line != line_mesh_intersection ||
            old_assets != assets_count ||
            old_materials != materials_count ||
            old_material_object_count != (int32_t)m_prospi_spectator_materials.size() ||
            old_motion != motion_count ||
            old_spectator_mesh != spectator_mesh_present ||
            old_line_active != line_active;

        if (changed || force_log) {
            spdlog::info(
                "[PROSPI_SPECTATOR_MESH] scan controller=0x{:x} mesh=0x{:x} line=0x{:x} line_active={} line_src={} assets={} materials={} spectator_mesh={} motion_array={} controller_name={} mesh_name={} line_name={}",
                (uintptr_t)controller,
                (uintptr_t)mesh_component,
                (uintptr_t)line_mesh_intersection,
                line_active,
                line_offset,
                assets_count,
                materials_count,
                spectator_mesh_present,
                motion_count,
                get_log_object_name(controller),
                get_log_object_name(mesh_component),
                get_log_object_name(line_mesh_intersection));

            for (size_t i = 0; i < m_prospi_spectator_materials.size() && i < 6; ++i) {
                const auto material = m_prospi_spectator_materials[i];
                const auto parent = read_object_property(material, L"Parent").value_or(nullptr);
                spdlog::info(
                    "[PROSPI_SPECTATOR_MATERIAL] index={} material={} parent={}",
                    i,
                    get_log_object_name(material),
                    get_log_object_name(parent));
            }
        }
    };

    const auto update_prospi_spectator_mesh_triage = [&](bool force_scan = false, bool force_disable = false) {
        if (force_disable || !is_prospi_executable() || !m_match_game_fov_prospi_spectator_mesh_triage->value()) {
            restore_prospi_spectator_mesh_triage();
            m_prospi_spectator_mesh_next_scan = {};
            m_prospi_spectator_mesh_found.store(false, std::memory_order_relaxed);
            m_prospi_spectator_controller_address.store(0, std::memory_order_relaxed);
            m_prospi_spectator_mesh_address.store(0, std::memory_order_relaxed);
            m_prospi_spectator_line_mesh_address.store(0, std::memory_order_relaxed);
            m_prospi_spectator_line_mesh_active_value.store(-1, std::memory_order_relaxed);
            reset_prospi_line_mesh_writable_cache();
            return;
        }

        const auto now = std::chrono::steady_clock::now();
        const auto refresh_requested = m_prospi_spectator_mesh_refresh_requested.exchange(false, std::memory_order_relaxed);
        const auto auto_refresh = m_match_game_fov_prospi_spectator_mesh_triage_auto_refresh->value();
        const auto has_scan_state = m_prospi_spectator_mesh_next_scan.time_since_epoch().count() != 0;
        const auto missing_resolved_targets =
            !is_valid_uobject_basic(m_prospi_spectator_mesh_component) &&
            !is_valid_uobject_basic(m_prospi_spectator_line_mesh_intersection) &&
            m_prospi_spectator_materials.empty();
        const auto scan_due =
            force_scan ||
            refresh_requested ||
            !has_scan_state ||
            (auto_refresh && (missing_resolved_targets || now >= m_prospi_spectator_mesh_next_scan));

        if (scan_due) {
            scan_prospi_spectator_mesh(force_scan || refresh_requested);
            m_prospi_spectator_mesh_next_scan = now + std::chrono::milliseconds{1500};
        }

        const auto mesh = m_prospi_spectator_mesh_component;
        const auto line_mesh = m_prospi_spectator_line_mesh_intersection;
        const auto has_mesh = is_valid_uobject_basic(mesh);
        const auto has_line_mesh = is_valid_uobject_basic(line_mesh);
        const auto has_materials = !m_prospi_spectator_materials.empty();

        if (!has_mesh && !has_line_mesh && !has_materials) {
            restore_prospi_spectator_mesh_triage();
            return;
        }

        const auto line_mesh_freeze = m_match_game_fov_prospi_spectator_line_mesh_freeze->value();
        const auto material_override = m_match_game_fov_prospi_spectator_material_override->value();
        const auto alpha_value = std::clamp(m_match_game_fov_prospi_spectator_material_alpha->value(), 0.0f, 4.0f);
        const auto fade_value = std::clamp(m_match_game_fov_prospi_spectator_material_fade->value(), 0.0f, 4.0f);
        const auto lod_value = std::clamp(m_match_game_fov_prospi_spectator_material_lod->value(), -4.0f, 4.0f);

        if (!line_mesh_freeze) {
            const auto line_restore = restore_prospi_line_mesh_freeze();
            if (line_restore.first != 0 || line_restore.second != 0) {
                m_prospi_spectator_line_mesh_write_count.store(line_restore.first, std::memory_order_relaxed);
                m_prospi_spectator_line_mesh_missing_count.store(line_restore.second, std::memory_order_relaxed);
            }
        } else if (has_line_mesh) {
            auto active_value = read_object_byte_at(line_mesh, PROSPI_LINE_MESH_INTERSECTION_ACTIVE_OFFSET);
            if (active_value.has_value()) {
                if (!m_prospi_spectator_line_mesh_freeze_applied ||
                    m_prospi_spectator_line_mesh_freeze_object != line_mesh) {
                    restore_prospi_line_mesh_freeze();
                    m_prospi_spectator_line_mesh_freeze_object = line_mesh;
                    m_prospi_spectator_line_mesh_original_active = *active_value;
                    m_prospi_spectator_line_mesh_original_active_valid = true;
                    m_prospi_spectator_line_mesh_freeze_applied = true;
                    spdlog::info(
                        "[PROSPI_LINE_MESH] freeze=true line=0x{:x} original_active={} name={}",
                        (uintptr_t)line_mesh,
                        (int)*active_value,
                        get_log_object_name(line_mesh));
                }

                if (*active_value != 0 || refresh_requested || force_scan) {
                    const auto wrote = write_prospi_line_mesh_active(line_mesh, 0);
                    m_prospi_spectator_line_mesh_write_count.fetch_add(wrote ? 1 : 0, std::memory_order_relaxed);
                    m_prospi_spectator_line_mesh_missing_count.fetch_add(wrote ? 0 : 1, std::memory_order_relaxed);
                    m_prospi_spectator_line_mesh_active_value.store(wrote ? 0 : (int32_t)*active_value, std::memory_order_relaxed);
                    m_prospi_spectator_mesh_applied_status.store(wrote, std::memory_order_relaxed);
                }
            } else {
                m_prospi_spectator_line_mesh_active_value.store(-1, std::memory_order_relaxed);
                m_prospi_spectator_line_mesh_missing_count.fetch_add(1, std::memory_order_relaxed);
            }
        } else {
            restore_prospi_line_mesh_freeze();
            m_prospi_spectator_line_mesh_active_value.store(-1, std::memory_order_relaxed);
            reset_prospi_line_mesh_writable_cache();
        }

        if (!material_override) {
            // The old bounds/distance/visibility experiments were not the ProSpi culprit.
            // Leave this panel as a low-frequency resolver plus the old LineMeshIntersection gate test.
            if (!line_mesh_freeze) {
                restore_prospi_spectator_mesh_triage();
            }
            m_prospi_spectator_mesh_found.store(has_mesh || has_line_mesh || has_materials, std::memory_order_relaxed);
            m_prospi_spectator_mesh_applied_status.store(
                m_prospi_spectator_line_mesh_freeze_applied,
                std::memory_order_relaxed);
            return;
        }

        const auto target_changed =
            !m_prospi_spectator_material_last_override ||
            m_prospi_spectator_mesh_baseline.mesh != mesh ||
            std::abs(m_prospi_spectator_material_last_alpha - alpha_value) > 0.001f ||
            std::abs(m_prospi_spectator_material_last_fade - fade_value) > 0.001f ||
            std::abs(m_prospi_spectator_material_last_lod - lod_value) > 0.001f;

        if (!target_changed && !refresh_requested && !force_scan) {
            m_prospi_spectator_mesh_found.store(has_mesh || has_line_mesh || has_materials, std::memory_order_relaxed);
            m_prospi_spectator_mesh_applied_status.store(
                m_prospi_spectator_material_param_write_count.load(std::memory_order_relaxed) > 0 ||
                    m_prospi_spectator_line_mesh_freeze_applied,
                std::memory_order_relaxed);
            return;
        }

        if (!line_mesh_freeze) {
            restore_prospi_spectator_mesh_triage();
        }

        static constexpr std::wstring_view alpha_params[] = {
            L"Alpha",
            L"Opacity",
            L"InstanceAlpha",
            L"SpectatorAlpha",
            L"ViewAlpha",
            L"Visibility",
        };
        static constexpr std::wstring_view fade_params[] = {
            L"Fade",
            L"FadeAlpha",
            L"DistanceFade",
            L"ViewFade",
            L"SpectatorFade",
        };
        static constexpr std::wstring_view lod_params[] = {
            L"LOD",
            L"Lod",
            L"SpectatorLOD",
            L"SpectatorLod",
            L"InstanceLOD",
            L"InstanceLod",
        };

        int attempt_count = 0;
        int write_count = 0;

        const auto apply_param_set = [&](sdk::UObject* material, const auto& params, float value) {
            for (const auto name : params) {
                ++attempt_count;
                if (call_material_instance_set_scalar_parameter(material, name, value)) {
                    ++write_count;
                }
            }
        };

        for (const auto material : m_prospi_spectator_materials) {
            if (!is_valid_uobject_basic(material) || !object_or_class_name_contains(material, L"MaterialInstanceDynamic")) {
                continue;
            }

            apply_param_set(material, alpha_params, alpha_value);
            apply_param_set(material, fade_params, fade_value);
            apply_param_set(material, lod_params, lod_value);
        }

        m_prospi_spectator_mesh_baseline.mesh = mesh;
        m_prospi_spectator_material_last_override = true;
        m_prospi_spectator_material_last_alpha = alpha_value;
        m_prospi_spectator_material_last_fade = fade_value;
        m_prospi_spectator_material_last_lod = lod_value;
        m_prospi_spectator_mesh_found.store(has_mesh || has_line_mesh || has_materials, std::memory_order_relaxed);
        m_prospi_spectator_mesh_applied_status.store(write_count > 0, std::memory_order_relaxed);
        m_prospi_spectator_mesh_write_count.store(write_count, std::memory_order_relaxed);
        m_prospi_spectator_mesh_missing_count.store(std::max(0, attempt_count - write_count), std::memory_order_relaxed);
        m_prospi_spectator_material_param_attempt_count.store(attempt_count, std::memory_order_relaxed);
        m_prospi_spectator_material_param_write_count.store(write_count, std::memory_order_relaxed);

        spdlog::info(
            "[PROSPI_SPECTATOR_MATERIAL] override=true materials={} alpha={:.2f} fade={:.2f} lod={:.2f} attempts={} calls={}",
            m_prospi_spectator_materials.size(),
            alpha_value,
            fade_value,
            lod_value,
            attempt_count,
            write_count);
    };
    const auto update_prospi_camera_safety_state = [&](
        bool active,
        ProSpiCameraSafetyZone zone = ProSpiCameraSafetyZone::None,
        float min_z = 0.0f,
        float predicted_z = 0.0f,
        float up_offset = 0.0f,
        float dolly_before = 0.0f,
        float dolly_after = 0.0f,
        const std::string& camera_id = {},
        ProSpiCameraPreset preset = ProSpiCameraPreset::None) {
        const auto zone_i = (int32_t)zone;
        if (trace_camera) {
            trace_camera->safety_active = active;
            trace_camera->zone = zone_i;
            trace_camera->safety_min_z = min_z;
            trace_camera->safety_predicted_z = predicted_z;
            trace_camera->safety_up = up_offset;
            trace_camera->dolly_before = dolly_before;
            trace_camera->dolly_after = dolly_after;
        }
        m_prospi_camera_safety_active.store(active, std::memory_order_relaxed);
        m_prospi_camera_safety_zone.store(zone_i, std::memory_order_relaxed);
        m_prospi_camera_safety_min_z.store(min_z, std::memory_order_relaxed);
        m_prospi_camera_safety_predicted_z.store(predicted_z, std::memory_order_relaxed);
        m_prospi_camera_safety_up_offset.store(up_offset, std::memory_order_relaxed);
        m_prospi_camera_safety_dolly_before.store(dolly_before, std::memory_order_relaxed);
        m_prospi_camera_safety_dolly_after.store(dolly_after, std::memory_order_relaxed);

        if (active != m_prospi_camera_safety_logged_active || zone_i != m_prospi_camera_safety_logged_zone) {
            spdlog::info(
                "[PROSPI_CAMERA_SAFETY] active={} zone={} camera={} preset={} min_z={:.1f} predicted_z={:.1f} up={:.1f} dolly={:.1f}->{:.1f}",
                active,
                get_prospi_camera_safety_zone_name(zone_i),
                camera_id.empty() ? "None" : camera_id,
                get_prospi_camera_preset_name(preset),
                min_z,
                predicted_z,
                up_offset,
                dolly_before,
                dolly_after);
            m_prospi_camera_safety_logged_active = active;
            m_prospi_camera_safety_logged_zone = zone_i;
        }
    };

    const auto update_prospi_auto_camera_sequencer_state = [&](
        bool active,
        ProSpiCameraSafetyZone zone = ProSpiCameraSafetyZone::None,
        ProSpiPlayCameraMode play_mode = ProSpiPlayCameraMode::Unknown,
        ProSpiAutoCameraSource source = ProSpiAutoCameraSource::None,
        float dolly_before = 0.0f,
        float dolly_after = 0.0f,
        float fov_before = 0.0f,
        float fov_after = 0.0f,
        float confidence = 0.0f,
        const std::string& camera_id = {},
        const std::string& match_label = {},
        ProSpiCameraPreset preset = ProSpiCameraPreset::None,
        float raw_camera_fov = 0.0f) {
        const auto zone_i = (int32_t)zone;
        const auto play_mode_i = (int32_t)play_mode;
        const auto source_i = (int32_t)source;
        if (trace_camera) {
            trace_camera->sequencer_active = active;
            trace_camera->play_mode = play_mode_i;
            trace_camera->source = source_i;
            trace_camera->confidence = confidence;
        }
        m_prospi_auto_camera_sequencer_active.store(active, std::memory_order_relaxed);
        m_prospi_auto_camera_sequencer_zone.store(zone_i, std::memory_order_relaxed);
        m_prospi_auto_camera_sequencer_dolly_before.store(dolly_before, std::memory_order_relaxed);
        m_prospi_auto_camera_sequencer_dolly_after.store(dolly_after, std::memory_order_relaxed);
        m_prospi_auto_camera_sequencer_play_mode.store(play_mode_i, std::memory_order_relaxed);
        m_prospi_auto_camera_sequencer_source.store(source_i, std::memory_order_relaxed);
        m_prospi_auto_camera_sequencer_fov_before.store(fov_before, std::memory_order_relaxed);
        m_prospi_auto_camera_sequencer_fov_after.store(fov_after, std::memory_order_relaxed);
        m_prospi_auto_camera_sequencer_confidence.store(confidence, std::memory_order_relaxed);
        {
            std::scoped_lock _{m_prospi_auto_camera_sequencer_mtx};
            m_prospi_auto_camera_sequencer_match_label = match_label;
        }

        const auto now = std::chrono::steady_clock::now();
        const auto state_changed = active != m_prospi_auto_camera_sequencer_logged_active ||
            zone_i != m_prospi_auto_camera_sequencer_logged_zone;
        const auto camera_changed = camera_id != m_prospi_auto_camera_sequencer_logged_camera_id;
        const auto first_log = m_prospi_auto_camera_sequencer_last_log_time.time_since_epoch().count() == 0;
        const auto state_log_due = state_changed &&
            (first_log || now - m_prospi_auto_camera_sequencer_last_log_time >= std::chrono::seconds{2});
        const auto camera_log_due = camera_changed &&
            (first_log ||
             now - m_prospi_auto_camera_sequencer_last_log_time >= std::chrono::seconds{5});

        if (state_log_due || camera_log_due) {
            spdlog::info(
                "[PROSPI_AUTO_SEQUENCER] active={} source={} mode={} zone={} camera={} match={} confidence={:.2f} preset={} raw_fov={:.2f} fov={:.1f}->{:.1f} dolly={:.1f}->{:.1f}",
                active,
                get_prospi_auto_camera_source_name(source_i),
                get_prospi_play_camera_mode_name(play_mode_i),
                get_prospi_camera_safety_zone_name(zone_i),
                camera_id.empty() ? "None" : camera_id,
                match_label.empty() ? "None" : match_label,
                confidence,
                get_prospi_camera_preset_name(preset),
                raw_camera_fov,
                fov_before,
                fov_after,
                dolly_before,
                dolly_after);

            m_prospi_auto_camera_sequencer_logged_active = active;
            m_prospi_auto_camera_sequencer_logged_zone = zone_i;
            m_prospi_auto_camera_sequencer_logged_camera_id = camera_id;
            m_prospi_auto_camera_sequencer_last_log_time = now;
        }
    };

    const auto reset_prospi_state = [&]() {
        update_prospi_spectator_mesh_triage(false, true);
        update_prospi_crowd_culling_triage(false, 0, true);
        update_prospi_crowd_visibility_guard(false, {}, true);
        update_prospi_telephoto_perf_override(false, {}, true);
        update_prospi_camera_safety_state(false);
        update_prospi_auto_camera_sequencer_state(false);
        m_match_game_fov_prospi_preset.store((int32_t)ProSpiCameraPreset::None, std::memory_order_relaxed);
        m_match_game_fov_prospi_actual_min_active.store(0.0f, std::memory_order_relaxed);
        m_match_game_fov_prospi_calibration_applied.store(false, std::memory_order_relaxed);
        m_match_game_fov_prospi_calibration_dolly_distance_active.store(0.0f, std::memory_order_relaxed);
        m_match_game_fov_prospi_calibration_multiplier_active.store(1.0f, std::memory_order_relaxed);
        m_match_game_fov_prospi_calibration_actual_min_active.store(0.0f, std::memory_order_relaxed);
        m_match_game_fov_prospi_tv_override_active.store(false, std::memory_order_relaxed);
        m_match_game_fov_prospi_auto_dolly_distance_active.store(0.0f, std::memory_order_relaxed);
        m_match_game_fov_prospi_telephoto_perf_active.store(false, std::memory_order_relaxed);
        m_match_game_fov_prospi_crowd_visibility_active.store(false, std::memory_order_relaxed);
        m_match_game_fov_read_only_camera_active.store(false, std::memory_order_relaxed);
        m_match_game_fov_would_write_game_camera.store(false, std::memory_order_relaxed);
        m_match_game_fov_camera_cut_stabilizer_active.store(false, std::memory_order_relaxed);
        m_match_game_fov_camera_cut_stabilizer_remaining_ms.store(0, std::memory_order_relaxed);
        m_match_game_fov_generic_camera_preset_applied.store(false, std::memory_order_relaxed);
        m_match_game_fov_generic_camera_tracking_active.store(false, std::memory_order_relaxed);
        m_prospi_cut_cadence_guard_until_ms.store(0, std::memory_order_relaxed);

        std::scoped_lock _{m_prospi_camera_calibration_mtx};
        m_prospi_current_camera_id.clear();
        m_prospi_sticky_preset_valid = false;
        m_prospi_sticky_preset = (int32_t)ProSpiCameraPreset::None;
        m_prospi_sticky_location = {};
        m_prospi_sticky_rotation = {};
        m_prospi_sticky_raw_fov = 0.0f;
        m_prospi_sticky_calibration_valid = false;
        m_prospi_sticky_camera_id.clear();
        m_prospi_line_telephoto_perf_hold_until = {};
        m_prospi_crowd_visibility_hold_until = {};
        m_prospi_auto_camera_sequencer_logged_active = false;
        m_prospi_auto_camera_sequencer_logged_zone = 0;
        m_prospi_auto_camera_sequencer_logged_camera_id.clear();
        m_prospi_auto_camera_sequencer_last_camera_id.clear();
        m_prospi_auto_camera_sequencer_last_log_time = {};
        m_prospi_auto_camera_sequencer_last_zone = 0;
        m_prospi_auto_camera_sequencer_last_play_mode = 0;
        m_prospi_auto_camera_sequencer_last_dolly = 0.0f;
        m_prospi_auto_camera_sequencer_last_valid = false;
        m_prospi_camera_return_timeline.reset();
        m_prospi_auto_camera_sequencer_last_ball_follow_time = {};
        m_prospi_auto_camera_observation_valid = false;
        m_prospi_auto_camera_observation_location = {};
        m_prospi_auto_camera_observation_rotation = {};
        m_prospi_auto_camera_observation_raw_fov = 0.0f;
        m_prospi_auto_camera_observation_time = {};
        m_prospi_cutscene_segment_active = false;
        m_prospi_cutscene_segment_focus_distance = 0.0f;
        m_prospi_cutscene_segment_safety_zone = (int32_t)ProSpiCameraSafetyZone::None;
        m_prospi_cutscene_segment_started_at = {};
        {
            std::scoped_lock seq_lock{m_prospi_auto_camera_sequencer_mtx};
            m_prospi_auto_camera_sequencer_match_label.clear();
        }

        {
            std::scoped_lock generic_lock{m_generic_camera_preset_mtx};
            m_current_game_camera_id.clear();
            m_active_generic_camera_preset = {};
        }

        m_camera_cut_state = {};

        m_prospi_last_recorded_camera_id.clear();
        m_prospi_last_recorded_preset = (int32_t)ProSpiCameraPreset::None;
        m_prospi_last_recorded_location = {};
        m_prospi_last_recorded_rotation = {};
        m_prospi_last_recorded_raw_fov = 0.0f;
        m_prospi_last_recorded_time = {};
    };

    if (!m_match_game_fov->value()) {
        m_game_fov_valid.store(false, std::memory_order_relaxed);
        m_game_fov_raw.store(0.0f, std::memory_order_relaxed);
        m_game_fov_dolly_offset.store(0.0f, std::memory_order_relaxed);
        reset_prospi_state();
        return;
    }

    auto engine = sdk::UEngine::get();
    auto world = engine != nullptr ? engine->get_world() : nullptr;
    auto gameplay = sdk::UGameplayStatics::get();

    if (world == nullptr || gameplay == nullptr) {
        m_game_fov_valid.store(false, std::memory_order_relaxed);
        reset_prospi_state();
        return;
    }

    auto pc = gameplay->get_player_controller(world, 0);
    if (pc == nullptr) {
        m_game_fov_valid.store(false, std::memory_order_relaxed);
        reset_prospi_state();
        return;
    }

    auto pcm = pc->get_player_camera_manager();
    if (pcm == nullptr) {
        m_game_fov_valid.store(false, std::memory_order_relaxed);
        reset_prospi_state();
        return;
    }

    auto fov = read_game_fov(pcm);
    if (!fov.has_value()) {
        m_game_fov_valid.store(false, std::memory_order_relaxed);
        m_game_fov_raw.store(0.0f, std::memory_order_relaxed);
        m_game_fov_dolly_offset.store(0.0f, std::memory_order_relaxed);
        reset_prospi_state();
        return;
    }

    if (!std::isfinite(*fov) || *fov <= 0.01f || *fov >= 179.0f) {
        m_game_fov_valid.store(false, std::memory_order_relaxed);
        m_game_fov_raw.store(0.0f, std::memory_order_relaxed);
        m_game_fov_dolly_offset.store(0.0f, std::memory_order_relaxed);
        reset_prospi_state();
        return;
    }

    const auto raw_fov = *fov;
    m_game_fov_raw.store(raw_fov, std::memory_order_relaxed);

    auto game_fov_for_matching = raw_fov;
    auto active_fov_multiplier = std::clamp(m_match_game_fov_multiplier->value(), 0.1f, 3.0f);
    const auto base_dolly_distance = std::clamp(m_match_game_fov_dolly_distance->value(), 10.0f, 50000.0f);
    auto active_dolly_distance = base_dolly_distance;
    auto effective_fov = raw_fov * active_fov_multiplier;
    if (!std::isfinite(effective_fov)) {
        m_game_fov_valid.store(false, std::memory_order_relaxed);
        m_game_fov_dolly_offset.store(0.0f, std::memory_order_relaxed);
        reset_prospi_state();
        return;
    }

    auto projection_min_fov = m_match_game_fov_min_enabled->value() ? m_match_game_fov_min->value() : 5.0f;
    const auto prospi_actual_min_fov = std::clamp(m_match_game_fov_prospi_actual_min->value(), 5.0f, 175.0f);
    auto prospi_preset = ProSpiCameraPreset::None;
    auto active_prospi_actual_min_fov = 0.0f;
    auto wrote_prospi_fov = false;
    auto wants_game_fov_write = false;
    auto deferred_game_fov_write = raw_fov;
    auto prospi_calibration_applied = false;
    auto prospi_tv_override_applied = false;
    auto generic_camera_preset_applied = false;
    auto read_only_camera_for_frame = m_match_game_fov_read_only_camera->value();
    const auto camera_cut_stabilizer_enabled = m_match_game_fov_camera_cut_stabilizer->value();
    const auto generic_camera_presets_tracking_enabled =
        m_match_game_fov_dolly->value() &&
        m_match_game_fov_generic_camera_presets->value();
    const auto generic_camera_presets_apply_enabled =
        generic_camera_presets_tracking_enabled &&
        m_match_game_fov_generic_camera_presets_auto_apply->value();
    const auto should_track_generic_camera = camera_cut_stabilizer_enabled || generic_camera_presets_tracking_enabled;
    const char* prospi_dolly_source = "Base";
    std::string prospi_camera_id{};
    std::optional<ProSpiCameraPreset> prospi_calibration_preset{};

    const auto is_prospi = is_prospi_executable();
    const auto is_ebaseball_pro_spirit = is_prospi && is_ebaseball_pro_spirit_variant();
    const auto location = read_game_camera_location(pcm);
    const auto rotation = read_game_camera_rotation(pcm);
    const bool guarded_dugout_camera = is_prospi && m_match_game_fov_prospi_auto_camera_sequencer->value() &&
        uevr::prospi::focus_guard::keep_dugout_field_floor(
        m_match_game_fov_prospi_native_focus_guard->value(), m_match_game_fov_prospi_auto_camera_sequencer_mode->value(),
        m_match_game_fov_prospi_camera_safety_field_rule->value(),
        location && rotation && is_prospi_dugout_celebration_tracking_camera(*location, *rotation, raw_fov) &&
        uevr::prospi::focus_guard::close_rig({
            .camera = {{location->x, location->y, location->z}, {rotation->x, rotation->y, rotation->z}, raw_fov, 0, 0, true},
            .zone = (int32_t)ProSpiCameraSafetyZone::FieldFloor, .close_camera = true,
        }));
    const uevr::prospi::celebration::Gates celebration_gates{
        .mode = m_match_game_fov_prospi_auto_camera_sequencer_mode->value(),
        .prospi = is_prospi, .dolly = m_match_game_fov_dolly->value(),
        .sequencer = m_match_game_fov_prospi_auto_camera_sequencer->value(),
        .safety = m_match_game_fov_prospi_camera_safety_guard->value() &&
            !m_match_game_fov_prospi_actual_clamp->value() && !camera_cut_stabilizer_enabled &&
            !m_match_game_fov_prospi_camera_safety_baseline_rule->value() && !generic_camera_presets_apply_enabled &&
            m_match_game_fov_prospi_camera_safety_dolly_cap_strength->value() == 1.0f,
        .field_floor = m_match_game_fov_prospi_camera_safety_field_rule->value() &&
            (!m_match_game_fov_prospi_camera_safety_stand_rule->value() ||
             guarded_dugout_camera ||
             (location && std::abs(location->x) < std::clamp(m_match_game_fov_prospi_camera_safety_stand_x_min->value(), 0.0f, 10000.0f))) &&
            (!m_match_game_fov_prospi_camera_safety_outfield_rule->value() ||
             (location && location->y > std::clamp(m_match_game_fov_prospi_camera_safety_outfield_y_max->value(), -20000.0f, 5000.0f))),
        .legacy_cinematic = m_match_game_fov_prospi_cinematic_camera_assist->value(),
        .decoupled_pitch = is_decoupled_pitch_enabled(),
    };
    const uevr::prospi::framing::Pose celebration_pose = location && rotation ?
        uevr::prospi::framing::Pose{{location->x, location->y, location->z},
            {rotation->x, rotation->y, rotation->z}, raw_fov} : uevr::prospi::framing::Pose{};
    const auto celebration_available = uevr::prospi::celebration::signed_safety({
        .gates = celebration_gates, .camera = celebration_pose,
        .forward = m_camera_forward_offset->value(), .right = m_camera_right_offset->value(),
        .up = m_camera_up_offset->value(), .floor = m_match_game_fov_prospi_camera_safety_field_min_z->value(),
        .max_lift = m_match_game_fov_prospi_camera_safety_max_up_offset->value(), .field_zone = true,
    }).accepted;
    uevr::prospi::trace::SamplingDecision trace_sampling{};
    if (trace_start != 0 && is_prospi && location && rotation) {
        const uevr::prospi::trace::Pose pose{{location->x, location->y, location->z},
            {rotation->x, rotation->y, rotation->z}, raw_fov, 0, 0, true};
        trace_camera_available = uevr::prospi::trace::valid_pose(pose);
        trace_sampling = m_prospi_camera_trace_sampling.observe(pose, (uintptr_t)world, (uintptr_t)pcm,
            m_rendering_method->value(), trace_start, m_prospi_camera_trace.detail(),
            m_prospi_camera_trace.take_capture_request());
    }
    if (trace_sampling.capture) {
        auto& c = trace_camera.emplace();
        c.input.location = {location->x, location->y, location->z};
        c.input.rotation = {rotation->x, rotation->y, rotation->z};
        c.input.fov = raw_fov; c.input.valid = true;
        c.frame_cut_observed = true; c.frame_inferred_cut = trace_sampling.inferred_cut;
        c.world = (uintptr_t)world; c.camera_manager = (uintptr_t)pcm;
        c.focus_before = active_dolly_distance;
        c.camera_forward = m_camera_forward_offset->value();
        c.camera_right = m_camera_right_offset->value();
        c.camera_up = m_camera_up_offset->value();
        c.safety_max_up = m_match_game_fov_prospi_camera_safety_max_up_offset->value();
        c.smoothing = m_match_game_fov_prospi_auto_camera_sequencer_smoothing->value();
        c.mode = m_match_game_fov_prospi_auto_camera_sequencer_mode->value();
        c.rendering_method = m_rendering_method->value();
        c.dolly_enabled = m_match_game_fov_dolly->value();
        c.native_focus_guard_enabled = m_match_game_fov_prospi_native_focus_guard->value();
        c.stabilizer = camera_cut_stabilizer_enabled;
        c.previous_update_wrote_fov = m_prospi_camera_trace_previous_write;
        c.provenance = uevr::prospi::trace::Provenance::pre_tick_cache;
        if (!m_prospi_camera_trace_probe.capture(pcm, c)) { m_prospi_camera_trace.probe_failed(); }
        else { c.native_source = m_prospi_camera_trace_probe.capture_native((uintptr_t)pcm); }
    }
    utility::ScopeGuard trace_camera_finish{[&] {
        m_prospi_camera_trace_previous_write = wrote_prospi_fov;
        if (!trace_camera) { return; }
        auto& c = *trace_camera;
        c.framing_status = (int32_t)framing_status;
        uevr::prospi::trace::copy_text(c.id, prospi_camera_id);
        uevr::prospi::trace::copy_text(c.dolly_source, prospi_dolly_source);
        c.preset = (int32_t)prospi_preset;
        c.effective_fov = effective_fov; c.min_fov = projection_min_fov;
        c.multiplier = active_fov_multiplier; c.focus_after = active_dolly_distance;
        c.calibration_applied = prospi_calibration_applied;
        c.segment_latch = m_prospi_cutscene_segment_active;
        c.wrote_fov = wrote_prospi_fov;
    }};
    GameCameraSample camera_sample{};
    if (should_track_generic_camera && location.has_value() && rotation.has_value()) {
        camera_sample.valid = true;
        camera_sample.player_camera_manager = reinterpret_cast<uintptr_t>(pcm);
        camera_sample.raw_fov = raw_fov;
        camera_sample.timestamp = std::chrono::steady_clock::now();
        camera_sample.location = *location;
        camera_sample.rotation = *rotation;
        camera_sample.camera_id = build_generic_camera_preset_id(*location, *rotation, raw_fov);
        {
            std::scoped_lock _{m_generic_camera_preset_mtx};
            m_current_game_camera_id = camera_sample.camera_id;
        }

        m_match_game_fov_generic_camera_tracking_active.store(true, std::memory_order_relaxed);
    } else if (m_match_game_fov_generic_camera_tracking_active.exchange(false, std::memory_order_relaxed)) {
        std::scoped_lock _{m_generic_camera_preset_mtx};
        m_current_game_camera_id.clear();
    }

    if (location.has_value() && rotation.has_value()) {
        prospi_camera_id = build_camera_calibration_id(*location, *rotation);
        {
            std::scoped_lock _{m_prospi_camera_calibration_mtx};
            m_prospi_current_camera_id = prospi_camera_id;
        }

        if (m_match_game_fov_prospi_camera_calibration_auto->value()) {
            std::scoped_lock _{m_prospi_camera_calibration_mtx};
            if (const auto it = m_prospi_camera_calibrations.find(prospi_camera_id); it != m_prospi_camera_calibrations.end()) {
                const auto saved_min_fov = std::clamp(it->second.actual_min_fov, 5.0f, 175.0f);
                if (is_prospi) {
                    active_prospi_actual_min_fov = saved_min_fov;
                } else if (m_match_game_fov_min_enabled->value()) {
                    projection_min_fov = saved_min_fov;
                }

                active_fov_multiplier = std::clamp(it->second.projection_multiplier, 0.1f, 3.0f);
                active_dolly_distance = std::clamp(it->second.dolly_distance, 10.0f, 50000.0f);
                prospi_calibration_applied = true;
                prospi_calibration_preset = prospi_preset_from_name(it->second.preset_name);
                prospi_dolly_source = "Calibration";
            }
        }
    } else {
        std::scoped_lock _{m_prospi_camera_calibration_mtx};
        m_prospi_current_camera_id.clear();
    }

    if (is_prospi && location.has_value() && rotation.has_value()) {
        const auto classified_prospi_preset = classify_prospi_camera_preset(*location, *rotation, raw_fov);
        prospi_preset = classified_prospi_preset;

        if (m_prospi_sticky_preset_valid &&
            should_keep_prospi_sticky_preset(
                (ProSpiCameraPreset)m_prospi_sticky_preset,
                m_prospi_sticky_location,
                m_prospi_sticky_rotation,
                m_prospi_sticky_raw_fov,
                classified_prospi_preset,
                *location,
                *rotation,
                raw_fov)) {
            prospi_preset = (ProSpiCameraPreset)m_prospi_sticky_preset;
        }

        if (prospi_calibration_preset.has_value() && is_specific_prospi_preset(*prospi_calibration_preset)) {
            prospi_preset = *prospi_calibration_preset;
        }

        if (is_prospi_first_base_crowd_side_facing_field_camera(*location, *rotation, raw_fov)) {
            prospi_preset = ProSpiCameraPreset::FirstBaseCornerLow;
        }

        if (is_prospi_first_base_crowd_side_wide_camera(*location, *rotation, raw_fov)) {
            prospi_preset = ProSpiCameraPreset::FirstBaseWideTelephoto;
        }

        if (!prospi_calibration_applied &&
            is_prospi_pre_celebration_line_camera(*location, *rotation, raw_fov)) {
            prospi_preset = location->x >= 0.0f
                ? ProSpiCameraPreset::FirstBaseTelephoto
                : ProSpiCameraPreset::ThirdBaseTelephoto;
        }

        if (!prospi_calibration_applied &&
            is_prospi_close_cutscene_focus_camera(*location, *rotation, raw_fov)) {
            prospi_preset = ProSpiCameraPreset::LowInfieldSideCloseUp;
        }

        if (!prospi_calibration_applied && m_match_game_fov_dolly->value()) {
            switch (prospi_preset) {
            case ProSpiCameraPreset::GameplayBehindPlate:
                if (m_match_game_fov_prospi_gameplay_behind_plate_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_gameplay_behind_plate_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "GameplayBehindPlate";
                }
                break;
            case ProSpiCameraPreset::HomePlateWaistHigh:
                if (m_match_game_fov_prospi_home_plate_waist_high_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_home_plate_waist_high_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "HomePlateWaistHigh";
                }
                break;
            case ProSpiCameraPreset::OpeningAerialTelephoto:
                if (m_match_game_fov_prospi_opening_aerial_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_opening_aerial_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "OpeningAerialTelephoto";
                }
                break;
            case ProSpiCameraPreset::BehindPlateWideTelephoto:
                if (m_match_game_fov_prospi_behind_plate_wide_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_behind_plate_wide_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "BehindPlateWideTelephoto";
                }
                break;
            case ProSpiCameraPreset::BehindPlateElevatedSweep:
                if (m_match_game_fov_prospi_behind_plate_elevated_sweep_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_behind_plate_elevated_sweep_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "BehindPlateElevatedSweep";
                }
                break;
            case ProSpiCameraPreset::HomePlateWaistHighReverse:
                if (m_match_game_fov_prospi_home_plate_waist_high_reverse_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_home_plate_waist_high_reverse_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "HomePlateWaistHighReverse";
                }
                break;
            case ProSpiCameraPreset::TVBroadcast:
                if (m_match_game_fov_prospi_tv_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_tv_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_tv_override_applied = true;
                    prospi_dolly_source = "TVBroadcast";
                }
                break;
            case ProSpiCameraPreset::CenterFieldTelephoto:
                if (m_match_game_fov_prospi_center_field_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_center_field_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "CenterFieldTelephoto";
                }
                break;
            case ProSpiCameraPreset::CenterFieldHighTelephoto:
                if (m_match_game_fov_prospi_center_field_high_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_center_field_high_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "CenterFieldHighTelephoto";
                }
                break;
            case ProSpiCameraPreset::OffsetCenterFieldTelephoto:
                if (m_match_game_fov_prospi_left_field_corner_wide_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_left_field_corner_wide_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "OffsetCenterFieldTelephoto";
                }
                break;
            case ProSpiCameraPreset::DeepOutfieldTelephoto:
                if (m_match_game_fov_prospi_deep_outfield_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_deep_outfield_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "DeepOutfieldTelephoto";
                }
                break;
            case ProSpiCameraPreset::HomePlateSkyAerial:
                if (m_match_game_fov_prospi_home_plate_sky_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_home_plate_sky_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "HomePlateSkyAerial";
                }
                break;
            case ProSpiCameraPreset::PlateHighTelephoto:
                if (m_match_game_fov_prospi_plate_high_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_plate_high_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "PlateHighTelephoto";
                }
                break;
            case ProSpiCameraPreset::HomePlateOverheadTelephoto:
                if (m_match_game_fov_prospi_home_plate_overhead_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_home_plate_overhead_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "HomePlateOverheadTelephoto";
                }
                break;
            case ProSpiCameraPreset::UpperDeckTelephoto:
                if (m_match_game_fov_prospi_upper_deck_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_upper_deck_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "UpperDeckTelephoto";
                }
                break;
            case ProSpiCameraPreset::UpperDeckHomeSkyTelephoto:
                if (m_match_game_fov_prospi_home_sky_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_home_sky_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "UpperDeckHomeSkyTelephoto";
                }
                break;
            case ProSpiCameraPreset::ThirdBaseTelephoto:
                if (m_match_game_fov_prospi_third_base_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_third_base_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "ThirdBaseTelephoto";
                }
                break;
            case ProSpiCameraPreset::ThirdBaseRelayLow:
                if (m_match_game_fov_prospi_third_base_relay_low_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_third_base_relay_low_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "ThirdBaseRelayLow";
                }
                break;
            case ProSpiCameraPreset::ThirdBaseOutfieldLineLow:
                if (m_match_game_fov_prospi_third_base_outfield_line_low_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_third_base_outfield_line_low_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "ThirdBaseOutfieldLineLow";
                }
                break;
            case ProSpiCameraPreset::ThirdBaseFoulTerritoryLow:
                if (m_match_game_fov_prospi_third_base_foul_territory_low_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_third_base_foul_territory_low_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "ThirdBaseFoulTerritoryLow";
                }
                break;
            case ProSpiCameraPreset::ThirdBaseCornerLow:
                if (m_match_game_fov_prospi_third_base_sweep_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_third_base_sweep_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "ThirdBaseCornerLow";
                }
                break;
            case ProSpiCameraPreset::ThirdBaseWideTelephoto:
                if (m_match_game_fov_prospi_third_base_wide_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_third_base_wide_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "ThirdBaseWideTelephoto";
                }
                break;
            case ProSpiCameraPreset::FirstBaseTelephoto:
                if (m_match_game_fov_prospi_first_base_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_first_base_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "FirstBaseTelephoto";
                }
                break;
            case ProSpiCameraPreset::FirstBaseWideTelephoto:
                if (m_match_game_fov_prospi_first_base_wide_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_first_base_wide_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "FirstBaseWideTelephoto";
                }
                break;
            case ProSpiCameraPreset::FirstBaseOutfieldLineLow:
                if (m_match_game_fov_prospi_first_base_outfield_line_low_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_first_base_outfield_line_low_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "FirstBaseOutfieldLineLow";
                }
                break;
            case ProSpiCameraPreset::FirstBaseCornerLow:
                if (m_match_game_fov_prospi_first_base_corner_low_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_first_base_corner_low_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "FirstBaseCornerLow";
                }
                break;
            case ProSpiCameraPreset::FirstBaseInfieldLow:
                if (m_match_game_fov_prospi_first_base_infield_low_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_first_base_infield_low_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "FirstBaseInfieldLow";
                }
                break;
            case ProSpiCameraPreset::LowInfieldSideCloseUp:
                if (m_match_game_fov_prospi_low_plate_corner_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_low_plate_corner_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "LowInfieldSideCloseUp";
                }
                break;
            case ProSpiCameraPreset::BackstopHighTelephoto:
                if (m_match_game_fov_prospi_backstop_high_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_backstop_high_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "BackstopHighTelephoto";
                }
                break;
            case ProSpiCameraPreset::RightFieldCornerTelephoto:
                if (m_match_game_fov_prospi_right_field_corner_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_right_field_corner_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "RightFieldCornerTelephoto";
                }
                break;
            case ProSpiCameraPreset::RightFieldLineTelephoto:
                if (m_match_game_fov_prospi_right_field_line_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_right_field_line_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "RightFieldLineTelephoto";
                }
                break;
            case ProSpiCameraPreset::RightCenterFieldTelephoto:
                if (m_match_game_fov_prospi_right_center_field_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_right_center_field_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "RightCenterFieldTelephoto";
                }
                break;
            case ProSpiCameraPreset::GenericTelephoto:
                if (m_match_game_fov_prospi_generic_telephoto_dolly_override->value()) {
                    active_dolly_distance = std::clamp(m_match_game_fov_prospi_generic_telephoto_dolly_distance->value(), 10.0f, 50000.0f);
                    prospi_dolly_source = "GenericTelephoto";
                }
                break;
            default:
                break;
            }
        }

        if (m_match_game_fov_dolly->value() &&
            prospi_preset == ProSpiCameraPreset::GameplayBehindPlate &&
            raw_fov >= 25.0f) {
            active_dolly_distance = std::clamp(active_dolly_distance + 35.0f, 10.0f, 50000.0f);
            prospi_dolly_source = prospi_calibration_applied ? "CalibrationBehindPlateBackoff" : "GameplayBehindPlateBackoff";
        }

        if (is_specific_prospi_preset(prospi_preset)) {
            m_prospi_sticky_preset_valid = true;
            m_prospi_sticky_preset = (int32_t)prospi_preset;
            m_prospi_sticky_location = *location;
            m_prospi_sticky_rotation = *rotation;
            m_prospi_sticky_raw_fov = raw_fov;
            m_prospi_sticky_camera_id = prospi_camera_id;
        }
    }

    if (m_match_game_fov_dolly->value() &&
        m_match_game_fov_prospi_actual_clamp->value() &&
        is_prospi) {
        const auto resolve_prospi_actual_min_fov = [&](ProSpiCameraPreset preset) {
            switch (preset) {
            case ProSpiCameraPreset::CenterFieldTelephoto:
            case ProSpiCameraPreset::CenterFieldHighTelephoto:
            case ProSpiCameraPreset::OffsetCenterFieldTelephoto:
                return std::clamp(m_match_game_fov_prospi_center_field_actual_min->value(), 5.0f, 175.0f);
            case ProSpiCameraPreset::UpperDeckTelephoto:
            case ProSpiCameraPreset::UpperDeckHomeSkyTelephoto:
                return std::clamp(m_match_game_fov_prospi_upper_deck_actual_min->value(), 5.0f, 175.0f);
            case ProSpiCameraPreset::PlateHighTelephoto:
            case ProSpiCameraPreset::HomePlateOverheadTelephoto:
                return std::clamp(m_match_game_fov_prospi_plate_high_actual_min->value(), 5.0f, 175.0f);
            case ProSpiCameraPreset::DeepOutfieldTelephoto:
                return std::clamp(m_match_game_fov_prospi_deep_outfield_actual_min->value(), 5.0f, 175.0f);
            case ProSpiCameraPreset::ThirdBaseTelephoto:
            case ProSpiCameraPreset::ThirdBaseRelayLow:
            case ProSpiCameraPreset::ThirdBaseOutfieldLineLow:
            case ProSpiCameraPreset::ThirdBaseFoulTerritoryLow:
            case ProSpiCameraPreset::ThirdBaseWideTelephoto:
            case ProSpiCameraPreset::FirstBaseTelephoto:
            case ProSpiCameraPreset::FirstBaseWideTelephoto:
            case ProSpiCameraPreset::FirstBaseOutfieldLineLow:
            case ProSpiCameraPreset::RightFieldLineTelephoto:
            case ProSpiCameraPreset::GenericTelephoto:
            case ProSpiCameraPreset::None:
            default:
                return prospi_actual_min_fov;
            }
        };

        if (!prospi_calibration_applied) {
            active_prospi_actual_min_fov = resolve_prospi_actual_min_fov(prospi_preset);
        }

        const auto generic_trigger_min_fov = prospi_calibration_applied ? active_prospi_actual_min_fov : prospi_actual_min_fov;

        if (prospi_preset != ProSpiCameraPreset::None || raw_fov < generic_trigger_min_fov) {
            if (prospi_preset == ProSpiCameraPreset::None) {
                prospi_preset = ProSpiCameraPreset::GenericTelephoto;
                if (!prospi_calibration_applied) {
                    active_prospi_actual_min_fov = resolve_prospi_actual_min_fov(prospi_preset);
                }
            }

            game_fov_for_matching = std::clamp(raw_fov, active_prospi_actual_min_fov, 175.0f);
            if (std::abs(game_fov_for_matching - raw_fov) > 0.01f) {
                wants_game_fov_write = true;
                deferred_game_fov_write = game_fov_for_matching;
            }
        }
    }

    if (is_prospi &&
        prospi_calibration_applied &&
        active_prospi_actual_min_fov > 0.0f &&
        m_match_game_fov_dolly->value() &&
        m_match_game_fov_prospi_actual_clamp->value()) {
        // Keep calibration FOV floors tied to the explicit ProSpi clamp toggle.
        game_fov_for_matching = std::clamp(raw_fov, active_prospi_actual_min_fov, 175.0f);
    }

    if (generic_camera_presets_apply_enabled && camera_sample.valid) {
        std::optional<GenericCameraPreset> preset{};
        {
            std::scoped_lock _{m_generic_camera_preset_mtx};
            if (const auto it = m_generic_camera_presets.find(camera_sample.camera_id); it != m_generic_camera_presets.end()) {
                preset = it->second;
                m_active_generic_camera_preset = it->second;
            } else {
                m_active_generic_camera_preset = {};
            }
        }

        if (preset.has_value()) {
            generic_camera_preset_applied = true;
            active_fov_multiplier = std::clamp(preset->projection_multiplier, 0.1f, 3.0f);
            active_dolly_distance = std::clamp(preset->dolly_distance, 10.0f, 50000.0f);
            projection_min_fov = std::max(projection_min_fov, std::clamp(preset->min_fov, 5.0f, 175.0f));
            game_fov_for_matching = std::clamp(game_fov_for_matching, projection_min_fov, 175.0f);
            read_only_camera_for_frame = read_only_camera_for_frame || preset->read_only_camera;
        }
    } else {
        std::scoped_lock _{m_generic_camera_preset_mtx};
        m_active_generic_camera_preset = {};
    }

    const auto cinematic_camera_assist_enabled =
        is_prospi && m_match_game_fov_prospi_cinematic_camera_assist->value();

    const auto apply_ebaseball_camera_tuning = [&]() {
        if (!is_ebaseball_pro_spirit ||
            !cinematic_camera_assist_enabled ||
            prospi_calibration_applied ||
            !m_match_game_fov_dolly->value() ||
            !location.has_value() ||
            !rotation.has_value()) {
            return;
        }

        if (prospi_preset == ProSpiCameraPreset::OpeningAerialTelephoto &&
            active_dolly_distance < 7400.0f) {
            active_dolly_distance = 7400.0f;
            prospi_dolly_source = "EBaseballOpeningAerialFloor";
            return;
        }

        if (is_ebaseball_center_field_pitcher_view(*location, *rotation, raw_fov) &&
            active_dolly_distance < 11000.0f) {
            active_dolly_distance = 11000.0f;
            prospi_dolly_source = "EBaseballCenterFieldPitcherFloor";
            return;
        }

        if (is_ebaseball_right_outfield_facing_home_camera(*location, *rotation, raw_fov) &&
            active_dolly_distance < 7000.0f) {
            active_dolly_distance = 7000.0f;
            prospi_dolly_source = "EBaseballRightOutfieldHomeFloor";
        }
    };

    const auto apply_prospi_dugout_celebration_tuning = [&]() {
        if (!is_prospi ||
            !cinematic_camera_assist_enabled ||
            !m_match_game_fov_dolly->value() ||
            !location.has_value() ||
            !rotation.has_value()) {
            return;
        }

        constexpr auto celebration_max_focus_distance = 1250.0f;
        constexpr auto upper_deck_crowd_max_focus_distance = 2400.0f;
        const auto celebration_tracking_camera =
            is_prospi_dugout_celebration_tracking_camera(*location, *rotation, raw_fov);
        const auto pre_celebration_line_camera =
            is_prospi_pre_celebration_line_camera(*location, *rotation, raw_fov);
        const auto close_cutscene_focus_camera =
            is_prospi_close_cutscene_focus_camera(*location, *rotation, raw_fov);
        const auto upper_deck_crowd_overshoot_camera =
            is_prospi_upper_deck_crowd_overshoot_camera(*location, *rotation, raw_fov);
        const auto home_dugout_wide_cutscene_camera =
            is_prospi_home_dugout_wide_cutscene_camera(*location, *rotation, raw_fov);
        const auto home_backstop_crowd_overshoot_camera =
            is_prospi_home_backstop_crowd_overshoot_camera(*location, *rotation, raw_fov);

        if (pre_celebration_line_camera && !prospi_calibration_applied) {
            active_dolly_distance = celebration_max_focus_distance;
            prospi_dolly_source = "PreCelebrationLineStable";
        } else if ((celebration_tracking_camera ||
                    home_dugout_wide_cutscene_camera ||
                    (close_cutscene_focus_camera && !prospi_calibration_applied)) &&
                   active_dolly_distance > celebration_max_focus_distance) {
            active_dolly_distance = celebration_max_focus_distance;
            prospi_dolly_source = home_dugout_wide_cutscene_camera
                ? "HomeDugoutWideCutsceneCap"
                : celebration_tracking_camera
                    ? "DugoutCelebrationTracking"
                    : "CloseCutsceneFocusCap";
        }

        if ((upper_deck_crowd_overshoot_camera ||
             home_backstop_crowd_overshoot_camera) &&
            !prospi_calibration_applied &&
            active_dolly_distance > upper_deck_crowd_max_focus_distance) {
            active_dolly_distance = upper_deck_crowd_max_focus_distance;
            prospi_dolly_source = home_backstop_crowd_overshoot_camera
                ? "HomeBackstopCrowdCap"
                : "UpperDeckCrowdBackstop";
        }
    };

    if (is_prospi &&
        m_match_game_fov_dolly->value() &&
        m_match_game_fov_prospi_auto_camera_sequencer->value() &&
        location.has_value() &&
        rotation.has_value()) {
        const auto sequencer_mode = std::clamp(
            m_match_game_fov_prospi_auto_camera_sequencer_mode->value(),
            (int32_t)PROSPI_AUTO_CAMERA_SEQUENCER_OBSERVE,
            (int32_t)PROSPI_AUTO_CAMERA_SEQUENCER_CALIBRATED_FRAMING);
        const auto calibrated_framing = sequencer_mode == PROSPI_AUTO_CAMERA_SEQUENCER_CALIBRATED_FRAMING;
        const auto learned_mode = sequencer_mode == PROSPI_AUTO_CAMERA_SEQUENCER_LEARNED_ASSIST || calibrated_framing;
        auto sequence_zone = ProSpiCameraSafetyZone::None;
        auto play_mode = ProSpiPlayCameraMode::Unknown;
        auto sequence_cap = 0.0f;
        auto confidence = 0.0f;
        std::optional<float> celebration_short_focus;
        std::string match_label{};
        auto source = sequencer_mode == PROSPI_AUTO_CAMERA_SEQUENCER_OBSERVE
            ? ProSpiAutoCameraSource::ObserveOnly
            : ProSpiAutoCameraSource::RuleAssist;
        const auto fov_before = game_fov_for_matching * active_fov_multiplier;
        const auto dolly_before = active_dolly_distance;
        const auto abs_x = std::abs(location->x);
        const auto camera_y = location->y;
        const auto camera_z = location->z;
        const auto trigger_fov = std::clamp(m_match_game_fov_prospi_auto_camera_sequencer_trigger_fov->value(), 5.0f, 60.0f);
        const auto low_camera_max_z =
            std::clamp(m_match_game_fov_prospi_auto_camera_sequencer_low_camera_max_z->value(), -500.0f, 5000.0f);
        const auto fov_scale = std::clamp(raw_fov / std::max(trigger_fov, 1.0f), 0.35f, 1.0f);
        const auto low_camera = camera_z <= low_camera_max_z;
        const auto telephoto_like = raw_fov <= trigger_fov || !is_prospi_nontelephoto_preset(prospi_preset);
        const auto home_plate_pitch_view = is_prospi_home_plate_pitch_view(*location, *rotation, prospi_preset, raw_fov);
        const auto observation_now = std::chrono::steady_clock::now();
        auto location_delta = 0.0f;
        auto yaw_delta = 0.0f;
        auto pitch_delta = 0.0f;
        auto fov_delta = 0.0f;
        auto location_speed = 0.0f;

        if (m_prospi_auto_camera_observation_valid) {
            location_delta = glm::distance(*location, m_prospi_auto_camera_observation_location);
            yaw_delta = normalize_angle_delta(rotation->y, m_prospi_auto_camera_observation_rotation.y);
            pitch_delta = normalize_angle_delta(rotation->x, m_prospi_auto_camera_observation_rotation.x);
            fov_delta = std::abs(raw_fov - m_prospi_auto_camera_observation_raw_fov);
            const auto dt = std::chrono::duration<float>(observation_now - m_prospi_auto_camera_observation_time).count();
            if (dt > 0.001f && dt < 2.0f) {
                location_speed = location_delta / dt;
            }
        }

        const auto baseline_x_min = std::clamp(m_match_game_fov_prospi_camera_safety_baseline_x_min->value(), 0.0f, 10000.0f);
        const auto baseline_y_min = std::min(
            m_match_game_fov_prospi_camera_safety_baseline_y_min->value(),
            m_match_game_fov_prospi_camera_safety_baseline_y_max->value());
        const auto baseline_y_max = std::max(
            m_match_game_fov_prospi_camera_safety_baseline_y_min->value(),
            m_match_game_fov_prospi_camera_safety_baseline_y_max->value());
        const auto stand_x_min = std::clamp(m_match_game_fov_prospi_camera_safety_stand_x_min->value(), 0.0f, 10000.0f);
        const auto stand_y_min = std::min(
            m_match_game_fov_prospi_camera_safety_stand_y_min->value(),
            m_match_game_fov_prospi_camera_safety_stand_y_max->value());
        const auto stand_y_max = std::max(
            m_match_game_fov_prospi_camera_safety_stand_y_min->value(),
            m_match_game_fov_prospi_camera_safety_stand_y_max->value());
        const auto outfield_y_max = std::clamp(m_match_game_fov_prospi_camera_safety_outfield_y_max->value(), -20000.0f, 5000.0f);

        const auto is_cut_like = location_delta >= 2500.0f || yaw_delta >= 30.0f || pitch_delta >= 20.0f || fov_delta >= 7.5f;
        const auto hard_camera_cut = !m_prospi_auto_camera_observation_valid || is_cut_like;
        const auto third_base_outfield_line_replay_camera =
            is_prospi_third_base_outfield_line_replay_camera(*location, *rotation, raw_fov);
        const auto third_base_low_line_telephoto_camera =
            is_prospi_third_base_low_line_telephoto_camera(*location, *rotation, raw_fov);
        const auto forced_third_base_line_camera =
            third_base_outfield_line_replay_camera || third_base_low_line_telephoto_camera;
        const auto first_base_crowd_side_facing_field_camera =
            is_prospi_first_base_crowd_side_facing_field_camera(*location, *rotation, raw_fov);
        const auto first_base_crowd_side_wide_camera =
            is_prospi_first_base_crowd_side_wide_camera(*location, *rotation, raw_fov);
        const auto first_base_low_line_camera =
            is_prospi_first_base_low_line_camera(*location, *rotation, raw_fov);
        const auto outfield_facing_home_camera =
            is_prospi_outfield_facing_home_camera(*location, *rotation, raw_fov);
        const auto close_home_line_tracking_camera =
            is_prospi_close_home_line_tracking_camera(*location, *rotation, raw_fov);
        const auto left_field_stadium_back_risk_camera =
            is_prospi_left_field_stadium_back_risk_camera(*location, *rotation, raw_fov);
        const auto elevated_transition_sweep_camera =
            is_prospi_elevated_transition_sweep_camera(*location, *rotation, raw_fov);
        const auto near_home_side_tracking_camera =
            is_prospi_near_home_side_tracking_camera(*location, *rotation, raw_fov);
        const auto low_outfield_under_stands_camera =
            is_prospi_low_outfield_under_stands_camera(*location, *rotation, raw_fov);
        const auto center_field_pitch_up_under_stands_camera =
            is_prospi_center_field_pitch_up_under_stands_camera(*location, *rotation, raw_fov);
        const auto pre_celebration_line_camera =
            is_prospi_pre_celebration_line_camera(*location, *rotation, raw_fov);
        const auto close_cutscene_focus_camera =
            is_prospi_close_cutscene_focus_camera(*location, *rotation, raw_fov);
        const auto upper_deck_crowd_overshoot_camera =
            is_prospi_upper_deck_crowd_overshoot_camera(*location, *rotation, raw_fov);
        const auto home_dugout_wide_cutscene_camera =
            is_prospi_home_dugout_wide_cutscene_camera(*location, *rotation, raw_fov);
        const auto home_backstop_crowd_overshoot_camera =
            is_prospi_home_backstop_crowd_overshoot_camera(*location, *rotation, raw_fov);
        const auto dugout_celebration_tracking_camera =
            is_prospi_dugout_celebration_tracking_camera(*location, *rotation, raw_fov);
        const auto known_good_pickoff_camera =
            prospi_preset == ProSpiCameraPreset::FirstBaseCornerLow ||
            prospi_preset == ProSpiCameraPreset::ThirdBaseRelayLow;
        const auto is_baseline =
            (abs_x >= baseline_x_min &&
             camera_y >= baseline_y_min &&
             camera_y <= baseline_y_max) ||
            first_base_low_line_camera;
        const auto baseline_telephoto_floor_camera =
            (first_base_low_line_camera || forced_third_base_line_camera ||
             (is_prospi_baseline_telephoto_floor_preset(prospi_preset) &&
              raw_fov <= trigger_fov &&
              low_camera &&
              camera_y >= baseline_y_min &&
              camera_y <= baseline_y_max));
        const auto is_stand =
            abs_x >= stand_x_min &&
            camera_y >= stand_y_min &&
            camera_y <= stand_y_max &&
            telephoto_like;
        const auto is_outfield = camera_y <= outfield_y_max;
        const auto outfield_corner_camera =
            telephoto_like &&
            abs_x >= 5000.0f &&
            camera_y <= -4500.0f &&
            camera_y >= -13000.0f &&
            camera_z <= 3500.0f;
        const auto outfield_assist_preset =
            prospi_preset == ProSpiCameraPreset::CenterFieldTelephoto ||
            prospi_preset == ProSpiCameraPreset::CenterFieldHighTelephoto ||
            prospi_preset == ProSpiCameraPreset::OffsetCenterFieldTelephoto ||
            prospi_preset == ProSpiCameraPreset::DeepOutfieldTelephoto ||
            prospi_preset == ProSpiCameraPreset::RightCenterFieldTelephoto ||
            prospi_preset == ProSpiCameraPreset::PlateHighTelephoto;
        const auto outfield_like_for_hold =
            (low_camera || outfield_facing_home_camera) &&
            !home_plate_pitch_view &&
            camera_y <= -3500.0f &&
            camera_y >= -13000.0f &&
            camera_z <= 4200.0f &&
            raw_fov <= 55.0f &&
            (abs_x >= 750.0f || is_outfield || outfield_assist_preset);
        const auto outfield_home_plate_pan =
            (low_camera || outfield_facing_home_camera) &&
            outfield_facing_home_camera &&
            !third_base_outfield_line_replay_camera &&
            !home_plate_pitch_view &&
            camera_y <= -4500.0f &&
            camera_y >= -13000.0f &&
            camera_z <= 4200.0f &&
            abs_x <= 9500.0f;
        const auto upper_deck_ball_camera =
            is_stand &&
            camera_z >= 1000.0f &&
            (prospi_preset == ProSpiCameraPreset::UpperDeckTelephoto ||
             prospi_preset == ProSpiCameraPreset::UpperDeckHomeSkyTelephoto);
        const auto follow_pan_like =
            low_camera &&
            telephoto_like &&
            !home_plate_pitch_view &&
            raw_fov <= trigger_fov + 8.0f &&
            (location_speed >= 800.0f || yaw_delta >= 4.0f || fov_delta >= 2.0f || is_cut_like);
        const auto recent_ball_follow =
            m_prospi_auto_camera_sequencer_last_play_mode == (int32_t)ProSpiPlayCameraMode::BallFollow &&
            std::chrono::duration<float>(observation_now - m_prospi_auto_camera_sequencer_last_ball_follow_time).count() <= 1.50f &&
            low_camera &&
            telephoto_like &&
            !home_plate_pitch_view &&
            raw_fov <= trigger_fov + 10.0f;
        const auto recent_outfield_follow =
            m_prospi_auto_camera_sequencer_last_play_mode == (int32_t)ProSpiPlayCameraMode::BallFollow &&
            m_prospi_auto_camera_sequencer_last_zone == (int32_t)ProSpiCameraSafetyZone::OutfieldLow &&
            std::chrono::duration<float>(observation_now - m_prospi_auto_camera_sequencer_last_ball_follow_time).count() <= 1.10f &&
            !third_base_outfield_line_replay_camera &&
            (outfield_like_for_hold || outfield_home_plate_pan);
        const auto baseline_cutscene_like =
            (is_baseline ||
             forced_third_base_line_camera ||
             close_home_line_tracking_camera ||
             pre_celebration_line_camera ||
             close_cutscene_focus_camera ||
             upper_deck_crowd_overshoot_camera ||
             left_field_stadium_back_risk_camera ||
             elevated_transition_sweep_camera ||
             near_home_side_tracking_camera) &&
            low_camera &&
            !outfield_corner_camera &&
            !outfield_home_plate_pan &&
            !recent_outfield_follow;

        if (camera_z >= 7000.0f || std::abs(location->x) >= 50000.0f || std::abs(location->y) >= 25000.0f) {
            play_mode = ProSpiPlayCameraMode::AerialEstablishing;
        } else if (pre_celebration_line_camera ||
                   close_cutscene_focus_camera ||
                   upper_deck_crowd_overshoot_camera ||
                   elevated_transition_sweep_camera ||
                   near_home_side_tracking_camera) {
            play_mode = ProSpiPlayCameraMode::ReplayCutscene;
        } else if (((follow_pan_like || recent_ball_follow) && !baseline_cutscene_like) ||
                   outfield_home_plate_pan ||
                   recent_outfield_follow) {
            play_mode = ProSpiPlayCameraMode::BallFollow;
        } else if (outfield_corner_camera) {
            play_mode = ProSpiPlayCameraMode::BallFollow;
        } else if (is_outfield && (location_speed >= 1200.0f || yaw_delta >= 5.0f || is_cut_like)) {
            play_mode = ProSpiPlayCameraMode::BallFollow;
        } else if (is_stand && !baseline_telephoto_floor_camera) {
            play_mode = ProSpiPlayCameraMode::CrowdStandRisk;
        } else if ((is_baseline && telephoto_like) || forced_third_base_line_camera || baseline_telephoto_floor_camera) {
            play_mode = ProSpiPlayCameraMode::TelephotoBaseline;
        } else if (std::abs(location->x) <= 1500.0f && camera_y >= -1500.0f && camera_y <= 3000.0f && raw_fov >= 25.0f) {
            play_mode = ProSpiPlayCameraMode::PitchBatterView;
        } else if (is_cut_like) {
            play_mode = ProSpiPlayCameraMode::ReplayCutscene;
        }

        if (low_camera && !home_plate_pitch_view) {
            sequence_zone = ProSpiCameraSafetyZone::FieldFloor;
            sequence_cap = std::clamp(m_match_game_fov_prospi_auto_camera_sequencer_field_cap->value(), 10.0f, 15000.0f);
        }
        if (((is_baseline || third_base_low_line_telephoto_camera) && low_camera) ||
            close_home_line_tracking_camera ||
            left_field_stadium_back_risk_camera) {
            sequence_zone = ProSpiCameraSafetyZone::BaselineDugout;
            sequence_cap = std::clamp(m_match_game_fov_prospi_auto_camera_sequencer_baseline_cap->value(), 10.0f, 15000.0f);
        }
        if (elevated_transition_sweep_camera) {
            sequence_zone = ProSpiCameraSafetyZone::FieldFloor;
            sequence_cap = 2600.0f;
        }
        if (near_home_side_tracking_camera) {
            sequence_zone = ProSpiCameraSafetyZone::FieldFloor;
            sequence_cap = 2600.0f;
        }
        if (third_base_outfield_line_replay_camera) {
            sequence_zone = ProSpiCameraSafetyZone::BaselineDugout;
            sequence_cap = m_match_game_fov_prospi_third_base_outfield_line_low_dolly_override->value()
                ? std::clamp(m_match_game_fov_prospi_third_base_outfield_line_low_dolly_distance->value(), 10.0f, 15000.0f)
                : std::clamp(m_match_game_fov_prospi_auto_camera_sequencer_baseline_cap->value(), 10.0f, 15000.0f);
        }
        if (is_stand && !baseline_telephoto_floor_camera) {
            sequence_zone = ProSpiCameraSafetyZone::StandCrowd;
            sequence_cap = std::clamp(m_match_game_fov_prospi_auto_camera_sequencer_stand_cap->value(), 10.0f, 15000.0f);
        }
        if (!third_base_outfield_line_replay_camera &&
            !left_field_stadium_back_risk_camera &&
            !elevated_transition_sweep_camera &&
            !near_home_side_tracking_camera &&
            ((is_outfield && low_camera) || outfield_corner_camera || outfield_home_plate_pan || recent_outfield_follow)) {
            sequence_zone = ProSpiCameraSafetyZone::OutfieldLow;
            sequence_cap = std::clamp(m_match_game_fov_prospi_auto_camera_sequencer_outfield_cap->value(), 10.0f, 15000.0f);
        }
        if (pre_celebration_line_camera || close_cutscene_focus_camera) {
            sequence_zone = ProSpiCameraSafetyZone::FieldFloor;
            sequence_cap = 1250.0f;
        }
        if (upper_deck_crowd_overshoot_camera) {
            sequence_zone = ProSpiCameraSafetyZone::StandCrowd;
            sequence_cap = 2400.0f;
        }

        const auto return_retention = m_prospi_camera_return_timeline.update(
            {(uintptr_t)world, (uintptr_t)pcm, m_rendering_method->value(), sequencer_mode,
                (int32_t)play_mode, (int32_t)sequence_zone, prospi_calibration_applied, cinematic_camera_assist_enabled},
            std::chrono::duration<double>(observation_now.time_since_epoch()).count(), hard_camera_cut,
            m_match_game_fov_prospi_auto_camera_sequencer_smoothing->value());

        using LearnedCandidate = uevr::prospi::matching::Candidate<ProSpiCameraCalibration>;

        const auto framing_calibration = [](const ProSpiCameraCalibration& c, float match_confidence) {
            const auto preset = prospi_preset_from_value(c.preset);
            return uevr::prospi::framing::Calibration{
                {{c.location.x, c.location.y, c.location.z}, {c.rotation.x, c.rotation.y, c.rotation.z}, c.raw_fov},
                c.dolly_distance, c.actual_min_fov, c.projection_multiplier, match_confidence,
                preset == ProSpiCameraPreset::CenterFieldTelephoto || preset == ProSpiCameraPreset::CenterFieldHighTelephoto};
        };
        const auto calibration_snapshot = !prospi_calibration_applied && learned_mode
            ? m_prospi_camera_match_snapshot.read() : nullptr;
        static thread_local uevr::prospi::matching::Workspace<LearnedCandidate> candidate_workspace;
        auto candidate_lease = candidate_workspace.acquire(calibration_snapshot ? calibration_snapshot->size() : 0);
        auto& learned_candidates = candidate_lease.values();
        if (calibration_snapshot) {
            const auto location_radius = std::clamp(m_match_game_fov_prospi_auto_camera_sequencer_match_location_radius->value(), 250.0f, 15000.0f);
            const auto yaw_radius = std::clamp(m_match_game_fov_prospi_auto_camera_sequencer_match_yaw_radius->value(), 2.0f, 90.0f);
            const auto pitch_radius = std::clamp(m_match_game_fov_prospi_auto_camera_sequencer_match_pitch_radius->value(), 2.0f, 90.0f);
            const auto fov_radius = std::clamp(m_match_game_fov_prospi_auto_camera_sequencer_match_fov_radius->value(), 1.0f, 60.0f);
            const auto min_confidence = std::clamp(m_match_game_fov_prospi_auto_camera_sequencer_match_min_confidence->value(), 0.05f, 1.0f);
            const auto current_family_known =
                prospi_preset != ProSpiCameraPreset::None &&
                prospi_preset != ProSpiCameraPreset::GenericTelephoto;
            const auto current_plate_overhead =
                std::abs(location->x) <= 1250.0f &&
                location->y >= 1800.0f &&
                location->z >= 400.0f &&
                normalize_angle_delta(rotation->y, -90.0f) <= 35.0f;
            const auto absolute_fov_gate = std::clamp(fov_radius * 1.5f, 6.0f, outfield_facing_home_camera ? 28.0f : 20.0f);

            for (const auto& calibration : *calibration_snapshot) {
                if (!calibration.has_pose) {
                    continue;
                }
                if (calibrated_framing && !uevr::prospi::framing::valid_calibration(framing_calibration(calibration, 0.0f))) {
                    continue;
                }

                const auto calibration_preset = prospi_preset_from_value(calibration.preset);
                const auto calibration_family_known =
                    calibration_preset != ProSpiCameraPreset::None &&
                    calibration_preset != ProSpiCameraPreset::GenericTelephoto;

                if (current_family_known &&
                    calibration_family_known &&
                    !are_prospi_presets_in_same_sticky_family(prospi_preset, calibration_preset)) {
                    continue;
                }

                if (!current_family_known &&
                    calibration_family_known &&
                    !outfield_facing_home_camera &&
                    !close_home_line_tracking_camera &&
                    !left_field_stadium_back_risk_camera &&
                    !elevated_transition_sweep_camera &&
                    !near_home_side_tracking_camera) {
                    continue;
                }

                const auto calibration_pitch_view =
                    is_prospi_home_plate_pitch_view(calibration.location, calibration.rotation, calibration_preset, calibration.raw_fov);
                if (home_plate_pitch_view != calibration_pitch_view) {
                    continue;
                }

                const auto calibration_plate_overhead =
                    std::abs(calibration.location.x) <= 1250.0f &&
                    calibration.location.y >= 1800.0f &&
                    calibration.location.z >= 400.0f &&
                    normalize_angle_delta(calibration.rotation.y, -90.0f) <= 35.0f;
                if ((current_plate_overhead || calibration_plate_overhead) &&
                    current_plate_overhead != calibration_plate_overhead) {
                    continue;
                }

                if (first_base_crowd_side_facing_field_camera &&
                    !is_prospi_first_base_crowd_side_facing_field_camera(calibration.location, calibration.rotation, calibration.raw_fov)) {
                    continue;
                }

                if (first_base_crowd_side_wide_camera &&
                    !is_prospi_first_base_crowd_side_wide_camera(calibration.location, calibration.rotation, calibration.raw_fov)) {
                    continue;
                }

                if (first_base_low_line_camera &&
                    !is_prospi_first_base_low_line_camera(calibration.location, calibration.rotation, calibration.raw_fov)) {
                    continue;
                }

                if (outfield_facing_home_camera &&
                    !is_prospi_outfield_facing_home_camera(calibration.location, calibration.rotation, calibration.raw_fov)) {
                    continue;
                }

                if (close_home_line_tracking_camera &&
                    !is_prospi_close_home_line_tracking_camera(calibration.location, calibration.rotation, calibration.raw_fov)) {
                    continue;
                }

                if (left_field_stadium_back_risk_camera &&
                    !is_prospi_left_field_stadium_back_risk_camera(calibration.location, calibration.rotation, calibration.raw_fov)) {
                    continue;
                }

                if (elevated_transition_sweep_camera &&
                    !is_prospi_elevated_transition_sweep_camera(calibration.location, calibration.rotation, calibration.raw_fov)) {
                    continue;
                }

                if (near_home_side_tracking_camera &&
                    !is_prospi_near_home_side_tracking_camera(calibration.location, calibration.rotation, calibration.raw_fov)) {
                    continue;
                }

                const auto loc_norm = glm::distance(*location, calibration.location) / location_radius;
                const auto yaw_norm = normalize_angle_delta(rotation->y, calibration.rotation.y) / yaw_radius;
                const auto pitch_norm = normalize_angle_delta(rotation->x, calibration.rotation.x) / pitch_radius;
                const auto fov_norm = std::abs(raw_fov - calibration.raw_fov) / fov_radius;
                if (loc_norm > 2.5f ||
                    yaw_norm > 2.5f ||
                    pitch_norm > 2.5f ||
                    fov_norm > 2.5f ||
                    std::abs(raw_fov - calibration.raw_fov) > absolute_fov_gate) {
                    continue;
                }

                const auto preset_penalty =
                    calibration.preset != 0 &&
                    (int32_t)prospi_preset != 0 &&
                    calibration.preset != (int32_t)prospi_preset ? 0.75f : 0.0f;
                const auto score =
                    loc_norm * loc_norm * 0.45f +
                    yaw_norm * yaw_norm * 0.25f +
                    pitch_norm * pitch_norm * 0.15f +
                    fov_norm * fov_norm * 0.15f +
                    preset_penalty;
                const auto candidate_confidence = 1.0f / (1.0f + score);
                if (candidate_confidence >= min_confidence) {
                    learned_candidates.push_back({&calibration, score, candidate_confidence});
                }
            }
        }

        // Never change exact matches, blends, or a live ball-follow decision.
        if (learned_candidates.size() == 1 && calibrated_framing && is_ebaseball_pro_spirit &&
            (play_mode == ProSpiPlayCameraMode::Unknown || play_mode == ProSpiPlayCameraMode::ReplayCutscene) &&
            (prospi_preset == ProSpiCameraPreset::PlateHighTelephoto ||
                prospi_preset == ProSpiCameraPreset::UpperDeckTelephoto) &&
            m_matchday.ease.load(std::memory_order_relaxed) && !cinematic_camera_assist_enabled &&
            !m_prospi_cutscene_segment_active && !m_match_game_fov_prospi_actual_clamp->value() &&
            m_match_game_fov_prospi_camera_safety_guard->value()) {
            const auto& saved = *learned_candidates.front().calibration;
            using Mount = uevr::prospi::matchday::PanMount;
            const bool plate = prospi_preset == ProSpiCameraPreset::PlateHighTelephoto;
            if (saved.preset == int(prospi_preset) && saved.dolly_distance > active_dolly_distance + 1000 &&
                !(plate ? m_match_game_fov_prospi_plate_high_dolly_override->value() :
                    m_match_game_fov_prospi_upper_deck_dolly_override->value()) &&
                uevr::prospi::matchday::conflicting_pan_mount(plate ? Mount::plate : Mount::deck,
                    {location->x,location->y,location->z}, {saved.location.x,saved.location.y,saved.location.z})) {
                learned_candidates.clear();
            }
        }
        std::sort(learned_candidates.begin(), learned_candidates.end(), [](const auto& a, const auto& b) {
            return a.score < b.score;
        });
        if (trace_camera) {
            auto& c = *trace_camera;
            c.match_count = (uint32_t)(std::min<size_t>)(learned_candidates.size(), c.matches.size());
            float weight_sum{};
            for (size_t i = 0; i < c.match_count; ++i) {
                const auto& candidate = learned_candidates[i];
                auto& match = c.matches[i];
                uevr::prospi::trace::copy_text(match.id, candidate.calibration->camera_id);
                match.score = candidate.score; match.confidence = candidate.confidence;
                match.weight = candidate.confidence * candidate.confidence;
                match.focus_distance = candidate.calibration->dolly_distance;
                match.min_fov = candidate.calibration->actual_min_fov;
                match.multiplier = candidate.calibration->projection_multiplier;
                weight_sum += match.weight;
            }
            if (weight_sum > 0) {
                for (size_t i = 0; i < c.match_count; ++i) { c.matches[i].weight /= weight_sum; }
            }
        }

        if (!prospi_calibration_applied &&
            learned_mode &&
            !learned_candidates.empty()) {
            auto weight_sum = 0.0f;
            auto learned_dolly = 0.0f;
            auto learned_min_fov = 0.0f;
            auto learned_multiplier = 0.0f;
            const auto candidate_count = (std::min<size_t>)(learned_candidates.size(), 3);
            for (size_t i = 0; i < candidate_count; ++i) {
                const auto weight = learned_candidates[i].confidence * learned_candidates[i].confidence;
                weight_sum += weight;
                learned_dolly += learned_candidates[i].calibration->dolly_distance * weight;
                learned_min_fov += learned_candidates[i].calibration->actual_min_fov * weight;
                learned_multiplier += learned_candidates[i].calibration->projection_multiplier * weight;
                confidence = std::max(confidence, learned_candidates[i].confidence);
            }

            if (weight_sum > 0.001f) {
                active_dolly_distance = std::clamp(learned_dolly / weight_sum, 10.0f, 50000.0f);
                active_prospi_actual_min_fov = std::clamp(learned_min_fov / weight_sum, 5.0f, 175.0f);
                active_fov_multiplier = std::clamp(learned_multiplier / weight_sum, 0.1f, 3.0f);
                if (m_match_game_fov_prospi_actual_clamp->value()) {
                    game_fov_for_matching = std::clamp(raw_fov, active_prospi_actual_min_fov, 175.0f);
                }
                prospi_dolly_source = "SmartLearned";
                source = ProSpiAutoCameraSource::LearnedNearest;
                match_label = candidate_count == 1
                    ? learned_candidates.front().calibration->camera_id
                    : std::format("{} learned cameras", candidate_count);
            }
        } else if (prospi_calibration_applied) {
            source = ProSpiAutoCameraSource::ExactCalibration;
            confidence = 1.0f;
            match_label = prospi_camera_id;
        }

        if (!prospi_calibration_applied &&
            source == ProSpiAutoCameraSource::LearnedNearest &&
            baseline_telephoto_floor_camera) {
            const auto learned_floor = std::clamp(get_prospi_baseline_telephoto_min_dolly(raw_fov), 10.0f, 15000.0f);
            if (active_dolly_distance < learned_floor) {
                active_dolly_distance = learned_floor;
                prospi_dolly_source = "SmartLearnedFloor";
            }
        }

        if (!prospi_calibration_applied &&
            source == ProSpiAutoCameraSource::LearnedNearest &&
            first_base_crowd_side_wide_camera) {
            const auto learned_floor = std::clamp(get_prospi_baseline_telephoto_min_dolly(raw_fov), 10.0f, 15000.0f);
            if (active_dolly_distance < learned_floor) {
                active_dolly_distance = learned_floor;
                prospi_dolly_source = "SmartLearnedFirstBaseRailFloor";
            }
        }

        if (!prospi_calibration_applied &&
            source == ProSpiAutoCameraSource::LearnedNearest &&
            outfield_facing_home_camera) {
            const auto learned_floor = std::clamp(get_prospi_outfield_ball_follow_min_dolly(raw_fov), 10.0f, 15000.0f);
            if (active_dolly_distance < learned_floor) {
                active_dolly_distance = learned_floor;
                prospi_dolly_source = "SmartLearnedOutfieldHomeFloor";
            }
        }

        uevr::prospi::framing::Decision framing_decision{};
        if (calibrated_framing) {
            std::array<uevr::prospi::framing::Calibration, 3> matches{};
            const auto count = (std::min)(learned_candidates.size(), matches.size());
            for (size_t i = 0; i < count; ++i) {
                matches[i] = framing_calibration(*learned_candidates[i].calibration, learned_candidates[i].confidence);
            }
            // Use the same one-time default-FOV observation for validation and final dolly math.
            framing_base_fov = read_default_fov(pcm).value_or(m_game_fov_base.load(std::memory_order_relaxed));
            if (!std::isfinite(*framing_base_fov) || *framing_base_fov <= 1.0f || *framing_base_fov >= 179.0f) {
                framing_base_fov = game_fov_for_matching;
            }
            const auto outfield_floor = m_match_game_fov_prospi_camera_safety_outfield_rule->value() && camera_y <= outfield_y_max;
            const uevr::prospi::framing::Request request{
                .camera = {{location->x, location->y, location->z}, {rotation->x, rotation->y, rotation->z}, raw_fov},
                .mode = sequencer_mode,
                .prospi = is_prospi,
                .dolly_enabled = m_match_game_fov_dolly->value(),
                .sequencer_enabled = m_match_game_fov_prospi_auto_camera_sequencer->value(),
                .safety_enabled = m_match_game_fov_prospi_camera_safety_guard->value() && outfield_floor,
                .exact_override = prospi_calibration_applied,
                .learned = source == ProSpiAutoCameraSource::LearnedNearest,
                .eligible_family = outfield_facing_home_camera &&
                    (cinematic_camera_assist_enabled || play_mode == ProSpiPlayCameraMode::BallFollow) &&
                    (prospi_preset == ProSpiCameraPreset::CenterFieldTelephoto || prospi_preset == ProSpiCameraPreset::CenterFieldHighTelephoto),
                .protected_risk = cinematic_camera_assist_enabled || m_prospi_cutscene_segment_active ||
                    low_outfield_under_stands_camera || center_field_pitch_up_under_stands_camera ||
                    home_plate_pitch_view || close_home_line_tracking_camera || left_field_stadium_back_risk_camera ||
                    elevated_transition_sweep_camera || near_home_side_tracking_camera || pre_celebration_line_camera ||
                    close_cutscene_focus_camera || upper_deck_crowd_overshoot_camera,
                .focus = active_dolly_distance,
                .legacy_ceiling = std::clamp(get_prospi_outfield_ball_follow_min_dolly(raw_fov), 10.0f, 15000.0f),
                .effective_fov = std::clamp(game_fov_for_matching * active_fov_multiplier, projection_min_fov, 175.0f),
                .base_fov = std::clamp(*framing_base_fov, 5.0f, 175.0f),
                .forward_offset = m_camera_forward_offset->value(),
                .right_offset = m_camera_right_offset->value(),
                .up_offset = m_camera_up_offset->value(),
                .max_safety_up = m_match_game_fov_prospi_camera_safety_max_up_offset->value(),
                .required_floor = outfield_floor ?
                    std::clamp(m_match_game_fov_prospi_camera_safety_outfield_min_z->value(), -500.0f, 3000.0f) :
                    std::clamp(m_match_game_fov_prospi_camera_safety_field_min_z->value(), -500.0f, 2500.0f),
            };
            framing_decision = uevr::prospi::framing::evaluate(request, {matches.data(), count});
            framing_status = framing_decision.status;
            if (trace_camera) {
                trace_camera->framing_status = (int32_t)framing_status;
                trace_camera->framing_candidate_focus = framing_decision.learned_focus;
                trace_camera->framing_candidate_dolly = framing_decision.proposed_dolly;
            }
            if (framing_decision.accepted()) { prospi_dolly_source = "CalibratedCenterField"; }
        }

        // Exact overrides and validated opt-in framing retain their learned distance.
        // All other cases keep the historical outfield ceiling and downstream safety guard.
        if (!prospi_calibration_applied &&
            !framing_decision.accepted() &&
            (cinematic_camera_assist_enabled || play_mode == ProSpiPlayCameraMode::BallFollow) &&
            outfield_facing_home_camera) {
            const auto outfield_home_ceiling = std::clamp(get_prospi_outfield_ball_follow_min_dolly(raw_fov), 10.0f, 15000.0f);
            if (active_dolly_distance > outfield_home_ceiling) {
                active_dolly_distance = outfield_home_ceiling;
                prospi_dolly_source = "OutfieldHomeFovCeiling";
            }
        }

        if (cinematic_camera_assist_enabled &&
            low_outfield_under_stands_camera && active_dolly_distance > 7600.0f) {
            active_dolly_distance = 7600.0f;
            prospi_dolly_source = "LowOutfieldUnderStandCap";
        }

        if (cinematic_camera_assist_enabled &&
            center_field_pitch_up_under_stands_camera && active_dolly_distance > 5600.0f) {
            active_dolly_distance = 5600.0f;
            prospi_dolly_source = "CenterFieldPitchUpUnderStandCap";
        }

        if (cinematic_camera_assist_enabled &&
            near_home_side_tracking_camera && active_dolly_distance > 2600.0f) {
            active_dolly_distance = 2600.0f;
            prospi_dolly_source = "NearHomeSideTrackingCap";
        }

        if (!prospi_calibration_applied &&
            source == ProSpiAutoCameraSource::LearnedNearest &&
            (close_home_line_tracking_camera || left_field_stadium_back_risk_camera)) {
            const auto learned_ceiling = close_home_line_tracking_camera ? 1250.0f : 1400.0f;
            if (active_dolly_distance > learned_ceiling) {
                active_dolly_distance = learned_ceiling;
                prospi_dolly_source = close_home_line_tracking_camera
                    ? "SmartLearnedCloseHomeCeiling"
                    : "SmartLearnedLeftFieldBackCeiling";
            }
        }

        // Only validated nearby short-focus entries outrank the legacy baseline floor.
        if (celebration_available && !prospi_calibration_applied && framing_base_fov &&
            game_fov_for_matching * active_fov_multiplier < *framing_base_fov &&
            source == ProSpiAutoCameraSource::LearnedNearest) {
            std::array<uevr::prospi::framing::Calibration, 3> matches{};
            const auto count = (std::min)(learned_candidates.size(), matches.size());
            for (size_t i = 0; i < count; ++i) {
                matches[i] = framing_calibration(*learned_candidates[i].calibration, learned_candidates[i].confidence);
            }
            celebration_short_focus = uevr::prospi::celebration::short_focus(celebration_pose, {matches.data(), count});
        }

        if (!prospi_calibration_applied &&
            source != ProSpiAutoCameraSource::LearnedNearest &&
            (sequencer_mode == PROSPI_AUTO_CAMERA_SEQUENCER_ASSIST ||
             learned_mode) &&
            (cinematic_camera_assist_enabled || play_mode == ProSpiPlayCameraMode::BallFollow) &&
            sequence_zone != ProSpiCameraSafetyZone::None &&
            sequence_cap > 0.0f) {
            auto target_dolly = std::clamp(sequence_cap * fov_scale, 10.0f, 15000.0f);
            auto allow_dolly_increase = false;
            if (pre_celebration_line_camera) {
                target_dolly = 1250.0f;
                allow_dolly_increase = true;
            } else if (close_cutscene_focus_camera) {
                target_dolly = std::min(active_dolly_distance, 1250.0f);
            } else if (upper_deck_crowd_overshoot_camera) {
                target_dolly = std::min(active_dolly_distance, 2400.0f);
            } else if (left_field_stadium_back_risk_camera) {
                target_dolly = std::min(target_dolly, 1400.0f);
            } else if (close_home_line_tracking_camera) {
                target_dolly = std::min(target_dolly, 1250.0f);
            } else if (elevated_transition_sweep_camera) {
                target_dolly = 2600.0f;
            } else if (near_home_side_tracking_camera) {
                target_dolly = 2600.0f;
            } else if (low_outfield_under_stands_camera) {
                target_dolly = std::min(target_dolly, 7600.0f);
            } else if (center_field_pitch_up_under_stands_camera) {
                target_dolly = std::min(target_dolly, 5600.0f);
            }
            const auto close_line_or_back_risk_camera =
                close_home_line_tracking_camera || left_field_stadium_back_risk_camera;
            if (elevated_transition_sweep_camera || near_home_side_tracking_camera) {
                allow_dolly_increase = true;
            }
            if (sequence_zone == ProSpiCameraSafetyZone::BaselineDugout &&
                baseline_telephoto_floor_camera &&
                !close_line_or_back_risk_camera) {
                target_dolly = std::max(target_dolly, get_prospi_baseline_telephoto_min_dolly(raw_fov));
                allow_dolly_increase = true;
            }
            if (play_mode == ProSpiPlayCameraMode::BallFollow && !close_line_or_back_risk_camera) {
                auto ball_follow_min_dolly = 5500.0f;
                if (outfield_corner_camera || outfield_home_plate_pan || recent_outfield_follow || sequence_zone == ProSpiCameraSafetyZone::OutfieldLow) {
                    ball_follow_min_dolly = get_prospi_outfield_ball_follow_min_dolly(raw_fov);
                    target_dolly = std::clamp(ball_follow_min_dolly, 10.0f, 15000.0f);
                } else if (sequence_zone == ProSpiCameraSafetyZone::BaselineDugout) {
                    ball_follow_min_dolly = get_prospi_baseline_ball_follow_min_dolly(raw_fov);
                    target_dolly = std::clamp(std::max(active_dolly_distance, ball_follow_min_dolly), 10.0f, 15000.0f);
                } else if (upper_deck_ball_camera) {
                    ball_follow_min_dolly = 3600.0f;
                    target_dolly = std::clamp(std::max(active_dolly_distance, ball_follow_min_dolly), 10.0f, 15000.0f);
                } else {
                    target_dolly = std::clamp(std::max(active_dolly_distance, ball_follow_min_dolly), 10.0f, 15000.0f);
                }
                allow_dolly_increase = true;
            }

            if (low_outfield_under_stands_camera) {
                target_dolly = std::min(target_dolly, 7600.0f);
                allow_dolly_increase = true;
            }
            if (center_field_pitch_up_under_stands_camera) {
                target_dolly = std::min(target_dolly, 5600.0f);
                allow_dolly_increase = true;
            }

            if (m_prospi_auto_camera_sequencer_last_valid &&
                m_prospi_auto_camera_sequencer_last_camera_id == prospi_camera_id &&
                m_prospi_auto_camera_sequencer_last_zone == (int32_t)sequence_zone &&
                target_dolly > m_prospi_auto_camera_sequencer_last_dolly) {
                target_dolly = uevr::prospi::return_smoothing::apply(
                    target_dolly, m_prospi_auto_camera_sequencer_last_dolly, return_retention);
            }

            const auto sequenced_dolly = allow_dolly_increase ? target_dolly : std::min(active_dolly_distance, target_dolly);
            if (std::abs(sequenced_dolly - active_dolly_distance) > 0.25f) {
                active_dolly_distance = sequenced_dolly;
                prospi_dolly_source = "SmartAssist";
            }
            confidence = 0.65f;
        }

        apply_ebaseball_camera_tuning();
        apply_prospi_dugout_celebration_tuning();

        constexpr auto prospi_cutscene_segment_max_duration = std::chrono::seconds{8};
        const auto coordinate_cutscene_camera =
            dugout_celebration_tracking_camera ||
            pre_celebration_line_camera ||
            close_cutscene_focus_camera ||
            upper_deck_crowd_overshoot_camera ||
            home_dugout_wide_cutscene_camera ||
            home_backstop_crowd_overshoot_camera;
        const auto protected_gameplay_camera =
            !coordinate_cutscene_camera &&
            (known_good_pickoff_camera ||
             home_plate_pitch_view ||
             play_mode == ProSpiPlayCameraMode::PitchBatterView ||
             play_mode == ProSpiPlayCameraMode::BallFollow);
        const auto cutscene_segment_candidate =
            !protected_gameplay_camera &&
            (play_mode == ProSpiPlayCameraMode::ReplayCutscene ||
             coordinate_cutscene_camera);
        const auto cutscene_segment_expired =
            m_prospi_cutscene_segment_active &&
            observation_now - m_prospi_cutscene_segment_started_at > prospi_cutscene_segment_max_duration;
        const auto cutscene_segment_forced_exit =
            m_prospi_cutscene_segment_active && protected_gameplay_camera;

        if ((!cinematic_camera_assist_enabled || hard_camera_cut || cutscene_segment_expired || cutscene_segment_forced_exit) &&
            m_prospi_cutscene_segment_active) {
            const auto* exit_reason = !cinematic_camera_assist_enabled
                ? "disabled"
                : hard_camera_cut
                ? "hard-cut"
                : cutscene_segment_expired
                    ? "timeout"
                    : "protected-gameplay";
            spdlog::info(
                "[PROSPI_CUTSCENE_SEGMENT] active=false reason={} camera={} held_dolly={:.1f}",
                exit_reason,
                prospi_camera_id,
                m_prospi_cutscene_segment_focus_distance);
            m_prospi_cutscene_segment_active = false;
        }

        if (cinematic_camera_assist_enabled &&
            !m_prospi_cutscene_segment_active && cutscene_segment_candidate) {
            m_prospi_cutscene_segment_active = true;
            m_prospi_cutscene_segment_focus_distance = active_dolly_distance;
            m_prospi_cutscene_segment_safety_zone = (int32_t)(
                upper_deck_crowd_overshoot_camera
                    ? ProSpiCameraSafetyZone::StandCrowd
                    : ProSpiCameraSafetyZone::FieldFloor);
            m_prospi_cutscene_segment_started_at = observation_now;
            spdlog::info(
                "[PROSPI_CUTSCENE_SEGMENT] active=true camera={} dolly={:.1f} zone={}",
                prospi_camera_id,
                m_prospi_cutscene_segment_focus_distance,
                get_prospi_camera_safety_zone_name(m_prospi_cutscene_segment_safety_zone));
        } else if (m_prospi_cutscene_segment_active && !hard_camera_cut) {
            active_dolly_distance = m_prospi_cutscene_segment_focus_distance;
            sequence_zone = (ProSpiCameraSafetyZone)m_prospi_cutscene_segment_safety_zone;
            play_mode = ProSpiPlayCameraMode::ReplayCutscene;
            prospi_dolly_source = "CutsceneSegmentLatch";
        }

        if (celebration_available && !prospi_calibration_applied && framing_base_fov &&
            game_fov_for_matching * active_fov_multiplier < *framing_base_fov &&
            uevr::prospi::celebration::low_rig(celebration_pose) &&
            (celebration_short_focus.has_value() || active_dolly_distance <= 1250.0f)) {
            // Separate from the trace probe: recording on/off cannot affect the camera.
            uevr::prospi::trace::Camera proof{};
            if (m_prospi_celebration_identity_probe.capture(pcm, proof) && proof.view_target) {
                const auto target = sdk::observe_uobject((sdk::UObjectBase*)proof.view_target);
                if (target && sdk::is_current_object(target->identity)) {
                    celebration_observed = true;
                    if (celebration_short_focus) {
                        active_dolly_distance = *celebration_short_focus;
                        prospi_dolly_source = "CalibratedShortFocus";
                        framing_status = uevr::prospi::framing::Status::celebration_framing;
                    }
                    const auto focus = m_prospi_celebration_focus.update(true, false, proof.cut_known && proof.cut,
                        {(uintptr_t)world, (uintptr_t)pcm, proof.view_target, m_rendering_method->value(),
                            target->identity.index, target->identity.serial}, celebration_pose,
                        std::chrono::duration<double>(observation_now.time_since_epoch()).count(), active_dolly_distance,
                        celebration_short_focus.has_value());
                    if (std::abs(focus - active_dolly_distance) > 0.01f) {
                        active_dolly_distance = focus;
                        prospi_dolly_source = "CalibratedLowRigContinuity";
                        framing_status = uevr::prospi::framing::Status::celebration_framing;
                    }
                }
            }
        }

        const auto fov_after = game_fov_for_matching * active_fov_multiplier;
        const auto sequencer_changed =
            std::abs(active_dolly_distance - dolly_before) > 0.25f ||
            std::abs(fov_after - fov_before) > 0.25f ||
            source == ProSpiAutoCameraSource::ObserveOnly ||
            source == ProSpiAutoCameraSource::ExactCalibration ||
            source == ProSpiAutoCameraSource::LearnedNearest;

        m_prospi_auto_camera_sequencer_last_camera_id = prospi_camera_id;
        m_prospi_auto_camera_sequencer_last_zone = (int32_t)sequence_zone;
        m_prospi_auto_camera_sequencer_last_play_mode = (int32_t)play_mode;
        if (play_mode == ProSpiPlayCameraMode::BallFollow) {
            m_prospi_auto_camera_sequencer_last_ball_follow_time = observation_now;
        }
        m_prospi_auto_camera_sequencer_last_dolly = active_dolly_distance;
        m_prospi_auto_camera_sequencer_last_valid = sequence_zone != ProSpiCameraSafetyZone::None;
        m_prospi_auto_camera_observation_valid = true;
        m_prospi_auto_camera_observation_location = *location;
        m_prospi_auto_camera_observation_rotation = *rotation;
        m_prospi_auto_camera_observation_raw_fov = raw_fov;
        m_prospi_auto_camera_observation_time = observation_now;

        update_prospi_auto_camera_sequencer_state(
            sequencer_changed,
            sequencer_changed ? sequence_zone : ProSpiCameraSafetyZone::None,
            play_mode,
            source,
            dolly_before,
            active_dolly_distance,
            fov_before,
            fov_after,
            confidence,
            prospi_camera_id,
            match_label,
            prospi_preset,
            raw_fov);
    } else {
        m_prospi_auto_camera_sequencer_last_valid = false;
        m_prospi_camera_return_timeline.reset();
        m_prospi_auto_camera_observation_valid = false;
        m_prospi_cutscene_segment_active = false;
        update_prospi_auto_camera_sequencer_state(false);
        apply_ebaseball_camera_tuning();
        apply_prospi_dugout_celebration_tuning();
    }

    effective_fov = game_fov_for_matching * active_fov_multiplier;
    effective_fov = std::clamp(effective_fov, projection_min_fov, 175.0f);

    auto telephoto_perf_target = ProSpiTelephotoPerfTarget{
        std::clamp(m_match_game_fov_prospi_telephoto_perf_view_distance_scale->value(), 0.10f, 2.0f),
        std::clamp(m_match_game_fov_prospi_telephoto_perf_static_mesh_lod_distance_scale->value(), 0.10f, 4.0f),
        std::clamp((int)std::lround(m_match_game_fov_prospi_telephoto_perf_skeletal_mesh_lod_bias->value()), 0, 4),
        false
    };

    const auto now = std::chrono::steady_clock::now();
    const auto line_telephoto_perf_candidate =
        is_prospi &&
        (is_prospi_line_telephoto_perf_preset(prospi_preset) ||
         (prospi_preset == ProSpiCameraPreset::GenericTelephoto &&
          location.has_value() &&
          rotation.has_value() &&
          is_prospi_line_telephoto_perf_location(*location, *rotation, raw_fov)));

    if (line_telephoto_perf_candidate) {
        m_prospi_line_telephoto_perf_hold_until = now + std::chrono::seconds{12};
    }

    const auto line_telephoto_perf_active =
        m_prospi_line_telephoto_perf_hold_until.time_since_epoch().count() != 0 &&
        now < m_prospi_line_telephoto_perf_hold_until;

    if (line_telephoto_perf_active) {
        telephoto_perf_target.view_distance_scale = std::min(telephoto_perf_target.view_distance_scale, 0.35f);
        telephoto_perf_target.static_mesh_lod_distance_scale = std::max(telephoto_perf_target.static_mesh_lod_distance_scale, 3.0f);
        telephoto_perf_target.skeletal_mesh_lod_bias = std::max(telephoto_perf_target.skeletal_mesh_lod_bias, 2);
        telephoto_perf_target.line_mode = true;
    }

    bool camera_cut_stabilizer_blocked_write = false;
    if (!camera_cut_stabilizer_enabled) {
        if (m_camera_cut_state.stabilizing) {
            spdlog::info("[CAMERA_STABILIZER] active=false reason=disabled");
        }

        m_camera_cut_state = {};
        m_match_game_fov_camera_cut_stabilizer_active.store(false, std::memory_order_relaxed);
        m_match_game_fov_camera_cut_stabilizer_remaining_ms.store(0, std::memory_order_relaxed);
    } else if (camera_sample.valid) {
        auto output = GameCameraProjectionState{
            .valid = true,
            .game_fov_for_matching = game_fov_for_matching,
            .effective_fov = effective_fov,
            .active_dolly_distance = active_dolly_distance,
            .active_fov_multiplier = active_fov_multiplier
        };

        const auto now = camera_sample.timestamp;
        const auto duration_ms = std::clamp(m_match_game_fov_camera_cut_stabilizer_duration_ms->value(), 100.0f, 1500.0f);
        const auto fov_threshold = std::clamp(m_match_game_fov_camera_cut_stabilizer_fov_delta->value(), 1.0f, 45.0f);
        const auto rotation_threshold = std::clamp(m_match_game_fov_camera_cut_stabilizer_rotation_delta->value(), 1.0f, 90.0f);
        const auto location_threshold = std::clamp(m_match_game_fov_camera_cut_stabilizer_location_delta->value(), 25.0f, 10000.0f);

        bool detected_cut = false;
        float location_delta = 0.0f;
        float rotation_delta = 0.0f;
        float fov_delta = 0.0f;
        bool camera_id_changed = false;
        bool pcm_changed = false;

        if (m_camera_cut_state.has_previous_sample) {
            const auto& previous = m_camera_cut_state.previous_sample;
            location_delta = glm::distance(camera_sample.location, previous.location);
            const auto pitch_delta = normalize_angle_delta(camera_sample.rotation.x, previous.rotation.x);
            const auto yaw_delta = normalize_angle_delta(camera_sample.rotation.y, previous.rotation.y);
            const auto roll_delta = normalize_angle_delta(camera_sample.rotation.z, previous.rotation.z);
            rotation_delta = (std::max)(pitch_delta, (std::max)(yaw_delta, roll_delta));
            fov_delta = std::abs(camera_sample.raw_fov - previous.raw_fov);
            camera_id_changed = camera_sample.camera_id != previous.camera_id;
            pcm_changed = camera_sample.player_camera_manager != previous.player_camera_manager;

            // Camera IDs can churn on quantization boundaries during slow pans.
            // Treat the physical deltas as authoritative so the stabilizer does
            // not run continuously on small ProSpi telephoto drift.
            detected_cut =
                pcm_changed ||
                fov_delta >= fov_threshold ||
                rotation_delta >= rotation_threshold ||
                location_delta >= location_threshold;
        }

        if (detected_cut && m_camera_cut_state.has_last_output) {
            m_camera_cut_state.stabilizing = true;
            m_camera_cut_state.cut_time = now;
            m_camera_cut_state.stabilize_until = now + std::chrono::milliseconds((int64_t)std::lround(duration_ms));
            m_camera_cut_state.blend_from = m_camera_cut_state.last_output;
            m_camera_cut_state.blend_to = output;
            m_camera_cut_state.last_cut_from = m_camera_cut_state.previous_sample;
            m_camera_cut_state.last_cut_to = camera_sample;

            spdlog::info(
                "[CAMERA_CUT] from={} to={} id_changed={} pcm_changed={} loc_delta={:.1f} rot_delta={:.1f} fov_delta={:.1f} stabilize_ms={:.0f}",
                m_camera_cut_state.last_cut_from.camera_id.empty() ? "None" : m_camera_cut_state.last_cut_from.camera_id,
                camera_sample.camera_id.empty() ? "None" : camera_sample.camera_id,
                camera_id_changed,
                pcm_changed,
                location_delta,
                rotation_delta,
                fov_delta,
                duration_ms);

            if (is_prospi) {
                const auto guard_ms = (std::max)(750.0f, duration_ms);
                const auto guard_until = now + std::chrono::milliseconds((int64_t)std::lround(guard_ms));
                m_prospi_cut_cadence_guard_until_ms.store(steady_clock_ms(guard_until), std::memory_order_relaxed);
                const auto generation = m_prospi_cut_cadence_guard_generation.fetch_add(1, std::memory_order_relaxed) + 1;
                spdlog::info(
                    "[PROSPI_CUT_CADENCE] guard=true generation={} preset={} loc_delta={:.1f} rot_delta={:.1f} fov_delta={:.1f} guard_ms={:.0f}",
                    generation,
                    get_prospi_camera_preset_name(prospi_preset),
                    location_delta,
                    rotation_delta,
                    fov_delta,
                    guard_ms);
            }
        }

        if (m_camera_cut_state.stabilizing) {
            m_camera_cut_state.blend_to = output;

            if (now < m_camera_cut_state.stabilize_until) {
                const auto elapsed_ms = (float)std::chrono::duration_cast<std::chrono::milliseconds>(now - m_camera_cut_state.cut_time).count();
                const auto freeze_ms = duration_ms * 0.4f;
                const auto blend_ms = (std::max)(1.0f, duration_ms - freeze_ms);
                const auto t = elapsed_ms <= freeze_ms ? 0.0f : smoothstep01((elapsed_ms - freeze_ms) / blend_ms);
                const auto& from = m_camera_cut_state.blend_from;
                const auto& to = m_camera_cut_state.blend_to;

                game_fov_for_matching = lerp_float(from.game_fov_for_matching, to.game_fov_for_matching, t);
                effective_fov = std::clamp(lerp_float(from.effective_fov, to.effective_fov, t), projection_min_fov, 175.0f);
                active_dolly_distance = lerp_float(from.active_dolly_distance, to.active_dolly_distance, t);
                active_fov_multiplier = lerp_float(from.active_fov_multiplier, to.active_fov_multiplier, t);
                camera_cut_stabilizer_blocked_write = true;

                const auto remaining_ms =
                    (int32_t)std::chrono::duration_cast<std::chrono::milliseconds>(m_camera_cut_state.stabilize_until - now).count();
                m_match_game_fov_camera_cut_stabilizer_active.store(true, std::memory_order_relaxed);
                m_match_game_fov_camera_cut_stabilizer_remaining_ms.store((std::max)(0, remaining_ms), std::memory_order_relaxed);
            } else {
                m_camera_cut_state.stabilizing = false;
                m_match_game_fov_camera_cut_stabilizer_active.store(false, std::memory_order_relaxed);
                m_match_game_fov_camera_cut_stabilizer_remaining_ms.store(0, std::memory_order_relaxed);
                spdlog::info("[CAMERA_STABILIZER] active=false reason=complete");
            }
        } else {
            m_match_game_fov_camera_cut_stabilizer_active.store(false, std::memory_order_relaxed);
            m_match_game_fov_camera_cut_stabilizer_remaining_ms.store(0, std::memory_order_relaxed);
        }

        m_camera_cut_state.previous_sample = camera_sample;
        m_camera_cut_state.has_previous_sample = true;
        m_camera_cut_state.last_output = GameCameraProjectionState{
            .valid = true,
            .game_fov_for_matching = game_fov_for_matching,
            .effective_fov = effective_fov,
            .active_dolly_distance = active_dolly_distance,
            .active_fov_multiplier = active_fov_multiplier
        };
        m_camera_cut_state.has_last_output = true;
    } else {
        m_camera_cut_state = {};
        m_match_game_fov_camera_cut_stabilizer_active.store(false, std::memory_order_relaxed);
        m_match_game_fov_camera_cut_stabilizer_remaining_ms.store(0, std::memory_order_relaxed);
    }

    const auto block_game_fov_write = read_only_camera_for_frame || camera_cut_stabilizer_blocked_write;
    if (wants_game_fov_write) {
        if (block_game_fov_write) {
            m_match_game_fov_would_write_game_camera.store(true, std::memory_order_relaxed);
        } else {
            wrote_prospi_fov = write_game_fov(pcm, deferred_game_fov_write);
            m_match_game_fov_would_write_game_camera.store(!wrote_prospi_fov, std::memory_order_relaxed);
        }
    } else {
        m_match_game_fov_would_write_game_camera.store(false, std::memory_order_relaxed);
    }

    m_match_game_fov_read_only_camera_active.store(block_game_fov_write, std::memory_order_relaxed);
    m_match_game_fov_generic_camera_preset_applied.store(generic_camera_preset_applied, std::memory_order_relaxed);

    const auto telephoto_perf_trigger_fov = std::clamp(m_match_game_fov_prospi_telephoto_perf_trigger_fov->value(), 10.0f, 40.0f);
    auto telephoto_perf_should_apply =
        is_prospi &&
        m_match_game_fov_prospi_telephoto_perf_override->value() &&
        m_match_game_fov_prospi_runtime_lod_cvar_switching->value() &&
        (line_telephoto_perf_active ||
         (!is_prospi_nontelephoto_preset(prospi_preset) &&
          (raw_fov <= telephoto_perf_trigger_fov || game_fov_for_matching <= telephoto_perf_trigger_fov)));

    if (is_prospi && is_prospi_cut_cadence_guard_active()) {
        telephoto_perf_should_apply = m_prospi_telephoto_perf_override_applied;
    }

    update_prospi_telephoto_perf_override(telephoto_perf_should_apply, telephoto_perf_target);

    const bool additional_shots = is_ebaseball_pro_spirit && m_prospi_slow_shot_shadows->value() &&
        m_matchday.extra_shadows.load(std::memory_order_relaxed);
    const bool pinned = is_ebaseball_pro_spirit && m_matchday.stand.active.load(std::memory_order_relaxed);
    if (is_ebaseball_pro_spirit && (m_prospi_slow_shot_shadows->value() ||
        m_matchday.crowd.load(std::memory_order_relaxed)) && !m_disable_vr &&
        (!pinned || (additional_shots && uses_prospi_camera_cut_guard() && !is_decoupled_pitch_enabled() &&
                     m_matchday.stand.command.load(std::memory_order_acquire) == uevr::prospi::matchday::Command::none)) &&
        m_match_game_fov_prospi_auto_camera_sequencer_mode->value() == 3 &&
        m_match_game_fov_prospi_auto_camera_sequencer->value() && m_match_game_fov_dolly->value() &&
        !prospi_calibration_applied && !prospi_tv_override_applied && !generic_camera_preset_applied &&
        location && rotation && supports_prospi_automatic_window(*this)) {
        using ShotCamera = uevr::prospi::slow_shots::Camera;
        const auto play = static_cast<ProSpiPlayCameraMode>(
            m_prospi_auto_camera_sequencer_play_mode.load(std::memory_order_relaxed));
        auto camera = ShotCamera::none;
        if (prospi_preset == ProSpiCameraPreset::PlateHighTelephoto &&
            !m_match_game_fov_prospi_plate_high_dolly_override->value()) {
            camera = ShotCamera::high_plate;
        } else if (prospi_preset == ProSpiCameraPreset::BehindPlateElevatedSweep &&
            !m_match_game_fov_prospi_behind_plate_elevated_sweep_dolly_override->value()) {
            camera = ShotCamera::elevated_sweep;
        } else if (prospi_preset == ProSpiCameraPreset::CenterFieldTelephoto &&
            !m_match_game_fov_prospi_center_field_dolly_override->value() &&
            play == ProSpiPlayCameraMode::BallFollow) {
            camera = ShotCamera::center_follow;
        } else if (m_prospi_slow_shot_shadows->value()) {
            if (play == ProSpiPlayCameraMode::CrowdStandRisk || play == ProSpiPlayCameraMode::ReplayCutscene) {
                if (prospi_preset == ProSpiCameraPreset::UpperDeckTelephoto &&
                    !m_match_game_fov_prospi_upper_deck_dolly_override->value()) {
                    camera = ShotCamera::upper_left;
                } else if (prospi_preset == ProSpiCameraPreset::UpperDeckHomeSkyTelephoto &&
                    !m_match_game_fov_prospi_home_sky_dolly_override->value()) {
                    camera = ShotCamera::upper_right;
                }
            } else if (play == ProSpiPlayCameraMode::BallFollow &&
                prospi_preset == ProSpiCameraPreset::DeepOutfieldTelephoto &&
                !m_match_game_fov_prospi_deep_outfield_dolly_override->value()) {
                camera = ShotCamera::deep_follow;
            }
        }
        const uevr::prospi::trace::Pose pose{
            {location->x, location->y, location->z}, {rotation->x, rotation->y, rotation->z}, raw_fov, 0, 0, true};
        auto candidate = uevr::prospi::slow_shots::classify(pose,camera);
        if (candidate == uevr::prospi::slow_shots::Rig::none && additional_shots) {
            candidate = uevr::prospi::slow_shots::expanded(pose,camera);
        }
        if (candidate != uevr::prospi::slow_shots::Rig::none &&
            (m_prospi_slow_shot_shadows->value() || uevr::prospi::slow_shots::crowd_eligible(candidate))) {
            const auto layout = m_prospi_native_focus_probe.validated_native_layout();
            if (layout && uevr::prospi::trace::native::ebaseball_layout(*layout)) {
                shadow_shot = {candidate, {uintptr_t(world),uintptr_t(pcm),pinned}};
            }
        }
    }

    auto crowd_visibility_target = ProSpiCrowdVisibilityTarget{
        std::clamp(m_match_game_fov_prospi_crowd_visibility_view_distance_scale->value(), 0.10f, 4.0f),
        std::clamp(m_match_game_fov_prospi_crowd_visibility_static_mesh_lod_distance_scale->value(), 0.10f, 4.0f),
        std::clamp((int)std::lround(m_match_game_fov_prospi_crowd_visibility_skeletal_mesh_lod_bias->value()), 0, 4),
        std::clamp(m_match_game_fov_prospi_crowd_visibility_skeletal_radius_scale->value(), 0.25f, 8.0f),
        line_telephoto_perf_active
    };

    const auto crowd_visibility_trigger_fov = std::clamp(m_match_game_fov_prospi_crowd_visibility_trigger_fov->value(), 10.0f, 40.0f);
    const auto crowd_visibility_candidate =
        is_prospi &&
        m_match_game_fov_prospi_crowd_visibility_guard->value() &&
        (line_telephoto_perf_candidate ||
         line_telephoto_perf_active ||
         (!is_prospi_nontelephoto_preset(prospi_preset) &&
          (raw_fov <= crowd_visibility_trigger_fov || game_fov_for_matching <= crowd_visibility_trigger_fov)));

    if (crowd_visibility_candidate) {
        const auto hold_seconds = std::clamp(m_match_game_fov_prospi_crowd_visibility_hold_seconds->value(), 0.5f, 15.0f);
        m_prospi_crowd_visibility_hold_until =
            now + std::chrono::milliseconds{(int64_t)std::lround(hold_seconds * 1000.0f)};
    }

    const auto crowd_visibility_should_apply =
        is_prospi &&
        m_match_game_fov_prospi_crowd_visibility_guard->value() &&
        m_prospi_crowd_visibility_hold_until.time_since_epoch().count() != 0 &&
        now < m_prospi_crowd_visibility_hold_until;

    update_prospi_crowd_visibility_guard(crowd_visibility_should_apply, crowd_visibility_target);

    const auto crowd_culling_triage_trigger_fov =
        std::clamp(m_match_game_fov_prospi_crowd_culling_triage_trigger_fov->value(), 10.0f, 45.0f);
    const auto crowd_culling_triage_candidate =
        is_prospi &&
        m_match_game_fov_prospi_crowd_culling_triage->value() &&
        (line_telephoto_perf_candidate ||
         line_telephoto_perf_active ||
         (!is_prospi_nontelephoto_preset(prospi_preset) &&
          (raw_fov <= crowd_culling_triage_trigger_fov || game_fov_for_matching <= crowd_culling_triage_trigger_fov)));

    if (crowd_culling_triage_candidate) {
        const auto hold_seconds = std::clamp(m_match_game_fov_prospi_crowd_culling_triage_hold_seconds->value(), 0.5f, 15.0f);
        m_prospi_crowd_culling_triage_hold_until =
            now + std::chrono::milliseconds{(int64_t)std::lround(hold_seconds * 1000.0f)};
    }

    const auto crowd_culling_triage_should_apply =
        is_prospi &&
        m_match_game_fov_prospi_crowd_culling_triage->value() &&
        m_prospi_crowd_culling_triage_hold_until.time_since_epoch().count() != 0 &&
        now < m_prospi_crowd_culling_triage_hold_until;

    update_prospi_crowd_culling_triage(
        crowd_culling_triage_should_apply,
        m_match_game_fov_prospi_crowd_culling_triage_mode->value());

    update_prospi_spectator_mesh_triage();

    if (is_prospi && location.has_value() && rotation.has_value() && !prospi_camera_id.empty()) {
        record_prospi_field_map_sample(
            prospi_camera_id,
            (int32_t)prospi_preset,
            get_prospi_camera_preset_name(prospi_preset),
            *location,
            *rotation,
            raw_fov,
            active_dolly_distance,
            active_prospi_actual_min_fov,
            active_fov_multiplier,
            prospi_calibration_applied,
            prospi_dolly_source != std::string_view{"Base"});
    }

    m_match_game_fov_prospi_preset.store((int32_t)prospi_preset, std::memory_order_relaxed);
    m_match_game_fov_prospi_actual_min_active.store(active_prospi_actual_min_fov, std::memory_order_relaxed);
    m_match_game_fov_prospi_calibration_applied.store(prospi_calibration_applied, std::memory_order_relaxed);
    m_match_game_fov_prospi_calibration_dolly_distance_active.store(active_dolly_distance, std::memory_order_relaxed);
    m_match_game_fov_prospi_calibration_multiplier_active.store(active_fov_multiplier, std::memory_order_relaxed);
    m_match_game_fov_prospi_calibration_actual_min_active.store(prospi_calibration_applied ? active_prospi_actual_min_fov : 0.0f, std::memory_order_relaxed);
    m_match_game_fov_prospi_tv_override_active.store(prospi_tv_override_applied, std::memory_order_relaxed);
    m_match_game_fov_prospi_auto_dolly_distance_active.store(prospi_dolly_source == std::string_view{"Base"} ? 0.0f : active_dolly_distance, std::memory_order_relaxed);
    m_game_fov.store(effective_fov, std::memory_order_relaxed);
    m_game_fov_valid.store(true, std::memory_order_relaxed);

    if (is_prospi && prospi_calibration_applied) {
        static std::string last_logged_active_calibration_camera{};
        static auto last_logged_active_calibration_dolly = 0.0f;
        static auto last_logged_active_calibration_multiplier = 1.0f;

        if (prospi_camera_id != last_logged_active_calibration_camera ||
            std::abs(active_dolly_distance - last_logged_active_calibration_dolly) > 0.25f ||
            std::abs(active_fov_multiplier - last_logged_active_calibration_multiplier) > 0.01f) {
            spdlog::info(
                "[PROSPI_FIELD_MAP] calibration active camera={} preset={} dolly={:.2f} min={:.2f} mult={:.2f}",
                prospi_camera_id.empty() ? "None" : prospi_camera_id,
                get_prospi_camera_preset_name(prospi_preset),
                active_dolly_distance,
                active_prospi_actual_min_fov,
                active_fov_multiplier);

            last_logged_active_calibration_camera = prospi_camera_id;
            last_logged_active_calibration_dolly = active_dolly_distance;
            last_logged_active_calibration_multiplier = active_fov_multiplier;
        }
    }

    if (is_prospi && location.has_value() && rotation.has_value() && !prospi_camera_id.empty()) {
        using namespace uevr::prospi::bookkeeping;
        const auto now = std::chrono::steady_clock::now();
        // Cut detection and the published head's values are game-thread owned.
        const auto should_record =
            m_prospi_last_recorded_camera_id.empty() ||
            prospi_camera_id != m_prospi_last_recorded_camera_id ||
            (int32_t)prospi_preset != m_prospi_last_recorded_preset ||
            (now - m_prospi_last_recorded_time >= std::chrono::milliseconds{150} &&
             (glm::distance(*location, m_prospi_last_recorded_location) >= 750.0f ||
              normalize_angle_delta(rotation->y, m_prospi_last_recorded_rotation.y) >= 8.0f ||
              std::abs(rotation->x - m_prospi_last_recorded_rotation.x) >= 6.0f ||
              std::abs(raw_fov - m_prospi_last_recorded_raw_fov) >= 1.0f));
        const CutValues values{raw_fov, active_prospi_actual_min_fov, active_fov_multiplier, active_dolly_distance};
        const auto write = history_write(should_record, m_prospi_camera_history_front_values, values);
        if (write != HistoryWrite::none) {
            std::scoped_lock lock{m_prospi_camera_history_mtx};
            if (write == HistoryWrite::record_cut) {
                ProSpiCameraCutHistoryEntry entry{
                    .camera_id = prospi_camera_id, .preset_name = get_prospi_camera_preset_name(prospi_preset),
                    .location = *location, .rotation = *rotation, .values = values, .sequence = ++m_prospi_camera_cut_sequence,
                };
                if (!m_prospi_camera_cut_history.empty() &&
                    m_prospi_camera_cut_history.front().camera_id == entry.camera_id &&
                    m_prospi_camera_cut_history.front().preset_name == entry.preset_name) {
                    m_prospi_camera_cut_history.front() = std::move(entry);
                } else {
                    m_prospi_camera_cut_history.push_front(std::move(entry));
                    while (m_prospi_camera_cut_history.size() > 64) {
                        m_prospi_camera_cut_history.pop_back();
                    }
                }

                m_prospi_last_recorded_camera_id = prospi_camera_id;
                m_prospi_last_recorded_preset = (int32_t)prospi_preset;
                m_prospi_last_recorded_location = *location;
                m_prospi_last_recorded_rotation = *rotation;
                m_prospi_last_recorded_raw_fov = raw_fov;
                m_prospi_last_recorded_time = now;
                m_prospi_camera_history_front_values = values;
                m_prospi_camera_history_revision.fetch_add(1, std::memory_order_release);
            } else if (!m_prospi_camera_cut_history.empty() &&
                       m_prospi_camera_cut_history.front().camera_id == prospi_camera_id) {
                m_prospi_camera_cut_history.front().values = values;
                m_prospi_camera_history_front_values = values;
                m_prospi_camera_history_revision.fetch_add(1, std::memory_order_release);
            }
        }
    }

    if (is_prospi_executable() && m_match_game_fov_prospi_actual_clamp->value()) {
        static auto last_logged_preset = ProSpiCameraPreset::None;
        static auto last_logged_raw_fov = 0.0f;
        static auto last_logged_min_fov = 0.0f;
        static auto last_logged_written_fov = 0.0f;
        static auto last_logged_effective_fov = 0.0f;
        static auto last_logged_write_state = false;
        static auto last_logged_calibration_state = false;
        static auto last_logged_tv_override_state = false;
        static auto last_logged_telephoto_perf_state = false;
        static auto last_logged_crowd_visibility_state = false;
        static auto last_logged_crowd_culling_triage_state = false;
        static auto last_logged_crowd_culling_triage_mode = 0;
        static auto last_logged_multiplier = 1.0f;
        static auto last_logged_dolly_distance = 0.0f;
        static std::string last_logged_dolly_source{"Base"};
        static std::string last_logged_camera_id{};
        const auto crowd_culling_triage_mode = m_prospi_crowd_culling_triage_mode_active.load(std::memory_order_relaxed);

        if (prospi_preset != last_logged_preset ||
            wrote_prospi_fov != last_logged_write_state ||
            prospi_calibration_applied != last_logged_calibration_state ||
            prospi_tv_override_applied != last_logged_tv_override_state ||
            telephoto_perf_should_apply != last_logged_telephoto_perf_state ||
            crowd_visibility_should_apply != last_logged_crowd_visibility_state ||
            crowd_culling_triage_should_apply != last_logged_crowd_culling_triage_state ||
            crowd_culling_triage_mode != last_logged_crowd_culling_triage_mode ||
            prospi_dolly_source != last_logged_dolly_source ||
            prospi_camera_id != last_logged_camera_id ||
            std::abs(raw_fov - last_logged_raw_fov) > 0.25f ||
            std::abs(active_prospi_actual_min_fov - last_logged_min_fov) > 0.01f ||
            std::abs(active_fov_multiplier - last_logged_multiplier) > 0.01f ||
            std::abs(active_dolly_distance - last_logged_dolly_distance) > 0.25f ||
            std::abs(game_fov_for_matching - last_logged_written_fov) > 0.25f ||
            std::abs(effective_fov - last_logged_effective_fov) > 0.25f) {
            spdlog::info(
                "[PROSPI_FOV] preset={} camera={} calibrated={} tv_override={} telephoto_perf={} crowd_guard={} crowd_triage={}({}) dolly_source={} raw={:.2f} min={:.2f} mult={:.2f} dolly={:.2f} written={:.2f} effective={:.2f} wrote={}",
                get_prospi_camera_preset_name(prospi_preset),
                prospi_camera_id.empty() ? "None" : prospi_camera_id,
                prospi_calibration_applied,
                prospi_tv_override_applied,
                telephoto_perf_should_apply,
                crowd_visibility_should_apply,
                crowd_culling_triage_should_apply,
                get_prospi_crowd_culling_triage_mode_name(crowd_culling_triage_mode),
                prospi_dolly_source,
                raw_fov,
                active_prospi_actual_min_fov,
                active_fov_multiplier,
                active_dolly_distance,
                game_fov_for_matching,
                effective_fov,
                wrote_prospi_fov
            );

            last_logged_preset = prospi_preset;
            last_logged_raw_fov = raw_fov;
            last_logged_min_fov = active_prospi_actual_min_fov;
            last_logged_multiplier = active_fov_multiplier;
            last_logged_dolly_distance = active_dolly_distance;
            last_logged_written_fov = game_fov_for_matching;
            last_logged_effective_fov = effective_fov;
            last_logged_write_state = wrote_prospi_fov;
            last_logged_calibration_state = prospi_calibration_applied;
            last_logged_tv_override_state = prospi_tv_override_applied;
            last_logged_telephoto_perf_state = telephoto_perf_should_apply;
            last_logged_crowd_visibility_state = crowd_visibility_should_apply;
            last_logged_crowd_culling_triage_state = crowd_culling_triage_should_apply;
            last_logged_crowd_culling_triage_mode = crowd_culling_triage_mode;
            last_logged_dolly_source = prospi_dolly_source;
            last_logged_camera_id = prospi_camera_id;
        }
    }

    if (m_match_game_fov_dolly->value()) {
        auto base_fov = framing_base_fov.has_value() ? *framing_base_fov :
            read_default_fov(pcm).value_or(m_game_fov_base.load(std::memory_order_relaxed));
        if (!std::isfinite(base_fov) || base_fov <= 1.0f || base_fov >= 179.0f) {
            base_fov = game_fov_for_matching;
        }

        m_game_fov_base.store(base_fov, std::memory_order_relaxed);
        base_fov = std::clamp(base_fov, 5.0f, 175.0f);
        if (trace_camera) { trace_camera->base_fov = base_fov; }

        const auto current_half = glm::radians(effective_fov) * 0.5f;
        const auto base_half = glm::radians(base_fov) * 0.5f;
        const auto base_tan = std::tan(base_half);
        const auto current_tan = std::tan(current_half);

        if (base_tan <= 0.0f || current_tan <= 0.0f) {
            m_game_fov_dolly_offset.store(0.0f, std::memory_order_relaxed);
            update_prospi_camera_safety_state(false);
            return;
        }

        const auto scale = current_tan / base_tan;
        const auto focus_distance = active_dolly_distance;
        auto dolly_offset = focus_distance * (1.0f - scale);
        const auto max_offset = focus_distance * 2.0f;
        dolly_offset = std::clamp(dolly_offset, -max_offset, max_offset);
        if (trace_camera) { trace_camera->dolly_before = dolly_offset; }

        if (!std::isfinite(dolly_offset)) {
            m_game_fov_dolly_offset.store(0.0f, std::memory_order_relaxed);
            update_prospi_camera_safety_state(false);
            return;
        }

        if (is_prospi &&
            m_match_game_fov_prospi_camera_safety_guard->value() &&
            location.has_value() &&
            rotation.has_value()) {
            auto safety_zone = ProSpiCameraSafetyZone::None;
            auto safety_min_z = 0.0f;
            const auto abs_x = std::abs(location->x);
            const auto camera_y = location->y;
            const auto raw_pitch = rotation->x;
            const auto telephoto_fov = std::clamp(m_match_game_fov_prospi_camera_safety_telephoto_trigger_fov->value(), 5.0f, 60.0f);
            const auto home_plate_pitch_view = is_prospi_home_plate_pitch_view(*location, *rotation, prospi_preset, raw_fov);
            const auto field_min_z = std::clamp(m_match_game_fov_prospi_camera_safety_field_min_z->value(), -500.0f, 2500.0f);

            const auto use_field_rule = m_match_game_fov_prospi_camera_safety_field_rule->value();
            if (use_field_rule && !home_plate_pitch_view) {
                safety_zone = ProSpiCameraSafetyZone::FieldFloor;
                safety_min_z = field_min_z;
            }

            auto baseline_gates = celebration_gates;
            baseline_gates.field_floor = use_field_rule;
            const auto automatic_source = (ProSpiAutoCameraSource)m_prospi_auto_camera_sequencer_source.load(std::memory_order_relaxed);
            const bool guarded_baseline_camera = uevr::prospi::celebration::baseline_field_floor({
                .gates = baseline_gates, .camera = celebration_pose, .dolly = dolly_offset,
                .forward = m_camera_forward_offset->value(), .right = m_camera_right_offset->value(),
                .up = m_camera_up_offset->value(), .floor = field_min_z,
                .max_lift = m_match_game_fov_prospi_camera_safety_max_up_offset->value(), .field_zone = true,
            }, m_match_game_fov_prospi_native_focus_guard->value() &&
                m_match_game_fov_prospi_camera_safety_dolly_cap_strength->value() == 1.0f,
                automatic_source == ProSpiAutoCameraSource::RuleAssist || automatic_source == ProSpiAutoCameraSource::LearnedNearest,
                prospi_calibration_applied || prospi_tv_override_applied || generic_camera_preset_applied ||
                generic_camera_presets_apply_enabled || camera_cut_stabilizer_enabled ||
                m_match_game_fov_prospi_actual_clamp->value() ||
                m_prospi_cutscene_segment_active || framing_status == uevr::prospi::framing::Status::accepted || home_plate_pitch_view);

            const auto baseline_x_min = std::clamp(m_match_game_fov_prospi_camera_safety_baseline_x_min->value(), 0.0f, 10000.0f);
            const auto baseline_y_min = std::min(
                m_match_game_fov_prospi_camera_safety_baseline_y_min->value(),
                m_match_game_fov_prospi_camera_safety_baseline_y_max->value());
            const auto baseline_y_max = std::max(
                m_match_game_fov_prospi_camera_safety_baseline_y_min->value(),
                m_match_game_fov_prospi_camera_safety_baseline_y_max->value());
            const auto first_base_low_line_camera =
                is_prospi_first_base_low_line_camera(*location, *rotation, raw_fov);
            const auto third_base_low_line_telephoto_camera =
                is_prospi_third_base_low_line_telephoto_camera(*location, *rotation, raw_fov);
            const auto third_base_outfield_line_replay_camera =
                is_prospi_third_base_outfield_line_replay_camera(*location, *rotation, raw_fov);
            const auto dugout_celebration_tracking_camera =
                is_prospi_dugout_celebration_tracking_camera(*location, *rotation, raw_fov);
            const auto pre_celebration_line_camera =
                is_prospi_pre_celebration_line_camera(*location, *rotation, raw_fov);
            const auto close_cutscene_focus_camera =
                is_prospi_close_cutscene_focus_camera(*location, *rotation, raw_fov);
            const auto upper_deck_crowd_overshoot_camera =
                is_prospi_upper_deck_crowd_overshoot_camera(*location, *rotation, raw_fov);
            const auto outfield_facing_home_camera =
                is_prospi_outfield_facing_home_camera(*location, *rotation, raw_fov);
            const auto close_home_line_tracking_camera =
                is_prospi_close_home_line_tracking_camera(*location, *rotation, raw_fov);
            const auto left_field_stadium_back_risk_camera =
                is_prospi_left_field_stadium_back_risk_camera(*location, *rotation, raw_fov);
            const auto elevated_transition_sweep_camera =
                is_prospi_elevated_transition_sweep_camera(*location, *rotation, raw_fov);
            const auto near_home_side_tracking_camera =
                is_prospi_near_home_side_tracking_camera(*location, *rotation, raw_fov);
            const auto low_outfield_under_stands_camera =
                is_prospi_low_outfield_under_stands_camera(*location, *rotation, raw_fov);
            const auto center_field_pitch_up_under_stands_camera =
                is_prospi_center_field_pitch_up_under_stands_camera(*location, *rotation, raw_fov);
            const auto baseline_line_telephoto_camera =
                first_base_low_line_camera ||
                third_base_low_line_telephoto_camera ||
                third_base_outfield_line_replay_camera ||
                (is_prospi_baseline_telephoto_floor_preset(prospi_preset) &&
                 raw_fov <= telephoto_fov &&
                 std::abs(location->z) <= 1000.0f &&
                 camera_y >= baseline_y_min &&
                 camera_y <= baseline_y_max);
            const auto ebaseball_center_field_pitcher_camera =
                is_ebaseball_pro_spirit &&
                is_ebaseball_center_field_pitcher_view(*location, *rotation, raw_fov);
            if (m_match_game_fov_prospi_camera_safety_baseline_rule->value() &&
                ((abs_x >= baseline_x_min &&
                  camera_y >= baseline_y_min &&
                  camera_y <= baseline_y_max) ||
                 baseline_line_telephoto_camera ||
                 close_home_line_tracking_camera ||
                 left_field_stadium_back_risk_camera)) {
                safety_zone = ProSpiCameraSafetyZone::BaselineDugout;
                safety_min_z = std::clamp(m_match_game_fov_prospi_camera_safety_baseline_min_z->value(), -500.0f, 3000.0f);
                if (close_home_line_tracking_camera || left_field_stadium_back_risk_camera) {
                    // These are player/cutscene tracking cameras near field level; keep the floor guard,
                    // but do not lift them to the generic dugout/stadium safety height.
                    safety_zone = ProSpiCameraSafetyZone::FieldFloor;
                    safety_min_z = field_min_z;
                } else if (first_base_low_line_camera) {
                    safety_min_z = std::max(safety_min_z, 450.0f);
                } else if (baseline_line_telephoto_camera) {
                    safety_min_z = std::max(safety_min_z, 350.0f);
                }
            }

            if (dugout_celebration_tracking_camera || guarded_baseline_camera) {
                // Keep recognized celebrations and guarded ground-level pans on the field floor.
                // Rotating through a yaw boundary must not promote a low rig to the stand ceiling.
                safety_zone = ProSpiCameraSafetyZone::FieldFloor;
                safety_min_z = field_min_z;
            }

            if (pre_celebration_line_camera || close_cutscene_focus_camera) {
                // These short cinematic cameras track a player near field level. A dugout/stand-height
                // correction moves the view above the subject and makes adjacent cut IDs appear to jump.
                safety_zone = ProSpiCameraSafetyZone::FieldFloor;
                safety_min_z = field_min_z;
            }

            if (elevated_transition_sweep_camera) {
                // The pre/post celebration sweeps cross the shallow-outfield threshold while pointed at home.
                // Keep them on the field rule so the view does not snap between outfield and neutral handling.
                safety_zone = ProSpiCameraSafetyZone::FieldFloor;
                safety_min_z = field_min_z;
            }

            if (near_home_side_tracking_camera) {
                // Avoid the catcher/near-home side replay collapsing dolly to zero when the floor guard engages.
                safety_zone = ProSpiCameraSafetyZone::FieldFloor;
                safety_min_z = field_min_z;
            }

            const auto stand_x_min = std::clamp(m_match_game_fov_prospi_camera_safety_stand_x_min->value(), 0.0f, 10000.0f);
            const auto stand_y_min = std::min(
                m_match_game_fov_prospi_camera_safety_stand_y_min->value(),
                m_match_game_fov_prospi_camera_safety_stand_y_max->value());
            const auto stand_y_max = std::max(
                m_match_game_fov_prospi_camera_safety_stand_y_min->value(),
                m_match_game_fov_prospi_camera_safety_stand_y_max->value());
            if (m_match_game_fov_prospi_camera_safety_stand_rule->value() &&
                abs_x >= stand_x_min &&
                camera_y >= stand_y_min &&
                camera_y <= stand_y_max &&
                raw_fov <= telephoto_fov &&
                !baseline_line_telephoto_camera &&
                !pre_celebration_line_camera &&
                !close_cutscene_focus_camera &&
                !guarded_dugout_camera && !guarded_baseline_camera) {
                safety_zone = ProSpiCameraSafetyZone::StandCrowd;
                safety_min_z = std::clamp(m_match_game_fov_prospi_camera_safety_stand_min_z->value(), -500.0f, 4000.0f);
            }

            const auto outfield_y_max = std::clamp(m_match_game_fov_prospi_camera_safety_outfield_y_max->value(), -20000.0f, 5000.0f);
            if (m_match_game_fov_prospi_camera_safety_outfield_rule->value() &&
                camera_y <= outfield_y_max &&
                !close_home_line_tracking_camera &&
                !left_field_stadium_back_risk_camera &&
                !elevated_transition_sweep_camera &&
                !near_home_side_tracking_camera &&
                !pre_celebration_line_camera &&
                !close_cutscene_focus_camera &&
                !upper_deck_crowd_overshoot_camera) {
                safety_zone = ProSpiCameraSafetyZone::OutfieldLow;
                safety_min_z = std::clamp(m_match_game_fov_prospi_camera_safety_outfield_min_z->value(), -500.0f, 3000.0f);
            }

            if (m_prospi_cutscene_segment_active) {
                safety_zone = (ProSpiCameraSafetyZone)m_prospi_cutscene_segment_safety_zone;
                switch (safety_zone) {
                case ProSpiCameraSafetyZone::StandCrowd:
                    safety_min_z = std::clamp(
                        m_match_game_fov_prospi_camera_safety_stand_min_z->value(),
                        -500.0f,
                        4000.0f);
                    break;
                case ProSpiCameraSafetyZone::FieldFloor:
                default:
                    safety_zone = ProSpiCameraSafetyZone::FieldFloor;
                    safety_min_z = field_min_z;
                    break;
                }
            }

            auto dolly_before = dolly_offset;
            auto safety_up_offset = 0.0f;
            auto predicted_z = location->z + m_camera_up_offset->value();
            auto safety_active = false;

            const auto signed_safety = uevr::prospi::celebration::signed_safety({
                .gates = guarded_baseline_camera ? baseline_gates : celebration_gates, .camera = celebration_pose, .dolly = dolly_offset,
                .forward = m_camera_forward_offset->value(), .right = m_camera_right_offset->value(),
                .up = m_camera_up_offset->value(), .floor = safety_min_z,
                .max_lift = m_match_game_fov_prospi_camera_safety_max_up_offset->value(),
                .field_zone = safety_zone == ProSpiCameraSafetyZone::FieldFloor,
                .baseline_camera = guarded_baseline_camera,
            });
            if (signed_safety.accepted) {
                dolly_offset = signed_safety.dolly;
                predicted_z = signed_safety.predicted_z;
                safety_up_offset = signed_safety.lift;
                safety_active = safety_up_offset > 0.001f || std::abs(dolly_before - dolly_offset) > 0.001f;
                framing_status = uevr::prospi::framing::Status::celebration_framing;
                if (trace_camera) {
                    trace_camera->framing_candidate_focus = active_dolly_distance;
                    trace_camera->framing_candidate_dolly = dolly_offset;
                }
            } else if (safety_zone != ProSpiCameraSafetyZone::None) {
                // Conservative estimate: forward dolly on a pitched shot can push the virtual view below geometry.
                const auto vertical_factor = std::abs(std::sin(glm::radians(raw_pitch)));
                predicted_z -= std::max(dolly_offset, 0.0f) * vertical_factor;

                if (predicted_z < safety_min_z) {
                    const auto cap_strength = std::clamp(m_match_game_fov_prospi_camera_safety_dolly_cap_strength->value(), 0.0f, 1.0f);
                    if (cap_strength > 0.0f && vertical_factor > 0.001f && dolly_offset > 0.0f) {
                        const auto base_z = location->z + m_camera_up_offset->value();
                        const auto max_safe_dolly = std::max(0.0f, (base_z - safety_min_z) / vertical_factor);
                        auto capped_dolly = std::min(dolly_offset, max_safe_dolly);

                        if (dugout_celebration_tracking_camera ||
                            m_prospi_cutscene_segment_active ||
                            pre_celebration_line_camera ||
                            close_cutscene_focus_camera ||
                            close_home_line_tracking_camera ||
                            near_home_side_tracking_camera) {
                            // Preserve the stable celebration tracking distance and satisfy the small
                            // field-floor correction with the temporary up offset.
                            capped_dolly = dolly_offset;
                        } else if (safety_zone == ProSpiCameraSafetyZone::StandCrowd) {
                            // Stand/crowd telephoto cuts need enough retained dolly to avoid falling back into
                            // ProSpi's flat-camera crowd cull zone. Keep lift safety, but never collapse to zero.
                            capped_dolly = std::min(
                                dolly_offset,
                                std::max(max_safe_dolly, get_prospi_stand_crowd_preserved_dolly(raw_fov)));
                        } else if (safety_zone == ProSpiCameraSafetyZone::BaselineDugout && baseline_line_telephoto_camera) {
                            capped_dolly = std::min(
                                dolly_offset,
                                std::max(max_safe_dolly, get_prospi_baseline_telephoto_preserved_dolly(raw_fov)));
                        } else if (safety_zone == ProSpiCameraSafetyZone::BaselineDugout && raw_fov <= 14.0f) {
                            // Very close dugout/line cuts can report no exact preset and otherwise collapse
                            // the dolly to zero. Keep the current short tracking distance and use a small
                            // lift instead of snapping the subject away.
                            capped_dolly = std::min(
                                dolly_offset,
                                std::max(max_safe_dolly, std::min(dolly_offset, 900.0f)));
                        } else if (safety_zone == ProSpiCameraSafetyZone::OutfieldLow) {
                            if (low_outfield_under_stands_camera) {
                                capped_dolly = std::min(
                                    dolly_offset,
                                    std::max(max_safe_dolly, 6500.0f));
                            } else if (center_field_pitch_up_under_stands_camera) {
                                capped_dolly = std::min(
                                    dolly_offset,
                                    std::max(max_safe_dolly, 5000.0f));
                            } else if (ebaseball_center_field_pitcher_camera || outfield_facing_home_camera) {
                                // Keep the requested pitcher-facing center-field dolly and satisfy the
                                // field floor with the temporary safety up offset instead.
                                capped_dolly = dolly_offset;
                            } else {
                                capped_dolly = std::min(
                                    dolly_offset,
                                    std::max(max_safe_dolly, get_prospi_outfield_safety_preserved_dolly(raw_fov)));
                            }
                        } else if (safety_zone == ProSpiCameraSafetyZone::FieldFloor) {
                            const auto preserved_dolly =
                                get_prospi_field_safety_preserved_dolly(prospi_preset, dolly_offset, *location, *rotation, raw_fov);
                            if (preserved_dolly > 0.0f) {
                                capped_dolly = std::min(dolly_offset, std::max(max_safe_dolly, preserved_dolly));
                            }
                        }

                        dolly_offset = lerp_float(dolly_offset, capped_dolly, cap_strength);
                        predicted_z = base_z - std::max(dolly_offset, 0.0f) * vertical_factor;
                    }

                    safety_up_offset = std::clamp(
                        safety_min_z - predicted_z,
                        0.0f,
                        std::clamp(m_match_game_fov_prospi_camera_safety_max_up_offset->value(), 0.0f, 4000.0f));
                    safety_active = safety_up_offset > 0.001f || std::abs(dolly_before - dolly_offset) > 0.001f;
                }
            }

            if (m_match_game_fov_prospi_native_focus_guard->value()) {
                const auto source = (ProSpiAutoCameraSource)m_prospi_auto_camera_sequencer_source.load(std::memory_order_relaxed);
                const uevr::prospi::trace::Pose focus_pose{
                    {location->x, location->y, location->z}, {rotation->x, rotation->y, rotation->z},
                    raw_fov, 0.0f, 0.0f, true};
                const bool close_camera = uevr::prospi::focus_guard::close_rig({
                    .camera = focus_pose, .zone = (int32_t)safety_zone,
                    .close_camera = close_cutscene_focus_camera || dugout_celebration_tracking_camera || guarded_baseline_camera,
                    .baseline_camera = guarded_baseline_camera,
                });
                const bool focus_options_protected = prospi_calibration_applied || prospi_tv_override_applied || generic_camera_preset_applied ||
                    generic_camera_presets_apply_enabled || camera_cut_stabilizer_enabled ||
                    m_match_game_fov_prospi_actual_clamp->value() || is_decoupled_pitch_enabled() ||
                    m_match_game_fov_prospi_cinematic_camera_assist->value() || m_prospi_cutscene_segment_active ||
                    framing_status == uevr::prospi::framing::Status::accepted;
                const bool focus_settings_protected = focus_options_protected || home_plate_pitch_view;
                const uevr::prospi::focus_guard::Request request{
                    .camera = focus_pose,
                    .camera_manager = (uintptr_t)pcm,
                    .now_ns = uevr::prospi::trace::Recorder::clock_ns(),
                    .mode = m_match_game_fov_prospi_auto_camera_sequencer_mode->value(), .zone = (int32_t)safety_zone,
                    .enabled = true, .prospi = is_prospi, .dolly_enabled = true,
                    .sequencer_enabled = m_match_game_fov_prospi_auto_camera_sequencer->value() &&
                        (m_prospi_auto_camera_sequencer_active.load(std::memory_order_relaxed) || close_camera),
                    .safety_enabled = m_match_game_fov_prospi_camera_safety_guard->value() &&
                        m_match_game_fov_prospi_camera_safety_dolly_cap_strength->value() == 1.0f &&
                        (!close_camera || m_match_game_fov_prospi_camera_safety_field_rule->value()),
                    .protected_camera = focus_settings_protected ||
                        (!close_camera && (signed_safety.accepted || baseline_line_telephoto_camera ||
                            dugout_celebration_tracking_camera || pre_celebration_line_camera ||
                            close_cutscene_focus_camera || close_home_line_tracking_camera || near_home_side_tracking_camera ||
                            left_field_stadium_back_risk_camera || elevated_transition_sweep_camera || upper_deck_crowd_overshoot_camera)),
                    .automatic_source = source == ProSpiAutoCameraSource::RuleAssist || source == ProSpiAutoCameraSource::LearnedNearest,
                    .close_camera = close_camera,
                    .baseline_camera = guarded_baseline_camera,
                    .dolly = dolly_offset, .lift = safety_up_offset, .predicted_z = predicted_z,
                    .floor = safety_min_z, .max_lift = m_match_game_fov_prospi_camera_safety_max_up_offset->value(),
                    .base_fov = base_fov, .forward_offset = m_camera_forward_offset->value(),
                    .right_offset = m_camera_right_offset->value(), .up_offset = m_camera_up_offset->value(),
                };
                uevr::prospi::trace::NativeSource native_source{};
                if (uevr::prospi::focus_guard::eligible(request)) {
                    // Assist uses its own fresh source regardless of diagnostic sampling cadence.
                    native_source = m_prospi_native_focus_probe.capture_native((uintptr_t)pcm);
                    if (trace_camera) { trace_camera->native_source = native_source; }
                }
                auto current_request = request;
                current_request.now_ns = uevr::prospi::trace::Recorder::clock_ns();
                native_focus_dolly_before = dolly_offset; native_focus_lift_before = safety_up_offset;
                native_focus_decision = uevr::prospi::focus_guard::evaluate(current_request, native_source);
                if (native_focus_decision.applied()) {
                    dolly_offset = native_focus_decision.dolly;
                    safety_up_offset = native_focus_decision.lift;
                    predicted_z = native_focus_decision.predicted_z;
                    safety_active = safety_up_offset > 0.001f || std::abs(dolly_before - dolly_offset) > 0.001f;
                }
                auto view_request = current_request;
                view_request.dolly = dolly_offset;
                view_request.lift = safety_up_offset;
                view_request.predicted_z = predicted_z;
                native_focus_view = uevr::prospi::focus_guard::prepare_view(view_request, native_source);
                prospi_authored_source = native_source;
                if (uevr::prospi::trace::valid_source(native_source)) {
                    prospi_native_layout = m_prospi_native_focus_probe.validated_native_layout().value_or(
                        uevr::prospi::trace::native::Layout{});
                }
                {
                    const auto play_mode = (ProSpiPlayCameraMode)m_prospi_auto_camera_sequencer_play_mode.load(std::memory_order_relaxed);
                    const bool presentation = play_mode == ProSpiPlayCameraMode::Unknown ||
                        play_mode == ProSpiPlayCameraMode::TelephotoBaseline || play_mode == ProSpiPlayCameraMode::ReplayCutscene;
                    auto crossing_request = current_request;
                    crossing_request.protected_camera = focus_settings_protected || signed_safety.accepted ||
                        dugout_celebration_tracking_camera || pre_celebration_line_camera;
                    crossing_request.sequencer_enabled = m_match_game_fov_prospi_auto_camera_sequencer->value();
                    crossing_request.safety_enabled = request.safety_enabled && m_match_game_fov_prospi_camera_safety_field_rule->value();
                    prospi_identity_allowed = uevr::prospi::focus_guard::crossing_candidate(crossing_request,
                        presentation && !third_base_outfield_line_replay_camera);
                    prospi_presentation = prospi_identity_allowed && !native_focus_view.valid;
                    prospi_presentation_request = crossing_request;
                    auto near_home_request = crossing_request;
                    near_home_request.protected_camera = focus_options_protected || dugout_celebration_tracking_camera ||
                        pre_celebration_line_camera || third_base_outfield_line_replay_camera;
                    near_home_request.zone = (int32_t)ProSpiCameraSafetyZone::FieldFloor;
                    near_home_request.floor = field_min_z;
                    if (uevr::prospi::focus_guard::crossing_candidate(near_home_request,
                        presentation || play_mode == ProSpiPlayCameraMode::PitchBatterView,
                        uevr::prospi::focus_guard::AuthoredScope::near_home_crossing)) {
                        // A soft preset label cannot veto the recorded interview's proved target crossing.
                        // All manual/calibration protections remain hard gates; in-front shots are unchanged.
                        prospi_presentation_request = near_home_request;
                        prospi_authored_scope = uevr::prospi::focus_guard::AuthoredScope::near_home_crossing;
                        prospi_identity_allowed = prospi_presentation = true;
                    }
                    if (prospi_identity_allowed) {
                        // Read the authored focus when the actual view consumes it, after native camera publication.
                        // The pre-tick PCM cache can still describe the preceding cut here.
                        prospi_native_layout = m_prospi_native_focus_probe.validated_native_layout().value_or(
                            uevr::prospi::trace::native::Layout{});
                    }
                    // A saved automatic match is not a manual camera override.
                    // The pose only admits observation. Current view geometry must prove the miss.
                    const bool field_rule = m_match_game_fov_prospi_camera_safety_field_rule->value();
                    const bool outward_outfield_window = is_ebaseball_pro_spirit && play_mode == ProSpiPlayCameraMode::BallFollow &&
                        safety_zone == ProSpiCameraSafetyZone::OutfieldLow && m_match_game_fov_prospi_camera_safety_outfield_rule->value() &&
                        request.automatic_source && !prospi_calibration_applied && supports_prospi_automatic_window(*this);
                    const bool center_replay = outward_outfield_window &&
                        !m_match_game_fov_prospi_center_field_dolly_override->value() &&
                        framing_status == uevr::prospi::framing::Status::accepted &&
                        source == ProSpiAutoCameraSource::LearnedNearest && prospi_preset == ProSpiCameraPreset::CenterFieldTelephoto &&
                        uevr::prospi::slow_shots::center_replay(focus_pose) &&
                        !uevr::prospi::tv_pitching::candidate(focus_pose.location);
                    const bool low_home_ball_follow_window = is_ebaseball_pro_spirit && field_rule &&
                        play_mode == ProSpiPlayCameraMode::BallFollow && safety_zone == ProSpiCameraSafetyZone::FieldFloor &&
                        prospi_preset == ProSpiCameraPreset::None && request.automatic_source && !focus_settings_protected &&
                        !dugout_celebration_tracking_camera && !pre_celebration_line_camera &&
                        (uevr::prospi::focus_guard::near_home_ball_follow_rig(focus_pose) ||
                            (source == ProSpiAutoCameraSource::RuleAssist && m_matchday.ease.load(std::memory_order_relaxed) &&
                                uevr::prospi::focus_guard::home_intro_rig(focus_pose))) && supports_prospi_automatic_window(*this);
                    if (is_ebaseball_pro_spirit && (field_rule || outward_outfield_window)) {
                        using PanScope = uevr::prospi::focus_guard::AuthoredScope;
                        auto corner_pan = PanScope::presentation;
                        if (play_mode == ProSpiPlayCameraMode::BallFollow && source == ProSpiAutoCameraSource::LearnedNearest &&
                            !focus_settings_protected && !native_focus_decision.applied()) {
                            // The close-rig guard can hand off mid-pan as the lens passes 24 degrees.
                            if (field_rule && signed_safety.accepted && prospi_preset == ProSpiCameraPreset::FirstBaseCornerLow &&
                                !m_match_game_fov_prospi_first_base_corner_low_dolly_override->value() &&
                                uevr::prospi::focus_guard::corner_rig(request, PanScope::corner_dugout) &&
                                supports_prospi_automatic_window(*this)) {
                                corner_pan = PanScope::corner_dugout;
                            } else if (outward_outfield_window && outfield_facing_home_camera &&
                                prospi_preset == ProSpiCameraPreset::ThirdBaseCornerLow &&
                                !m_match_game_fov_prospi_third_base_sweep_dolly_override->value() &&
                                uevr::prospi::focus_guard::corner_rig(request, PanScope::corner_pitcher)) {
                                corner_pan = PanScope::corner_pitcher;
                            }
                        }
                        // A soft Pitch/Batter label can also describe a player
                        // pan. Fixed gameplay presets remain protected; the new
                        // scope still needs a fresh, proved framing failure.
                        const bool home_pan_presentation = uevr::prospi::repair::admit_home_pan(focus_pose, {
                            .ebaseball = is_ebaseball_pro_spirit, .presentation = presentation,
                            .pitch_label = play_mode == ProSpiPlayCameraMode::PitchBatterView,
                            .protected_preset = prospi_preset == ProSpiCameraPreset::GameplayBehindPlate ||
                                prospi_preset == ProSpiCameraPreset::HomePlateWaistHigh ||
                                prospi_preset == ProSpiCameraPreset::HomePlateWaistHighReverse,
                            .celebration = dugout_celebration_tracking_camera || pre_celebration_line_camera,
                        });
                        const auto recorded_pan = uevr::prospi::repair::admit_recorded_pan(focus_pose, {
                            .dugout_entry = safety_zone == ProSpiCameraSafetyZone::StandCrowd &&
                                play_mode == ProSpiPlayCameraMode::CrowdStandRisk && prospi_preset == ProSpiCameraPreset::None,
                            .upward_home = safety_zone == ProSpiCameraSafetyZone::FieldFloor &&
                                play_mode == ProSpiPlayCameraMode::ReplayCutscene && prospi_preset == ProSpiCameraPreset::LowInfieldSideCloseUp,
                            .podium_closeup = safety_zone == ProSpiCameraSafetyZone::FieldFloor &&
                                play_mode == ProSpiPlayCameraMode::PitchBatterView && prospi_preset == ProSpiCameraPreset::FirstBaseWideTelephoto,
                            .first_base_corner = safety_zone == ProSpiCameraSafetyZone::FieldFloor &&
                                (play_mode == ProSpiPlayCameraMode::TelephotoBaseline || play_mode == ProSpiPlayCameraMode::CrowdStandRisk) &&
                                prospi_preset == ProSpiCameraPreset::FirstBaseCornerLow,
                            .first_base_dugout = (safety_zone == ProSpiCameraSafetyZone::FieldFloor || safety_zone == ProSpiCameraSafetyZone::StandCrowd) &&
                                (((play_mode == ProSpiPlayCameraMode::TelephotoBaseline || play_mode == ProSpiPlayCameraMode::CrowdStandRisk) &&
                                    prospi_preset == ProSpiCameraPreset::None) || (play_mode == ProSpiPlayCameraMode::ReplayCutscene &&
                                    prospi_preset == ProSpiCameraPreset::FirstBaseTelephoto)),
                        });
                        const bool recorded = uevr::prospi::focus_guard::recorded_pan_scope(recorded_pan);
                        const bool recorded_first_base = uevr::prospi::focus_guard::recorded_first_base_scope(recorded_pan);
                        auto repair_camera = current_request;
                        if (low_home_ball_follow_window && uevr::prospi::focus_guard::home_intro_rig(focus_pose)) {
                            repair_camera.home_intro_dolly = base_dolly_distance * (1.0f - scale);
                        }
                        repair_camera.protected_camera = false;
                        repair_camera.sequencer_enabled = m_match_game_fov_prospi_auto_camera_sequencer->value();
                        repair_camera.automatic_source = request.automatic_source ||
                            (!recorded && source == ProSpiAutoCameraSource::ExactCalibration);
                        prospi_framing_repair = {
                            .camera = repair_camera, .field_floor = field_min_z, .legacy_floor = safety_min_z,
                            .smoothing = m_match_game_fov_prospi_auto_camera_sequencer_smoothing->value(),
                            .rendering_method = m_rendering_method->value(),
                            .ebaseball = true,
                            .manual_controls = (recorded && prospi_calibration_applied) ||
                                prospi_tv_override_applied || generic_camera_preset_applied ||
                                generic_camera_presets_apply_enabled || camera_cut_stabilizer_enabled ||
                                m_match_game_fov_prospi_actual_clamp->value() || is_decoupled_pitch_enabled() ||
                                m_match_game_fov_prospi_cinematic_camera_assist->value() || m_prospi_cutscene_segment_active,
                            .protected_camera = (home_plate_pitch_view && !home_pan_presentation) || third_base_outfield_line_replay_camera ||
                                play_mode == ProSpiPlayCameraMode::AerialEstablishing ||
                                (framing_status == uevr::prospi::framing::Status::accepted && !center_replay) ||
                                (recorded && !recorded_first_base &&
                                    (dugout_celebration_tracking_camera || pre_celebration_line_camera)),
                            .home_pan = home_pan_presentation,
                            .recorded_pan = recorded_pan,
                            .allow_automatic_window = field_rule && (presentation || play_mode == ProSpiPlayCameraMode::PitchBatterView) &&
                                request.automatic_source && !prospi_calibration_applied && !home_plate_pitch_view &&
                                prospi_preset != ProSpiCameraPreset::GameplayBehindPlate &&
                                prospi_preset != ProSpiCameraPreset::HomePlateWaistHigh &&
                                prospi_preset != ProSpiCameraPreset::HomePlateWaistHighReverse &&
                                prospi_preset != ProSpiCameraPreset::TVBroadcast && supports_prospi_automatic_window(*this),
                            .ball_follow = play_mode == ProSpiPlayCameraMode::BallFollow,
                            .allow_outward_outfield = outward_outfield_window && !center_replay,
                            .allow_near_home_ball_follow = low_home_ball_follow_window,
                            .center_replay_ceiling = center_replay ? prospi_outfield_pan_focus * (1.0f - scale) : 0.0f,
                            .corner_pan = corner_pan,
                            .ease_recovery = m_matchday.ease.load(std::memory_order_relaxed),
                        };
                        if (const auto selected = uevr::prospi::repair::select(prospi_framing_repair)) {
                            prospi_native_layout = m_prospi_native_focus_probe.validated_native_layout().value_or(
                                uevr::prospi::trace::native::Layout{});
                            prospi_framing_repair.ebaseball = uevr::prospi::trace::native::ebaseball_layout(prospi_native_layout);
                            prospi_framing_identity_only = !prospi_identity_allowed && prospi_framing_repair.ebaseball &&
                                uevr::prospi::focus_guard::live_stereo_window_scope(*selected);
                            prospi_identity_allowed = prospi_identity_allowed || prospi_framing_repair.ebaseball;
                        } else {
                            prospi_framing_repair.ebaseball = false;
                        }
                    }
                }
                if (trace_camera) {
                    trace_camera->native_focus_guard_status = (int32_t)native_focus_decision.status;
                    trace_camera->native_focus_guard_applied = native_focus_decision.applied();
                    trace_camera->native_focus_guard_dolly_before = native_focus_dolly_before;
                    trace_camera->native_focus_guard_lift_before = native_focus_lift_before;
                    trace_camera->native_focus_guard_end_z = native_focus_decision.end_z;
                    trace_camera->native_focus_guard_depth = native_focus_decision.target_depth;
                    trace_camera->native_focus_guard_floor = safety_min_z;
                    trace_camera->native_focus_guard_zone = (int32_t)safety_zone;
                    trace_camera->native_focus_guard_protected = request.protected_camera;
                }
            }

            update_prospi_camera_safety_state(
                safety_active,
                safety_active ? safety_zone : ProSpiCameraSafetyZone::None,
                safety_active ? safety_min_z : 0.0f,
                safety_active ? predicted_z : 0.0f,
                safety_active ? safety_up_offset : 0.0f,
                dolly_before,
                dolly_offset,
                prospi_camera_id,
                prospi_preset);
        } else {
            update_prospi_camera_safety_state(false);
        }

        m_game_fov_dolly_offset.store(dolly_offset, std::memory_order_relaxed);
        if (is_prospi && location && rotation && m_match_game_fov_prospi_native_focus_guard->value() &&
            m_match_game_fov_prospi_auto_camera_sequencer_mode->value() == 3) {
            const auto source = (ProSpiAutoCameraSource)m_prospi_auto_camera_sequencer_source.load(std::memory_order_relaxed);
            const bool automatic = !prospi_calibration_applied && !prospi_tv_override_applied && !generic_camera_preset_applied &&
                !generic_camera_presets_apply_enabled && !camera_cut_stabilizer_enabled &&
                !m_match_game_fov_prospi_actual_clamp->value() &&
                (source == ProSpiAutoCameraSource::RuleAssist || source == ProSpiAutoCameraSource::LearnedNearest);
            bool tv_pitching = false;
            const bool director_probe = m_matchday.stand.needs_pitch() &&
                (is_ebaseball_pro_spirit || m_prospi_subject_edition.load() == int(uevr::prospi::subject::Edition::prospi2025));
            const auto expanded_tv = is_ebaseball_pro_spirit && m_matchday.extended.load(std::memory_order_relaxed);
            uevr::prospi::tv_pitching::Tunings tv_tunings{};
            if ((is_ebaseball_pro_spirit && m_prospi_tv_pitching_placement->value()) || director_probe) {
                using namespace uevr::prospi::tv_pitching;
                m_prospi_tv_pitching_status.store(Status::off, std::memory_order_relaxed);
                m_prospi_tv_pitching_role.store(UINT32_MAX, std::memory_order_relaxed);
                if (automatic && candidate({location->x, location->y, location->z}, expanded_tv || director_probe) &&
                    supports_prospi_automatic_window(*this) && !m_prospi_cutscene_segment_active &&
                    !is_decoupled_pitch_enabled() && !m_match_game_fov_prospi_cinematic_camera_assist->value() &&
                    m_camera_forward_offset->value() == 0 && m_camera_right_offset->value() == 0 &&
                    m_camera_up_offset->value() == 0) {
                    const auto layout = m_prospi_native_focus_probe.validated_native_layout();
                    if (layout && m_prospi_native_focus_probe.prepare_tv_pitching(*layout)) {
                        prospi_native_layout = *layout;
                        prospi_framing_identity_only = prospi_framing_identity_only || !prospi_identity_allowed;
                        prospi_identity_allowed = true;
                        tv_pitching = true;
                        tv_tunings = {m_prospi_tv_ballpark_tuning.load(std::memory_order_relaxed),
                            m_prospi_tv_overhead_tuning.load(std::memory_order_relaxed)};
                    } else {
                        m_prospi_tv_pitching_status.store(Status::unsupported, std::memory_order_relaxed);
                    }
                }
            }
            bool player_focus = false;
            if (is_ebaseball_pro_spirit && automatic && !tv_pitching &&
                uevr::prospi::player_focus::candidate({location->x, location->y, location->z}, raw_fov) !=
                    uevr::prospi::player_focus::Rig::none &&
                prospi_dolly_source == std::string_view{"SmartAssist"} && !m_prospi_cutscene_segment_active &&
                !is_decoupled_pitch_enabled() && !m_match_game_fov_prospi_cinematic_camera_assist->value() &&
                m_match_game_fov_prospi_camera_safety_guard->value() &&
                m_match_game_fov_prospi_camera_safety_outfield_rule->value() &&
                m_match_game_fov_prospi_camera_safety_dolly_cap_strength->value() == 1 &&
                m_camera_forward_offset->value() == 0 && m_camera_right_offset->value() == 0 &&
                m_camera_up_offset->value() == 0 && supports_prospi_automatic_window(*this)) {
                const auto layout = m_prospi_native_focus_probe.validated_native_layout();
                if (layout && uevr::prospi::tv_pitching::match_layout(*layout) == &uevr::prospi::tv_pitching::baseball &&
                    m_prospi_native_focus_probe.prepare_tv_pitching(*layout)) {
                    prospi_native_layout = *layout;
                    prospi_framing_identity_only = prospi_framing_identity_only || !prospi_identity_allowed;
                    prospi_identity_allowed = true;
                    player_focus = true;
                }
            }
            identify_prospi_subject_edition(prospi_native_layout);
            if (is_ebaseball_pro_spirit && automatic && m_matchday.preserve_plate.load(std::memory_order_relaxed) &&
                m_matchday.stand.active.load(std::memory_order_relaxed) &&
                m_prospi_subject_edition.load() == int(uevr::prospi::subject::Edition::ebaseball) &&
                m_prospi_native_focus_probe.validated_native_layout()) {
                m_prospi_native_focus_probe.prepare_tv_pitching(m_prospi_subject_layout);
            }
            uevr::prospi::shot::Identity shot_identity{};
            const auto published_at = uevr::prospi::trace::Recorder::clock_ns();
            if (prospi_identity_allowed && !is_decoupled_pitch_enabled() && !m_match_game_fov_prospi_cinematic_camera_assist->value() &&
                !m_prospi_cutscene_segment_active &&
                m_prospi_view_identity_probe.capture_identity(world, pcm, shot_identity)) {
                if (uevr::prospi::trace::valid_source(prospi_authored_source)) {
                    shot_identity.native_camera = prospi_authored_source.object;
                    shot_identity.camera_actor = prospi_authored_source.camera_actor;
                } else if (published_at >= m_prospi_last_view_identity_time &&
                    published_at - m_prospi_last_view_identity_time <= 250'000'000 &&
                    uevr::prospi::shot::compare(shot_identity, m_prospi_last_view_identity) ==
                        uevr::prospi::shot::Change::unchanged) {
                    shot_identity.native_camera = m_prospi_last_view_identity.native_camera;
                    shot_identity.camera_actor = m_prospi_last_view_identity.camera_actor;
                }
            }
            m_prospi_camera_cut_offsets.publish({
                .camera = {{location->x, location->y, location->z}, {rotation->x, rotation->y, rotation->z},
                    raw_fov, 0.0f, 0.0f, true},
                .dolly = dolly_offset, .lift = m_prospi_camera_safety_up_offset.load(std::memory_order_relaxed),
                .time_ns = published_at,
                .automatic = automatic,
                .view_focus = native_focus_view,
                .identity = shot_identity, .native_layout = prospi_native_layout,
                .presentation_request = prospi_presentation_request,
                .publisher_thread = GetCurrentThreadId(), .presentation = prospi_presentation,
                .scope = prospi_authored_scope,
                .framing_repair = prospi_framing_repair,
                .framing_identity_only = prospi_framing_identity_only,
                .observation_pcm = (uintptr_t)pcm,
                .tv_pitching = tv_pitching,
                .tv_tunings = tv_tunings,
                .expanded_tv = expanded_tv, .observation_world = (uintptr_t)world,
                .observation_fov = base_fov,
                .director_probe = director_probe,
                .player_focus = player_focus,
            }, prospi_cut_epoch);
        }
        if (trace_camera) { trace_camera->dolly_after = dolly_offset; }
    } else {
        m_game_fov_dolly_offset.store(0.0f, std::memory_order_relaxed);
        update_prospi_camera_safety_state(false);
    }
}

bool VR::uses_prospi_camera_cut_guard() const {
    return m_match_game_fov->value() && m_match_game_fov_dolly->value() &&
        m_match_game_fov_prospi_native_focus_guard->value() &&
        m_match_game_fov_prospi_auto_camera_sequencer->value() &&
        m_match_game_fov_prospi_auto_camera_sequencer_mode->value() == 3 && is_prospi_executable();
}

VR::CameraViewOffsets VR::get_camera_view_offsets(const uevr::prospi::trace::Pose& input, uint64_t frame, bool primary_eye, bool right_eye) const {
    ZoneScopedN("ProSpi/Resolve eye camera offsets");
    const CameraViewOffsets legacy{get_camera_forward_offset(), get_camera_right_offset(), get_camera_up_offset()};
    if (!uses_prospi_camera_cut_guard()) {
        m_prospi_current_view_status.store(0, std::memory_order_relaxed);
        m_prospi_framing_repair_status.store(0, std::memory_order_relaxed);
        return legacy;
    }
    const auto snapshot = m_prospi_camera_cut_offsets.read();
    const auto now = uevr::prospi::trace::Recorder::clock_ns();
    const auto observed = [&](CameraViewOffsets result, unsigned live_pitch_park = UINT32_MAX) {
        if ((!primary_eye && !right_eye) || !snapshot || snapshot->publisher_thread != GetCurrentThreadId() ||
            now < snapshot->time_ns || now - snapshot->time_ns > 250'000'000) { return result; }
        auto& md = m_matchday;
        auto& stand = md.stand;
        if (stand.saved.load(std::memory_order_relaxed) || stand.recording.load(std::memory_order_relaxed) ||
            stand.armed.load(std::memory_order_relaxed)!=uevr::prospi::matchday::Mode::manual ||
            stand.command.load(std::memory_order_acquire) != uevr::prospi::matchday::Command::none) {
            if (snapshot->automatic && !m_disable_vr && !is_decoupled_pitch_enabled() &&
                !m_match_game_fov_prospi_cinematic_camera_assist->value() &&
                m_prospi_subject_edition.load(std::memory_order_acquire) > 0 && supports_prospi_automatic_window(*this) &&
                result.status != uevr::prospi::cut_guard::Status::unavailable &&
                result.status != uevr::prospi::cut_guard::Status::identity_changed &&
                result.status != uevr::prospi::cut_guard::Status::stale) {
                using Phase = uevr::prospi::matchday::broadcast::Phase;
                const auto play=ProSpiPlayCameraMode(m_prospi_auto_camera_sequencer_play_mode.load(std::memory_order_relaxed));
                const auto phase=m_prospi_cutscene_segment_active || snapshot->presentation ||
                    play==ProSpiPlayCameraMode::ReplayCutscene || play==ProSpiPlayCameraMode::TelephotoBaseline ||
                    play==ProSpiPlayCameraMode::AerialEstablishing ? Phase::show :
                    play==ProSpiPlayCameraMode::BallFollow ? Phase::action : Phase::unknown;
                if (stand.sample(snapshot->observation_world,snapshot->observation_pcm,snapshot->epoch,frame,now,
                    primary_eye,{input.location,input.rotation,{result.forward,result.right,result.up},input.valid},
                    result.status == uevr::prospi::cut_guard::Status::discontinuity,
                    [this]() noexcept {
                        return uevr::prospi::trace::CameraProbe::spectator_park(m_prospi_subject_layout);
                    },live_pitch_park,m_prospi_subject_edition.load()==int(uevr::prospi::subject::Edition::prospi2025),
                    &snapshot->identity,phase,[&](unsigned park) noexcept {
                        return m_prospi_native_focus_probe.replay_at_cut(m_prospi_subject_layout,snapshot->observation_world,park);
                    }).valid) {
                    result.seat = &stand.pair;
                    result.forward = stand.pair.offsets[0];
                    result.right = stand.pair.offsets[1];
                    result.up = stand.pair.offsets[2];
                    result.repair_reason = {};
                }
            } else if (primary_eye) { stand.reset(); }
        }
        if (md.preserve_plate.load(std::memory_order_relaxed) && m_prospi_player_thread.load() == GetCurrentThreadId()) {
            namespace ps = uevr::prospi;
            auto& window = md.plate_window;
            if (result.seat && stand.active.load() && stand.command.load() == ps::matchday::Command::none &&
                m_prospi_player_native_ready.load(std::memory_order_acquire) && md.plate_supported &&
                m_prospi_player_visibility_mode.load() == uint8_t(ProSpiPlayerVisibilityMode::BALANCED) &&
                snapshot->observation_world == m_prospi_player_world && stand.seat_park == stand.park.load() &&
                stand.seat_park < ps::tv_pitching::park_count(false) && !m_prospi_cutscene_segment_active &&
                result.status != ps::cut_guard::Status::discontinuity && !snapshot->player_focus &&
                ps::plate::behind_plate(snapshot->camera, input) &&
                (primary_eye || m_prospi_native_focus_probe.replay_at_cut(m_prospi_subject_layout,
                    snapshot->observation_world, stand.seat_park) == ps::tv_pitching::Replay::live)) {
                window.eye(primary_eye, {snapshot->observation_world, snapshot->observation_pcm,
                    m_prospi_player_scope.load(), m_prospi_player_visibility_balanced_generation.load(), stand.seat_park},
                    m_prospi_player_tick.load(), snapshot->epoch, frame, steady_clock_ms(),
                    ps::matchday::seats::neutral(*result.seat));
            } else {
                window.close();
            }
        }
        auto& comfort=md.comfort;
        if (comfort.vertical.load(std::memory_order_relaxed) || comfort.turn.load(std::memory_order_relaxed) ||
            comfort.dim.load(std::memory_order_relaxed)) {
            namespace ps=uevr::prospi;
            const auto mode=ProSpiPlayCameraMode(m_prospi_auto_camera_sequencer_play_mode.load(std::memory_order_relaxed));
            const bool cinematic=snapshot->automatic && snapshot->presentation && !snapshot->tv_pitching &&
                (mode==ProSpiPlayCameraMode::TelephotoBaseline || mode==ProSpiPlayCameraMode::ReplayCutscene) &&
                !snapshot->presentation_request.protected_camera && !result.seat &&
                result.status==ps::cut_guard::Status::unchanged && result.repair_reason==ps::repair::Reason::off &&
                !m_disable_vr && !is_decoupled_pitch_enabled() && !m_match_game_fov_prospi_cinematic_camera_assist->value() &&
                m_camera_forward_offset->value()==0 && m_camera_right_offset->value()==0 && m_camera_up_offset->value()==0 &&
                m_prospi_subject_edition.load()>0 && supports_prospi_automatic_window(*this);
            const ps::matchday::Seat pose{input.location,input.rotation,{result.forward,result.right,result.up},input.valid};
            result.eased=comfort.sample(primary_eye,snapshot->epoch,frame,now,snapshot->identity,cinematic,
                result.seat!=nullptr,result.seat ? *result.seat : pose);
        }
        if (primary_eye && md.recorder.enabled.load(std::memory_order_acquire) && md.seen_epoch != snapshot->epoch) {
            md.seen_epoch = snapshot->epoch;
            auto& s = md.pending;
            s = {.ns=now,.frame=frame,.x=input.location[0],.y=input.location[1],.z=input.location[2],
                .pitch=input.rotation[0],.yaw=input.rotation[1],.fov=snapshot->camera.fov,
                .dolly=result.forward,.lift=result.up,
                .preset=m_match_game_fov_prospi_preset.load(std::memory_order_relaxed),
                .mode=m_prospi_auto_camera_sequencer_play_mode.load(std::memory_order_relaxed),
                .guard=int(result.status),.repair=int(result.repair_reason),.rig=int(md.last_rig),
                .shadows=int(md.shadows),.relief=md.relief.load(std::memory_order_relaxed),
                .right=result.right,.pinned=result.seat != nullptr};
            // Preserve the source separately from the seat. These are existing
            // hook counters, not a new visibility pass or a draw-count estimate.
            s.source_pos = input.location;
            s.source_rot = input.rotation;
            s.rhi_pages = native_rhi_command_page_checks_requested();
            s.single_roof = md.roof_check.load(std::memory_order_relaxed);
            s.native_pages = native_stereo_fix_page_checks_requested();
            s.source_valid = input.valid && snapshot->observation_world && snapshot->observation_pcm &&
                snapshot->camera.valid && s.fov > 0 && s.fov < 179 &&
                (is_ebaseball_pro_spirit_variant() || m_prospi_subject_edition.load() == int(uevr::prospi::subject::Edition::prospi2025));
            s.preshadows = int(md.pre_status.load(std::memory_order_relaxed));
            s.cull_calls = m_prospi_spectator_world_cull_call_count.load(std::memory_order_relaxed);
            s.instances = m_prospi_spectator_world_cull_last_num_instances.load(std::memory_order_relaxed);
            s.lods = m_prospi_spectator_world_cull_last_num_lods.load(std::memory_order_relaxed);
            s.cot_in = m_prospi_spectator_world_cull_last_horizontal_before.load(std::memory_order_relaxed);
            s.cot_out = m_prospi_spectator_world_cull_last_horizontal_after.load(std::memory_order_relaxed);
            s.slope_in = m_prospi_spectator_world_cull_last_lod_slope_before.load(std::memory_order_relaxed);
            s.slope_out = m_prospi_spectator_world_cull_last_lod_slope_after.load(std::memory_order_relaxed);
            s.bias_out = m_prospi_spectator_world_cull_last_lod_bias_after.load(std::memory_order_relaxed);
            s.player_calls = m_prospi_player_visibility_call_count.load(std::memory_order_relaxed);
            s.restored = m_prospi_player_visibility_forced_count.load(std::memory_order_relaxed);
            s.intentional_off = m_prospi_player_visibility_intentional_off_count.load(std::memory_order_relaxed);
            if (const auto* seat = result.seat) {
                if (stand.selected.load()<uevr::prospi::matchday::seats::count) { s.seat_index=int(stand.selected.load()); }
                s.x = seat->pos[0]; s.y = seat->pos[1]; s.z = seat->pos[2];
                s.pitch = seat->rotation[0]; s.yaw = seat->rotation[1];
            }
            // Reuse existing evidence. No extra camera read just for recording.
            const auto& n = result.current_source;
            if (!s.pinned && uevr::prospi::trace::source_matches_input(n,input,snapshot->observation_pcm,now) &&
                now-n.time_ns <= 50'000'000) {
                s.record_aim(n,snapshot->observation_fov);
            }
        } else if (right_eye && md.pending.ns && md.seen_epoch == snapshot->epoch && md.pending.frame == frame) {
            auto& s = md.pending;
            s.paired = true;
            s.eye_delta = (std::max)({std::abs(s.dolly-result.forward),std::abs(s.right-result.right),
                std::abs(s.lift-result.up)});
        }
        if (primary_eye && !result.seat) { observe_prospi_subject_view(input, frame, now, *snapshot, result); }
        return result;
    };
    auto decision = snapshot ? uevr::prospi::cut_guard::evaluate(*snapshot, input, now) :
        uevr::prospi::cut_guard::Decision{uevr::prospi::cut_guard::Status::unavailable};
    const auto base_forward = m_camera_forward_offset->value(), base_up = m_camera_up_offset->value();
    const auto repair_scope = snapshot ? uevr::prospi::repair::select(snapshot->framing_repair) : std::nullopt;
    const bool live_stereo_window = repair_scope && uevr::prospi::focus_guard::live_stereo_window_scope(*repair_scope);
    const bool outfield = repair_scope && uevr::prospi::focus_guard::outfield_scope(*repair_scope);
    const bool repair_enabled = repair_scope && (!live_stereo_window || supports_prospi_automatic_window(*this)) &&
        snapshot->framing_repair.rendering_method == m_rendering_method->value() &&
        uevr::prospi::repair::matches_offsets(snapshot->framing_repair, base_forward, legacy.right, base_up) &&
        m_match_game_fov_prospi_camera_safety_guard->value() &&
        (outfield ? m_match_game_fov_prospi_camera_safety_outfield_rule->value() : m_match_game_fov_prospi_camera_safety_field_rule->value()) &&
        m_match_game_fov_prospi_camera_safety_dolly_cap_strength->value() == 1 &&
        !is_decoupled_pitch_enabled() && !m_match_game_fov_prospi_actual_clamp->value() &&
        !m_match_game_fov_prospi_cinematic_camera_assist->value();
    const bool tv_enabled = snapshot && snapshot->tv_pitching && snapshot->automatic && !repair_enabled &&
        (m_prospi_tv_pitching_placement->value() || snapshot->director_probe) && supports_prospi_automatic_window(*this) &&
        base_forward == 0 && legacy.right == 0 && base_up == 0 &&
        !is_decoupled_pitch_enabled() && !m_match_game_fov_prospi_cinematic_camera_assist->value();
    const bool focus_enabled = snapshot && snapshot->player_focus && snapshot->automatic && (primary_eye || right_eye) &&
        base_forward == 0 && legacy.right == 0 && base_up == 0 &&
        m_match_game_fov_prospi_camera_safety_guard->value() &&
        m_match_game_fov_prospi_camera_safety_outfield_rule->value() &&
        m_match_game_fov_prospi_camera_safety_dolly_cap_strength->value() == 1 &&
        !m_match_game_fov_prospi_actual_clamp->value() && !is_decoupled_pitch_enabled() &&
        !m_match_game_fov_prospi_cinematic_camera_assist->value() && supports_prospi_automatic_window(*this);
    const bool strict_cache = repair_enabled || tv_enabled || focus_enabled;
    if (snapshot && !snapshot->automatic && !repair_enabled) {
        m_prospi_current_view_status.store(0, std::memory_order_relaxed);
        m_prospi_framing_repair_status.store(0, std::memory_order_relaxed);
        return observed(legacy);
    }
    // The free camera jumps by up to 19 m on trigger release. Only the
    // verified current rig can replace the normal cut fallback in that case.
    const bool discontinuity = decision.status == uevr::prospi::cut_guard::Status::discontinuity;
    if (snapshot && (!snapshot->framing_identity_only || strict_cache) &&
        snapshot->publisher_thread == GetCurrentThreadId() && snapshot->identity.valid &&
        decision.status != uevr::prospi::cut_guard::Status::stale &&
        decision.status != uevr::prospi::cut_guard::Status::unavailable &&
        (!discontinuity || focus_enabled)) {
        const auto current_eye_margin = [&](bool scaled) {
            const auto radius = std::max(glm::length(glm::vec3{get_eye_offset(VRRuntime::Eye::LEFT)}),
                glm::length(glm::vec3{get_eye_offset(VRRuntime::Eye::RIGHT)}));
            return radius * get_world_to_meters() * (scaled ? get_world_scale() : 1.0f);
        };
        const auto cache_margin = repair_enabled && !live_stereo_window ? current_eye_margin(true) : 0.0f;
        if (const auto cached = m_prospi_camera_view_cache.read(snapshot->epoch, frame, input, now,
                strict_cache, cache_margin, tv_enabled, focus_enabled)) {
            decision = *cached;
        } else {
            uevr::prospi::shot::Identity current{};
            m_prospi_view_identity_probe.capture_identity(reinterpret_cast<sdk::UObjectBase*>(snapshot->identity.world.address),
                reinterpret_cast<sdk::UObjectBase*>(snapshot->identity.manager.address), current);
            uevr::prospi::trace::NativeSource native{};
            const bool legacy_native = snapshot->presentation || snapshot->identity.native_camera ||
                snapshot->presentation_request.enabled || repair_enabled;
            if (current.valid && snapshot->native_layout.base && (legacy_native || tv_enabled || focus_enabled)) {
                native = uevr::prospi::trace::CameraProbe::capture_native_view(snapshot->native_layout,
                    snapshot->identity.manager.address);
                if (legacy_native && uevr::prospi::trace::valid_source(native)) {
                    current.native_camera = native.object; current.camera_actor = native.camera_actor;
                }
            }
            const auto sampled_at = uevr::prospi::trace::Recorder::clock_ns();
            std::optional<uevr::prospi::player_focus::Placement> focus;
            if (focus_enabled && sampled_at >= snapshot->time_ns && sampled_at - snapshot->time_ns <= 50'000'000) {
                focus = uevr::prospi::player_focus::place(snapshot->camera, input, snapshot->identity, current,
                    native, sampled_at, decision.dolly, decision.lift,
                    m_match_game_fov_prospi_camera_safety_outfield_min_z->value(),
                    m_match_game_fov_prospi_camera_safety_max_up_offset->value(), [&](auto rig) noexcept {
                        namespace pf = uevr::prospi::player_focus;
                        pf::Owner owner;
                        if (!m_prospi_native_focus_probe.owns_player_focus(snapshot->native_layout, native, current.world.address, owner)) {
                            return 0u;
                        }
                        if (rig != pf::Rig::orbit) { return owner.role == 15 ? pf::default_dm : 0u; }
                        auto& distances = m_matchday.focus;
                        if (distances.last_park.load(std::memory_order_relaxed) != owner.park) {
                            distances.last_park.store(owner.park, std::memory_order_relaxed);
                        }
                        return distances.get(owner.park);
                    });
            }
            uevr::prospi::focus_guard::StereoWindow stereo{};
            std::optional<float> unscaled_margin;
            if (!focus && !discontinuity && repair_enabled && live_stereo_window && uevr::prospi::trace::valid_source(native)) {
                // Pin optics and separation together on the first matching eye; never wait for a new packet.
                if (const auto runtime = get_runtime(); runtime && runtime->is_openxr()) {
                    std::shared_lock pose_lock{runtime->pose_mtx, std::defer_lock};
                    // This scope relies on the full pose/optics pair. OpenXR publishes pose before optics.
                    const bool stable_pose = (repair_scope != uevr::prospi::focus_guard::AuthoredScope::near_home_ball_follow &&
                        repair_scope != uevr::prospi::focus_guard::AuthoredScope::center_replay &&
                        !uevr::prospi::focus_guard::corner_scope(*repair_scope)) || pose_lock.try_lock();
                    std::shared_lock lock{runtime->eyes_mtx, std::defer_lock};
                    if (stable_pose && lock.try_lock()) {
                        const auto left_offset = glm::length(glm::vec3{runtime->eyes[0][3]});
                        const auto right_offset = glm::length(glm::vec3{runtime->eyes[1][3]});
                        if (std::isfinite(left_offset) && std::isfinite(right_offset)) {
                            unscaled_margin = (std::max)(left_offset, right_offset) * get_world_to_meters();
                        }
                    }
                    if (unscaled_margin && runtime->projections[0][2][3] == 1 && runtime->projections[1][2][3] == 1) {
                        const auto& left = runtime->raw_projections[0];
                        const auto& right = runtime->raw_projections[1];
                        const auto rotation_trace = [](const Matrix4x4f& m) { return m[0][0] + m[1][1] + m[2][2]; };
                        const auto ltrace = rotation_trace(runtime->eyes[0]), rtrace = rotation_trace(runtime->eyes[1]);
                        if (std::isfinite(ltrace) && std::isfinite(rtrace) && ltrace <= 3.001f && rtrace <= 3.001f) {
                            // Relative eye rotations come from the OpenXR poses, not headset aim in world space.
                            const auto slack = std::sqrt((std::max)(0.0f, 3.0f - (std::min)(ltrace, rtrace))) + 0.0005f;
                            stereo = uevr::prospi::focus_guard::common_openxr_window({{
                                {left.x, left.y, left.z, left.w}, {right.x, right.y, right.z, right.w}}}, slack);
                        }
                    }
                } else if (runtime && runtime->is_openvr()) {
                    std::shared_lock pose{runtime->pose_mtx, std::try_to_lock};
                    std::shared_lock eyes{runtime->eyes_mtx, std::defer_lock};
                    if (pose && eyes.try_lock()) {
                        std::array<uevr::prospi::focus_guard::OpenVREyeWindow, 2> windows{};
                        float margin{}, slack{};
                        bool valid = true;
                        for (size_t i = 0; i < windows.size(); ++i) {
                            const auto& eye = runtime->eyes[i];
                            vr::HmdMatrix34_t transform{};
                            for (size_t row = 0; row < 3; ++row) {
                                for (size_t column = 0; column < 4; ++column) {
                                    transform.m[row][column] = eye[column][row];
                                }
                            }
                            const auto& projection = runtime->projections[i];
                            const auto offset = glm::length(glm::vec3{eye[3]});
                            if (!uevr::openvr_pose::valid_matrix(transform) || !std::isfinite(offset) ||
                                offset > 1.0f || projection[2][3] != 1.0f) {
                                valid = false; break;
                            }
                            const auto& raw = runtime->raw_projections[i];
                            auto& window = windows[i];
                            window.raw = {raw.x, raw.y, raw.z, raw.w};
                            std::copy_n(runtime->view_bounds[i], 4, window.bounds.begin());
                            window.m00 = projection[0][0]; window.m11 = projection[1][1];
                            window.m20 = projection[2][0]; window.m21 = projection[2][1];
                            margin = (std::max)(margin, offset);
                            const auto trace = eye[0][0] + eye[1][1] + eye[2][2];
                            slack = (std::max)(slack, std::sqrt((std::max)(0.0f, 3.0f - trace)) + 0.0005f);
                        }
                        if (valid) {
                            const auto scale = get_world_to_meters();
                            stereo = uevr::prospi::focus_guard::common_openvr_window(windows, slack);
                            if (stereo.valid() && std::isfinite(scale) && scale > 0.0f) {
                                unscaled_margin = margin * scale;
                            } else { stereo = {}; }
                        }
                    }
                }
            }
            auto legacy_margin = cache_margin;
            if (!focus && !discontinuity && !snapshot->framing_identity_only && (!repair_enabled || live_stereo_window)) {
                legacy_margin = unscaled_margin ? *unscaled_margin : current_eye_margin(false);
            }
            static constexpr uevr::prospi::trace::NativeSource no_source{};
            if (focus) {
                decision = {uevr::prospi::cut_guard::Status::authored_window, focus->dolly, focus->lift, native,
                    focus->rig == uevr::prospi::player_focus::Rig::orbit ?
                        uevr::prospi::repair::Reason::player_focus_orbit : uevr::prospi::repair::Reason::player_focus_floor};
                m_prospi_framing_repair.reset();
            } else if (!discontinuity) {
                decision = uevr::prospi::cut_guard::evaluate_current(*snapshot, input, sampled_at, current,
                    legacy_native ? native : no_source, legacy_margin);
                if (repair_enabled) {
                    const auto eye_margin = live_stereo_window ? unscaled_margin.value_or(0.0f) * get_world_scale() : legacy_margin;
                    decision = uevr::prospi::cut_guard::repair_current(*snapshot, input, sampled_at, current, native,
                        eye_margin, decision, m_prospi_framing_repair, stereo);
                } else if (!snapshot->framing_identity_only) {
                    m_prospi_framing_repair.reset();
                }
            }
            if (tv_enabled) {
                using namespace uevr::prospi::tv_pitching;
                decision.tv_status = Status::different_view;
                m_matchday.current_slot.store(uevr::prospi::matchday::slots, std::memory_order_relaxed);
                if (decision.status == uevr::prospi::cut_guard::Status::unchanged && !snapshot->identity.cut && !current.cut &&
                    uevr::prospi::shot::compare(snapshot->identity, current) == uevr::prospi::shot::Change::unchanged &&
                    uevr::prospi::trace::source_matches_input(native, input, current.manager.address, sampled_at) &&
                    uevr::prospi::trace::angle_delta(native.pose.rotation[2], input.rotation[2]) < 0.1f) {
                    namespace day = uevr::prospi::matchday;
                    const auto proof = m_prospi_native_focus_probe.capture_tv_pitching(snapshot->native_layout, native,
                        current.world.address, snapshot->expanded_tv || snapshot->director_probe);
                    const bool director_only = proof.status == Status::director_only;
                    if ((proof.status == Status::unchanged || (director_only && snapshot->director_probe)) &&
                        proof.stadium < park_count(director_only) &&
                        !proof.batting && proof.frame==native.frame) {
                        decision.live_pitch_park=proof.stadium;
                    }
                    // A director probe must not opt the profile into TV tuning.
                    const bool tune = !director_only && (!snapshot->director_probe || (m_prospi_tv_pitching_placement->value() &&
                        (snapshot->expanded_tv || (tunable(proof.view) && !proof.batting))));
                    const auto placement = tune ? day::place(proof,native,decision.dolly,decision.lift,snapshot->tv_tunings,
                        snapshot->expanded_tv ? m_matchday.trims.get(proof) : std::nullopt) : day::Placement{};
                    const auto& trim = placement.forward;
                    if (snapshot->expanded_tv && proof.status == Status::unchanged && proof.stadium < day::parks) {
                        m_matchday.current_slot.store(day::slot(proof.stadium,proof.view,proof.batting),std::memory_order_relaxed);
                    }
                    decision.tv_status = trim.status;
                    decision.tv_role = proof.role;
                    if (trim.applied() || placement.side || placement.lift) {
                        decision.dolly += trim.dolly_delta;
                        decision.tv_side = placement.side;
                        decision.lift += placement.lift;
                        decision.current_source = native;
                    }
                }
            }
            if (!discontinuity && current.valid && !snapshot->framing_identity_only) {
                m_prospi_last_view_identity = current; m_prospi_last_view_identity_time = sampled_at;
            }
            m_prospi_camera_view_cache.publish(snapshot->epoch, frame, input, sampled_at, decision,
                strict_cache, cache_margin, tv_enabled, focus_enabled);
        }
    }
    m_prospi_current_view_status.store((int32_t)decision.status, std::memory_order_relaxed);
    m_prospi_framing_repair_status.store((int32_t)decision.repair_reason, std::memory_order_relaxed);
    if (tv_enabled) {
        m_prospi_tv_pitching_status.store(decision.tv_status, std::memory_order_relaxed);
        m_prospi_tv_pitching_role.store(decision.tv_role, std::memory_order_relaxed);
    }
    return observed({base_forward + decision.dolly, legacy.right + decision.tv_side,
        base_up + decision.lift, decision.status, decision.current_source, decision.repair_reason},decision.live_pitch_park);
}

void VR::identify_prospi_subject_edition(const uevr::prospi::trace::native::Layout& existing_layout) {
    using namespace uevr::prospi;
    if (m_prospi_subject_edition.load(std::memory_order_relaxed) != 0) { return; }
    auto layout = existing_layout;
    if (!layout.base) {
        const bool requested = m_prospi_subject_validate_requested.exchange(false, std::memory_order_relaxed) ||
            (m_matchday.shortcuts.bindings.load(std::memory_order_relaxed)>>28) ||
            m_matchday.stand.needs_pitch() || m_matchday.recorder.enabled.load(std::memory_order_relaxed) ||
            m_matchday.comfort.vertical.load() || m_matchday.comfort.turn.load() ||
            m_prospi_subject_modes[0].load(std::memory_order_acquire) != 0 ||
            m_prospi_subject_modes[1].load(std::memory_order_acquire) != 0;
        if (!requested) { return; }
        // Do not prime the existing assist's discovery cache from observation.
        trace::CameraProbe probe{};
        layout = probe.validated_native_layout().value_or(trace::native::Layout{});
    }
    const auto* build = trace::native::layout_owner(layout);
    auto edition = subject::Edition::unknown;
    if (build && build->ebaseball) { edition = subject::Edition::ebaseball; }
    else if (build && build->timestamp == 1773341438u) { edition = subject::Edition::prospi2025; }
    if (edition != subject::Edition::unknown) { m_prospi_subject_layout = layout; }
    m_prospi_subject_edition.store(edition == subject::Edition::unknown ? -1 : (int32_t)edition, std::memory_order_release);
}

void VR::observe_prospi_subject_view(const uevr::prospi::trace::Pose& input, uint64_t frame, uint64_t now,
    const uevr::prospi::cut_guard::Snapshot& snapshot, const CameraViewOffsets& offsets) const {
    ZoneScopedN("ProSpi/Observe subject");
    using namespace uevr::prospi;
    const auto edition = m_prospi_subject_edition.load(std::memory_order_acquire);
    if (edition <= 0) { return; }
    const auto request = m_prospi_subject_modes[edition-1].load(std::memory_order_acquire);
    if (request == (int32_t)subject::Mode::off || !input.valid || !snapshot.observation_pcm ||
        snapshot.publisher_thread != GetCurrentThreadId() || now < snapshot.time_ns || now-snapshot.time_ns > 100'000'000 ||
        !supports_prospi_automatic_window(*this)) { return; }

    std::unique_lock observation{m_prospi_subject_observation_mutex, std::try_to_lock};
    if (!observation || now < m_prospi_subject_last_sample || now-m_prospi_subject_last_sample < 500'000'000) { return; }
    m_prospi_subject_last_sample = now;
    const auto pcm = snapshot.observation_pcm;
    auto source = offsets.current_source;
    const auto matches = [&](const trace::NativeSource& s) {
        const auto at = trace::Recorder::clock_ns();
        return trace::source_matches_input(s, input, pcm, at) && at-s.time_ns <= 50'000'000 &&
            trace::angle_delta(s.pose.rotation[2], input.rotation[2]) < 0.5f;
    };
    if (!matches(source)) { source = trace::CameraProbe::capture_native_view(m_prospi_subject_layout, pcm); }
    ProSpiSubjectObservation sample{
        .input = input, .authored = source, .offsets = {offsets.forward, offsets.right, offsets.up},
        .manual = {m_camera_forward_offset->value(), m_camera_right_offset->value(), m_camera_up_offset->value()},
        .time_ns = now, .frame = frame, .epoch = snapshot.epoch, .edition = edition, .request = request,
        .offset_status = (int32_t)offsets.status, .automatic = snapshot.automatic, .matched = matches(source),
    };
    auto& incident = m_matchday.pending;
    if (sample.matched && incident.ns == now && incident.frame == frame && !incident.target) {
        incident.record_aim(source,snapshot.observation_fov);
    }
    // Raw runtime optics are diagnostic; they do not prove either rendered view.
    if (const auto runtime = get_runtime(); runtime && (runtime->is_openxr() || runtime->is_openvr())) {
        std::shared_lock pose{runtime->pose_mtx, std::try_to_lock};
        if (pose) {
            std::shared_lock eyes{runtime->eyes_mtx, std::try_to_lock};
            if (eyes) {
                sample.optics = true;
                for (size_t i = 0; i < sample.xr_tangents.size(); ++i) {
                    const auto& t = runtime->raw_projections[i];
                    sample.xr_tangents[i] = runtime->is_openvr()
                        ? std::array<float, 4>{t.x, t.y, -t.z, -t.w}
                        : std::array<float, 4>{t.x, t.y, t.z, t.w};
                    sample.optics &= std::all_of(sample.xr_tangents[i].begin(), sample.xr_tangents[i].end(),
                        [](float v) { return std::isfinite(v) && std::abs(v) <= 20.0f; }) && t.x != t.y && t.z != t.w;
                }
            }
        }
    }
    m_prospi_subject_sample = sample;
    m_prospi_subject_sample_ready.store(true, std::memory_order_release);
}

void VR::flush_prospi_subject_observation() {
    if (!m_prospi_subject_sample_ready.load(std::memory_order_acquire)) { return; }
    ProSpiSubjectObservation sample{};
    {
        std::unique_lock lock{m_prospi_subject_observation_mutex, std::try_to_lock};
        if (!lock) { return; }
        sample = m_prospi_subject_sample;
        m_prospi_subject_sample_ready.store(false, std::memory_order_release);
    }
    const auto now = uevr::prospi::trace::Recorder::clock_ns();
    if (now < sample.time_ns || now-sample.time_ns > 1'000'000'000 ||
        m_prospi_subject_modes[sample.edition-1].load(std::memory_order_acquire) != sample.request) { return; }
    const auto& p = sample.input.location;
    const auto& r = sample.input.rotation;
    const auto& a = sample.authored;
    SPDLOG_INFO("[ProSpi][SubjectFraming] {} [{}] view={} epoch={} time_ns={} status={} automatic={} "
        "input_pos=[{:.2f},{:.2f},{:.2f}] input_rot=[{:.2f},{:.2f},{:.2f}] "
        "offsets_cm=[{:.2f},{:.2f},{:.2f}] manual_cm=[{:.2f},{:.2f},{:.2f}] "
        "native_status={} matched={} source_ns={} native_frame={} camera=0x{:x} hfov={:.3f} aspect={:.3f} "
        "look_at=[{:.2f},{:.2f},{:.2f}] xr_optics={} raw_xr_left=[{:.4f},{:.4f},{:.4f},{:.4f}] "
        "raw_xr_right=[{:.4f},{:.4f},{:.4f},{:.4f}] capture_us={:.1f} (no subject binding or stereo family proof; observation only)",
        sample.edition == (int32_t)uevr::prospi::subject::Edition::ebaseball ? "eBaseball" : "ProSpi 2025",
        sample.request == (int32_t)uevr::prospi::subject::Mode::correct ? "Correct locked" : "Observe",
        sample.frame, sample.epoch, sample.time_ns, sample.offset_status, sample.automatic,
        p[0], p[1], p[2], r[0], r[1], r[2],
        sample.offsets[0], sample.offsets[1], sample.offsets[2], sample.manual[0], sample.manual[1], sample.manual[2],
        (uint32_t)a.status, sample.matched, a.time_ns, a.frame, a.object, a.pose.fov, a.pose.aspect,
        a.look_at[0], a.look_at[1], a.look_at[2], sample.optics,
        sample.xr_tangents[0][0], sample.xr_tangents[0][1], sample.xr_tangents[0][2], sample.xr_tangents[0][3],
        sample.xr_tangents[1][0], sample.xr_tangents[1][1], sample.xr_tangents[1][2], sample.xr_tangents[1][3], a.capture_us);
}

void VR::publish_prospi_tv_pitching_tuning() {
    using namespace uevr::prospi::tv_pitching;
    static_assert(std::atomic<Tuning>::is_always_lock_free);
    const auto publish = [](ModSliderInt32& dolly, ModSliderInt32& fov, std::atomic<Tuning>& target, bool overhead = false) {
        const auto tuning = clamp_tuning({dolly.value(), fov.value()}, overhead);
        dolly.value() = tuning.dolly_cm;
        fov.value() = tuning.fov_percent;
        if (target.load(std::memory_order_relaxed) != tuning) { target.store(tuning, std::memory_order_relaxed); }
    };
    publish(*m_prospi_tv_ballpark_dolly, *m_prospi_tv_ballpark_fov, m_prospi_tv_ballpark_tuning);
    publish(*m_prospi_tv_overhead_dolly, *m_prospi_tv_overhead_fov, m_prospi_tv_overhead_tuning, true);
}

#include "vr/ProSpiMatchDayUI.inl"

void VR::draw_prospi_subject_framing() {
    using uevr::prospi::subject::Mode;
    if (!g_framework->is_advanced_view_enabled()) { return; }
    const auto edition = m_prospi_subject_edition.load(std::memory_order_acquire);
    if (edition <= 0) {
        if (edition == 0) { m_prospi_subject_validate_requested.store(true, std::memory_order_relaxed); }
        ImGui::TextWrapped("Subject Framing: %s", edition == 0 ? "waiting for validated camera layout" : "unsupported executable");
        return;
    }
    if (edition == (int32_t)uevr::prospi::subject::Edition::ebaseball) {
        m_prospi_tv_pitching_placement->draw("TV Pitching Placement (Experimental)");
        if (m_prospi_tv_pitching_placement->value()) {
            const auto status = m_prospi_tv_pitching_status.load(std::memory_order_relaxed);
            const auto role = m_prospi_tv_pitching_role.load(std::memory_order_relaxed);
            ImGui::TextWrapped("%s", uevr::prospi::tv_pitching::status_text(status));
            if (role != UINT32_MAX) { ImGui::Text("Game camera role: %u", role); }
            m_prospi_tv_ballpark_dolly->draw("By Ballpark Dolly (cm)");
            m_prospi_tv_ballpark_fov->draw("By Ballpark FOV (%)");
            m_prospi_tv_overhead_dolly->draw("Overhead Dolly (cm)");
            m_prospi_tv_overhead_fov->draw("Overhead FOV (%)");
            publish_prospi_tv_pitching_tuning();
            ImGui::TextWrapped("Positive dolly moves closer; FOV below 100%% frames tighter without changing headset optics. "
                "These are the Mode 3 defaults. Optional Match Day overrides require a verified live TV camera.");
        }
    }
    auto& option = edition == (int32_t)uevr::prospi::subject::Edition::ebaseball ?
        *m_prospi_subject_framing_ebaseball : *m_prospi_subject_framing_2025;
    const auto value = (Mode)option.value();
    if (ImGui::BeginCombo("Subject Framing (Experimental)", value == Mode::off ? "Off" :
        (value == Mode::observe ? "Observe" : "Correct (locked)"))) {
        if (ImGui::Selectable("Off", value == Mode::off)) { option.value() = (int32_t)Mode::off; }
        if (ImGui::Selectable("Observe", value == Mode::observe)) { option.value() = (int32_t)Mode::observe; }
        ImGui::Selectable("Correct (locked)", value == Mode::correct, ImGuiSelectableFlags_Disabled);
        ImGui::EndCombo();
    }
    if (value != (Mode)option.value()) {
        m_prospi_subject_modes[edition-1].store(option.value(), std::memory_order_release);
    }
    ImGui::TextWrapped("Observe records camera samples in the log (DX12 / OpenXR / Native Stereo). "
        "It never moves the camera. Correction requires validated walk-up/interview participants and both eye views in both editions.");
}

float VR::get_game_fov() const {
    return m_game_fov.load(std::memory_order_relaxed);
}

float VR::get_game_fov_scale(float base_half_fov) const {
    if (!m_game_fov_valid.load(std::memory_order_relaxed)) {
        return 1.0f;
    }

    if (m_match_game_fov_dolly->value()) {
        return 1.0f;
    }

    auto game_fov = get_game_fov();

    if (!std::isfinite(game_fov)) {
        return 1.0f;
    }

    game_fov = std::clamp(game_fov, 5.0f, 175.0f);

    const auto desired_half = glm::radians(game_fov) * 0.5f;
    const auto base_tan = std::tan(base_half_fov);
    const auto desired_tan = std::tan(desired_half);

    if (base_tan <= 0.0f || desired_tan <= 0.0f) {
        return 1.0f;
    }

    const auto scale = base_tan / desired_tan;
    if (!std::isfinite(scale) || scale <= 0.01f || scale >= 100.0f) {
        return 1.0f;
    }

    return scale;
}

float VR::get_game_fov_dolly_offset() const {
    return m_game_fov_dolly_offset.load(std::memory_order_relaxed);
}

bool VR::is_prospi_cut_cadence_guard_active() const {
    const auto until_ms = m_prospi_cut_cadence_guard_until_ms.load(std::memory_order_relaxed);
    return until_ms > 0 && steady_clock_ms() < until_ms;
}

void VR::on_post_calculate_stereo_view_offset(void* stereo_device, int32_t view_index, Rotator<float>* rotation,
    float world_to_meters, Vector3f* location, bool is_double) {
    if (!m_prospi_player_visibility_guard_enabled.load(std::memory_order_acquire) ||
        !m_prospi_player_native_ready.load(std::memory_order_acquire) || !rotation || !location || view_index < 0 ||
        m_prospi_player_visibility_mode.load() != static_cast<uint8_t>(ProSpiPlayerVisibilityMode::BALANCED)) { return; }
    const auto runtime = get_runtime();
    if (!runtime || !runtime->loaded || !is_hmd_active()) { return; }
    const auto scope = m_prospi_player_scope.load(std::memory_order_acquire);
    const auto origin = is_double ? glm::vec3{*reinterpret_cast<Vector3d*>(location)} : *location;
    const auto angles = is_double ? glm::vec3{*reinterpret_cast<glm::dvec3*>(rotation)} : *reinterpret_cast<glm::vec3*>(rotation);
    uevr::prospi::players::Matrix left{}, right{};
    const auto now = steady_clock_ms();
    const auto generation = m_prospi_player_visibility_balanced_generation.load(std::memory_order_acquire);
    const auto view_from_projections = [&]() {
        return uevr::prospi::players::make_view({origin.x, origin.y, origin.z}, {angles.x, angles.y, angles.z},
            left, right, now, generation);
    };
    std::optional<uevr::prospi::players::View> view;
    if (uevr::prospi::players::uses_headset_projection(m_match_game_fov->value(), m_match_game_fov_dolly->value())) {
        // This is exactly the unscaled branch of get_projection_matrix(). Its
        // headset optics do not depend on a broadcast camera's shot generation.
        // Copy them without evaluating camera matching/smoothing again.
        bool copied{};
        {
            std::shared_lock lock{runtime->eyes_mtx, std::try_to_lock};
            if (lock.owns_lock()) {
                std::memcpy(left.data(), &runtime->projections[0][0][0], sizeof(left));
                std::memcpy(right.data(), &runtime->projections[1][0][0], sizeof(right));
                copied = true;
            }
        }
        if (copied) { view = view_from_projections(); }
    }
    if (!view) {
        {
            std::unique_lock lock{m_prospi_player_views_mutex, std::try_to_lock};
            if (!lock.owns_lock()) { return; }
            for (size_t i{}; i < 2; ++i) {
                if (!uevr::prospi::players::packet_current(m_prospi_player_projection_times[i],
                        m_prospi_player_projection_generations[i], now, generation)) { return; }
            }
            left = m_prospi_player_projections[0]; right = m_prospi_player_projections[1];
        }
        view = view_from_projections();
    }
    if (!view) { return; }
    std::unique_lock lock{m_prospi_player_views_mutex, std::try_to_lock};
    if (!lock.owns_lock() || generation != m_prospi_player_visibility_balanced_generation.load(std::memory_order_acquire) ||
        scope != m_prospi_player_scope.load(std::memory_order_acquire) ||
        !m_prospi_player_visibility_guard_enabled.load(std::memory_order_acquire)) { return; }
    // Keep the two latest rendered-eye poses. AFR may reuse physical view 0
    // for alternating logical eyes; do not collapse that history by view index.
    m_prospi_player_views[1] = m_prospi_player_views[0];
    m_prospi_player_views[0] = *view;
}

void VR::on_pre_calculate_stereo_view_offset(void* stereo_device, const int32_t view_index, Rotator<float>* view_rotation,
                                             const float world_to_meters, Vector3f* view_location, bool is_double)
{
    if (!is_hmd_active()) {
        m_camera_freeze.position_wants_freeze = false;
        m_camera_freeze.rotation_wants_freeze = false;
        return;
    }

    const auto now = std::chrono::high_resolution_clock::now();
    const auto delta = std::chrono::duration<float, std::chrono::seconds::period>(now - m_last_lerp_update).count();

    Rotator<double>* view_rotation_double = (Rotator<double>*)view_rotation;
    Vector3d* view_location_double = (Vector3d*)view_location;

    glm::vec3 target_rotation = is_double ? glm::vec3{*(glm::vec<3, double>*)view_rotation_double} : *(glm::vec<3, float>*)view_rotation;
    glm::vec3 target_position = is_double
        ? glm::vec3{(float)view_location_double->x, (float)view_location_double->y, (float)view_location_double->z}
        : glm::vec3{view_location->x, view_location->y, view_location->z};

    const auto reset_head_turn_stabilizer = [&]() {
        if (m_head_turn_camera_stabilizer.active) {
            SPDLOG_INFO("[HeadTurnCameraStabilizer] active=false reason=reset");
        }

        m_head_turn_camera_stabilizer = {};
    };

    const auto apply_head_turn_camera_sample = [&](const glm::vec3& position, const glm::vec3& rotation) {
        if (is_double) {
            view_location_double->x = position.x;
            view_location_double->y = position.y;
            view_location_double->z = position.z;
            view_rotation_double->pitch = rotation.x;
            view_rotation_double->yaw = rotation.y;
            view_rotation_double->roll = rotation.z;
        } else {
            view_location->x = position.x;
            view_location->y = position.y;
            view_location->z = position.z;
            view_rotation->pitch = rotation.x;
            view_rotation->yaw = rotation.y;
            view_rotation->roll = rotation.z;
        }

        target_position = position;
        target_rotation = rotation;
    };

    if (!is_head_turn_camera_stabilizer_enabled() || is_headlocked_aim_enabled() || is_using_2d_screen()) {
        reset_head_turn_stabilizer();
    } else {
        auto& stabilizer = m_head_turn_camera_stabilizer;
        const auto steady_now = std::chrono::steady_clock::now();
        auto hmd_rotation = glm::normalize(glm::quat{get_rotation(0)});
        const bool hmd_rotation_valid =
            std::isfinite(hmd_rotation.x) &&
            std::isfinite(hmd_rotation.y) &&
            std::isfinite(hmd_rotation.z) &&
            std::isfinite(hmd_rotation.w);
        float hmd_angular_speed_deg = 0.0f;
        bool fast_head_turn = false;

        if (!hmd_rotation_valid) {
            reset_head_turn_stabilizer();
        } else {
            if (stabilizer.has_hmd_sample) {
                const auto dt = std::chrono::duration<float>(steady_now - stabilizer.last_hmd_time).count();

                if (dt > 0.001f && dt < 0.25f) {
                    const auto dot = std::clamp(std::abs(glm::dot(stabilizer.last_hmd_rotation, hmd_rotation)), 0.0f, 1.0f);
                    const auto angle_deg = glm::degrees(2.0f * std::acos(dot));
                    hmd_angular_speed_deg = angle_deg / dt;
                    fast_head_turn = hmd_angular_speed_deg >= 160.0f;
                }
            }

            stabilizer.last_hmd_rotation = hmd_rotation;
            stabilizer.last_hmd_time = steady_now;
            stabilizer.has_hmd_sample = true;

            if (!stabilizer.has_camera_sample) {
                stabilizer.last_stable_position = target_position;
                stabilizer.last_stable_rotation = target_rotation;
                stabilizer.has_camera_sample = true;
                stabilizer.stable_frames = 1;
            } else {
                const auto position_delta = glm::distance(target_position, stabilizer.last_stable_position);
                const auto pitch_delta = normalize_angle_delta(target_rotation.x, stabilizer.last_stable_rotation.x);
                const auto yaw_delta = normalize_angle_delta(target_rotation.y, stabilizer.last_stable_rotation.y);
                const auto roll_delta = normalize_angle_delta(target_rotation.z, stabilizer.last_stable_rotation.z);
                const auto rotation_delta = (std::max)(pitch_delta, (std::max)(yaw_delta, roll_delta));

                constexpr auto stable_position_delta = 2.0f;
                constexpr auto stable_rotation_delta = 0.25f;
                constexpr auto rejectable_position_delta = 35.0f;
                constexpr auto rejectable_rotation_delta = 8.0f;
                constexpr auto hard_cut_position_delta = 150.0f;
                constexpr auto hard_cut_rotation_delta = 25.0f;

                const bool camera_still_stable = position_delta <= stable_position_delta && rotation_delta <= stable_rotation_delta;
                const bool rejectable_camera_spike = position_delta <= rejectable_position_delta && rotation_delta <= rejectable_rotation_delta;
                const bool likely_real_cut_or_motion = position_delta >= hard_cut_position_delta || rotation_delta >= hard_cut_rotation_delta;
                const bool can_hold_stable_camera =
                    fast_head_turn &&
                    stabilizer.stable_frames >= 3 &&
                    !camera_still_stable &&
                    rejectable_camera_spike &&
                    !likely_real_cut_or_motion;

                if (can_hold_stable_camera) {
                    stabilizer.active = true;
                    stabilizer.stabilize_until = steady_now + std::chrono::milliseconds(175);
                    SPDLOG_INFO(
                        "[HeadTurnCameraStabilizer] active=true hmd_speed={:.1f} pos_delta={:.2f} rot_delta={:.2f}",
                        hmd_angular_speed_deg,
                        position_delta,
                        rotation_delta);
                }

                if (stabilizer.active && steady_now <= stabilizer.stabilize_until && !likely_real_cut_or_motion) {
                    apply_head_turn_camera_sample(stabilizer.last_stable_position, stabilizer.last_stable_rotation);
                } else {
                    if (stabilizer.active) {
                        SPDLOG_INFO("[HeadTurnCameraStabilizer] active=false reason={}", likely_real_cut_or_motion ? "camera_motion" : "timeout");
                    }

                    stabilizer.active = false;

                    if (!fast_head_turn || camera_still_stable || likely_real_cut_or_motion) {
                        stabilizer.last_stable_position = target_position;
                        stabilizer.last_stable_rotation = target_rotation;
                        stabilizer.stable_frames = camera_still_stable ? (std::min)(stabilizer.stable_frames + 1, 120u) : 1u;
                    }
                }
            }
        }
    }

    const auto should_lerp_pitch = m_lerp_camera_pitch->value();
    const auto should_lerp_yaw = m_lerp_camera_yaw->value();
    const auto should_lerp_roll = m_lerp_camera_roll->value();

    auto lerp_angle = [](auto a, auto b, auto t) {
        const auto diff = b - a;
        if constexpr (std::is_same_v<decltype(a), double>) {
            if (diff > 180.0) {
                b -= 360.0;
            } else if (diff < -180.0) {
                b += 360.0;
            }
        } else {
            if (diff > 180.0f) {
                b -= 360.0f;
            } else if (diff < -180.0f) {
                b += 360.0f;
            }
        }

        return glm::lerp(a, b, t);
    };

    const auto lerp_t = m_lerp_camera_speed->value() * delta;

    if (should_lerp_pitch) {
        if (is_double) {
            view_rotation_double->pitch = lerp_angle((double)m_camera_lerp.last_rotation.x, (double)target_rotation.x, (double)lerp_t);
        } else {
            view_rotation->pitch = lerp_angle(m_camera_lerp.last_rotation.x, target_rotation.x, lerp_t);
        }
    }

    if (should_lerp_yaw) {
        if (is_double) {
            view_rotation_double->yaw = lerp_angle((double)m_camera_lerp.last_rotation.y, (double)target_rotation.y, (double)lerp_t);
        } else {
            view_rotation->yaw = lerp_angle(m_camera_lerp.last_rotation.y, target_rotation.y, lerp_t);
        }
    }

    if (should_lerp_roll) {
        if (is_double) {
            view_rotation_double->roll = lerp_angle((double)m_camera_lerp.last_rotation.z, (double)target_rotation.z, (double)lerp_t);
        } else {
            view_rotation->roll = lerp_angle(m_camera_lerp.last_rotation.z, target_rotation.z, lerp_t);
        }
    }

    if (is_double) {
        m_camera_lerp.last_rotation = glm::vec3{ (float)view_rotation_double->pitch, (float)view_rotation_double->yaw, (float)view_rotation_double->roll };
    } else {
        m_camera_lerp.last_rotation = glm::vec3{ view_rotation->pitch, view_rotation->yaw, view_rotation->roll };
    }

    m_last_lerp_update = std::chrono::high_resolution_clock::now();

    if (m_camera_freeze.position_wants_freeze) {
        if (is_double) {
            m_camera_freeze.position = glm::vec3{ (float)view_location_double->x, (float)view_location_double->y, (float)view_location_double->z };
        } else {
            m_camera_freeze.position = glm::vec3{ view_location->x, view_location->y, view_location->z };
        }

        m_camera_freeze.position_wants_freeze = false;
        m_camera_freeze.position_frozen = true;
    }

    if (m_camera_freeze.rotation_wants_freeze) {
        if (is_double) {
            m_camera_freeze.rotation = glm::vec3{ (float)view_rotation_double->pitch, (float)view_rotation_double->yaw, (float)view_rotation_double->roll };
        } else {
            m_camera_freeze.rotation = glm::vec3{ view_rotation->pitch, view_rotation->yaw, view_rotation->roll };
        }

        m_camera_freeze.rotation_wants_freeze = false;
        m_camera_freeze.rotation_frozen = true;
    }

    if (m_camera_freeze.position_frozen) {
        if (is_double) {
            view_location_double->x = m_camera_freeze.position.x;
            view_location_double->y = m_camera_freeze.position.y;
            view_location_double->z = m_camera_freeze.position.z;
        } else {
            view_location->x = m_camera_freeze.position.x;
            view_location->y = m_camera_freeze.position.y;
            view_location->z = m_camera_freeze.position.z;
        }
    }

    if (m_camera_freeze.rotation_frozen) {
        if (is_double) {
            view_rotation_double->pitch = m_camera_freeze.rotation.x;
            view_rotation_double->yaw = m_camera_freeze.rotation.y;
            view_rotation_double->roll = m_camera_freeze.rotation.z;
        } else {
            view_rotation->pitch = m_camera_freeze.rotation.x;
            view_rotation->yaw = m_camera_freeze.rotation.y;
            view_rotation->roll = m_camera_freeze.rotation.z;
        }
    }
}

const char* VR::mono_unavailable_reason() const {
    const auto runtime = get_runtime();
    return uevr::mono::unavailable_reason({
        .dx11 = g_framework != nullptr && g_framework->get_renderer_type() == Framework::RendererType::D3D11,
        .dx12 = g_framework != nullptr && g_framework->is_dx12(),
        .openxr = runtime != nullptr && runtime->is_openxr(),
        .restricted_title = uevr::nascar::is_target(),
        .extreme = m_extreme_compat_mode->value(),
        .split_screen = m_splitscreen_compatibility_mode->value(),
        .screen_2d = m_2d_screen_mode->value(),
        .sceneview_compat = m_sceneview_compatibility_mode->value(),
        .stereo_emulation = m_stereo_emulation_mode,
    });
}

bool VR::service_mono_transition_present() {
    ZoneScopedN("Mono/Present transition");
    auto& selection = m_rendering_method->selection();
    if (!m_rendering_method->is_available(selection.active()) && !selection.pending()) {
        set_mono_status("Unsupported rendering method ID; preserved in profile, select a supported method");
        return true;
    }
    const bool entering = selection.requested() == RenderingMethod::MONO;
    if (is_using_mono() || entering) {
        if (const auto reason = mono_unavailable_reason()) {
            set_mono_status(reason);
            // Rejected startup/live requests leave the previous method running.
            // An invalidated active Mono remains blocked until a safe exit.
            if (!is_using_mono()) { return false; }
            if (get_runtime()->is_openxr()) { m_openxr->end_mono_transition_frame(); }
            if (!selection.pending()) { return true; }
        }
    }
    if (!selection.pending()) { return false; }
    // A previously requested Native Fix wait may still own the XR frame or
    // pre-acquire an array image. Do not acknowledge retirement underneath it.
    m_native_openxr_async_worker.cancel_pending();
    if (m_native_openxr_async_worker.busy()) {
        set_mono_status("Transition: waiting for the previous OpenXR worker");
        return true;
    }
    set_mono_status("Transition: waiting for GPU consumers / main viewport");
    const auto token = selection.request_token();
    const bool retired = g_framework->is_dx12() ? m_d3d12.mono_consumers_retired()
        : m_d3d11.mono_consumers_retired(token);
    if (retired) { selection.consumers_retired(token); }
    m_openxr->end_mono_transition_frame();
    return true;
}

void VR::service_mono_transition_game_thread() {
    ZoneScopedN("Mono/Game-thread transition");
    auto& selection = m_rendering_method->selection();
    if (!selection.pending()) { return; }
    if (selection.requested() == RenderingMethod::MONO && mono_unavailable_reason() != nullptr) { return; }
    if (!selection.commit_at_game_frame_boundary()) { return; }
    m_mono_main_view_token = 0;
    m_mono_attachment_token = 0;
    m_openxr->reset_mono_projection_history();
    set_mono_status("Waiting for a current main-view projection and scene");
    spdlog::info("[Mono] Committed rendering method {} at viewport boundary, generation={}",
        selection.active(), selection.generation());
}

bool VR::take_mono_main_view_update(uint32_t frame) {
    const auto token = (mono_generation() << 32) | frame;
    return m_mono_main_view_token.exchange(token, std::memory_order_acq_rel) != token;
}

bool VR::take_mono_attachment_update(uint32_t frame) {
    const auto token = (mono_generation() << 32) | frame;
    return m_mono_attachment_token.exchange(token, std::memory_order_acq_rel) != token;
}

void VR::on_pre_viewport_client_draw(void* viewport_client, void* viewport, void* canvas){
    ZoneScopedN(__FUNCTION__);

    service_mono_transition_game_thread();

    if (m_custom_z_near_enabled->value()) {
        SPDLOG_INFO_ONCE("Attempting to set custom z near");
        sdk::globals::get_near_clipping_plane() = m_custom_z_near->value();
    }

    if (is_prospi_executable()) {
        m_prospi_roof_visibility.update(static_cast<sdk::UObjectBase*>(viewport_client),
            m_prospi_show_stadium_roofs->value(), m_matchday.roof_check.load(std::memory_order_relaxed));
    }
}

void VR::update_hmd_state(bool from_view_extensions, uint32_t frame_count) {
    ZoneScopedN(__FUNCTION__);

    std::scoped_lock _{m_reinitialize_mtx};

    auto runtime = get_runtime();
    if (m_uncap_framerate->value()) {
        sdk::set_cvar_data_float(L"Engine", L"t.MaxFPS", 500.0f);
    }

    // Allows games running in HDR mode to not have a black UI overlay
    if (m_disable_hdr_compositing->value()) {
        sdk::set_cvar_data_int(L"SlateRHIRenderer", L"r.HDR.UI.CompositeMode", 0);
    }

    if (m_disable_blur_widgets->value()) {
        if (auto val = sdk::get_cvar_int(L"Slate", L"Slate.AllowBackgroundBlurWidgets"); val && *val != 0) {
            sdk::set_cvar_int(L"Slate", L"Slate.AllowBackgroundBlurWidgets", 0);
        }
    }

    if (!is_using_afr()) {
        const auto is_hzbo_frozen_by_cvm = m_cvar_manager != nullptr && m_cvar_manager->is_hzbo_frozen_and_enabled();

        // Forcefully disable r.HZBOcclusion, it doesn't work with native stereo mode (sometimes)
        // Except when the user sets it to 1 with the CVar Manager, we need to respect that
        if (m_disable_hzbocclusion->value() && !is_hzbo_frozen_by_cvm) {
            const auto r_hzb_occlusion_value = sdk::get_cvar_int(L"Renderer", L"r.HZBOcclusion");

            // Only set it once, otherwise we'll be spamming a Set call every frame
            if (r_hzb_occlusion_value && *r_hzb_occlusion_value != 0) {
                sdk::set_cvar_int(L"Renderer", L"r.HZBOcclusion", 0);
            }
        }

        if (m_disable_instance_culling->value()) {
            const auto r_instance_culling_value = sdk::get_cvar_int(L"Renderer", L"r.InstanceCulling.OcclusionCull");

            if (r_instance_culling_value && *r_instance_culling_value != 0) {
                sdk::set_cvar_int(L"Renderer", L"r.InstanceCulling.OcclusionCull", 0);
            }
        }
    }

    if (frame_count != 0 && is_using_afr() && frame_count % 2 == 0) {
        if (runtime->is_openxr()) {
            std::scoped_lock __{ m_openxr->sync_assignment_mtx };

            const auto last_frame = (frame_count - 1) % runtimes::OpenXR::QUEUE_SIZE;
            const auto now_frame = frame_count % runtimes::OpenXR::QUEUE_SIZE;
            m_openxr->pipeline_states[now_frame] = m_openxr->pipeline_states[last_frame];
            const bool nascar_synced = uevr::nascar::is_validated_build() &&
                is_nascar_code_preserving_mode() && is_using_strict_synchronized_afr();
            if ((is_dead_island_2_ue425_executable_cached() && is_using_synchronized_afr()) || nascar_synced) {
                // Synced Sequential consumes the full frame token, not the
                // circular queue index. Advance it even when this eye reuses
                // the previous pose or every later eye decision stays stale.
                m_openxr->pipeline_states[now_frame].frame_count = frame_count;
                m_openxr->internal_frame_count = frame_count;
                if (nascar_synced) {
                    SPDLOG_INFO_ONCE("[NASCAR][Synced] Advancing the cloned OpenXR pose with its full frame token");
                } else {
                    SPDLOG_INFO_ONCE(
                        "[DeadIsland2][UE4.25][Synced] Advancing the cloned OpenXR pose with its full frame token");
                }
            } else {
                m_openxr->pipeline_states[now_frame].frame_count = now_frame;
            }
        } else {
            std::unique_lock lock{m_openvr->pose_mtx};
            m_openvr->clone_render_pose_unsafe(frame_count - 1, frame_count);
            if (is_dead_island_2_ue425_executable_cached() && is_using_strict_synchronized_afr() &&
                m_openvr->pose_tags.contains(frame_count)) {
                m_openvr->internal_frame_count = frame_count;
            }
        }

        // Forcefully disable motion blur because it freaks out with AFR
        sdk::set_cvar_data_int(L"Engine", L"r.DefaultFeature.MotionBlur", 0);
        return;
    }
    
    runtime->update_poses(from_view_extensions, frame_count);

    // Update the poses used for the game
    // If we used the data directly from the WaitGetPoses call, we would have to lock a different mutex and wait a long time
    // This is because the WaitGetPoses call is blocking, and we don't want to block any game logic
    if (runtime->wants_reset_origin && runtime->ready() && runtime->got_first_valid_poses) {
        std::unique_lock _{ runtime->pose_mtx };
        set_rotation_offset(glm::identity<glm::quat>());
        m_standing_origin = get_position_unsafe(vr::k_unTrackedDeviceIndex_Hmd);

        runtime->wants_reset_origin = false;
    }

    runtime->update_matrices(m_nearz, m_farz);

    runtime->got_first_poses = true;
}

bool VR::can_recover_gamepad_input() const {
    const auto runtime = get_runtime();
    if (runtime == nullptr) { return false; }
    if (runtime->is_openxr()) {
        const auto openxr = get_openxr_runtime();
        if (openxr == nullptr) { return false; }
        std::unique_lock focus_lock{openxr->event_mtx, std::try_to_lock};
        return focus_lock.owns_lock() && uevr::input_recovery::input_focus_allows_recovery(
            openxr->ready(), openxr->wants_reinitialize, openxr->session_state == XR_SESSION_STATE_FOCUSED);
    }
    if (runtime->is_openvr()) {
        const auto openvr = get_openvr_runtime();
        return openvr != nullptr && openvr->ready() && !openvr->wants_reinitialize &&
            openvr->hmd != nullptr && openvr->hmd->IsInputAvailable();
    }
    return false;
}

void VR::update_action_states(bool from_stalled_xinput) {
    ZoneScopedN(__FUNCTION__);

    std::unique_lock action_lock{m_actions_mtx, std::defer_lock};
    if (from_stalled_xinput) {
        if (!action_lock.try_lock()) { return; }
    } else {
        action_lock.lock();
    }

    auto runtime = get_runtime();

    if (runtime == nullptr || runtime->wants_reinitialize) {
        return;
    }

    if (from_stalled_xinput) {
        std::scoped_lock recovery_lock{m_gamepad_recovery_mtx};
        if (!m_gamepad_recovery.request_stalled_poll(std::chrono::steady_clock::now(),
            m_last_engine_tick.load(std::memory_order_relaxed), [this]() { return can_recover_gamepad_input(); })) {
            return;
        }
    }
    static bool once = true;

    if (once) {
        spdlog::info("VR: Updating action states");
        once = false;
    }


    if (runtime->is_openvr()) {
        const auto start_time = std::chrono::high_resolution_clock::now();

        auto error = vr::VRInput()->UpdateActionState(&m_active_action_set, sizeof(m_active_action_set), 1);

        if (error != vr::VRInputError_None) {
            spdlog::error("VRInput failed to update action state: {}", (uint32_t)error);
            m_openvr->frame_controller_profiles.invalidate();
        }

        const auto end_time = std::chrono::high_resolution_clock::now();
        const auto time_delta = end_time - start_time;

        m_last_input_delay = time_delta;
        m_avg_input_delay = (m_avg_input_delay + time_delta) / 2;

        if ((end_time - start_time) >= std::chrono::milliseconds(30)) {
            spdlog::warn("VRInput update action state took too long: {}ms", std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time).count());

            //reinitialize_openvr();
            runtime->wants_reinitialize = true;
        }
        if (error == vr::VRInputError_None) { m_openvr->refresh_frame_controller_types(); }
    } else {
        get_runtime()->update_input();
    }

    bool actively_using_controller = false;

    if (is_any_action_down()) {
        m_last_controller_update = std::chrono::steady_clock::now();
        actively_using_controller = true;
    }

    bool retry_gamepad = false;
    {
        std::scoped_lock recovery_lock{m_gamepad_recovery_mtx};
        const auto recovery_now = std::chrono::steady_clock::now();
        const auto last_xinput_update_is_late = recovery_now - m_last_xinput_update.load(std::memory_order_relaxed) >=
            uevr::input_recovery::GamepadRecovery::xinput_stale_after;
        const auto should_be_spoofing = (actively_using_controller || get_runtime()->handle_pause);

        if (m_spoofed_gamepad_connection && last_xinput_update_is_late && should_be_spoofing) {
            m_spoofed_gamepad_connection = false;
        }

        retry_gamepad = !m_spoofed_gamepad_connection && m_gamepad_recovery.request_retry(recovery_now,
            last_xinput_update_is_late, should_be_spoofing, [this]() { return can_recover_gamepad_input(); });
        if (retry_gamepad) { m_last_xinput_spoof_sent.store(recovery_now, std::memory_order_relaxed); }
    }

    /*if (m_recenter_view_key->is_key_down_once()) {
        recenter_view();
    }

    if (m_set_standing_key->is_key_down_once()) {
        set_standing_origin(get_position(0));
    }*/

    static bool once2 = true;

    if (once2) {
        spdlog::info("VR: Updated action states");
        once2 = false;
    }

    update_dpad_gestures();

    // Window activation can synchronously call another thread's window proc.
    // Never make that call while holding the action lock needed by XInput.
    action_lock.unlock();
    if (retry_gamepad && !m_spoofed_gamepad_connection && can_recover_gamepad_input()) {
        spdlog::info("[VR] Attempting to spoof gamepad connection");
        g_framework->post_message(WM_DEVICECHANGE, 0, 0);
        g_framework->activate_window();
    }
}

void VR::update_dpad_gestures() {
    if (!is_hmd_active()) {
        return;
    }

    const auto dpad_method = get_dpad_method();
    if (dpad_method != DPadMethod::GESTURE_HEAD && dpad_method != DPadMethod::GESTURE_HEAD_RIGHT) {
        return;
    }

    const auto wanted_index = dpad_method == DPadMethod::GESTURE_HEAD ? get_left_controller_index() : get_right_controller_index();

    const auto controller_pos = glm::vec3{get_position(wanted_index)};
    const auto hmd_transform = get_hmd_transform(m_frame_count);

    // Check if controller is near HMD
    const auto dist = glm::length(controller_pos - glm::vec3{hmd_transform[3]});

    if (dist > 0.2f) {
        return;
    }

    const auto dir_to_left = glm::normalize(controller_pos - glm::vec3{hmd_transform[3]});
    const auto hmd_dir = glm::quat{glm::extractMatrixRotation(hmd_transform)} * glm::vec3{0.0f, 0.0f, 1.0f};

    const auto angle = glm::acos(glm::dot(dir_to_left, hmd_dir));

    constexpr float threshold = glm::radians(120.0f);

    if (angle > threshold) {
        return;
    }

    // Make sure the angle is to the left/right of the HMD
    if (dpad_method == DPadMethod::GESTURE_HEAD_RIGHT) {
        if (glm::cross(dir_to_left, hmd_dir).y > 0.0f) {
            return;
        }
    } else if (glm::cross(dir_to_left, hmd_dir).y < 0.0f) {
        return;
    }

    // Send a vibration pulse to the controller
    const auto chosen_joystick = dpad_method == DPadMethod::GESTURE_HEAD ? m_left_joystick : m_right_joystick;
    trigger_haptic_vibration(0.0f, 0.1f, 1.0f, 5.0f, chosen_joystick);

    std::scoped_lock _{m_dpad_gesture_state.mtx};

    const auto left_joystick_axis = get_joystick_axis(chosen_joystick);

    if (left_joystick_axis.x < -0.5f) {
        m_dpad_gesture_state.direction |= DPadGestureState::Direction::LEFT;
    } else if (left_joystick_axis.x > 0.5f) {
        m_dpad_gesture_state.direction |= DPadGestureState::Direction::RIGHT;
    } 
    
    if (left_joystick_axis.y < -0.5f) {
        m_dpad_gesture_state.direction |= DPadGestureState::Direction::DOWN;
    } else if (left_joystick_axis.y > 0.5f) {
        m_dpad_gesture_state.direction |= DPadGestureState::Direction::UP;
    }
}

void VR::on_config_load(const utility::Config& cfg, bool set_defaults) {
    ZoneScopedN(__FUNCTION__);
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    const auto request = cfg.get("VR_OpenXRQuadViewsV1");
    const bool quad_requested = !set_defaults && request && uevr::quadview::selected(
        cfg.get("VR_RenderingMethod").value_or(""), *request);
#endif

    for (IModValue& option : m_options) {
        option.config_load(cfg, set_defaults);
    }
    {
        using namespace uevr::prospi::tv_pitching;
        const auto load_slider = [&](ModSliderInt32& option, int32_t fallback) {
            option.value() = set_defaults ? fallback : cfg.get<int32_t>(option.get_config_name()).value_or(fallback);
        };
        load_slider(*m_prospi_tv_ballpark_dolly, ballpark_default.dolly_cm);
        load_slider(*m_prospi_tv_ballpark_fov, ballpark_default.fov_percent);
        load_slider(*m_prospi_tv_overhead_dolly, overhead_default.dolly_cm);
        load_slider(*m_prospi_tv_overhead_fov, overhead_default.fov_percent);
        publish_prospi_tv_pitching_tuning();
    }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    m_quad_views->value() = quad_requested;
    m_quad_linked_lighting52->value() = !set_defaults && cfg.get("VR_OpenXRQuadLinkedLighting52").value_or("") == "true";
    m_quad_spot_cache52->value() = !set_defaults && cfg.get("VR_OpenXRQuadSpotCache52").value_or("") == "true";
    m_quad_spot_wanted52.store(quad_requested && m_quad_spot_cache52->value(),std::memory_order_release);
    m_quad_linked_lighting->value() = !set_defaults && cfg.get("VR_OpenXRQuadLinkedLighting57").value_or("") == "true";
    // Reload may cancel the trial, but keep its render observer until the
    // last queued atlas has been accounted for on the return to Native.
    m_quad_check.store(quad_requested || (m_openxr && m_openxr->quad), std::memory_order_release);
#endif
    // A profile without this new key must not inherit an enabled experiment
    // from an earlier in-process configuration reload.
    m_native_openxr_wait_only->value() = uevr::openxr_wait::load_setting(
        cfg.get<bool>(m_native_openxr_wait_only->get_config_name()), set_defaults);
    m_prospi_camera_trace_requested.store(is_prospi_executable() && m_prospi_camera_trace_enabled->value(), std::memory_order_release);
    if (is_prospi_executable()) { load_prospi_matchday(cfg, set_defaults); }
    const std::array subject_options{m_prospi_subject_framing_ebaseball.get(), m_prospi_subject_framing_2025.get()};
    for (size_t i = 0; i < subject_options.size(); ++i) {
        auto& option = *subject_options[i];
        const auto requested = set_defaults ? 0 : cfg.get<int32_t>(option.get_config_name()).value_or(0);
        option.value() = requested >= 0 && requested <= (int32_t)uevr::prospi::subject::Mode::correct ? requested : 0;
        m_prospi_subject_modes[i].store(option.value(), std::memory_order_release);
    }
    m_prospi_camera_trace_keys[0].store(m_prospi_camera_trace_bad_key->value());
    m_prospi_camera_trace_keys[1].store(m_prospi_camera_trace_good_key->value());
    m_prospi_camera_trace_keys[2].store(m_prospi_camera_trace_toggle_key->value());

    if (set_defaults && is_subnautica2_executable()) {
        // Subnautica 2's UE5.6 native path can render SingleLayerWater black in the right eye.
        // Keep this game-specific guard enabled for fresh profiles, but let existing profiles override it.
        m_compatibility_subnautica2_native_water->value() = true;
        m_subnautica2_native_water_mode->value() = SUBNAUTICA2_NATIVE_WATER_SAFE_REFLECTIONS;
    }

    if (get_runtime() != nullptr && get_runtime()->loaded) {
        get_runtime()->on_config_load(cfg, set_defaults);

        // Run the rest of OpenXR initialization code here that depends on config values
        if (m_first_config_load) {
            m_first_config_load = false; // because the frontend can request config reloads

            if (get_runtime()->is_openxr()) {
                spdlog::info("[VR] Finishing up OpenXR initialization");
                initialize_openxr_swapchains();
            }
        }
    }

    if (m_fake_stereo_hook != nullptr) {
        m_fake_stereo_hook->on_config_load(cfg, set_defaults);
    }

    m_overlay_component.on_config_load(cfg, set_defaults);

    if (m_cvar_manager != nullptr) {
        m_cvar_manager->on_config_load(cfg, set_defaults);   
    }

    // Load camera offsets
    load_cameras();
    load_prospi_camera_calibrations();
    load_generic_camera_presets();
}

void VR::on_config_save(utility::Config& cfg) {
    ZoneScopedN(__FUNCTION__);

    m_prospi_camera_trace_enabled->value() = m_prospi_camera_trace_requested.load();
    if (is_prospi_executable()) { save_prospi_matchday(cfg); }

    for (IModValue& option : m_options) {
        option.config_save(cfg);
    }

    if (m_fake_stereo_hook != nullptr) {
        m_fake_stereo_hook->on_config_save(cfg);
    }

    if (get_runtime()->loaded) {
        get_runtime()->on_config_save(cfg);
    }

    m_overlay_component.on_config_save(cfg);

    // Save camera offsets
    save_cameras();
    save_prospi_camera_calibrations();
}

void VR::load_cameras() try {
    ZoneScopedN(__FUNCTION__);

    const auto cameras_txt = uevr::prospi::profiles::active() / "cameras.txt";

    if (std::filesystem::exists(cameras_txt)) {
        spdlog::info("[VR] Loading camera offsets from {}", cameras_txt.string());

        utility::Config cfg{cameras_txt.string()};

        for (auto i = 0; i < m_camera_datas.size(); i++) {
            auto& data = m_camera_datas[i];

            if (auto offs = cfg.get<float>(std::format("camera_right_offset{}", i))) {
                data.offset.x = *offs;
            }

            if (auto offs = cfg.get<float>(std::format("camera_up_offset{}", i))) {
                data.offset.y = *offs;
            }

            if (auto offs = cfg.get<float>(std::format("camera_forward_offset{}", i))) {
                data.offset.z = *offs;
            }

            if (auto scale = cfg.get<float>(std::format("world_scale{}", i))) {
                data.world_scale = *scale;
            }

            if (auto decoupled_pitch = cfg.get<bool>(std::format("decoupled_pitch{}", i))) {
                data.decoupled_pitch = *decoupled_pitch;
            }

            if (auto decoupled_pitch_ui_adjust = cfg.get<bool>(std::format("decoupled_pitch_ui_adjust{}", i))) {
                data.decoupled_pitch_ui_adjust = *decoupled_pitch_ui_adjust;
            }
        }
    }
} catch(...) {
    spdlog::error("[VR] Failed to load camera offsets");
}

void VR::load_camera(int index) {
    ZoneScopedN(__FUNCTION__);

    if (index < 0 || index >= m_camera_datas.size()) {
        return;
    }

    const auto& data = m_camera_datas[index];

    m_camera_right_offset->value() = data.offset.x;
    m_camera_up_offset->value() = data.offset.y;
    m_camera_forward_offset->value() = data.offset.z;
    m_world_scale->value() = data.world_scale;
    m_decoupled_pitch->value() = data.decoupled_pitch;
    m_decoupled_pitch_ui_adjust->value() = data.decoupled_pitch_ui_adjust;
}

void VR::save_camera(int index) {
    ZoneScopedN(__FUNCTION__);

    if (index < 0 || index >= m_camera_datas.size()) {
        return;
    }

    auto& data = m_camera_datas[index];

    data.offset = {
        m_camera_right_offset->value(),
        m_camera_up_offset->value(),
        m_camera_forward_offset->value()
    };

    data.world_scale = m_world_scale->value();
    data.decoupled_pitch = m_decoupled_pitch->value();
    data.decoupled_pitch_ui_adjust = m_decoupled_pitch_ui_adjust->value();

    save_cameras();
}

void VR::save_cameras() try {
    ZoneScopedN(__FUNCTION__);

    const auto cameras_txt = uevr::prospi::profiles::active() / "cameras.txt";

    spdlog::info("[VR] Saving camera offsets to {}", cameras_txt.string());

    utility::Config cfg{cameras_txt.string()};

    for (auto i = 0; i < m_camera_datas.size(); i++) {
        const auto& data = m_camera_datas[i];
        cfg.set<float>(std::format("camera_right_offset{}", i), data.offset.x);
        cfg.set<float>(std::format("camera_up_offset{}", i), data.offset.y);
        cfg.set<float>(std::format("camera_forward_offset{}", i), data.offset.z);
        cfg.set<float>(std::format("world_scale{}", i), m_camera_datas[i].world_scale);
        cfg.set<bool>(std::format("decoupled_pitch{}", i), m_camera_datas[i].decoupled_pitch);
        cfg.set<bool>(std::format("decoupled_pitch_ui_adjust{}", i), m_camera_datas[i].decoupled_pitch_ui_adjust);
    }

    cfg.save(cameras_txt.string());
} catch(...) {
    spdlog::error("[VR] Failed to save camera offsets");
}

void VR::publish_prospi_camera_calibrations() {
    // Called only while holding the edit mutex; matching keeps its own immutable snapshot alive.
    if (!m_prospi_camera_match_snapshot.publish(m_prospi_camera_calibrations)) {
        spdlog::error("[VR] Camera calibration snapshot failed; learned matching disabled until the next edit/reload");
    }
}

void VR::save_prospi_camera_calibrations() try {
    ZoneScopedN(__FUNCTION__);

    const auto calibration_path = get_camera_calibration_path();
    std::filesystem::create_directories(calibration_path.parent_path());

    size_t calibration_count{};
    {
        std::scoped_lock _{m_prospi_camera_calibration_mtx};
        calibration_count = m_prospi_camera_calibrations.size();
    }

    if (calibration_count == 0) {
        std::error_code exists_ec{};
        const auto calibration_file_exists = std::filesystem::exists(calibration_path, exists_ec);
        if (!exists_ec && calibration_file_exists) {
            std::error_code remove_ec{};
            std::filesystem::remove(calibration_path, remove_ec);
            if (!remove_ec) {
                spdlog::info("[VR] Cleared camera calibration file {}", calibration_path.string());
            }
        }

        return;
    }

    json data{};
    data["version"] = 1;
    data["cameras"] = json::object();

    {
        std::scoped_lock _{m_prospi_camera_calibration_mtx};
        for (const auto& [camera_id, calibration] : m_prospi_camera_calibrations) {
            auto entry = json{
                {"camera_id", calibration.camera_id},
                {"preset_name", calibration.preset_name},
                {"actual_min_fov", calibration.actual_min_fov},
                {"dolly_distance", calibration.dolly_distance},
                {"projection_multiplier", calibration.projection_multiplier}
            };

            if (calibration.has_pose) {
                entry["preset"] = calibration.preset;
                entry["location"] = {calibration.location.x, calibration.location.y, calibration.location.z};
                entry["rotation"] = {calibration.rotation.x, calibration.rotation.y, calibration.rotation.z};
                entry["raw_fov"] = calibration.raw_fov;
            }

            data["cameras"][camera_id] = std::move(entry);
        }
    }

    std::ofstream file{calibration_path};
    file << data.dump(4);

    spdlog::info("[VR] Saved {} camera calibrations to {}", calibration_count, calibration_path.string());
} catch (const std::exception& e) {
    spdlog::error("[VR] Failed to save camera calibrations: {}", e.what());
} catch (...) {
    spdlog::error("[VR] Failed to save camera calibrations");
}

void VR::load_prospi_camera_calibrations() try {
    ZoneScopedN(__FUNCTION__);

    const auto calibration_path = get_camera_calibration_path();
    std::unordered_map<std::string, ProSpiCameraCalibration> calibrations{};

    if (std::filesystem::exists(calibration_path)) {
        std::ifstream file{calibration_path};
        json data{};
        file >> data;

        if (data.contains("cameras") && data["cameras"].is_object()) {
            for (const auto& [camera_id, value] : data["cameras"].items()) {
                if (!value.is_object()) {
                    continue;
                }

                ProSpiCameraCalibration calibration{};
                calibration.camera_id = value.value("camera_id", camera_id);
                calibration.preset_name = value.value("preset_name", std::string{});
                calibration.actual_min_fov = value.value("actual_min_fov", 20.0f);
                calibration.dolly_distance = value.value("dolly_distance", 3000.0f);
                calibration.projection_multiplier = value.value("projection_multiplier", 1.0f);
                calibration.preset = value.value("preset", 0);
                calibration.raw_fov = value.value("raw_fov", 0.0f);
                if (value.contains("location") && value["location"].is_array() && value["location"].size() >= 3 &&
                    value.contains("rotation") && value["rotation"].is_array() && value["rotation"].size() >= 3) {
                    calibration.location = {
                        value["location"][0].get<float>(),
                        value["location"][1].get<float>(),
                        value["location"][2].get<float>()};
                    calibration.rotation = {
                        value["rotation"][0].get<float>(),
                        value["rotation"][1].get<float>(),
                        value["rotation"][2].get<float>()};
                    calibration.has_pose = true;
                }
                calibrations[calibration.camera_id] = calibration;
            }
        }
    }

    size_t calibration_count{};
    {
        std::scoped_lock _{m_prospi_camera_calibration_mtx};
        m_prospi_camera_calibrations = std::move(calibrations);
        publish_prospi_camera_calibrations();
        calibration_count = m_prospi_camera_calibrations.size();
    }

    spdlog::info("[VR] Loaded {} camera calibrations from {}", calibration_count, calibration_path.string());
} catch (const std::exception& e) {
    spdlog::error("[VR] Failed to load camera calibrations: {}", e.what());
} catch (...) {
    spdlog::error("[VR] Failed to load camera calibrations");
}

void VR::save_current_prospi_camera_calibration() {
    ZoneScopedN(__FUNCTION__);

    const auto camera_id = get_current_prospi_camera_id();
    if (camera_id.empty()) {
        spdlog::warn("[VR] Refusing to save camera calibration without an active camera ID");
        return;
    }

    const auto is_prospi = is_prospi_executable();
    auto preset = (ProSpiCameraPreset)m_match_game_fov_prospi_preset.load(std::memory_order_relaxed);
    auto saved_min_fov = is_prospi ? m_match_game_fov_prospi_actual_min_active.load(std::memory_order_relaxed) : 0.0f;
    if (saved_min_fov <= 0.0f) {
        saved_min_fov = is_prospi ?
            std::clamp(m_match_game_fov_prospi_actual_min->value(), 5.0f, 175.0f) :
            std::clamp(m_match_game_fov_min_enabled->value() ? m_match_game_fov_min->value() : 5.0f, 5.0f, 175.0f);
    }

    ProSpiCameraCalibration calibration{};
    calibration.camera_id = camera_id;
    calibration.preset_name = is_prospi ? get_prospi_camera_preset_name(preset) : std::string{};
    calibration.actual_min_fov = std::clamp(saved_min_fov, 5.0f, 175.0f);
    calibration.dolly_distance = std::clamp(m_match_game_fov_dolly_distance->value(), 10.0f, 50000.0f);
    calibration.projection_multiplier = std::clamp(m_match_game_fov_multiplier->value(), 0.1f, 3.0f);
    if (is_prospi) {
        const auto last_sample = get_last_detected_prospi_camera_sample();
        if (last_sample.valid && last_sample.camera_id == camera_id) {
            calibration.has_pose = true;
            calibration.preset = last_sample.preset;
            calibration.location = last_sample.location;
            calibration.rotation = last_sample.rotation;
            calibration.raw_fov = last_sample.raw_fov;
        }
    }

    {
        std::scoped_lock _{m_prospi_camera_calibration_mtx};
        m_prospi_camera_calibrations[camera_id] = calibration;
        publish_prospi_camera_calibrations();
    }

    save_prospi_camera_calibrations();

    spdlog::info(
        "[VR] Saved camera calibration camera={} preset={} min={:.2f} mult={:.2f} dolly={:.2f}",
        calibration.camera_id,
        calibration.preset_name.empty() ? "None" : calibration.preset_name,
        calibration.actual_min_fov,
        calibration.projection_multiplier,
        calibration.dolly_distance
    );
}

void VR::clear_current_prospi_camera_calibration() {
    ZoneScopedN(__FUNCTION__);

    const auto camera_id = get_current_prospi_camera_id();
    if (camera_id.empty()) {
        spdlog::warn("[VR] Refusing to clear camera calibration without an active camera ID");
        return;
    }

    bool removed = false;
    {
        std::scoped_lock _{m_prospi_camera_calibration_mtx};
        removed = m_prospi_camera_calibrations.erase(camera_id) > 0;
        if (removed) { publish_prospi_camera_calibrations(); }
    }

    if (removed) {
        save_prospi_camera_calibrations();
        spdlog::info("[VR] Cleared camera calibration for camera={}", camera_id);
    }
}

void VR::clear_current_prospi_preset_calibrations() {
    ZoneScopedN(__FUNCTION__);

    const auto preset = (ProSpiCameraPreset)m_match_game_fov_prospi_preset.load(std::memory_order_relaxed);
    const auto preset_name = std::string{get_prospi_camera_preset_name(preset)};
    if (preset == ProSpiCameraPreset::None || preset_name == "None") {
        spdlog::warn("[VR] Refusing to clear ProSpi preset calibrations without an active preset");
        return;
    }

    size_t removed{};
    {
        std::scoped_lock _{m_prospi_camera_calibration_mtx};
        for (auto it = m_prospi_camera_calibrations.begin(); it != m_prospi_camera_calibrations.end();) {
            if (it->second.preset_name == preset_name) {
                it = m_prospi_camera_calibrations.erase(it);
                ++removed;
            } else {
                ++it;
            }
        }
        if (removed > 0) { publish_prospi_camera_calibrations(); }
    }

    if (removed > 0) {
        save_prospi_camera_calibrations();
        spdlog::info("[VR] Cleared {} ProSpi calibrations for preset={}", removed, preset_name);
    }
}

std::string VR::get_current_prospi_camera_id() {
    std::scoped_lock _{m_prospi_camera_calibration_mtx};
    return m_prospi_current_camera_id;
}

void VR::record_prospi_field_map_sample(
    const std::string& camera_id,
    int32_t preset,
    std::string_view preset_name,
    const glm::vec3& location,
    const glm::vec3& rotation,
    float raw_fov,
    float dolly_distance,
    float actual_min_fov,
    float projection_multiplier,
    bool calibration_applied,
    bool auto_dolly_applied) {
    if (camera_id.empty()) {
        return;
    }

    ProSpiFieldMapSample sample{};
    sample.valid = true;
    sample.camera_id = camera_id;
    sample.preset_name = std::string{preset_name};
    sample.preset = preset;
    sample.location = location;
    sample.rotation = rotation;
    sample.raw_fov = raw_fov;
    sample.dolly_distance = std::clamp(dolly_distance, 10.0f, 50000.0f);
    sample.actual_min_fov = std::clamp(actual_min_fov > 0.0f ? actual_min_fov : m_match_game_fov_prospi_actual_min->value(), 5.0f, 175.0f);
    sample.projection_multiplier = std::clamp(projection_multiplier, 0.1f, 3.0f);
    sample.calibration_applied = calibration_applied;
    sample.auto_dolly_applied = auto_dolly_applied;
    sample.timestamp_ms = steady_clock_ms();

    std::scoped_lock _{m_prospi_field_map_mtx};

    m_prospi_last_detected_camera = sample;

    const auto should_update_previous =
        m_prospi_field_map_count > 0 &&
        m_prospi_field_map_samples[(m_prospi_field_map_next + m_prospi_field_map_samples.size() - 1) % m_prospi_field_map_samples.size()].camera_id == camera_id;

    if (should_update_previous) {
        auto& previous = m_prospi_field_map_samples[(m_prospi_field_map_next + m_prospi_field_map_samples.size() - 1) % m_prospi_field_map_samples.size()];
        sample.sequence = previous.sequence;
        previous = sample;
        return;
    }

    sample.sequence = ++m_prospi_field_map_sequence;
    m_prospi_field_map_samples[m_prospi_field_map_next] = sample;
    m_prospi_field_map_next = (m_prospi_field_map_next + 1) % m_prospi_field_map_samples.size();
    m_prospi_field_map_count = (std::min)(m_prospi_field_map_count + 1, m_prospi_field_map_samples.size());

    if (!m_prospi_selected_field_map_camera.valid) {
        m_prospi_selected_field_map_camera = sample;
        m_prospi_tune_camera_dolly_distance = sample.dolly_distance;
        m_prospi_tune_camera_projection_multiplier = sample.projection_multiplier;
    }
}

std::vector<VR::ProSpiFieldMapSample> VR::get_prospi_field_map_samples_snapshot() {
    std::vector<ProSpiFieldMapSample> samples{};

    std::scoped_lock _{m_prospi_field_map_mtx};
    samples.reserve(m_prospi_field_map_count);

    const auto capacity = m_prospi_field_map_samples.size();
    const auto start = (m_prospi_field_map_next + capacity - m_prospi_field_map_count) % capacity;
    for (size_t i = 0; i < m_prospi_field_map_count; ++i) {
        const auto& sample = m_prospi_field_map_samples[(start + i) % capacity];
        if (sample.valid) {
            samples.push_back(sample);
        }
    }

    return samples;
}

VR::ProSpiFieldMapSample VR::get_last_detected_prospi_camera_sample() {
    std::scoped_lock _{m_prospi_field_map_mtx};
    return m_prospi_last_detected_camera;
}

VR::ProSpiFieldMapSample VR::get_selected_prospi_field_map_sample() {
    std::scoped_lock _{m_prospi_field_map_mtx};
    return m_prospi_selected_field_map_camera;
}

void VR::select_prospi_field_map_sample(const ProSpiFieldMapSample& sample) {
    if (!sample.valid) {
        return;
    }

    std::scoped_lock _{m_prospi_field_map_mtx};
    m_prospi_selected_field_map_camera = sample;
    m_prospi_tune_camera_dolly_distance = sample.dolly_distance;
    m_prospi_tune_camera_projection_multiplier = sample.projection_multiplier;
}

bool VR::apply_prospi_tuning_to_camera(
    const ProSpiFieldMapSample& sample,
    float dolly_distance,
    float projection_multiplier,
    bool save) {
    if (!sample.valid || sample.camera_id.empty()) {
        return false;
    }

    ProSpiCameraCalibration calibration{};
    calibration.camera_id = sample.camera_id;
    calibration.preset_name = sample.preset_name;
    calibration.actual_min_fov = std::clamp(sample.actual_min_fov > 0.0f ? sample.actual_min_fov : m_match_game_fov_prospi_actual_min->value(), 5.0f, 175.0f);
    calibration.dolly_distance = std::clamp(dolly_distance, 10.0f, 50000.0f);
    calibration.projection_multiplier = std::clamp(projection_multiplier, 0.1f, 3.0f);
    calibration.has_pose = true;
    calibration.preset = sample.preset;
    calibration.location = sample.location;
    calibration.rotation = sample.rotation;
    calibration.raw_fov = sample.raw_fov;

    {
        std::scoped_lock _{m_prospi_camera_calibration_mtx};
        m_prospi_camera_calibrations[calibration.camera_id] = calibration;
        publish_prospi_camera_calibrations();
    }

    m_match_game_fov_prospi_camera_calibration_auto->value() = true;
    if (save) {
        save_prospi_camera_calibrations();
        if (g_framework != nullptr) {
            g_framework->deferred_save_config();
        }
    }

    {
        std::scoped_lock _{m_prospi_field_map_mtx};
        if (m_prospi_selected_field_map_camera.camera_id == sample.camera_id) {
            m_prospi_selected_field_map_camera.dolly_distance = calibration.dolly_distance;
            m_prospi_selected_field_map_camera.projection_multiplier = calibration.projection_multiplier;
        }

        if (m_prospi_last_detected_camera.camera_id == sample.camera_id) {
            m_prospi_last_detected_camera.dolly_distance = calibration.dolly_distance;
            m_prospi_last_detected_camera.projection_multiplier = calibration.projection_multiplier;
        }

        for (auto& field_sample : m_prospi_field_map_samples) {
            if (field_sample.valid && field_sample.camera_id == sample.camera_id) {
                field_sample.dolly_distance = calibration.dolly_distance;
                field_sample.projection_multiplier = calibration.projection_multiplier;
                field_sample.calibration_applied = true;
            }
        }
    }

    if (save) {
        spdlog::info(
            "[PROSPI_FIELD_MAP] applied tuning camera={} preset={} dolly={:.2f} min={:.2f} mult={:.2f}",
            calibration.camera_id,
            calibration.preset_name.empty() ? "None" : calibration.preset_name,
            calibration.dolly_distance,
            calibration.actual_min_fov,
            calibration.projection_multiplier);
    }

    return true;
}

void VR::draw_prospi_field_map_visualizer() {
    auto samples = get_prospi_field_map_samples_snapshot();
    auto last_sample = get_last_detected_prospi_camera_sample();
    auto selected_sample = get_selected_prospi_field_map_sample();

    {
        std::scoped_lock _{m_prospi_field_map_mtx};
        m_prospi_tune_camera_dolly_distance = std::clamp(m_prospi_tune_camera_dolly_distance, 10.0f, 50000.0f);
        m_prospi_tune_camera_projection_multiplier = std::clamp(m_prospi_tune_camera_projection_multiplier, 0.1f, 3.0f);
    }

    if (last_sample.valid) {
        ImGui::Text("Last Detected: %s", last_sample.preset_name.empty() ? "None" : last_sample.preset_name.c_str());
        ImGui::Text("Last Coords: L(%.0f, %.0f, %.0f) R(%.0f, %.0f, %.0f) FOV %.1f",
            last_sample.location.x,
            last_sample.location.y,
            last_sample.location.z,
            last_sample.rotation.x,
            last_sample.rotation.y,
            last_sample.rotation.z,
            last_sample.raw_fov);
    } else {
        ImGui::Text("Last Detected: None");
    }

    float tune_dolly{};
    float tune_multiplier{};
    {
        std::scoped_lock _{m_prospi_field_map_mtx};
        tune_dolly = m_prospi_tune_camera_dolly_distance;
        tune_multiplier = m_prospi_tune_camera_projection_multiplier;
    }

    const auto live_tune_target = selected_sample.valid ? selected_sample : last_sample;
    const auto dolly_dragged = ImGui::DragFloat("Last/Selected Camera Dolly", &tune_dolly, 10.0f, 10.0f, 50000.0f, "%.0f");
    const auto dolly_drag_committed = ImGui::IsItemDeactivatedAfterEdit();
    if (dolly_dragged) {
        std::scoped_lock _{m_prospi_field_map_mtx};
        m_prospi_tune_camera_dolly_distance = std::clamp(tune_dolly, 10.0f, 50000.0f);
    }
    if (dolly_dragged && live_tune_target.valid) {
        apply_prospi_tuning_to_camera(live_tune_target, tune_dolly, tune_multiplier, false);
    }
    if (dolly_drag_committed && live_tune_target.valid) {
        apply_prospi_tuning_to_camera(live_tune_target, tune_dolly, tune_multiplier, true);
    }

    const auto multiplier_dragged = ImGui::DragFloat("Last/Selected Camera FOV Multiplier", &tune_multiplier, 0.005f, 0.1f, 3.0f, "%.3f");
    const auto multiplier_drag_committed = ImGui::IsItemDeactivatedAfterEdit();
    if (multiplier_dragged) {
        std::scoped_lock _{m_prospi_field_map_mtx};
        m_prospi_tune_camera_projection_multiplier = std::clamp(tune_multiplier, 0.1f, 3.0f);
    }
    if (multiplier_dragged && live_tune_target.valid) {
        apply_prospi_tuning_to_camera(live_tune_target, tune_dolly, tune_multiplier, false);
    }
    if (multiplier_drag_committed && live_tune_target.valid) {
        apply_prospi_tuning_to_camera(live_tune_target, tune_dolly, tune_multiplier, true);
    }

    if (ImGui::Button("Use Last Camera Tuning")) {
        if (last_sample.valid) {
            select_prospi_field_map_sample(last_sample);
        }
    }

    ImGui::SameLine();

    if (ImGui::Button("Apply Slider to Last Detected ProSpi Camera")) {
        if (last_sample.valid) {
            float dolly{};
            float multiplier{};
            {
                std::scoped_lock _{m_prospi_field_map_mtx};
                dolly = m_prospi_tune_camera_dolly_distance;
                multiplier = m_prospi_tune_camera_projection_multiplier;
            }

            apply_prospi_tuning_to_camera(last_sample, dolly, multiplier);
        }
    }

    ImGui::SameLine();

    if (ImGui::Button("Save Last + Enable Learned Assist")) {
        if (last_sample.valid) {
            float dolly{};
            float multiplier{};
            {
                std::scoped_lock _{m_prospi_field_map_mtx};
                dolly = m_prospi_tune_camera_dolly_distance;
                multiplier = m_prospi_tune_camera_projection_multiplier;
            }

            if (apply_prospi_tuning_to_camera(last_sample, dolly, multiplier)) {
                m_match_game_fov_prospi_auto_camera_sequencer->value() = true;
                m_match_game_fov_prospi_auto_camera_sequencer_mode->value() = PROSPI_AUTO_CAMERA_SEQUENCER_LEARNED_ASSIST;
            }
        }
    }

    if (selected_sample.valid) {
        ImGui::Text("Selected: #%llu %s", (unsigned long long)selected_sample.sequence, selected_sample.preset_name.empty() ? "None" : selected_sample.preset_name.c_str());
        ImGui::Text("Selected Camera: %s", selected_sample.camera_id.c_str());

        if (ImGui::Button("Apply Slider to Selected Field Map Camera")) {
            float dolly{};
            float multiplier{};
            {
                std::scoped_lock _{m_prospi_field_map_mtx};
                dolly = m_prospi_tune_camera_dolly_distance;
                multiplier = m_prospi_tune_camera_projection_multiplier;
            }

            apply_prospi_tuning_to_camera(selected_sample, dolly, multiplier);
        }
    }

    ImGui::TextDisabled("Apply saves a per-camera calibration and enables Auto Apply Camera Calibration.");
    ImGui::TextDisabled("Dragging dolly or FOV multiplier previews the selected camera immediately; releasing saves.");
    m_match_game_fov_prospi_field_map_flip_x->draw("Flip Field Map X");
    ImGui::SameLine();
    m_match_game_fov_prospi_field_map_flip_y->draw("Flip Field Map Y");

    const auto avail = ImGui::GetContentRegionAvail();
    const ImVec2 canvas_size{(std::max)(360.0f, avail.x), 320.0f};
    const auto canvas_pos = ImGui::GetCursorScreenPos();
    const auto canvas_end = ImVec2{canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y};
    auto* draw_list = ImGui::GetWindowDrawList();

    draw_list->AddRectFilled(canvas_pos, canvas_end, IM_COL32(16, 34, 22, 220), 6.0f);
    draw_list->AddRect(canvas_pos, canvas_end, IM_COL32(140, 190, 150, 180), 6.0f);

    const auto map_point = [&](const glm::vec3& location) -> ImVec2 {
        auto nx = std::clamp(location.x / 9000.0f, -1.0f, 1.0f);
        auto ny = std::clamp((-location.y + 1000.0f) / 15000.0f, 0.0f, 1.0f);
        if (m_match_game_fov_prospi_field_map_flip_x->value()) {
            nx = -nx;
        }
        if (m_match_game_fov_prospi_field_map_flip_y->value()) {
            ny = 1.0f - ny;
        }

        const auto field_center = ImVec2{canvas_pos.x + canvas_size.x * 0.5f, canvas_pos.y + canvas_size.y * 0.83f};
        return ImVec2{
            field_center.x + nx * canvas_size.x * 0.42f,
            field_center.y - ny * canvas_size.y * 0.76f
        };
    };

    const auto field_center = ImVec2{canvas_pos.x + canvas_size.x * 0.5f, canvas_pos.y + canvas_size.y * 0.83f};
    const auto first_base = ImVec2{field_center.x + canvas_size.x * 0.20f, field_center.y - canvas_size.y * 0.18f};
    const auto second_base = ImVec2{field_center.x, field_center.y - canvas_size.y * 0.35f};
    const auto third_base = ImVec2{field_center.x - canvas_size.x * 0.20f, field_center.y - canvas_size.y * 0.18f};
    const auto center_field = ImVec2{field_center.x, canvas_pos.y + canvas_size.y * 0.12f};

    draw_list->AddLine(field_center, first_base, IM_COL32(235, 235, 210, 180), 2.0f);
    draw_list->AddLine(first_base, second_base, IM_COL32(235, 235, 210, 180), 2.0f);
    draw_list->AddLine(second_base, third_base, IM_COL32(235, 235, 210, 180), 2.0f);
    draw_list->AddLine(third_base, field_center, IM_COL32(235, 235, 210, 180), 2.0f);
    draw_list->AddBezierCubic(
        ImVec2{canvas_pos.x + canvas_size.x * 0.08f, canvas_pos.y + canvas_size.y * 0.28f},
        ImVec2{canvas_pos.x + canvas_size.x * 0.24f, canvas_pos.y + canvas_size.y * 0.02f},
        ImVec2{canvas_pos.x + canvas_size.x * 0.76f, canvas_pos.y + canvas_size.y * 0.02f},
        ImVec2{canvas_pos.x + canvas_size.x * 0.92f, canvas_pos.y + canvas_size.y * 0.28f},
        IM_COL32(235, 235, 210, 120),
        2.0f);

    draw_list->AddText(ImVec2{field_center.x - 18.0f, field_center.y + 8.0f}, IM_COL32_WHITE, "HOME");
    draw_list->AddText(ImVec2{first_base.x + 4.0f, first_base.y - 6.0f}, IM_COL32_WHITE, "1B");
    draw_list->AddText(ImVec2{second_base.x + 4.0f, second_base.y - 18.0f}, IM_COL32_WHITE, "2B");
    draw_list->AddText(ImVec2{third_base.x - 22.0f, third_base.y - 6.0f}, IM_COL32_WHITE, "3B");
    draw_list->AddText(ImVec2{center_field.x - 10.0f, center_field.y - 14.0f}, IM_COL32_WHITE, "CF");
    draw_list->AddText(ImVec2{canvas_pos.x + 10.0f, canvas_pos.y + 8.0f}, IM_COL32(220, 240, 220, 220), "Field view: HOME bottom -> CF top");
    draw_list->AddText(ImVec2{canvas_pos.x + canvas_size.x * 0.70f, canvas_pos.y + canvas_size.y * 0.50f}, IM_COL32(120, 240, 150, 220), "1B / RF");
    draw_list->AddText(ImVec2{canvas_pos.x + canvas_size.x * 0.08f, canvas_pos.y + canvas_size.y * 0.50f}, IM_COL32(255, 140, 145, 220), "3B / LF");
    draw_list->AddText(ImVec2{canvas_pos.x + canvas_size.x * 0.43f, canvas_end.y - 22.0f}, IM_COL32(220, 240, 220, 180), "Backstop");

    ImGui::InvisibleButton("##ProSpiFieldMap", canvas_size);
    const auto hovered = ImGui::IsItemHovered();
    const auto clicked = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const auto mouse = ImGui::GetIO().MousePos;

    float best_distance_sq = 999999.0f;
    std::optional<ProSpiFieldMapSample> clicked_sample{};

    const auto color_for_sample = [](const ProSpiFieldMapSample& sample) -> ImU32 {
        const auto preset = (ProSpiCameraPreset)sample.preset;
        switch (preset) {
        case ProSpiCameraPreset::GameplayBehindPlate:
        case ProSpiCameraPreset::HomePlateWaistHigh:
        case ProSpiCameraPreset::HomePlateWaistHighReverse:
        case ProSpiCameraPreset::BehindPlateWideTelephoto:
        case ProSpiCameraPreset::BehindPlateElevatedSweep:
        case ProSpiCameraPreset::BackstopHighTelephoto:
        case ProSpiCameraPreset::PlateHighTelephoto:
        case ProSpiCameraPreset::HomePlateOverheadTelephoto:
            return IM_COL32(245, 225, 105, 255);
        case ProSpiCameraPreset::FirstBaseTelephoto:
        case ProSpiCameraPreset::FirstBaseWideTelephoto:
        case ProSpiCameraPreset::FirstBaseOutfieldLineLow:
        case ProSpiCameraPreset::FirstBaseCornerLow:
        case ProSpiCameraPreset::FirstBaseInfieldLow:
        case ProSpiCameraPreset::RightFieldCornerTelephoto:
        case ProSpiCameraPreset::RightFieldLineTelephoto:
        case ProSpiCameraPreset::RightCenterFieldTelephoto:
            return IM_COL32(90, 220, 120, 255);
        case ProSpiCameraPreset::ThirdBaseTelephoto:
        case ProSpiCameraPreset::ThirdBaseRelayLow:
        case ProSpiCameraPreset::ThirdBaseOutfieldLineLow:
        case ProSpiCameraPreset::ThirdBaseFoulTerritoryLow:
        case ProSpiCameraPreset::ThirdBaseCornerLow:
        case ProSpiCameraPreset::ThirdBaseWideTelephoto:
        case ProSpiCameraPreset::OffsetCenterFieldTelephoto:
            return IM_COL32(235, 110, 120, 255);
        case ProSpiCameraPreset::CenterFieldTelephoto:
        case ProSpiCameraPreset::CenterFieldHighTelephoto:
        case ProSpiCameraPreset::DeepOutfieldTelephoto:
        case ProSpiCameraPreset::TVBroadcast:
            return IM_COL32(95, 190, 245, 255);
        case ProSpiCameraPreset::OpeningAerialTelephoto:
        case ProSpiCameraPreset::HomePlateSkyAerial:
        case ProSpiCameraPreset::UpperDeckTelephoto:
        case ProSpiCameraPreset::UpperDeckHomeSkyTelephoto:
            return IM_COL32(190, 130, 245, 255);
        case ProSpiCameraPreset::GenericTelephoto:
            return IM_COL32(230, 230, 230, 255);
        case ProSpiCameraPreset::None:
        default:
            return IM_COL32(165, 165, 165, 255);
        }
    };

    for (const auto& sample : samples) {
        const auto point = map_point(sample.location);
        const auto selected = selected_sample.valid && sample.camera_id == selected_sample.camera_id;
        const auto last = last_sample.valid && sample.camera_id == last_sample.camera_id;
        const auto radius = selected ? 6.0f : (last ? 5.0f : 4.0f);
        const auto yaw_rad = glm::radians(sample.rotation.y);
        auto arrow_dx = std::cos(yaw_rad);
        auto arrow_dy = std::sin(yaw_rad);
        if (m_match_game_fov_prospi_field_map_flip_x->value()) {
            arrow_dx = -arrow_dx;
        }
        if (m_match_game_fov_prospi_field_map_flip_y->value()) {
            arrow_dy = -arrow_dy;
        }

        if (clicked) {
            const auto dx = mouse.x - point.x;
            const auto dy = mouse.y - point.y;
            const auto dist_sq = dx * dx + dy * dy;
            if (dist_sq < best_distance_sq && dist_sq <= 144.0f) {
                best_distance_sq = dist_sq;
                clicked_sample = sample;
            }
        }

        draw_list->AddCircleFilled(point, radius, color_for_sample(sample));
        if (selected || last) {
            const auto arrow_len = selected ? 26.0f : 20.0f;
            const auto arrow_end = ImVec2{point.x + arrow_dx * arrow_len, point.y + arrow_dy * arrow_len};
            draw_list->AddLine(point, arrow_end, IM_COL32(255, 255, 255, selected ? 230 : 170), selected ? 2.0f : 1.4f);
            draw_list->AddCircleFilled(arrow_end, selected ? 2.4f : 2.0f, IM_COL32(255, 255, 255, selected ? 230 : 170));
        }
        if (selected) {
            draw_list->AddCircle(point, radius + 3.0f, IM_COL32(255, 255, 255, 255), 12, 2.0f);
        } else if (last) {
            draw_list->AddCircle(point, radius + 2.0f, IM_COL32(255, 255, 120, 255), 12, 1.5f);
        }
    }

    if (clicked_sample.has_value()) {
        select_prospi_field_map_sample(*clicked_sample);
    }

    if (hovered && !samples.empty()) {
        ImGui::SetTooltip("Click a dot to select that camera for the slider. Layout is HOME bottom, CF top, 1B/RF right, 3B/LF left. White arrow shows selected/last camera yaw.");
    }
}

void VR::save_generic_camera_presets() try {
    ZoneScopedN(__FUNCTION__);

    const auto preset_path = get_generic_camera_presets_path();
    std::filesystem::create_directories(preset_path.parent_path());

    size_t preset_count{};
    {
        std::scoped_lock _{m_generic_camera_preset_mtx};
        preset_count = m_generic_camera_presets.size();
    }

    if (preset_count == 0) {
        std::error_code exists_ec{};
        const auto preset_file_exists = std::filesystem::exists(preset_path, exists_ec);
        if (!exists_ec && preset_file_exists) {
            std::error_code remove_ec{};
            std::filesystem::remove(preset_path, remove_ec);
            if (!remove_ec) {
                spdlog::info("[VR] Cleared generic camera preset file {}", preset_path.string());
            }
        }

        return;
    }

    json data{};
    data["version"] = 1;
    data["cameras"] = json::object();

    {
        std::scoped_lock _{m_generic_camera_preset_mtx};
        for (const auto& [camera_id, preset] : m_generic_camera_presets) {
            data["cameras"][camera_id] = {
                {"camera_id", preset.camera_id},
                {"min_fov", preset.min_fov},
                {"dolly_distance", preset.dolly_distance},
                {"projection_multiplier", preset.projection_multiplier},
                {"read_only_camera", preset.read_only_camera}
            };
        }
    }

    std::ofstream file{preset_path};
    file << data.dump(4);

    spdlog::info("[VR] Saved {} generic camera presets to {}", preset_count, preset_path.string());
} catch (const std::exception& e) {
    spdlog::error("[VR] Failed to save generic camera presets: {}", e.what());
} catch (...) {
    spdlog::error("[VR] Failed to save generic camera presets");
}

void VR::load_generic_camera_presets() try {
    ZoneScopedN(__FUNCTION__);

    const auto preset_path = get_generic_camera_presets_path();
    std::unordered_map<std::string, GenericCameraPreset> presets{};

    if (std::filesystem::exists(preset_path)) {
        std::ifstream file{preset_path};
        json data{};
        file >> data;

        if (data.contains("cameras") && data["cameras"].is_object()) {
            for (const auto& [camera_id, value] : data["cameras"].items()) {
                if (!value.is_object()) {
                    continue;
                }

                GenericCameraPreset preset{};
                preset.camera_id = value.value("camera_id", camera_id);
                preset.min_fov = std::clamp(value.value("min_fov", 5.0f), 5.0f, 175.0f);
                preset.dolly_distance = std::clamp(value.value("dolly_distance", 3000.0f), 10.0f, 50000.0f);
                preset.projection_multiplier = std::clamp(value.value("projection_multiplier", 1.0f), 0.1f, 3.0f);
                preset.read_only_camera = value.value("read_only_camera", true);
                presets[preset.camera_id] = preset;
            }
        }
    }

    size_t preset_count{};
    {
        std::scoped_lock _{m_generic_camera_preset_mtx};
        m_generic_camera_presets = std::move(presets);
        preset_count = m_generic_camera_presets.size();
    }

    spdlog::info("[VR] Loaded {} generic camera presets from {}", preset_count, preset_path.string());
} catch (const std::exception& e) {
    spdlog::error("[VR] Failed to load generic camera presets: {}", e.what());
} catch (...) {
    spdlog::error("[VR] Failed to load generic camera presets");
}

void VR::save_current_generic_camera_preset() {
    ZoneScopedN(__FUNCTION__);

    const auto camera_id = get_current_game_camera_id();
    if (camera_id.empty()) {
        spdlog::warn("[VR] Refusing to save generic camera preset without an active camera ID");
        return;
    }

    GenericCameraPreset preset{};
    preset.camera_id = camera_id;
    preset.min_fov = std::clamp(
        m_match_game_fov_min_enabled->value() ? m_match_game_fov_min->value() : m_game_fov_raw.load(std::memory_order_relaxed),
        5.0f,
        175.0f);
    preset.dolly_distance = std::clamp(m_match_game_fov_dolly_distance->value(), 10.0f, 50000.0f);
    preset.projection_multiplier = std::clamp(m_match_game_fov_multiplier->value(), 0.1f, 3.0f);
    preset.read_only_camera = m_match_game_fov_read_only_camera->value();

    {
        std::scoped_lock _{m_generic_camera_preset_mtx};
        m_generic_camera_presets[camera_id] = preset;
    }

    save_generic_camera_presets();

    spdlog::info(
        "[VR] Saved generic camera preset camera={} min={:.2f} mult={:.2f} dolly={:.2f} read_only={}",
        preset.camera_id,
        preset.min_fov,
        preset.projection_multiplier,
        preset.dolly_distance,
        preset.read_only_camera);
}

void VR::clear_current_generic_camera_preset() {
    ZoneScopedN(__FUNCTION__);

    const auto camera_id = get_current_game_camera_id();
    if (camera_id.empty()) {
        spdlog::warn("[VR] Refusing to clear generic camera preset without an active camera ID");
        return;
    }

    bool removed = false;
    {
        std::scoped_lock _{m_generic_camera_preset_mtx};
        removed = m_generic_camera_presets.erase(camera_id) > 0;
    }

    if (removed) {
        save_generic_camera_presets();
        spdlog::info("[VR] Cleared generic camera preset for camera={}", camera_id);
    }
}

std::string VR::get_current_game_camera_id() {
    std::scoped_lock _{m_generic_camera_preset_mtx};
    return m_current_game_camera_id;
}


void VR::on_pre_imgui_frame() {
    ZoneScopedN(__FUNCTION__);

    m_xinput_context.update();

    if (!get_runtime()->ready()) {
        return;
    }

    if (!m_disable_overlay) {
        m_overlay_component.on_pre_imgui_frame();
    }
}

void VR::handle_keybinds() {
    ZoneScopedN(__FUNCTION__);

    if (m_keybind_recenter->is_key_down_once()) {
        recenter_view();
    }

     if (m_keybind_recenter_horizon->is_key_down_once()) {
        recenter_horizon();
    }	
    	
    if (m_keybind_load_camera_0->is_key_down_once()) {
        load_camera(0);
    }

    if (m_keybind_load_camera_1->is_key_down_once()) {
        load_camera(1);
    }

    if (m_keybind_load_camera_2->is_key_down_once()) {
        load_camera(2);
    }

    if (m_keybind_set_standing_origin->is_key_down_once()) {
        m_standing_origin = get_position(0);
    }

    if (m_keybind_toggle_2d_screen->is_key_down_once()) {
        m_2d_screen_mode->toggle();
    }

    if (m_keybind_disable_vr->is_key_down_once()) {
        m_disable_vr = !m_disable_vr; // definitely should not be persistent
    }

    // The Slate UI
    if (m_keybind_toggle_gui->is_key_down_once()) {
        m_enable_gui->toggle();
    }
}

void VR::on_frame() {
    ZoneScopedN(__FUNCTION__);

    if (!sdk::where_seeds_fall_version_ready()) {
        SPDLOG_WARNING_EVERY_N_SEC(5, "[WhereSeedsFall] Waiting for a validated native engine version before CVars, reflection and stereo hooks");
        return;
    }

    m_last_mod_frame = std::chrono::steady_clock::now();
    m_cvar_manager->on_frame();
    handle_keybinds();

    if (!get_runtime()->ready()) {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    const auto is_allowed_draw_window = now - m_last_xinput_update.load(std::memory_order_relaxed) < std::chrono::seconds(2);

    if (!is_allowed_draw_window) {
        m_rt_modifier.draw = false;
    }

    if (is_allowed_draw_window && m_xinput_context.headlocked_begin_held && !FrameworkConfig::get()->is_l3_r3_long_press()) {
        const auto rt_size = g_framework->get_rt_size();

        ImGui::Begin("AimMethod Notification", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav);

        ImGui::Text("Continue holding down L3 + R3 to toggle aim method");

        if (std::chrono::steady_clock::now() - m_xinput_context.headlocked_begin >= std::chrono::seconds(1)) {
            if (m_aim_method->value() == VR::AimMethod::GAME) {
                m_aim_method->value() = m_previous_aim_method;
            } else {
                m_aim_method->value() = VR::AimMethod::GAME; // turns it off
            }

            m_xinput_context.headlocked_begin_held = false;
        } else {
            if (m_aim_method->value() != VR::AimMethod::GAME) {
                m_previous_aim_method = (VR::AimMethod)m_aim_method->value();
            } else if (m_previous_aim_method == VR::AimMethod::GAME) {
                m_previous_aim_method = VR::AimMethod::HEAD; // so it will at least be something
            }
        }

        const auto window_size = ImGui::GetWindowSize();

        const auto centered_x = (rt_size.x / 2) - (window_size.x / 2);
        const auto centered_y = (rt_size.y / 2) - (window_size.y / 2);
        ImGui::SetWindowPos(ImVec2(centered_x, centered_y), ImGuiCond_Always);

        ImGui::End();
    }

    if (m_rt_modifier.draw) {
        const auto rt_size = g_framework->get_rt_size();

        ImGui::Begin("RT Modifier Controls", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav);
        
        ImGui::Separator();
        ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "RT + Left Stick: Camera left/right/forward/back");
        ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "RT + Right Stick: Camera up/down");
        
        ImGui::Text("Page: %d", m_rt_modifier.page + 1);
        ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "DPad Left: Previous page | DPad Right: Next page");

        switch (m_rt_modifier.page) {
        case 2:
            ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "RT + B: Save Camera 2");
            ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "RT + Y: Save Camera 1");
            ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "RT + X: Save Camera 0");
            break;

        case 1:
            ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "RT + B: Load Camera 2");
            ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "RT + Y: Load Camera 1");
            ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "RT + X: Load Camera 0");
            break;

        case 0:
        default:
            ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "RT + B: Reset camera offset");
            ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "RT + Y: Recenter view");
            ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "RT + X: Reset standing origin");
            m_rt_modifier.page = 0;
            break;
        }

        const auto window_size = ImGui::GetWindowSize();

        const auto centered_x = (rt_size.x / 2) - (window_size.x / 2);
        const auto centered_y = (rt_size.y / 2) - (window_size.y / 2);
        ImGui::SetWindowPos(ImVec2(centered_x, centered_y), ImGuiCond_Always);
        ImGui::End();
    }
}

void VR::on_present() {
    utility::pacing::ScopedEvent pacing_present{utility::pacing::Stage::present};
    ZoneScopedN(__FUNCTION__);

    m_present_thread_id = GetCurrentThreadId();

    utility::ScopeGuard _guard {[&]() {
        if (!is_using_afr() || (m_render_frame_count + 1) % 2 == m_left_eye_interval) {
            SetEvent(m_present_finished_event);
        }

        m_last_frame_count = m_render_frame_count;
    }};

    m_frame_count = get_runtime()->internal_render_frame_count;
    pacing_present.data().domain = m_frame_count >= 0 ? utility::pacing::Domain::uevr_render : utility::pacing::Domain::unknown;
    pacing_present.data().frame = static_cast<uint32_t>(m_frame_count);

    if (!is_using_afr() || m_render_frame_count % 2 == m_left_eye_interval) {
        ResetEvent(m_present_finished_event);
    }

    auto runtime = get_runtime();

    if (!runtime->loaded) {
        m_fake_stereo_hook->on_frame(); // Just let all the hooks engage, whatever.
        return;
    }

    runtime->consume_events(nullptr);

    m_fake_stereo_hook->on_frame();

    if (service_mono_transition_present()) { return; }

    auto openvr = get_runtime<runtimes::OpenVR>();

    if (runtime->is_openvr()) {
        if (openvr->got_first_poses) {
            const auto hmd_activity = openvr->hmd->GetTrackedDeviceActivityLevel(vr::k_unTrackedDeviceIndex_Hmd);
            auto hmd_active = hmd_activity == vr::k_EDeviceActivityLevel_UserInteraction || hmd_activity == vr::k_EDeviceActivityLevel_UserInteraction_Timeout;

            if (hmd_active) {
                openvr->last_hmd_active_time = std::chrono::system_clock::now();
            }

            const auto now = std::chrono::system_clock::now();

            if (now - openvr->last_hmd_active_time <= std::chrono::seconds(5)) {
                hmd_active = true;
            }

            openvr->is_hmd_active = hmd_active;

            // upon headset re-entry, reinitialize OpenVR
            if (openvr->is_hmd_active && !openvr->was_hmd_active) {
                openvr->wants_reinitialize = true;
            }

            openvr->was_hmd_active = openvr->is_hmd_active;

            if (!is_hmd_active()) {
                return;
            }
        } else {
            openvr->is_hmd_active = true; // We need to force out an initial WaitGetPoses call
            openvr->was_hmd_active = true;
        }
    }

    // attempt to fix crash when reinitializing openvr
    std::scoped_lock _{m_openvr_mtx};
    m_submitted = false;

    const auto renderer = g_framework->get_renderer_type();
    vr::EVRCompositorError e = vr::EVRCompositorError::VRCompositorError_None;

    const auto is_left_eye_frame = is_using_afr() ? (m_render_frame_count % 2 == m_left_eye_interval) : true;

    if (is_left_eye_frame && get_synchronize_stage() == VR::SynchronizeStage::LATE) {
        const auto had_sync = runtime->got_first_sync;
        runtime->synchronize_frame(std::nullopt, VRRuntime::SyncFrameCallsite::VRLateOnPresent);

        if (!runtime->got_first_poses || !had_sync) {
            update_hmd_state();
        }
    }

    if (renderer == Framework::RendererType::D3D11) {
        // if we don't do this then D3D11 OpenXR freezes for some reason.
        if (!runtime->got_first_sync) {
            SPDLOG_INFO_EVERY_N_SEC(1, "Attempting to sync!");
            if (get_synchronize_stage() == VR::SynchronizeStage::LATE) {
                runtime->synchronize_frame(std::nullopt, VRRuntime::SyncFrameCallsite::VRD3D11InitialSync);
            }

            update_hmd_state();
        }

        m_is_d3d12 = false;
        e = m_d3d11.on_frame(this);
    } else if (renderer == Framework::RendererType::D3D12) {
        m_is_d3d12 = true;
        e = m_d3d12.on_frame(this);
    }

    // force a waitgetposes call to fix this...
    if (e == vr::EVRCompositorError::VRCompositorError_AlreadySubmitted && runtime->is_openvr()) {
        openvr->got_first_poses = false;
        openvr->needs_pose_update = true;
    }

    if (m_submitted) {
        if (m_submitted) {
            if (!m_disable_overlay) {
                m_overlay_component.on_post_compositor_submit();
            }

            if (runtime->is_openvr()) {
                //vr::VRCompositor()->SetExplicitTimingMode(vr::VRCompositorTimingMode_Explicit_ApplicationPerformsPostPresentHandoff);
                //vr::VRCompositor()->PostPresentHandoff();
            }
        }

        //runtime->needs_pose_update = true;
        m_submitted = false;

        // On the first ever submit, we need to activate the window and set the mouse to the center
        // so the user doesn't have to click on the window to get input.
        if (m_first_submit) {
            m_first_submit = false;
            const auto skip_initial_mouse_warp = is_ue418_executable() && should_skip_post_init_properties();

            // for some reason this doesn't work if called directly from here
            // so we have to do it in a separate thread
            std::thread worker([skip_initial_mouse_warp]() {
                if (!skip_initial_mouse_warp) {
                    g_framework->activate_window();
                    g_framework->set_mouse_to_center();
                } else {
                    spdlog::info("Skipping first-submit window activation/mouse recenter for UE4.18 SkipPostInitProperties compatibility");
                }

                spdlog::info("Finished first submit from worker thread!");
            });
            worker.detach();
        }
    }
}

#if defined(UEVR_ENABLE_QUAD_VIEWS)
// Only the Present owner may replace a session. The instance, action set, runtime
// object, engine hooks and user's reference transform survive both directions.
void VR::service_quad_switch() {
    using uevr::quadview::Change;
    auto& xr = *m_openxr;
    auto& trial = *xr.quad;
    auto& change = trial.change;
    const auto fail = [&](const char* why) {
        change.fail();
        trial.suspended.store(true);
        quad_status(why);
        spdlog::error("[QuadViews] Live session change stopped: {}", why);
    };
    if (xr.wants_reinitialize || trial.suspended.load()) {
        xr.wants_reinitialize = false;
        if (change.phase() != Change::failed) { fail("Session or graphics ownership lost"); }
        return;
    }
    const auto phase = change.phase();
    if (phase == Change::failed) { return; }
    auto& views = trial.view_changes;
    if (phase == Change::idle) {
        if (!trial.native_return.ticket()) { trial.drain_attempts = 0; }
        else if (xr.frame_state.shouldRender && trial.native_return_expired(
                     quad_engine_tick(), std::chrono::steady_clock::now())) {
            fail("No fresh Native frame after session change");
        }
        if (!views.due() || !trial.active() || !trial.submits.load()) { return; }
        if (++views.attempts > 120) { views.complete(uevr::quadview::ViewUpdate::busy); return; }
    } else if (++trial.drain_attempts > 600) {
        if (change.requested()) {
            change.leaving(false);
            trial.drain_attempts = 0;
            quad_status("Busy; session unchanged");
        } else {
            fail("OpenXR transition timed out");
        }
        return;
    }
    // STOPPING, EXITING and READY are driven by xrPollEvent, not by Present.
    if (phase != Change::idle && !change.requested() && phase != Change::drained) { return; }
    if (phase == Change::to_quad && trial.awaiting_native_check()) { return; }
    if (m_native_openxr_async_worker.busy()) { return; }
    std::unique_lock reset{m_reinitialize_mtx, std::try_to_lock};
    if (!reset) { return; }
    std::unique_lock actions{m_actions_mtx, std::try_to_lock};
    if (!actions) { return; }
    std::unique_lock events{xr.event_mtx, std::try_to_lock};
    if (!events) { return; }
    std::unique_lock input{change.input_mutex, std::try_to_lock};
    if (!input) { return; }
    std::unique_lock frames{xr.sync_mtx, std::try_to_lock};
    if (!frames) { return; }
    std::unique_lock poses{xr.sync_assignment_mtx, std::try_to_lock};
    if (!poses) { return; }
    auto& graphics = m_d3d12.openxr();
    std::unique_lock device{graphics.mtx, std::try_to_lock};
    if (!device) { return; }
    std::unique_lock chains{xr.swapchain_mtx, std::try_to_lock};
    if (!chains || phase != change.phase() || xr.frame_began || m_native_openxr_async_worker.busy()) { return; }

    const auto& hook = g_framework->get_d3d12_hook();
    const bool binding_ok = hook && graphics.binding.device && graphics.binding.queue &&
        graphics.binding.device == hook->get_device() && graphics.binding.queue == hook->get_command_queue();
    if (phase == Change::idle) {
        // Use the session switch leases, but never replace or release a GPU
        // object here. Earlier copies keep their own allocator and fences.
        constexpr auto index = uint32_t(runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE);
        const auto ctx = graphics.contexts.find(index);
        const auto chain = xr.swapchains.find(index);
        const auto width = get_hmd_width(), height = get_hmd_height();
        if (!binding_ok || !xr.session_ready || !xr.session || !trial.active() || trial.suspended.load() ||
            xr.instance != trial.prepared_instance || xr.system != trial.prepared_system ||
            !width || width > 8192 || !height || height > 16384 ||
            ctx == graphics.contexts.end() || !ctx->second.quad || ctx->second.quad->fault ||
            chain == xr.swapchains.end() || !chain->second.handle ||
            chain->second.width != int32_t(width * 2) || chain->second.height != int32_t(height)) {
            views.complete(uevr::quadview::ViewUpdate::invalid);
            return;
        }
        const auto& image = ctx->second.quad->access;
        if (image.acquired || image.release_pending || image.failed) { return; }
        const auto status = views.apply(trial.journal, uevr::quadview::loader(), xr.instance, xr.system, width * 2, height);
        spdlog::info("[QuadViews] {} view update result={} target={}x{}",
            views.enabled ? "OpenXR" : "Manual", int(status), width * 2, height);
        return;
    }
    if (change.requested()) {
        trial.drain_attempts = 0;
        const bool to_quad = phase == Change::to_quad;
        // Ask the prepared layer again before giving up a working Native
        // session. Never query from Draw or assume all four sizes are equal.
        const auto prepared = xr.instance && xr.instance == trial.prepared_instance &&
            xr.system && xr.system == trial.prepared_system;
        const auto cfg = to_quad && prepared
            ? uevr::quadview::query(uevr::quadview::loader(), xr.instance, xr.system) : std::nullopt;
        const auto width = get_hmd_width(), height = get_hmd_height();
        const bool pair = trial.verified_pair.ready();
        const auto start = uevr::quadview::Start{
            .opt_in = m_quad_views->value(),
            .raw_method = static_cast<int>(m_rendering_method->value()),
            .fresh_start = !trial.active() && !trial.native_return.ticket(),
            .openxr = get_runtime() == &xr,
            .d3d12 = m_is_d3d12,
            .conflict = !xr.ever_submitted || xr.prediction_scale != 0 || quad_blocker(),
            .known_adapter = to_quad && uevr::quadview::verified_engine_adapter() != nullptr,
            .verified_layer = prepared,
            .quad_extension = cfg.has_value(),
            .quad_config = cfg && width && width <= 8192 && uevr::quadview::pack(*cfg, 2*width, height).has_value(),
            .view_count = cfg ? static_cast<unsigned>(cfg->size()) : 0u,
            .instancing = pair ? uevr::quadview::Instancing::disabled : uevr::quadview::Instancing::unknown,
            .verified_count_pass_history_path = pair
        };
        if (!binding_ok || trial.borrowed.load() || !xr.session_ready || !xr.session ||
            to_quad == trial.active() || (to_quad && uevr::quadview::preflight(start) != uevr::quadview::Route::quad_trial)) {
            change.leaving(false);
            quad_status("Switch declined; current session retained");
            return;
        }
        const auto result = xrRequestExitSession(xr.session);
        const bool exiting = change.leaving(result == XR_SUCCESS);
        if (exiting) { views.reset(); }
        if (exiting && cfg) {
            trial.missed_deadline.store(false);
            trial.journal.configure(*cfg);
        }
        spdlog::info("[QuadViews] Request exit to {} result={} submitted={} withheld={}",
            to_quad ? "quad" : "native", int(result),trial.submits.load(),trial.withheld.load());
        if (!exiting) { quad_status("OpenXR declined the switch; current session retained"); }
        return;
    }

    if (!binding_ok || xr.session_ready || !xr.session || xr.session_state != XR_SESSION_STATE_EXITING ||
        trial.borrowed.load()) { fail("Invalid session at retirement"); return; }

    // No blocking GPU waits or guesses about image ownership. A late copy
    // postpones destruction to another Present. A fault retains the session.
    for (auto& [index, ctx] : graphics.contexts) {
        for (auto& texture : ctx.texture_contexts) {
            if (texture && !texture->commands.references_retired()) { return; }
        }
        if (!ctx.quad) { continue; }
        const auto chain = xr.swapchains.find(index);
        if (ctx.quad->fault || chain == xr.swapchains.end()) { fail("Unretired swapchain"); return; }
        if (ctx.quad->access.acquired && !ctx.quad->access.retire(chain->second.handle, []{ return true; })) { return; }
    }

    if (!change.starting()) { return; }
    graphics.destroy_swapchains();
    if (!graphics.contexts.empty() || !xr.swapchains.empty() || xrDestroySession(xr.session) != XR_SUCCESS) {
        fail("Failed to retire old session");
        return;
    }
    xr.session = XR_NULL_HANDLE;
    xr.session_state = XR_SESSION_STATE_UNKNOWN;
    xr.stage_space = xr.view_space = XR_NULL_HANDLE;
    for (auto& hand : xr.hands) {
        hand.grip_space = hand.aim_space = XR_NULL_HANDLE;
        hand.active = false;
        hand.forced_actions.clear();
        hand.prev_action_states.clear();
        hand.aim_location = {XR_TYPE_SPACE_LOCATION};
        hand.grip_location = {XR_TYPE_SPACE_LOCATION};
        hand.aim_velocity = {XR_TYPE_SPACE_VELOCITY};
        hand.grip_velocity = {XR_TYPE_SPACE_VELOCITY};
    }
    xr.frame_controller_profiles.invalidate();
    xr.frame_state = {XR_TYPE_FRAME_STATE};
    xr.got_first_sync = xr.got_first_poses = xr.got_first_valid_poses = false;
    xr.ever_submitted = xr.frame_began = xr.has_render_frame_count = false;
    xr.needs_pose_update = true;
    xr.clear_frame_synced("quad_switch");
    xr.last_submit_state = {};
    xr.pipeline_states = {};
    xr.native_wait_only_handoff.reset();
    ++xr.native_async_session_generation;
    trial.clock = {};
    trial.return_gap = {};
    trial.drain_attempts = 0;
    trial.verified_pair.retire();
    trial.submits.store(0);
    trial.movies.store(0);
    trial.withheld.store(0);
    trial.reconfirmed.store(0);
    trial.candidate = change.destination() && !quad_blocker();

    XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO, &graphics.binding};
    info.systemId = xr.system;
    if (xrCreateSession(xr.instance, &info, &xr.session) != XR_SUCCESS) {
        fail("OpenXR refused replacement session"); return;
    }
    XrReferenceSpaceCreateInfo space{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    space.poseInReferenceSpace.orientation.w = 1.0f;
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    if (xrCreateReferenceSpace(xr.session, &space, &xr.stage_space) != XR_SUCCESS) {
        fail("Failed to recreate local space"); return;
    }
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    if (xrCreateReferenceSpace(xr.session, &space, &xr.view_space) != XR_SUCCESS) {
        fail("Failed to recreate view space"); return;
    }
    if (xr.attach_session_actions()) { fail("Failed to reattach actions"); return; }
    if (graphics.create_swapchains()) { fail("Failed to recreate images"); return; }
    quad_status("Waiting for the new OpenXR session");
}
#endif
void VR::on_post_present() {
    utility::pacing::ScopedEvent pacing_post_present{utility::pacing::Stage::post_present};
    FrameMark;
    FrameMarkNamed("Present");
    ZoneScopedN(__FUNCTION__);

    const auto is_same_frame = m_render_frame_count > 0 && m_render_frame_count == m_frame_count;

    const auto completed_present_frame = m_frame_count;
    pacing_post_present.data().domain = completed_present_frame >= 0 ? utility::pacing::Domain::uevr_render : utility::pacing::Domain::unknown;
    pacing_post_present.data().frame = completed_present_frame;
    m_render_frame_count = completed_present_frame;
    if (m_fake_stereo_hook != nullptr) {
        m_fake_stereo_hook->observe_native_frame_present(completed_present_frame);
    }

    auto runtime = get_runtime();

    if (!get_runtime()->loaded) {
        return;
    }

    std::scoped_lock _{m_openvr_mtx};

    if (runtime->is_openxr() && m_openxr->native_wait_only_handoff.faulted()) {
        // Only the control thread requests reinitialization. The worker's
        // atomic fault flag already blocks an unproven second wait/begin/end.
        runtime->wants_reinitialize = true;
    }

    if (!m_is_d3d12) {
        m_d3d11.on_post_present(this);
    } else {
        m_d3d12.on_post_present(this);
    }

    bool native_openxr_async_wait_requested = false;
    const bool wait_only_owned = m_native_openxr_async_operation.load(std::memory_order_acquire) == uevr::openxr_wait::Operation::wait_only &&
        m_native_openxr_async_worker.busy();
    if (m_is_d3d12 && runtime->is_openxr() && !runtime->wants_reinitialize &&
        (is_native_openxr_async_wait_active() || m_native_openxr_wait_only->value() || m_native_openxr_wait_only_was_requested || wait_only_owned)) {
        native_openxr_async_wait_requested = request_native_openxr_async_wait();
        if (native_openxr_async_wait_requested) {
            SPDLOG_INFO_ONCE("[OpenXR][native] Running opt-in xrWaitFrame asynchronously after D3D12 submit");
        }
    } else {
        m_native_openxr_async_worker.cancel_pending();
    }

    detect_controllers();

    const auto is_left_eye_frame = is_using_afr() ? (is_same_frame || (m_render_frame_count % 2 == m_left_eye_interval)) : true;

    if (is_left_eye_frame) {
        const auto should_defer_very_late_wait =
            get_synchronize_stage() == VR::SynchronizeStage::VERY_LATE &&
            should_defer_game_specific_very_late_openxr_wait(runtime, m_is_d3d12);

        if (!native_openxr_async_wait_requested && !should_defer_very_late_wait &&
            !(runtime->is_openxr() && runtime->wants_reinitialize) &&
            (get_synchronize_stage() == VR::SynchronizeStage::VERY_LATE || !runtime->got_first_sync)) {
            const auto had_sync = runtime->got_first_sync;
            const auto callsite = get_synchronize_stage() == VR::SynchronizeStage::VERY_LATE
                ? VRRuntime::SyncFrameCallsite::VRVeryLatePostPresent
                : VRRuntime::SyncFrameCallsite::VRPostPresentInitialSync;
            runtime->synchronize_frame(std::nullopt, callsite);

            if (!runtime->got_first_poses || !had_sync) {
                update_hmd_state();
            }
        } else if (should_defer_very_late_wait) {
            SPDLOG_INFO_ONCE("[Stalker2][OpenXR] Deferring VERY_LATE xrWaitFrame to the D3D12 submit path after initial valid poses");
        }

        if (runtime->is_openxr() && m_openxr->can_run_frame_loop() && get_synchronize_stage() > VR::SynchronizeStage::EARLY) {
            if (!m_is_d3d12 && !m_openxr->frame_began) {
                m_openxr->begin_frame("vr_post_present");
            }
        }
    }

#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (runtime->is_openxr() && m_openxr->quad) {
        service_quad_switch();
        return;
    }
#endif
    if (runtime->wants_reinitialize) {
        std::scoped_lock _{m_reinitialize_mtx};

        if (runtime->is_openvr()) {
            m_openvr->wants_reinitialize = false;
            reinitialize_openvr();
        } else if (runtime->is_openxr()) {
            m_native_openxr_async_worker.cancel_pending();
            if (!m_native_openxr_async_worker.busy()) {
                m_openxr->wants_reinitialize = false;
                reinitialize_openxr();
            }
        }
    }
}

uint32_t VR::get_hmd_width() const {
    if (m_2d_screen_mode->value()) {
        if (get_runtime()->is_openxr()) {
            return g_framework->get_rt_size().x * m_openxr->resolution_scale->value();
        }

        return g_framework->get_rt_size().x;
    }

    if (m_extreme_compat_mode->value()) {
        return g_framework->get_rt_size().x;
    }

    return std::max<uint32_t>(get_runtime()->get_width(), 128);
}

uint32_t VR::get_hmd_height() const {
    if (m_2d_screen_mode->value()) {
        if (get_runtime()->is_openxr()) {
            return g_framework->get_rt_size().y * m_openxr->resolution_scale->value();
        }

        return g_framework->get_rt_size().y;
    }

    if (m_extreme_compat_mode->value()) {
        return g_framework->get_rt_size().y;
    }

    return std::max<uint32_t>(get_runtime()->get_height(), 128);
}

void VR::on_draw_sidebar_entry(std::string_view name) {
    const auto hash = utility::hash(name.data());

    // Draw the ui thats always drawn first.
    on_draw_ui();

    /*const auto made_child = ImGui::BeginChild("VRChild", ImVec2(0, 0), true, ImGuiWindowFlags_::ImGuiWindowFlags_NavFlattened);

    utility::ScopeGuard sg([made_child]() {
        if (made_child) {
            ImGui::EndChild();
        }
    });*/

    enum SelectedPage {
        PAGE_RUNTIME,
        PAGE_UNREAL,
        PAGE_INPUT,
        PAGE_CAMERA,
        PAGE_KEYBINDS,
        PAGE_CONSOLE,
        PAGE_COMPATIBILITY,
        PAGE_HEALTH,
        PAGE_DEBUG,
    };

    SelectedPage selected_page = PAGE_RUNTIME;

    /*ImGui::BeginTable("VRTable", 2, ImGuiTableFlags_::ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_::ImGuiTableFlags_BordersOuterV | ImGuiTableFlags_::ImGuiTableFlags_SizingFixedFit);
    ImGui::TableSetupColumn("LeftPane", ImGuiTableColumnFlags_WidthFixed, 150.0f);
    ImGui::TableSetupColumn("RightPane", ImGuiTableColumnFlags_WidthStretch);

    // Draw left pane
    {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); // Set to the first column

        ImGui::BeginGroup();

        auto dcs = [&](const char* label, SelectedPage page_value) -> bool {
            ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.5f, 0.5f));
            utility::ScopeGuard sg3([]() {
                ImGui::PopStyleVar();
            });
            if (ImGui::Selectable(label, selected_page == page_value)) {
                selected_page = page_value;
                return true;
            }
            return false;
        };

        dcs("Runtime", PAGE_RUNTIME);
        dcs("Unreal", PAGE_UNREAL);
        dcs("Input", PAGE_INPUT);
        dcs("Camera", PAGE_CAMERA);
        dcs("Console/CVars", PAGE_CONSOLE);
        dcs("Compatibility", PAGE_COMPATIBILITY);
        dcs("Debug", PAGE_DEBUG);

        ImGui::EndGroup();
    }

    ImGui::TableNextColumn(); // Move to the next column (right)
    ImGui::BeginGroup();*/

    switch (hash) {
    case "Runtime"_fnv:
        selected_page = PAGE_RUNTIME;
        break;
    case "Unreal"_fnv:
        selected_page = PAGE_UNREAL;
        break;
    case "Input"_fnv:
        selected_page = PAGE_INPUT;
        break;
    case "Camera"_fnv:
        selected_page = PAGE_CAMERA;
        break;
    case "Keybinds"_fnv:
        selected_page = PAGE_KEYBINDS;
        break;
    case "Console/CVars"_fnv:
        selected_page = PAGE_CONSOLE;
        break;
    case "Compatibility"_fnv:
        selected_page = PAGE_COMPATIBILITY;
        break;
    case "Debug"_fnv:
        selected_page = PAGE_DEBUG;
        break;
    case "Health / Diagnostics"_fnv:
        selected_page = PAGE_HEALTH;
        break;
    default:
        ImGui::Text("Unknown page selected");
        break;
    }

    if (selected_page == PAGE_RUNTIME) {
        if (m_has_hw_scheduling) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.0f, 0.0f, 1.0f));
            ImGui::TextWrapped("WARNING: Hardware-accelerated GPU scheduling is enabled. This may cause the game to run slower.");
            ImGui::TextWrapped("Go into your Windows Graphics settings and disable \"Hardware-accelerated GPU scheduling\"");
            ImGui::PopStyleColor();
            ImGui::TextWrapped("Note: This is only necessary if you are experiencing performance issues.");
        }

        if (GetModuleHandleW(L"nvngx_dlssg.dll") != nullptr) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.0f, 0.0f, 1.0f));
            ImGui::TextWrapped("WARNING: DLSS Frame Generation has been detected. Make sure it is disabled within in-game settings.");
            ImGui::PopStyleColor();
        }

        ImGui::Text((std::string{"Runtime Information ("} + get_runtime()->name().data() + ")").c_str());

        m_desktop_fix->draw("Desktop Spectator View");

        if (m_desktop_fix->value()) {
            m_desktop_mirror_mode->draw("Desktop Spectator View Mode");
            m_desktop_spectator_eye->draw("Desktop Spectator Eye");
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", "Auto keeps the usual mirror. Left/Right select a verified Native Stereo eye on the desktop only. "
                    "The mirror uses Auto if the requested eye is not ready, or in Synced/AFR and 2D Screen Mode.");
            }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        if (quad_attached()) {
            ImGui::TextWrapped("Quad Views mirrors one eye (Auto: right) with matching focus detail when available. "
                "Full adds the current game UI when verified.");
        }
#endif
        }

        m_2d_screen_mode->draw("2D Screen Mode");

#if defined(UEVR_ENABLE_QUAD_VIEWS)
        if (get_runtime()->is_openxr() && m_openxr->quad_active()) {
            if (const auto layout = m_openxr->quad->journal.layout()) {
                const auto& v = *layout;
                ImGui::Text("Wide L/R:  %u x %u / %u x %u", v[0].w, v[0].h, v[1].w, v[1].h);
                ImGui::Text("Focus L/R: %u x %u / %u x %u", v[2].w, v[2].h, v[3].w, v[3].h);
            } else { ImGui::TextDisabled("Waiting for the four-view layout\n "); }
        } else
#endif
        ImGui::TextWrapped("Render Resolution (per-eye): %d x %d", get_runtime()->get_width(), get_runtime()->get_height());
        ImGui::TextWrapped("Total Render Resolution: %d x %d", get_runtime()->get_width() * 2, get_runtime()->get_height());

        if (get_runtime()->is_openvr()) {
            ImGui::TextWrapped("Resolution can be changed in SteamVR");
        }

        get_runtime()->on_draw_ui();

        m_overlay_component.on_draw_ui();

        ImGui::TreePop();
    }

    if (selected_page == PAGE_UNREAL) {
        bool rendering_method_changed{};
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            const auto* const prepared = get_openxr_runtime();
        const bool changing = prepared && prepared->quad && !prepared->quad->native_controls_available();
#endif
        if (uevr::nascar::is_target()) {
            ImGui::TextWrapped("NASCAR: Native or Synced (Skip Tick) + UI. Ghost Fix uses engine-owned histories in Synced. Native Fix uses validated linked families without image hooks. Reinject after changing HMD resolution while testing Native Fix.");
            int method = is_nascar_code_preserving_mode() ? m_rendering_method->value() : -1;
            const char* methods[]{"Native Stereo", "Synced Sequential (Skip Tick)"};
            if (ImGui::Combo("Rendering Method", &method, methods, 2)) {
                m_rendering_method->request(method);
                m_extreme_compat_mode->value() = false;
                rendering_method_changed = true;
            }
        } else {
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            if (changing) { ImGui::BeginDisabled(); }
#endif
            rendering_method_changed = m_rendering_method->draw("Rendering Method");
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            m_quad_views->draw("Prepare OpenXR Quad Views at startup (pilot)");
            if (changing) { ImGui::EndDisabled(); }
            if (auto* xr = get_openxr_runtime(); xr && xr->quad && get_runtime() == xr) {
                using uevr::quadview::Change;
                auto& q = *xr->quad;
                const auto state = q.change.phase();
                if (q.suspended.load() || state == Change::failed) {
                    ImGui::TextWrapped("Switching stopped. Restart the game in Native. %s", m_quad_status.load());
                } else if (state != Change::idle || q.native_return.ticket()) {
                    if (state == Change::to_quad && !q.verified_pair.ready()) {
                        ImGui::TextWrapped("Checking current Native views and settings before switching.");
                    } else {
                        ImGui::TextWrapped("Switching OpenXR sessions. The headset may go blank briefly.");
                    }
                } else if (q.borrowed.load()) {
                    ImGui::TextWrapped("Live switching unavailable: an external client has requested session handles.");
                } else if (q.active()) {
                    ImGui::Text("Quad: %u submitted, %u withheld, %u reconfirmed",
                        q.submits.load(), q.withheld.load(), q.reconfirmed.load());
                    if (const auto movies = q.movies.load()) {
                        ImGui::Text("Independent movie frames: %u", movies);
                    }
                    if (ImGui::Button("Return to Native")) { q.change.request(false); }
                    ImGui::TextWrapped("%s", m_quad_status.load());
                } else if (const char* reason = quad_blocker()) {
                    ImGui::TextWrapped("Quad unavailable: %s", reason);
                } else if (xr->resolution_scale_reconfigure_pending) {
                    ImGui::TextWrapped("Finish the Resolution Scale change under VR > Runtime before switching.");
                } else {
                    if (q.missed_deadline.load()) {
                        ImGui::TextWrapped("Returned to Native: four-view frames missed the submission deadline. No automatic retry.");
                    }
                    ImGui::TextWrapped("%s", m_quad_status.load());
                    if (q.verified_pair.ready()) {
                        if (ImGui::Button("Switch to Quad Views")) {
                            const auto* adapter = uevr::quadview::verified_engine_adapter();
                            if (adapter) { q.request_quad(adapter->indexed_pairs()); }
                        }
                        if (uevr::quadview::linked_lighting() == uevr::quadview::Lighting::ready) {
                            ImGui::TextWrapped("Linked lighting ready. Each pair can use the game's Lumen settings.");
                        } else if (sdk::get_engine_version().major == 5) {
                            ImGui::TextWrapped("UE5 may disable Lumen lighting and reflections with four views. "
                                "Return to Native if lighting looks wrong.");
                        }
                    }
                }
                if (state == Change::idle && q.settings_ready() && q.temporal_config.enabled() && (q.active() || q.verified_pair.ready())) {
                    ImGui::Text("Quad AA: built-in %s (requires 100%%; restart to change)",
                                q.temporal_config.aa == 2 ? "TAA" : "TSR");
                }
                if (state == Change::idle && (q.active() || q.verified_pair.ready()) &&
                    m_desktop_fix->value() && get_desktop_mirror_mode() == DESKTOP_MIRROR_SCENE_ONLY &&
                    sdk::get_engine_version().major == 4) {
                    ImGui::TextWrapped("Scene Only hides menus drawn on the UI layer. For menus, set "
                                       "VR > Runtime > Desktop Spectator View Mode to Full.");
                }
            } else if (m_quad_views->value()) {
                if (!xr || get_runtime() != xr) {
                    ImGui::TextWrapped("Quad unavailable: requires OpenXR. Current renderer unchanged.");
                } else if (!quad_observing()) {
                    ImGui::TextWrapped("Save a Native profile and restart once to prepare the OpenXR layer.");
                } else {
                    ImGui::TextWrapped("%s", m_quad_status.load());
                }
            }
            if (m_quad_views->value() && sdk::get_engine_version().major == 5 &&
                (sdk::get_engine_version().minor == 2 || sdk::get_engine_version().minor == 7)) {
                if (sdk::get_engine_version().minor == 2) {
                    m_quad_linked_lighting52->draw("Linked lighting (UE5.2 Shipping, restart required)");
                } else {
                    m_quad_linked_lighting->draw("Linked lighting (UE5.7 Shipping, restart required)");
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", "Experimental. Render wide and focus as two stereo pairs to keep Lumen eligible. "
                        "Can lower FPS. Requires a verified renderer. Save and restart to apply.");
                }
                if (sdk::get_engine_version().minor == 2) {
                    m_quad_spot_cache52->draw("Limit spotlight shadow cache resizing (linked Quad only)");
                    m_quad_spot_wanted52.store(m_quad_spot_cache52->value(),std::memory_order_release);
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("%s", "Experimental. Reuse valid cached spotlight shadows across wide and focus views. "
                            "May reduce shadow detail when moving closer. Does not disable shadows.");
                    }
                    if (m_quad_spot_cache52->value()) {
                        ImGui::TextWrapped("%s",uevr::quadview::shadow52::status_text());
                    }
                }
            }
            if (m_quad_views->value() && ImGui::TreeNode("Quad setup: Console/CVars and user_script.txt")) {
                ImGui::TextWrapped("Start in Native. Choose a supported AA mode, turn off upscalers and frame generation, "
                    "then check these live values in gameplay as well as the menu:");
                ImGui::TextUnformatted("r.ScreenPercentage 100\nr.DynamicRes.OperationMode 0");
                ImGui::Text("Check AA: %s",
                    sdk::get_engine_version().major == 4 ? "r.DefaultFeature.AntiAliasing" : "r.AntiAliasingMethod");
                ImGui::TextUnformatted("Built-in TAA only: r.TemporalAA.Upsampling 0");
                ImGui::TextWrapped("Not all layouts support temporal AA. Restart after changing AA.");
                ImGui::TextWrapped("Test in Console/CVars > CVars > Display Console. Sliders freeze values. "
                    "Check for conflicts after a level loads.");
                ImGui::TextWrapped("To repeat tested commands, put user_script.txt beside the game's UEVR config.txt. "
                    "One command per line, space before value. Runs after profile load, not every frame. "
                    "Configure startup-only settings before launching the game.");
                ImGui::TreePop();
            }
#endif
            if (sdk::get_engine_version().major == 6 && requests_synced_draw()) {
                ImGui::TextWrapped(supports_synced_draw() ? "UE6: Synced with verified direct viewport redraw." :
                    "UE6: using alternating eyes. A standalone viewport redraw has not been verified.");
            }
        }
        if (has_unsupported_rendering_method()) {
            ImGui::TextWrapped("Unsupported rendering method ID %d is preserved; select an available method.", requested_rendering_method());
        }
        if (is_using_mono() || requested_rendering_method() == RenderingMethod::MONO || is_mono_transition_pending()) {
            ImGui::TextWrapped("Mono (Experimental): one centered, head-tracked scene for both eyes; no binocular scene depth. DX11/DX12 with OpenXR. Native Fix, Ghost Fix/bootstrap and depth submission are inactive in Mono; saved preferences are retained.");
            ImGui::TextWrapped("Mono: %s", mono_status());
            if (const auto reason = mono_unavailable_reason()) { ImGui::TextWrapped("Unavailable: %s", reason); }
            if (is_mono_transition_pending()) {
                ImGui::TextWrapped("Requested: %s; still rendering: %s. Waiting for retired GPU copies and the next main viewport frame.",
                    uevr::mono::label(requested_rendering_method()), uevr::mono::label(m_rendering_method->value()));
            }
        }
        if (rendering_method_changed && !is_mono_transition_pending() && get_runtime() != nullptr) {
            // Method 4 owns a union projection while active. Rebuild the
            // runtime matrices when users switch into or out of it instead of
            // leaving a stale asymmetric/symmetric pair in flight.
            get_runtime()->should_recalculate_eye_projections = true;
        }
        if (!uevr::nascar::is_target()) {
            m_synced_afr_method->draw("Synced Sequential Method");
        }

        m_world_scale->draw("World Scale");
        m_depth_scale->draw("Depth Scale");

        m_disable_hzbocclusion->draw("Disable HZBOcclusion");
        m_disable_instance_culling->draw("Disable Instance Culling");
        m_disable_hdr_compositing->draw("Disable HDR Composition");
        m_disable_blur_widgets->draw("Disable Blur Widgets");
        m_uncap_framerate->draw("Uncap Framerate");
        m_enable_gui->draw("Enable GUI");
        m_enable_depth->draw("Enable Depth-based Latency Reduction");
        m_load_blueprint_code->draw("Load Blueprint Code");

        const auto draw_status_badge = [](const char* label, const char* status, const ImVec4& color) {
            ImGui::TextUnformatted(label);
            ImGui::SameLine();
            ImGui::TextColored(color, "%s", status);
        };
        const ImVec4 active_color{0.35f, 0.95f, 0.45f, 1.0f};
        const ImVec4 skipped_color{0.70f, 0.70f, 0.70f, 1.0f};
        const ImVec4 blocked_color{1.0f, 0.64f, 0.25f, 1.0f};
        const ImVec4 fallback_color{1.0f, 0.82f, 0.20f, 1.0f};

        if (is_dibr_rendering_method_selected()) {
            const auto dibr_single_view = is_dibr_single_view_requested();
            if (dibr_single_view && sdk::get_engine_version().major == 6) {
                ImGui::TextWrapped("UE6: single-view suppression unavailable. Retaining both engine views; normal DIBR depth checks still apply.");
            }
            ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
            if (ImGui::TreeNode(dibr_single_view ?
                    "Synthetic Stereo (DIBR Single View, Experimental)" :
                    "Synthetic Stereo (DIBR, Experimental)")) {
                ImGui::TextWrapped(
                    "Requirement: disable Native Stereo Fix and Same Stereo Pass before using DIBR. "
                    "DIBR is intentionally isolated and never combines with Native Stereo Fix.");
                m_dibr_disparity_pixels->draw("Disparity (Pixels)");
                m_dibr_reprojection_strength->draw("True Reprojection Strength");
                m_dibr_reversed_depth->draw("Use Reversed-Z Depth");
                m_dibr_ue5_rdg_depth_capture->draw("Enable DSV/RDG Depth Capture (Experimental)");
                if (m_dibr_ue5_rdg_depth_capture->value()) {
                    ImGui::TextWrapped(
                        "DIBR only: copies a verified depth-stencil transition into a private shader-readable depth texture. "
                        "This can unblock UE4/UE5 games where SceneDepthZ is DSV-only or RDG-owned.");
                }

                if (ImGui::TreeNode("DIBR quality tuning")) {
                    m_dibr_depth_edge_stabilization->draw("Enable Depth-Edge Stabilization");
                    if (m_dibr_depth_edge_stabilization->value()) {
                        m_dibr_depth_edge_threshold->draw("Depth-Edge Threshold");
                        m_dibr_depth_edge_stabilization_strength->draw("Depth-Edge Stabilization Strength");
                        ImGui::TextWrapped(
                            "Only affects synthesized right-eye pixels at depth discontinuities. It favors the stable left-eye sample "
                            "when hidden background data is unavailable, reducing foreground smearing at the cost of local parallax.");
                    }

                    m_dibr_spatial_repair->draw("Enable Depth-Aware Spatial Repair (Experimental)");
                    if (m_dibr_spatial_repair->value()) {
                        m_dibr_spatial_repair_debug_mask->draw("Show Spatial Repair Mask");
                        ImGui::TextWrapped(
                            "DIBR only: repairs current-frame low-confidence right-eye pixels from a depth-compatible background "
                            "neighbor. It keeps the normal DIBR sample when no safe repair exists and never uses temporal history. "
                            "The debug overlay is mirrored in both eyes: red = repaired, amber = rejected candidate.");
                    }

                    m_dibr_ui_footprint_reprojection->draw("Use Separate UI Footprint Reprojection");
                    if (m_dibr_ui_footprint_reprojection->value()) {
                        m_dibr_ui_footprint_reprojection_strength->draw("UI Footprint Reprojection Strength");
                        m_dibr_ui_footprint_reprojection_debug_mask->draw("Show UI Footprint Reprojection Mask");
                        ImGui::TextWrapped(
                            "DIBR only: uses the submitted OpenXR UI alpha footprint as a mask so the normal scene can keep "
                            "a stronger true-reprojection solve while AHUD/UI-covered pixels and their visible edge band use a gentler strength. "
                            "The UI layer itself remains separate and untouched.");
                    }

                    if (dibr_single_view) {
                        m_dibr_single_view_ui_edge_guard->draw("Stabilize UI Alpha Edges (Experimental)");
                        if (m_dibr_single_view_ui_edge_guard->value()) {
                            m_dibr_single_view_ui_edge_guard_debug_mask->draw("Show UI Alpha Edge Mask");
                            ImGui::TextWrapped(
                                "Single-view DIBR only: captures the submitted UI alpha into an isolated texture and blends only "
                                "the 2-pixel scene transition band toward the stable left-eye scene. UI pixels, UI alpha, "
                                "normal DIBR, Native, Synced, AFR, and OpenXR alpha behavior are unchanged.");
                        }
                    }

                    if (ImGui::TreeNode("Legacy fallback tuning")) {
                        m_dibr_legacy_depth_curve->draw("Legacy Depth Response Curve");
                        m_dibr_legacy_near_depth_cap->draw("Legacy Near-Depth Cap");
                        ImGui::TextWrapped(
                            "Used only when runtime projection matrices cannot be validated. These controls do not alter the normal true-projection path.");
                        ImGui::TreePop();
                    }

                    ImGui::TreePop();
                }

                if (!m_is_d3d12) {
                    draw_status_badge("DIBR status:", "blocked: D3D12 required", blocked_color);
                } else if (get_runtime() == nullptr || !get_runtime()->is_openxr()) {
                    draw_status_badge("DIBR status:", "blocked: OpenXR required", blocked_color);
                } else if (!is_dibr_preview_engine_supported()) {
                    draw_status_badge("DIBR status:", "blocked: tracing DSV/RDG depth candidates", blocked_color);
                    ImGui::TextWrapped("Trace: %s", m_d3d12.get_dibr_preview_depth_trace_summary().c_str());
                } else if (is_native_stereo_fix_enabled()) {
                    draw_status_badge("DIBR status:", "blocked: disable Native Stereo Fix", blocked_color);
                } else if (m_extreme_compat_mode->value() || m_sceneview_compatibility_mode->value() || m_splitscreen_compatibility_mode->value()) {
                    draw_status_badge("DIBR status:", "blocked: compatibility mode is active", blocked_color);
                } else if (is_using_2d_screen()) {
                    draw_status_badge("DIBR status:", "blocked: disable 2D Screen Mode", blocked_color);
                } else {
                    const auto status = m_d3d12.get_dibr_preview_status();
                    const auto reason = m_d3d12.get_dibr_preview_failure_reason();
                    const ImVec4& status_color =
                        std::string_view{status} == "ready" ? active_color :
                        std::string_view{status} == "blocked" ? blocked_color : fallback_color;
                    draw_status_badge("DIBR status:", status, status_color);
                    if (!reason.empty()) {
                        ImGui::TextWrapped("Detail: %s", reason.c_str());
                    }
                    if (is_dibr_ue5_rdg_depth_capture_enabled()) {
                        ImGui::TextWrapped("Depth capture: %s", m_d3d12.get_dibr_preview_depth_trace_summary().c_str());
                    } else if (reason.find("SceneDepthZ format is not shader-readable") != std::string::npos ||
                        reason.find("SceneDepthZ denies shader-resource views") != std::string::npos) {
                        ImGui::TextWrapped("Hint: try Enable DSV/RDG Depth Capture for DSV-only or RDG-owned depth.");
                    }
                }

                if (dibr_single_view) {
                    if (m_fake_stereo_hook == nullptr) {
                        draw_status_badge("Single-view status:", "blocked: renderer hook unavailable", blocked_color);
                    } else {
                        const auto single_view_status = m_fake_stereo_hook->get_dibr_single_view_status_text();
                        const ImVec4& single_view_color =
                            std::string_view{single_view_status} == "active" ? active_color :
                            std::string_view{single_view_status}.starts_with("blocked") ? blocked_color :
                            std::string_view{single_view_status}.starts_with("fallback") ? fallback_color : skipped_color;
                        draw_status_badge("Single-view status:", single_view_status, single_view_color);
                        ImGui::Text(
                            "Suppressed engine-view frames: %u | fallback frames: %u",
                            m_fake_stereo_hook->get_dibr_single_view_suppressed_frames(),
                            m_fake_stereo_hook->get_dibr_single_view_fallback_frames());
                    }
                }

                if (dibr_single_view) {
                    ImGui::TextWrapped(
                        "Default off and isolated to this rendering method. It first proves the ordinary two-view DIBR "
                        "path, then temporarily renders only the validated left main scene view and synthesizes the right eye. "
                        "Any unsafe frame immediately renders both engine views again.");
                    ImGui::TextWrapped(
                        "The reference view uses a union frustum and OpenXR crops it back to each eye. This preserves world scale "
                        "and gives the synthesized eye valid outer-edge coverage.");
                } else {
                    ImGui::TextWrapped(
                        "Default off and isolated to this rendering method. The verified preview path synthesizes the "
                        "right eye from the left color image plus SceneDepthZ, then uses the normal OpenXR submit path.");
                }
                ImGui::TextWrapped(
                    "True Reprojection Strength defaults to 1.0, which is the physical runtime projection solve. The Disparity slider "
                    "is retained for the guarded legacy fallback and no longer distorts validated runtime geometry.");
                ImGui::TextWrapped(
                    "Some UE4/UE5 games expose SceneDepthZ as a DSV-only or RDG-owned depth producer. This mode only observes "
                    "real DSV allocations until you enable the explicit DSV/RDG capture toggle. When enabled, it copies only a "
                    "verified depth resource during its already shader-readable command-list window and restores the exact game state.");
                ImGui::TreePop();
            }
        }

        m_ghosting_fix->draw("Ghosting Fix");
        if (!m_ghosting_fix->value()) {
            draw_status_badge("Ghosting status:", "skipped: disabled", skipped_color);
        } else if (m_fake_stereo_hook == nullptr) {
            draw_status_badge("Ghosting status:", "skipped: stereo hook unavailable", skipped_color);
        } else {
            const auto* ghost_status = m_fake_stereo_hook->get_ghosting_fix_status_text();
            const ImVec4& ghost_color =
                std::string_view{ghost_status} == "active" ? active_color :
                std::string_view{ghost_status} == "failed closed" ? blocked_color :
                fallback_color;
            draw_status_badge("Ghosting status:", ghost_status, ghost_color);
        }
        if (m_ghosting_fix->value()) {
            ImGui::Indent();
            m_ghosting_fix_bootstrap_view_states->draw("Bootstrap Separate View States");
            ImGui::TextWrapped(
                "Default is remap-only for safety. Enable bootstrap only if Ghosting Fix stays inactive/"
                "learning and the game needs UEVR to force Unreal to create a second scene history.");
            if (uevr::nascar::is_target()) {
                ImGui::TextWrapped("NASCAR: bounded lazy allocation during normal view setup. No PostInitProperties replay, extra rendered views, or protected-image hooks. Native is unchanged.");
            } else if (sdk::get_engine_version().major == 6) {
                ImGui::TextWrapped("UE6: histories are allocated by normal engine view setup for the current world. No PostInitProperties replay or private view-state allocator calls.");
            } else {
                ImGui::TextWrapped(
                    "Risky/legacy path: enable before injection or a scene load when possible; avoid live toggle spam.");
            }
            ImGui::Unindent();
        }

        draw_native_rhi_command_page_checks();

        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Native Stereo Fix")) {
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            if (changing) { ImGui::BeginDisabled(); }
#endif
            m_native_stereo_fix->draw("Enabled");
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            if (changing) { ImGui::EndDisabled(); }
#endif
            if (!m_native_stereo_fix->value()) {
                draw_status_badge("Native Fix status:", "skipped: disabled", skipped_color);
            } else if (m_rendering_method->value() != RenderingMethod::NATIVE_STEREO) {
                draw_status_badge("Native Fix status:", "skipped: Native Stereo rendering required", skipped_color);
            } else if (sdk::get_engine_version().major == 6 && m_fake_stereo_hook &&
                       !m_fake_stereo_hook->ue6_native_fix_supported()) {
                draw_status_badge("Native Fix status:", "blocked: UE6 renderer ownership needs binary validation; ordinary Native is unchanged", blocked_color);
            } else if (m_fake_stereo_hook == nullptr) {
                draw_status_badge("Native Fix status:", "unavailable: stereo hook not installed", blocked_color);
            } else if (is_native_stereo_fix_enabled() || is_nascar_native_stereo_fix_requested()) {
                const auto* status = m_fake_stereo_hook->get_native_stereo_fix_status_text();
                const auto color = m_fake_stereo_hook->is_native_stereo_fix_operational()
                    ? active_color
                    : std::string_view{status}.find("failed closed") != std::string_view::npos
                        ? blocked_color
                        : skipped_color;
                draw_status_badge("Native Fix status:", status, color);
            } else {
                draw_status_badge("Native Fix status:", "skipped: title/runtime guard", blocked_color);
            }

            if (uevr::nascar::is_target()) { ImGui::BeginDisabled(); }
            if (should_force_native_stereo_fix_same_pass()) {
                m_native_stereo_fix_same_pass->value() = true;
                ImGui::BeginDisabled();
                m_native_stereo_fix_same_pass->draw("Use Same Stereo Pass");
                ImGui::EndDisabled();
                ImGui::TextWrapped("Forced for Stalker2 stability while Native Stereo Fix is enabled.");
            } else {
                m_native_stereo_fix_same_pass->draw("Use Same Stereo Pass");
            }
            m_native_stereo_fix_preserve_secondary_pass->draw("Preserve Secondary Pass on UE5.5+");
            if (stalker2_native_fix_requires_same_pass_cached()) {
                m_stalker2_native_pair_experiment->draw("Experimental Stalker 2 Exact Native Pair");
                ImGui::TextWrapped("Default off. UE5.5 DX12 Native Fix. Requires a validated render/RHI transaction. OpenXR uses its owned double-wide pair; OpenVR retains the verified eye textures and their matching pose. Pair reuse is bounded to three frames/100 ms.");
                m_stalker2_sharpen_priority->draw("Experimental Stalker 2 Sharpening Priority");
                ImGui::TextWrapped("Only frozen r.Tonemapper.Sharpen: after three verified mismatches, use its observed game priority without raising it to Console. No other CVar or game is affected. Stops when unfrozen or either experiment/Native Fix is disabled.");
            }
            if (uevr::nascar::is_target()) {
                ImGui::EndDisabled();
                ImGui::TextWrapped("NASCAR keeps the original eye indices/history and temporarily gives the right singleton a primary pass only while creating its renderer. These generic pass options are not used.");
            }
            ImGui::TextWrapped(
                "Recommended for UE5.5 and newer. Keeps the real secondary-eye pass identity for per-eye water, "
                "post-process, and renderer paths while retaining the Native Fix constructor safety guard. "
                "Disable only to restore the legacy same-pass behavior.");
            m_native_stereo_fix_page_checks.draw("Native Fix page checks (Experimental)");
            if (native_stereo_fix_page_checks_requested()) {
                if (!is_native_stereo_fix_enabled()) {
                    ImGui::TextDisabled("Requires Native Stereo with Native Stereo Fix enabled.");
                } else if (!utility::scene_state_validation::ImagePages::for_main_executable(true).query) {
                    ImGui::TextDisabled("Unsupported process or OS. Using standard checks.");
                } else {
                    ImGui::TextWrapped("Checks eligible pages in the game EXE during eye-pair validation. Other addresses use standard checks.");
                }
            }
            m_native_stereo_fix_texture_array_submit->draw("Experimental OpenXR Texture-Array Submit");
            {
                const auto runtime = get_runtime();
                const bool has_array_swapchain = is_native_stereo_array_ready();

                if (!m_native_stereo_fix_texture_array_submit->value()) {
                    draw_status_badge("Texture-array status:", "skipped: disabled", skipped_color);
                } else if (is_native_stereo_fix_same_pass_enabled()) {
                    draw_status_badge("Texture-array status:", "blocked: Use Same Stereo Pass is on", blocked_color);
                } else if (!is_native_stereo_fix_enabled()) {
                    draw_status_badge("Texture-array status:", "blocked: Native Stereo Fix inactive", blocked_color);
                } else if (g_framework == nullptr || !g_framework->is_dx12()) {
                    draw_status_badge("Texture-array status:", "blocked: D3D12 required", blocked_color);
                } else if (runtime == nullptr || !runtime->is_openxr()) {
                    draw_status_badge("Texture-array status:", "blocked: OpenXR required", blocked_color);
                } else if (m_rendering_method->value() != RenderingMethod::NATIVE_STEREO) {
                    draw_status_badge("Texture-array status:", "blocked: Native Stereo required", blocked_color);
                } else if (has_array_swapchain) {
                    draw_status_badge("Texture-array status:", m_d3d12.openxr().native_array_last_copy_ok()
                        ? "active: validated array copy submitted" : "ready: waiting for a validated eye copy", active_color);
                } else {
                    draw_status_badge("Texture-array status:", m_d3d12.openxr().native_array_status(), fallback_color);
                }
            }
            if (is_native_stereo_fix_same_pass_enabled()) {
                ImGui::TextColored(fallback_color, "Inactive while Use Same Stereo Pass is enabled.");
                ImGui::TextWrapped("Turn off Use Same Stereo Pass before testing texture-array submit or async pre-acquire.");
            }
            ImGui::TextWrapped(
                "Default off. D3D12 + OpenXR + Native Stereo Fix only, and requires Use Same Stereo Pass OFF. "
                "Copies each eye into a two-slice OpenXR swapchain and falls back to the existing double-wide path if unavailable. "
                "Can be enabled mid-game; allocation retries are bounded. Toggle off/on to re-arm after the retry limit.");
            m_native_stereo_fix_async_openxr_wait->draw("Experimental Async OpenXR Wait/Pre-Acquire");
            if (!m_native_stereo_fix_async_openxr_wait->value()) {
                draw_status_badge("Async wait status:", "skipped: disabled", skipped_color);
            } else if (m_native_openxr_async_worker.failed()) {
                draw_status_badge("Async wait status:", "fell back: worker failed; reinitialize OpenXR to retry", fallback_color);
            } else if (is_native_stereo_fix_same_pass_enabled()) {
                draw_status_badge("Async wait status:", "blocked: Use Same Stereo Pass is on", blocked_color);
            } else if (!is_native_stereo_fix_texture_array_submit_enabled()) {
                draw_status_badge("Async wait status:", "blocked: texture-array submit inactive", blocked_color);
            } else if (!is_native_stereo_array_ready()) {
                draw_status_badge("Async wait status:", "fell back: array swapchain unavailable", fallback_color);
            } else if (!m_d3d12.openxr().native_array_last_copy_ok()) {
                draw_status_badge("Async wait status:", "waiting: validated array copy required", fallback_color);
            } else if (is_native_openxr_async_wait_active()) {
                draw_status_badge("Async wait status:", "active: opportunistic pre-acquire", active_color);
            } else {
                draw_status_badge("Async wait status:", "fell back: normal OpenXR wait", fallback_color);
            }
            if (is_native_stereo_fix_same_pass_enabled()) {
                ImGui::TextWrapped("Inactive until texture-array submit can run; turn Use Same Stereo Pass off first.");
            }
            ImGui::TextWrapped(
                "Default off and only active with texture-array submit. Moves xrWaitFrame/pre-acquire off the render thread opportunistically; "
                "it never auto-enables per game and falls back to the normal wait path if it cannot queue safely.");
            ImGui::TreePop();
        }

        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Native OpenXR Wait Only")) {
            m_native_openxr_wait_only->draw("Experimental Async Wait Only (Same Pass compatible)");
            const auto scope = native_openxr_wait_only_scope();
            const bool active = scope.enabled() && !m_native_openxr_async_worker.failed() && !m_native_openxr_async_worker.closed() &&
                m_openxr->native_wait_only_handoff.progress() == uevr::openxr_wait::Progress::active;
            draw_status_badge("Wait-only status:", native_openxr_wait_only_status(),
                !m_native_openxr_wait_only->value() ? skipped_color : active ? active_color : fallback_color);
            if (m_native_openxr_wait_only->value() && m_openxr) {
                ImGui::Text("Completed waits: worker %llu / normal consumer %llu",
                    static_cast<unsigned long long>(m_openxr->native_wait_only_handoff.worker_waits()),
                    static_cast<unsigned long long>(m_openxr->native_wait_only_handoff.cooperative_waits()));
            }
            ImGui::TextWrapped(
                "Default off for each game. D3D12 + OpenXR + Native Stereo + Very Late synchronization only. "
                "Keep Texture-Array Submit and Wait/Pre-Acquire OFF. Moves only xrWaitFrame to the owned worker; "
                "does not change Same Pass, shadows, eye copies, or swapchains. May not improve GPU-bound games. "
                "If poses are already queued or the result is needed immediately, normal pacing is retained. "
                "Turning it off cancels future work, not an in-progress runtime wait.");
            ImGui::TreePop();
        }

        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Near Clip Plane")) {
            m_custom_z_near_enabled->draw("Enable");

            if (m_custom_z_near_enabled->value()) {
                m_custom_z_near->draw("Value");

                if (m_custom_z_near->value() <= 0.0f) {
                    m_custom_z_near->value() = 0.01f;
                }
            }

            ImGui::TreePop();
        }
    }

    if (selected_page == PAGE_INPUT) {
        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Controller")) {
            m_joystick_deadzone->draw("VR Joystick Deadzone");
            m_controller_pitch_offset->draw("Controller Pitch Offset");

            m_dpad_shifting->draw("DPad Shifting");
            ImGui::SameLine();
            m_swap_controllers->draw("Left-handed Controller Inputs");
            m_dpad_shifting_method->draw("DPad Shifting Method");
            m_steam_frame_grips_as_bumpers.draw("Steam Frame Grips as Bumpers");
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", "Adds Steam Frame grip clicks to LB/RB without replacing the physical bumpers. "
                    "Follows Left-handed Controller Inputs.");
            }

            ImGui::TreePop();
        }

        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Aim Method")) {
            ImGui::TextWrapped("Some games may not work with this enabled.");
            if (m_aim_method->draw("Type")) {
                m_previous_aim_method = (AimMethod)m_aim_method->value();
            }

            m_aim_speed->draw("Speed");
            m_aim_interp->draw("Smoothing");

            m_aim_modify_player_control_rotation->draw("Modify Player Control Rotation");
            ImGui::SameLine();
            m_aim_use_pawn_control_rotation->draw("Use Pawn Control Rotation");

            m_aim_multiplayer_support->draw("Multiplayer Support");

            ImGui::TreePop();
        }

        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Snap Turn")) {
            m_snapturn->draw("Enabled");
            m_snapturn_angle->draw("Angle");
            m_snapturn_joystick_deadzone->draw("Deadzone");
        
            ImGui::TreePop();
        }

        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Movement Orientation")) {
            m_movement_orientation->draw("Type");

            ImGui::TreePop();
        }

        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Roomscale Movement")) {
            m_roomscale_movement->draw("Enabled");

            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("When enabled, headset movement will affect the movement of the player character.");
            }

            ImGui::SameLine();
            m_roomscale_sweep->draw("Sweep Movement");
            // Draw description of option
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("When enabled, roomscale movement will use a sweep to prevent the player from moving through walls.\nThis also allows physics objects to interact with the player, like doors.");
            }

            ImGui::TreePop();
        }
    }

    if (selected_page == PAGE_CAMERA) {
        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Camera Freeze")) {
            float camera_offset[] = {m_camera_forward_offset->value(), m_camera_right_offset->value(), m_camera_up_offset->value()};
            if (ImGui::SliderFloat3("Camera Offset", camera_offset, -4000.0f, 4000.0f)) {
                m_camera_forward_offset->value() = camera_offset[0];
                m_camera_right_offset->value() = camera_offset[1];
                m_camera_up_offset->value() = camera_offset[2];
            }

            for (auto i = 0; i < m_camera_datas.size(); ++i) {
                auto& data = m_camera_datas[i];

                if (ImGui::Button(std::format("Save Camera {}", i).data())) {
                    save_camera(i);
                }

                ImGui::SameLine();

                if (ImGui::Button(std::format("Load Camera {}", i).data())) {
                    load_camera(i);
                }
            }

            bool pos_freeze = m_camera_freeze.position_frozen || m_camera_freeze.position_wants_freeze;
            if (ImGui::Checkbox("Freeze Position", &pos_freeze)) {
                if (pos_freeze) {
                    m_camera_freeze.position_wants_freeze = true;
                } else {
                    m_camera_freeze.position_frozen = false;
                }
            }

            ImGui::SameLine();
            bool rot_freeze = m_camera_freeze.rotation_frozen || m_camera_freeze.rotation_wants_freeze;
            if (ImGui::Checkbox("Freeze Rotation", &rot_freeze)) {
                if (rot_freeze) {
                    m_camera_freeze.rotation_wants_freeze = true;
                } else {
                    m_camera_freeze.rotation_frozen = false;
                }
            }

            ImGui::TreePop();
        }

        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Game FOV")) {
            m_match_game_fov->draw("Match Game FOV");

            if (is_prospi_executable()) {
                m_prospi_show_stadium_roofs->draw("Always Show Stadium Roof / Background");
                ImGui::TextWrapped(
                    "Default-off, all-stadium ProSpi option. Keeps validated roof/ceiling, structural outfield and game-confirmed background meshes visible across camera cuts, "
                    "including behind-pitcher and fielding views. Independent of Match Game FOV, camera assist and rendering mode. "
                    "Uses validated current-stadium component ownership for bounded discovery, with the global scan as a safe fallback. "
                    "Additional exterior, glass and background pieces are learned only after the game shows them normally. "
                    "If enabled while they are already hidden, briefly use behind the plate or Wide/Live once, then return to the desired camera. "
                    "Learning also includes inactive variants that intentionally stay untouched. "
                    "Protects hidden actors/components, masks, lighting, LODs, inactive display variants and alternate ads; turning off restores the game's latest visibility request. "
                    "Additional stadium geometry can increase GPU cost. Open-air stadiums remain open-air.");
                if (m_prospi_show_stadium_roofs->value()) {
                    ImGui::Text("Stadium guard: %s | Targets: %u | Learning: %u | Overrides: %llu",
                        uevr::prospi::roof::status_name(m_prospi_roof_visibility.status()),
                        m_prospi_roof_visibility.count(), m_prospi_roof_visibility.learning_count(),
                        (unsigned long long)m_prospi_roof_visibility.overrides());
                }
            }

            if (is_prospi_executable() &&
                ImGui::CollapsingHeader("ProSpi Runtime Overrides", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::TextWrapped(
                    "Default-off ProSpi-only controls. These do not alter the existing crowd world-cull hook, "
                    "the HMD camera, projection, or any other game."
                );

                ImGui::SeparatorText("Player Model Visibility");
                ImGui::TextWrapped(
                    "On verified eBaseball/2025 builds, Balanced restores enabled native player bodies whose bounds "
                    "intersect the corrected HMD view, not just the broadcast camera. Field and bench players share "
                    "a fixed 256-state cache with no four-player limit or UObject scan. A short genuine-visible "
                    "history covers camera handoffs when the new HMD view is not ready. PLAYEROFF stays respected. "
                    "Unverified builds retain the original four-player Balanced path."
                );
                m_prospi_balanced_player_preservation->draw("Balanced Player Preservation");
                ImGui::TextWrapped(
                    "Aggressive / Heavy preserves every enabled player rejected by the custom camera test. "
                    "Verified builds use native model-identity checks instead of the eight-state pointer-probe cache. "
                    "Drawing additional off-screen players still costs CPU/GPU time. Heavy takes precedence if both options are checked."
                );
                m_prospi_preserve_enabled_player_models->draw("Aggressive / Heavy Player Preservation");
                const auto player_visibility_status =
                    m_prospi_player_visibility_hook_status.load(std::memory_order_relaxed);
                const auto player_visibility_status_text =
                    player_visibility_status == 1 ? "active" :
                    player_visibility_status == -1 ? "signature missing" :
                    player_visibility_status == -2 ? "ambiguous signature" :
                    player_visibility_status == -3 ? "validation failed" :
                    player_visibility_status == -4 ? "install failed" :
                    "idle";
                const auto player_visibility_mode = static_cast<ProSpiPlayerVisibilityMode>(
                    m_prospi_player_visibility_mode.load(std::memory_order_relaxed));
                const auto player_visibility_mode_text =
                    player_visibility_mode == ProSpiPlayerVisibilityMode::BALANCED ? "balanced" :
                    player_visibility_mode == ProSpiPlayerVisibilityMode::AGGRESSIVE ? "aggressive / heavy" :
                    "off";
                uint32_t tracked_players = 0;
                for (const auto& slot : m_prospi_balanced_player_visibility_slots) {
                    tracked_players +=
                        slot.state_address.load(std::memory_order_relaxed) != 0 ? 1U : 0U;
                }
                const auto native_players = m_prospi_player_native_ready.load(std::memory_order_acquire);
                if (native_players) { tracked_players = m_prospi_player_tracked.load(); }
                ImGui::Text(
                    "Status: %s | Hook: 0x%llx | Mode: %s",
                    player_visibility_status_text,
                    (unsigned long long)m_prospi_player_visibility_hook_address.load(std::memory_order_relaxed),
                    player_visibility_mode_text);
                ImGui::Text(
                    "Observed: %llu | Restored: %llu | Intentional off: %llu | Rejected: %llu",
                    (unsigned long long)m_prospi_player_visibility_call_count.load(std::memory_order_relaxed),
                    (unsigned long long)m_prospi_player_visibility_forced_count.load(std::memory_order_relaxed),
                    (unsigned long long)m_prospi_player_visibility_intentional_off_count.load(std::memory_order_relaxed),
                    (unsigned long long)m_prospi_player_visibility_rejected_count.load(std::memory_order_relaxed));
                ImGui::Text(
                    "Tracked: %u/%u | Seen/promoted: %llu | Evicted: %llu | Expired: %llu",
                    tracked_players,
                    native_players ? 256U : 4U,
                    (unsigned long long)m_prospi_player_visibility_balanced_learned_count.load(std::memory_order_relaxed),
                    (unsigned long long)m_prospi_player_visibility_balanced_evicted_count.load(std::memory_order_relaxed),
                    (unsigned long long)m_prospi_player_visibility_balanced_expired_count.load(std::memory_order_relaxed));
                ImGui::Text("Player path: %s", native_players ? "verified native bodies / HMD bounds" : "legacy signature / recent history");
                ImGui::Text(
                    "Balanced skipped: %llu | Camera resets: %llu | Debounced: %llu",
                    (unsigned long long)m_prospi_player_visibility_balanced_skipped_count.load(std::memory_order_relaxed),
                    (unsigned long long)m_prospi_player_visibility_camera_reset_count.load(std::memory_order_relaxed),
                    (unsigned long long)m_prospi_player_visibility_debounced_reset_count.load(std::memory_order_relaxed));

                ImGui::SeparatorText("30/60 Frame-Pace Unlock");
                ImGui::TextWrapped(
                    "Disables the reflected GameEngine bUseFixedFrameRate flag, runs r.SetFramePace 0, "
                    "disables engine VSync, and maintains t.MaxFPS=500. "
                    "Unique signature-validated guards prevent later ProSpi 30/60 requests and its per-frame "
                    "VSync RHI fence from restoring the cap, and make a positive native GetMaxTickRate result "
                    "return zero (Unreal's uncapped value). "
                    "This removes engine-side pacing only; GPU load and the OpenXR runtime still limit delivered FPS."
                );
                m_prospi_remove_frame_pace->draw("Remove ProSpi 30/60 Frame Pace");

                const auto hook_status = m_prospi_frame_pace_hook_status.load(std::memory_order_relaxed);
                const auto hook_status_text =
                    hook_status == 1 ? "active" :
                    hook_status == -1 ? "signature missing" :
                    hook_status == -2 ? "ambiguous signature" :
                    hook_status == -3 ? "validation failed" :
                    hook_status == -4 ? "install failed" :
                    "idle";
                const auto fence_hook_status =
                    m_prospi_frame_end_vsync_hook_status.load(std::memory_order_relaxed);
                const auto fence_hook_status_text =
                    fence_hook_status == 1 ? "active" :
                    fence_hook_status == -1 ? "signature missing" :
                    fence_hook_status == -2 ? "ambiguous signature" :
                    fence_hook_status == -3 ? "validation failed" :
                    fence_hook_status == -4 ? "install failed" :
                    "idle";
                const auto max_tick_hook_status =
                    m_prospi_max_tick_rate_hook_status.load(std::memory_order_relaxed);
                const auto max_tick_hook_status_text =
                    max_tick_hook_status == 1 ? "active" :
                    max_tick_hook_status == -1 ? "signature missing" :
                    max_tick_hook_status == -2 ? "ambiguous signature" :
                    max_tick_hook_status == -3 ? "validation failed" :
                    max_tick_hook_status == -4 ? "install failed" :
                    "idle";
                const auto command_status = m_prospi_frame_pace_command_status.load(std::memory_order_relaxed);
                const auto command_status_text =
                    command_status == 1 ? "ready" :
                    command_status == -1 ? "missing" :
                    command_status == -2 ? "execute failed" :
                    "idle";
                const auto sync_interval =
                    m_prospi_frame_pace_current_sync_interval.load(std::memory_order_relaxed);
                const auto derived_frame_pace =
                    sync_interval == 0 ? 0 :
                    sync_interval > 0 && (60 % sync_interval) == 0 ? 60 / sync_interval :
                    -1;
                const auto derived_frame_pace_text =
                    derived_frame_pace == 0
                        ? std::string{"unlocked"}
                        : derived_frame_pace > 0
                            ? std::format("{} FPS", derived_frame_pace)
                            : std::string{"unknown"};

                ImGui::Text(
                    "Status: %s | Command: %s | Pace hook: %s at 0x%llx",
                    m_prospi_frame_pace_active.load(std::memory_order_relaxed) ? "active" : "inactive",
                    command_status_text,
                    hook_status_text,
                    (unsigned long long)m_prospi_frame_pace_hook_address.load(std::memory_order_relaxed));
                ImGui::Text(
                    "Frame-end fence hook: %s at 0x%llx | Native VSync: %d",
                    fence_hook_status_text,
                    (unsigned long long)m_prospi_frame_end_vsync_hook_address.load(std::memory_order_relaxed),
                    m_prospi_frame_end_vsync_last_native.load(std::memory_order_relaxed));
                ImGui::Text(
                    "Max-tick hook: %s at 0x%llx | Native result: %.2f",
                    max_tick_hook_status_text,
                    (unsigned long long)m_prospi_max_tick_rate_hook_address.load(std::memory_order_relaxed),
                    m_prospi_max_tick_rate_last_native.load(std::memory_order_relaxed));
                ImGui::Text(
                    "Sync interval: %d | Native pace: %s | VSync: %d | t.MaxFPS: %.2f",
                    sync_interval,
                    derived_frame_pace_text.c_str(),
                    m_prospi_frame_pace_current_vsync.load(std::memory_order_relaxed),
                    m_prospi_frame_pace_current_max_fps.load(std::memory_order_relaxed));
                const auto use_fixed_frame_rate =
                    m_prospi_frame_pace_current_use_fixed_frame_rate.load(std::memory_order_relaxed);
                ImGui::Text(
                    "Engine fixed rate: %s | Configured rate: %.2f | Clears: %llu",
                    use_fixed_frame_rate < 0 ? "unknown" : use_fixed_frame_rate != 0 ? "on" : "off",
                    m_prospi_frame_pace_current_fixed_frame_rate.load(std::memory_order_relaxed),
                    (unsigned long long)m_prospi_fixed_frame_rate_override_count.load(std::memory_order_relaxed));
                ImGui::Text(
                    "Commands: %llu | Native overrides: %llu | Fence bypasses: %llu/%llu",
                    (unsigned long long)m_prospi_frame_pace_command_count.load(std::memory_order_relaxed),
                    (unsigned long long)m_prospi_frame_pace_native_override_count.load(std::memory_order_relaxed),
                    (unsigned long long)m_prospi_frame_end_vsync_bypass_count.load(std::memory_order_relaxed),
                    (unsigned long long)m_prospi_frame_end_vsync_observed_count.load(std::memory_order_relaxed));
                ImGui::Text(
                    "Reassertions: %llu | Last native frame-pace request: %lld",
                    (unsigned long long)m_prospi_frame_pace_reassert_count.load(std::memory_order_relaxed),
                    (long long)m_prospi_frame_pace_last_native_request.load(std::memory_order_relaxed));
                ImGui::Text(
                    "Max-tick overrides: %llu/%llu",
                    (unsigned long long)m_prospi_max_tick_rate_override_count.load(std::memory_order_relaxed),
                    (unsigned long long)m_prospi_max_tick_rate_observed_count.load(std::memory_order_relaxed));
            }

            if (m_match_game_fov->value()) {
                if (ImGui::CollapsingHeader("General", ImGuiTreeNodeFlags_DefaultOpen)) {
                    m_match_game_fov_dolly->draw("Use Dolly Instead of FOV");
                    m_match_game_fov_multiplier->draw("FOV Multiplier");
                    m_match_game_fov_min_enabled->draw("Clamp Minimum FOV");
                    if (m_match_game_fov_min_enabled->value()) {
                        m_match_game_fov_min->draw("Minimum FOV");
                    }
                    m_match_game_fov_read_only_camera->draw("Read Game Camera Only (No FOV Writes)");

                    if (m_match_game_fov_dolly->value()) {
                        m_match_game_fov_dolly_distance->draw_drag("Dolly Focus Distance", 10.0f, "%.0f");
                        ImGui::Text("Dolly Offset: %.2f", get_game_fov_dolly_offset());
                    }
                }

                if (ImGui::CollapsingHeader("Camera Cut Stabilizer")) {
                    m_match_game_fov_camera_cut_stabilizer->draw("Enable Camera Cut Stabilizer");
                    if (m_match_game_fov_camera_cut_stabilizer->value()) {
                        m_match_game_fov_camera_cut_stabilizer_duration_ms->draw("Stabilizer Duration (ms)");
                        m_match_game_fov_camera_cut_stabilizer_fov_delta->draw("Cut FOV Delta Threshold");
                        m_match_game_fov_camera_cut_stabilizer_rotation_delta->draw("Cut Rotation Delta Threshold");
                        m_match_game_fov_camera_cut_stabilizer_location_delta->draw("Cut Location Delta Threshold");
                    }
                }

                if (m_match_game_fov_dolly->value() &&
                    ImGui::CollapsingHeader("Generic Camera Presets")) {
                    m_match_game_fov_generic_camera_presets->draw("Enable Generic Camera Presets");
                    if (m_match_game_fov_generic_camera_presets->value()) {
                        m_match_game_fov_generic_camera_presets_auto_apply->draw("Auto Apply Saved Camera Presets");

                        if (ImGui::Button("Save Current Generic Camera Preset")) {
                            save_current_generic_camera_preset();
                        }

                        ImGui::SameLine();

                        if (ImGui::Button("Clear Current Generic Camera Preset")) {
                            clear_current_generic_camera_preset();
                        }
                    }
                }

                if (is_prospi_executable() && ImGui::CollapsingHeader("ProSpi Match Day")) {
                    draw_prospi_matchday();
                }
                if (is_prospi_executable() && m_match_game_fov_dolly->value() &&
                    ImGui::CollapsingHeader("ProSpi Actual FOV Clamp", ImGuiTreeNodeFlags_DefaultOpen)) {
                    m_match_game_fov_prospi_actual_clamp->draw("Clamp Actual Game FOV (ProSpi)");
                    if (m_match_game_fov_prospi_actual_clamp->value()) {
                        m_match_game_fov_prospi_actual_min->draw("Default ProSpi Actual Minimum FOV");
                        m_match_game_fov_prospi_center_field_actual_min->draw("Center Field Minimum FOV");
                        m_match_game_fov_prospi_upper_deck_actual_min->draw("Upper Deck Minimum FOV");
                        m_match_game_fov_prospi_plate_high_actual_min->draw("High Plate Minimum FOV");
                        m_match_game_fov_prospi_deep_outfield_actual_min->draw("Deep Outfield Minimum FOV");
                    }
                }

                if (is_prospi_executable() &&
                    ImGui::CollapsingHeader("ProSpi Telephoto Performance", ImGuiTreeNodeFlags_DefaultOpen)) {
                    m_prospi_tick_timing->draw("Log engine tick timing (Diagnostic)");
                    if (is_ebaseball_pro_spirit_variant()) {
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                        const bool lock_grid = get_runtime()->is_openxr() && m_openxr->quad_active();
                        if (lock_grid) { ImGui::BeginDisabled(); }
#endif
                        m_prospi_per_view_crowd->draw("Per-view crowd (Experimental)");
                        if (m_prospi_per_view_crowd->value()) {
                            ImGui::TextWrapped("eBaseball 2.4.0, D3D12 Native. Submit crowd meshes to each visible view, including verified Quad views. Leaves Native Fix and Synced unchanged.");
                            const auto seen = crowd_proxy.observed.load(std::memory_order_relaxed);
                            ImGui::Text("Crowd submitted to both Native views this run: %s", (seen & (1u << 3)) ? "yes" : "not yet");
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                            if (m_quad_views->value()) {
                                ImGui::Text("Crowd submitted to all four views this run: %s", (seen & (1u << 15)) ? "yes" : "not yet");
                                m_prospi_quad_alignment->draw("Quad: Align strike zone, pitch cursor and crowd (Experimental)");
                                ImGui::TextWrapped("Uses equal pixel density for all four views. Removes the focus resolution advantage and may cost GPU time. Only for the verified eBaseball Quad viewport.");
                            }
#endif
                        }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                        if (lock_grid) {
                            ImGui::EndDisabled();
                            ImGui::TextDisabled("Return to Native to change crowd or Quad alignment.");
                        }
#endif
                        using ShadowStatus = uevr::prospi::slow_shots::Status;
                        m_prospi_slow_shot_shadows->draw("Slow Shot Shadow Relief (Experimental)");
                        const auto status = m_prospi_shadow_status.load(std::memory_order_relaxed);
                        if (m_prospi_slow_shot_shadows->value()) {
                            ImGui::TextWrapped("Mode 3 Native: after sustained slow frames on verified high backstop, upper-deck or outfield shots, lower per-object shadow resolution so small distant shadows fade sooner. Near shadows can soften. Restores on exit.");
                            if (status == ShadowStatus::active) { ImGui::TextUnformatted("Shadow relief active"); }
                            if (status == ShadowStatus::declined) { ImGui::TextUnformatted("Unavailable or non-default shadow setting; skipped"); }
                        }
                        if (status == ShadowStatus::restore_pending) { ImGui::TextUnformatted("Shadow restore pending"); }
                    }
                    m_match_game_fov_prospi_telephoto_perf_override->draw("Enable Telephoto Performance Profile");
                    if (m_match_game_fov_prospi_telephoto_perf_override->value()) {
                        m_match_game_fov_prospi_runtime_lod_cvar_switching->draw("Allow Runtime LOD CVar Switching (May Hitch)");
                        ImGui::TextWrapped(
                            "Default-off safety gate. Runtime LOD changes can trigger streaming/render-state work at camera cuts. "
                            "Leave this disabled for stable gameplay; the profile will not mutate game cvars."
                        );
                        if (m_match_game_fov_prospi_runtime_lod_cvar_switching->value()) {
                            m_match_game_fov_prospi_telephoto_perf_trigger_fov->draw("Telephoto Trigger FOV");
                            m_match_game_fov_prospi_telephoto_perf_view_distance_scale->draw("Telephoto View Distance Scale");
                            m_match_game_fov_prospi_telephoto_perf_static_mesh_lod_distance_scale->draw("Telephoto Static Mesh LOD Distance Scale");
                            m_match_game_fov_prospi_telephoto_perf_skeletal_mesh_lod_bias->draw("Telephoto Skeletal Mesh LOD Bias");
                        }
                    }

                    ImGui::SeparatorText("Crowd Visibility Guard");
                    ImGui::TextWrapped(
                        "ProSpi-only test guard for telephoto cameras where the crowd/stands disappear when the game camera narrows its FOV. "
                        "It temporarily disables FOV-driven HLOD scaling and relaxes mesh LOD cvars, then restores previous values."
                    );
                    m_match_game_fov_prospi_crowd_visibility_guard->draw("Enable Crowd Visibility Guard");
                    if (m_match_game_fov_prospi_crowd_visibility_guard->value()) {
                        m_match_game_fov_prospi_crowd_visibility_trigger_fov->draw("Crowd Guard Trigger FOV");
                        m_match_game_fov_prospi_crowd_visibility_hold_seconds->draw("Crowd Guard Hold Seconds");
                        m_match_game_fov_prospi_crowd_visibility_view_distance_scale->draw("Crowd Guard View Distance Scale");
                        m_match_game_fov_prospi_crowd_visibility_static_mesh_lod_distance_scale->draw("Crowd Guard Static Mesh LOD Distance Scale");
                        m_match_game_fov_prospi_crowd_visibility_skeletal_mesh_lod_bias->draw("Crowd Guard Skeletal Mesh LOD Bias");
                        m_match_game_fov_prospi_crowd_visibility_skeletal_radius_scale->draw("Crowd Guard Skeletal Radius Scale");
                    }

                    ImGui::SeparatorText("Crowd Culling Triage");
                    ImGui::TextWrapped(
                        "Opt-in ProSpi 4.27.2 diagnostic: applies one crowd/camera culling family at a time during telephoto/baseline cuts, "
                        "logs set/missing cvars, then restores the previous values. Leave off for normal play."
                    );
                    m_match_game_fov_prospi_crowd_culling_triage->draw("Enable Crowd Culling Triage");
                    if (m_match_game_fov_prospi_crowd_culling_triage->value()) {
                        m_match_game_fov_prospi_crowd_culling_triage_mode->draw("Crowd Triage Mode");
                        m_match_game_fov_prospi_crowd_culling_triage_auto_cycle->draw("Auto Cycle Triage Modes");

                        if (m_match_game_fov_prospi_crowd_culling_triage_auto_cycle->value()) {
                            m_match_game_fov_prospi_crowd_culling_triage_cycle_seconds->draw("Auto Cycle Seconds");
                        }

                        m_match_game_fov_prospi_crowd_culling_triage_trigger_fov->draw("Crowd Triage Trigger FOV");
                        m_match_game_fov_prospi_crowd_culling_triage_hold_seconds->draw("Crowd Triage Hold Seconds");
                        ImGui::TextWrapped(
                            "Start with Occlusion Queries, then HZB, then Precomputed Visibility. Combined is broad and should be used only as a short test."
                        );
                    }

                    ImGui::SeparatorText("Spectator Module / LineMesh Triage");
                    ImGui::TextWrapped(
                        "ProSpi-only object triage for the custom UGfxSpectatorControllerUE -> ULineMeshIntersection spectator path. "
                        "Known failed probes are parked under the legacy section so normal camera tuning stays clean."
                    );
                    m_match_game_fov_prospi_spectator_mesh_triage->draw("Enable Spectator Module Triage");
                    if (m_match_game_fov_prospi_spectator_mesh_triage->value()) {
                        m_match_game_fov_prospi_spectator_mesh_triage_auto_refresh->draw("Auto Refresh Spectator Resolver");
                        if (ImGui::Button("Refresh Spectator Resolver Now")) {
                            m_prospi_spectator_mesh_refresh_requested.store(true, std::memory_order_relaxed);
                        }

                        const auto controller_addr = m_prospi_spectator_controller_address.load(std::memory_order_relaxed);
                        const auto mesh_addr = m_prospi_spectator_mesh_address.load(std::memory_order_relaxed);
                        const auto line_addr = m_prospi_spectator_line_mesh_address.load(std::memory_order_relaxed);
                        const auto line_active = m_prospi_spectator_line_mesh_active_value.load(std::memory_order_relaxed);
                        ImGui::Text("Controller: 0x%llx", (unsigned long long)controller_addr);
                        ImGui::Text("MeshComponent: 0x%llx", (unsigned long long)mesh_addr);
                        ImGui::Text("LineMeshIntersection: 0x%llx active=%d", (unsigned long long)line_addr, line_active);
                        ImGui::Text(
                            "Assets=%d Materials=%d SpectatorMesh=%d MotionArray=%d Scans=%d",
                            m_prospi_spectator_mesh_assets_count.load(std::memory_order_relaxed),
                            m_prospi_spectator_mesh_materials_count.load(std::memory_order_relaxed),
                            m_prospi_spectator_mesh_spectator_mesh_present.load(std::memory_order_relaxed),
                            m_prospi_spectator_mesh_motion_count.load(std::memory_order_relaxed),
                            m_prospi_spectator_mesh_scan_count.load(std::memory_order_relaxed));

                        ImGui::Text(
                            "LineMesh writes: %d missing=%d",
                            m_prospi_spectator_line_mesh_write_count.load(std::memory_order_relaxed),
                            m_prospi_spectator_line_mesh_missing_count.load(std::memory_order_relaxed));

                        if (ImGui::TreeNode("Legacy failed probes")) {
                            m_match_game_fov_prospi_spectator_line_mesh_freeze->draw("Freeze Spectator LineMeshIntersection Pass");
                            ImGui::TextWrapped(
                                "Old test: flips the native ULineMeshIntersection render/update gate at +0x2D0 to 0. Previous testing did not help the crowd.");

                            ImGui::Text(
                                "Material param calls: %d/%d",
                                m_prospi_spectator_material_param_write_count.load(std::memory_order_relaxed),
                                m_prospi_spectator_material_param_attempt_count.load(std::memory_order_relaxed));
                            m_match_game_fov_prospi_spectator_material_override->draw("Force Spectator Material Alpha/LOD Params");
                            if (m_match_game_fov_prospi_spectator_material_override->value()) {
                                m_match_game_fov_prospi_spectator_material_alpha->draw("Spectator Alpha/Opacity Value");
                                m_match_game_fov_prospi_spectator_material_fade->draw("Spectator Fade Value");
                                m_match_game_fov_prospi_spectator_material_lod->draw("Spectator LOD Value");
                            }
                            ImGui::TextWrapped(
                                "Old test: calls SetScalarParameterValue only on the transient GfxSpectatorControllerUE MaterialInstanceDynamic array. Last test showed calls but no visual change.");
                            ImGui::TreePop();
                        }
                    }

                    ImGui::SeparatorText("Spectator GPU World Cull");
                    ImGui::TextWrapped(
                        "ProSpi-family override for the exact FWorldCullCS uniform buffer consumed by "
                        "/Spectator/worldcull.usf. This widens the custom spectator compute-cull input "
                        "without changing the HMD projection, rendered view, or camera aspect ratio."
                    );
                    ImGui::Text("Detected game: %s", get_prospi_game_variant_name());
                    m_match_game_fov_prospi_spectator_world_cull_override->draw("Override Spectator GPU World Cull");
                    if (m_match_game_fov_prospi_spectator_world_cull_override->value()) {
                        m_match_game_fov_prospi_spectator_world_cull_horizontal_scale->draw_drag(
                            "Horizontal Cull Width Scale", 0.001f, "%.4f", ImGuiSliderFlags_Logarithmic);
                        m_match_game_fov_prospi_spectator_world_cull_vertical_scale->draw_drag(
                            "Vertical Cull Height Scale", 0.001f, "%.4f", ImGuiSliderFlags_Logarithmic);
                        m_match_game_fov_prospi_spectator_world_cull_horizontal_cap_enabled->draw(
                            "Cap Extreme Horizontal Cull Values");
                        if (m_match_game_fov_prospi_spectator_world_cull_horizontal_cap_enabled->value()) {
                            m_match_game_fov_prospi_spectator_world_cull_horizontal_cap->draw_drag(
                                "Maximum Horizontal Cull Cotangent", 0.01f, "%.3f", ImGuiSliderFlags_Logarithmic);
                        }
                        m_match_game_fov_prospi_spectator_world_cull_vertical_cap_enabled->draw(
                            "Cap Extreme Vertical Cull Values");
                        if (m_match_game_fov_prospi_spectator_world_cull_vertical_cap_enabled->value()) {
                            m_match_game_fov_prospi_spectator_world_cull_vertical_cap->draw_drag(
                                "Maximum Vertical Cull Cotangent", 0.01f, "%.3f", ImGuiSliderFlags_Logarithmic);
                        }
                        m_match_game_fov_prospi_spectator_world_cull_expand_depth->draw("Expand Spectator Cull Depth");

                        ImGui::SeparatorText("Spectator GPU LOD Quality");
                        ImGui::TextWrapped(
                            "Experimental compensation for the custom spectator compute shader's native LOD selection. "
                            "It changes only lod_slope and lod_bias in the validated world-cull uniform; the LOD count and "
                            "the working visibility values remain untouched.");
                        m_match_game_fov_prospi_spectator_world_cull_lod_override->draw(
                            "Override Spectator GPU LOD Selection");
                        if (m_match_game_fov_prospi_spectator_world_cull_lod_override->value()) {
                            m_match_game_fov_prospi_spectator_world_cull_lod_slope_scale->draw_drag(
                                "Native LOD Slope Scale", 0.01f, "%.4f", ImGuiSliderFlags_Logarithmic);
                            m_match_game_fov_prospi_spectator_world_cull_lod_bias_offset->draw_drag(
                                "Native LOD Bias Offset", 0.05f, "%.2f");

                            if (ImGui::Button("Bias -1")) {
                                m_match_game_fov_prospi_spectator_world_cull_lod_slope_scale->value() = 1.0f;
                                m_match_game_fov_prospi_spectator_world_cull_lod_bias_offset->value() = -1.0f;
                            }
                            ImGui::SameLine();
                            if (ImGui::Button("Bias -2")) {
                                m_match_game_fov_prospi_spectator_world_cull_lod_slope_scale->value() = 1.0f;
                                m_match_game_fov_prospi_spectator_world_cull_lod_bias_offset->value() = -2.0f;
                            }
                            ImGui::SameLine();
                            if (ImGui::Button("Slope 0.5")) {
                                m_match_game_fov_prospi_spectator_world_cull_lod_slope_scale->value() = 0.5f;
                                m_match_game_fov_prospi_spectator_world_cull_lod_bias_offset->value() = 0.0f;
                            }
                            ImGui::SameLine();
                            if (ImGui::Button("Slope 0.25")) {
                                m_match_game_fov_prospi_spectator_world_cull_lod_slope_scale->value() = 0.25f;
                                m_match_game_fov_prospi_spectator_world_cull_lod_bias_offset->value() = 0.0f;
                            }
                            ImGui::TextWrapped(
                                "Test one preset at a time. Start with Bias -1, then Bias -2. If neither improves quality, "
                                "reset the bias to 0 and try Slope 0.5, then Slope 0.25.");
                        }

                        const auto hooked = m_prospi_spectator_world_cull_hooked.load(std::memory_order_relaxed);
                        const auto layout_validated =
                            m_prospi_spectator_world_cull_layout_validated.load(std::memory_order_relaxed);
                        const auto hook_address = m_prospi_spectator_world_cull_hook_address.load(std::memory_order_relaxed);
                        const auto calls = m_prospi_spectator_world_cull_call_count.load(std::memory_order_relaxed);
                        const auto rejected = m_prospi_spectator_world_cull_rejected_count.load(std::memory_order_relaxed);
                        ImGui::Text(
                            "Hook: %s at 0x%llx | Layout: %s | Calls: %llu | Rejected: %llu | Instances: %d | Views: %d",
                            hooked ? "active" : "pending",
                            (unsigned long long)hook_address,
                            layout_validated ? "validated" : "pending",
                            (unsigned long long)calls,
                            (unsigned long long)rejected,
                            m_prospi_spectator_world_cull_last_num_instances.load(std::memory_order_relaxed),
                            m_prospi_spectator_world_cull_last_num_views.load(std::memory_order_relaxed));
                        ImGui::Text(
                            "Cull cotangent H %.5f -> %.5f | V %.5f -> %.5f",
                            m_prospi_spectator_world_cull_last_horizontal_before.load(std::memory_order_relaxed),
                            m_prospi_spectator_world_cull_last_horizontal_after.load(std::memory_order_relaxed),
                            m_prospi_spectator_world_cull_last_vertical_before.load(std::memory_order_relaxed),
                            m_prospi_spectator_world_cull_last_vertical_after.load(std::memory_order_relaxed));
                        ImGui::Text(
                            "Spectator LODs: %d | Slope %.6f -> %.6f | Bias %.6f -> %.6f",
                            m_prospi_spectator_world_cull_last_num_lods.load(std::memory_order_relaxed),
                            m_prospi_spectator_world_cull_last_lod_slope_before.load(std::memory_order_relaxed),
                            m_prospi_spectator_world_cull_last_lod_slope_after.load(std::memory_order_relaxed),
                            m_prospi_spectator_world_cull_last_lod_bias_before.load(std::memory_order_relaxed),
                            m_prospi_spectator_world_cull_last_lod_bias_after.load(std::memory_order_relaxed));
                        ImGui::TextWrapped(
                            "Recommended test: horizontal and vertical scale 0.125, both caps enabled at 0.5, "
                            "and depth expansion off. The caps catch extreme telephoto cuts without making already-wide cuts unnecessarily broader."
                        );
                    }

                    ImGui::SeparatorText("Camera Safety Guard");
                    ImGui::TextWrapped(
                        "ProSpi-only coordinate guard for cameras that dolly below the field, dugouts, or crowd/stands. "
                        "It does not change cvars; it only caps the active dolly and adds a temporary up offset while the rule is active."
                    );
                    m_match_game_fov_prospi_camera_safety_guard->draw("Enable Camera Safety Guard");
                    if (m_match_game_fov_prospi_camera_safety_guard->value()) {
                        m_match_game_fov_prospi_camera_safety_field_rule->draw("Field Floor Rule");
                        if (m_match_game_fov_prospi_camera_safety_field_rule->value()) {
                            m_match_game_fov_prospi_camera_safety_field_min_z->draw("Field Floor Min Z");
                        }
                        m_match_game_fov_prospi_camera_safety_baseline_rule->draw("Baseline/Dugout Rule");
                        if (m_match_game_fov_prospi_camera_safety_baseline_rule->value()) {
                            m_match_game_fov_prospi_camera_safety_baseline_min_z->draw("Baseline/Dugout Min Z");
                        }
                        m_match_game_fov_prospi_camera_safety_stand_rule->draw("Stand/Crowd Rule");
                        if (m_match_game_fov_prospi_camera_safety_stand_rule->value()) {
                            m_match_game_fov_prospi_camera_safety_stand_min_z->draw("Stand/Crowd Min Z");
                        }
                        m_match_game_fov_prospi_camera_safety_outfield_rule->draw("Outfield Low Rule");
                        if (m_match_game_fov_prospi_camera_safety_outfield_rule->value()) {
                            m_match_game_fov_prospi_camera_safety_outfield_min_z->draw("Outfield Low Min Z");
                        }
                        m_match_game_fov_prospi_camera_safety_max_up_offset->draw("Max Safety Up Offset");
                        m_match_game_fov_prospi_camera_safety_dolly_cap_strength->draw("Dolly Cap Strength");

                        if (ImGui::TreeNode("Coordinate Rule Tuning")) {
                            m_match_game_fov_prospi_camera_safety_baseline_x_min->draw("Baseline Min Abs X");
                            m_match_game_fov_prospi_camera_safety_baseline_y_min->draw("Baseline Min Y");
                            m_match_game_fov_prospi_camera_safety_baseline_y_max->draw("Baseline Max Y");
                            m_match_game_fov_prospi_camera_safety_stand_x_min->draw("Stand Min Abs X");
                            m_match_game_fov_prospi_camera_safety_stand_y_min->draw("Stand Min Y");
                            m_match_game_fov_prospi_camera_safety_stand_y_max->draw("Stand Max Y");
                            m_match_game_fov_prospi_camera_safety_telephoto_trigger_fov->draw("Stand Telephoto Trigger FOV");
                            m_match_game_fov_prospi_camera_safety_outfield_y_max->draw("Outfield Max Y");
                            ImGui::TreePop();
                        }
                    }

                    ImGui::SeparatorText("Auto Camera Sequencer");
                    ImGui::SeparatorText("Camera Trace (Record Only)");
                    m_prospi_camera_trace_detail->draw("Recording Detail (Next Session)");
                    m_prospi_camera_trace_enabled->value() = m_prospi_camera_trace_requested.load();
                    if (m_prospi_camera_trace_enabled->draw("Record ProSpi Camera Cuts")) {
                        m_prospi_camera_trace_requested.store(m_prospi_camera_trace_enabled->value(), std::memory_order_release);
                    }
                    const auto trace_counters = m_prospi_camera_trace.counters();
                    if (m_prospi_camera_trace.active()) {
                        ImGui::TextUnformatted(m_prospi_camera_trace.detail() == uevr::prospi::trace::Detail::light ?
                            "Light: one camera sample/sec + cut edges and marks" : "Detailed: high-rate context and bursts");
                    }
                    ImGui::Text("%s: %llu events, %llu dropped, %llu suspect samples, %.1f MB",
                        uevr::prospi::trace::status_name(trace_counters.status),
                        (unsigned long long)trace_counters.written, (unsigned long long)trace_counters.dropped,
                        (unsigned long long)trace_counters.suspects, (double)trace_counters.bytes / (1024 * 1024));
                    ImGui::TextWrapped("Light is the default: one full camera sample/sec with linked eye data, plus detected cut jumps (bounded to 4/sec) and immediate good/bad marks. Trace-only probes are sampled too. Detailed keeps high-rate context for difficult cases. No camera corrections are learned or applied.");
                    ImGui::TextWrapped("Validated native camera layouts also record the game's authored look-at point and focus distance, plus headset/eye offset provenance. Unsupported, stale or mismatched samples remain unavailable. A look-at point is not verified player/ball identity.");
                    ImGui::TextWrapped("Ball-follow is only for game-authored ball-follow shots. Ball position and stadium collision are currently unverified; the trace never treats a guessed target as the ball or a configured floor as measured geometry.");
                    if (ImGui::Button("Mark Bad Cut")) { m_prospi_camera_trace_markers.fetch_or(1); }
                    ImGui::SameLine();
                    if (ImGui::Button("Mark Good Cut")) { m_prospi_camera_trace_markers.fetch_or(2); }
                    if (m_prospi_camera_trace_bad_key->draw("Bad Cut Key (Ctrl+Alt)")) {
                        m_prospi_camera_trace_keys[0].store(m_prospi_camera_trace_bad_key->value());
                    }
                    if (m_prospi_camera_trace_good_key->draw("Good Cut Key (Ctrl+Alt)")) {
                        m_prospi_camera_trace_keys[1].store(m_prospi_camera_trace_good_key->value());
                    }
                    if (m_prospi_camera_trace_toggle_key->draw("Trace Toggle Key (Ctrl+Alt)")) {
                        m_prospi_camera_trace_keys[2].store(m_prospi_camera_trace_toggle_key->value());
                    }
                    ImGui::TextWrapped("Default shortcuts: Ctrl+Alt+F6 bad, F7 good, F9 start/stop. Output: profile/camera_traces/session-*. Keep one stadium per session initially. Storage limit 512 MB; I/O errors stop only the trace.");
                    ImGui::TextWrapped(
                        "ProSpi-only dolly cap sequencer for fast camera cuts. It uses field coordinates, FOV, and the current camera zone "
                        "to pre-limit unsafe dolly values before the safety guard has to hard-clamp them."
                    );
                    m_match_game_fov_prospi_auto_camera_sequencer->draw("Enable Auto Camera Sequencer");
                    if (m_match_game_fov_prospi_auto_camera_sequencer->value()) {
                        m_match_game_fov_prospi_cinematic_camera_assist->draw("Enable Broad Cinematic Camera Assist (Legacy)");
                        ImGui::TextWrapped(
                            "Default Assist uses heuristic ball-follow shots and explicit saved calibrations; no verified ball target is available. "
                            "Enable this legacy option only if you want coordinate rules to alter replay, aerial, dugout, crowd, and unknown cinematic cameras."
                        );
                        m_match_game_fov_prospi_auto_camera_sequencer_mode->draw("Sequencer Mode");
                        m_match_game_fov_prospi_auto_camera_sequencer_trigger_fov->draw("Sequencer Telephoto Trigger FOV");
                        m_match_game_fov_prospi_auto_camera_sequencer_low_camera_max_z->draw("Low Camera Max Z");
                        m_match_game_fov_prospi_auto_camera_sequencer_field_cap->draw("Field Floor Dolly Cap");
                        m_match_game_fov_prospi_auto_camera_sequencer_baseline_cap->draw("Baseline/Dugout Dolly Cap");
                        m_match_game_fov_prospi_auto_camera_sequencer_stand_cap->draw("Stand/Crowd Dolly Cap");
                        m_match_game_fov_prospi_auto_camera_sequencer_outfield_cap->draw("Outfield Low Dolly Cap");
                        m_match_game_fov_prospi_auto_camera_sequencer_smoothing->draw("Sequencer Return Smoothing");
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("Time-based dolly return, matched to the previous 30 FPS response. Cuts and long gaps reset it; FOV and head tracking are not smoothed.");
                        }
                        if (m_match_game_fov_prospi_auto_camera_sequencer_mode->value() == PROSPI_AUTO_CAMERA_SEQUENCER_LEARNED_ASSIST ||
                            m_match_game_fov_prospi_auto_camera_sequencer_mode->value() == PROSPI_AUTO_CAMERA_SEQUENCER_CALIBRATED_FRAMING) {
                            ImGui::SeparatorText("Learned Match Tuning");
                            m_match_game_fov_prospi_auto_camera_sequencer_match_location_radius->draw("Location Match Radius");
                            m_match_game_fov_prospi_auto_camera_sequencer_match_yaw_radius->draw("Yaw Match Radius");
                            m_match_game_fov_prospi_auto_camera_sequencer_match_pitch_radius->draw("Pitch Match Radius");
                            m_match_game_fov_prospi_auto_camera_sequencer_match_fov_radius->draw("FOV Match Radius");
                            m_match_game_fov_prospi_auto_camera_sequencer_match_min_confidence->draw("Minimum Learned Confidence");
                        }
                        ImGui::TextWrapped(
                            "Observe only classifies/logs. Assist applies coordinate rules. Learned Assist blends saved/tuned ProSpi cameras by location, rotation, FOV, and falls back to Assist rules."
                        );
                        if (m_match_game_fov_prospi_auto_camera_sequencer_mode->value() == PROSPI_AUTO_CAMERA_SEQUENCER_CALIBRATED_FRAMING) {
                            ImGui::TextWrapped("Experimental: consistent calibrations improve central behind-pitcher framing. Validated low baseline rigs also retain nearby short focus, bounded focus continuity and signed height safety. Requires Camera Safety Guard, the relevant Field/Outfield Rule and legacy broad cinematic assist off. Unsupported rigs keep Learned Assist. Keeps game aim, FOV controls and exact focus overrides; no stadium collision or automatic ball tracking.");
                            ImGui::TextWrapped("Framing: %s", uevr::prospi::framing::status_name(
                                (uevr::prospi::framing::Status)m_prospi_calibrated_framing_status.load(std::memory_order_relaxed)));
                            m_match_game_fov_prospi_native_focus_guard->draw("Authored Focus / Low-Camera Safety (Experimental)");
                            if (m_match_game_fov_prospi_native_focus_guard->value()) {
                                ImGui::TextWrapped("Opt-in: bounds dolly before the game's authored look-at on validated low Field/Outfield and close walk-up/dugout rigs. Keeps configured floors, lift limits, game aim/FOV and saved overrides. Rejects a previous shot's automatic dolly/lift at a cut-sized pose jump. No collision or ball/player tracking. Unsupported sources keep the existing focus assist.");
                                ImGui::TextWrapped("Focus guard: %s", uevr::prospi::focus_guard::status_name(
                                    (uevr::prospi::focus_guard::Status)m_prospi_native_focus_status.load(std::memory_order_relaxed)));
                                ImGui::TextWrapped("Current view: %s", uevr::prospi::cut_guard::status_name(
                                    (uevr::prospi::cut_guard::Status)m_prospi_current_view_status.load(std::memory_order_relaxed)));
                                if (is_ebaseball_pro_spirit_variant()) {
                                    ImGui::TextWrapped("Validated eBaseball Mode 3 also checks interview/low dugout rigs and bounded near-plate player pans. Only a fresh authored target proved crossed or offscreen permits pullback. Fixed gameplay presets, high/backstop rigs and explicit camera controls remain protected.");
                                    ImGui::TextWrapped("Final framing: %s", uevr::prospi::repair::reason_name(
                                        (uevr::prospi::repair::Reason)m_prospi_framing_repair_status.load(std::memory_order_relaxed)));
                                }
                                ImGui::Text("Dolly %.1f -> %.1f cm; lift %.1f -> %.1f cm",
                                    m_prospi_native_focus_dolly_before.load(std::memory_order_relaxed),
                                    m_prospi_native_focus_dolly_after.load(std::memory_order_relaxed),
                                    m_prospi_native_focus_lift_before.load(std::memory_order_relaxed),
                                    m_prospi_native_focus_lift_after.load(std::memory_order_relaxed));
                                draw_prospi_subject_framing();
                            }
                        }
                    }
                }

                if (is_prospi_executable() && m_match_game_fov_dolly->value() &&
                    ImGui::CollapsingHeader("ProSpi Dolly Overrides", ImGuiTreeNodeFlags_DefaultOpen)) {
                    m_match_game_fov_prospi_gameplay_behind_plate_dolly_override->draw("Auto Override Gameplay Behind Plate Dolly");
                    if (m_match_game_fov_prospi_gameplay_behind_plate_dolly_override->value()) {
                        m_match_game_fov_prospi_gameplay_behind_plate_dolly_distance->draw_drag("Gameplay Behind Plate Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_home_plate_waist_high_dolly_override->draw("Auto Override Home Plate Waist High Dolly");
                    if (m_match_game_fov_prospi_home_plate_waist_high_dolly_override->value()) {
                        m_match_game_fov_prospi_home_plate_waist_high_dolly_distance->draw_drag("Home Plate Waist High Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_tv_dolly_override->draw("Auto Override TV View Dolly");
                    if (m_match_game_fov_prospi_tv_dolly_override->value()) {
                        m_match_game_fov_prospi_tv_dolly_distance->draw_drag("TV View Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_opening_aerial_dolly_override->draw("Auto Override Opening Aerial Dolly");
                    if (m_match_game_fov_prospi_opening_aerial_dolly_override->value()) {
                        m_match_game_fov_prospi_opening_aerial_dolly_distance->draw_drag("Opening Aerial Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_behind_plate_wide_dolly_override->draw("Auto Override Behind Plate Wide Dolly");
                    if (m_match_game_fov_prospi_behind_plate_wide_dolly_override->value()) {
                        m_match_game_fov_prospi_behind_plate_wide_dolly_distance->draw_drag("Behind Plate Wide Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_behind_plate_elevated_sweep_dolly_override->draw("Auto Override Behind Plate Elevated Sweep Dolly");
                    if (m_match_game_fov_prospi_behind_plate_elevated_sweep_dolly_override->value()) {
                        m_match_game_fov_prospi_behind_plate_elevated_sweep_dolly_distance->draw_drag("Behind Plate Elevated Sweep Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_home_plate_waist_high_reverse_dolly_override->draw("Auto Override Waist High Reverse Dolly");
                    if (m_match_game_fov_prospi_home_plate_waist_high_reverse_dolly_override->value()) {
                        m_match_game_fov_prospi_home_plate_waist_high_reverse_dolly_distance->draw_drag("Waist High Reverse Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_low_plate_corner_dolly_override->draw("Auto Override Low Infield Close-Up Dolly");
                    if (m_match_game_fov_prospi_low_plate_corner_dolly_override->value()) {
                        m_match_game_fov_prospi_low_plate_corner_dolly_distance->draw_drag("Low Infield Close-Up Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_center_field_dolly_override->draw("Auto Override Center Field Dolly");
                    if (m_match_game_fov_prospi_center_field_dolly_override->value()) {
                        m_match_game_fov_prospi_center_field_dolly_distance->draw_drag("Center Field Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_center_field_high_dolly_override->draw("Auto Override Center Field High Dolly");
                    if (m_match_game_fov_prospi_center_field_high_dolly_override->value()) {
                        m_match_game_fov_prospi_center_field_high_dolly_distance->draw_drag("Center Field High Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_left_field_corner_wide_dolly_override->draw("Auto Override Offset Center Field Dolly");
                    if (m_match_game_fov_prospi_left_field_corner_wide_dolly_override->value()) {
                        m_match_game_fov_prospi_left_field_corner_wide_dolly_distance->draw_drag("Offset Center Field Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_deep_outfield_dolly_override->draw("Auto Override Deep Outfield Dolly");
                    if (m_match_game_fov_prospi_deep_outfield_dolly_override->value()) {
                        m_match_game_fov_prospi_deep_outfield_dolly_distance->draw_drag("Deep Outfield Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_home_plate_sky_dolly_override->draw("Auto Override Home Plate Sky Dolly");
                    if (m_match_game_fov_prospi_home_plate_sky_dolly_override->value()) {
                        m_match_game_fov_prospi_home_plate_sky_dolly_distance->draw_drag("Home Plate Sky Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_upper_deck_dolly_override->draw("Auto Override Upper Deck 3B Dolly");
                    if (m_match_game_fov_prospi_upper_deck_dolly_override->value()) {
                        m_match_game_fov_prospi_upper_deck_dolly_distance->draw_drag("Upper Deck 3B Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_home_sky_dolly_override->draw("Auto Override Home Sky Dolly");
                    if (m_match_game_fov_prospi_home_sky_dolly_override->value()) {
                        m_match_game_fov_prospi_home_sky_dolly_distance->draw_drag("Home Sky Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_third_base_dolly_override->draw("Auto Override Third Base Line Dolly");
                    if (m_match_game_fov_prospi_third_base_dolly_override->value()) {
                        m_match_game_fov_prospi_third_base_dolly_distance->draw_drag("Third Base Line Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_third_base_relay_low_dolly_override->draw("Auto Override Third Base Relay Low Dolly");
                    if (m_match_game_fov_prospi_third_base_relay_low_dolly_override->value()) {
                        m_match_game_fov_prospi_third_base_relay_low_dolly_distance->draw_drag("Third Base Relay Low Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_third_base_outfield_line_low_dolly_override->draw("Auto Override Third Base Outfield Line Low Dolly");
                    if (m_match_game_fov_prospi_third_base_outfield_line_low_dolly_override->value()) {
                        m_match_game_fov_prospi_third_base_outfield_line_low_dolly_distance->draw_drag("Third Base Outfield Line Low Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_third_base_foul_territory_low_dolly_override->draw("Auto Override Third Base Foul Territory Low Dolly");
                    if (m_match_game_fov_prospi_third_base_foul_territory_low_dolly_override->value()) {
                        m_match_game_fov_prospi_third_base_foul_territory_low_dolly_distance->draw_drag("Third Base Foul Territory Low Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_third_base_sweep_dolly_override->draw("Auto Override Third Base Corner Low Dolly");
                    if (m_match_game_fov_prospi_third_base_sweep_dolly_override->value()) {
                        m_match_game_fov_prospi_third_base_sweep_dolly_distance->draw_drag("Third Base Corner Low Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_third_base_wide_dolly_override->draw("Auto Override Third Base Wide Dolly");
                    if (m_match_game_fov_prospi_third_base_wide_dolly_override->value()) {
                        m_match_game_fov_prospi_third_base_wide_dolly_distance->draw_drag("Third Base Wide Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_first_base_dolly_override->draw("Auto Override First Base Line Dolly");
                    if (m_match_game_fov_prospi_first_base_dolly_override->value()) {
                        m_match_game_fov_prospi_first_base_dolly_distance->draw_drag("First Base Line Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_first_base_wide_dolly_override->draw("Auto Override First Base Wide Dolly");
                    if (m_match_game_fov_prospi_first_base_wide_dolly_override->value()) {
                        m_match_game_fov_prospi_first_base_wide_dolly_distance->draw_drag("First Base Wide Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_first_base_outfield_line_low_dolly_override->draw("Auto Override First Base Outfield Line Low Dolly");
                    if (m_match_game_fov_prospi_first_base_outfield_line_low_dolly_override->value()) {
                        m_match_game_fov_prospi_first_base_outfield_line_low_dolly_distance->draw_drag("First Base Outfield Line Low Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_first_base_corner_low_dolly_override->draw("Auto Override First Base Corner Low Dolly");
                    if (m_match_game_fov_prospi_first_base_corner_low_dolly_override->value()) {
                        m_match_game_fov_prospi_first_base_corner_low_dolly_distance->draw_drag("First Base Corner Low Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_first_base_infield_low_dolly_override->draw("Auto Override First Base Infield Low Dolly");
                    if (m_match_game_fov_prospi_first_base_infield_low_dolly_override->value()) {
                        m_match_game_fov_prospi_first_base_infield_low_dolly_distance->draw_drag("First Base Infield Low Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_backstop_high_dolly_override->draw("Auto Override Backstop High Dolly");
                    if (m_match_game_fov_prospi_backstop_high_dolly_override->value()) {
                        m_match_game_fov_prospi_backstop_high_dolly_distance->draw_drag("Backstop High Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_right_field_corner_dolly_override->draw("Auto Override Right Field Corner Dolly");
                    if (m_match_game_fov_prospi_right_field_corner_dolly_override->value()) {
                        m_match_game_fov_prospi_right_field_corner_dolly_distance->draw_drag("Right Field Corner Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_right_field_line_dolly_override->draw("Auto Override Right Field Line Telephoto Dolly");
                    if (m_match_game_fov_prospi_right_field_line_dolly_override->value()) {
                        m_match_game_fov_prospi_right_field_line_dolly_distance->draw_drag("Right Field Line Telephoto Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_right_center_field_dolly_override->draw("Auto Override Right Center Field Dolly");
                    if (m_match_game_fov_prospi_right_center_field_dolly_override->value()) {
                        m_match_game_fov_prospi_right_center_field_dolly_distance->draw_drag("Right Center Field Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_plate_high_dolly_override->draw("Auto Override High Plate Dolly");
                    if (m_match_game_fov_prospi_plate_high_dolly_override->value()) {
                        m_match_game_fov_prospi_plate_high_dolly_distance->draw_drag("High Plate Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_home_plate_overhead_dolly_override->draw("Auto Override Home Plate Overhead Dolly");
                    if (m_match_game_fov_prospi_home_plate_overhead_dolly_override->value()) {
                        m_match_game_fov_prospi_home_plate_overhead_dolly_distance->draw_drag("Home Plate Overhead Dolly Distance", 10.0f, "%.0f");
                    }
                    m_match_game_fov_prospi_generic_telephoto_dolly_override->draw("Auto Override Generic Telephoto Dolly");
                    if (m_match_game_fov_prospi_generic_telephoto_dolly_override->value()) {
                        m_match_game_fov_prospi_generic_telephoto_dolly_distance->draw_drag("Generic Telephoto Dolly Distance", 10.0f, "%.0f");
                    }
                }

                if (m_match_game_fov_dolly->value() &&
                    ImGui::CollapsingHeader("Camera Calibration", ImGuiTreeNodeFlags_DefaultOpen)) {
                    m_match_game_fov_prospi_camera_calibration_auto->draw("Auto Apply Camera Calibration");
                    if (ImGui::Button("Save Current Camera Calibration")) {
                        save_current_prospi_camera_calibration();
                    }

                    ImGui::SameLine();

                    if (ImGui::Button("Clear Current Camera Calibration")) {
                        clear_current_prospi_camera_calibration();
                    }

                    if (is_prospi_executable()) {
                        ImGui::SameLine();

                        if (ImGui::Button("Clear Current Preset Calibrations")) {
                            clear_current_prospi_preset_calibrations();
                        }
                    }
                }

                if (ImGui::CollapsingHeader("Live Status", ImGuiTreeNodeFlags_DefaultOpen)) {
                    const auto fov = get_game_fov();
                    const auto raw_fov = m_game_fov_raw.load(std::memory_order_relaxed);
                    const bool fov_valid = m_game_fov_valid.load(std::memory_order_relaxed);
                    const auto current_camera_id = get_current_game_camera_id();
                    const auto calibration_applied = m_match_game_fov_prospi_calibration_applied.load(std::memory_order_relaxed);
                    const auto calibration_multiplier = m_match_game_fov_prospi_calibration_multiplier_active.load(std::memory_order_relaxed);
                    const auto calibration_dolly_distance = m_match_game_fov_prospi_calibration_dolly_distance_active.load(std::memory_order_relaxed);
                    const auto read_only_active = m_match_game_fov_read_only_camera_active.load(std::memory_order_relaxed);
                    const auto would_write = m_match_game_fov_would_write_game_camera.load(std::memory_order_relaxed);
                    const auto stabilizer_active = m_match_game_fov_camera_cut_stabilizer_active.load(std::memory_order_relaxed);
                    const auto stabilizer_remaining_ms = m_match_game_fov_camera_cut_stabilizer_remaining_ms.load(std::memory_order_relaxed);
                    const auto generic_preset_applied = m_match_game_fov_generic_camera_preset_applied.load(std::memory_order_relaxed);
                    ImGui::Text("Current Game FOV: %.2f (%s)", fov, fov_valid ? "valid" : "invalid");
                    ImGui::Text("Raw Game FOV: %.2f", raw_fov);
                    ImGui::Text("Current Camera ID: %s", current_camera_id.empty() ? "None" : current_camera_id.c_str());
                    ImGui::Text("Read-Only Camera Active: %s", read_only_active ? "yes" : "no");
                    ImGui::Text("Blocked Game FOV Write Pending: %s", would_write ? "yes" : "no");
                    ImGui::Text("Camera Cut Stabilizer: %s (%dms)", stabilizer_active ? "active" : "inactive", stabilizer_remaining_ms);
                    ImGui::Text("Generic Camera Preset Applied: %s", generic_preset_applied ? "yes" : "no");
                    ImGui::Text("Camera Calibration Applied: %s", calibration_applied ? "yes" : "no");
                    if (calibration_applied) {
                        ImGui::Text("Calibration Multiplier: %.2f", calibration_multiplier);
                        ImGui::Text("Calibration Dolly Distance: %.2f", calibration_dolly_distance);
                    }
                }

                if (is_prospi_executable() && m_match_game_fov_dolly->value() &&
                    ImGui::CollapsingHeader("ProSpi Live Status", ImGuiTreeNodeFlags_DefaultOpen)) {
                    const auto preset = (ProSpiCameraPreset)m_match_game_fov_prospi_preset.load(std::memory_order_relaxed);
                    const auto active_min = m_match_game_fov_prospi_actual_min_active.load(std::memory_order_relaxed);
                    const auto calibration_applied = m_match_game_fov_prospi_calibration_applied.load(std::memory_order_relaxed);
                    const auto calibration_min = m_match_game_fov_prospi_calibration_actual_min_active.load(std::memory_order_relaxed);
                    const auto calibration_multiplier = m_match_game_fov_prospi_calibration_multiplier_active.load(std::memory_order_relaxed);
                    const auto calibration_dolly_distance = m_match_game_fov_prospi_calibration_dolly_distance_active.load(std::memory_order_relaxed);
                    const auto tv_override_applied = m_match_game_fov_prospi_tv_override_active.load(std::memory_order_relaxed);
                    const auto auto_dolly_distance = m_match_game_fov_prospi_auto_dolly_distance_active.load(std::memory_order_relaxed);
                    const auto telephoto_perf_active = m_match_game_fov_prospi_telephoto_perf_active.load(std::memory_order_relaxed);
                    const auto crowd_visibility_active = m_match_game_fov_prospi_crowd_visibility_active.load(std::memory_order_relaxed);
                    const auto crowd_culling_triage_active = m_prospi_crowd_culling_triage_active.load(std::memory_order_relaxed);
                    const auto crowd_culling_triage_mode = m_prospi_crowd_culling_triage_mode_active.load(std::memory_order_relaxed);
                    const auto crowd_culling_triage_set_count = m_prospi_crowd_culling_triage_set_count.load(std::memory_order_relaxed);
                    const auto crowd_culling_triage_missing_count = m_prospi_crowd_culling_triage_missing_count.load(std::memory_order_relaxed);
                    const auto spectator_mesh_found = m_prospi_spectator_mesh_found.load(std::memory_order_relaxed);
                    const auto spectator_mesh_applied = m_prospi_spectator_mesh_applied_status.load(std::memory_order_relaxed);
                    const auto spectator_controller_addr = m_prospi_spectator_controller_address.load(std::memory_order_relaxed);
                    const auto spectator_mesh_addr = m_prospi_spectator_mesh_address.load(std::memory_order_relaxed);
                    const auto spectator_line_addr = m_prospi_spectator_line_mesh_address.load(std::memory_order_relaxed);
                    const auto spectator_line_active = m_prospi_spectator_line_mesh_active_value.load(std::memory_order_relaxed);
                    const auto spectator_write_count = m_prospi_spectator_mesh_write_count.load(std::memory_order_relaxed);
                    const auto spectator_missing_count = m_prospi_spectator_mesh_missing_count.load(std::memory_order_relaxed);
                    const auto spectator_line_write_count = m_prospi_spectator_line_mesh_write_count.load(std::memory_order_relaxed);
                    const auto spectator_line_missing_count = m_prospi_spectator_line_mesh_missing_count.load(std::memory_order_relaxed);
                    const auto camera_safety_active = m_prospi_camera_safety_active.load(std::memory_order_relaxed);
                    const auto camera_safety_zone = m_prospi_camera_safety_zone.load(std::memory_order_relaxed);
                    const auto camera_safety_min_z = m_prospi_camera_safety_min_z.load(std::memory_order_relaxed);
                    const auto camera_safety_predicted_z = m_prospi_camera_safety_predicted_z.load(std::memory_order_relaxed);
                    const auto camera_safety_up_offset = m_prospi_camera_safety_up_offset.load(std::memory_order_relaxed);
                    const auto camera_safety_dolly_before = m_prospi_camera_safety_dolly_before.load(std::memory_order_relaxed);
                    const auto camera_safety_dolly_after = m_prospi_camera_safety_dolly_after.load(std::memory_order_relaxed);
                    const auto auto_sequence_active = m_prospi_auto_camera_sequencer_active.load(std::memory_order_relaxed);
                    const auto auto_sequence_zone = m_prospi_auto_camera_sequencer_zone.load(std::memory_order_relaxed);
                    const auto auto_sequence_dolly_before = m_prospi_auto_camera_sequencer_dolly_before.load(std::memory_order_relaxed);
                    const auto auto_sequence_dolly_after = m_prospi_auto_camera_sequencer_dolly_after.load(std::memory_order_relaxed);
                    const auto auto_sequence_play_mode = m_prospi_auto_camera_sequencer_play_mode.load(std::memory_order_relaxed);
                    const auto auto_sequence_source = m_prospi_auto_camera_sequencer_source.load(std::memory_order_relaxed);
                    const auto auto_sequence_confidence = m_prospi_auto_camera_sequencer_confidence.load(std::memory_order_relaxed);
                    const auto auto_sequence_fov_before = m_prospi_auto_camera_sequencer_fov_before.load(std::memory_order_relaxed);
                    const auto auto_sequence_fov_after = m_prospi_auto_camera_sequencer_fov_after.load(std::memory_order_relaxed);
                    std::string auto_sequence_match_label{};
                    {
                        std::scoped_lock _{m_prospi_auto_camera_sequencer_mtx};
                        auto_sequence_match_label = m_prospi_auto_camera_sequencer_match_label;
                    }
                    const auto current_camera_id = get_current_prospi_camera_id();
                    ImGui::Text("Active ProSpi Preset: %s", get_prospi_camera_preset_name(preset));
                    if (m_match_game_fov_prospi_actual_clamp->value()) {
                        ImGui::Text("Active ProSpi Minimum FOV: %.2f", active_min);
                    }
                    ImGui::Text("Current ProSpi Camera ID: %s", current_camera_id.empty() ? "None" : current_camera_id.c_str());
                    ImGui::Text("Calibration Applied: %s", calibration_applied ? "yes" : "no");
                    ImGui::Text("TV Override Active: %s", tv_override_applied ? "yes" : "no");
                    ImGui::Text("Telephoto Performance Override: %s", telephoto_perf_active ? "yes" : "no");
                    ImGui::Text("Crowd Visibility Guard: %s", crowd_visibility_active ? "yes" : "no");
                    ImGui::Text(
                        "Crowd Culling Triage: %s (%s, set=%d missing=%d)",
                        crowd_culling_triage_active ? "yes" : "no",
                        get_prospi_crowd_culling_triage_mode_name(crowd_culling_triage_mode),
                        crowd_culling_triage_set_count,
                        crowd_culling_triage_missing_count);
                    ImGui::Text(
                        "Spectator Triage: found=%s applied=%s ctrl=0x%llx mesh=0x%llx line=0x%llx active=%d mesh_writes=%d/%d line_writes=%d/%d",
                        spectator_mesh_found ? "yes" : "no",
                        spectator_mesh_applied ? "yes" : "no",
                        (unsigned long long)spectator_controller_addr,
                        (unsigned long long)spectator_mesh_addr,
                        (unsigned long long)spectator_line_addr,
                        spectator_line_active,
                        spectator_write_count,
                        spectator_missing_count,
                        spectator_line_write_count,
                        spectator_line_missing_count);
                    ImGui::Text("Camera Safety Guard: %s (%s)", camera_safety_active ? "yes" : "no", get_prospi_camera_safety_zone_name(camera_safety_zone));
                    if (m_match_game_fov_prospi_camera_safety_guard->value()) {
                        ImGui::Text(
                            "Safety Z: predicted %.1f / min %.1f, up %.1f, dolly %.1f -> %.1f",
                            camera_safety_predicted_z,
                            camera_safety_min_z,
                            camera_safety_up_offset,
                            camera_safety_dolly_before,
                            camera_safety_dolly_after);
                    }
                    ImGui::Text(
                        "Auto Camera Sequencer: %s (%s / %s / %s)",
                        auto_sequence_active ? "yes" : "no",
                        get_prospi_auto_camera_source_name(auto_sequence_source),
                        get_prospi_play_camera_mode_name(auto_sequence_play_mode),
                        get_prospi_camera_safety_zone_name(auto_sequence_zone));
                    if (m_match_game_fov_prospi_auto_camera_sequencer->value()) {
                        ImGui::Text(
                            "Sequencer FOV/Dolly: %.1f -> %.1f, %.1f -> %.1f",
                            auto_sequence_fov_before,
                            auto_sequence_fov_after,
                            auto_sequence_dolly_before,
                            auto_sequence_dolly_after);
                        ImGui::Text(
                            "Sequencer Confidence: %.2f, match: %s",
                            auto_sequence_confidence,
                            auto_sequence_match_label.empty() ? "None" : auto_sequence_match_label.c_str());
                    }
                    ImGui::Text("Auto Dolly Override Distance: %.2f", auto_dolly_distance);
                    if (calibration_applied) {
                        ImGui::Text("Calibration Minimum FOV: %.2f", calibration_min);
                        ImGui::Text("Calibration Multiplier: %.2f", calibration_multiplier);
                        ImGui::Text("Calibration Dolly Distance: %.2f", calibration_dolly_distance);
                    }

                    if (ImGui::TreeNode("Recent Camera Cuts")) {
                        if (m_prospi_camera_history_revision.load(std::memory_order_acquire) != m_prospi_camera_history_ui_revision) {
                            std::unique_lock lock{m_prospi_camera_history_mtx, std::try_to_lock};
                            if (lock) {
                                m_prospi_camera_history_ui_snapshot.assign(m_prospi_camera_cut_history.begin(), m_prospi_camera_cut_history.end());
                                m_prospi_camera_history_ui_revision = m_prospi_camera_history_revision.load(std::memory_order_relaxed);
                            }
                        }
                        const auto& history = m_prospi_camera_history_ui_snapshot;
                        auto selected_it = std::find_if(history.begin(), history.end(), [&](const auto& entry) {
                            return entry.camera_id == m_prospi_selected_history_camera_id;
                        });
                        if (selected_it == history.end() && !history.empty()) {
                            selected_it = history.begin();
                            if (m_prospi_selected_history_camera_id.empty()) {
                                m_prospi_selected_history_camera_id = selected_it->camera_id;
                                const auto preset = prospi_preset_from_name(selected_it->preset_name).value_or(ProSpiCameraPreset::None);
                                m_prospi_selected_history_preset_index = prospi_preset_index(preset);
                            }
                        }
                        ImGui::TextWrapped("Select a fast cut here, tune the sliders, then save calibration against that saved camera ID.");

                        if (selected_it != history.end()) {
                            auto& selected = *selected_it;
                            ImGui::SeparatorText("Selected Cut");
                            ImGui::Text("Camera: %s", selected.camera_id.c_str());
                            ImGui::Text("Preset: %s", selected.preset_name.c_str());
                            ImGui::Text("Loc %.0f %.0f %.0f | Rot %.0f %.0f %.0f | Raw %.2f",
                                selected.location.x, selected.location.y, selected.location.z,
                                selected.rotation.x, selected.rotation.y, selected.rotation.z,
                                selected.values.raw_fov);

                            constexpr auto choices = get_prospi_camera_preset_choices();
                            std::array<const char*, choices.size()> names{};
                            for (size_t i = 0; i < choices.size(); ++i) {
                                names[i] = get_prospi_camera_preset_name(choices[i]);
                            }

                            m_prospi_selected_history_preset_index = std::clamp(
                                m_prospi_selected_history_preset_index,
                                0,
                                (int)names.size() - 1);
                            ImGui::Combo("Saved Preset Name", &m_prospi_selected_history_preset_index, names.data(), (int)names.size());

                            if (ImGui::Button("Load Selected Values Into Sliders")) {
                                if (selected.values.actual_min_fov > 0.0f) {
                                    m_match_game_fov_prospi_actual_min->value() = std::clamp(selected.values.actual_min_fov, 5.0f, 175.0f);
                                }
                                m_match_game_fov_multiplier->value() = std::clamp(selected.values.projection_multiplier, 0.1f, 3.0f);
                                m_match_game_fov_dolly_distance->value() = std::clamp(selected.values.dolly_distance, 10.0f, 50000.0f);
                            }

                            ImGui::SameLine();

                            if (ImGui::Button("Save Selected Calibration")) {
                                ProSpiCameraCalibration calibration{};
                                calibration.camera_id = selected.camera_id;
                                calibration.preset_name = get_prospi_camera_preset_name(choices[(size_t)m_prospi_selected_history_preset_index]);
                                calibration.actual_min_fov = std::clamp(m_match_game_fov_prospi_actual_min->value(), 5.0f, 175.0f);
                                calibration.dolly_distance = std::clamp(m_match_game_fov_dolly_distance->value(), 10.0f, 50000.0f);
                                calibration.projection_multiplier = std::clamp(m_match_game_fov_multiplier->value(), 0.1f, 3.0f);
                                calibration.has_pose = true;
                                calibration.preset = (int32_t)choices[(size_t)m_prospi_selected_history_preset_index];
                                calibration.location = selected.location;
                                calibration.rotation = selected.rotation;
                                calibration.raw_fov = selected.values.raw_fov;

                                {
                                    std::scoped_lock _{m_prospi_camera_calibration_mtx};
                                    m_prospi_camera_calibrations[calibration.camera_id] = calibration;
                                    publish_prospi_camera_calibrations();
                                }

                                save_prospi_camera_calibrations();
                                spdlog::info(
                                    "[VR] Saved selected ProSpi camera calibration camera={} preset={} min={:.2f} mult={:.2f} dolly={:.2f}",
                                    calibration.camera_id,
                                    calibration.preset_name,
                                    calibration.actual_min_fov,
                                    calibration.projection_multiplier,
                                    calibration.dolly_distance);
                            }

                            ImGui::SameLine();

                            if (ImGui::Button("Clear Selected Calibration")) {
                                bool removed = false;
                                {
                                    std::scoped_lock _{m_prospi_camera_calibration_mtx};
                                    removed = m_prospi_camera_calibrations.erase(selected.camera_id) > 0;
                                    if (removed) { publish_prospi_camera_calibrations(); }
                                }

                                if (removed) {
                                    save_prospi_camera_calibrations();
                                }
                            }
                        }

                        if (ImGui::BeginTable("ProSpiRecentCameraCuts", 7, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2{0.0f, 240.0f})) {
                            ImGui::TableSetupColumn("Use", ImGuiTableColumnFlags_WidthFixed, 52.0f);
                            ImGui::TableSetupColumn("Preset", ImGuiTableColumnFlags_WidthFixed, 210.0f);
                            ImGui::TableSetupColumn("Camera ID", ImGuiTableColumnFlags_WidthStretch);
                            ImGui::TableSetupColumn("Raw");
                            ImGui::TableSetupColumn("Min");
                            ImGui::TableSetupColumn("Mult");
                            ImGui::TableSetupColumn("Dolly");
                            ImGui::TableHeadersRow();

                            for (const auto& entry : history) {
                                ImGui::PushID((int)entry.sequence);
                                ImGui::TableNextRow();
                                ImGui::TableSetColumnIndex(0);
                                if (ImGui::Button("Select")) {
                                    m_prospi_selected_history_camera_id = entry.camera_id;
                                    const auto preset = prospi_preset_from_name(entry.preset_name).value_or(ProSpiCameraPreset::None);
                                    m_prospi_selected_history_preset_index = prospi_preset_index(preset);
                                }
                                ImGui::TableSetColumnIndex(1);
                                ImGui::TextUnformatted(entry.preset_name.c_str());
                                ImGui::TableSetColumnIndex(2);
                                ImGui::TextUnformatted(entry.camera_id.c_str());
                                ImGui::TableSetColumnIndex(3);
                                ImGui::Text("%.2f", entry.values.raw_fov);
                                ImGui::TableSetColumnIndex(4);
                                ImGui::Text("%.1f", entry.values.actual_min_fov);
                                ImGui::TableSetColumnIndex(5);
                                ImGui::Text("%.3f", entry.values.projection_multiplier);
                                ImGui::TableSetColumnIndex(6);
                                ImGui::Text("%.0f", entry.values.dolly_distance);
                                ImGui::PopID();
                            }

                            ImGui::EndTable();
                        }

                        ImGui::TreePop();
                    }
                }

                if (is_prospi_executable() && m_match_game_fov_dolly->value() &&
                    ImGui::CollapsingHeader("ProSpi Field Map / Tune Last Camera", ImGuiTreeNodeFlags_DefaultOpen)) {
                    draw_prospi_field_map_visualizer();
                }
            }

            ImGui::TreePop();
        }

        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Camera Lerp")) {
            m_lerp_camera_pitch->draw("Lerp Pitch");
            ImGui::SameLine();
            m_lerp_camera_yaw->draw("Lerp Yaw");
            ImGui::SameLine();
            m_lerp_camera_roll->draw("Lerp Roll");
            m_lerp_camera_speed->draw("Lerp Speed");

            ImGui::TreePop();
        }

        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Decoupled Pitch")) {
            m_decoupled_pitch->draw("Enabled");
            m_decoupled_pitch_ui_adjust->draw("Auto Adjust UI");

            ImGui::TreePop();
        }
    }

    if (selected_page == PAGE_KEYBINDS) {
        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Playspace Keys")) {
            m_keybind_recenter->draw("Recenter View Key");
	    m_keybind_recenter_horizon->draw("Recenter Horizon Key");
            m_keybind_set_standing_origin->draw("Set Standing Origin Key");

            ImGui::TreePop();
        }

        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Camera Keys")) {
            m_keybind_load_camera_0->draw("Load Camera 0 Key");
            m_keybind_load_camera_1->draw("Load Camera 1 Key");
            m_keybind_load_camera_2->draw("Load Camera 2 Key");

            ImGui::TreePop();
        }

        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Overlay/Runtime Keys")) {
            m_keybind_toggle_2d_screen->draw("Toggle 2D Screen Mode Key");
            m_keybind_toggle_gui->draw("Toggle In-Game UI Key");
            m_keybind_disable_vr->draw("Disable VR Key");

            ImGui::TreePop();
        }
    }

    if (selected_page == PAGE_CONSOLE) {
        m_cvar_manager->on_draw_ui();
    }

    if (selected_page == PAGE_COMPATIBILITY) {
        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Compatibility Options")) {
            m_compatibility_ahud->draw("AHUD UI Compatibility");
            m_compatibility_skip_uobjectarray_init->draw("Skip UObjectArray Init");
            m_compatibility_skip_pip->draw("Skip PostInitProperties");
            m_compatibility_direct_aim->draw("Direct Aim Fallback");
            m_compatibility_controller_camera_guard->draw("Controller-Camera Conflict Guard");
            m_compatibility_head_turn_camera_stabilizer->draw("Head-Turn Camera Stabilizer");
            m_compatibility_ui_layer_pose_telemetry->draw("UI Layer Pose Telemetry");
            m_compatibility_ui_layer_pose_stabilizer->draw("UI Layer Pose Stabilizer");
            if (is_dispatch_executable()) {
                m_compatibility_dispatch_world_locked_movies->draw("Dispatch World-Locked Movies (Experimental)");
                ImGui::TextWrapped("%s", uevr::dispatch_movie::status());
                ImGui::TextWrapped("Movies do not change the 2D Screen checkbox. Leave it off to use the separate movie surface.");
            }
            m_compatibility_pre57_slate_ui_observation->draw("Observe UE5.5/5.6 Slate UI (Experimental)");
            if (m_compatibility_pre57_slate_ui_observation->value() && m_fake_stereo_hook) {
                ImGui::TextWrapped("%s", m_fake_stereo_hook->get_pre57_slate_ui_observation_status());
                ImGui::TextWrapped("Read-only discovery: no CVar, alpha, UI destination, allocation or rendering-mode changes. "
                    "Existing game adapters keep priority. A distinct texture is not proof of main-window or pooled-resource ownership; "
                    "unknown routes remain unchanged. UE5.4 retains its separate immediate-command-list path. "
                    "Results are included in Hook Provenance.");
            }
            if (sdk::galactic_racer::current_dx12_game()) {
                m_compatibility_swgr_letterboxing->draw("Galactic Racer Cinematic Letterboxing Fix (Experimental)");
                if (!m_compatibility_swgr_letterboxing->value()) { uevr::swgr_letterbox::update(false, false); }
                ImGui::TextWrapped("%s", uevr::swgr_letterbox::status_text(uevr::swgr_letterbox::status()));
                ImGui::TextWrapped("Opt-in DX12 Native / Native Fix only. Removes only M_PP_CameraLetterboxing, which can black out the right eye during collision cameras. Other post-process materials, UI, alpha, FOV and temporal states are unchanged. Fresh chains handle game re-enables and replacement material instances; no CVar freeze/re-arm. Unsupported code/storage keeps the original path.");
                m_compatibility_swgr_disable_panini->draw("Galactic Racer Disable Panini - CVar (Experimental)");
                ImGui::TextWrapped("%s", uevr::swgr_panini::status_text(uevr::swgr_panini::cvar_status()));
                m_compatibility_swgr_panini_component->draw("Galactic Racer Panini Component Fallback (Experimental)");
                ImGui::TextWrapped("%s", uevr::swgr_panini::status_text(uevr::swgr_panini::component_status()));
                ImGui::TextWrapped("Enable only one test. Both default off. CVar uses Gfn.Panini.Enable without raising priority, re-arms game-code resets with limited retries, and restores its owned value when disabled. Console/other external changes remain protected. Component fallback bypasses backend CVar lookup using the validated game's temporary-camera branch for each Tick, immediately restoring the flag. Unsupported builds remain unchanged. No FOV, world scale, alpha, UI or stereo mode changes. Compare at high speed; the cause is not yet runtime-confirmed.");
                m_compatibility_swgr_bink_seek_budget->draw("Galactic Racer Movie Seek Budget (Experimental)");
                ImGui::TextWrapped("Opt-in SWGR UE5.7.4 DX12 only. Uses a 6 ms incremental budget for playing, forward-seeking viewport movies and keeps their completed image scheduled while seeking. A full decode can exceed the budget; movie/audio timing needs testing. Enable before playing a movie. Rewinds, paused seeks, texture movies and other games keep the original path.");
            }
            if (m_compatibility_ui_layer_pose_stabilizer->value()) {
                ImGui::TextWrapped("OpenXR UE5.7+: latches game UI layer pose to the same frame basis used for scene submit.");
            }
            m_compatibility_fullscreen_16x9_cameras->draw("Fullscreen 16:9 Cameras");
            if (m_compatibility_fullscreen_16x9_cameras->value()) {
                m_compatibility_fullscreen_16x9_camera_aspect->draw("Fullscreen Camera Aspect Override");
                ImGui::TextWrapped("For SMG/Supermassive camera managers: 0 uses the current per-eye HMD aspect; otherwise this writes the selected aspect and disables camera aspect constraints/remap.");
            }
            m_compatibility_subnautica2_native_water->draw("Subnautica 2 Native Water Compatibility");
            if (m_compatibility_subnautica2_native_water->value()) {
                m_subnautica2_native_water_mode->draw("Subnautica 2 Native Water Mode");
                ImGui::TextWrapped("Subnautica 2 only: applies in DX12 Native Stereo with Native Stereo Fix off. Safe Reflections keeps SingleLayerWater enabled and disables native-stereo-sensitive tiled/reflection history paths. Synced/AFR restores previous values.");
            }
            if (is_1666amsterdam_executable()) {
                m_compatibility_1666amsterdam_native_postprocess->draw("1666 Amsterdam Native Post-Process Compatibility");
                if (m_compatibility_1666amsterdam_native_postprocess->value()) {
                    ImGui::TextWrapped("1666 Amsterdam only: in DX12 Native Stereo with Native Stereo Fix off, keeps full tonemapping but replaces the broken temporal history/upscaler path with FXAA. Enable before injection or restart after changing it.");
                }
            }
            m_compatibility_daysgone_bend_ui_placement_fix->draw("Days Gone Bend UI Placement Fix");
            if (m_compatibility_daysgone_bend_ui_placement_fix->value()) {
                ImGui::TextWrapped("Days Gone only: keeps Bend's in-scene 3D menu path and applies controlled BP_Menu3D/BendWidgetMain placement overrides. Tuning controls are shown below.");
                if (m_fake_stereo_hook != nullptr) {
                    m_fake_stereo_hook->draw_daysgone_bend_ui_controls();
                }
            }
            m_compatibility_daysgone_gbuffer_safe_mode->draw("Days Gone GBuffer Safe Mode");
            if (m_compatibility_daysgone_gbuffer_safe_mode->value()) {
                ImGui::TextWrapped("Days Gone DX11 only: applies r.GBuffer=0 to avoid Bend deferred/GBuffer black road/terrain patches. It is opt-in and restored when disabled.");
            }
            if (is_everspace2_executable_cached()) {
                m_compatibility_everspace2_remove_cinematic_bars->draw("Everspace 2 Remove Cinematic Bars");
                if (m_compatibility_everspace2_remove_cinematic_bars->value()) {
                    ImGui::TextWrapped("Everspace 2 only: removes the exact WG_Ingame_HUD top and bottom cinematic-bar Image widgets once per HUD instance. Disabling does not restore bars already removed from the current HUD.");
                }
            }
            if (is_dune_awakening_executable_cached()) {
                m_compatibility_dune_openvr_world_off_menu->draw("Dune OpenVR World-Off Menus (Experimental)");
                if (m_compatibility_dune_openvr_world_off_menu->value()) {
                    ImGui::TextWrapped("Steam DX12 Native Stereo only. Uses the validated Slate image when Dune stops drawing the world. Does not enable Mono on OpenVR.");
                }
                m_compatibility_dune_true_stereo->draw("Dune: Awakening True Stereo (Experimental)");
                if (m_compatibility_dune_true_stereo->value()) {
                    ImGui::TextWrapped(
                        "Dune only: applies per-eye position and runtime lens terms while preserving the game's depth projection through its verified "
                        "view-extension callbacks. Requires DX12 and Synchronized Sequential on OpenXR or OpenVR. Other modes "
                        "and unsafe frames fall back to the existing head-tracked mono path.");
                }

                m_compatibility_dune_native_dual_view_probe->draw("Dune Native Dual-View Probe (Experimental)");
                if (m_compatibility_dune_native_dual_view_probe->value()) {
                    ImGui::TextWrapped(
                        "Dune only, default off: while Native Stereo is selected with Native Fix disabled, requests two engine views and "
                        "correlates DLSS view output with the final FidelityFX resources. It never switches rendering methods automatically. "
                        "If Dune exposes only one final image, Native immediately returns to the proven head-tracked mono path; select "
                        "Synchronized Sequential manually for true stereo.");
                }
                if (m_fake_stereo_hook != nullptr) {
                    const auto status = m_fake_stereo_hook->get_dune_final_output_probe_status_text();
                    ImGui::TextWrapped("Dune native output: %s", status.c_str());
                }
            }
            if (is_windrose_executable()) {
                ImGui::SeparatorText("Windrose");
                const auto windrose_meta_ui_status = get_windrose_meta_ui_2d_status_text();
                ImGui::TextWrapped("Windrose MetaUI 2D: %s", windrose_meta_ui_status.c_str());
                if (ImGui::Button("Clear Windrose MetaUI 2D State")) {
                    clear_windrose_meta_ui_2d_state("manual_ui");
                }
                ImGui::TextWrapped("Windrose only: forces 2D for specific fullscreen meta menus only. NPC, cutscene, and Adventure transitions clear stale 2D state so flicker should not persist after interaction.");
            }
            m_sceneview_compatibility_mode->draw("SceneView Compatibility Mode");
            m_extreme_compat_mode->draw("Extreme Compatibility Mode");

            // changes to any of these options should trigger a regeneration of the eye projection matrices
            const auto horizontal_projection_changed = m_horizontal_projection_override->draw("Horizontal Projection");
            const auto vertical_projection_changed = m_vertical_projection_override->draw("Vertical Projection");
            const auto scale_render = m_grow_rectangle_for_projection_cropping->draw("Scale Render Target");
            const auto scale_render_changed = get_runtime()->is_modifying_eye_texture_scale != scale_render;
            get_runtime()->is_modifying_eye_texture_scale = scale_render;
            get_runtime()->should_recalculate_eye_projections = horizontal_projection_changed || vertical_projection_changed || scale_render_changed;

            ImGui::TreePop();
        }

        if (ImGui::TreeNode("Advanced Rendering Compatibility")) {
            m_openxr_afr_depth_target_stability->draw("Stabilize D3D12 OpenXR AFR Depth Targets");
            if (m_openxr_afr_depth_target_stability->value()) {
                ImGui::TextWrapped(
                    "D3D12 + OpenXR + AFR only, with Pass Depth to Runtime enabled. Rejects invalid or auxiliary SceneDepthZ candidates and "
                    "requires a compatible candidate to remain stable before rebuilding depth swapchains. Unconfirmed frames omit depth instead of "
                    "resizing or submitting an unsafe target. Other renderers, runtimes, and rendering methods retain their original path.");
                if (!is_openxr_afr_depth_target_stability_enabled()) {
                    ImGui::TextWrapped("Currently inactive because one or more runtime requirements are not met.");
                }
            }
            ImGui::TreePop();
        }

        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
        if (ImGui::TreeNode("Splitscreen Compatibility")) {
            m_splitscreen_compatibility_mode->draw("Enabled");
            m_splitscreen_view_index->draw("Player / Camera Pair");
            if (m_fake_stereo_hook != nullptr) {
                ImGui::TextWrapped(
                    "Status: %s",
                    m_fake_stereo_hook->get_splitscreen_compatibility_status_text());
            }
            ImGui::TextWrapped(
                "Opt-in only; validated for UE4.25+ and UE5. Selects one local player's verified left/right eye pair and leaves the original view list unchanged if ownership cannot be proven.");
            ImGui::TreePop();
        }
    }
    
    if (selected_page == PAGE_HEALTH) {
        draw_health_diagnostics();
    }

    if (selected_page == PAGE_DEBUG) {
        if (m_fake_stereo_hook != nullptr) {
            m_fake_stereo_hook->on_draw_ui();
        }

        //ImGui::Combo("Sync Mode", (int*)&get_runtime()->custom_stage, "Early\0Late\0Very Late\0");
        m_sync_mode->draw("Sync Mode");
        ImGui::DragFloat4("Right Bounds", (float*)&m_right_bounds, 0.005f, -2.0f, 2.0f);
        ImGui::DragFloat4("Left Bounds", (float*)&m_left_bounds, 0.005f, -2.0f, 2.0f);
        ImGui::Checkbox("Disable Projection Matrix Override", &m_disable_projection_matrix_override);
        ImGui::Checkbox("Disable View Matrix Override", &m_disable_view_matrix_override);
        ImGui::Checkbox("Disable Backbuffer Size Override", &m_disable_backbuffer_size_override);
        ImGui::Checkbox("Disable VR Overlay", &m_disable_overlay);
        ImGui::Checkbox("Disable VR Entirely", &m_disable_vr);
        ImGui::Checkbox("Stereo Emulation Mode", &m_stereo_emulation_mode);
        ImGui::Checkbox("Wait for Present", &m_wait_for_present);
        m_controllers_allowed->draw("Controllers allowed");
        ImGui::Checkbox("Controller test mode", &m_controller_test_mode);
        m_show_fps->draw("Show FPS");
        m_show_statistics->draw("Show Engine Statistics");
        m_enable_hitch_diagnostics->draw("Enable Hitch Diagnostics");
        m_ktjl_openxr_factory_repair->draw("KTJL OpenXR DXGI repair (next launch)");
        if (m_ktjl_openxr_factory_repair->value()) {
            ImGui::TextWrapped("Opt-in for the validated KTJL DX12 + WMR runtime only. Restart the game to test. OpenVR and the game's DXGI route are unchanged.");
        }
        if (m_enable_hitch_diagnostics->value()) {
            ImGui::TextWrapped("Records recent OpenXR/D3D12 state and writes hitch_snapshot JSON files after large tick gaps.");
        } else {
            ImGui::TextWrapped("Hitch diagnostics are disabled. No hitch ring sampling, JSON dumps, or snapshot writer thread will run.");
        }

        const double min_ = 0.0;
        const double max_ = 25.0;
        ImGui::SliderScalar("Prediction Scale", ImGuiDataType_Double, &m_openxr->prediction_scale, &min_, &max_);

        ImGui::DragFloat4("Raw Left", (float*)&m_raw_projections[0], 0.01f, -100.0f, 100.0f);
        ImGui::DragFloat4("Raw Right", (float*)&m_raw_projections[1], 0.01f, -100.0f, 100.0f);

        const auto left_stick_axis = get_left_stick_axis();
        const auto right_stick_axis = get_right_stick_axis();

        ImGui::DragFloat2("Left Stick", (float*)&left_stick_axis, 0.01f, -1.0f, 1.0f);
        ImGui::DragFloat2("Right Stick", (float*)&right_stick_axis, 0.01f, -1.0f, 1.0f);

        ImGui::TextWrapped("Hardware scheduling: %s", m_has_hw_scheduling ? "Enabled" : "Disabled");
    }

    ImGui::EndGroup();
    //ImGui::EndTable();
}

void VR::on_draw_ui() {
    ZoneScopedN(__FUNCTION__);

    // create VR tree entry in menu (imgui)
    ImGui::PushID("VR");
    ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);
    if (!m_fake_stereo_hook->has_attempted_to_hook_engine() || !m_fake_stereo_hook->has_attempted_to_hook_slate()) {
        std::string adjusted_name = get_name().data();
        adjusted_name += " (Loading...)";

        /*if (!ImGui::CollapsingHeader(adjusted_name.data())) {
            ImGui::PopID();
            return;
        }*/

        ImGui::TextWrapped("Loading...");
    } else {
        /*if (!ImGui::CollapsingHeader(get_name().data())) {
            ImGui::PopID();
            return;
        }*/
    }
    ImGui::PopID();

    auto display_error = [](auto& runtime, std::string dll_name) {
        if (runtime == nullptr || !runtime->error && runtime->loaded) {
            return;
        }

        if (runtime->error && runtime->dll_missing) {
            ImGui::TextWrapped("%s not loaded: %s not found", runtime->name().data(), dll_name.data());
            ImGui::TextWrapped("Please select %s from the loader if you want to use %s", runtime->name().data(), runtime->name().data());
        } else if (runtime->error) {
            ImGui::TextWrapped("%s not loaded: %s", runtime->name().data(), runtime->error->c_str());
        } else {
            ImGui::TextWrapped("%s not loaded: Unknown error", runtime->name().data());
        }

        ImGui::Separator();
    };

    if (!get_runtime()->loaded || get_runtime()->error) {
        display_error(m_openxr, "openxr_loader.dll");
        display_error(m_openvr, "openvr_api.dll");
    }

    if (!get_runtime()->loaded) {
        ImGui::TextWrapped("No runtime loaded.");

        if (ImGui::Button("Attempt to reinitialize")) {
            clean_initialize();
        }

        return;
    }

    if (ImGui::Button("Set Standing Height")) {
        m_standing_origin.y = get_position(0).y;
    }

    ImGui::SameLine();

    if (ImGui::Button("Set Standing Origin")) {
        m_standing_origin = get_position(0);
    }

    ImGui::SameLine();

    if (ImGui::Button("Recenter View")) {
        recenter_view();
    }

    ImGui::SameLine();

     if (ImGui::Button("Recenter Horizon")) {
        recenter_horizon();
    }
	
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    // A prepared instance owns the embedded layer for this process. Only
    // the session switch protocol can safely replace its live XR handles.
    const bool prepared_runtime = quad_attached() && get_runtime()->is_openxr();
    if (prepared_runtime) { ImGui::BeginDisabled(); }
#endif
    if (ImGui::Button("Reinitialize Runtime")) {
        get_runtime()->wants_reinitialize = true;
    }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (prepared_runtime) {
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Restart the game to reinitialize a prepared Quad runtime.");
        }
    }
#endif
}

Vector4f VR::get_position(uint32_t index, bool grip) const {
    return get_transform(index, grip)[3];
}

Vector4f VR::get_velocity(uint32_t index) const {
    if (index >= vr::k_unMaxTrackedDeviceCount) {
        return Vector4f{};
    }

    std::shared_lock _{ get_runtime()->pose_mtx };

    return get_velocity_unsafe(index);
}

Vector4f VR::get_angular_velocity(uint32_t index) const {
    if (index >= vr::k_unMaxTrackedDeviceCount) {
        return Vector4f{};
    }

    std::shared_lock _{ get_runtime()->pose_mtx };

    return get_angular_velocity_unsafe(index);
}

Vector4f VR::get_position_unsafe(uint32_t index) const {
    if (get_runtime()->is_openvr()) {
        if (index >= vr::k_unMaxTrackedDeviceCount) {
            return Vector4f{};
        }

        if (index == vr::k_unTrackedDeviceIndex_Hmd) {
            const auto pose = m_openvr->get_current_hmd_pose();
            auto matrix = Matrix4x4f{ *(Matrix3x4f*)&pose };
            auto result = glm::rowMajor4(matrix)[3];
            result.w = 1.0f;

            return result;
        }

        if (index == get_left_controller_index()) {
            return m_openvr->grip_matrices[VRRuntime::Hand::LEFT][3];
        }

        if (index == get_right_controller_index()) {
            return m_openvr->grip_matrices[VRRuntime::Hand::RIGHT][3];
        }

        auto& pose = get_openvr_poses()[index];
        auto matrix = Matrix4x4f{ *(Matrix3x4f*)&pose.mDeviceToAbsoluteTracking };
        auto result = glm::rowMajor4(matrix)[3];
        result.w = 1.0f;

        return result;
    } else if (get_runtime()->is_openxr()) {
        if (index >= 3) {
            return Vector4f{};
        }

        // HMD position
        if (index == 0 && !m_openxr->stage_views.empty()) {
            const auto vspl = m_openxr->get_current_view_space_location();
            return Vector4f{ *(Vector3f*)&vspl.pose.position, 1.0f };
        } else if (index > 0) {
            if (index == get_left_controller_index()) {
                return m_openxr->grip_matrices[VRRuntime::Hand::LEFT][3];
            } else if (index == get_right_controller_index()) {
                return m_openxr->grip_matrices[VRRuntime::Hand::RIGHT][3];
            }
        }

        return Vector4f{};
    } 

    return Vector4f{};
}

Vector4f VR::get_velocity_unsafe(uint32_t index) const {
    if (get_runtime()->is_openvr()) {
        if (index >= vr::k_unMaxTrackedDeviceCount) {
            return Vector4f{};
        }

        const auto& pose = get_openvr_poses()[index];
        const auto& velocity = pose.vVelocity;

        return Vector4f{ velocity.v[0], velocity.v[1], velocity.v[2], 0.0f };
    } else if (get_runtime()->is_openxr()) {
        if (index >= 3) {
            return Vector4f{};
        }

        // todo: implement HMD velocity
        if (index == 0) {
            return Vector4f{};
        }

        return Vector4f{ *(Vector3f*)&m_openxr->hands[index-1].grip_velocity.linearVelocity, 0.0f };
    }

    return Vector4f{};
}

Vector4f VR::get_angular_velocity_unsafe(uint32_t index) const {
    if (get_runtime()->is_openvr()) {
        if (index >= vr::k_unMaxTrackedDeviceCount) {
            return Vector4f{};
        }

        const auto& pose = get_openvr_poses()[index];
        const auto& angular_velocity = pose.vAngularVelocity;

        return Vector4f{ angular_velocity.v[0], angular_velocity.v[1], angular_velocity.v[2], 0.0f };
    } else if (get_runtime()->is_openxr()) {
        if (index >= 3) {
            return Vector4f{};
        }

        // todo: implement HMD velocity
        if (index == 0) {
            return Vector4f{};
        }
    
        return Vector4f{ *(Vector3f*)&m_openxr->hands[index-1].grip_velocity.angularVelocity, 0.0f };
    }

    return Vector4f{};
}

Matrix4x4f VR::get_hmd_rotation(uint32_t frame_count) const {
    return glm::extractMatrixRotation(get_hmd_transform(frame_count));
}

Matrix4x4f VR::get_hmd_transform(uint32_t frame_count) const {
    ZoneScopedN(__FUNCTION__);

    if (get_runtime()->is_openvr()) {
        std::shared_lock _{ get_runtime()->pose_mtx };

        const auto pose = m_openvr->get_hmd_pose(frame_count);
        const auto matrix = Matrix4x4f{ *(Matrix3x4f*)&pose };
        return glm::rowMajor4(matrix);
    } else if (get_runtime()->is_openxr()) {
        std::shared_lock __{ get_runtime()->eyes_mtx };

        const auto vspl = m_openxr->get_view_space_location(frame_count);
        auto mat = Matrix4x4f{runtimes::OpenXR::to_glm(vspl.pose.orientation)};
        mat[3] = Vector4f{*(Vector3f*)&vspl.pose.position, 1.0f};

        return mat;
    }

    return glm::identity<Matrix4x4f>();
}

Matrix4x4f VR::get_rotation(uint32_t index, bool grip) const {
    return glm::extractMatrixRotation(get_transform(index, grip));
}

Matrix4x4f VR::get_transform(uint32_t index, bool grip) const {
    ZoneScopedN(__FUNCTION__);

    if (get_runtime()->is_openvr()) {
        if (index >= vr::k_unMaxTrackedDeviceCount) {
            return glm::identity<Matrix4x4f>();
        }

        std::shared_lock _{ get_runtime()->pose_mtx };

        if (index == vr::k_unTrackedDeviceIndex_Hmd) {
            const auto pose = m_openvr->get_current_hmd_pose();
            const auto matrix = Matrix4x4f{ *(Matrix3x4f*)&pose };
            return glm::rowMajor4(matrix);
        }

        if (index == get_left_controller_index()) {
            return grip ? m_openvr->grip_matrices[VRRuntime::Hand::LEFT] : m_openvr->aim_matrices[VRRuntime::Hand::LEFT];
        } else if (index == get_right_controller_index()) {
            return grip ? m_openvr->grip_matrices[VRRuntime::Hand::RIGHT] : m_openvr->aim_matrices[VRRuntime::Hand::RIGHT];
        }

        const auto& pose = get_openvr_poses()[index];
        const auto matrix = Matrix4x4f{ *(Matrix3x4f*)&pose.mDeviceToAbsoluteTracking };
        return glm::rowMajor4(matrix);
    } else if (get_runtime()->is_openxr()) {
        // HMD rotation
        if (index == 0 && !m_openxr->stage_views.empty()) {
            const auto vspl = m_openxr->get_current_view_space_location();
            auto mat = Matrix4x4f{runtimes::OpenXR::to_glm(vspl.pose.orientation)};
            mat[3] = Vector4f{*(Vector3f*)&vspl.pose.position, 1.0f};
            return mat;
        } else if (index > 0) {
            if (index == get_left_controller_index()) {
                return grip ? m_openxr->grip_matrices[VRRuntime::Hand::LEFT] : m_openxr->aim_matrices[VRRuntime::Hand::LEFT];
            } else if (index == get_right_controller_index()) {
                return grip ? m_openxr->grip_matrices[VRRuntime::Hand::RIGHT] : m_openxr->aim_matrices[VRRuntime::Hand::RIGHT];
            }
        }
    }

    return glm::identity<Matrix4x4f>();
}

Matrix4x4f VR::get_grip_transform(uint32_t index) const {
    return get_transform(index);
}

Matrix4x4f VR::get_aim_transform(uint32_t index) const {
    return get_transform(index, false);
}

vr::HmdMatrix34_t VR::get_raw_transform(uint32_t index) const {
    if (get_runtime()->is_openvr()) {
        if (index >= vr::k_unMaxTrackedDeviceCount) {
            return vr::HmdMatrix34_t{};
        }

        std::shared_lock _{ get_runtime()->pose_mtx };

        if (index == vr::k_unTrackedDeviceIndex_Hmd) {
            return m_openvr->get_current_hmd_pose();
        }

        auto& pose = get_openvr_poses()[index];
        return pose.mDeviceToAbsoluteTracking;
    } else {
        spdlog::error("VR: get_raw_transform: not implemented for {}", get_runtime()->name());
        return vr::HmdMatrix34_t{};
    }
}

Vector4f VR::get_eye_offset(VRRuntime::Eye eye) const {
    ZoneScopedN(__FUNCTION__);

    if (!is_hmd_active()) {
        return Vector4f{};
    }

    std::shared_lock _{ get_runtime()->eyes_mtx };

    if (eye == VRRuntime::Eye::LEFT) {
        return get_runtime()->eyes[vr::Eye_Left][3];
    }
    
    return get_runtime()->eyes[vr::Eye_Right][3];
}

Vector4f VR::get_current_offset() {
    if (!is_hmd_active()) {
        return Vector4f{};
    }

    std::shared_lock _{ get_runtime()->eyes_mtx };

    if (m_frame_count % 2 == m_left_eye_interval) {
        //return Vector4f{m_eye_distance * -1.0f, 0.0f, 0.0f, 0.0f};
        return get_runtime()->eyes[vr::Eye_Left][3];
    }
    
    return get_runtime()->eyes[vr::Eye_Right][3];
    //return Vector4f{m_eye_distance, 0.0f, 0.0f, 0.0f};
}

Matrix4x4f VR::get_eye_transform(uint32_t index) {
    ZoneScopedN(__FUNCTION__);

    if (!is_hmd_active() || index > 2) {
        return glm::identity<Matrix4x4f>();
    }

    std::shared_lock _{get_runtime()->eyes_mtx};

    return get_runtime()->eyes[index];
}

Matrix4x4f VR::get_current_eye_transform(bool flip) {
    if (!is_hmd_active()) {
        return glm::identity<Matrix4x4f>();
    }

    std::shared_lock _{get_runtime()->eyes_mtx};

    auto mod_count = flip ? m_right_eye_interval : m_left_eye_interval;

    if (m_frame_count % 2 == mod_count) {
        return get_runtime()->eyes[vr::Eye_Left];
    }

    return get_runtime()->eyes[vr::Eye_Right];
}

Matrix4x4f VR::get_projection_matrix(VRRuntime::Eye eye, bool flip) {
    ZoneScopedN(__FUNCTION__);
    const auto player_generation = m_prospi_player_native_ready.load(std::memory_order_acquire)
        ? m_prospi_player_visibility_balanced_generation.load(std::memory_order_acquire) : 0;

    if (!is_hmd_active()) {
        return glm::identity<Matrix4x4f>();
    }

    std::shared_lock _{get_runtime()->eyes_mtx};

    auto out = ((eye == VRRuntime::Eye::LEFT && !flip) || (eye == VRRuntime::Eye::RIGHT && flip))
        ? get_runtime()->projections[(uint32_t)VRRuntime::Eye::LEFT]
        : get_runtime()->projections[(uint32_t)VRRuntime::Eye::RIGHT];

    if (m_match_game_fov->value() && !m_match_game_fov_dolly->value()) {
        const auto m00 = out[0][0];
        if (std::isfinite(m00) && m00 != 0.0f) {
            const auto base_half_fov = std::atan(1.0f / std::abs(m00));
            const auto scale = get_game_fov_scale(base_half_fov);
            if (scale != 1.0f) {
                out[0][0] *= scale;
                out[1][1] *= scale;
            }
        }
    }

    if (player_generation && player_generation == m_prospi_player_visibility_balanced_generation.load(std::memory_order_acquire) &&
        m_prospi_player_visibility_guard_enabled.load(std::memory_order_acquire) &&
        m_prospi_player_visibility_mode.load() == static_cast<uint8_t>(ProSpiPlayerVisibilityMode::BALANCED)) {
        std::unique_lock lock{m_prospi_player_views_mutex, std::try_to_lock};
        if (lock.owns_lock()) {
            const auto index = static_cast<size_t>(eye);
            if (index < 2) {
                // Observe the exact result of the existing projection path. Do
                // not call FOV matching/smoothing a second time from an observer.
                std::memcpy(m_prospi_player_projections[index].data(), &out[0][0], sizeof(uevr::prospi::players::Matrix));
                m_prospi_player_projection_times[index] = steady_clock_ms();
                m_prospi_player_projection_generations[index] = player_generation;
            }
        }
    }
    if (m_prospi_camera_trace.active()) {
        uevr::prospi::trace::Matrix projection{};
        std::memcpy(projection.data(), &out[0][0], sizeof(projection));
        m_prospi_camera_trace.projection(projection, (int32_t)eye, GetCurrentThreadId());
    }
    return out;
}

Matrix4x4f VR::get_current_projection_matrix(bool flip) {
    if (!is_hmd_active()) {
        return glm::identity<Matrix4x4f>();
    }

    std::shared_lock _{get_runtime()->eyes_mtx};

    auto mod_count = flip ? m_right_eye_interval : m_left_eye_interval;

    if (m_frame_count % 2 == mod_count) {
        return get_runtime()->projections[(uint32_t)VRRuntime::Eye::LEFT];
    }

    return get_runtime()->projections[(uint32_t)VRRuntime::Eye::RIGHT];
}

uevr::steam_frame::DigitalInput VR::read_digital_input(vr::VRActionHandle_t action, vr::VRInputValueHandle_t source) const {
    const auto runtime = get_runtime();
    if (!runtime->loaded || action == vr::k_ulInvalidActionHandle) { return {}; }
    if (runtime->is_openvr()) {
        vr::InputDigitalActionData_t data{};
        if (vr::VRInput()->GetDigitalActionData(action, &data, sizeof(data), source) == vr::VRInputError_None) {
            return {data.bActive, data.bState};
        }
    } else if (runtime->is_openxr() && source <= VRRuntime::Hand::RIGHT) {
        const auto xr_action = (XrAction)action;
        if (!m_openxr->action_set.bool_actions.contains(xr_action)) { return {}; }
        XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
        info.action = xr_action;
        info.subactionPath = m_openxr->hands[source].path;
        XrActionStateBoolean data{XR_TYPE_ACTION_STATE_BOOLEAN};
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        auto lease = m_openxr->pilot_input();
        if (!lease) { return {}; }
#endif
        if (xrGetActionStateBoolean(m_openxr->session, &info, &data) == XR_SUCCESS) {
            return {data.isActive == XR_TRUE, data.currentState == XR_TRUE};
        }
    }
    return {};
}

uevr::steam_frame::AnalogInput VR::read_trigger_axis(vr::VRInputValueHandle_t source) const {
    const auto runtime = get_runtime();
    if (!runtime->loaded || m_action_trigger_axis == vr::k_ulInvalidActionHandle) { return {}; }
    if (runtime->is_openvr()) {
        vr::InputAnalogActionData_t data{};
        if (vr::VRInput()->GetAnalogActionData(m_action_trigger_axis, &data, sizeof(data), source) == vr::VRInputError_None) {
            return {data.bActive, data.x};
        }
    } else if (runtime->is_openxr() && source <= VRRuntime::Hand::RIGHT) {
        const auto action = (XrAction)m_action_trigger_axis;
        if (!m_openxr->action_set.float_actions.contains(action)) { return {}; }
        XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
        info.action = action;
        info.subactionPath = m_openxr->hands[source].path;
        XrActionStateFloat data{XR_TYPE_ACTION_STATE_FLOAT};
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        auto lease = m_openxr->pilot_input();
        if (!lease) { return {}; }
#endif
        if (xrGetActionStateFloat(m_openxr->session, &info, &data) == XR_SUCCESS) {
            return {data.isActive == XR_TRUE, data.currentState};
        }
    }
    return {};
}

bool VR::is_gamepad_face_action_active(vr::VRActionHandle_t normal, vr::VRActionHandle_t swapped) const {
    const auto frame_mask = get_runtime()->get_frame_controller_mask();
    const auto swap = m_swap_controllers->value();
    if (frame_mask == 0) { return is_action_active_any_joystick(swap ? swapped : normal); }
    // Frame has all ABXY buttons on one physical hand. Do not exchange their
    // gamepad labels when swapping the sticks, triggers and VR controller roles.
    for (unsigned hand = 0; hand < 2; ++hand) {
        const bool frame = (frame_mask & (1u << hand)) != 0;
        const auto action = uevr::steam_frame::swap_face_actions(frame, swap) ? swapped : normal;
        if (is_action_active(action, hand == 0 ? m_left_joystick : m_right_joystick)) { return true; }
    }
    return false;
}

bool VR::is_native_frame_source(vr::VRInputValueHandle_t source) const {
    const auto frame_mask = get_runtime()->get_frame_controller_mask();
    return ((frame_mask & 1u) != 0 && source == m_left_joystick) ||
        ((frame_mask & 2u) != 0 && source == m_right_joystick);
}

bool VR::is_gamepad_shoulder_pressed(vr::VRInputValueHandle_t source, bool frame_grips_as_bumpers) const {
    const bool frame = is_native_frame_source(source);
    return uevr::steam_frame::shoulder_pressed(frame, is_action_active(m_action_grip, source),
        frame ? read_digital_input(m_action_bumper, source) : uevr::steam_frame::DigitalInput{}, frame_grips_as_bumpers);
}

uint8_t VR::gamepad_trigger_value(vr::VRInputValueHandle_t source, uint8_t existing) const {
    const bool frame = is_native_frame_source(source);
    return uevr::steam_frame::merge_trigger_value(existing, frame, is_action_active(m_action_trigger, source),
        frame ? read_trigger_axis(source) : uevr::steam_frame::AnalogInput{});
}

void VR::apply_frame_gamepad_input(XINPUT_GAMEPAD& gamepad) const {
    const auto frame_mask = get_runtime()->get_frame_controller_mask();
    if (frame_mask == 0) { return; }
    // Menu/View keep their gamepad meanings regardless of the VR hand-swap option.
    for (unsigned hand = 0; hand < 2; ++hand) {
        if ((frame_mask & (1u << hand)) == 0) { continue; }
        const auto source = hand == 0 ? m_left_joystick : m_right_joystick;
        const auto start = read_digital_input(m_action_start_button, source);
        const auto back = read_digital_input(m_action_back_button, source);
        if (start.active && start.pressed) { gamepad.wButtons |= XINPUT_GAMEPAD_START; }
        if (back.active && back.pressed) { gamepad.wButtons |= XINPUT_GAMEPAD_BACK; }
    }
}

std::string VR::get_controller_profile(vr::VRInputValueHandle_t source) const {
    const auto runtime = get_runtime();
    if (!runtime->loaded || (runtime->is_openvr() && source == vr::k_ulInvalidInputValueHandle)) { return {}; }
    if (source == m_left_joystick) { return runtime->frame_controller_profiles.profile(0); }
    if (source == m_right_joystick) { return runtime->frame_controller_profiles.profile(1); }
    return {};
}

const char* VR::get_controller_type(vr::VRInputValueHandle_t source) const {
    const auto runtime = get_runtime();
    if (!runtime->loaded || (runtime->is_openvr() && source == vr::k_ulInvalidInputValueHandle)) { return "unknown"; }
    if (source == m_left_joystick) { return runtime->frame_controller_profiles.type(0); }
    if (source == m_right_joystick) { return runtime->frame_controller_profiles.type(1); }
    return "unknown";
}

uevr::steam_frame::DigitalInput VR::get_action_state(vr::VRActionHandle_t action, vr::VRInputValueHandle_t source) const {
    if ((get_runtime()->is_openvr() && source == vr::k_ulInvalidInputValueHandle) ||
        (source != m_left_joystick && source != m_right_joystick) || action == vr::k_ulInvalidActionHandle ||
        action == m_action_trigger_axis || action == m_action_squeeze || action == m_action_joystick ||
        action == m_action_pose || action == m_action_grip_pose || action == m_action_haptic) { return {}; }
    const auto known = std::any_of(m_action_handles.begin(), m_action_handles.end(),
        [&](const auto& entry) { return entry.second.get() == action; });
    return known ? uevr::steam_frame::validated_digital(read_digital_input(action, source)) : uevr::steam_frame::DigitalInput{};
}

uevr::steam_frame::AnalogInput VR::get_action_axis(vr::VRActionHandle_t action, vr::VRInputValueHandle_t source) const {
    const auto runtime = get_runtime();
    if (!runtime->loaded || (source != m_left_joystick && source != m_right_joystick) ||
        (runtime->is_openvr() && source == vr::k_ulInvalidInputValueHandle) ||
        action == vr::k_ulInvalidActionHandle || (action != m_action_trigger_axis && action != m_action_squeeze)) { return {}; }
    if (runtime->is_openvr()) {
        vr::InputAnalogActionData_t data{};
        if (vr::VRInput()->GetAnalogActionData(action, &data, sizeof(data), source) == vr::VRInputError_None) {
            return uevr::steam_frame::validated_axis({data.bActive, data.x});
        }
    } else if (runtime->is_openxr() && source <= VRRuntime::Hand::RIGHT) {
        const auto xr_action = (XrAction)action;
        if (!m_openxr->action_set.float_actions.contains(xr_action)) { return {}; }
        XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
        info.action = xr_action;
        info.subactionPath = m_openxr->hands[source].path;
        XrActionStateFloat data{XR_TYPE_ACTION_STATE_FLOAT};
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        auto lease = m_openxr->pilot_input();
        if (!lease) { return {}; }
#endif
        if (xrGetActionStateFloat(m_openxr->session, &info, &data) == XR_SUCCESS) {
            return uevr::steam_frame::validated_axis({data.isActive == XR_TRUE, data.currentState});
        }
    }
    return {};
}

bool VR::is_action_active(vr::VRActionHandle_t action, vr::VRInputValueHandle_t source) const {
    ZoneScopedN(__FUNCTION__);

    if (!get_runtime()->loaded) {
        return false;
    }

    if (action == vr::k_ulInvalidActionHandle) {
        return false;
    }
    
    bool active = false;

    if (get_runtime()->is_openvr()) {
        vr::InputDigitalActionData_t data{};
        vr::VRInput()->GetDigitalActionData(action, &data, sizeof(data), source);

        active = data.bActive && data.bState;
    } else if (get_runtime()->is_openxr()) {
        active = m_openxr->is_action_active((XrAction)action, (VRRuntime::Hand)source);
    }

    return active;
}

Vector2f VR::get_joystick_axis(vr::VRInputValueHandle_t handle) const {
    ZoneScopedN(__FUNCTION__);

    if (!get_runtime()->loaded) {
        return Vector2f{};
    }

    if (get_runtime()->is_openvr()) {
        vr::InputAnalogActionData_t data{};
        vr::VRInput()->GetAnalogActionData(m_action_joystick, &data, sizeof(data), handle);

        const auto deadzone = m_joystick_deadzone->value();
        auto out = Vector2f{ data.x, data.y };

        //return glm::length(out) > deadzone ? out : Vector2f{};
        if (glm::abs(out.x) < deadzone) {
            out.x = 0.0f;
        }

        if (glm::abs(out.y) < deadzone) {
            out.y = 0.0f;
        }

        return out;
    } else if (get_runtime()->is_openxr()) {
        // Not using get_left/right_joystick here because it flips the controllers
        if (handle == m_left_joystick) {
            auto out = m_openxr->get_left_stick_axis();
            //return glm::length(out) > m_joystick_deadzone->value() ? out : Vector2f{};
            // okay.. instead of that actually clamp x/y to the proper deadzone
            if (glm::abs(out.x) < m_joystick_deadzone->value()) {
                out.x = 0.0f;
            }

            if (glm::abs(out.y) < m_joystick_deadzone->value()) {
                out.y = 0.0f;
            }

            return out;
        } else if (handle == m_right_joystick) {
            auto out = m_openxr->get_right_stick_axis();
            //return glm::length(out) > m_joystick_deadzone->value() ? out : Vector2f{};

            if (glm::abs(out.x) < m_joystick_deadzone->value()) {
                out.x = 0.0f;
            }

            if (glm::abs(out.y) < m_joystick_deadzone->value()) {
                out.y = 0.0f;
            }

            return out;
        }
    }

    return Vector2f{};
}

Vector2f VR::get_left_stick_axis() const {
    return get_joystick_axis(get_left_joystick());
}

Vector2f VR::get_right_stick_axis() const {
    return get_joystick_axis(get_right_joystick());
}

void VR::trigger_haptic_vibration(float seconds_from_now, float duration, float frequency, float amplitude, vr::VRInputValueHandle_t source) {
    ZoneScopedN(__FUNCTION__);

    if (!get_runtime()->loaded || !is_using_controllers()) {
        return;
    }

    if (get_runtime()->is_openvr()) {
        vr::VRInput()->TriggerHapticVibrationAction(m_action_haptic, seconds_from_now, duration, frequency, amplitude, source);
    } else if (get_runtime()->is_openxr()) {
        m_openxr->trigger_haptic_vibration(duration, frequency, amplitude, (VRRuntime::Hand)source);
    }
}

float VR::get_standing_height() {
    ZoneScopedN(__FUNCTION__);

    std::shared_lock _{ get_runtime()->pose_mtx };

    return m_standing_origin.y;
}

Vector4f VR::get_standing_origin() {
    ZoneScopedN(__FUNCTION__);

    std::shared_lock _{ get_runtime()->pose_mtx };

    return m_standing_origin;
}

void VR::set_standing_origin(const Vector4f& origin) {
    ZoneScopedN(__FUNCTION__);

    std::unique_lock _{ get_runtime()->pose_mtx };
    
    m_standing_origin = origin;
    if (m_compatibility_dispatch_world_locked_movies->value()) { uevr::dispatch_movie::invalidate_presentation(); }
}

glm::quat VR::get_rotation_offset() {
    ZoneScopedN(__FUNCTION__);

    std::shared_lock _{ m_rotation_mtx };

    return m_rotation_offset;
}

void VR::set_rotation_offset(const glm::quat& offset) {
    ZoneScopedN(__FUNCTION__);

    std::unique_lock _{ m_rotation_mtx };

    m_rotation_offset = offset;
}

void VR::recenter_view() {
    ZoneScopedN(__FUNCTION__);

    const auto new_rotation_offset = glm::normalize(glm::inverse(utility::math::flatten(glm::quat{get_rotation(0)})));

    set_rotation_offset(new_rotation_offset);
    if (m_compatibility_dispatch_world_locked_movies->value()) { uevr::dispatch_movie::invalidate_presentation(); }
}

void VR::recenter_horizon() {
    ZoneScopedN(__FUNCTION__);

    const auto new_rotation_offset = glm::normalize(glm::inverse(glm::quat{get_rotation(0)}));

    set_rotation_offset(new_rotation_offset);
    if (m_compatibility_dispatch_world_locked_movies->value()) { uevr::dispatch_movie::invalidate_presentation(); }
}

void VR::gamepad_snapturn(XINPUT_STATE& state) {
    if (!m_snapturn->value()) {
        return;
    }

    if (!is_hmd_active()) {
        return;
    }

    const auto stick_axis = (float)state.Gamepad.sThumbRX / (float)std::numeric_limits<SHORT>::max();

    if (!m_was_snapturn_run_on_input) {
        if (glm::abs(stick_axis) > m_snapturn_joystick_deadzone->value()) {
            m_snapturn_left = stick_axis < 0.0f;
            m_snapturn_on_frame = true;
            m_was_snapturn_run_on_input = true;
            state.Gamepad.sThumbRX = 0;
        }
    } else {
        if (glm::abs(stick_axis) < m_snapturn_joystick_deadzone->value()) {
            m_was_snapturn_run_on_input = false;
        } else {
            state.Gamepad.sThumbRX = 0;
        }
    }
}

void VR::process_snapturn() {
    if (!m_snapturn_on_frame) {
        return;
    }

    const auto engine = sdk::UEngine::get();

    if (engine == nullptr) {
        return;
    }

    const auto world = engine->get_world();

    if (world == nullptr) {
        return;
    }

    if (const auto controller = sdk::UGameplayStatics::get()->get_player_controller(world, 0); controller != nullptr) {
        auto controller_rot = controller->get_control_rotation();
        auto turn_degrees = get_snapturn_angle();
        
        if (m_snapturn_left) {
            turn_degrees = -turn_degrees;
            m_snapturn_left = false;
        }

        controller_rot.y += turn_degrees;
        controller->set_control_rotation(controller_rot);
    }
        
    m_snapturn_on_frame = false;

}

void VR::update_statistics_overlay(sdk::UGameEngine* engine) {
    if (engine == nullptr) {
        return;
    }

    if (m_show_fps_state != m_show_fps->value()) {
        engine->exec(L"stat fps");
        m_show_fps_state = m_show_fps->value();
    }

    if (m_show_statistics_state != m_show_statistics->value()) {
        engine->exec(L"stat unit");
        m_show_statistics_state = m_show_statistics->value();
    }
}

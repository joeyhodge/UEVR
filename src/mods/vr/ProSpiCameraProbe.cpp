#define NOMINMAX
#include <tracy/Tracy.hpp>
#include "ProSpiCameraProbe.hpp"
#include "ProSpiPlayerFocus.hpp"
#include "ProSpiSpectatorSeats.hpp"
#include "ProSpiNativeCameraLayout.hpp"
#include <Windows.h>
#include <sdk/UObjectArray.hpp>
#include <sdk/UClass.hpp>
#include <sdk/FStructProperty.hpp>
#include <sdk/FBoolProperty.hpp>

namespace uevr::prospi::trace {
namespace {
bool type(sdk::FProperty* p, std::wstring_view expected) {
    return p && p->get_class() && p->get_class()->get_name().to_string() == expected;
}
int offset(sdk::UStruct* owner, const wchar_t* name, std::wstring_view expected, int bytes) {
    const auto p = owner->find_property(name);
    if (!type(p, expected)) { return -1; }
    const auto n = p->get_offset();
    return n >= 0 && n + bytes <= owner->get_properties_size() ? n : -1;
}
bool read_memory(uintptr_t source, void* destination, size_t size) {
    SIZE_T copied{};
    return ReadProcessMemory(GetCurrentProcess(), (void*)source, destination, size, &copied) && copied == size;
}
bool native_layout(native::Layout& layout) {
    layout = {};
    const auto base = (uintptr_t)GetModuleHandleW(nullptr);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!native::pointer(base) || !read_memory(base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew <= 0 || dos.e_lfanew > 4096 ||
        !read_memory(base + dos.e_lfanew, &nt, sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return false;
    }
    return native::resolve_layout(read_memory, base, nt.FileHeader.TimeDateStamp, nt.OptionalHeader.SizeOfImage, layout);
}
}
void CameraProbe::reset() noexcept {
    m_identity.reset(); m_class = 0; m_cache = -1; m_last_post = 0; m_previous_post_cut = false;
    m_last_post_session = m_last_post_camera = 0;
    m_native_layout = {}; m_native_attempted = m_native_supported = false;
    m_tv_attempted = m_tv_supported = m_focus_roles = false;
}
std::optional<native::Layout> CameraProbe::validated_native_layout() noexcept {
    if (!m_native_attempted) {
        m_native_attempted = true;
        m_native_supported = native_layout(m_native_layout);
    }
    return m_native_supported ? std::optional{m_native_layout} : std::nullopt;
}
NativeSource CameraProbe::capture_native_view(const native::Layout& layout, uintptr_t pcm) noexcept {
    const auto started = Recorder::clock_ns();
    auto source = native::sample(read_memory, layout, pcm, Recorder::clock_ns());
    source.capture_us = float(Recorder::clock_ns() - started) / 1000.0f;
    return source;
}
NativeSource CameraProbe::capture_native(uintptr_t pcm) noexcept {
    const auto started = Recorder::clock_ns();
    const auto layout = validated_native_layout();
    NativeSource source{};
    if (!layout) { source.status = SourceStatus::unsupported_layout; return source; }
    source = capture_native_view(*layout, pcm);
    source.capture_us = float(Recorder::clock_ns() - started) / 1000.0f;
    return source;
}

unsigned CameraProbe::spectator_park(const native::Layout& layout) noexcept {
    if (!tv_pitching::verify_contract(read_memory,layout,true)) { return matchday::seats::unknown; }
    return matchday::seats::park_id(read_memory,layout);
}

bool CameraProbe::prepare_tv_pitching(const native::Layout& layout) noexcept {
    if (!tv_pitching::match_layout(layout) || !m_native_supported || layout.base != m_native_layout.base ||
        layout.image_size != m_native_layout.image_size) { return false; }
    if (!m_tv_attempted) {
        m_tv_attempted = true;
        m_tv_supported = tv_pitching::verify_contract(read_memory, layout);
        m_focus_roles = m_tv_supported && player_focus::verify_roles(read_memory, layout);
    }
    return m_tv_supported;
}

tv_pitching::Replay CameraProbe::replay_at_cut(const native::Layout& layout, uintptr_t world, unsigned park) const noexcept {
    if (!m_tv_supported || layout.base!=m_native_layout.base || layout.image_size!=m_native_layout.image_size ||
        tv_pitching::match_layout(layout)!=tv_pitching::match_layout(m_native_layout)) { return tv_pitching::Replay::unknown; }
    try {
        const auto header=sdk::UObjectBase::published_header_layout();
        if (!sdk::UObjectBase::has_validated_header_layout() || !header || header->uclass!=0x10 || header->outer!=0x20) {
            return tv_pitching::Replay::unknown;
        }
        return tv_pitching::at_cut(read_memory,layout,world,park,[](uintptr_t object) {
            const auto observed=sdk::observe_uobject(reinterpret_cast<sdk::UObjectBase*>(object));
            return observed && !sdk::object_liveness::rejected(sdk::object_liveness::current_policy(),observed->flags);
        });
    } catch (...) { return tv_pitching::Replay::unknown; }
}

bool CameraProbe::owns_player_focus(const native::Layout& layout, const NativeSource& source, uintptr_t world,
    player_focus::Owner& owner) const noexcept {
    owner = {};
    if (!m_tv_supported || layout.base != m_native_layout.base || layout.image_size != m_native_layout.image_size) {
        return false;
    }
    try {
        const auto header = sdk::UObjectBase::published_header_layout();
        if (!sdk::UObjectBase::has_validated_header_layout() || !header || header->uclass != 0x10 || header->outer != 0x20) {
            return false;
        }
        return player_focus::owns_view(read_memory, layout, source, world, [](uintptr_t object) {
            const auto observed = sdk::observe_uobject(reinterpret_cast<sdk::UObjectBase*>(object));
            return observed && !sdk::object_liveness::rejected(sdk::object_liveness::current_policy(), observed->flags);
        }, m_focus_roles, &owner);
    } catch (...) { return false; }
}

tv_pitching::Evidence CameraProbe::capture_tv_pitching(const native::Layout& layout, const NativeSource& source,
    uintptr_t world, bool expanded) const noexcept {
    if (!m_tv_supported || layout.base != m_native_layout.base || layout.image_size != m_native_layout.image_size) {
        return {tv_pitching::Status::unsupported};
    }
    try {
        const auto header = sdk::UObjectBase::published_header_layout();
        if (!sdk::UObjectBase::has_validated_header_layout() || !header || header->uclass != 0x10 || header->outer != 0x20) {
            return {tv_pitching::Status::unsupported};
        }
        return tv_pitching::observe(read_memory, layout, source, world, [](uintptr_t object) {
            const auto observed = sdk::observe_uobject(reinterpret_cast<sdk::UObjectBase*>(object));
            return observed && !sdk::object_liveness::rejected(sdk::object_liveness::current_policy(), observed->flags);
        }, expanded);
    } catch (...) { return {tv_pitching::Status::replay_unknown}; }
}
bool CameraProbe::resolve(sdk::UObjectBase* pcm) {
    const auto cls = pcm->get_class();
    if (!cls) { return false; }
    if ((uintptr_t)cls == m_class) { return m_cache >= 0; }
    m_cache = -1;
    m_cut = m_target = m_aspect = m_timestamp = -1;
    auto cache = cls->find_property(L"CameraCachePrivate");
    if (!cache) { cache = cls->find_property(L"CameraCache"); }
    if (!type(cache, L"StructProperty")) { return false; }
    const auto structure = ((sdk::FStructProperty*)cache)->get_struct();
    if (!structure) { return false; }
    const auto pov = structure->find_property(L"POV");
    if (!type(pov, L"StructProperty")) { return false; }
    const auto info = ((sdk::FStructProperty*)pov)->get_struct();
    if (!info) { return false; }
    const auto location = offset(info, L"Location", L"StructProperty", 12);
    const auto rotation = offset(info, L"Rotation", L"StructProperty", 12);
    const auto fov = offset(info, L"FOV", L"FloatProperty", 4);
    // Only the float-vector UE4 layout established in the ProSpi dump is accepted.
    const auto lp = (sdk::FStructProperty*)info->find_property(L"Location");
    const auto rp = (sdk::FStructProperty*)info->find_property(L"Rotation");
    if (location < 0 || rotation < 0 || fov < 0 || !lp->get_struct() || !rp->get_struct() ||
        lp->get_struct()->get_properties_size() != 12 || rp->get_struct()->get_properties_size() != 12) { return false; }
    m_location = pov->get_offset() + location;
    m_rotation = pov->get_offset() + rotation;
    m_fov = pov->get_offset() + fov;
    const auto aspect = offset(info, L"AspectRatio", L"FloatProperty", 4);
    m_aspect = aspect >= 0 ? pov->get_offset() + aspect : -1;
    m_timestamp = offset(structure, L"TimeStamp", L"FloatProperty", 4);
    m_cache_bytes = (std::max)({m_location + 12, m_rotation + 12, m_fov + 4, m_aspect + 4, m_timestamp + 4});
    if (m_cache_bytes > 512 || m_cache_bytes > structure->get_properties_size() || cache->get_offset() < 0 ||
        cache->get_offset() + m_cache_bytes > cls->get_properties_size()) { return false; }
    const auto cut = cls->find_property(L"bGameCameraCutThisFrame");
    if (type(cut, L"BoolProperty")) {
        const auto b = (sdk::FBoolProperty*)cut;
        const auto n = b->get_offset() + b->get_byte_offset();
        if (n >= 0 && n < cls->get_properties_size() && b->get_byte_mask() != 0) {
            m_cut = n; m_cut_mask = b->get_byte_mask();
        }
    }
    const auto target = cls->find_property(L"ViewTarget");
    if (type(target, L"StructProperty")) {
        const auto target_struct = ((sdk::FStructProperty*)target)->get_struct();
        if (target_struct) {
            const auto n = offset(target_struct, L"Target", L"ObjectProperty", 8);
            if (n >= 0 && target->get_offset() >= 0 && target->get_offset() + n + 8 <= cls->get_properties_size()) {
                m_target = target->get_offset() + n;
            }
        }
    }
    m_cache = cache->get_offset();
    m_class = (uintptr_t)cls;
    return true;
}
bool CameraProbe::read(Pose& pose, bool& cut_known, bool& cut, uintptr_t& target) const {
    if (!m_identity || m_cache < 0 || !sdk::is_current_object(*m_identity)) { return false; }
    std::array<uint8_t, 512> data{};
    if (!read_memory(m_identity->object + m_cache, data.data(), m_cache_bytes)) { return false; }
    std::memcpy(pose.location.data(), data.data() + m_location, 12);
    std::memcpy(pose.rotation.data(), data.data() + m_rotation, 12);
    std::memcpy(&pose.fov, data.data() + m_fov, 4);
    if (m_aspect >= 0) {
        std::memcpy(&pose.aspect, data.data() + m_aspect, 4);
        pose.aspect_valid = std::isfinite(pose.aspect) && pose.aspect > 0 && pose.aspect < 10;
    }
    if (m_timestamp >= 0) {
        std::memcpy(&pose.cache_timestamp, data.data() + m_timestamp, 4);
        pose.timestamp_valid = std::isfinite(pose.cache_timestamp);
    }
    uint8_t bits{};
    cut_known = m_cut >= 0 && read_memory(m_identity->object + m_cut, &bits, 1);
    cut = cut_known && (bits & m_cut_mask) != 0;
    target = 0;
    if (m_target >= 0) { read_memory(m_identity->object + m_target, &target, 8); }
    pose.valid = finite(pose.location) && finite(pose.rotation);
    return sdk::is_current_object(*m_identity) && valid_pose(pose);
}
bool CameraProbe::capture(sdk::UObjectBase* pcm, Camera& c) noexcept {
    try {
        ZoneScopedN("ProSpi/Camera observation");
        if (!sdk::UObjectBase::has_validated_header_layout()) { return false; }
        const auto observed = sdk::observe_uobject(pcm);
        if (!observed || !sdk::is_current_object(observed->identity)) { return false; }
        m_identity = observed->identity;
        if (!resolve(pcm)) { return false; }
        Pose p{};
        if (!read(p, c.cut_known, c.cut, c.view_target)) { return false; }
        // Keep the original local values used by the assist; additional reads are diagnostics only.
        c.input.aspect = p.aspect; c.input.aspect_valid = p.aspect_valid;
        c.input.cache_timestamp = p.cache_timestamp; c.input.timestamp_valid = p.timestamp_valid;
        return true;
    } catch (...) { reset(); return false; }
}
bool CameraProbe::capture_identity(sdk::UObjectBase* world, sdk::UObjectBase* pcm, shot::Identity& identity) noexcept {
    identity = {};
    try {
        ZoneScopedN("ProSpi/Shot identity");
        Camera c{};
        if (!world || !capture(pcm, c) || !m_identity || m_target < 0) { return false; }
        const auto world_object = sdk::observe_uobject(world);
        if (!world_object || !sdk::is_current_object(world_object->identity)) { return false; }
        const auto object = [](const sdk::object_liveness::Identity& value) {
            return shot::Object{value.object, value.vtable, value.index, value.serial};
        };
        identity.world = object(world_object->identity);
        identity.manager = object(*m_identity);
        if (c.view_target) {
            const auto target = sdk::observe_uobject(reinterpret_cast<sdk::UObjectBase*>(c.view_target));
            if (!target || !sdk::is_current_object(target->identity)) { return false; }
            identity.view_target = object(target->identity);
        }
        uintptr_t target_after{};
        if (!read_memory(m_identity->object + m_target, &target_after, sizeof(target_after)) ||
            target_after != c.view_target || !sdk::is_current_object(*m_identity) ||
            !sdk::is_current_object(world_object->identity)) { return false; }
        identity.cut_known = c.cut_known; identity.cut = c.cut; identity.valid = true;
        return true;
    } catch (...) { identity = {}; return false; }
}
void CameraProbe::post_tick(Recorder& recorder, uint32_t thread) noexcept {
    if (!recorder.active()) { return; }
    const auto now = Recorder::clock_ns();
    if (now - m_last_post < 1'000'000'000 / 120) { return; }
    m_last_post = now;
    try {
        const auto camera = recorder.latest_camera();
        if (!camera || !m_identity || camera->camera.camera_manager != m_identity->object ||
            now < camera->time_ns || now - camera->time_ns > 250'000'000) { return; }
        if (recorder.detail() == Detail::light) {
            if (m_last_post_session == camera->session && m_last_post_camera == camera->camera_sequence) { return; }
            // One post-tick probe per captured transaction, including cut/marker samples.
            m_last_post_session = camera->session; m_last_post_camera = camera->camera_sequence;
        }
        Observation o{};
        uintptr_t target{};
        if (!read(o.cache, o.cut_known, o.cut, target)) { recorder.probe_failed(); return; }
        o.native_source = capture_native(m_identity->object);
        o.source_camera_valid = valid_source(o.native_source);
        if (o.source_camera_valid) { o.source_camera = o.native_source.pose; }
        o.reference_camera = camera->camera_sequence;
        recorder.observation(o, thread);
        if (o.cut_known && o.cut && !m_previous_post_cut) {
            recorder.mark(Marker::automatic, "game cut flag observed after engine tick", thread);
        }
        m_previous_post_cut = o.cut_known && o.cut;
    } catch (...) { recorder.probe_failed(); reset(); }
}
}

#include "../../VR.hpp"

#include "OpenVR.hpp"
#include "../SteamFrameInput.hpp"
#include "utility/PacingRecorder.hpp"
#include <utility/TracyProfiling.hpp>

namespace runtimes {
VRRuntime::Error OpenVR::synchronize_frame(std::optional<uint32_t> frame_count, SyncFrameCallsite callsite) {
    ZoneScopedN("OpenVR/Frame synchronization");
    (void)callsite;

    if (this->got_first_poses && !this->is_hmd_active) {
        return VRRuntime::Error::SUCCESS;
    }

    if (this->frame_synced) {
        return VRRuntime::Error::SUCCESS;
    }

    std::unique_lock _{ this->pose_mtx };
    vr::VRCompositor()->SetTrackingSpace(vr::TrackingUniverseStanding);
    utility::pacing::ScopedEvent pacing_wait{utility::pacing::Stage::wait_poses,
        frame_count ? utility::pacing::Domain::engine : utility::pacing::Domain::unknown, frame_count.value_or(0)};
    pacing_wait.data().callsite = static_cast<uint32_t>(callsite);
    pacing_wait.data().runtime_id = diagnostic_id;
    auto ret = UEVR_TRACY_CALL("OpenVR/WaitGetPoses", vr::VRCompositor()->WaitGetPoses(this->real_render_poses.data(), vr::k_unMaxTrackedDeviceCount, this->real_game_poses.data(), vr::k_unMaxTrackedDeviceCount));
    pacing_wait.finish(static_cast<int32_t>(ret));

    if (ret == vr::VRCompositorError_None) {
        this->got_first_valid_poses = true;
        this->got_first_sync = true;
        this->frame_synced = true;
        this->should_update_eye_matrices = true;
    }
    return (VRRuntime::Error)ret;
}

VRRuntime::Error OpenVR::update_poses(bool from_view_extensions, uint32_t frame_count) {
    ZoneScopedN("OpenVR/Update poses");
    if (!this->ready()) {
        return VRRuntime::Error::SUCCESS;
    }

    std::unique_lock _{ this->pose_mtx };

    const auto& vr = VR::get();
    const auto pitch_offset = vr->get_controller_pitch_offset();

    auto correct_rotation = [pitch_offset](const glm::mat4& mat) {
        if (pitch_offset == 0.0f) {
            return mat;
        }

        const auto rot = glm::extractMatrixRotation(mat);
        const auto rot_corrected = glm::rotate(rot, glm::radians(pitch_offset), glm::vec3{ 1.0f, 0.0f, 0.0f });

        auto new_mat = rot_corrected;
        new_mat[3] = mat[3];

        return new_mat;
    };

    memcpy(this->render_poses.data(), this->real_render_poses.data(), sizeof(this->render_poses));
    
    // Update grip and aim poses independently of render poses
    if (this->pose_action != vr::k_ulInvalidActionHandle && this->grip_pose_action != vr::k_ulInvalidActionHandle && 
        this->left_controller_handle != vr::k_ulInvalidInputValueHandle && this->right_controller_handle != vr::k_ulInvalidInputValueHandle &&
        this->left_controller_index != vr::k_unTrackedDeviceIndexInvalid && this->right_controller_index != vr::k_unTrackedDeviceIndexInvalid) 
    {
        vr::InputPoseActionData_t left_aim_pose_data{};
        vr::InputPoseActionData_t right_aim_pose_data{};
        vr::InputPoseActionData_t left_grip_pose_data{};
        vr::InputPoseActionData_t right_grip_pose_data{};

        const auto res1_aim = vr::VRInput()->GetPoseActionDataForNextFrame(this->pose_action, vr::TrackingUniverseStanding, &left_aim_pose_data, sizeof(left_aim_pose_data), this->left_controller_handle);
        const auto res2_aim = vr::VRInput()->GetPoseActionDataForNextFrame(this->pose_action, vr::TrackingUniverseStanding, &right_aim_pose_data, sizeof(right_aim_pose_data), this->right_controller_handle);
        const auto res1_grip = vr::VRInput()->GetPoseActionDataForNextFrame(this->grip_pose_action, vr::TrackingUniverseStanding, &left_grip_pose_data, sizeof(left_grip_pose_data), this->left_controller_handle);
        const auto res2_grip = vr::VRInput()->GetPoseActionDataForNextFrame(this->grip_pose_action, vr::TrackingUniverseStanding, &right_grip_pose_data, sizeof(right_grip_pose_data), this->right_controller_handle);


        if (this->left_controller_index < this->render_poses.size()) {
            if (res1_aim == vr::VRInputError_None) {
                const auto matrix = Matrix4x4f{ *(Matrix3x4f*)&left_aim_pose_data.pose.mDeviceToAbsoluteTracking };
                this->aim_matrices[VRRuntime::Hand::LEFT] = correct_rotation(glm::rowMajor4(matrix));
            } else {
                const auto matrix = Matrix4x4f{ *(Matrix3x4f*)&this->render_poses[this->left_controller_index].mDeviceToAbsoluteTracking.m };
                this->aim_matrices[VRRuntime::Hand::LEFT] = correct_rotation(glm::rowMajor4(matrix));
            }

            if (res1_grip == vr::VRInputError_None) {
                const auto matrix = Matrix4x4f{ *(Matrix3x4f*)&left_grip_pose_data.pose.mDeviceToAbsoluteTracking };
                this->grip_matrices[VRRuntime::Hand::LEFT] = correct_rotation(glm::rowMajor4(matrix));
            } else {
                const auto matrix = Matrix4x4f{ *(Matrix3x4f*)&this->render_poses[this->left_controller_index].mDeviceToAbsoluteTracking.m };
                this->grip_matrices[VRRuntime::Hand::LEFT] = correct_rotation(glm::rowMajor4(matrix));
            }
        }

        if (this->right_controller_index < this->render_poses.size()) {
            if (res2_aim == vr::VRInputError_None) {
                const auto matrix = Matrix4x4f{ *(Matrix3x4f*)&right_aim_pose_data.pose.mDeviceToAbsoluteTracking };
                this->aim_matrices[VRRuntime::Hand::RIGHT] = correct_rotation(glm::rowMajor4(matrix));
            } else {
                const auto matrix = Matrix4x4f{ *(Matrix3x4f*)&this->render_poses[this->right_controller_index].mDeviceToAbsoluteTracking.m };
                this->aim_matrices[VRRuntime::Hand::RIGHT] = correct_rotation(glm::rowMajor4(matrix));
            }

            if (res2_grip == vr::VRInputError_None) {
                const auto matrix = Matrix4x4f{ *(Matrix3x4f*)&right_grip_pose_data.pose.mDeviceToAbsoluteTracking };
                this->grip_matrices[VRRuntime::Hand::RIGHT] = correct_rotation(glm::rowMajor4(matrix));
            } else {
                const auto matrix = Matrix4x4f{ *(Matrix3x4f*)&this->render_poses[this->right_controller_index].mDeviceToAbsoluteTracking.m };
                this->grip_matrices[VRRuntime::Hand::RIGHT] = correct_rotation(glm::rowMajor4(matrix));
            }
        }
    } else if (left_controller_index < this->render_poses.size() && right_controller_index < this->render_poses.size()) {
        const auto left_matrix = Matrix4x4f{ *(Matrix3x4f*)&this->render_poses[this->left_controller_index].mDeviceToAbsoluteTracking.m };
        const auto right_matrix = Matrix4x4f{ *(Matrix3x4f*)&this->render_poses[this->right_controller_index].mDeviceToAbsoluteTracking.m };

        this->grip_matrices[VRRuntime::Hand::LEFT] = correct_rotation(glm::rowMajor4(left_matrix));
        this->grip_matrices[VRRuntime::Hand::RIGHT] = correct_rotation(glm::rowMajor4(right_matrix));
    }

    bool should_enqueue = false;
    if (frame_count == 0) {
        frame_count = ++this->internal_frame_count;
        should_enqueue = true;
    } else {
        this->internal_frame_count = frame_count;
    }

    const auto& hmd_pose = this->render_poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
    this->pose_queue[frame_count % this->pose_queue.size()] = hmd_pose;
    const auto& tracked = this->render_poses[vr::k_unTrackedDeviceIndex_Hmd];
    pose_tags.publish(frame_count, tracked.bPoseIsValid && tracked.bDeviceIsConnected &&
        this->got_first_valid_poses);
    
    if (should_enqueue) {
        enqueue_render_poses_unsafe(frame_count); // because we've already locked the mutexes.
    }

    this->needs_pose_update = false;
    return VRRuntime::Error::SUCCESS;
}

VRRuntime::Error OpenVR::update_render_target_size() {
    uint32_t width{}, height{};
    this->hmd->GetRecommendedRenderTargetSize(&width, &height);
    std::unique_lock lock{eyes_mtx};
    this->w = width;
    this->h = height;

    return VRRuntime::Error::SUCCESS;
}

uint32_t OpenVR::get_width() const {
    return this->w * eye_width_adjustment;
}

uint32_t OpenVR::get_height() const {
    return this->h * eye_height_adjustment;
}

VRRuntime::Error OpenVR::consume_events(std::function<void(void*)> callback) {
    // Process OpenVR events
    vr::VREvent_t event{};
    while (this->hmd->PollNextEvent(&event, sizeof(event))) {
        if (callback) {
            callback(&event);
        }

        switch ((vr::EVREventType)event.eventType) {
            case vr::VREvent_TrackedDeviceActivated:
            case vr::VREvent_TrackedDeviceDeactivated:
            case vr::VREvent_TrackedDeviceUpdated:
            case vr::VREvent_TrackedDeviceRoleChanged:
            case vr::VREvent_Input_BindingLoadSuccessful:
            case vr::VREvent_Input_BindingsUpdated: {
                this->frame_controller_profiles.invalidate();
            } break;
            case vr::VREvent_PropertyChanged: {
                if (event.data.property.prop == vr::Prop_ControllerType_String) {
                    this->frame_controller_profiles.invalidate();
                }
            } break;
            // Detect whether video settings changed
            case vr::VREvent_SteamVRSectionSettingChanged: {
                spdlog::info("VR: VREvent_SteamVRSectionSettingChanged");
                update_render_target_size();
            } break;

            // Detect whether SteamVR reset the standing/seated pose
            case vr::VREvent_SeatedZeroPoseReset: [[fallthrough]];
            case vr::VREvent_StandingZeroPoseReset: {
                spdlog::info("VR: VREvent_SeatedZeroPoseReset");
                this->wants_reset_origin = true;
                std::unique_lock lock{pose_mtx};
                pose_tags.reset();
            } break;

            case vr::VREvent_DashboardActivated: {
                this->handle_pause = true;
            } break;

            default:
                // don't spam logs with SVR events that we won't handle here
                break;
        }
    }

    return VRRuntime::Error::SUCCESS;
}

VRRuntime::Error OpenVR::update_matrices(float nearz, float farz) {
    // exit immediately if we've updated the eye matrices since the last frame sync, so we only do this
    // operation once per sync
    if (!this->should_update_eye_matrices) {
        return VRRuntime::Error::SUCCESS;
    }

    // always update the pose:
    std::unique_lock __{ this->eyes_mtx };
    const auto local_left = this->hmd->GetEyeToHeadTransform(vr::Eye_Left);
    const auto local_right = this->hmd->GetEyeToHeadTransform(vr::Eye_Right);

    this->eyes[vr::Eye_Left] = glm::rowMajor4(Matrix4x4f{ *(Matrix3x4f*)&local_left } );
    this->eyes[vr::Eye_Right] = glm::rowMajor4(Matrix4x4f{ *(Matrix3x4f*)&local_right } );

    auto get_mat = [&](vr::EVREye eye) {
        const auto& vr = VR::get();
        std::array<float, 4> tan_half_fov{};

        if (vr->get_horizontal_projection_override() == VR::HORIZONTAL_PROJECTION_OVERRIDE::HORIZONTAL_SYMMETRIC) {
            tan_half_fov[0] = std::max(std::max(-this->raw_projections[0][0], this->raw_projections[0][1]),
                                       std::max(-this->raw_projections[1][0], this->raw_projections[1][1]));
            tan_half_fov[1] = -tan_half_fov[0];
        } else if (vr->get_horizontal_projection_override() == VR::HORIZONTAL_PROJECTION_OVERRIDE::HORIZONTAL_MIRROR) {
            const auto max_outer = std::max(-this->raw_projections[0][0], this->raw_projections[1][1]);
            const auto max_inner = std::max(this->raw_projections[0][1], -this->raw_projections[1][0]);
            tan_half_fov[0] = eye == 0 ? max_outer : max_inner;
            tan_half_fov[1] = eye == 0 ? -max_inner : -max_outer;
        } else {
            tan_half_fov[0] = -this->raw_projections[eye][0];
            tan_half_fov[1] = -this->raw_projections[eye][1];
        }

        if (vr->get_vertical_projection_override() == VR::VERTICAL_PROJECTION_OVERRIDE::VERTICAL_SYMMETRIC) {
            tan_half_fov[2] = std::max(std::max(-this->raw_projections[0][2], this->raw_projections[0][3]),
                                       std::max(-this->raw_projections[1][2], this->raw_projections[1][3]));
            tan_half_fov[3] = -tan_half_fov[2];
        } else if (vr->get_vertical_projection_override() == VR::VERTICAL_PROJECTION_OVERRIDE::VERTICAL_MATCHED) {

            tan_half_fov[2] = std::max(-this->raw_projections[0][2], -this->raw_projections[1][2]);
            tan_half_fov[3] = -std::max(this->raw_projections[0][3], this->raw_projections[1][3]);
        } else {
            tan_half_fov[2] = -this->raw_projections[eye][2];
            tan_half_fov[3] = -this->raw_projections[eye][3];
        }
        view_bounds[eye][0] = 0.5f + 0.5f * this->raw_projections[eye][0] / tan_half_fov[0];
        view_bounds[eye][1] = 0.5f - 0.5f * this->raw_projections[eye][1] / tan_half_fov[1];
        // note the swapped up / down indices from the raw projection values:
        view_bounds[eye][2] = 0.5f + 0.5f * this->raw_projections[eye][3] / tan_half_fov[3];
        view_bounds[eye][3] = 0.5f - 0.5f * this->raw_projections[eye][2] / tan_half_fov[2];

        // if we've derived the right eye, we have up to date view bounds for both so adjust the render target if necessary
        if (eye == 1) {
            if (vr->should_grow_rectangle_for_projection_cropping()) {
                eye_width_adjustment = 1 / std::max(view_bounds[0][1] - view_bounds[0][0], view_bounds[1][1] - view_bounds[1][0]);
                eye_height_adjustment = 1 / std::max(view_bounds[0][3] - view_bounds[0][2], view_bounds[1][3] - view_bounds[1][2]);
            } else {
                eye_width_adjustment = 1;
                eye_height_adjustment = 1;
            }
            SPDLOG_INFO("Eye texture proportion scale: {} by {}", eye_width_adjustment, eye_height_adjustment);
        }

        const auto left =   tan_half_fov[0];
        const auto right =  tan_half_fov[1];
        const auto top =    tan_half_fov[2];
        const auto bottom = tan_half_fov[3];

        // signs : at this point we expect right [1] and bottom [3] to be negative
        SPDLOG_INFO("Original FOV for {} eye: {}, {}, {}, {}", eye == 0 ? "left" : "right", -this->raw_projections[eye][0], -this->raw_projections[eye][1],
                                                                                            -this->raw_projections[eye][2], -this->raw_projections[eye][3]);
        SPDLOG_INFO("Derived FOV for {} eye:  {}, {}, {}, {}",  eye == 0 ? "left" : "right", left, right, top, bottom);
        SPDLOG_INFO("Derived texture bounds {} eye: {}, {}, {}, {}", eye == 0 ? "left" : "right", view_bounds[eye][0], view_bounds[eye][1], view_bounds[eye][2], view_bounds[eye][3]);
        float sum_rl = (left + right);
        float sum_tb = (top + bottom);
        float inv_rl = (1.0f / (left - right));
        float inv_tb = (1.0f / (top - bottom));

        return Matrix4x4f {
            (2.0f * inv_rl), 0.0f, 0.0f, 0.0f,
            0.0f, (2.0f * inv_tb), 0.0f, 0.0f,
            (sum_rl * inv_rl), (sum_tb * inv_tb), 0.0f, 1.0f,
            0.0f, 0.0f, nearz, 0.0f
        };
    };
    // if we've not yet derived an eye projection matrix, or we've changed the projection, derive it here
    // Hacky way to check for an uninitialised eye matrix - is there something better, is this necessary?
    if (this->should_recalculate_eye_projections || this->last_eye_matrix_nearz != nearz || this->projections[vr::Eye_Left][2][3] == 0) {
        this->hmd->GetProjectionRaw(vr::Eye_Left, &this->raw_projections[vr::Eye_Left][0], &this->raw_projections[vr::Eye_Left][1], &this->raw_projections[vr::Eye_Left][2], &this->raw_projections[vr::Eye_Left][3]);
        this->hmd->GetProjectionRaw(vr::Eye_Right, &this->raw_projections[vr::Eye_Right][0], &this->raw_projections[vr::Eye_Right][1], &this->raw_projections[vr::Eye_Right][2], &this->raw_projections[vr::Eye_Right][3]);
        this->projections[vr::Eye_Left] = get_mat(vr::Eye_Left);
        this->projections[vr::Eye_Right] = get_mat(vr::Eye_Right);
        this->should_recalculate_eye_projections = false;
        this->last_eye_matrix_nearz = nearz;
    }
    // don't allow the eye matrices to be derived again until after the next frame sync
    this->should_update_eye_matrices = false;
    return VRRuntime::Error::SUCCESS;
}

void OpenVR::refresh_frame_controller_types() {
    const auto snapshot = this->frame_controller_profiles.begin_refresh();
    if (!this->hmd || !this->loaded || !snapshot) { return; }
    const auto now = std::chrono::steady_clock::now();
    if (now - this->last_frame_controller_refresh < std::chrono::milliseconds{250}) { return; }
    this->last_frame_controller_refresh = now;

    uint8_t mask{};
    bool retry{};
    std::array<std::string, 2> profiles;
    for (unsigned hand = 0; hand < 2; ++hand) {
        const auto role = hand == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand;
        const auto device = this->hmd->GetTrackedDeviceIndexForControllerRole(role);
        if (device == vr::k_unTrackedDeviceIndexInvalid || !this->hmd->IsTrackedDeviceConnected(device)) { continue; }
        std::array<char, 128> type{};
        vr::ETrackedPropertyError error{};
        const auto length = this->hmd->GetStringTrackedDeviceProperty(device,
            vr::Prop_ControllerType_String, type.data(), static_cast<uint32_t>(type.size()), &error);
        if (error == vr::TrackedProp_UnknownProperty || error == vr::TrackedProp_ValueNotProvidedByDevice ||
            error == vr::TrackedProp_BufferTooSmall) { continue; }
        if (error != vr::TrackedProp_Success || length == 0 || length > type.size()) { retry = true; continue; }
        if (type[length - 1] == '\0') {
            profiles[hand].assign(type.data(), length - 1);
            if (uevr::steam_frame::is_frame_controller(profiles[hand])) {
                mask |= static_cast<uint8_t>(1u << hand);
            }
        }
    }
    this->frame_controller_profiles.publish(*snapshot, mask, retry, std::move(profiles));
}

void OpenVR::destroy() {
    this->frame_controller_profiles.invalidate();
    if (this->loaded) {
        vr::VR_Shutdown();
    }
}

void  OpenVR::enqueue_render_poses(uint32_t frame_count) {
    std::unique_lock _{ this->pose_mtx };
    enqueue_render_poses_unsafe(frame_count);
}

void OpenVR::enqueue_render_poses_unsafe(uint32_t frame_count) {
    this->internal_render_frame_count = frame_count;
    this->has_render_frame_count = true;
}

vr::HmdMatrix34_t OpenVR::get_pose_for_submit() {
    std::unique_lock _{ this->pose_mtx };

    const auto frame_count = has_render_frame_count ? internal_render_frame_count : internal_frame_count;
    const auto out = get_hmd_pose(frame_count);

    this->has_render_frame_count = false;

    return out;
}

std::optional<uevr::openvr_pose::Snapshot> OpenVR::exact_pose_unsafe(uint32_t frame) const {
    if (!pose_tags.contains(frame)) { return {}; }
    uevr::openvr_pose::Snapshot result{get_hmd_pose(frame), diagnostic_id, pose_tags.epoch, frame};
    return result.valid() ? std::optional{result} : std::nullopt;
}

std::optional<uevr::openvr_pose::Snapshot> OpenVR::exact_pose(uint32_t frame) {
    std::shared_lock lock{pose_mtx, std::try_to_lock};
    return lock ? exact_pose_unsafe(frame) : std::nullopt;
}

static void read_stereo_optics(const OpenVR& runtime, uevr::openvr_pose::StereoSnapshot& result) {
    result.width = runtime.get_width();
    result.height = runtime.get_height();
    for (size_t i = 0; i < 2; ++i) {
        const auto& b = runtime.view_bounds[i];
        const auto& p = runtime.projections[i];
        result.bounds[i] = {b[0], b[2], b[1], b[3]};
        result.lens[i] = {p[0][0], p[1][1], p[2][0], p[2][1]};
        if (p[2][3] != 1.0f) { result.lens[i][0] = 0; }
    }
}

std::optional<uevr::openvr_pose::StereoSnapshot> OpenVR::stereo_snapshot_unsafe(uint32_t frame) const {
    const auto pose = exact_pose_unsafe(frame);
    std::shared_lock optics{eyes_mtx, std::try_to_lock};
    if (!pose || !optics) { return {}; }
    uevr::openvr_pose::StereoSnapshot result{};
    result.pose = *pose;
    read_stereo_optics(*this, result);
    return result.valid() ? std::optional{result} : std::nullopt;
}

bool OpenVR::snapshot_current(const uevr::openvr_pose::StereoSnapshot& snapshot) const {
    std::shared_lock pose{pose_mtx, std::try_to_lock};
    std::shared_lock optics{eyes_mtx, std::defer_lock};
    if (!pose || snapshot.pose.runtime != diagnostic_id || snapshot.pose.epoch != pose_tags.epoch ||
        !ready() || !snapshot.valid() || !optics.try_lock()) { return false; }
    uevr::openvr_pose::StereoSnapshot current{};
    read_stereo_optics(*this, current);
    return current.same_optics(snapshot);
}

bool OpenVR::enqueue_exact_render_poses(uint32_t frame, uint64_t epoch) {
    std::unique_lock lock{pose_mtx, std::try_to_lock};
    if (!lock || pose_tags.epoch != epoch || !exact_pose_unsafe(frame)) { return false; }
    enqueue_render_poses_unsafe(frame);
    return true;
}

void OpenVR::clone_render_pose_unsafe(uint32_t from, uint32_t to) {
    pose_queue[to % pose_queue.size()] = pose_queue[from % pose_queue.size()];
    pose_tags.clone(from, to);
}

}


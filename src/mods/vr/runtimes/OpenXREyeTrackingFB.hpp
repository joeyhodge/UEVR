#pragma once

// Quad View: XR_FB_eye_tracking_social, a fallback gaze source for runtimes
// that do not offer XR_EXT_eye_gaze_interaction (Meta Quest Pro on Meta's own
// PC runtime over Link / Air Link). It gives one gaze pose per eye.
//
// The OpenXR headers bundled with UEVR (1.0.22) predate the extension, so the
// few declarations needed are copied here from the Khronos registry header,
// guarded so that a newer bundled header takes precedence.

#include <openxr/openxr.h>

#ifndef XR_FB_eye_tracking_social
#define XR_FB_eye_tracking_social 1
XR_DEFINE_HANDLE(XrEyeTrackerFB)
#define XR_FB_eye_tracking_social_SPEC_VERSION 1
#define XR_FB_EYE_TRACKING_SOCIAL_EXTENSION_NAME "XR_FB_eye_tracking_social"

typedef enum XrEyePositionFB {
    XR_EYE_POSITION_LEFT_FB = 0,
    XR_EYE_POSITION_RIGHT_FB = 1,
    XR_EYE_POSITION_COUNT_FB = 2,
    XR_EYE_POSITION_MAX_ENUM_FB = 0x7FFFFFFF
} XrEyePositionFB;

typedef struct XrEyeGazeFB {
    XrBool32 isValid;
    XrPosef gazePose;
    float gazeConfidence;
} XrEyeGazeFB;

typedef struct XrEyeTrackerCreateInfoFB {
    XrStructureType type;
    const void* XR_MAY_ALIAS next;
} XrEyeTrackerCreateInfoFB;

typedef struct XrEyeGazesInfoFB {
    XrStructureType type;
    const void* XR_MAY_ALIAS next;
    XrSpace baseSpace;
    XrTime time;
} XrEyeGazesInfoFB;

// Extends XrSystemProperties.
typedef struct XrSystemEyeTrackingPropertiesFB {
    XrStructureType type;
    void* XR_MAY_ALIAS next;
    XrBool32 supportsEyeTracking;
} XrSystemEyeTrackingPropertiesFB;

typedef struct XrEyeGazesFB {
    XrStructureType type;
    void* XR_MAY_ALIAS next;
    XrEyeGazeFB gaze[XR_EYE_POSITION_COUNT_FB];
    XrTime time;
} XrEyeGazesFB;

typedef XrResult (XRAPI_PTR *PFN_xrCreateEyeTrackerFB)(XrSession session, const XrEyeTrackerCreateInfoFB* createInfo, XrEyeTrackerFB* eyeTracker);
typedef XrResult (XRAPI_PTR *PFN_xrDestroyEyeTrackerFB)(XrEyeTrackerFB eyeTracker);
typedef XrResult (XRAPI_PTR *PFN_xrGetEyeGazesFB)(XrEyeTrackerFB eyeTracker, const XrEyeGazesInfoFB* gazeInfo, XrEyeGazesFB* eyeGazes);

static constexpr XrStructureType XR_TYPE_EYE_TRACKER_CREATE_INFO_FB = (XrStructureType)1000202001;
static constexpr XrStructureType XR_TYPE_EYE_GAZES_INFO_FB = (XrStructureType)1000202002;
static constexpr XrStructureType XR_TYPE_EYE_GAZES_FB = (XrStructureType)1000202003;
static constexpr XrStructureType XR_TYPE_SYSTEM_EYE_TRACKING_PROPERTIES_FB = (XrStructureType)1000202004;
#endif

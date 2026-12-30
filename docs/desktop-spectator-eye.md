# Desktop Spectator Eye

In **VR > Runtime**, enable **Desktop Spectator View** and choose **Desktop
Spectator Eye**. **Full** and **Scene Only** still control which layers the
desktop shows; the eye selector only changes the scene source.

- **Auto** (default) keeps the existing selection. The centered desktop crop
  stays inside the selected eye, even when that eye is wider than the window.
- **Left** and **Right** select an eye from a validated packed Native Stereo
  scene. With Native Stereo Fix, **Right** uses its separate current-frame
  capture, not the packed scene's possibly empty right half.
- Warming-up or unverified capture (including incompatible color views), Synced Sequential/AFR, special
  single-view sources and 2D Screen Mode keep the existing mirror policy.
  No change is made to HMD eye selection, poses, capture activation or UI.

The per-profile integer is `VR_DesktopSpectatorEye` (`0` Auto, `1` Left, `2`
Right). Existing profiles default to Auto without changing the spectator
view or content settings.

## Runtime check

In Satisfactory, keep Native Stereo Fix, Same Pass and Preserve Secondary Pass
enabled. On a stable 3D scene with near geometry, switch Auto, Left and Right.
Check the perspective on the monitor and confirm both HMD eyes and the HUD
stay unchanged. Repeat with Scene Only, Native Fix disabled, and a resized
desktop window. Also verify injection and a scene transition with Right
already saved: the desktop should fall back while the capture is unavailable
and switch to the actual right eye when the frame packet is valid.

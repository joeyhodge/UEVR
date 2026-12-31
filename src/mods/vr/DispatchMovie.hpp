#pragma once

#include "DispatchMoviePolicy.hpp"
#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <optional>

namespace sdk { class UObject; }
namespace uevr::dispatch_movie {
struct Frame {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D12Resource> texture12;
    uint64_t epoch{}, sampled_ms{};
    uint32_t width{}, height{};
    uintptr_t rhi{}, resource12{};
};
void update(Scope scope, sdk::UObject* world);
std::optional<Frame> read();
bool current(const Frame& frame);
bool handoff_current(uint64_t submitted_epoch, uint64_t submitted_ms);
uint64_t invalidate_presentation() noexcept;
uint64_t presentation_revision() noexcept;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
// PresentInternal tail-calls DXGI. Its installed observer adds a stack frame.
uintptr_t engine_present_caller(IDXGISwapChain* swapchain) noexcept;
#endif
// Only succeeds on the engine's post-flush Present thread, on its own queue.
std::optional<D3D12_RESOURCE_STATES> source_state(const Frame&, ID3D12Device*, ID3D12CommandQueue*, IDXGISwapChain*);
void note_submission(bool requested, bool presented);
void shutdown();
const char* status();
}

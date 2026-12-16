/*
 * Ported from Luma 1 (https://github.com/Filoppi/Luma-Framework, Filoppi and contributors), game mod
 * "Batman The Telltale Series" (Amir Tarbiyat), files motion_vectors.h and the motion vector parts of main.cpp. The method is unchanged.
 */

// The mod's own motion vectors (plan phase 7), the only source in every title: no code here reads a game motion vector texture.
//
// The method (Batman's, title agnostic; the per title differences are the table in mv_layouts.hpp):
//   1. mv_constant_capture.hpp shadows every vertex shader constant buffer write and records the vertex constants of each scene draw, matched
//      to the same draw of the last frame (key: vertex shader, vertex and index buffers with offsets, occurrence index).
//   2. The skinning compute shader's output buffer is copied before each dispatch, so the previous skinned vertices exist.
//   3. Every opaque scene draw (RT0 at the output size, single sampled, depth test on, before the scene end shader) is replaced by one draw
//      with patched shaders (mv_patch.hpp): the vertex shader runs twice (this frame's constants, then the previous frame's from cb10-cb13
//      and the previous position input), and the pixel shader writes the UV delta, unjittered, to an extra target at RT slot 4: the mod's
//      R16G16_FLOAT texture, cleared to a sentinel at the first scene draw. The game's own outputs are unchanged.
//   4. Pixels no draw wrote (sky, refused or blended only) are filled by reprojecting the scene depth with the captured camera
//      (mv_fill.cs_5_0.hlsl). The consumer calls Fill() before it reads the vectors.
//   5. Jitter: a consumer asks for Halton phases (SetJitterPhases); every scene draw's viewport is then shifted by that frame's sub pixel
//      offset (the motion vectors stay unjittered).
//
// On when [renodx-telltale-dev] MotionVectors=1, or DLAA is available or wanted (dlaa_switch.hpp, so the DLAA setting works live); one rule, in Use. A title without a
// layout (Walking Dead) logs once and stays inactive.
//
// The consumer (dlaa.hpp) runs on the render thread, in this order at its hook point (after the scene draws):
//   motion_vectors::Active()                       whether the system runs at all
//   motion_vectors::SetJitterPhases(8)             once, to ask for jitter (0 turns it off); takes effect from the next frame
//   motion_vectors::Fill(context)                  at the hook, before reading the vectors; the caller restores its compute and output state
//   motion_vectors::GetFrameData()                 vectors texture and view, jitter, matrices, reset flag
//   motion_vectors::GetSceneDepth()                the depth resource of the scene draws (R32G8X24 typeless on Batman)
//
// Wiring: call telltale::motion_vectors::Use(fdw_reason) in DllMain right after telltale::ui::Use(fdw_reason) and before
// renodx::mods::shader::Use (its draw callbacks need utils::command_action, which mods::shader::Use attaches). Its pipeline init callback
// sees the bytecode after the light cap and recipe patches (the create callbacks run before any init), so the patched pixel shaders keep
// the lifted light cap.

#pragma once

#include <d3d11_1.h>
#include <wrl/client.h>

#include <embed/shaders.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <include/reshade.hpp>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../../utils/command_action.hpp"
#include "../../utils/pipeline.hpp"
#include "../../utils/state.hpp"
#include "./mv_constant_capture.hpp"
#include "./dlaa_switch.hpp"
#include "./mv_layouts.hpp"
#include "./mv_patch.hpp"
#include "./title.hpp"

namespace telltale::motion_vectors {

// What a consumer reads per frame. Matrices are row-vector, as the game's constant rows: clip = float4(x, y, z, 1) * M.
struct FrameData {
  // Scene draws wrote vectors this frame
  bool valid = false;
  // Fill() ran this frame, so no sentinel is left in the vectors
  bool filled = false;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> vectors;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> vectors_view;
  uint32_t width = 0;
  uint32_t height = 0;
  // Sub pixel offset this frame's scene draws were shifted by, in [-0.5, 0.5] (0 without jitter), added to the viewport top left
  std::array<float, 2> jitter_pixels = {};
  // The camera's view projection (cb0 rows of the scene draws) this frame and the previous one, and current clip to previous clip
  bool matrices_valid = false;
  std::array<float, 16> view_projection = {};
  std::array<float, 16> previous_view_projection = {};
  std::array<float, 16> clip_to_previous_clip = {};
  // The history must be dropped: first frame with vectors, a gap, a resolution change, or most draws lost their previous constants
  bool reset = false;
  uint32_t frame_index = 0;
};

namespace internal {

namespace command_action = renodx::utils::command_action;

constexpr const char* CONFIG_SECTION = "renodx-telltale-dev";
constexpr const char* CONFIG_KEY = "MotionVectors";
// The vertex input slot of the previous position (the added input element reads it)
constexpr UINT PREVIOUS_POSITION_INPUT_SLOT = 15;
// A constant buffer's size limit (4096 constants of 16 bytes)
constexpr UINT MAX_CONSTANT_BYTES = 4096 * 16;
constexpr UINT VERTEX_SLOTS = mv_capture::VERTEX_SLOTS;
// The target is cleared to this at the frame's first scene draw: pixels no draw wrote keep it, and Fill() replaces it
constexpr float SENTINEL = 65504.f;
// Frames of no scene draw after which the history is reset, and frames a skinning buffer may go undispatched before it is dropped
constexpr uint32_t SKINNED_PREVIOUS_KEEP_FRAMES = 120;
// A frame where fewer than this fraction (1 in N) of the recorded draws found their previous constants resets the history
constexpr uint32_t PREVIOUS_FOUND_MIN_RECORDS = 8;
constexpr uint32_t PREVIOUS_FOUND_RESET_DIVISOR = 10;
constexpr uint32_t STATS_LOG_FRAME = 300;

// One element of an input layout, as the game created it. The semantic name is owned here (the layout's own pointers aren't kept).
struct InputElement {
  std::string semantic;
  D3D11_INPUT_ELEMENT_DESC desc = {};
};

struct PatchedVertexShader {
  Microsoft::WRL::ComPtr<ID3D11VertexShader> shader;  // null if refused
  std::vector<uint8_t> bytecode;                      // the patched container (the input layouts are created against it)
  mv_patch::PreviousInputRedirect redirect;
};

struct PatchedPixelShader {
  Microsoft::WRL::ComPtr<ID3D11PixelShader> shader;  // null if refused
};

// Last frame's skinned vertices of a skinning output buffer (u0 of the skinning compute shader), keyed by that buffer (raw, no AddRef)
struct SkinnedPrevious {
  Microsoft::WRL::ComPtr<ID3D11Buffer> previous;
  ID3D11Resource* source = nullptr;  // The raw source vertex buffer (t1), identity only
  UINT byte_width = 0;
  uint32_t last_frame = 0;
  bool previous_valid = false;
};

// Counters of one frame (the finished frame's values are logged)
struct Counters {
  uint32_t drawn = 0;
  uint32_t jittered_only = 0;
  uint32_t refused_target = 0;
  uint32_t refused_blend = 0;
  uint32_t refused_shader = 0;
  uint32_t skinned_previous_bound = 0;
  uint32_t skin_dispatches = 0;
  uint32_t skin_previous_valid = 0;
  uint32_t fill_dispatches = 0;
};

struct AugmentedLayout {
  Microsoft::WRL::ComPtr<ID3D11InputLayout> original;   // held so its address isn't reused
  Microsoft::WRL::ComPtr<ID3D11InputLayout> augmented;  // null if it couldn't be created, or if the source element isn't in the original
  UINT source_input_slot = 0;                           // the source element's InputSlot, valid when "augmented" is set
};

// Everything the system keeps. "capture_mutex" guards the pipeline capture only (pipeline creation runs on many threads); "mutex" guards
// the caches and the frame fields. Neither is held across a D3D call.
struct State {
  std::mutex mutex;
  std::mutex capture_mutex;

  const mv_layouts::TitleLayout* layout = nullptr;
  bool active = false;

  // Pipeline capture, by original shader hash and by the layout's handle
  std::unordered_map<uint32_t, std::vector<uint8_t>> vertex_bytecode;
  std::unordered_map<uint32_t, std::vector<uint8_t>> pixel_bytecode;
  std::unordered_map<uint64_t, std::vector<InputElement>> input_layout_elements;

  // The motion vector target: R16G16_FLOAT at the output size, cleared at the first scene draw of each frame
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;  // null if the format has no typed loads (then the fill can't run)
  // b9: zeros (the jitter is in the viewport), and the dynamic copies of the previous frame's constants at b10-b13 (per vertex slot)
  Microsoft::WRL::ComPtr<ID3D11Buffer> zero_jitter;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, VERTEX_SLOTS> previous_constants;
  Microsoft::WRL::ComPtr<ID3D11Buffer> fill_constants;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> fill_shader;
  Microsoft::WRL::ComPtr<ID3D11Resource> fill_depth;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> fill_depth_view;

  // Patched shaders and layouts by the original hash (null shader if refused)
  std::unordered_map<uint32_t, PatchedVertexShader> vertex_shaders;
  std::unordered_map<uint32_t, PatchedPixelShader> pixel_shaders;
  std::map<std::pair<ID3D11InputLayout*, uint32_t>, AugmentedLayout> input_layouts;
  std::unordered_map<ID3D11Buffer*, SkinnedPrevious> skinned_previous;

  // Frame
  Microsoft::WRL::ComPtr<ID3D11Resource> scene_depth;
  bool target_cleared = false;
  bool filled = false;
  bool last_frame_drawn = false;
  bool resolution_changed = false;
  Counters counters;
  uint32_t frame_index = 0;
  uint32_t first_draw_frame = 0;
  std::unordered_set<std::string> logged;

  std::atomic_uint32_t output_width = 0;
  std::atomic_uint32_t output_height = 0;
  std::atomic_bool scene_ended = false;
  std::atomic_uint32_t jitter_phases = 0;
  std::atomic<float> jitter_x = 0.f;
  std::atomic<float> jitter_y = 0.f;
};
static State state;

// Logs a message once per distinct key (the text itself without a key, for messages that carry a varying number, pass a fixed key)
inline void LogOnce(reshade::log::level level, const std::string& text, const std::string& key = {}) {
  {
    const std::lock_guard lock(state.mutex);
    if (!state.logged.insert(key.empty() ? text : key).second) return;
  }
  reshade::log::message(level, ("telltale: motion vectors: " + text).c_str());
}

// Native references of the output merger's targets (the getter AddRefs them)
struct BoundTargets {
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs = {};
  ID3D11DepthStencilView* dsv = nullptr;

  explicit BoundTargets(ID3D11DeviceContext* native_context) { native_context->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), &dsv); }
  BoundTargets(const BoundTargets&) = delete;
  BoundTargets& operator=(const BoundTargets&) = delete;
  ~BoundTargets() {
    for (auto* rtv : rtvs) {
      if (rtv != nullptr) {
        rtv->Release();
      }
    }
    if (dsv != nullptr) {
      dsv->Release();
    }
  }
};

// Native references of a range of vertex shader constant buffers (the getter AddRefs them)
template <UINT Count>
struct BoundConstantBuffers {
  std::array<ID3D11Buffer*, Count> buffers = {};
  std::array<UINT, Count> first = {};
  std::array<UINT, Count> num = {};

  BoundConstantBuffers() = default;
  BoundConstantBuffers(const BoundConstantBuffers&) = delete;
  BoundConstantBuffers& operator=(const BoundConstantBuffers&) = delete;
  ~BoundConstantBuffers() {
    for (auto* buffer : buffers) {
      if (buffer != nullptr) {
        buffer->Release();
      }
    }
  }
};

// The immediate D3D11 context of the command list, or nullptr for any other API or a deferred context
inline ID3D11DeviceContext* GetImmediateContext(reshade::api::command_list* cmd_list) {
  if (cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) return nullptr;
  auto* native_context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));
  return (native_context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE ? native_context : nullptr);
}

// Whether the draw is a scene draw: RT0 at the output size and single sampled, no motion vector target, a depth stencil view with the
// depth test on (a null depth state is the default one: depth on). Its depth resource is returned in "depth".
inline bool IsSceneDraw(ID3D11DeviceContext* native_context, const BoundTargets& targets, Microsoft::WRL::ComPtr<ID3D11Resource>* depth,
                        D3D11_TEXTURE2D_DESC* color_desc) {
  const UINT target_slot = state.layout->patch.target_slot;
  if (targets.rtvs[0] == nullptr || targets.dsv == nullptr || targets.rtvs[target_slot] != nullptr) return false;
  Microsoft::WRL::ComPtr<ID3D11Resource> color_resource;
  targets.rtvs[0]->GetResource(color_resource.GetAddressOf());
  Microsoft::WRL::ComPtr<ID3D11Texture2D> color_texture;
  if (color_resource == nullptr || FAILED(color_resource.As(&color_texture))) return false;
  color_texture->GetDesc(color_desc);
  if (color_desc->Width != state.output_width.load(std::memory_order_relaxed) || color_desc->Height != state.output_height.load(std::memory_order_relaxed)
      || color_desc->SampleDesc.Count != 1 || color_desc->ArraySize != 1) {
    return false;
  }
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_state;
  UINT stencil_ref = 0;
  native_context->OMGetDepthStencilState(depth_state.GetAddressOf(), &stencil_ref);
  D3D11_DEPTH_STENCIL_DESC depth_desc = {.DepthEnable = TRUE};
  if (depth_state != nullptr) {
    depth_state->GetDesc(&depth_desc);
  }
  if (depth_desc.DepthEnable == FALSE) return false;
  targets.dsv->GetResource(depth->GetAddressOf());
  return depth->Get() != nullptr;
}

// The target's size is the output's. Recreated on a size change.
inline bool EnsureTarget(ID3D11Device* device, UINT width, UINT height) {
  if (state.texture != nullptr) {
    D3D11_TEXTURE2D_DESC desc = {};
    state.texture->GetDesc(&desc);
    if (desc.Width == width && desc.Height == height) return state.rtv != nullptr && state.srv != nullptr;
  }
  state.rtv.Reset();
  state.srv.Reset();
  state.uav.Reset();
  state.texture.Reset();
  // The fill reads and writes the target through a UAV (typed loads): only with the format's support
  D3D11_FEATURE_DATA_FORMAT_SUPPORT2 support = {DXGI_FORMAT_R16G16_FLOAT};
  const bool typed_uav_load = SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &support, sizeof(support)))
                              && (support.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0;
  const CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_R16G16_FLOAT, width, height, 1, 1,
                                   D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | (typed_uav_load ? D3D11_BIND_UNORDERED_ACCESS : 0u));
  if (FAILED(device->CreateTexture2D(&desc, nullptr, state.texture.GetAddressOf()))
      || FAILED(device->CreateRenderTargetView(state.texture.Get(), nullptr, state.rtv.GetAddressOf()))
      || FAILED(device->CreateShaderResourceView(state.texture.Get(), nullptr, state.srv.GetAddressOf()))) {
    state.texture.Reset();
    state.rtv.Reset();
    state.srv.Reset();
    LogOnce(reshade::log::level::warning, std::format("FAILED: target {}x{} R16G16_FLOAT creation", width, height));
    return false;
  }
  if (typed_uav_load) {
    device->CreateUnorderedAccessView(state.texture.Get(), nullptr, state.uav.GetAddressOf());  // null on failure, the fill is then refused
  }
  state.target_cleared = false;
  state.resolution_changed = true;
  LogOnce(reshade::log::level::info, std::format("target created: R16G16_FLOAT {}x{}, typed UAV loads {}", width, height, typed_uav_load ? "yes" : "NO (fill refused)"));
  return true;
}

// The patched vertex shader of a hash (lazily, once), refused ones are kept with a null shader
inline const PatchedVertexShader& GetVertexShader(ID3D11Device* device, uint32_t hash) {
  {
    const std::lock_guard lock(state.mutex);
    if (const auto it = state.vertex_shaders.find(hash); it != state.vertex_shaders.end()) return it->second;
  }
  PatchedVertexShader patched;
  std::string error = "no bytecode";
  std::vector<uint8_t> original;
  {
    const std::lock_guard lock(state.capture_mutex);
    if (const auto it = state.vertex_bytecode.find(hash); it != state.vertex_bytecode.end()) {
      original = it->second;
    }
  }
  if (!original.empty()) {
    patched.bytecode = mv_patch::PatchVertexShader(original.data(), original.size(), state.layout->patch, &error, &patched.redirect);
  }
  if (!patched.bytecode.empty() && FAILED(device->CreateVertexShader(patched.bytecode.data(), patched.bytecode.size(), nullptr, patched.shader.GetAddressOf()))) {
    error = "create";
    patched.shader.Reset();
    patched.bytecode.clear();
  }
  if (patched.shader != nullptr) {
    LogOnce(reshade::log::level::info, "first patched vertex shader created");
  } else {
    LogOnce(reshade::log::level::warning, std::format("VS 0x{:08X} patch refused ({})", hash, error));
  }
  const std::lock_guard lock(state.mutex);
  return state.vertex_shaders.try_emplace(hash, std::move(patched)).first->second;
}

// The patched pixel shader of a hash (lazily, once), refused ones are kept with a null shader. The bytecode is the one the game's
// pipeline was created with after the light cap patch, so the lifted clamp carries over.
inline const PatchedPixelShader& GetPixelShader(ID3D11Device* device, uint32_t hash) {
  {
    const std::lock_guard lock(state.mutex);
    if (const auto it = state.pixel_shaders.find(hash); it != state.pixel_shaders.end()) return it->second;
  }
  PatchedPixelShader patched;
  std::string error = "no bytecode";
  std::vector<uint8_t> original;
  {
    const std::lock_guard lock(state.capture_mutex);
    if (const auto it = state.pixel_bytecode.find(hash); it != state.pixel_bytecode.end()) {
      original = it->second;
    }
  }
  std::vector<uint8_t> bytecode;
  if (!original.empty()) {
    bytecode = mv_patch::PatchPixelShader(original.data(), original.size(), state.layout->patch, &error);
  }
  if (!bytecode.empty() && FAILED(device->CreatePixelShader(bytecode.data(), bytecode.size(), nullptr, patched.shader.GetAddressOf()))) {
    error = "create";
    patched.shader.Reset();
  }
  if (patched.shader != nullptr) {
    LogOnce(reshade::log::level::info, "first patched pixel shader created");
  } else {
    LogOnce(reshade::log::level::warning, std::format("PS 0x{:08X} patch refused ({})", hash, error));
  }
  const std::lock_guard lock(state.mutex);
  return state.pixel_shaders.try_emplace(hash, std::move(patched)).first->second;
}

// The semantic name of an element (case insensitive, as DirectX matches them)
inline bool SemanticEquals(const char* name, std::string_view semantic) {
  if (name == nullptr || std::strlen(name) != semantic.size()) return false;
  return std::ranges::equal(std::string_view(name), semantic, [](char left, char right) {
    return std::toupper(static_cast<unsigned char>(left)) == std::toupper(static_cast<unsigned char>(right));
  });
}

// Row-major 4x4 inverse in double precision (Gauss-Jordan, partial pivoting). False if singular.
inline bool Invert4x4(const std::array<double, 16>& in, std::array<double, 16>* out) {
  double a[4][8] = {};
  for (int i = 0; i < 4; i++) {
    for (int j = 0; j < 4; j++) {
      a[i][j] = in[i * 4 + j];
    }
    a[i][4 + i] = 1.0;
  }
  for (int col = 0; col < 4; col++) {
    int pivot = col;
    for (int row = col + 1; row < 4; row++) {
      if (std::fabs(a[row][col]) > std::fabs(a[pivot][col])) {
        pivot = row;
      }
    }
    if (a[pivot][col] == 0.0) return false;
    if (pivot != col) {
      for (int j = 0; j < 8; j++) {
        std::swap(a[pivot][j], a[col][j]);
      }
    }
    const double divisor = a[col][col];
    for (int j = 0; j < 8; j++) {
      a[col][j] /= divisor;
    }
    for (int row = 0; row < 4; row++) {
      if (row == col) continue;
      const double factor = a[row][col];
      for (int j = 0; j < 8; j++) {
        a[row][j] -= factor * a[col][j];
      }
    }
  }
  for (int i = 0; i < 4; i++) {
    for (int j = 0; j < 4; j++) {
      (*out)[i * 4 + j] = a[i][4 + j];
    }
  }
  return true;
}

// The camera pair of the captured scene draws and the reprojection of the fill (row vectors, see mv_fill.cs_5_0.hlsl): inverse(current VP) *
// previous VP, in double, so a point's device depth at the current camera times it gives its clip at the previous one. With previous ==
// current the product is the identity, so the motion vectors are exactly zero. Identity (zero camera motion) without a camera pair or if
// it can't be inverted; the return value says whether it is a real pair.
inline bool GetCameraMatrices(FrameData* data) {
  constexpr std::array<float, 16> IDENTITY = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f};
  data->clip_to_previous_clip = IDENTITY;
  if (!mv_capture::GetCameraViewProjections(data->view_projection.data(), data->previous_view_projection.data())) return false;
  std::array<double, 16> current = {};
  std::array<double, 16> previous = {};
  for (size_t i = 0; i < 16; i++) {
    current[i] = static_cast<double>(data->view_projection[i]);
    previous[i] = static_cast<double>(data->previous_view_projection[i]);
  }
  std::array<double, 16> inverse = {};
  if (!Invert4x4(current, &inverse)) return false;
  std::array<float, 16> reprojection = {};
  for (int i = 0; i < 4; i++) {
    for (int j = 0; j < 4; j++) {
      double sum = 0.0;
      for (int k = 0; k < 4; k++) {
        sum += inverse[i * 4 + k] * previous[k * 4 + j];
      }
      reprojection[i * 4 + j] = static_cast<float>(sum);
    }
  }
  if (!std::ranges::all_of(reprojection, [](float value) { return std::isfinite(value); })) return false;
  data->clip_to_previous_clip = reprojection;
  return true;
}

// The game's input layout plus the previous position element (see PreviousInputRedirect), cached by the original layout and the vertex
// shader. Null if it can't be created.
inline Microsoft::WRL::ComPtr<ID3D11InputLayout> GetAugmentedInputLayout(
    ID3D11Device* device, const Microsoft::WRL::ComPtr<ID3D11InputLayout>& original, uint32_t vertex_hash,
    const std::vector<D3D11_INPUT_ELEMENT_DESC>& descs, const D3D11_INPUT_ELEMENT_DESC& source, const PatchedVertexShader& vertex) {
  // Format, offset and class of the redirected element, read from the previous frame's copy of the vertex buffer (slot 15)
  D3D11_INPUT_ELEMENT_DESC added = source;
  added.SemanticName = vertex.redirect.added_semantic.data();
  added.SemanticIndex = vertex.redirect.added_index;
  added.InputSlot = PREVIOUS_POSITION_INPUT_SLOT;
  std::vector<D3D11_INPUT_ELEMENT_DESC> augmented_descs = descs;
  augmented_descs.push_back(added);
  Microsoft::WRL::ComPtr<ID3D11InputLayout> augmented;
  if (FAILED(device->CreateInputLayout(augmented_descs.data(), static_cast<UINT>(augmented_descs.size()), vertex.bytecode.data(), vertex.bytecode.size(),
                                       augmented.GetAddressOf()))) {
    LogOnce(reshade::log::level::warning, "input layout refused");
    augmented.Reset();
  }
  const std::lock_guard lock(state.mutex);
  state.input_layouts.try_emplace(std::make_pair(original.Get(), vertex_hash), AugmentedLayout{original, augmented, source.InputSlot});
  return augmented;
}

// Draws the scene draw with the motion vector shaders, its target at the layout's target slot, through "issue_draw" (which records the
// game's draw call on the command list). Returns false if it is refused (nothing has been changed then, the caller draws it normally). The
// game's targets, shaders, input layout, VB 15 and vertex constant buffers 9-13 are restored after the draw.
template <typename IssueDraw>
bool TryMotionVectorDraw(ID3D11DeviceContext* native_context, const BoundTargets& targets, const D3D11_TEXTURE2D_DESC& color_desc, uint32_t vertex_hash,
                         uint32_t pixel_hash, uint64_t vertex_handle, uint64_t pixel_handle, IssueDraw&& issue_draw) {
  const auto& patch_layout = state.layout->patch;
  Microsoft::WRL::ComPtr<ID3D11Device> native_device;
  native_context->GetDevice(native_device.GetAddressOf());

  // The target is cleared at the first scene draw of the frame
  if (!EnsureTarget(native_device.Get(), color_desc.Width, color_desc.Height)) return false;
  if (!state.target_cleared) {
    state.target_cleared = true;
    const FLOAT sentinel[4] = {SENTINEL, SENTINEL, 0.f, 0.f};
    native_context->ClearRenderTargetView(state.rtv.Get(), sentinel);
  }

  // Opaque scene draws only
  Microsoft::WRL::ComPtr<ID3D11BlendState> blend_state;
  FLOAT blend_factor[4] = {};
  UINT sample_mask = 0;
  native_context->OMGetBlendState(blend_state.GetAddressOf(), blend_factor, &sample_mask);
  if (blend_state != nullptr) {
    D3D11_BLEND_DESC blend_desc = {};
    blend_state->GetDesc(&blend_desc);
    if (blend_desc.RenderTarget[0].BlendEnable != FALSE) {
      state.counters.refused_blend++;
      return false;
    }
  }

  // A draw without a (known) pixel or vertex shader, e.g. depth only: nothing to patch, drawn normally
  if (vertex_hash == 0 || pixel_hash == 0) {
    state.counters.refused_shader++;
    return false;
  }
  // A shader the mod replaces (the sky, for one) is bound as its replacement, not the game's pipeline: the patched copy would be built
  // from the game's original and lose the replacement, so that draw stays as it is (the fill gives its pixels the camera motion)
  Microsoft::WRL::ComPtr<ID3D11VertexShader> saved_vertex_shader;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> saved_pixel_shader;
  native_context->VSGetShader(saved_vertex_shader.GetAddressOf(), nullptr, nullptr);
  native_context->PSGetShader(saved_pixel_shader.GetAddressOf(), nullptr, nullptr);
  if (reinterpret_cast<uint64_t>(saved_vertex_shader.Get()) != vertex_handle || reinterpret_cast<uint64_t>(saved_pixel_shader.Get()) != pixel_handle) {
    state.counters.refused_shader++;
    LogOnce(reshade::log::level::info, std::format("VS 0x{:08X} / PS 0x{:08X} is bound as a replacement, the draw is left as it is", vertex_hash, pixel_hash));
    return false;
  }
  const PatchedVertexShader& vertex = GetVertexShader(native_device.Get(), vertex_hash);
  const PatchedPixelShader& pixel = GetPixelShader(native_device.Get(), pixel_hash);
  if (vertex.shader == nullptr || pixel.shader == nullptr) {
    state.counters.refused_shader++;
    return false;
  }
  if (state.zero_jitter == nullptr) {
    const D3D11_BUFFER_DESC desc = {.ByteWidth = 16, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    const float zero[4] = {};
    const D3D11_SUBRESOURCE_DATA data = {.pSysMem = zero};
    if (FAILED(native_device->CreateBuffer(&desc, &data, state.zero_jitter.GetAddressOf()))) {
      state.counters.refused_shader++;
      return false;
    }
  }

  // Input layout: the game's, plus the previous position element when the vertex shader redirects one
  Microsoft::WRL::ComPtr<ID3D11InputLayout> input_layout;
  native_context->IAGetInputLayout(input_layout.GetAddressOf());
  Microsoft::WRL::ComPtr<ID3D11InputLayout> draw_layout = input_layout;
  UINT source_slot = 0;  // the redirected element's InputSlot
  if (vertex.redirect.redirected) {
    if (input_layout == nullptr) {
      state.counters.refused_shader++;
      return false;
    }
    // The augmented layout cache (by the game's layout and the vertex shader) is looked up first: a hit skips the element copy and creation
    bool cached = false;
    {
      const std::lock_guard lock(state.mutex);
      if (const auto it = state.input_layouts.find(std::make_pair(input_layout.Get(), vertex_hash)); it != state.input_layouts.end()) {
        cached = true;
        draw_layout = it->second.augmented;  // null if refused, also when the source element isn't in the layout
        source_slot = it->second.source_input_slot;
      }
    }
    if (!cached) {
      // The layout's elements (their semantic names owned by "elements", which outlives the descs built from them)
      std::vector<InputElement> elements;
      {
        const std::lock_guard lock(state.capture_mutex);
        const auto elements_it = state.input_layout_elements.find(reinterpret_cast<uint64_t>(input_layout.Get()));
        if (elements_it != state.input_layout_elements.end()) {
          elements = elements_it->second;
        }
      }
      std::vector<D3D11_INPUT_ELEMENT_DESC> descs;
      for (const InputElement& element : elements) {
        D3D11_INPUT_ELEMENT_DESC desc = element.desc;
        desc.SemanticName = element.semantic.c_str();
        descs.push_back(desc);
      }
      const auto source_element = std::ranges::find_if(descs, [&](const D3D11_INPUT_ELEMENT_DESC& element) {
        return element.SemanticIndex == vertex.redirect.source_index && SemanticEquals(element.SemanticName, vertex.redirect.source_semantic);
      });
      if (source_element == descs.end()) {
        // Cached as refused: the next draws with this layout and vertex shader are refused without this search
        const std::lock_guard lock(state.mutex);
        state.input_layouts.try_emplace(std::make_pair(input_layout.Get(), vertex_hash), AugmentedLayout{input_layout, {}, 0});
        draw_layout.Reset();
      } else {
        source_slot = source_element->InputSlot;
        draw_layout = GetAugmentedInputLayout(native_device.Get(), input_layout, vertex_hash, descs, *source_element, vertex);
      }
    }
    if (draw_layout == nullptr) {
      state.counters.refused_shader++;
      return false;
    }
  }

  // The redirected element's vertex buffer: its previous copy if the buffer is skinned (and valid), else the same buffer
  Microsoft::WRL::ComPtr<ID3D11Buffer> source_vertex_buffer;
  Microsoft::WRL::ComPtr<ID3D11Buffer> redirect_vertex_buffer;
  UINT source_stride = 0;
  UINT source_offset = 0;
  if (vertex.redirect.redirected) {
    native_context->IAGetVertexBuffers(source_slot, 1, source_vertex_buffer.GetAddressOf(), &source_stride, &source_offset);
    if (source_vertex_buffer == nullptr) {
      state.counters.refused_shader++;
      return false;
    }
    redirect_vertex_buffer = source_vertex_buffer;
    const auto skinned_it = state.skinned_previous.find(source_vertex_buffer.Get());
    if (skinned_it != state.skinned_previous.end() && skinned_it->second.previous_valid && skinned_it->second.previous != nullptr) {
      redirect_vertex_buffer = skinned_it->second.previous;
    }
  }

  // The scene draw is recorded (its rows, and the previous frame's rows of the same draw): after the last refusal above
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context_1;
  if (FAILED(native_context->QueryInterface(IID_PPV_ARGS(context_1.GetAddressOf())))) return false;
  thread_local mv_capture::PreviousConstants previous;
  mv_capture::RecordDraw(context_1.Get(), vertex_hash, previous);

  // Everything the draw changes is saved first: the shaders (above), the input layout, VB 15 and vertex constant buffers 9-13
  Microsoft::WRL::ComPtr<ID3D11Buffer> saved_vertex_buffer;
  UINT saved_stride = 0;
  UINT saved_offset = 0;
  native_context->IAGetVertexBuffers(PREVIOUS_POSITION_INPUT_SLOT, 1, saved_vertex_buffer.GetAddressOf(), &saved_stride, &saved_offset);
  constexpr UINT SAVED_CONSTANT_SLOTS = 5;  // jitter slot 9 and the previous copies 10-13
  BoundConstantBuffers<SAVED_CONSTANT_SLOTS> saved_constants;
  context_1->VSGetConstantBuffers1(patch_layout.jitter_slot, SAVED_CONSTANT_SLOTS, saved_constants.buffers.data(), saved_constants.first.data(), saved_constants.num.data());
  // The game's current vertex constant buffers 0-3: the fallback of the previous copies
  BoundConstantBuffers<VERTEX_SLOTS> current_constants;
  context_1->VSGetConstantBuffers1(0, VERTEX_SLOTS, current_constants.buffers.data(), current_constants.first.data(), current_constants.num.data());

  // b10-b13: the previous frame's constants of the same draw where they differ from the current ones, else the game's current buffers
  for (const auto& [current_slot, previous_slot] : patch_layout.previous_slots) {
    const mv_capture::PreviousConstants::Slot& previous_slot_constants = previous.slots[current_slot];
    ID3D11Buffer* buffer = nullptr;
    if (previous_slot_constants.has_previous && !previous_slot_constants.same_as_current) {
      auto& previous_buffer = state.previous_constants[current_slot];
      if (previous_buffer == nullptr) {
        const D3D11_BUFFER_DESC desc = {.ByteWidth = MAX_CONSTANT_BYTES,
                                        .Usage = D3D11_USAGE_DYNAMIC,
                                        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
                                        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE};
        native_device->CreateBuffer(&desc, nullptr, previous_buffer.GetAddressOf());
      }
      buffer = previous_buffer.Get();
      D3D11_MAPPED_SUBRESOURCE mapped = {};
      if (buffer != nullptr && SUCCEEDED(native_context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        const size_t bytes = (std::min)(static_cast<size_t>(previous_slot_constants.size), static_cast<size_t>(MAX_CONSTANT_BYTES));
        std::memcpy(mapped.pData, previous.bytes.data() + previous_slot_constants.offset, bytes);
        native_context->Unmap(buffer, 0);
      }
      native_context->VSSetConstantBuffers(previous_slot, 1, &buffer);
    } else {
      buffer = current_constants.buffers[current_slot];
      context_1->VSSetConstantBuffers1(previous_slot, 1, &buffer, &current_constants.first[current_slot], &current_constants.num[current_slot]);
    }
  }
  ID3D11Buffer* const zero_jitter = state.zero_jitter.Get();
  native_context->VSSetConstantBuffers(patch_layout.jitter_slot, 1, &zero_jitter);

  // The motion vector target at the layout's target slot, the game's targets before it (its slots 2-3 may be null) and its depth view
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> draw_rtvs = {};
  for (UINT slot = 0; slot < patch_layout.target_slot; slot++) {
    draw_rtvs[slot] = targets.rtvs[slot];
  }
  draw_rtvs[patch_layout.target_slot] = state.rtv.Get();
  native_context->OMSetRenderTargets(patch_layout.target_slot + 1, draw_rtvs.data(), targets.dsv);

  native_context->VSSetShader(vertex.shader.Get(), nullptr, 0);
  native_context->PSSetShader(pixel.shader.Get(), nullptr, 0);
  native_context->IASetInputLayout(draw_layout.Get());
  if (vertex.redirect.redirected) {
    ID3D11Buffer* const previous_vertex_buffer = redirect_vertex_buffer.Get();
    native_context->IASetVertexBuffers(PREVIOUS_POSITION_INPUT_SLOT, 1, &previous_vertex_buffer, &source_stride, &source_offset);
    if (redirect_vertex_buffer != source_vertex_buffer) {
      state.counters.skinned_previous_bound++;
    }
  }

  issue_draw();
  state.counters.drawn++;
  if (state.first_draw_frame == 0) {
    state.first_draw_frame = state.frame_index + 1;
    LogOnce(reshade::log::level::info, std::format("first motion vector draw: VS 0x{:08X} PS 0x{:08X}, target slot {}, {}x{}", vertex_hash, pixel_hash, patch_layout.target_slot,
                                                   color_desc.Width, color_desc.Height));
  }

  // Restored: the targets, the shaders, the input layout, VB 15 and the constant buffers 9-13
  native_context->OMSetRenderTargets(static_cast<UINT>(targets.rtvs.size()), targets.rtvs.data(), targets.dsv);
  native_context->VSSetShader(saved_vertex_shader.Get(), nullptr, 0);
  native_context->PSSetShader(saved_pixel_shader.Get(), nullptr, 0);
  native_context->IASetInputLayout(input_layout.Get());
  ID3D11Buffer* const restored_vertex_buffer = saved_vertex_buffer.Get();
  native_context->IASetVertexBuffers(PREVIOUS_POSITION_INPUT_SLOT, 1, &restored_vertex_buffer, &saved_stride, &saved_offset);
  context_1->VSSetConstantBuffers1(patch_layout.jitter_slot, SAVED_CONSTANT_SLOTS, saved_constants.buffers.data(), saved_constants.first.data(), saved_constants.num.data());
  return true;
}

// The scene draw callback: scene draws are jittered through the viewport and replaced by the motion vector draw. Everything else is left
// to the other callbacks (an empty result). Draws are only handled before the layout's scene end pixel shader.
template <typename Context>
command_action::CallbackResult<Context> HandleDraw(Context* context) {
  if (state.scene_ended.load(std::memory_order_relaxed)) return {};
  const auto pixel_hash = renodx::utils::state::GetCurrentShaderHash(context->cmd_list, reshade::api::pipeline_stage::pixel_shader, &context->bound_state_cache);
  if (pixel_hash == state.layout->scene_end_pixel_hash) {
    state.scene_ended.store(true, std::memory_order_relaxed);
    LogOnce(reshade::log::level::info, std::format("scene end seen (pixel shader 0x{:08X}), later draws are not scene draws", pixel_hash));
    return {};
  }

  auto* native_context = GetImmediateContext(context->cmd_list);
  if (native_context == nullptr) return {};
  const BoundTargets targets(native_context);
  Microsoft::WRL::ComPtr<ID3D11Resource> depth;
  D3D11_TEXTURE2D_DESC color_desc = {};
  if (!IsSceneDraw(native_context, targets, &depth, &color_desc)) return {};
  {
    const std::lock_guard lock(state.mutex);
    if (state.scene_depth != depth) {
      state.scene_depth = depth;
    }
  }

  // The game's draw call, issued through the command list (no events), with the state as set at that point
  const auto issue_draw = [&] {
    if constexpr (std::is_same_v<typename Context::ArgumentType, command_action::DrawArguments>) {
      context->cmd_list->draw(context->arguments.vertex_count, context->arguments.instance_count, context->arguments.first_vertex, context->arguments.first_instance);
    } else {
      context->cmd_list->draw_indexed(context->arguments.index_count, context->arguments.instance_count, context->arguments.first_index, context->arguments.vertex_offset,
                                      context->arguments.first_instance);
    }
  };

  // Jitter: the scene draws are shifted by this frame's sub pixel offset, the motion vector draw included
  const float jitter_x = state.jitter_x.load(std::memory_order_relaxed);
  const float jitter_y = state.jitter_y.load(std::memory_order_relaxed);
  const bool jitter = jitter_x != 0.f || jitter_y != 0.f;
  std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
  UINT viewport_count = static_cast<UINT>(viewports.size());
  bool jittered = false;
  if (jitter) {
    native_context->RSGetViewports(&viewport_count, viewports.data());
    if (viewport_count > 0) {
      auto shifted = viewports;
      for (UINT i = 0; i < viewport_count; i++) {
        shifted[i].TopLeftX += jitter_x;
        shifted[i].TopLeftY += jitter_y;
      }
      native_context->RSSetViewports(viewport_count, shifted.data());
      jittered = true;
      LogOnce(reshade::log::level::info, std::format("jitter applied to the scene draws' viewports (first offset {:.4f}, {:.4f} pixels)", jitter_x, jitter_y), "jitter");
    }
  }

  const auto vertex_hash = renodx::utils::state::GetCurrentShaderHash(context->cmd_list, reshade::api::pipeline_stage::vertex_shader, &context->bound_state_cache);
  const auto* vertex_info = renodx::utils::state::GetBoundPipelineInfo(context->cmd_list, reshade::api::pipeline_stage::vertex_shader, &context->bound_state_cache);
  const auto* pixel_info = renodx::utils::state::GetBoundPipelineInfo(context->cmd_list, reshade::api::pipeline_stage::pixel_shader, &context->bound_state_cache);
  const bool replaced = vertex_info != nullptr && pixel_info != nullptr
                        && TryMotionVectorDraw(native_context, targets, color_desc, vertex_hash, pixel_hash, vertex_info->pipeline.handle, pixel_info->pipeline.handle, issue_draw);
  if (!replaced && jittered) {
    issue_draw();
    state.counters.jittered_only++;
  }
  if (jittered) {
    native_context->RSSetViewports(viewport_count, viewports.data());
  }
  return {.bypass = replaced || jittered};
}

struct DrawCallback {
  using DrawContext = command_action::CommandContext<command_action::DrawArguments>;
  using DrawIndexedContext = command_action::CommandContext<command_action::DrawIndexedArguments>;

  command_action::CallbackResult<DrawContext> operator()(DrawContext& context) const { return HandleDraw(&context); }
  command_action::CallbackResult<DrawIndexedContext> operator()(DrawIndexedContext& context) const { return HandleDraw(&context); }
};

// The skinning dispatch: last frame's skinned vertices (u0, not yet overwritten by this dispatch) are copied into a buffer kept per u0
struct SkinningCallback {
  using DispatchContext = command_action::CommandContext<command_action::DispatchArguments>;

  command_action::CallbackResult<DispatchContext> operator()(DispatchContext& context) const {
    auto* native_context = GetImmediateContext(context.cmd_list);
    if (native_context == nullptr) return {};
    state.counters.skin_dispatches++;

    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    native_context->CSGetUnorderedAccessViews(0, 1, uav.GetAddressOf());
    native_context->CSGetShaderResources(1, 1, srv.GetAddressOf());
    Microsoft::WRL::ComPtr<ID3D11Resource> u0_resource;
    Microsoft::WRL::ComPtr<ID3D11Resource> t1_resource;
    if (uav != nullptr) {
      uav->GetResource(u0_resource.GetAddressOf());
    }
    if (srv != nullptr) {
      srv->GetResource(t1_resource.GetAddressOf());
    }
    Microsoft::WRL::ComPtr<ID3D11Buffer> u0_buffer;
    if (u0_resource == nullptr || FAILED(u0_resource.As(&u0_buffer))) return {};

    D3D11_BUFFER_DESC desc = {};
    u0_buffer->GetDesc(&desc);
    const uint32_t frame = state.frame_index;
    auto [it, inserted] = state.skinned_previous.try_emplace(u0_buffer.Get());
    SkinnedPrevious& entry = it->second;
    bool valid = !inserted && entry.previous != nullptr && entry.source == t1_resource.Get() && entry.byte_width == desc.ByteWidth && entry.last_frame + 1 == frame;

    if (entry.previous == nullptr || entry.byte_width != desc.ByteWidth) {
      D3D11_BUFFER_DESC previous_desc = desc;
      previous_desc.Usage = D3D11_USAGE_DEFAULT;
      previous_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_SHADER_RESOURCE;
      previous_desc.CPUAccessFlags = 0;
      previous_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
      previous_desc.StructureByteStride = 0;
      Microsoft::WRL::ComPtr<ID3D11Device> native_device;
      native_context->GetDevice(native_device.GetAddressOf());
      entry.previous.Reset();
      if (FAILED(native_device->CreateBuffer(&previous_desc, nullptr, entry.previous.GetAddressOf()))) return {};
      valid = false;
    }

    native_context->CopyResource(entry.previous.Get(), u0_buffer.Get());
    entry.previous_valid = valid;
    entry.source = t1_resource.Get();
    entry.byte_width = desc.ByteWidth;
    entry.last_frame = frame;
    if (valid) {
      state.counters.skin_previous_valid++;
    }
    LogOnce(reshade::log::level::info, std::format("first skinning dispatch kept: u0 {} bytes, previous vertices valid {}", desc.ByteWidth, valid ? "yes" : "no (first frame of the buffer)"), "skinning");
    return {};
  }
};

// "init_pipeline" through the pipeline utils, after the create callbacks: the layout's elements by its handle, the shader bytecode by the
// original hash (as the game created it, plus the light cap and recipe patches), the first copy of a hash kept
inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count, const reshade::api::pipeline_subobject* subobjects) {
  for (uint32_t index = 0; index < subobject_count; index++) {
    const auto& subobject = subobjects[index];
    switch (subobject.type) {
      case reshade::api::pipeline_subobject_type::input_layout: {
        std::vector<InputElement> elements;
        const auto* input_elements = static_cast<const reshade::api::input_element*>(subobject.data);
        for (uint32_t i = 0; i < subobject.count; i++) {
          const reshade::api::input_element& input = input_elements[i];
          InputElement element;
          element.desc.InputSlot = input.buffer_binding;
          element.desc.Format = static_cast<DXGI_FORMAT>(input.format);
          element.desc.AlignedByteOffset = input.offset;
          element.desc.InputSlotClass = (input.instance_step_rate > 0 ? D3D11_INPUT_PER_INSTANCE_DATA : D3D11_INPUT_PER_VERTEX_DATA);
          element.desc.InstanceDataStepRate = input.instance_step_rate;
          element.desc.SemanticIndex = input.semantic_index;
          element.semantic = (input.semantic != nullptr ? input.semantic : "TEXCOORD");
          if (input.semantic == nullptr) {
            element.desc.SemanticIndex = input.location;  // Unnamed elements are TEXCOORD by location
          }
          elements.push_back(std::move(element));
        }
        const std::lock_guard lock(state.capture_mutex);
        state.input_layout_elements[info->pipeline.handle] = std::move(elements);
        break;
      }
      case reshade::api::pipeline_subobject_type::vertex_shader:
      case reshade::api::pipeline_subobject_type::pixel_shader:  {
        const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
        if (desc == nullptr || desc->code == nullptr || desc->code_size == 0) break;
        const auto detail = std::ranges::find(info->shader_details, index, &renodx::utils::pipeline::PipelineShaderHashEntry::subobject_index);
        if (detail == info->shader_details.end()) break;
        const auto* code = static_cast<const uint8_t*>(desc->code);
        const std::lock_guard lock(state.capture_mutex);
        auto& bytecode_by_hash = (subobject.type == reshade::api::pipeline_subobject_type::vertex_shader ? state.vertex_bytecode : state.pixel_bytecode);
        bytecode_by_hash.try_emplace(detail->shader_hash, code, code + desc->code_size);
        break;
      }
      default:
        break;
    }
  }
}

// A destroyed layout's address can come back for another layout
inline void OnDestroyPipeline(const renodx::utils::pipeline::PipelineInfo& info) {
  const std::lock_guard lock(state.capture_mutex);
  state.input_layout_elements.erase(info.pipeline.handle);
}

inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* swapchain, const reshade::api::rect* /*source_rect*/,
                      const reshade::api::rect* /*dest_rect*/, uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  auto* device = swapchain->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  const auto back_buffer_desc = device->get_resource_desc(swapchain->get_current_back_buffer());
  const uint32_t old_width = state.output_width.exchange(back_buffer_desc.texture.width);
  const uint32_t old_height = state.output_height.exchange(back_buffer_desc.texture.height);
  if (old_width != back_buffer_desc.texture.width || old_height != back_buffer_desc.texture.height) {
    LogOnce(reshade::log::level::info, std::format("output size {}x{} (scene draws are the ones into a target of that size)", back_buffer_desc.texture.width, back_buffer_desc.texture.height));
  }

  mv_capture::OnPresent();
  Counters finished;
  uint32_t frame_index = 0;
  {
    const std::lock_guard lock(state.mutex);
    finished = state.counters;
    state.counters = {};
    state.last_frame_drawn = finished.drawn != 0;
    state.target_cleared = false;
    state.filled = false;
    state.resolution_changed = false;
    state.scene_depth.Reset();
    frame_index = ++state.frame_index;
    for (auto it = state.skinned_previous.begin(); it != state.skinned_previous.end();) {
      if (frame_index - it->second.last_frame > SKINNED_PREVIOUS_KEEP_FRAMES) {
        it = state.skinned_previous.erase(it);
      } else {
        ++it;
      }
    }
  }
  state.scene_ended.store(false, std::memory_order_relaxed);

  // This frame's sub pixel offset, picked once per frame, only when a consumer asked for jitter
  const uint32_t phases = state.jitter_phases.load(std::memory_order_relaxed);
  float jitter_x = 0.f;
  float jitter_y = 0.f;
  if (phases != 0) {
    const auto halton = [](uint32_t index, uint32_t base) {
      index += 1;  // Index 0 would always give 0
      float result = 0.f;
      float fraction = 1.f / static_cast<float>(base);
      while (index > 0) {
        result += static_cast<float>(index % base) * fraction;
        index /= base;
        fraction /= static_cast<float>(base);
      }
      return result - 0.5f;
    };
    jitter_x = halton(frame_index % phases, 2);
    jitter_y = halton(frame_index % phases, 3);
  }
  state.jitter_x.store(jitter_x, std::memory_order_relaxed);
  state.jitter_y.store(jitter_y, std::memory_order_relaxed);

  if (frame_index == STATS_LOG_FRAME || frame_index == STATS_LOG_FRAME * 10) {
    size_t vertex_shaders = 0;
    size_t pixel_shaders = 0;
    size_t input_layouts = 0;
    {
      const std::lock_guard lock(state.capture_mutex);
      vertex_shaders = state.vertex_bytecode.size();
      pixel_shaders = state.pixel_bytecode.size();
      input_layouts = state.input_layout_elements.size();
    }
    reshade::log::message(reshade::log::level::info,
                          std::format("telltale: motion vectors: captured bytecode of {} vertex shaders, {} pixel shaders and {} input layouts", vertex_shaders, pixel_shaders, input_layouts).c_str());
    reshade::log::message(
        reshade::log::level::info,
        std::format("telltale: motion vectors: frame {} stats: drawn={} jittered_only={} refused(target={} blend={} shader={}) skinned_previous_bound={} skin_dispatches={} "
                    "skin_previous_valid={} fill_dispatches={} | constants: records={} previous_found={} shadows={} map_discard={} map_write_only={} bound_no_shadow={}/{}/{}/{} static_bound={}",
                    frame_index, finished.drawn, finished.jittered_only, finished.refused_target, finished.refused_blend, finished.refused_shader, finished.skinned_previous_bound,
                    finished.skin_dispatches, finished.skin_previous_valid, finished.fill_dispatches, mv_capture::g_records_last_frame, mv_capture::g_prev_found_last_frame,
                    mv_capture::g_cb_shadows_last_frame, mv_capture::g_map_discard_last_frame, mv_capture::g_map_write_only_last_frame, mv_capture::g_no_shadow_last_frame[0],
                    mv_capture::g_no_shadow_last_frame[1], mv_capture::g_no_shadow_last_frame[2], mv_capture::g_no_shadow_last_frame[3], mv_capture::g_cb_static_bound_last_frame)
            .c_str());
  }
  if (mv_capture::g_records_last_frame != 0) {
    LogOnce(reshade::log::level::info, std::format("constants captured: {} scene draw records and {} constant buffer shadows in a frame", mv_capture::g_records_last_frame, mv_capture::g_cb_shadows_last_frame), "constants");
  }
}

inline void OnDestroyDevice(reshade::api::device* /*device*/) {
  const std::lock_guard lock(state.mutex);
  state.texture.Reset();
  state.rtv.Reset();
  state.srv.Reset();
  state.uav.Reset();
  state.zero_jitter.Reset();
  state.previous_constants = {};
  state.fill_constants.Reset();
  state.fill_shader.Reset();
  state.fill_depth.Reset();
  state.fill_depth_view.Reset();
  state.vertex_shaders.clear();
  state.pixel_shaders.clear();
  state.input_layouts.clear();
  state.skinned_previous.clear();
  state.scene_depth.Reset();
}

static bool attached = false;

}  // namespace internal

// Whether the system runs (switch on, a layout for this title)
inline bool Active() {
  return internal::state.active;
}

// Asks for jitter: 8 is usual for native resolution temporal AA, 0 turns it off. Takes effect at the next present.
inline void SetJitterPhases(uint32_t phases) {
  internal::state.jitter_phases.store(phases, std::memory_order_relaxed);
}

// The depth resource of this frame's scene draws (null before the first one)
inline Microsoft::WRL::ComPtr<ID3D11Resource> GetSceneDepth() {
  const std::lock_guard lock(internal::state.mutex);
  return internal::state.scene_depth;
}

// Fills the pixels no patched scene draw wrote (they still hold the sentinel) before the vectors are read: reprojected from the scene depth
// (mv_fill.cs_5_0.hlsl) with the captured camera, or zeroed when there is no depth or camera pair. Recorded on the context's current
// compute and output state: it unbinds the render targets and the compute resources it uses, and the caller restores its own. False if it can't run
// (then the vectors must not be read: the sentinel would reach the consumer).
inline bool Fill(ID3D11DeviceContext* context) {
  auto& state = internal::state;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  context->GetDevice(device.GetAddressOf());
  Microsoft::WRL::ComPtr<ID3D11Resource> depth;
  {
    const std::lock_guard lock(state.mutex);
    // Once per frame: a second consumer (DLAA and frame generation share the draw) finds the vectors filled and leaves every state untouched
    if (state.filled) return true;
    if (state.counters.drawn == 0 || state.texture == nullptr || state.uav == nullptr) return false;
    depth = state.scene_depth;
  }
  if (state.fill_shader == nullptr
      && FAILED(device->CreateComputeShader(__mv_fill.data(), __mv_fill.size(), nullptr, state.fill_shader.GetAddressOf()))) {
    internal::LogOnce(reshade::log::level::warning, "FAILED: fill shader creation");
    return false;
  }

  // The depth plane of a R32G8X24 typeless texture is viewed as R32_FLOAT_X8X24 (R32_FLOAT is rejected with E_INVALIDARG)
  if (depth != nullptr && depth != state.fill_depth) {
    state.fill_depth_view.Reset();
    state.fill_depth.Reset();
    Microsoft::WRL::ComPtr<ID3D11Texture2D> depth_texture;
    D3D11_TEXTURE2D_DESC depth_desc = {};
    if (SUCCEEDED(depth.As(&depth_texture))) {
      depth_texture->GetDesc(&depth_desc);
    }
    if (depth_desc.Format == DXGI_FORMAT_R32G8X24_TYPELESS) {
      const D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MostDetailedMip = 0, .MipLevels = 1}};
      const HRESULT result = device->CreateShaderResourceView(depth.Get(), &view_desc, state.fill_depth_view.GetAddressOf());
      if (FAILED(result)) {
        internal::LogOnce(reshade::log::level::warning,
                          std::format("fill depth view creation failed (0x{:08X}), zeroing the sentinel pixels instead of reprojecting", static_cast<uint32_t>(result)));
      }
    } else {
      internal::LogOnce(reshade::log::level::warning,
                        std::format("fill depth format {} not accepted (expected R32G8X24 typeless), zeroing the sentinel pixels instead of reprojecting", static_cast<int>(depth_desc.Format)));
    }
    state.fill_depth = depth;
  }

  struct FillConstants {
    std::array<float, 16> reprojection;
    UINT reproject;
    UINT padding[3];
  };
  static_assert(sizeof(FillConstants) == 80, "The constant buffer is 5 float4");
  FrameData matrices;
  const bool camera = internal::GetCameraMatrices(&matrices);
  const bool reproject = state.fill_depth_view != nullptr;
  const FillConstants constants = {.reprojection = matrices.clip_to_previous_clip, .reproject = (reproject ? 1u : 0u)};
  if (state.fill_constants == nullptr) {
    const CD3D11_BUFFER_DESC desc(sizeof(FillConstants), D3D11_BIND_CONSTANT_BUFFER);
    if (FAILED(device->CreateBuffer(&desc, nullptr, state.fill_constants.GetAddressOf()))) return false;
  }
  context->UpdateSubresource(state.fill_constants.Get(), 0, nullptr, &constants, 0, 0);

  // The target is written through its UAV: the output merger is unbound (the scene and the vectors may be bound as targets)
  context->OMSetRenderTargets(0, nullptr, nullptr);
  ID3D11Buffer* const buffer = state.fill_constants.Get();
  ID3D11ShaderResourceView* const depth_view = (reproject ? state.fill_depth_view.Get() : nullptr);
  ID3D11UnorderedAccessView* const uav = state.uav.Get();
  context->CSSetConstantBuffers(0, 1, &buffer);
  context->CSSetShaderResources(0, 1, &depth_view);
  context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
  context->CSSetShader(state.fill_shader.Get(), nullptr, 0);
  D3D11_TEXTURE2D_DESC target_desc = {};
  state.texture->GetDesc(&target_desc);
  context->Dispatch((target_desc.Width + 7) / 8, (target_desc.Height + 7) / 8, 1);
  ID3D11UnorderedAccessView* const null_uav = nullptr;
  ID3D11ShaderResourceView* const null_view = nullptr;
  context->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
  context->CSSetShaderResources(0, 1, &null_view);
  {
    const std::lock_guard lock(state.mutex);
    state.counters.fill_dispatches++;
    state.filled = true;
  }
  internal::LogOnce(reshade::log::level::info, std::format("fill pass ran: {}, camera pair {}", reproject ? "reprojecting the scene depth" : "zeroing only", camera ? "captured" : "missing (identity)"), "fill");
  return true;
}

// The vectors and everything the consumer needs for this frame. valid is false until a scene draw wrote vectors this frame.
inline FrameData GetFrameData() {
  auto& state = internal::state;
  FrameData data;
  internal::Counters counters;
  bool last_frame_drawn = false;
  bool resolution_changed = false;
  {
    const std::lock_guard lock(state.mutex);
    counters = state.counters;
    last_frame_drawn = state.last_frame_drawn;
    resolution_changed = state.resolution_changed;
    data.valid = counters.drawn != 0 && state.texture != nullptr;
    data.filled = state.filled;
    data.vectors = state.texture;
    data.vectors_view = state.srv;
    data.frame_index = state.frame_index;
  }
  if (!data.valid) return data;

  D3D11_TEXTURE2D_DESC desc = {};
  data.vectors->GetDesc(&desc);
  data.width = desc.Width;
  data.height = desc.Height;
  data.jitter_pixels = {state.jitter_x.load(std::memory_order_relaxed), state.jitter_y.load(std::memory_order_relaxed)};
  data.matrices_valid = internal::GetCameraMatrices(&data);
  // Too few draws found their previous constants: a camera cut or a level change
  const bool lost_history = mv_capture::g_records_frame >= internal::PREVIOUS_FOUND_MIN_RECORDS
                            && mv_capture::g_prev_found_frame * internal::PREVIOUS_FOUND_RESET_DIVISOR < mv_capture::g_records_frame;
  data.reset = !last_frame_drawn || resolution_changed || !data.matrices_valid || lost_history;
  return data;
}

inline void Use(DWORD fdw_reason) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH: {
      if (internal::attached) return;
      auto& state = internal::state;
      int32_t enabled = 0;
      reshade::get_config_value(nullptr, internal::CONFIG_SECTION, internal::CONFIG_KEY, enabled);
      if (enabled == 0 && !telltale::dlaa::Wanted() && !telltale::dlaa::IsDlaaAvailable()) {
        reshade::log::message(reshade::log::level::info, "telltale: motion vectors off (DLAA is not available or requested), set [renodx-telltale-dev] MotionVectors=1 to turn them on (default 0)");
        return;
      }
      const auto title = CurrentTitle();
      state.layout = mv_layouts::FindLayout(title);
      if (state.layout == nullptr) {
        reshade::log::message(reshade::log::level::warning,
                              std::format("telltale: motion vectors inactive, no motion vector layout for {} (own vectors need a layout table; native AA stays)", DisplayName(title)).c_str());
        return;
      }
      state.active = true;
      internal::attached = true;

      renodx::utils::pipeline::RegisterOnInitCallback(internal::OnInitPipeline);
      renodx::utils::pipeline::RegisterOnDestroyCallback(internal::OnDestroyPipeline);
      reshade::register_event<reshade::addon_event::map_buffer_region>(mv_capture::OnMapBufferRegion);
      reshade::register_event<reshade::addon_event::unmap_buffer_region>(mv_capture::OnUnmapBufferRegion);
      reshade::register_event<reshade::addon_event::update_buffer_region>(mv_capture::OnUpdateBufferRegion);
      reshade::register_event<reshade::addon_event::destroy_resource>(mv_capture::OnDestroyResource);
      reshade::register_event<reshade::addon_event::present>(internal::OnPresent);
      reshade::register_event<reshade::addon_event::destroy_device>(internal::OnDestroyDevice);
      renodx::utils::command_action::Register(internal::DrawCallback{}, {.shader_hash = 0u, .command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW});
      if (state.layout->skinning_compute_hash != 0u) {
        renodx::utils::command_action::Register(
            internal::SkinningCallback{}, {.shader_hash = state.layout->skinning_compute_hash, .command_types = renodx::utils::command_action::COMMAND_TYPE_DISPATCH});
      }
      reshade::log::message(reshade::log::level::info, std::format("telltale: motion vectors on for {}: scene end 0x{:08X}, skinning compute 0x{:08X}, target slot {}", DisplayName(title),
                                                                   state.layout->scene_end_pixel_hash, state.layout->skinning_compute_hash, state.layout->patch.target_slot)
                                                           .c_str());
      break;
    }
    case DLL_PROCESS_DETACH:
      if (!internal::attached) return;
      internal::attached = false;
      internal::state.active = false;
      renodx::utils::command_action::Unregister(internal::SkinningCallback{});
      renodx::utils::command_action::Unregister(internal::DrawCallback{});
      reshade::unregister_event<reshade::addon_event::destroy_device>(internal::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::present>(internal::OnPresent);
      reshade::unregister_event<reshade::addon_event::destroy_resource>(mv_capture::OnDestroyResource);
      reshade::unregister_event<reshade::addon_event::update_buffer_region>(mv_capture::OnUpdateBufferRegion);
      reshade::unregister_event<reshade::addon_event::unmap_buffer_region>(mv_capture::OnUnmapBufferRegion);
      reshade::unregister_event<reshade::addon_event::map_buffer_region>(mv_capture::OnMapBufferRegion);
      renodx::utils::pipeline::UnregisterOnDestroyCallback(internal::OnDestroyPipeline);
      renodx::utils::pipeline::UnregisterOnInitCallback(internal::OnInitPipeline);
      break;
  }
}

}  // namespace telltale::motion_vectors

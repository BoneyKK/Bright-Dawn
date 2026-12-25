#include "app/hardware_3d.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <type_traits>

#include "app/hardware_shaders.h"
#include "debug/frame_log.h"
#include "nds/display_engine.h"
#include "nds/polygon_renderer.h"
#include "nds/video_memory.h"
#include "core/log.h"

namespace bd::app {

namespace {

using Scene = nds::HardwareScene;

constexpr int kAtlasSize = 2048;
constexpr int kScreenWidth = 256, kScreenHeight = 192;
constexpr std::uint32_t kScreenBytes = kScreenWidth * kScreenHeight * 4;
static_assert(sizeof(Scene::Vertex) == 44, "the vertex layout the shaders read");

// The scene shader's uniforms, as std140 lays them out.
struct SceneUniforms {
  float toon[32][4];
  float options[4];  // The alpha under which nothing is drawn; 1 for highlight; 1 for opaque; 1 for depth by w.
  float edge[4];     // x: how many pixels a DS pixel is wide (a pixel that near a polygon's side is on its edge);
                     // y: how much further a polygon drawn where it is as near may be (its margin, 0 to 1);
                     // z: 1 where the depth buffer holds 1 / w; w: 1 for such a polygon with MSAA, over depths
                     // of the graphics hardware's own.
  // The textures read from a kept capture (Scene::Texture::capture), by
  // their index in kCapturedShift's bits less 1: the pixel of the bank
  // that texel (0, 0) is in, and how many texels are the capture's.
  std::uint32_t captured[Hardware3D::kMostCaptured][4];
  // x: how many of the kept capture's pixels a pixel of its bank is, each
  // way; y: where its bank's 256 columns start (as wide as the scene).
  float kept[4];
};
constexpr std::uint32_t kBankBytes = 256 * 256 * 4;
static_assert(sizeof(Scene::Raster::Corner) == 24 && sizeof(Scene::Raster::Polygon) == 32,
              "the layout the rasterizer reads");

// The rasterizer's uniforms (shaders/raster.comp, finish.comp), as std140
// lays them out.
struct RasterUniforms {
  std::uint32_t size[4];     // Width, height, scale, polygons.
  std::uint32_t control[4];  // The control register, the alpha test's reference, 1 for w, edge width.
  std::uint32_t clear[4];    // Colour, depth, number (+256 translucent, +512 fog).
  std::uint32_t toon[8][4];
};
struct FinishUniforms {
  std::uint32_t size[4];     // Width, height, what is done (finish.comp), outline width.
  std::uint32_t clear[4];    // Number, depth.
  std::uint32_t edge_colours[2][4];
  std::uint32_t fog[4];      // Colour, offset, step.
  std::uint32_t fog_table[8][4];
};
constexpr std::uint32_t kRasterGroup = 64;  // Pixels of a line in a workgroup.
// The outline pass's uniforms (shaders/outline.frag), as std140 lays them out.
struct OutlineUniforms {
  std::uint32_t outline[4];  // The width in pixels.
  std::uint32_t bounds[4];   // Where it draws: left, top, right and bottom (past the last).
  float colours[8][4];       // The edge colours.
};

using ComposeUniforms = Hardware3D::ComposeUniforms;

// The clear depth as the scene shader writes depths: 24 bits.
std::uint32_t clear_depth_bits(const Scene& scene) {
  return static_cast<std::uint32_t>(std::clamp(scene.clear_depth, 0.0f, 1.0f) * 16777215.0f + 0.5f);
}

// Which of a run's pixels are drawn, as the scene shader's u_options.z
// says: 0 all, as they are; 1 all, as opaque ones; 2 those of less than full
// alpha; 3 those of full alpha, as opaque ones.
int pixels_drawn(Scene::Kind kind) {
  switch (kind) {
    case Scene::Kind::Opaque: return 1;
    case Scene::Kind::Translucent:
    case Scene::Kind::Overlay: return 2;
    case Scene::Kind::Solid: return 3;
    default: return 0;
  }
}

// What a run writes in the stencil buffer, or compares with it (the
// pipelines say which bits).
Uint8 stencil_reference(const Scene::Run& run) {
  const auto number = static_cast<Uint8>(run.number & 63);
  switch (run.kind) {
    case Scene::Kind::Opaque:
    case Scene::Kind::Solid:
    case Scene::Kind::ShadowGuard: return number;
    case Scene::Kind::Translucent:
    case Scene::Kind::Overlay: return static_cast<Uint8>(0x40 | number);
    case Scene::Kind::ShadowClear: return 0;
    case Scene::Kind::ShadowMask: return 0x80;
    case Scene::Kind::Shadow: return static_cast<Uint8>(0xC0 | number);
  }
  return 0;
}

std::uint32_t aligned(std::uint32_t n) { return (n + 255u) & ~255u; }

SDL_GPUShader* make_shader(SDL_GPUDevice* device, const std::uint8_t* code, std::size_t size, SDL_GPUShaderStage stage,
                           std::uint32_t samplers, std::uint32_t uniforms, std::uint32_t storage_buffers = 0) {
  SDL_GPUShaderCreateInfo info{};
  info.code_size = size;
  info.code = code;
  info.entrypoint = "main";
  info.format = SDL_GPU_SHADERFORMAT_SPIRV;
  info.stage = stage;
  info.num_samplers = samplers;
  info.num_storage_buffers = storage_buffers;
  info.num_uniform_buffers = uniforms;
  return SDL_CreateGPUShader(device, &info);
}

SDL_GPUComputePipeline* make_compute(SDL_GPUDevice* device, const std::uint8_t* code, std::size_t size,
                                     std::uint32_t samplers, std::uint32_t read_buffers, std::uint32_t written_buffers) {
  SDL_GPUComputePipelineCreateInfo info{};
  info.code_size = size;
  info.code = code;
  info.entrypoint = "main";
  info.format = SDL_GPU_SHADERFORMAT_SPIRV;
  info.num_samplers = samplers;
  info.num_readonly_storage_buffers = read_buffers;
  info.num_readwrite_storage_buffers = written_buffers;
  info.num_uniform_buffers = 1;
  info.threadcount_x = kRasterGroup;
  info.threadcount_y = 1;
  info.threadcount_z = 1;
  return SDL_CreateGPUComputePipeline(device, &info);
}

SDL_GPUTexture* make_texture(SDL_GPUDevice* device, SDL_GPUTextureFormat format, SDL_GPUTextureUsageFlags usage, int width,
                             int height, SDL_GPUSampleCount samples = SDL_GPU_SAMPLECOUNT_1) {
  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = format;
  info.usage = usage;
  info.width = static_cast<Uint32>(width);
  info.height = static_cast<Uint32>(height);
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  info.sample_count = samples;
  return SDL_CreateGPUTexture(device, &info);
}

SDL_GPUSampleCount sample_count(int samples) {
  return samples >= 8 ? SDL_GPU_SAMPLECOUNT_8 : samples >= 4 ? SDL_GPU_SAMPLECOUNT_4
                        : samples >= 2 ? SDL_GPU_SAMPLECOUNT_2 : SDL_GPU_SAMPLECOUNT_1;
}

}  // namespace

Hardware3D::~Hardware3D() {
  if (device_ == nullptr) return;
  wait_in_flight(0);
  release_targets();
  for (SDL_GPUGraphicsPipeline* p : scene_pipelines_)
    if (p != nullptr) SDL_ReleaseGPUGraphicsPipeline(device_, p);
  for (SDL_GPUGraphicsPipeline* p : msaa_pipelines_)
    if (p != nullptr) SDL_ReleaseGPUGraphicsPipeline(device_, p);
  for (SDL_GPUGraphicsPipeline* p : marks_pipelines_)
    if (p != nullptr) SDL_ReleaseGPUGraphicsPipeline(device_, p);
  for (SDL_GPUShader* sh : {scene_vertex_shader_, scene_fragment_shader_, scene_depth_shader_, scene_whole_shader_,
                            marks_fragment_shader_, marks_depth_shader_, marks_whole_shader_})
    if (sh != nullptr) SDL_ReleaseGPUShader(device_, sh);
  if (compose_pipeline_ != nullptr) SDL_ReleaseGPUGraphicsPipeline(device_, compose_pipeline_);
  for (SDL_GPUGraphicsPipeline* p :
       {engine2d_pipeline_, edges_pipeline_, nearby_pipeline_, outline_pipeline_, resolve_pipeline_, blur_pipeline_})
    if (p != nullptr) SDL_ReleaseGPUGraphicsPipeline(device_, p);
  for (SDL_GPUComputePipeline* p : {raster_pipeline_, finish_pipeline_})
    if (p != nullptr) SDL_ReleaseGPUComputePipeline(device_, p);
  if (nearest_ != nullptr) SDL_ReleaseGPUSampler(device_, nearest_);
  if (atlas_ != nullptr) SDL_ReleaseGPUTexture(device_, atlas_);
  if (fine_atlas_ != nullptr) SDL_ReleaseGPUTexture(device_, fine_atlas_);
  if (screen_ != nullptr) SDL_ReleaseGPUTexture(device_, screen_);
  if (bank_ != nullptr) SDL_ReleaseGPUTexture(device_, bank_);
  if (sides_ != nullptr) SDL_ReleaseGPUTexture(device_, sides_);
  if (transfer_ != nullptr) SDL_ReleaseGPUTransferBuffer(device_, transfer_);
  if (fine_transfer_ != nullptr) SDL_ReleaseGPUTransferBuffer(device_, fine_transfer_);
  for (SDL_GPUBuffer* b : {vertices_, corners_, polygons_, seams_, video_, layout_, lines_, palettes_, sprite_copies_, changes_,
                           put_map_buffer_})
    if (b != nullptr) SDL_ReleaseGPUBuffer(device_, b);
}

bool Hardware3D::make_scene_pipelines(SDL_GPUSampleCount samples, SDL_GPUGraphicsPipeline* (&out)[kScenePipelines],
                                      bool colour) {
  bool made = true;
  SDL_GPUVertexBufferDescription buffer{};
  buffer.slot = 0;
  buffer.pitch = sizeof(Scene::Vertex);
  buffer.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
  const std::array<SDL_GPUVertexAttribute, 4> attributes{{
      {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(Scene::Vertex, position)},
      {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(Scene::Vertex, texel)},
      {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, offsetof(Scene::Vertex, colour)},
      {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT4, offsetof(Scene::Vertex, info)},
  }};
  for (int index = 0; index < static_cast<int>(std::size(out)); ++index) {
    using Kind = Scene::Kind;
    // The pixels of full alpha of a translucent polygon are drawn as opaque ones.
    const bool by_w = index >= kScenePipelines / 2;
    const int which = index % (kScenePipelines / 2);
    const bool whole = which == kWholePipeline, as_near = !whole && which % 2 != 0;
    const auto drawn_as = whole ? Kind::Opaque : static_cast<Kind>(which / 2);
    const auto kind = drawn_as == Kind::Solid ? Kind::Opaque : drawn_as;
    // Depths by w kept as 1 / w: the nearest is the largest.
    const bool inverse = by_w && keeps_inverse_w();
    const bool coloured = kind == Kind::Opaque || kind == Kind::Translucent || kind == Kind::Overlay || kind == Kind::Shadow;
    // The colour, and the depths and fog marks (the depth where the
    // polygon keeps its depth, the mark times the polygon's: kept where
    // every polygon drawn on the pixel takes fog), and the numbers of
    // opaque polygons (for outlines above the DS's resolution), with a
    // mark in blue for any polygon (for MSAA's coverage).
    std::array<SDL_GPUColorTargetDescription, 3> targets{};
    SDL_GPUColorTargetDescription& target = targets[0];
    for (SDL_GPUColorTargetDescription& t : targets) t.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    SDL_GPUColorTargetBlendState& fog = targets[1].blend_state;
    if (kind != Kind::Opaque) {
      targets[2].blend_state.enable_color_write_mask = true;
      targets[2].blend_state.color_write_mask = coloured ? SDL_GPU_COLORCOMPONENT_B : 0;
    }
    if (!coloured) {
      fog.enable_color_write_mask = true;
      fog.color_write_mask = 0;
    } else if (kind != Kind::Opaque) {
      fog.enable_blend = true;
      fog.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
      fog.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
      fog.color_blend_op = SDL_GPU_BLENDOP_ADD;
      fog.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
      fog.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
      fog.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
      if (kind != Kind::Translucent) {
        fog.enable_color_write_mask = true;
        fog.color_write_mask = SDL_GPU_COLORCOMPONENT_A;
      }
    }
    if (!coloured) {
      target.blend_state.enable_color_write_mask = true;
      target.blend_state.color_write_mask = 0;
    } else if (kind != Kind::Opaque) {
      // Colours are kept times their alpha: "over".
      target.blend_state.enable_blend = true;
      target.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
      target.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
      target.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
      target.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
      target.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
      target.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    }
    SDL_GPUGraphicsPipelineCreateInfo info{};
    info.vertex_shader = scene_vertex_shader_;
    // The graphics hardware's own depth, tested before the shader runs, but
    // where the shader has to work it out.
    info.fragment_shader = as_near || (by_w && !inverse) ? (colour ? scene_depth_shader_ : marks_depth_shader_)
                           : whole                       ? (colour ? scene_whole_shader_ : marks_whole_shader_)
                                                         : (colour ? scene_fragment_shader_ : marks_fragment_shader_);
    info.vertex_input_state.vertex_buffer_descriptions = &buffer;
    info.vertex_input_state.num_vertex_buffers = 1;
    info.vertex_input_state.vertex_attributes = attributes.data();
    info.vertex_input_state.num_vertex_attributes = static_cast<Uint32>(attributes.size());
    info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;  // The geometry engine has culled.
    info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    // The device is made without depth clamping (SDL's renderer leaves it
    // off), and every depth is within the picture's.
    info.rasterizer_state.enable_depth_clip = true;
    info.depth_stencil_state.enable_depth_test = kind != Kind::ShadowClear && kind != Kind::ShadowGuard;
    info.depth_stencil_state.enable_depth_write = kind == Kind::Opaque || kind == Kind::Translucent;
    info.depth_stencil_state.compare_op =
        inverse ? (as_near ? SDL_GPU_COMPAREOP_GREATER_OR_EQUAL : SDL_GPU_COMPAREOP_GREATER)
                : (as_near ? SDL_GPU_COMPAREOP_LESS_OR_EQUAL : SDL_GPU_COMPAREOP_LESS);
    if (stencil_) {
      // A byte for each pixel (stencil_reference() gives what is written):
      // the low six bits, the number of the last polygon drawn on it; 64,
      // that polygon is translucent; 128, marked by a shadow mask.
      SDL_GPUStencilOpState op{};
      op.fail_op = SDL_GPU_STENCILOP_KEEP;
      op.depth_fail_op = SDL_GPU_STENCILOP_KEEP;
      op.pass_op = SDL_GPU_STENCILOP_REPLACE;
      op.compare_op = SDL_GPU_COMPAREOP_ALWAYS;
      Uint8 compare = 0, write = 0x7F;
      switch (kind) {
        case Kind::Opaque:
        case Kind::Solid: break;
        case Kind::Translucent:
        case Kind::Overlay:
          // Not over translucent pixels of the same polygon number.
          op.compare_op = SDL_GPU_COMPAREOP_NOT_EQUAL;
          compare = 0x7F;
          break;
        case Kind::ShadowClear: write = 0x80; break;
        case Kind::ShadowMask:
          op.pass_op = SDL_GPU_STENCILOP_KEEP;
          op.depth_fail_op = SDL_GPU_STENCILOP_REPLACE;
          write = 0x80;
          break;
        case Kind::ShadowGuard:
          op.compare_op = SDL_GPU_COMPAREOP_EQUAL;
          compare = 0x7F;
          write = 0x80;
          break;
        case Kind::Shadow:
          op.compare_op = SDL_GPU_COMPAREOP_EQUAL;
          compare = 0x80;
          break;
      }
      info.depth_stencil_state.front_stencil_state = op;
      info.depth_stencil_state.back_stencil_state = op;
      info.depth_stencil_state.compare_mask = compare;
      info.depth_stencil_state.write_mask = write;
      info.depth_stencil_state.enable_stencil_test = true;
    }
    const std::size_t first_target = colour ? 0 : 1;
    info.target_info.color_target_descriptions = targets.data() + first_target;
    info.target_info.num_color_targets = static_cast<Uint32>(targets.size() - first_target);
    info.target_info.depth_stencil_format = depth_format_;
    info.target_info.has_depth_stencil_target = true;
    info.multisample_state.sample_count = samples;
    out[index] = SDL_CreateGPUGraphicsPipeline(device_, &info);
    made = made && out[index] != nullptr;
  }
  return made;
}

bool Hardware3D::open(SDL_Renderer* renderer, std::string& error, bool float_depth) {
  SDL_GPUDevice* device = SDL_GetGPURendererDevice(renderer);
  if (device == nullptr) {
    error = "the window is not drawn through SDL's GPU API";
    return false;
  }
  if ((SDL_GetGPUShaderFormats(device) & SDL_GPU_SHADERFORMAT_SPIRV) == 0) {
    error = std::string("the graphics device (") + SDL_GetGPUDeviceDriver(device) + ") does not take SPIR-V shaders";
    return false;
  }
  renderer_ = renderer;
  device_ = device;
  const auto fail = [&](const char* what) {
    error = std::string("cannot make the ") + what + ": " + SDL_GetError();
    return false;
  };

  SDL_GPUShader* scene_vertex = make_shader(device, shaders::kSceneVert, sizeof shaders::kSceneVert,
                                            SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
  SDL_GPUShader* scene_fragment = make_shader(device, shaders::kSceneFrag, sizeof shaders::kSceneFrag,
                                              SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1, 1);
  SDL_GPUShader* scene_depth = make_shader(device, shaders::kSceneDepthFrag, sizeof shaders::kSceneDepthFrag,
                                           SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1, 1);
  SDL_GPUShader* scene_whole = make_shader(device, shaders::kSceneWholeFrag, sizeof shaders::kSceneWholeFrag,
                                           SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1, 1);
  SDL_GPUShader* compose_vertex = make_shader(device, shaders::kComposeVert, sizeof shaders::kComposeVert,
                                              SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
  SDL_GPUShader* compose_fragment = make_shader(device, shaders::kComposeFrag, sizeof shaders::kComposeFrag,
                                                SDL_GPU_SHADERSTAGE_FRAGMENT, 8, 1, 2);
  SDL_GPUShader* engine2d_fragment = make_shader(device, shaders::kEngine2dFrag, sizeof shaders::kEngine2dFrag,
                                                 SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 1, 6);
  SDL_GPUShader* edges_fragment = make_shader(device, shaders::kEdgesFrag, sizeof shaders::kEdgesFrag,
                                              SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
  SDL_GPUShader* nearby_fragment = make_shader(device, shaders::kNearbyFrag, sizeof shaders::kNearbyFrag,
                                               SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
  SDL_GPUShader* outline_fragment = make_shader(device, shaders::kOutlineFrag, sizeof shaders::kOutlineFrag,
                                                SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1);
  SDL_GPUShader* resolve_fragment = make_shader(device, shaders::kResolveFrag, sizeof shaders::kResolveFrag,
                                                SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
  SDL_GPUShader* blur_fragment = make_shader(device, shaders::kBlurFrag, sizeof shaders::kBlurFrag,
                                             SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
  SDL_GPUShader* marks_fragment = make_shader(device, shaders::kSceneMarksFrag, sizeof shaders::kSceneMarksFrag,
                                              SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1, 1);
  SDL_GPUShader* marks_depth = make_shader(device, shaders::kSceneMarksDepthFrag, sizeof shaders::kSceneMarksDepthFrag,
                                           SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1, 1);
  SDL_GPUShader* marks_whole = make_shader(device, shaders::kSceneMarksWholeFrag, sizeof shaders::kSceneMarksWholeFrag,
                                           SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1, 1);
  const bool shaders_made = scene_vertex && scene_fragment && scene_depth && scene_whole && marks_fragment && marks_depth &&
                            marks_whole && compose_vertex &&
                            compose_fragment && engine2d_fragment &&
                            edges_fragment && nearby_fragment && outline_fragment && resolve_fragment && blur_fragment;

  // The depth buffer: the most exact format the device has, with a stencil
  // buffer if it can.
  for (SDL_GPUTextureFormat f : {SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT, SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT,
                                 SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTUREFORMAT_D24_UNORM,
                                 SDL_GPU_TEXTUREFORMAT_D16_UNORM}) {
    if (!float_depth && (f == SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT || f == SDL_GPU_TEXTUREFORMAT_D32_FLOAT)) continue;
    if (SDL_GPUTextureSupportsFormat(device, f, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
      depth_format_ = f;
      stencil_ = f == SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT || f == SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT;
      break;
    }
  }

  if (shaders_made) {
    scene_vertex_shader_ = scene_vertex;
    scene_fragment_shader_ = scene_fragment;
    scene_depth_shader_ = scene_depth;
    scene_whole_shader_ = scene_whole;
    marks_fragment_shader_ = marks_fragment;
    marks_depth_shader_ = marks_depth;
    marks_whole_shader_ = marks_whole;
    make_scene_pipelines(SDL_GPU_SAMPLECOUNT_1, scene_pipelines_);
    SDL_GPUColorTargetDescription target{};
    target.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    SDL_GPUGraphicsPipelineCreateInfo info{};
    info.vertex_shader = compose_vertex;
    info.fragment_shader = compose_fragment;
    info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    info.rasterizer_state.enable_depth_clip = true;
    info.target_info.color_target_descriptions = &target;
    info.target_info.num_color_targets = 1;
    compose_pipeline_ = SDL_CreateGPUGraphicsPipeline(device, &info);
    info.fragment_shader = engine2d_fragment;
    engine2d_pipeline_ = SDL_CreateGPUGraphicsPipeline(device, &info);
    info.fragment_shader = resolve_fragment;
    resolve_pipeline_ = SDL_CreateGPUGraphicsPipeline(device, &info);
    info.fragment_shader = blur_fragment;
    blur_pipeline_ = SDL_CreateGPUGraphicsPipeline(device, &info);
    target.format = SDL_GPU_TEXTUREFORMAT_R8G8_UNORM;
    info.fragment_shader = edges_fragment;
    edges_pipeline_ = SDL_CreateGPUGraphicsPipeline(device, &info);
    target.format = SDL_GPU_TEXTUREFORMAT_R8_UNORM;
    info.fragment_shader = nearby_fragment;
    nearby_pipeline_ = SDL_CreateGPUGraphicsPipeline(device, &info);
    target.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    info.fragment_shader = outline_fragment;
    outline_pipeline_ = SDL_CreateGPUGraphicsPipeline(device, &info);
    raster_pipeline_ = make_compute(device, shaders::kRasterComp, sizeof shaders::kRasterComp, 1, 3, 1);
    finish_pipeline_ = make_compute(device, shaders::kFinishComp, sizeof shaders::kFinishComp, 0, 1, 1);
  }
  for (SDL_GPUShader* s :
       {compose_vertex, compose_fragment, engine2d_fragment, edges_fragment, nearby_fragment, outline_fragment,
        resolve_fragment, blur_fragment})
    if (s != nullptr) SDL_ReleaseGPUShader(device, s);

  bool made = shaders_made;
  if (!made) {
    fail("3D shaders");
  } else if (depth_format_ == SDL_GPU_TEXTUREFORMAT_INVALID) {
    error = "the graphics device has no depth buffer format";
    made = false;
  } else if (std::count(std::begin(scene_pipelines_), std::end(scene_pipelines_), nullptr) != 0 || !compose_pipeline_ ||
             !raster_pipeline_ || !finish_pipeline_ || !engine2d_pipeline_ || !edges_pipeline_ || !nearby_pipeline_ ||
             !outline_pipeline_ || !resolve_pipeline_ || !blur_pipeline_) {
    made = fail("3D pipelines");
  }
  if (made) {
    SDL_GPUSamplerCreateInfo sampler{};
    sampler.min_filter = SDL_GPU_FILTER_NEAREST;
    sampler.mag_filter = SDL_GPU_FILTER_NEAREST;
    sampler.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sampler.address_mode_u = sampler.address_mode_v = sampler.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    nearest_ = SDL_CreateGPUSampler(device, &sampler);
    atlas_ = make_texture(device, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, kAtlasSize, kAtlasSize);
    screen_ = make_texture(device, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                           SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, kScreenWidth, kScreenHeight);
    bank_ = make_texture(device, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, 256, 256);
    sides_ = make_texture(device, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                          SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
                          2 * nds::DisplayEngine::kSideColumns, kScreenHeight);
    if (nearest_ == nullptr || atlas_ == nullptr || screen_ == nullptr || bank_ == nullptr) made = fail("3D textures");
  }
  if (!made) return false;  // What was made is let go by the destructor.
  log::writef(log::Level::Info, "3d", "the graphics hardware draws 3D scenes (%s, depth buffer format %d, %s)",
              SDL_GetGPUDeviceDriver(device), static_cast<int>(depth_format_),
              stencil_ ? "with polygon numbers and shadows" : "without polygon numbers or shadows");
  return true;
}

void Hardware3D::release_msaa_targets() {
  for (SDL_GPUTexture** t : {&msaa_colour_, &msaa_fog_, &msaa_numbers_, &msaa_depth_, &coverage_}) {
    if (*t != nullptr) SDL_ReleaseGPUTexture(device_, *t);
    *t = nullptr;
  }
}

void Hardware3D::release_targets() {
  for (SDL_Texture*& t : smaller_shown_) {
    if (t != nullptr) SDL_DestroyTexture(t);
    t = nullptr;
  }
  for (SDL_GPUTexture*& t : smaller_) {
    if (t != nullptr) SDL_ReleaseGPUTexture(device_, t);
    t = nullptr;
  }
  smaller_size_ = {};
  forget_screens();
  for (auto* textures : {&shown_, &small_shown_})
    for (SDL_Texture*& t : *textures) {
      if (t != nullptr) SDL_DestroyTexture(t);
      t = nullptr;
    }
  for (auto* textures : {&outputs_, &small_outputs_})
    for (SDL_GPUTexture*& t : *textures) {
      if (t != nullptr) SDL_ReleaseGPUTexture(device_, t);
      t = nullptr;
    }
  small_ = enlarged_ = {};
  for (Kept& k : kept_) {
    if (k.texture != nullptr) SDL_ReleaseGPUTexture(device_, k.texture);
    k = Kept{};
  }
  for (Kept& k : chain_) {
    if (k.texture != nullptr) SDL_ReleaseGPUTexture(device_, k.texture);
    k = Kept{};
  }
  for (SDL_GPUTexture* t : {scene_target_, fog_marks_, numbers_, depth_, edges_, nearby_, outlines_, blurred_, blurred_across_})
    if (t != nullptr) SDL_ReleaseGPUTexture(device_, t);
  scene_target_ = fog_marks_ = numbers_ = depth_ = edges_ = nearby_ = outlines_ = blurred_ = blurred_across_ = nullptr;
  release_msaa_targets();
  msaa_missing_ = false;
  covered_now_ = false;
  blurred_from_ = 0;
  outlined_ = false;
  for (SDL_GPUBuffer* b : {layers_, finished_})
    if (b != nullptr) SDL_ReleaseGPUBuffer(device_, b);
  layers_ = finished_ = nullptr;
  scale_ = 0;
  width_ = 0;
  scene_drawn_ = 0;
  rasterized_ = false;
}

void Hardware3D::set_anti_aliasing(int samples) {
  if (device_ == nullptr) return;
  // The most points a pixel at or below `samples` that the colour and depth
  // targets both take, or else the fewest above it (some devices have 4x
  // alone).
  const auto takes = [&](int n) {
    return SDL_GPUTextureSupportsSampleCount(device_, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, sample_count(n)) &&
           SDL_GPUTextureSupportsSampleCount(device_, depth_format_, sample_count(n));
  };
  int chosen = 1;
  if (samples > 1) {
    for (int n : {8, 4, 2})
      if (n <= samples && takes(n)) {
        chosen = n;
        break;
      }
    for (int n : {2, 4, 8})
      if (chosen == 1 && n > samples && takes(n)) chosen = n;
  }
  if (chosen == msaa_samples_) return;
  wait_in_flight(0);
  const auto release = [&] {
    for (auto* pipelines : {&msaa_pipelines_, &marks_pipelines_})
      for (SDL_GPUGraphicsPipeline*& p : *pipelines) {
        if (p != nullptr) SDL_ReleaseGPUGraphicsPipeline(device_, p);
        p = nullptr;
      }
  };
  release();
  if (chosen > 1 && !(make_scene_pipelines(sample_count(chosen), msaa_pipelines_) &&
                      make_scene_pipelines(SDL_GPU_SAMPLECOUNT_1, marks_pipelines_, false))) {
    log::writef(log::Level::Warning, "3d", "cannot make the pipelines for MSAA %dx, so it is off: %s", chosen,
                SDL_GetError());
    release();
    chosen = 1;
  }
  if (chosen != samples)
    log::writef(log::Level::Info, "3d", "MSAA %dx asked for; the graphics device draws %dx", samples, chosen);
  msaa_samples_ = chosen;
  release_targets();
}

SDL_Texture* Hardware3D::as_shown(SDL_GPUTexture* texture, int width, int height) const {
  const SDL_PropertiesID props = SDL_CreateProperties();
  SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, texture);
  SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_RGBA32);
  SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STATIC);
  SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, width);
  SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, height);
  SDL_Texture* const shown = SDL_CreateTextureWithProperties(renderer_, props);
  SDL_DestroyProperties(props);
  if (shown != nullptr) SDL_SetTextureBlendMode(shown, SDL_BLENDMODE_NONE);
  return shown;
}

bool Hardware3D::make_targets(int scale) {
  ++frame_log::state().counts.targets_made;
  release_targets();
  const int width = picture_width(scale, aspect_), height = kScreenHeight * scale;
  const SDL_GPUTextureUsageFlags colour = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
  bool made = true;
  const auto make = [&](SDL_GPUTextureFormat format, SDL_GPUTextureUsageFlags usage, int lines = kScreenHeight,
                        int across = 0) {
    SDL_GPUTexture* t = make_texture(device_, format, usage, across != 0 ? across : width, lines * scale);
    made = made && t != nullptr;
    return t;
  };
  scene_target_ = make(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, colour);
  fog_marks_ = make(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, colour);
  numbers_ = make(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, colour);
  outlines_ = make(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, colour);
  // A bit for each pixel (shaders/edges.frag).
  edges_ = make_texture(device_, SDL_GPU_TEXTUREFORMAT_R8G8_UNORM, colour, (width + 15) / 16, height);
  // A pixel for each block of 16 by 16 (shaders/nearby.frag).
  nearby_ = make_texture(device_, SDL_GPU_TEXTUREFORMAT_R8_UNORM, colour, (width + 15) / 16, height / 16);
  made = made && edges_ != nullptr && nearby_ != nullptr;
  depth_ = make(depth_format_, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
  const auto make_buffer = [&](SDL_GPUBufferUsageFlags usage, std::uint32_t bytes_a_pixel) {
    SDL_GPUBufferCreateInfo info{};
    info.usage = usage;
    info.size = static_cast<Uint32>(width) * static_cast<Uint32>(height) * bytes_a_pixel;
    SDL_GPUBuffer* b = SDL_CreateGPUBuffer(device_, &info);
    made = made && b != nullptr;
    return b;
  };
  layers_ = make_buffer(SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE | SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ, 16);
  finished_ = make_buffer(SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE | SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, 4);
  // A kept capture is its bank of video memory, 256 by 256, as wide as the
  // scene.
  for (Kept& k : kept_) k.texture = make(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, colour, 256);
  for (std::size_t i = 0; i < outputs_.size() && made; ++i) {
    outputs_[i] = make(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, colour);
    small_outputs_[i] = make_texture(device_, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, colour, kScreenWidth, kScreenHeight);
    if (!made || small_outputs_[i] == nullptr) {
      made = false;
      break;
    }
    shown_[i] = as_shown(outputs_[i], width, height);
    small_shown_[i] = as_shown(small_outputs_[i], kScreenWidth, kScreenHeight);
    made = shown_[i] != nullptr && small_shown_[i] != nullptr;
  }
  if (!made) {
    log::warning("3d", std::string("cannot make the 3D targets at ") + std::to_string(scale) + " times: " + SDL_GetError());
    release_targets();
    return false;
  }
  // Anti-aliasing (set_anti_aliasing), where the DS's own is not drawn: the
  // largest targets, made last, so that where they do not fit in the
  // graphics memory the others are there and the scene is drawn without it.
  if (msaa_samples_ > 1 && (scale > 1 || wide_)) {
    const auto samples = sample_count(msaa_samples_);
    const auto make_msaa = [&](SDL_GPUTextureFormat format, SDL_GPUTextureUsageFlags usage) {
      return make_texture(device_, format, usage, width, height, samples);
    };
    msaa_colour_ = make_msaa(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
    msaa_fog_ = make_msaa(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
    msaa_numbers_ = make_msaa(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
    coverage_ = make_texture(device_, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, colour, width, height);
    if (!refuse_msaa_targets_) msaa_depth_ = make_msaa(depth_format_, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
    if (msaa_colour_ == nullptr || msaa_fog_ == nullptr || msaa_numbers_ == nullptr || msaa_depth_ == nullptr ||
        coverage_ == nullptr) {
      log::writef(log::Level::Warning, "3d",
                  "cannot make the targets for MSAA %dx at %d times the DS's resolution, so it is off there: %s",
                  msaa_samples_, scale, SDL_GetError());
      release_msaa_targets();
      msaa_missing_ = true;
    }
  }
  scale_ = scale;
  width_ = width;
  log::writef(log::Level::Info, "3d", "3D scenes drawn at %d times the DS's resolution (%d by %d%s)", scale, width,
              height, wide_ ? (", wide " + std::string(aspect_.name())).c_str() : "");
  return true;
}

bool Hardware3D::allocate(int width, int height, Place& place) {
  if (width > kAtlasSize || height > kAtlasSize) return false;
  if (shelf_x_ + width > kAtlasSize) {
    shelf_y_ += shelf_height_;
    shelf_x_ = shelf_height_ = 0;
  }
  if (shelf_y_ + height > kAtlasSize) return false;
  place = {static_cast<std::uint16_t>(shelf_x_), static_cast<std::uint16_t>(shelf_y_)};
  shelf_x_ += width;
  shelf_height_ = std::max(shelf_height_, height);
  return true;
}

void Hardware3D::forget_fine() {
  if (fine_transfer_ != nullptr) SDL_ReleaseGPUTransferBuffer(device_, fine_transfer_);
  fine_transfer_ = nullptr;
  fine_pending_.clear();
  fine_placed_.clear();
  fine_shelf_x_ = fine_shelf_y_ = fine_shelf_height_ = 0;
}

void Hardware3D::place_fine(const nds::HardwareScene& scene, const std::vector<bool>& placed,
                            std::vector<std::uint32_t>& places) {
  fine_pending_.clear();
  fine_drawn_ = 0;
  // Only above 1x: at the DS's resolution the scene is the DS's.
  if (scale_ <= 1 || no_fine_atlas_) return;
  const auto wanted = [&](std::size_t i) {
    const Scene::Texture& t = scene.textures[i];
    return t.fine != nullptr && t.capture == 0 && placed[i];
  };
  constexpr int kStep = static_cast<int>(Scene::kFineStep);
  static_assert(kFineAtlasSize / kStep <= 256, "a place in steps has eight bits each way");
  const auto stepped = [](int size) { return (size + kStep - 1) / kStep * kStep; };
  // What of the scene is there, and what else.
  std::int64_t needed = 0;
  bool any = false, all = true;
  for (std::size_t i = 0; i < scene.textures.size(); ++i) {
    if (!wanted(i)) continue;
    any = true;
    const auto it = fine_placed_.find(scene.textures[i].fine.get());
    if (it == fine_placed_.end()) all = false;
    else needed += std::int64_t{it->second.width} * it->second.height;
  }
  if (!any) return;
  if (fine_atlas_ == nullptr) {
    fine_atlas_ = make_texture(device_, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, kFineAtlasSize,
                               kFineAtlasSize);
    if (fine_atlas_ == nullptr) {
      no_fine_atlas_ = true;
      log::warning("3d", std::string("no memory for the finer textures of mods, which are drawn in the game's size: ") + SDL_GetError());
      return;
    }
    log::info("3d", "the finer textures of mods are drawn");
  }
  const auto place = [&](int width, int height, Place& at) {
    if (fine_shelf_x_ + width > kFineAtlasSize) {
      fine_shelf_y_ += fine_shelf_height_;
      fine_shelf_x_ = fine_shelf_height_ = 0;
    }
    if (width > kFineAtlasSize || fine_shelf_y_ + height > kFineAtlasSize) return false;
    at = {static_cast<std::uint16_t>(fine_shelf_x_), static_cast<std::uint16_t>(fine_shelf_y_)};
    fine_shelf_x_ += width;
    fine_shelf_height_ = std::max(fine_shelf_height_, height);
    return true;
  };
  // The new ones, the tallest first, so that the shelves are well used.
  const auto put_all = [&] {
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < scene.textures.size(); ++i)
      if (wanted(i) && !fine_placed_.contains(scene.textures[i].fine.get())) order.push_back(i);
    const auto height = [&](std::size_t i) { return scene.textures[i].height * scene.textures[i].fine->factor; };
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return height(a) > height(b); });
    bool fits = true;
    for (const std::size_t i : order) {
      const Scene::Texture& t = scene.textures[i];
      if (fine_placed_.contains(t.fine.get())) continue;  // Two textures of one picture.
      FinePlaced p{t.fine, t.width * t.fine->factor, stepped(t.width * t.fine->factor), stepped(height(i)), {}};
      if (t.fine->pixels->size() != static_cast<std::size_t>(t.width * t.fine->factor) * static_cast<std::size_t>(height(i)) ||
          !place(p.width, p.height, p.place)) {
        fits = false;
        continue;
      }
      fine_pending_.push_back(&fine_placed_.emplace(t.fine.get(), std::move(p)).first->second);
    }
    return fits;
  };
  if (!all && !put_all()) {
    // Full. It starts again with this scene's, if at least half of it is
    // others'; or if any is, but then only now and then: a scene with more
    // than it holds would else bring all of them up again each time.
    std::int64_t there = 0;
    for (const auto& [fine, p] : fine_placed_) there += std::int64_t{p.width} * p.height;
    for (const FinePlaced* p : fine_pending_) needed += std::int64_t{p->width} * p->height;
    bool fits = false;
    if (there >= needed * 2 || (there > needed && scene_passes_ >= fine_next_start_)) {
      fine_next_start_ = scene_passes_ + 60;
      forget_fine();
      fits = put_all();
    }
    if (!fits && !fine_full_noted_) {
      fine_full_noted_ = true;
      log::warning("3d", "a scene's finer textures of mods do not all fit in their atlas; some are drawn in the game's size");
    }
  }
  // The new ones go up from a buffer of their own, let go of afterwards: they
  // can be many times what a scene takes otherwise.
  std::uint32_t bytes = 0;
  for (const FinePlaced* p : fine_pending_) bytes += aligned(p->bytes());
  if (bytes != 0) {
    SDL_GPUTransferBufferCreateInfo info{};
    info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    info.size = bytes;
    fine_transfer_ = SDL_CreateGPUTransferBuffer(device_, &info);
    auto* mapped = fine_transfer_ != nullptr
                       ? static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(device_, fine_transfer_, false))
                       : nullptr;
    if (mapped == nullptr) {
      log::warning("3d", std::string("no memory to bring up the finer textures of mods, which are drawn in the game's size: ") + SDL_GetError());
      forget_fine();
      no_fine_atlas_ = true;
      return;
    }
    for (const FinePlaced* p : fine_pending_) {
      std::memcpy(mapped, p->fine->pixels->data(), p->bytes());
      mapped += aligned(p->bytes());
    }
    SDL_UnmapGPUTransferBuffer(device_, fine_transfer_);
  }
  places.assign(scene.textures.size(), kNoFine);
  for (std::size_t i = 0; i < scene.textures.size(); ++i) {
    if (!wanted(i)) continue;
    const auto it = fine_placed_.find(scene.textures[i].fine.get());
    if (it == fine_placed_.end()) continue;
    places[i] = it->second.place.x / Scene::kFineStep | it->second.place.y / Scene::kFineStep << 8;
    ++fine_drawn_;
  }
}

bool Hardware3D::ensure_transfer(std::uint32_t bytes) {
  if (transfer_ != nullptr && transfer_size_ >= bytes) return true;
  if (transfer_ != nullptr) SDL_ReleaseGPUTransferBuffer(device_, transfer_);
  SDL_GPUTransferBufferCreateInfo info{};
  info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
  info.size = std::max(bytes, transfer_size_ * 2);
  transfer_ = SDL_CreateGPUTransferBuffer(device_, &info);
  transfer_size_ = transfer_ != nullptr ? info.size : 0;
  return transfer_ != nullptr;
}

bool Hardware3D::ensure_vertex_buffer(std::uint32_t bytes) {
  if (vertices_ != nullptr && vertices_size_ >= bytes) return true;
  if (vertices_ != nullptr) SDL_ReleaseGPUBuffer(device_, vertices_);
  SDL_GPUBufferCreateInfo info{};
  info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
  info.size = std::max({bytes, vertices_size_ * 2, std::uint32_t{1} << 16});
  vertices_ = SDL_CreateGPUBuffer(device_, &info);
  vertices_size_ = vertices_ != nullptr ? info.size : 0;
  return vertices_ != nullptr;
}

bool Hardware3D::ensure_storage(SDL_GPUBuffer*& buffer, std::uint32_t& size, std::uint32_t bytes, bool graphics,
                                bool both) {
  if (buffer != nullptr && size >= bytes) return true;
  if (buffer != nullptr) SDL_ReleaseGPUBuffer(device_, buffer);
  SDL_GPUBufferCreateInfo info{};
  info.usage = both       ? SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ | SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ
               : graphics ? SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ
                          : SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ;
  info.size = std::max({bytes, size * 2, std::uint32_t{1} << 12});
  buffer = SDL_CreateGPUBuffer(device_, &info);
  size = buffer != nullptr ? info.size : 0;
  return buffer != nullptr;
}

bool Hardware3D::ready(int scale) {
  if (device_ == nullptr) return false;
  scale = std::clamp(scale, 1, kLargestScale);
  return scale == scale_ || make_targets(scale);
}

void Hardware3D::put_lines(const nds::CaptureLines& lines) {
  for (std::size_t y = 0; y < lines.lines.size(); ++y) {
    const nds::CaptureLines::Line& l = lines.lines[y];
    float* m = &put_map_[y * 8];
    m[0] = static_cast<float>(l.x0);
    m[1] = static_cast<float>(l.y0);
    m[2] = l.pa;
    m[3] = l.pc;
    m[4] = l.pb;
    m[5] = l.pd;
    m[6] = l.row;
    m[7] = static_cast<float>((l.on ? 1u : 0u) | (l.repeated ? 2u : 0u) | std::uint32_t{l.rows} << 2);
  }
}

bool Hardware3D::turned(const nds::CaptureLines& lines) {
  for (const nds::CaptureLines::Line& l : lines.lines)
    if (l.on && (l.pa != 256 || l.pb != 0 || l.pc != 0 || l.pd != 256)) return true;
  return false;
}

const Hardware3D::Kept* Hardware3D::kept(std::uint64_t number) const {
  if (number == 0) return nullptr;
  for (const Kept& k : kept_)
    if (k.number == number) return &k;
  for (const Kept& k : chain_)
    if (k.number == number) return &k;
  return nullptr;
}

bool Hardware3D::capture(const nds::HardwareScene& scene, const nds::CaptureRecipe& recipe,
                         const std::vector<std::uint32_t>& source, std::uint64_t number, int scale,
                         const std::array<std::uint64_t, kConsoleKept>& keep, const std::vector<std::uint32_t>* sides) {
  if (!ready(scale)) return false;
  const Kept* read = kept(recipe.second_capture);
  const Kept* put = kept(recipe.put_capture);
  // In place of one the console no longer keeps (`keep`), else of the
  // oldest; not of one it reads.
  const auto kept_there = [&](const Kept& k) {
    return k.number != 0 && k.number != number && std::find(keep.begin(), keep.end(), k.number) != keep.end();
  };
  Kept* into = nullptr;
  for (Kept& k : kept_) {
    if (&k == read || &k == put) continue;
    if (into == nullptr || (kept_there(*into) && !kept_there(k)) ||
        (kept_there(*into) == kept_there(k) && k.number < into->number))
      into = &k;
  }
  into->number = 0;
  if (!capture_into(scene, recipe, source, *into, read, nullptr, sides)) return false;
  into->number = number;
  into->contents = ++contents_;
  return true;
}

std::uint64_t Hardware3D::capture_between(const nds::HardwareScene& scene, const nds::CaptureRecipe& recipe,
                                          const std::vector<std::uint32_t>& source, int scale, float first,
                                          float second, float loss, bool go_on,
                                          const std::vector<std::uint32_t>* sides) {
  if (!ready(scale)) return 0;
  Kept& into = chain_[1 - chain_at_];
  if (into.texture == nullptr) {
    into.texture = make_texture(device_, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, width_, 256 * scale_);
    if (into.texture == nullptr) return 0;
  }
  const Kept& last = chain_[chain_at_];
  const Kept* second_source = go_on && last.number != 0 ? &last : kept(recipe.second_capture);
  const std::array<float, 3> weights = {first, second, loss};
  into.number = 0;
  if (!capture_into(scene, recipe, source, into, second_source, &weights, sides)) return 0;
  into.number = kChainNumbers | ++chain_numbers_;
  into.contents = ++contents_;
  chain_at_ = 1 - chain_at_;
  return into.number;
}

void Hardware3D::ComposeUniforms::set_scroll_3d(const std::array<std::int16_t, 192>& scroll) {
  for (std::size_t line = 0; line < scroll.size(); line += 2) {
    const std::uint32_t pair = static_cast<std::uint16_t>(scroll[line]) |
                               static_cast<std::uint32_t>(static_cast<std::uint16_t>(scroll[line + 1])) << 16;
    scroll_3d[line / 8][(line / 2) % 4] = pair;
  }
}

bool Hardware3D::capture_into(const nds::HardwareScene& scene, const nds::CaptureRecipe& recipe,
                              const std::vector<std::uint32_t>& source, Kept& into, const Kept* read,
                              const std::array<float, 3>* weights, const std::vector<std::uint32_t>* sides) {
  // The second source: a kept capture, or the bank as it is.
  SDL_GPUTexture* second = nullptr;
  if (read != nullptr) second = read->texture;
  else if (recipe.second_pixels.size() == 0x10000) second = bank_;
  const Kept* put = kept(recipe.put_capture);
  ComposeUniforms uniforms{};
  uniforms.options[0] = 1;
  uniforms.options[1] = modern_effects() ? 1.0f : 0.0f;
  uniforms.capture[0] = std::min(recipe.source, 2u) | (recipe.only_3d ? 4u : 0u);
  uniforms.capture[1] = recipe.weight_first | recipe.weight_second << 8;
  if (weights != nullptr) {
    // Weights by time, in place of the game's sixteenths.
    uniforms.capture[1] |= 1u << 31;
    uniforms.options[2] = (*weights)[0];
    uniforms.options[3] = (*weights)[1];
    uniforms.brightness[2] = (*weights)[2];
  }
  uniforms.capture[2] = recipe.width | recipe.height << 16;
  uniforms.capture[3] = (recipe.write_start & 0xFFFF) | (recipe.read_start & 0xFFFF) << 16;
  if (recipe.source != 0 && second == nullptr) uniforms.capture[0] = recipe.only_3d ? 4u : 0u;
  uniforms.put_info[1] = read != nullptr ? 1u : 0u;
  if (put != nullptr) {
    uniforms.put_info[0] = 1;
    put_lines(recipe.put_lines);
    uniforms.put_sides[3] = turned(recipe.put_lines) ? 1u : 0u;
  }
  log_compose_column_ = frame_log::kCaptureGpu;
  ++frame_log::state().counts.gpu_captures;
  const std::vector<std::uint32_t>* bank = second == bank_ ? &recipe.second_pixels : nullptr;
  Picture picture;
  picture.pixels = &source;
  picture.sides = sides;
  picture.scroll_3d = &recipe.scroll_3d;
  return run(&scene, picture, put != nullptr ? put->texture : nullptr, second, bank, into.texture, uniforms);
}

namespace {

// Makes `kept` the same as `now`; whether it was not. Compared byte by byte:
// two floats that are equal but not the same count as another.
template <typename T>
bool changes(T& kept, const T& now) {
  static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
  if (std::memcmp(&kept, &now, sizeof now) == 0) return false;
  kept = now;
  return true;
}
template <typename T>
bool changes(std::vector<T>& kept, const std::vector<T>& now) {
  if (kept.size() == now.size() && (now.empty() || std::memcmp(kept.data(), now.data(), now.size() * sizeof(T)) == 0))
    return false;
  kept = now;
  return true;
}

}  // namespace

bool Hardware3D::update_made(Made& made, const Picture& picture, const nds::HardwareScene* scene, const Kept* put,
                             const ComposeUniforms& uniforms, bool marks, bool small) const {
  bool changed = !made.valid;
  changed |= changes(made.uniforms, uniforms);
  changed |= changes(made.marks, marks);
  changed |= changes(made.small, small);
  // The scene: the one in scene_target_, not drawn again since, with the
  // outlines that were found then. draw() notes it once it is drawn.
  if (scene != nullptr) {
    changed |= scene->serial != scene_drawn_ || made.scene != scene_passes_ || made.outlined != outlined_ ||
               made.outline_bounds != outline_bounds_;
    static constexpr std::array<std::int16_t, 192> kStill{};
    changed |= changes(made.scroll_3d, picture.scroll_3d != nullptr ? *picture.scroll_3d : kStill);
  } else {
    changed |= made.scene != 0;
  }
  changed |= changes(made.put, put != nullptr ? put->contents : 0);
  if (put != nullptr) changed |= changes(made.put_map, put_map_);

  const bool by_lines = picture.video != nullptr && picture.lines != nullptr;
  changed |= changes(made.by_lines, by_lines);
  if (!by_lines) {
    if (picture.pixels == nullptr) return true;  // run() says what is wrong.
    changed |= changes(made.pixels, *picture.pixels);
    const bool with_sides = wide_ && picture.sides != nullptr;
    changed |= changes(made.with_sides, with_sides);
    if (with_sides) changed |= changes(made.sides, *picture.sides);
    return changed;
  }
  const nds::Frame2D& lines = *picture.lines;
  const nds::Video2D& video = *picture.video;
  if (video.layout.size() != made.layout.size() || video.versions.size() != made.versions.size()) return true;
  changed |= changes(made.second_engine, lines.second_engine);
  changed |= changes(made.lines, lines.lines);
  changed |= changes(made.hud, lines.hud);
  changed |= changes(made.palettes, lines.palettes);
  changed |= changes(made.sprites, lines.sprites);
  // Video memory: where this engine's pages are and the versions of those,
  // the others' left out (0), so that one engine's picture is not drawn
  // again for what only the other reads.
  std::array<std::uint32_t, nds::VideoMemory::kLayoutEntries> layout{};
  std::array<std::uint32_t, nds::VideoMemory::kAllPages> versions{};
  std::array<bool, nds::VideoMemory::kAllPages> read{};
  const auto reads = [&](const nds::Video2D::Entries& entries) {
    for (unsigned n = entries.first; n < entries.first + entries.count; ++n) {
      const std::uint32_t entry = video.layout[n];
      if (entry == 0 || nds::Video2D::page_of(entry) >= read.size()) continue;
      layout[n] = entry;
      read[nds::Video2D::page_of(entry)] = true;
      versions[nds::Video2D::page_of(entry)] = video.versions[nds::Video2D::page_of(entry)];
    }
  };
  for (const nds::Video2D::Entries& e : lines.second_engine ? nds::Video2D::kSecondEntries : nds::Video2D::kMainEntries)
    reads(e);
  // Plain memory, where a line shows a bank of it.
  for (int y = 0; y < kScreenHeight; ++y)
    if (((lines.lines[static_cast<std::size_t>(y) * nds::Frame2D::kWords] >> nds::DisplayEngine::kDisplayModeShift) & 3) == 2) {
      reads(nds::Video2D::kPlainEntries);
      break;
    }
  changed |= changes(made.layout, layout);
  changed |= changes(made.versions, versions);
  // What changed there while the lines were drawn: which block, from which
  // line on, and to what.
  std::vector<std::uint32_t> blocks;
  std::vector<std::uint8_t> contents;
  if (!video.changes.empty()) {
    constexpr std::size_t kBlocks = nds::VideoMemory::kPageSize / nds::Video2D::kBlockSize, kSize = nds::Video2D::kBlockSize;
    const std::size_t list = 2 * kBlocks * read.size();
    if (video.changes.size() < list) return true;
    for (std::size_t b = 0; b < kBlocks * read.size(); ++b) {
      if (!read[b / kBlocks]) continue;
      for (std::size_t n = 0; n < video.changes[2 * b + 1]; ++n) {
        const std::uint32_t change = video.changes[list + video.changes[2 * b] + n];
        const std::size_t at = (change >> 8) * kSize;
        blocks.push_back(static_cast<std::uint32_t>(b) << 8 | (change & 0xFF));
        contents.insert(contents.end(), video.changed.data() + at, video.changed.data() + at + kSize);
      }
    }
  }
  changed |= changes(made.changed_blocks, blocks);
  changed |= changes(made.changed_contents, contents);
  return changed;
}

SDL_GPURenderPass* Hardware3D::begin_pass(SDL_GPUCommandBuffer* commands, const SDL_GPUColorTargetInfo* colours,
                                          std::uint32_t count, const SDL_GPUDepthStencilTargetInfo* depth,
                                          std::uint64_t pixels) {
  frame_log::Counts& c = frame_log::state().counts;
  ++c.gpu_passes;
  c.gpu_pixels += pixels * count;
  return SDL_BeginGPURenderPass(commands, colours, count, depth);
}

SDL_Texture* Hardware3D::draw(int which, const Picture& picture, const nds::HardwareScene* scene, std::uint64_t capture,
                              const nds::CaptureLines* lines, std::uint16_t brightness, int scale, bool& failed,
                              float amount) {
  failed = true;
  const auto n = static_cast<std::size_t>(which & 1);
  reused_[n] = false;
  if (!ready(scale)) return nullptr;
  const Kept* put = kept(capture);
  // A capture at the sides only can be left out: the screen is drawn.
  const bool sides_only = lines != nullptr && lines->sides_only;
  if (scene == nullptr && capture != 0 && put == nullptr && !sides_only) {
    failed = false;
    return nullptr;
  }
  ComposeUniforms uniforms{};
  uniforms.options[1] = modern_effects() ? 1.0f : 0.0f;
  if (put != nullptr && lines != nullptr) {
    uniforms.put_info[0] = 1;
    put_lines(*lines);
    // 1: at the sides only; 2: in the screen's 256 columns too (modern).
    uniforms.put_sides[0] = sides_only ? (lines->middle && modern_effects() ? 2u : 1u) : 0u;
    uniforms.put_sides[1] = sides_only ? lines->blur : 0u;
    uniforms.put_sides[3] = turned(*lines) ? 1u : 0u;
    // The difference for each part, plus 128, a byte each.
    if (sides_only)
      for (unsigned k = 0; k < 3; ++k)
        uniforms.put_sides[2] |= static_cast<std::uint32_t>(lines->offset[k] + 128) << (8 * k);
  }
  uniforms.put_info[2] = scene == nullptr ? 1u : 0u;
  const unsigned direction = brightness >> 14;
  uniforms.brightness[0] = direction == 1 || direction == 2 ? static_cast<float>(direction) : 0.0f;
  uniforms.brightness[1] = amount >= 0 ? std::min(amount, 16.0f) / 16.0f
                                       : static_cast<float>(std::min(brightness & 0x1F, 16)) / 16.0f;
  // Only 2D, and nothing at the sides of a wide picture: neither the main
  // engine's, nor any given.
  const bool by_second = picture.video != nullptr && picture.lines != nullptr && picture.lines->second_engine;
  const bool by_pixels = picture.video == nullptr || picture.lines == nullptr;
  const bool small = scene == nullptr && capture == 0 && (scale_ > 1 || wide_) &&
                     (!wide_ || by_second || (by_pixels && picture.sides == nullptr));
  // The picture made before, if it would come out the same.
  Made& made = made_[n];
  const bool marks = scene != nullptr || capture != 0;
  std::vector<std::uint32_t> before;
  const bool changed = [&] {
    frame_log::Scope frame_log_scope(frame_log::kUpload);
    return update_made(made, picture, scene, uniforms.put_info[0] != 0 ? put : nullptr, uniforms, marks, small);
  }();
  if (!changed) {
    if (!check_reuse_) {
      ++frame_log::state().counts.screens_reused;
      reused_[n] = true;
      failed = false;
      return small ? small_shown_[n] : shown_[n];
    }
    read_screen(which, before);
  }
  made.valid = false;
  // Modern, the field under a menu blurred: once for each capture, not
  // each frame for each pixel (shaders/blur.frag); compose.frag then reads
  // it smoothly, as it reads one not blurred.
  SDL_GPUTexture* put_texture = uniforms.put_info[0] != 0 ? put->texture : nullptr;
  if (put_texture != nullptr && uniforms.put_sides[0] == 2 && uniforms.put_sides[1] != 0) {
    if (SDL_GPUTexture* b = blurred(*put, uniforms.put_sides[1])) {
      put_texture = b;
      uniforms.put_sides[1] = 0;
    }
  }
  log_compose_column_ = (which & 1) == 0 ? frame_log::kComposeTop : frame_log::kComposeBottom;
  picture_[n] = ++contents_;
  small_[n] = small;
  enlarged_[n] = false;
  // What compose shows at the sides of a wide picture with nothing there:
  // black, with the brightness.
  small_sides_[n] = uniforms.brightness[0] == 1.0f ? uniforms.brightness[1] : 0.0f;
  if (!run(scene, picture, put_texture, nullptr, nullptr, small ? small_outputs_[n] : outputs_[n], uniforms, marks, small))
    return nullptr;
  // The scene as it was drawn for this.
  made.scene = scene != nullptr ? scene_passes_ : 0;
  made.outlined = outlined_;
  made.outline_bounds = outline_bounds_;
  // The blur kept could not be made: compose blurred it itself, less finely.
  made.valid = !(uniforms.put_sides[0] == 2 && uniforms.put_sides[1] != 0);
  if (!before.empty()) {
    std::vector<std::uint32_t> after;
    ++reuses_checked_;
    if (read_screen(which, after) && after != before && ++reuses_wrong_ <= 20)
      log::writef(log::Level::Warning, "3d", "check: the %s screen's picture would have been shown again, but it has changed",
                  n == 0 ? "top" : "bottom");
  }
  failed = false;
  return small ? small_shown_[n] : shown_[n];
}

SDL_Texture* Hardware3D::whole(int which) {
  const auto n = static_cast<std::size_t>(which & 1);
  if (!small_[n] || enlarged_[n]) return shown_[n];
  SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device_);
  if (commands == nullptr) return nullptr;
  // The sides first, in a pass of their own: with both a clear and `cycle`,
  // SDL's Vulkan blit clears one texture and then draws into another.
  if (wide_) {
    SDL_GPUColorTargetInfo sides{};
    sides.texture = outputs_[n];
    sides.clear_color = {small_sides_[n], small_sides_[n], small_sides_[n], 1.0f};
    sides.load_op = SDL_GPU_LOADOP_CLEAR;
    sides.store_op = SDL_GPU_STOREOP_STORE;
    sides.cycle = true;
    SDL_GPURenderPass* pass =
        begin_pass(commands, &sides, 1, nullptr, static_cast<std::uint64_t>(width_) * static_cast<unsigned>(kScreenHeight * scale_));
    if (pass == nullptr) {
      SDL_CancelGPUCommandBuffer(commands);
      return nullptr;
    }
    SDL_EndGPURenderPass(pass);
  }
  SDL_GPUBlitInfo blit{};
  blit.source.texture = small_outputs_[n];
  blit.source.w = kScreenWidth;
  blit.source.h = kScreenHeight;
  blit.destination.texture = outputs_[n];
  blit.destination.x = static_cast<Uint32>((width_ - kScreenWidth * scale_) / 2);
  blit.destination.w = static_cast<Uint32>(kScreenWidth * scale_);
  blit.destination.h = static_cast<Uint32>(kScreenHeight * scale_);
  blit.load_op = wide_ ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_DONT_CARE;
  blit.filter = SDL_GPU_FILTER_NEAREST;
  blit.cycle = !wide_;
  SDL_BlitGPUTexture(commands, &blit);
  frame_log::Counts& c = frame_log::state().counts;
  ++c.gpu_passes;
  c.gpu_pixels += std::uint64_t{blit.destination.w} * blit.destination.h;
  if (!submit(commands)) return nullptr;
  enlarged_[n] = true;
  return shown_[n];
}

SDL_GPUTexture* Hardware3D::blurred(const Kept& capture, std::uint32_t blur) {
  if (blurred_ != nullptr && blurred_from_ == capture.number && blurred_by_ == blur) return blurred_;
  // The kept captures are all of one size: width_ by 256 lines.
  const int width = width_, height = 256 * scale_;
  const SDL_GPUTextureUsageFlags usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
  if (blurred_ == nullptr) blurred_ = make_texture(device_, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, usage, width, height);
  if (blurred_across_ == nullptr)
    blurred_across_ = make_texture(device_, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, usage, width, height);
  if (blurred_ == nullptr || blurred_across_ == nullptr) return nullptr;
  blurred_from_ = 0;
  // As blurred_smooth(): a box 2 * blur + 1 DS pixels across, of 2n + 1
  // taps each way (at most 9), a DS pixel being scale_ of the capture's.
  const float half_width = static_cast<float>(blur) + 0.5f;
  const int n = std::min(static_cast<int>(std::ceil(2.0f * half_width)), 4);
  const float step = (half_width - 0.25f) / static_cast<float>(n) * static_cast<float>(scale_);
  SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device_);
  if (commands == nullptr) return nullptr;
  const auto pass_into = [&](SDL_GPUTexture* from, SDL_GPUTexture* into, float x, float y) {
    SDL_GPUColorTargetInfo colour{};
    colour.texture = into;
    colour.load_op = SDL_GPU_LOADOP_DONT_CARE;
    colour.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass* pass =
        begin_pass(commands, &colour, 1, nullptr, static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height));
    SDL_BindGPUGraphicsPipeline(pass, blur_pipeline_);
    const SDL_GPUTextureSamplerBinding picture{from, nearest_};
    SDL_BindGPUFragmentSamplers(pass, 0, &picture, 1);
    const float taps[4] = {x, y, static_cast<float>(n), 0};
    SDL_PushGPUFragmentUniformData(commands, 0, taps, sizeof taps);
    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
  };
  pass_into(capture.texture, blurred_across_, step, 0);
  pass_into(blurred_across_, blurred_, 0, step);
  if (!submit(commands)) return nullptr;
  blurred_from_ = capture.number;
  blurred_by_ = blur;
  return blurred_;
}

SDL_Texture* Hardware3D::downscaled(int which, float from_x, float from_w, int width, int height) {
  const auto n = static_cast<std::size_t>(which & 1);
  if (scale_ == 0 || width <= 0 || height <= 0 || whole(which) == nullptr) return nullptr;
  if (smaller_size_[n] != std::array<int, 2>{width, height}) {
    if (smaller_shown_[n] != nullptr) SDL_DestroyTexture(smaller_shown_[n]);
    if (smaller_[n] != nullptr) SDL_ReleaseGPUTexture(device_, smaller_[n]);
    smaller_shown_[n] = nullptr;
    smaller_[n] = nullptr;
    smaller_size_[n] = {};
    smaller_from_[n] = {};
    smaller_[n] = make_texture(device_, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                               SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, width, height);
    if (smaller_[n] == nullptr) return nullptr;
    smaller_shown_[n] = as_shown(smaller_[n], width, height);
    if (smaller_shown_[n] == nullptr) return nullptr;
    SDL_SetTextureScaleMode(smaller_shown_[n], SDL_SCALEMODE_NEAREST);
    smaller_size_[n] = {width, height};
  }
  // The same columns of the same picture: as it is.
  const Smaller of{made_[n].valid ? picture_[n] : 0, from_x, from_w};
  if (of.picture != 0 && of == smaller_from_[n]) return smaller_shown_[n];
  smaller_from_[n] = {};
  SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device_);
  if (commands == nullptr) return nullptr;
  SDL_GPUColorTargetInfo colour{};
  colour.texture = smaller_[n];
  colour.load_op = SDL_GPU_LOADOP_DONT_CARE;
  colour.store_op = SDL_GPU_STOREOP_STORE;
  colour.cycle = true;
  SDL_GPURenderPass* pass =
      begin_pass(commands, &colour, 1, nullptr, static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height));
  SDL_BindGPUGraphicsPipeline(pass, resolve_pipeline_);
  const SDL_GPUTextureSamplerBinding picture{outputs_[n], nearest_};
  SDL_BindGPUFragmentSamplers(pass, 0, &picture, 1);
  const float from[4] = {from_x, from_w, static_cast<float>(width), static_cast<float>(height)};
  SDL_PushGPUFragmentUniformData(commands, 0, from, sizeof from);
  SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
  SDL_EndGPURenderPass(pass);
  if (!submit(commands)) return nullptr;
  smaller_from_[n] = of;
  return smaller_shown_[n];
}

void Hardware3D::set_most_in_flight(unsigned most) {
  most_in_flight_ = most;
  if (most == 0) wait_in_flight(0);
}

bool Hardware3D::submit(SDL_GPUCommandBuffer* commands) {
  if (most_in_flight_ == 0) return SDL_SubmitGPUCommandBuffer(commands);
  SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
  if (fence == nullptr) return false;
  in_flight_.push_back(fence);
  wait_in_flight(most_in_flight_);
  return true;
}

// Until at most `most` passes are in flight: waits for the oldest first.
void Hardware3D::wait_in_flight(std::size_t most) {
  while (in_flight_.size() > most) {
    SDL_GPUFence* oldest = in_flight_.front();
    in_flight_.pop_front();
    SDL_WaitForGPUFences(device_, true, &oldest, 1);
    SDL_ReleaseGPUFence(device_, oldest);
  }
}

bool Hardware3D::read_downscaled(int which, std::vector<std::uint32_t>& pixels) {
  const auto n = static_cast<std::size_t>(which & 1);
  if (smaller_[n] == nullptr) return false;
  const auto [width, height] = smaller_size_[n];
  pixels.resize(static_cast<std::size_t>(width) * height);
  return download(smaller_[n], width, height, nullptr, static_cast<std::uint32_t>(pixels.size() * 4), pixels.data());
}

bool Hardware3D::read_raster(std::vector<std::uint32_t>& pixels) {
  if (scale_ == 0 || !rasterized_) return false;
  pixels.resize(static_cast<std::size_t>(kScreenWidth) * scale_ * kScreenHeight * scale_);
  return download(nullptr, 0, 0, finished_, static_cast<std::uint32_t>(pixels.size() * 4), pixels.data());
}

bool Hardware3D::read_2d(std::vector<std::uint32_t>& pixels) {
  if (screen_ == nullptr) return false;
  pixels.resize(static_cast<std::size_t>(kScreenWidth) * kScreenHeight);
  return download(screen_, kScreenWidth, kScreenHeight, nullptr, kScreenBytes, pixels.data());
}

bool Hardware3D::read_marks(std::vector<std::uint32_t>& depths, std::vector<std::uint32_t>& numbers) {
  if (scene_drawn_ == 0) return false;
  const int height = kScreenHeight * scale_;
  const std::size_t pixels = static_cast<std::size_t>(width_) * static_cast<std::size_t>(height);
  depths.resize(pixels);
  numbers.resize(pixels);
  const auto bytes = static_cast<std::uint32_t>(pixels * 4);
  return download(fog_marks_, width_, height, nullptr, bytes, depths.data()) &&
         download(numbers_, width_, height, nullptr, bytes, numbers.data());
}

bool Hardware3D::read_sides(std::vector<std::uint32_t>& pixels) {
  if (sides_ == nullptr) return false;
  constexpr int kAcross = 2 * nds::DisplayEngine::kSideColumns;
  pixels.resize(static_cast<std::size_t>(kAcross) * kScreenHeight);
  return download(sides_, kAcross, kScreenHeight, nullptr, static_cast<std::uint32_t>(pixels.size() * 4), pixels.data());
}

bool Hardware3D::read_screen(int which, std::vector<std::uint32_t>& pixels) {
  if (scale_ == 0 || whole(which) == nullptr) return false;
  const int width = width_, height = kScreenHeight * scale_;
  pixels.resize(static_cast<std::size_t>(width) * height);
  return download(outputs_[static_cast<std::size_t>(which & 1)], width, height, nullptr,
                  static_cast<std::uint32_t>(pixels.size() * 4), pixels.data());
}

bool Hardware3D::download(SDL_GPUTexture* texture, int width, int height, SDL_GPUBuffer* buffer, std::uint32_t bytes,
                          void* out) {
  SDL_GPUTransferBufferCreateInfo info{};
  info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
  info.size = bytes;
  SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(device_, &info);
  if (transfer == nullptr) return false;
  bool done = false;
  if (SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device_)) {
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(commands);
    if (texture != nullptr) {
      SDL_GPUTextureRegion from{};
      from.texture = texture;
      from.w = static_cast<Uint32>(width);
      from.h = static_cast<Uint32>(height);
      from.d = 1;
      SDL_GPUTextureTransferInfo to{};
      to.transfer_buffer = transfer;
      SDL_DownloadFromGPUTexture(copy, &from, &to);
    } else {
      const SDL_GPUBufferRegion from{buffer, 0, bytes};
      const SDL_GPUTransferBufferLocation to{transfer, 0};
      SDL_DownloadFromGPUBuffer(copy, &from, &to);
    }
    SDL_EndGPUCopyPass(copy);
    if (SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands)) {
      done = SDL_WaitForGPUFences(device_, true, &fence, 1);
      SDL_ReleaseGPUFence(device_, fence);
    }
  }
  if (done) {
    if (const void* mapped = SDL_MapGPUTransferBuffer(device_, transfer, false)) {
      std::memcpy(out, mapped, bytes);
      SDL_UnmapGPUTransferBuffer(device_, transfer);
    } else {
      done = false;
    }
  }
  SDL_ReleaseGPUTransferBuffer(device_, transfer);
  return done;
}

bool Hardware3D::run(const nds::HardwareScene* given, const Picture& picture, SDL_GPUTexture* put,
                     SDL_GPUTexture* second, const std::vector<std::uint32_t>* bank, SDL_GPUTexture* target,
                     const ComposeUniforms& given_uniforms, bool marks, bool small) {
  // The 2D picture: drawn here from its lines, or the processor's.
  const nds::Frame2D* lines = picture.video != nullptr ? picture.lines : nullptr;
  if (lines != nullptr) {
    const nds::Video2D& video = *picture.video;
    if (video.memory.size() != nds::VideoMemory::kAllSize || video.versions.size() != nds::VideoMemory::kAllPages ||
        video.layout.size() != nds::VideoMemory::kLayoutEntries || lines->palettes.empty() || lines->sprites.empty())
      return false;
  } else if (picture.pixels == nullptr || picture.pixels->size() != std::size_t{kScreenWidth} * kScreenHeight) {
    return false;
  }
  // The frame log's times. In sync mode the GPU is idle before the passes,
  // and each pass is handed over and waited for on its own.
  frame_log::Scope frame_log_scope(frame_log::kUpload);
  if (frame_log::state().sync) {
    frame_log::Scope wait(frame_log::kPresentGpu);
    SDL_WaitForGPUIdle(device_);
  }
  static const nds::HardwareScene kNoScene;
  const nds::HardwareScene& scene = given != nullptr ? *given : kNoScene;
  const bool new_scene = given != nullptr && scene.serial != scene_drawn_;

  // The textures the scene needs that the atlas does not have. When it is
  // full it starts again, empty, with this scene's.
  pending_.clear();
  std::vector<Place> places(scene.textures.size());
  std::vector<bool> placed(scene.textures.size(), false);
  if (new_scene) {
    for (int attempt = 0; attempt < 2; ++attempt) {
      pending_.clear();
      bool full = false;
      for (std::size_t i = 0; i < scene.textures.size(); ++i) {
        const Scene::Texture& t = scene.textures[i];
        if (const auto it = placed_.find(t.key); it != placed_.end()) {
          places[i] = it->second;
          placed[i] = true;
        } else if (allocate(t.width, t.height, places[i])) {
          placed_.emplace(t.key, places[i]);
          placed[i] = true;
          pending_.push_back(static_cast<std::uint32_t>(i));
        } else {
          full = true;
          placed[i] = false;
        }
      }
      if (!full || attempt == 1) {
        if (full && !atlas_full_noted_) {
          atlas_full_noted_ = true;
          log::warning("3d", "a scene's textures do not all fit in the texture atlas; some are left out");
        }
        break;
      }
      placed_.clear();
      shelf_x_ = shelf_y_ = shelf_height_ = 0;
      std::fill(placed.begin(), placed.end(), false);
    }
  }

  // Above 1x, the textures that are a kept capture (a display capture the
  // game reads back as a texture) are read from that capture, at its
  // resolution: those of one capture, the first found, as many as the
  // scene's uniforms hold. Their texels are in the atlas too, for their
  // alpha and where the capture is not kept.
  // A scene made between two of the game's (Frame rate; its serial's top
  // bit, nds::PolygonRenderer::build_between) is not marked: its textures
  // take the marks the same texture (by its key) had in the game's last.
  const Kept* captured_from = nullptr;
  std::vector<std::uint32_t> captured_slots;
  SceneUniforms scene_uniforms{};
  const bool between = (scene.serial >> 63) != 0;
  if (new_scene && !between) {
    capture_marks_.clear();
    for (const Scene::Texture& t : scene.textures)
      if (t.capture != 0) capture_marks_[t.key] = {t.capture, t.capture_start, t.captured};
  }
  if (new_scene && scale_ > 1) {
    std::uint32_t count = 0;
    for (std::size_t i = 0; i < scene.textures.size() && count < kMostCaptured; ++i) {
      const Scene::Texture& t = scene.textures[i];
      CaptureMark mark{t.capture, t.capture_start, t.captured};
      if (mark.capture == 0 && between)
        if (const auto it = capture_marks_.find(t.key); it != capture_marks_.end()) mark = it->second;
      if (mark.capture == 0 || mark.captured == 0 || !placed[i]) continue;
      const Kept* k = kept(mark.capture);
      if (k == nullptr || k->texture == nullptr || (captured_from != nullptr && k != captured_from)) continue;
      captured_from = k;
      if (captured_slots.empty()) captured_slots.assign(scene.textures.size(), 0);
      scene_uniforms.captured[count][0] = mark.start & 0xFFFFu;
      scene_uniforms.captured[count][1] = mark.captured;
      captured_slots[i] = ++count;
    }
    frame_log::state().counts.capture_textures += count;
  }

  // Mods' finer pictures of them.
  std::vector<std::uint32_t> fine_places;
  if (!fine_pending_.empty()) forget_fine();  // The last scene's never went up.
  if (new_scene) place_fine(scene, placed, fine_places);

  // What goes up: the screen, the vertices, the rasterizer's polygons and
  // the new textures.
  const std::uint32_t vertex_bytes = new_scene ? static_cast<std::uint32_t>(scene.vertices.size() * sizeof(Scene::Vertex)) : 0;
  const Scene::Raster& raster = scene.raster;
  // At the DS's resolution the rasterizer draws all of the scene, as the
  // processor does. At larger sizes it is not used: it would cost far more
  // than the triangles, and outlines are drawn from the triangles' pixels
  // (compose.frag).
  const bool rasterize = new_scene && scale_ == 1 && !wide_;
  const std::uint32_t corner_bytes =
      rasterize ? static_cast<std::uint32_t>(raster.corners.size() * sizeof(Scene::Raster::Corner)) : 0;
  const std::uint32_t polygon_bytes =
      rasterize ? static_cast<std::uint32_t>(raster.polygons.size() * sizeof(Scene::Raster::Polygon)) : 0;
  // The seams of smoothed polygons, for either way of drawing.
  const std::uint32_t seam_bytes = new_scene ? static_cast<std::uint32_t>(scene.seams.size() * sizeof(Scene::Seam)) : 0;
  const std::uint32_t bank_bytes = bank != nullptr ? kBankBytes : 0;
  // The map of the kept capture put in, if any.
  const bool put_in = given_uniforms.put_info[0] != 0;
  const std::uint32_t put_bytes = put_in ? static_cast<std::uint32_t>(sizeof put_map_) : 0;
  if (!ensure_storage(put_map_buffer_, put_map_size_, static_cast<std::uint32_t>(sizeof put_map_), true)) return false;
  // For the 2D picture: the pages of video memory that changed since they
  // went up, where the engines' pages are, the lines, and the copies of
  // palette and sprite attribute memory.
  const std::uint32_t screen_bytes = lines != nullptr ? 0 : kScreenBytes;
  // Widescreen: the picture's sides.
  constexpr int kSides = 2 * nds::DisplayEngine::kSideColumns;
  const bool with_sides = wide_ && lines == nullptr && picture.sides != nullptr &&
                          picture.sides->size() == std::size_t{kSides} * kScreenHeight;
  const std::uint32_t side_bytes = with_sides ? static_cast<std::uint32_t>(kSides * kScreenHeight * 4) : 0;
  // Or drawn by the graphics hardware, with the main engine's picture.
  const bool engine_sides = wide_ && lines != nullptr && !lines->second_engine;
  std::vector<unsigned> video_pages;
  std::uint32_t layout_bytes = 0, lines_bytes = 0, palette_bytes = 0, sprite_bytes = 0, changes_bytes = 0;
  if (lines != nullptr) {
    const nds::Video2D& video = *picture.video;
    const bool all = video_ == nullptr || video_versions_.size() != video.versions.size();
    if (!ensure_storage(video_, video_size_, nds::VideoMemory::kAllSize, true)) return false;
    if (all) video_versions_.assign(video.versions.size(), 0);
    for (unsigned page = 0; page < video.versions.size(); ++page)
      if (all || video_versions_[page] != video.versions[page]) video_pages.push_back(page);
    layout_bytes = static_cast<std::uint32_t>(video.layout.size() * 4);
    // The lines, then the widescreen HUD's moves (engine2d.frag).
    lines_bytes = static_cast<std::uint32_t>((lines->lines.size() + lines->hud.size()) * 4);
    palette_bytes = static_cast<std::uint32_t>(lines->palettes.size());
    sprite_bytes = static_cast<std::uint32_t>(lines->sprites.size());
    changes_bytes = static_cast<std::uint32_t>(video.changes.size() * 4 + video.changed.size());
    if (!ensure_storage(layout_, layout_size_, layout_bytes, true) ||
        !ensure_storage(lines_, lines_size_, lines_bytes, true) ||
        !ensure_storage(palettes_, palettes_size_, palette_bytes, true) ||
        !ensure_storage(sprite_copies_, sprite_copies_size_, sprite_bytes, true) ||
        !ensure_storage(changes_, changes_size_, changes_bytes, true)) {
      log::warning("3d", std::string("cannot make the buffers for a 2D picture: ") + SDL_GetError());
      return false;
    }
  }
  const std::uint32_t video_bytes = static_cast<std::uint32_t>(video_pages.size()) * nds::VideoMemory::kPageSize;
  const std::uint32_t picture_bytes = video_bytes + aligned(layout_bytes) + aligned(lines_bytes) +
                                      aligned(palette_bytes) + aligned(sprite_bytes) + aligned(changes_bytes);
  std::uint32_t bytes = screen_bytes + picture_bytes + aligned(vertex_bytes) + bank_bytes + aligned(corner_bytes) +
                        aligned(polygon_bytes) + aligned(seam_bytes) + aligned(put_bytes) + aligned(side_bytes);
  for (std::uint32_t i : pending_)
    bytes += aligned(static_cast<std::uint32_t>(scene.textures[i].width * scene.textures[i].height * 4));
  if (!ensure_transfer(bytes) || (vertex_bytes != 0 && !ensure_vertex_buffer(vertex_bytes)) ||
      (rasterize && (!ensure_storage(corners_, corners_size_, corner_bytes) ||
                     !ensure_storage(polygons_, polygons_size_, polygon_bytes))) ||
      (new_scene && !ensure_storage(seams_, seams_size_, seam_bytes, true, true))) {
    log::warning("3d", std::string("cannot make the buffers for a 3D scene: ") + SDL_GetError());
    return false;
  }
  {
    frame_log::Counts& c = frame_log::state().counts;
    c.screen_bytes += screen_bytes + layout_bytes + lines_bytes + palette_bytes + sprite_bytes;
    c.video_bytes += video_bytes + changes_bytes;
    c.vertex_bytes += vertex_bytes;
    c.bank_bytes += bank_bytes;
    c.raster_bytes += std::uint64_t{corner_bytes} + polygon_bytes + seam_bytes;
    c.textures_uploaded += pending_.size();
    for (std::uint32_t i : pending_) c.texture_bytes += scene.textures[i].pixels->size() * 4;
    c.textures_uploaded += fine_pending_.size();
    for (const FinePlaced* p : fine_pending_) c.texture_bytes += p->bytes();
  }
  auto* mapped = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(device_, transfer_, true));
  if (mapped == nullptr) return false;
  // The screen: colours, with the marks (nds::DisplayEngine::for_hardware;
  // the shader takes each part's top six bits).
  if (lines == nullptr) {
    const std::vector<std::uint32_t>& screen = *picture.pixels;
    for (std::size_t i = 0; i < screen.size(); ++i) {
      const std::uint32_t p = nds::DisplayEngine::for_hardware(screen[i], marks);
      mapped[4 * i + 0] = static_cast<std::uint8_t>(p);
      mapped[4 * i + 1] = static_cast<std::uint8_t>(p >> 8);
      mapped[4 * i + 2] = static_cast<std::uint8_t>(p >> 16);
      mapped[4 * i + 3] = static_cast<std::uint8_t>(p >> 24);
    }
  }
  std::uint32_t at = screen_bytes;
  // Or what the 2D picture is drawn from.
  const std::uint32_t picture_at = at;
  if (lines != nullptr) {
    const nds::Video2D& video = *picture.video;
    for (unsigned page : video_pages) {
      std::memcpy(mapped + at, video.memory.data() + std::size_t{page} * nds::VideoMemory::kPageSize,
                  nds::VideoMemory::kPageSize);
      at += nds::VideoMemory::kPageSize;
    }
    std::memcpy(mapped + at, video.layout.data(), layout_bytes);
    at += aligned(layout_bytes);
    std::memcpy(mapped + at, lines->lines.data(), lines->lines.size() * 4);
    std::memcpy(mapped + at + lines->lines.size() * 4, lines->hud.data(), lines->hud.size() * 4);
    at += aligned(lines_bytes);
    std::memcpy(mapped + at, lines->palettes.data(), palette_bytes);
    at += aligned(palette_bytes);
    std::memcpy(mapped + at, lines->sprites.data(), sprite_bytes);
    at += aligned(sprite_bytes);
    if (!video.changes.empty()) {
      std::memcpy(mapped + at, video.changes.data(), video.changes.size() * 4);
      std::memcpy(mapped + at + video.changes.size() * 4, video.changed.data(), video.changed.size());
    }
    at += aligned(changes_bytes);
  }
  const std::uint32_t bank_at = at;
  if (bank != nullptr) {
    for (std::size_t i = 0; i < 0x10000; ++i) {
      const std::uint32_t p = (*bank)[i];
      const auto eight = [](std::uint32_t six) { return static_cast<std::uint8_t>((six & 0x3F) << 2 | (six & 0x3F) >> 4); };
      mapped[at + 4 * i + 0] = eight(p);
      mapped[at + 4 * i + 1] = eight(p >> 6);
      mapped[at + 4 * i + 2] = eight(p >> 12);
      mapped[at + 4 * i + 3] = 255;
    }
    at += bank_bytes;
  }
  const std::uint32_t sides_at = at;
  if (side_bytes != 0) {
    const std::vector<std::uint32_t>& sides = *picture.sides;
    for (std::size_t i = 0; i < sides.size(); ++i) {
      const std::uint32_t p = nds::DisplayEngine::for_hardware(sides[i], marks);
      std::memcpy(mapped + at + 4 * i, &p, 4);
    }
    at += aligned(side_bytes);
  }
  const std::uint32_t put_at = at;
  if (put_bytes != 0) {
    std::memcpy(mapped + at, put_map_.data(), put_bytes);
    at += aligned(put_bytes);
  }
  const std::uint32_t vertices_at = at;
  if (vertex_bytes != 0) {
    auto* out = reinterpret_cast<Scene::Vertex*>(mapped + at);
    for (std::size_t i = 0; i < scene.vertices.size(); ++i) {
      Scene::Vertex v = scene.vertices[i];
      if ((v.info[2] & Scene::kTextured) != 0) {
        const std::uint32_t t = v.info[0];
        if (t < places.size() && placed[t]) v.info[0] = places[t].x | std::uint32_t{places[t].y} << 16;
        else v.info[2] &= ~Scene::kTextured;
        const bool captured = t < captured_slots.size() && captured_slots[t] != 0;
        if (captured) v.info[2] |= captured_slots[t] << Scene::kCapturedShift;
        if (t < fine_places.size() && fine_places[t] != kNoFine && !captured) {
          const Scene::Fine& fine = *scene.textures[t].fine;
          v.info[1] |= static_cast<std::uint32_t>(fine.factor - 1) << Scene::kFinerShift | (fine.own_alpha ? Scene::kFinerOwnAlpha : 0u);
          v.info[2] |= fine_places[t] << Scene::kFinePlaceShift;
        }
      }
      std::memcpy(&out[i], &v, sizeof v);
    }
    at += aligned(vertex_bytes);
  }
  const std::uint32_t corners_at = at;
  if (corner_bytes != 0) {
    std::memcpy(mapped + at, raster.corners.data(), corner_bytes);
    at += aligned(corner_bytes);
  }
  const std::uint32_t polygons_at = at;
  if (polygon_bytes != 0) {
    auto* out = reinterpret_cast<Scene::Raster::Polygon*>(mapped + at);
    for (std::size_t i = 0; i < raster.polygons.size(); ++i) {
      Scene::Raster::Polygon p = raster.polygons[i];
      if ((p.flags & Scene::Raster::kTextured) != 0) {
        const std::uint32_t t = p.texture_index;
        if (t < places.size() && placed[t]) p.texture_index = places[t].x | std::uint32_t{places[t].y} << 16;
        else p.flags &= ~Scene::Raster::kTextured;
      }
      std::memcpy(&out[i], &p, sizeof p);
    }
    at += aligned(polygon_bytes);
  }
  const std::uint32_t seams_at = at;
  if (seam_bytes != 0) {
    std::memcpy(mapped + at, scene.seams.data(), seam_bytes);
    at += aligned(seam_bytes);
  }
  std::vector<std::uint32_t> texture_at;
  for (std::uint32_t i : pending_) {
    const Scene::Texture& t = scene.textures[i];
    texture_at.push_back(at);
    std::memcpy(mapped + at, t.pixels->data(), t.pixels->size() * 4);
    at += aligned(static_cast<std::uint32_t>(t.pixels->size() * 4));
  }
  SDL_UnmapGPUTransferBuffer(device_, transfer_);

  SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device_);
  if (commands == nullptr) return false;
  // For the frame log: the pass recorded so far is done; the next one
  // begins. In sync mode the recorded one is handed over and waited for.
  const auto frame_log_pass = [&](int next) -> bool {
    if (frame_log::state().sync) {
      SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
      if (fence == nullptr) return false;
      SDL_WaitForGPUFences(device_, true, &fence, 1);
      SDL_ReleaseGPUFence(device_, fence);
      commands = SDL_AcquireGPUCommandBuffer(device_);
      if (commands == nullptr) return false;
    }
    if (frame_log::enabled()) frame_log::switch_to(next);
    return true;
  };
  SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(commands);
  SDL_GPUTextureTransferInfo from{};
  from.transfer_buffer = transfer_;
  SDL_GPUTextureRegion to{};
  to.texture = screen_;
  to.w = kScreenWidth;
  to.h = kScreenHeight;
  to.d = 1;
  if (lines == nullptr) {
    SDL_UploadToGPUTexture(copy, &from, &to, true);
  } else {
    std::uint32_t from_at = picture_at;
    const auto upload = [&](SDL_GPUBuffer* buffer, std::uint32_t offset, std::uint32_t size, bool cycle) {
      const SDL_GPUTransferBufferLocation location{transfer_, from_at};
      const SDL_GPUBufferRegion region{buffer, offset, size};
      SDL_UploadToGPUBuffer(copy, &location, &region, cycle);
    };
    const nds::Video2D& video = *picture.video;
    for (unsigned page : video_pages) {
      upload(video_, page * nds::VideoMemory::kPageSize, nds::VideoMemory::kPageSize, false);
      video_versions_[page] = video.versions[page];
      from_at += nds::VideoMemory::kPageSize;
    }
    upload(layout_, 0, layout_bytes, true);
    from_at += aligned(layout_bytes);
    upload(lines_, 0, lines_bytes, true);
    from_at += aligned(lines_bytes);
    upload(palettes_, 0, palette_bytes, true);
    from_at += aligned(palette_bytes);
    upload(sprite_copies_, 0, sprite_bytes, true);
    from_at += aligned(sprite_bytes);
    if (changes_bytes != 0) upload(changes_, 0, changes_bytes, true);
  }
  if (bank != nullptr) {
    from.offset = bank_at;
    to.texture = bank_;
    to.w = to.h = 256;
    SDL_UploadToGPUTexture(copy, &from, &to, true);
  }
  if (side_bytes != 0) {
    from.offset = sides_at;
    to.texture = sides_;
    to.x = to.y = 0;
    to.w = kSides;
    to.h = kScreenHeight;
    SDL_UploadToGPUTexture(copy, &from, &to, true);
  }
  if (put_bytes != 0) {
    const SDL_GPUTransferBufferLocation upload{transfer_, put_at};
    const SDL_GPUBufferRegion region{put_map_buffer_, 0, put_bytes};
    SDL_UploadToGPUBuffer(copy, &upload, &region, true);
  }
  if (vertex_bytes != 0) {
    const SDL_GPUTransferBufferLocation upload{transfer_, vertices_at};
    const SDL_GPUBufferRegion region{vertices_, 0, vertex_bytes};
    SDL_UploadToGPUBuffer(copy, &upload, &region, true);
  }
  if (corner_bytes != 0) {
    const SDL_GPUTransferBufferLocation upload{transfer_, corners_at};
    const SDL_GPUBufferRegion region{corners_, 0, corner_bytes};
    SDL_UploadToGPUBuffer(copy, &upload, &region, true);
  }
  if (polygon_bytes != 0) {
    const SDL_GPUTransferBufferLocation upload{transfer_, polygons_at};
    const SDL_GPUBufferRegion region{polygons_, 0, polygon_bytes};
    SDL_UploadToGPUBuffer(copy, &upload, &region, true);
  }
  if (seam_bytes != 0) {
    const SDL_GPUTransferBufferLocation upload{transfer_, seams_at};
    const SDL_GPUBufferRegion region{seams_, 0, seam_bytes};
    SDL_UploadToGPUBuffer(copy, &upload, &region, true);
  }
  for (std::size_t n = 0; n < pending_.size(); ++n) {
    const Scene::Texture& t = scene.textures[pending_[n]];
    from.offset = texture_at[n];
    to.texture = atlas_;
    to.x = places[pending_[n]].x;
    to.y = places[pending_[n]].y;
    to.w = static_cast<Uint32>(t.width);
    to.h = static_cast<Uint32>(t.height);
    SDL_UploadToGPUTexture(copy, &from, &to, false);
  }
  from.offset = 0;
  for (const FinePlaced* placed_fine : fine_pending_) {
    const FinePlaced& p = *placed_fine;
    from.transfer_buffer = fine_transfer_;
    to.texture = fine_atlas_;
    to.x = p.place.x;
    to.y = p.place.y;
    to.w = static_cast<Uint32>(p.pixel_width);
    to.h = static_cast<Uint32>(p.fine->pixels->size() / static_cast<std::size_t>(p.pixel_width));
    SDL_UploadToGPUTexture(copy, &from, &to, false);
    from.offset += aligned(p.bytes());
  }
  SDL_EndGPUCopyPass(copy);
  fine_pending_.clear();
  if (fine_transfer_ != nullptr) SDL_ReleaseGPUTransferBuffer(device_, fine_transfer_);
  fine_transfer_ = nullptr;
  if (lines != nullptr) {
    // The 2D picture, drawn into screen_ as the processor would have
    // uploaded it.
    if (!frame_log_pass(frame_log::kDisplayGpu)) return false;
    SDL_GPUColorTargetInfo colour{};
    colour.texture = screen_;
    colour.load_op = SDL_GPU_LOADOP_DONT_CARE;
    colour.store_op = SDL_GPU_STOREOP_STORE;
    colour.cycle = true;
    SDL_GPURenderPass* pass = begin_pass(commands, &colour, 1, nullptr, std::uint64_t{kScreenWidth} * kScreenHeight);
    SDL_BindGPUGraphicsPipeline(pass, engine2d_pipeline_);
    const std::array<SDL_GPUBuffer*, 6> buffers{video_, layout_, lines_, palettes_, sprite_copies_, changes_};
    SDL_BindGPUFragmentStorageBuffers(pass, 0, buffers.data(), static_cast<Uint32>(buffers.size()));
    const nds::Video2D& video = *picture.video;
    const std::uint32_t changes = video.changes.empty()
                                      ? 0
                                      : static_cast<std::uint32_t>(video.changes.size() -
                                                                   2 * (nds::VideoMemory::kAllSize / nds::Video2D::kBlockSize));
    const std::uint32_t engine[4] = {lines->second_engine ? 1u : 0u, marks ? 0u : 1u, changes, 0};
    SDL_PushGPUFragmentUniformData(commands, 0, engine, sizeof engine);
    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
    if (engine_sides) {
      // Widescreen: the main engine's sides, into sides_ (engine2d.frag).
      colour.texture = sides_;
      pass = begin_pass(commands, &colour, 1, nullptr, std::uint64_t{kSides} * kScreenHeight);
      SDL_BindGPUGraphicsPipeline(pass, engine2d_pipeline_);
      SDL_BindGPUFragmentStorageBuffers(pass, 0, buffers.data(), static_cast<Uint32>(buffers.size()));
      const std::uint32_t side_engine[4] = {0, engine[1], changes, 1};
      SDL_PushGPUFragmentUniformData(commands, 0, side_engine, sizeof side_engine);
      SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
      SDL_EndGPURenderPass(pass);
    }
  }
  if (!frame_log_pass(new_scene ? frame_log::kScenePass : log_compose_column_)) return false;

  const std::uint64_t picture_pixels = static_cast<std::uint64_t>(width_) * static_cast<std::uint64_t>(kScreenHeight * scale_);
  if (new_scene) {
    // 1. The scene, over the clear colour (times its alpha) at the clear depth.
    std::array<SDL_GPUColorTargetInfo, 3> colours{};
    SDL_GPUColorTargetInfo& colour = colours[0];
    colour.texture = scene_target_;
    const float a = scene.clear_colour[3];
    colour.clear_color = {scene.clear_colour[0] * a, scene.clear_colour[1] * a, scene.clear_colour[2] * a, a};
    colour.load_op = SDL_GPU_LOADOP_CLEAR;
    colour.store_op = SDL_GPU_STOREOP_STORE;
    colour.cycle = true;
    // The clear plane's depth, and whether it takes fog.
    const std::uint32_t clear_depth = clear_depth_bits(scene);
    colours[1] = colour;
    colours[1].texture = fog_marks_;
    colours[1].clear_color = {static_cast<float>(clear_depth >> 16) / 255.0f,
                              static_cast<float>((clear_depth >> 8) & 255) / 255.0f,
                              static_cast<float>(clear_depth & 255) / 255.0f, scene.clear_fog ? 1.0f : 0.0f};
    // The clear plane's polygon number; no opaque polygon there yet; in
    // blue, whether it is part of the picture itself.
    colours[2] = colour;
    colours[2].texture = numbers_;
    colours[2].clear_color = {static_cast<float>(scene.clear_number & 63) / 63.0f, 0.0f, a > 0.0f ? 1.0f : 0.0f, 0.0f};
    SDL_GPUDepthStencilTargetInfo depth{};
    depth.texture = depth_;
    // Depths by w as 1 / w (keeps_inverse_w), of 24 bits.
    const bool inverse_w = scene.depth_is_w && keeps_inverse_w();
    // The farthest clear depth is behind every polygon.
    depth.clear_depth = !inverse_w                  ? scene.clear_depth
                        : scene.clear_depth >= 1.0f ? 0.0f
                                                    : 1.0f / std::max(scene.clear_depth * 16777216.0f, 1.0f);
    depth.load_op = SDL_GPU_LOADOP_CLEAR;
    depth.store_op = SDL_GPU_STOREOP_DONT_CARE;
    depth.stencil_load_op = SDL_GPU_LOADOP_CLEAR;
    depth.clear_stencil = 0;
    depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    depth.cycle = true;
    // The scene's runs, through `pipelines` (one point a pixel, or MSAA's).
    const auto draw_runs = [&](SDL_GPURenderPass* pass, SDL_GPUGraphicsPipeline* const* pipelines, bool msaa) {
    if (!scene.runs.empty()) {
      const SDL_GPUBufferBinding binding{vertices_, 0};
      SDL_BindGPUVertexBuffers(pass, 0, &binding, 1);
      // The atlas, and the kept capture textures are read from (the atlas
      // again where there is none).
      // And the atlas of mods' finer pictures, likewise.
      const std::array<SDL_GPUTextureSamplerBinding, 3> textures{
          {{atlas_, nearest_},
           {captured_from != nullptr ? captured_from->texture : atlas_, nearest_},
           {fine_atlas_ != nullptr ? fine_atlas_ : atlas_, nearest_}}};
      SDL_BindGPUFragmentSamplers(pass, 0, textures.data(), static_cast<Uint32>(textures.size()));
      SDL_BindGPUFragmentStorageBuffers(pass, 0, &seams_, 1);
      SceneUniforms& uniforms = scene_uniforms;
      uniforms.kept[0] = static_cast<float>(scale_);
      uniforms.kept[1] = static_cast<float>((width_ - kScreenWidth * scale_) / 2);
      for (std::size_t i = 0; i < scene.toon.size(); ++i) std::memcpy(uniforms.toon[i], scene.toon[i].data(), sizeof uniforms.toon[i]);
      uniforms.options[0] = scene.alpha_threshold;
      uniforms.options[1] = scene.highlight ? 1.0f : 0.0f;
      uniforms.options[3] = scene.depth_is_w ? 1.0f : 0.0f;
      uniforms.edge[0] = static_cast<float>(scale_);
      uniforms.edge[2] = inverse_w ? 1.0f : 0.0f;
      // x times this: the DS's screen in the middle of a wide picture. The
      // triangle over all of it for a shadow mask stays as it is.
      const float across[4] = {static_cast<float>(kScreenWidth * scale_) / static_cast<float>(width_),
                               inverse_w ? 1.0f : 0.0f, 0, 0};
      const float whole[4] = {1, 0, 0, 0};
      for (const Scene::Run& run : scene.runs) {
        if (!stencil_ && run.kind >= Scene::Kind::ShadowClear) continue;
        SDL_PushGPUVertexUniformData(commands, 0, run.kind == Scene::Kind::ShadowClear ? whole : across, sizeof across);
        uniforms.options[2] = static_cast<float>(pixels_drawn(run.kind));
        // As the DS (and the processor's renderer): a polygon drawn where it
        // is as near passes within a margin, 0xFF by w or 0x200 by z, of 24
        // bits. Without it, one placed by the game's own sums over another
        // (a glow on the ground) is lost where their depths differ a little,
        // as in a scene drawn between two of the game's.
        uniforms.edge[1] = run.depth_equal ? (scene.depth_is_w ? 255.0f : 512.0f) / 16777216.0f : 0.0f;
        // Where the shader writes every polygon's depth (by w, without a
        // floating point depth buffer), all have one depth a pixel.
        uniforms.edge[3] = msaa && run.depth_equal && (inverse_w || !scene.depth_is_w) ? 1.0f : 0.0f;
        SDL_BindGPUGraphicsPipeline(pass, pipelines[(scene.depth_is_w ? kScenePipelines / 2 : 0) +
                                                    (run.whole && !run.depth_equal
                                                         ? kWholePipeline
                                                         : static_cast<int>(run.kind) * 2 + (run.depth_equal ? 1 : 0))]);
        if (stencil_) SDL_SetGPUStencilReference(pass, stencil_reference(run));
        SDL_PushGPUFragmentUniformData(commands, 0, &uniforms, sizeof uniforms);
        SDL_DrawGPUPrimitives(pass, run.count, 1, run.first, 0);
      }
    }
    };
    // MSAA (above 1x, or wide: else the DS's own smoothing): the colour is
    // drawn in a pass of its own, with msaa_samples_ points a pixel,
    // resolved into scene_target_; the first pass then draws the rest alone:
    // the depths and numbers stay as one point a pixel draws them.
    const bool msaa = msaa_samples_ > 1 && msaa_colour_ != nullptr && (scale_ > 1 || wide_);
    const std::size_t first_target = msaa ? 1 : 0;
    SDL_GPURenderPass* pass = begin_pass(commands, colours.data() + first_target,
                                         static_cast<Uint32>(colours.size() - first_target), &depth, picture_pixels);
    draw_runs(pass, msaa ? marks_pipelines_ : scene_pipelines_, false);
    SDL_EndGPURenderPass(pass);
    // The numbers' alpha (1 where an opaque polygon is drawn, 0 cleared) is
    // resolved into coverage_: how much of each pixel they cover; and their
    // blue: how much of it anything of the scene covers.
    covered_now_ = false;
    if (msaa) {
      std::array<SDL_GPUColorTargetInfo, 3> many = colours;
      many[0].texture = msaa_colour_;
      many[0].store_op = SDL_GPU_STOREOP_RESOLVE;
      many[0].resolve_texture = scene_target_;
      many[0].cycle = false;
      many[0].cycle_resolve_texture = true;
      many[1].texture = msaa_fog_;
      many[2].texture = msaa_numbers_;
      for (std::size_t k = 1; k < many.size(); ++k) {
        many[k].store_op = SDL_GPU_STOREOP_DONT_CARE;
        many[k].cycle = false;
      }
      many[2].store_op = SDL_GPU_STOREOP_RESOLVE;
      many[2].resolve_texture = coverage_;
      many[2].cycle_resolve_texture = true;
      SDL_GPUDepthStencilTargetInfo many_depth = depth;
      many_depth.texture = msaa_depth_;
      many_depth.cycle = false;
      pass = begin_pass(commands, many.data(), static_cast<Uint32>(many.size()), &many_depth,
                        picture_pixels * static_cast<std::uint64_t>(msaa_samples_));
      draw_runs(pass, msaa_pipelines_, true);
      SDL_EndGPURenderPass(pass);
      covered_now_ = true;
    }
    scene_drawn_ = scene.serial;
    ++scene_passes_;
    rasterized_ = rasterize;
    if (rasterize) {
      if (!frame_log_pass(frame_log::kRaster)) return false;
      frame_log::state().counts.raster_ran = true;
      rasterize_scene(commands, scene);
    }
    if (!frame_log_pass(log_compose_column_)) return false;
    outlined_ = false;
  }
  // Above 1x, the edges for the outlines, where the screen shows the scene
  // (or all of it for a capture): found anew if this needs more than was.
  if (given != nullptr && scene.edge_marking && (scale_ > 1 || wide_)) {
    const bool capture = given_uniforms.options[0] != 0.0f;
    std::array<std::uint32_t, 4> shown{0, 0, kScreenWidth, kScreenHeight};
    if (!marks) {
      shown = {0, 0, 0, 0};
    } else if (!capture && lines != nullptr) {
      // The lines where the 3D layer (background 0, as 3D) is on.
      shown = {0, kScreenHeight, kScreenWidth, 0};
      for (std::uint32_t y = 0; y < kScreenHeight && !lines->second_engine; ++y) {
        const std::uint32_t control = lines->lines[y * nds::Frame2D::kWords];
        if ((control & (1u << 8)) == 0 || (control & (1u << 3)) == 0) continue;
        shown[1] = std::min(shown[1], y);
        shown[3] = y + 1;
      }
    } else if (!capture) {
      shown = {kScreenWidth, kScreenHeight, 0, 0};
      for (std::uint32_t y = 0; y < kScreenHeight; ++y)
        for (std::uint32_t x = 0; x < kScreenWidth; ++x) {
          const std::uint32_t pixel = (*picture.pixels)[y * kScreenWidth + x];
          if ((pixel & nds::DisplayEngine::kMark3D) == 0 && !nds::DisplayEngine::is_3d_below(pixel)) continue;
          shown = {std::min(shown[0], x), std::min(shown[1], y), std::max(shown[2], x + 1), std::max(shown[3], y + 1)};
        }
    }
    // The scene is moved across by the scroll: the columns it shows are as
    // far over.
    if (picture.scroll_3d != nullptr && shown[0] < shown[2]) {
      const auto [low, high] = std::minmax_element(picture.scroll_3d->begin(), picture.scroll_3d->end());
      const auto moved = [](std::uint32_t x, int by) {
        return static_cast<std::uint32_t>(std::clamp(static_cast<int>(x) + by, 0, static_cast<int>(kScreenWidth)));
      };
      shown[0] = moved(shown[0], *low);
      shown[2] = moved(shown[2], *high);
      if (shown[0] >= shown[2]) shown = {0, 0, 0, 0};
    }
    const std::array<std::uint32_t, 4> needed = outline_area(scene, shown, scale_, aspect_);
    const auto holds = [](const std::array<std::uint32_t, 4>& a, const std::array<std::uint32_t, 4>& b) {
      return b[2] == 0 || (a[2] != 0 && a[0] <= b[0] && a[1] <= b[1] && a[2] >= b[2] && a[3] >= b[3]);
    };
    if (!outlined_ || outline_bounds_[2] == 0) {
      if (!outlined_ || needed[2] != 0) find_edges(commands, scene, needed);
    } else if (!holds(outline_bounds_, needed)) {
      find_edges(commands, scene,
                 {std::min(outline_bounds_[0], needed[0]), std::min(outline_bounds_[1], needed[1]),
                  std::max(outline_bounds_[2], needed[2]), std::max(outline_bounds_[3], needed[3])});
    }
  }

  // 2. The screen with the scene (or the kept capture) put in; or a capture,
  // as large as its bank.
  SDL_GPUColorTargetInfo colour{};
  colour.texture = target;
  colour.load_op = SDL_GPU_LOADOP_DONT_CARE;
  colour.store_op = SDL_GPU_STOREOP_STORE;
  colour.cycle = true;
  const bool a_capture = given_uniforms.options[0] != 0.0f;
  SDL_GPURenderPass* pass =
      begin_pass(commands, &colour, 1, nullptr,
                 small       ? std::uint64_t{kScreenWidth} * kScreenHeight
                 : a_capture ? picture_pixels / kScreenHeight * 256
                             : picture_pixels);
  SDL_BindGPUGraphicsPipeline(pass, compose_pipeline_);
  const std::array<SDL_GPUTextureSamplerBinding, 8> sources{{{screen_, nearest_},
                                                             {scene_target_, nearest_},
                                                             {second != nullptr ? second : bank_, nearest_},
                                                             {fog_marks_, nearest_},
                                                             {outlines_, nearest_},
                                                             {put != nullptr ? put : bank_, nearest_},
                                                             {sides_, nearest_},
                                                             {covered_now_ ? coverage_ : scene_target_, nearest_}}};
  SDL_BindGPUFragmentSamplers(pass, 0, sources.data(), static_cast<Uint32>(sources.size()));
  const std::array<SDL_GPUBuffer*, 2> compose_buffers{finished_, put_map_buffer_};
  SDL_BindGPUFragmentStorageBuffers(pass, 0, compose_buffers.data(), static_cast<Uint32>(compose_buffers.size()));
  // Outlines and anti-aliased edges where the scene is put in.
  ComposeUniforms uniforms = given_uniforms;
  uniforms.put_info[3] = side_bytes != 0 || engine_sides ? 1u : 0u;
  // The scene moved across by the 3D layer's scroll, line by line.
  if (given != nullptr && picture.scroll_3d != nullptr) uniforms.set_scroll_3d(*picture.scroll_3d);
  if (given != nullptr && rasterized_) {
    uniforms.edge[0] = static_cast<std::uint32_t>(kScreenWidth * scale_);
    uniforms.edge[1] = static_cast<std::uint32_t>(kScreenHeight * scale_);
    uniforms.edge[3] = 1;
  }
  // MSAA: u_coverage holds how much of each pixel opaque polygons cover.
  uniforms.outline[1] = covered_now_ ? 1u : 0u;
  // Above the DS's resolution, outlines where the scene is put in, as
  // find_edges() drew them.
  if (given != nullptr && scene.edge_marking && (scale_ > 1 || wide_) && outline_bounds_[2] != 0) {
    uniforms.outline[0] = 1;
    std::memcpy(uniforms.outline_bounds, outline_bounds_.data(), sizeof uniforms.outline_bounds);
  }
  // Widescreen: where the DS's screen is, and which lines show the scene at
  // the sides (those where the 3D layer is on, or the processor's picture
  // shows it).
  if (wide_ && !small) {
    uniforms.wide[0] = 1;
    uniforms.wide[1] = static_cast<float>(width_ - kScreenWidth * scale_) / 2.0f / static_cast<float>(width_);
    uniforms.wide[2] = static_cast<float>(kScreenWidth * scale_) / static_cast<float>(width_);
    const bool sides = given != nullptr && marks;
    uniforms.wide[3] = sides ? 1.0f : 0.0f;
    if (sides) {
      for (std::uint32_t y = 0; y < kScreenHeight; ++y) {
        bool on = false;
        if (lines != nullptr) {
          const std::uint32_t control = lines->lines[y * nds::Frame2D::kWords];
          on = !lines->second_engine && (control & (1u << 8)) != 0 && (control & (1u << 3)) != 0;
        } else {
          for (std::uint32_t x = 0; x < kScreenWidth && !on; ++x) {
            const std::uint32_t pixel = (*picture.pixels)[y * kScreenWidth + x];
            on = (pixel & nds::DisplayEngine::kMark3D) != 0 || nds::DisplayEngine::is_3d_below(pixel);
          }
        }
        if (on) uniforms.wide_rows[y / 32] |= 1u << (y % 32);
      }
    }
  }
  // Fog, where the scene is put in.
  if (given != nullptr && scene.fog) {
    uniforms.fog[0] = 1 | (scene.fog_alpha_only ? 2u : 0u);
    uniforms.fog[1] = scene.fog_offset;
    uniforms.fog[2] = scene.fog_step;
    std::memcpy(uniforms.fog_colour, scene.fog_colour.data(), sizeof uniforms.fog_colour);
    std::memcpy(uniforms.clear_colour, scene.clear_colour.data(), sizeof uniforms.clear_colour);
    for (std::size_t i = 0; i < scene.fog_table.size(); ++i) uniforms.fog_table[i / 4][i % 4] = scene.fog_table[i];
  }
  SDL_PushGPUFragmentUniformData(commands, 0, &uniforms, sizeof uniforms);
  SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
  SDL_EndGPURenderPass(pass);
  if (frame_log::state().sync) {
    SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
    if (fence == nullptr) {
      log::warning("3d", std::string("cannot hand a 3D scene to the graphics hardware: ") + SDL_GetError());
      return false;
    }
    SDL_WaitForGPUFences(device_, true, &fence, 1);
    SDL_ReleaseGPUFence(device_, fence);
    return true;
  }
  if (!submit(commands)) {
    log::warning("3d", std::string("cannot hand a 3D scene to the graphics hardware: ") + SDL_GetError());
    return false;
  }
  return true;
}

std::array<std::uint32_t, 4> Hardware3D::opaque_bounds(const nds::HardwareScene& scene, std::uint32_t width,
                                                       std::uint32_t height, float across) {
  // In clip space, y up.
  float left = HUGE_VALF, top = -HUGE_VALF, right = -HUGE_VALF, bottom = HUGE_VALF;
  for (const Scene::Run& run : scene.runs) {
    if (run.kind != Scene::Kind::Opaque && run.kind != Scene::Kind::Solid) continue;
    for (std::uint32_t i = run.first; i < run.first + run.count && i < scene.vertices.size(); ++i) {
      const float* position = scene.vertices[i].position;
      // Behind the eye: it could be anywhere.
      if (!(position[3] > 0.0f)) return {0, 0, width, height};
      const float x = position[0] * across / position[3], y = position[1] / position[3];
      left = std::min(left, x);
      right = std::max(right, x);
      top = std::max(top, y);
      bottom = std::min(bottom, y);
    }
  }
  if (left > right || bottom > top) return {0, 0, 0, 0};
  // A pixel more on each side, whatever the rounding.
  const auto at = [](float place, std::uint32_t size, bool after) {
    const float edge = (place + 1.0f) * 0.5f * static_cast<float>(size);
    const float pixel = after ? std::ceil(edge) + 1.0f : std::floor(edge) - 1.0f;
    return static_cast<std::uint32_t>(std::clamp(pixel, 0.0f, static_cast<float>(size)));
  };
  const std::array<std::uint32_t, 4> bounds{at(left, width, false), at(-top, height, false), at(right, width, true),
                                            at(-bottom, height, true)};
  if (bounds[0] >= bounds[2] || bounds[1] >= bounds[3]) return {0, 0, 0, 0};
  return bounds;
}

std::array<std::uint32_t, 4> Hardware3D::outline_area(const nds::HardwareScene& scene,
                                                      const std::array<std::uint32_t, 4>& shown, int scale,
                                                      nds::WideAspect aspect) {
  if (shown[0] >= shown[2] || shown[1] >= shown[3]) return {0, 0, 0, 0};
  const bool wide = aspect.wide();
  const auto width = static_cast<std::uint32_t>(picture_width(scale, aspect)),
             height = static_cast<std::uint32_t>(kScreenHeight * scale);
  const std::array<std::uint32_t, 4> opaque =
      opaque_bounds(scene, width, height, static_cast<float>(kScreenWidth * scale) / static_cast<float>(width));
  // An outline is at most a DS pixel wide: its edge is at most that far
  // from where it is shown. A wide picture's sides show the scene on the
  // lines it is shown on.
  const auto s = static_cast<std::uint32_t>(scale);
  const std::array<std::uint32_t, 4> area{
      wide ? opaque[0] : std::max(opaque[0], shown[0] * s - std::min(shown[0] * s, s)),
      std::max(opaque[1], shown[1] * s - std::min(shown[1] * s, s)),
      wide ? opaque[2] : std::min(opaque[2], std::min(shown[2] * s + s, width)),
      std::min(opaque[3], std::min(shown[3] * s + s, height))};
  if (area[0] >= area[2] || area[1] >= area[3]) return {0, 0, 0, 0};
  return area;
}

void Hardware3D::find_edges(SDL_GPUCommandBuffer* commands, const nds::HardwareScene& scene,
                            const std::array<std::uint32_t, 4>& area) {
  using Marking = nds::PolygonRenderer::EdgeMarking;
  const std::array<std::uint32_t, 4>& b = area;
  outline_bounds_ = b;
  outlined_ = true;
  if (b[2] == 0) return;
  const std::uint32_t outline[8] = {
      static_cast<std::uint32_t>(
          nds::PolygonRenderer::edge_width(scene.edge_one_pixel ? Marking::OnePixel : Marking::OriginalThickness, scale_)),
      scene.clear_number & 63u, clear_depth_bits(scene), static_cast<std::uint32_t>(scale_), b[0], b[1], b[2], b[3]};
  const auto run = [&](SDL_GPUTexture* into, SDL_GPUGraphicsPipeline* pipeline, const SDL_Rect& scissor,
                       const SDL_GPUTextureSamplerBinding* from, Uint32 count, const void* data, Uint32 bytes) {
    SDL_GPUColorTargetInfo colour{};
    colour.texture = into;
    colour.load_op = SDL_GPU_LOADOP_DONT_CARE;
    colour.store_op = SDL_GPU_STOREOP_STORE;
    colour.cycle = true;
    SDL_GPURenderPass* pass = begin_pass(commands, &colour, 1, nullptr,
                                         static_cast<std::uint64_t>(scissor.w) * static_cast<std::uint64_t>(scissor.h));
    SDL_BindGPUGraphicsPipeline(pass, pipeline);
    SDL_SetGPUScissor(pass, &scissor);
    SDL_BindGPUFragmentSamplers(pass, 0, from, count);
    SDL_PushGPUFragmentUniformData(commands, 0, data, bytes);
    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
  };
  const auto rect = [](std::uint32_t left, std::uint32_t top, std::uint32_t right, std::uint32_t bottom) {
    return SDL_Rect{static_cast<int>(left), static_cast<int>(top), static_cast<int>(right - left),
                    static_cast<int>(bottom - top)};
  };
  // A pixel of edges_ holds 16 of the scene's across; one of nearby_, 16 by
  // 16; one of outlines_, one.
  const SDL_GPUTextureSamplerBinding scene_pixels[2] = {{fog_marks_, nearest_}, {numbers_, nearest_}};
  run(edges_, edges_pipeline_, rect(b[0] / 16, b[1], (b[2] + 15) / 16, b[3]), scene_pixels, 2, outline, sizeof outline);
  const SDL_GPUTextureSamplerBinding edges{edges_, nearest_};
  run(nearby_, nearby_pipeline_, rect(b[0] / 16, b[1] / 16, (b[2] + 15) / 16, (b[3] + 15) / 16), &edges, 1, outline,
      sizeof outline);
  OutlineUniforms drawing{};
  drawing.outline[0] = outline[0];
  std::copy(b.begin(), b.end(), drawing.bounds);
  std::memcpy(drawing.colours, scene.edge_colours.data(), sizeof drawing.colours);
  const SDL_GPUTextureSamplerBinding found[3] = {{numbers_, nearest_}, {edges_, nearest_}, {nearby_, nearest_}};
  run(outlines_, outline_pipeline_, rect(b[0], b[1], b[2], b[3]), found, 3, &drawing, sizeof drawing);
}

void Hardware3D::rasterize_scene(SDL_GPUCommandBuffer* commands, const nds::HardwareScene& scene) {
  const Scene::Raster& raster = scene.raster;
  const auto width = static_cast<std::uint32_t>(kScreenWidth * scale_), height = static_cast<std::uint32_t>(kScreenHeight * scale_);
  using Marking = nds::PolygonRenderer::EdgeMarking;
  const auto edge_width = static_cast<std::uint32_t>(
      scene.edge_marking
          ? nds::PolygonRenderer::edge_width(scene.edge_one_pixel ? Marking::OnePixel : Marking::OriginalThickness, scale_)
          : 1);

  frame_log::state().counts.gpu_passes += 2;
  frame_log::state().counts.gpu_pixels += std::uint64_t{2} * width * height;

  // 1. The polygons, into two layers a pixel.
  RasterUniforms drawing{};
  drawing.size[0] = width;
  drawing.size[1] = height;
  drawing.size[2] = static_cast<std::uint32_t>(scale_);
  drawing.size[3] = static_cast<std::uint32_t>(raster.polygons.size());
  drawing.control[0] = raster.control;
  drawing.control[1] = raster.alpha_reference;
  drawing.control[2] = raster.depth_is_w ? 1 : 0;
  drawing.control[3] = edge_width;
  drawing.clear[0] = raster.clear_colour;
  drawing.clear[1] = raster.clear_depth;
  drawing.clear[2] = (scene.clear_number & 63u) | (raster.clear_translucent ? 256u : 0u) | (scene.clear_fog ? 512u : 0u);
  for (std::size_t i = 0; i < raster.toon.size(); ++i) drawing.toon[i / 4][i % 4] = raster.toon[i];
  SDL_GPUStorageBufferReadWriteBinding written{layers_, true, 0, 0, 0};
  SDL_GPUComputePass* pass = SDL_BeginGPUComputePass(commands, nullptr, 0, &written, 1);
  SDL_BindGPUComputePipeline(pass, raster_pipeline_);
  const SDL_GPUTextureSamplerBinding atlas{atlas_, nearest_};
  SDL_BindGPUComputeSamplers(pass, 0, &atlas, 1);
  SDL_GPUBuffer* const read[3] = {corners_, polygons_, seams_};
  SDL_BindGPUComputeStorageBuffers(pass, 0, read, 3);
  SDL_PushGPUComputeUniformData(commands, 0, &drawing, sizeof drawing);
  SDL_DispatchGPUCompute(pass, width / kRasterGroup, height, 1);
  SDL_EndGPUComputePass(pass);

  // 2. What is done when a line is done.
  FinishUniforms finishing{};
  finishing.size[0] = width;
  finishing.size[1] = height;
  finishing.size[2] = (scene.edge_marking ? 1u : 0u) | (scene.fog ? 2u : 0u) | (scene.fog_alpha_only ? 4u : 0u) |
                      (scene.anti_aliasing ? 8u : 0u) | (scale_ == 1 ? 16u : 0u);
  finishing.size[3] = edge_width;
  finishing.clear[0] = scene.clear_number & 63u;
  finishing.clear[1] = raster.clear_depth;
  for (std::size_t i = 0; i < raster.edge_colours.size(); ++i) finishing.edge_colours[i / 4][i % 4] = raster.edge_colours[i];
  finishing.fog[0] = raster.fog_colour;
  finishing.fog[1] = scene.fog_offset;
  finishing.fog[2] = scene.fog_step;
  for (std::size_t i = 0; i < scene.fog_table.size(); ++i) finishing.fog_table[i / 4][i % 4] = scene.fog_table[i];
  written = {finished_, true, 0, 0, 0};
  pass = SDL_BeginGPUComputePass(commands, nullptr, 0, &written, 1);
  SDL_BindGPUComputePipeline(pass, finish_pipeline_);
  SDL_BindGPUComputeStorageBuffers(pass, 0, &layers_, 1);
  SDL_PushGPUComputeUniformData(commands, 0, &finishing, sizeof finishing);
  SDL_DispatchGPUCompute(pass, width / kRasterGroup, height, 1);
  SDL_EndGPUComputePass(pass);
}

}  // namespace bd::app

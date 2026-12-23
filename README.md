# vierkant

![Preview](https://crocdialer.com/wp-content/uploads/2023/03/2023_02_24_pbr_viewer_cover.png)
- vierkant is a Vulkan 1.3 based rendering library written in C++20.
- win64: ![example workflow](https://github.com/crocdialer/vierkant/actions/workflows/cmake_build_windows.yml/badge.svg) linux: ![example workflow](https://github.com/crocdialer/vierkant/actions/workflows/cmake_build.yml/badge.svg)

rendering backends
-
- gpu-driven rasterizer with compute-based frustum/occlusion-culling
- optional support for meshlet-based pipelines (using [VK_EXT_mesh_shader](https://www.khronos.org/blog/mesh-shading-for-vulkan))
- pathtracer using [VK_KHR_ray_tracing_pipeline](https://www.khronos.org/blog/vulkan-ray-tracing-final-specification-release), useful for comparing against a groundtruth

features
-
- load .hdr panoramas as mip-mapped cubemaps
- utils for lambert- and GGX-convolutions used by rasterizer
- glTF 2.0 via [tinygltf](https://github.com/syoyo/tinygltf)
  - broad glTF2 coverage, including many KHR extensions (transmission, volumes, iridescence, ...)
- pragmatic+easy interface, thanks [imgui](https://github.com/ocornut/imgui)
- entity-component-system (registry/entity) provided by [entt](https://github.com/skypjack/entt)

tools
-
built by default (not when embedded as a subproject), set with `-DBUILD_VIERKANT_TOOLS=ON|OFF`

- **vierkant_ed** ![Preview](https://crocdialer.com/wp-content/uploads/2022/10/2022-09-30-chessboard.jpg)
  - 3d-viewer/editor with the raster- and raytracing backends
  - view a gltf2-model using an HDR-background: `./vierkant_ed foo.gltf bar.hdr`
  - drag&drop model/image-files, save settings with 's'
- **cache_4km** — bake self-contained `.4km` asset-bundles from model-files
- **pbr_thumbnailer** — 3d-model thumbnailer, rasterization or path-tracer backend

nightly builds:
-
- windows:
[vierkant_ed_win_x64.zip](https://github.com/crocdialer/vierkant/releases/download/nightly/vierkant_ed_win_x64.zip)

- linux:
[vierkant_ed_linux_x64.tar.xz](https://github.com/crocdialer/vierkant/releases/download/nightly/vierkant_ed_linux_x64.tar.xz)

submodules:
- 
- https://github.com/crocdialer/crocore
- https://github.com/glfw/glfw
- https://github.com/g-truc/glm
- https://github.com/syoyo/tinygltf
- https://github.com/tinyobjloader/tinyobjloader
- https://github.com/zeux/meshoptimizer
- https://github.com/skypjack/entt
- https://github.com/jrouwe/JoltPhysics
- https://github.com/ocornut/imgui
- https://github.com/KhronosGroup/SPIRV-Reflect
- https://github.com/microsoft/mimalloc
- https://github.com/zeux/volk
- https://github.com/nothings/stb
- https://github.com/richgel999/bc7enc_rdo
- https://github.com/USCiLab/cereal
- https://github.com/nih-at/libzip
- https://github.com/jarro2783/cxxopts

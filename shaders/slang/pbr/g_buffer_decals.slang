import "../utils/decal";
import "../utils/random";
import "../utils/constants";

struct decal_params_t
{
    float4x4 camera_transform;
    float4x4 inverse_projection;
    Ptr<utils::decal_t, Access.Read> decals;

    //! decal-indices, sorted top first
    Ptr<uint, Access.Read> decal_indices;

    //! per drawable: range in 'decal_indices' (offset, count)
    Ptr<uint2, Access.Read> drawable_ranges;
    uint num_drawables;
    uint random_seed;
};
[[vk::binding(0, 0)]] ConstantBuffer<decal_params_t> params;

[[vk::binding(1, 0)]] Sampler2D depth_map;

[[vk::binding(2, 0)]]
[[vk::image_format("r16ui")]]
RWTexture2D<uint> object_id_img;

[[vk::binding(3, 0)]]
[[vk::image_format("rgba8")]]
RWTexture2D<float4> albedo_img;

[[vk::binding(4, 0)]]
[[vk::image_format("rgba16f")]]
RWTexture2D<float4> normal_img;

[[vk::binding(5, 0)]]
[[vk::image_format("r11f_g11f_b10f")]]
RWTexture2D<float4> emission_img;

[[vk::binding(6, 0)]]
[[vk::image_format("rgba8")]]
RWTexture2D<float4> ao_rough_metal_img;

[[vk::binding(7, 0)]] Sampler2D textures[];

//! world-space position for a pixel-coordinate and a depth-value
float3 world_position(float2 coord, float depth, float2 size)
{
    float4 viewspace_pos = mul(params.inverse_projection, float4(2.0 * coord / size - 1.0, depth, 1.0));
    return mul(params.camera_transform, viewspace_pos / viewspace_pos.w).xyz;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void main(uint3 thread_id: SV_DispatchThreadID)
{
    uint width, height;
    albedo_img.GetDimensions(width, height);
    if(thread_id.x >= width || thread_id.y >= height) { return; }
    int2 coord = int2(thread_id.xy);

    // the g-buffer stores 'MAX_UINT16 - draw-index', cleared pixels hold 0
    uint draw_index = utils::MAX_UINT16 - object_id_img[coord];
    if(draw_index >= params.num_drawables) { return; }
    uint2 range = params.drawable_ranges[draw_index];
    if(range.y == 0) { return; }

    // position and the world-space width of the pixel, as footprint for the texture-LOD
    float2 size = float2(width, height);
    float depth = depth_map.Load(int3(coord, 0)).x;
    float3 position = world_position(float2(coord) + 0.5, depth, size);
    float footprint = length(world_position(float2(coord) + float2(1.5, 0.5), depth, size) - position);

    float3 eye = mul(params.camera_transform, float4(0, 0, 0, 1)).xyz;
    float4 stored_normal = normal_img[coord];
    float3 normal = normalize(stored_normal.xyz);
    float NoV = abs(dot(normal, normalize(eye - position)));

    float4 albedo = albedo_img[coord];
    float4 ao_rough_metal = ao_rough_metal_img[coord];

    // the stored normal goes in as is, so channels without a decal are written back unchanged.
    // the g-buffer has the shading-normal only, it stands in for the geometric one
    utils::decal_surface_t surface = {albedo.rgb, stored_normal.xyz, ao_rough_metal.g, ao_rough_metal.b,
                                    emission_img[coord].rgb, ao_rough_metal.r};

    uint rng_state = utils::tea(params.random_seed, thread_id.y * width + thread_id.x);

    if(utils::apply_decals(surface, position, normal, NoV, footprint, params.decals, params.decal_indices, range.x,
                         range.y, textures, rng_state))
    {
        albedo_img[coord] = float4(surface.albedo, albedo.a);
        normal_img[coord] = float4(surface.normal, stored_normal.w);
        emission_img[coord] = float4(surface.emission, 1.0);
        ao_rough_metal_img[coord] = float4(surface.occlusion, surface.roughness, surface.metalness, ao_rough_metal.a);
    }
}

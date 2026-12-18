import "../renderer/types.slang";
import "../utils/hash.slang";
import "../utils/random.slang";
import "../utils/sampling.slang";
import "../utils/transform.slang";
import "../ray/visibility_test.slang";
import "../ray/ray_common.slang";

enum TextureIndex { DEPTH = 0, NORMAL = 1 };

[[vk::binding(0, 0)]] RaytracingAccelerationStructure topLevelAS;
[[vk::binding(1, 0)]] Sampler2D u_textures[2];

struct params_t
{
    float4x4 inverse_projection;
    utils::transform_t camera_transform;
    uint num_rays;
    float max_distance;
};
[[vk::binding(2, 0)]] StructuredBuffer<params_t> ubo;

[[vk::push_constant]]
renderer::push_constants_t push_constants;

float raytraced_occlusion(float3 position, float3 world_normal, float max_distance, uint num_rays, uint rng_state)
{
    float visibility = 0.0;

    float sample_offset = 2.0 * utils::rnd(rng_state) - 1.0;
    float3x3 frame = utils::local_frame(world_normal);

    for(uint i = 0; i < num_rays; ++i)
    {
        float2 Xi = frac(utils::Hammersley(i, num_rays) + float2(sample_offset));
        float3 direction = mul(utils::sample_hemisphere_cosine(Xi), frame);

        ray::RayHit hit = ray::ray_cast(ray::Ray(position, 0.0, direction, max_distance), topLevelAS);

        // linear falloff, a miss counts as fully visible
        visibility += hit.valid ? hit.hit_t / max_distance : 1.0;
    }
    return visibility / float(num_rays);
}

[[shader("pixel")]]
float fragment_main(float2 tex_coord : TexCoord0, float4 sv_position : SV_Position) : SV_Target
{
    // fetch one full-res texel, a bilinear mix of depth/normal is wrong at silhouettes
    uint width, height;
    u_textures[TextureIndex::DEPTH].GetDimensions(width, height);
    int2 texel = int2(sv_position.xy * float2(width, height) / push_constants.size);
    texel = min(texel, int2(width, height) - 1);

    float depth = u_textures[TextureIndex::DEPTH].Load(int3(texel, 0)).x;

    // reverse-z: depth 0 is the far-plane at infinity (sky)
    if(depth == 0.0) { return 1.0; }

    float3 normal = normalize(u_textures[TextureIndex::NORMAL].Load(int3(texel, 0)).xyz);

    float2 coord = (float2(texel) + 0.5) / float2(width, height);
    float4 viewspace_pos = mul(ubo[0].inverse_projection, float4(2.0 * coord - 1.0, depth, 1.0));
    viewspace_pos /= viewspace_pos.w;
    float3 position = utils::apply_transform(ubo[0].camera_transform, viewspace_pos.xyz);

    // offset along the normal, scaled with distance like the depth-reconstruction error
    position += normal * (1e-3 * length(viewspace_pos.xyz));

    uint rng_state = utils::xxhash32(push_constants.random_seed,
                                     uint(push_constants.size.x * sv_position.y + sv_position.x));

    return raytraced_occlusion(position, normal, ubo[0].max_distance, ubo[0].num_rays, rng_state);
}

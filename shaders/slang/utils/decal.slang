module decal;

import "random.slang";

namespace utils
{

//! channels a decal can replace, same bits as the material texture-types
public enum DecalChannel : uint
{
    Color = 0x01,
    Normal = 0x02,
    AoRoughMetal = 0x04,
    Emission = 0x08
};

//! decal_t mirrors vierkant::decal_t (decal.hpp)
public struct decal_t
{
    //! rows of the world -> box transform, box-space is [-1, 1]^3
    public float4 world_to_box[3];

    public float4 base_color;

    public float3 emission;

    public float roughness;
    public float metalness;
    public float occlusion;
    public float albedo_mix;
    public float normal_fade;
    public float upper_fade;
    public float lower_fade;

    //! replaced channels, as DecalChannel
    public uint channels;

    //! indices into the bound texture-array, 0 means 'no texture'
    public uint base_color_index;
    public uint normal_index;
    public uint ao_rough_metal_index;
    public uint emission_index;

    public float emissive_strength;
};

//! the surface-channels a decal can replace
public struct decal_surface_t
{
    public float3 albedo;

    //! world-space shading normal
    public float3 normal;

    public float roughness;
    public float metalness;

    //! emitted radiance, emissive-strength applied
    public float3 emission;

    //! ambient-occlusion, unused by the path-tracer
    public float occlusion;
};

//! sample a decal-texture, LOD from the footprint like the material-textures. 'lod_constant': uv-area per world-area
float4 sample_decal_texture(Sampler2D tex, float2 uv, float NoV, float footprint, float lod_constant)
{
    uint w, h;
    tex.GetDimensions(w, h);
    float lambda = lod_constant + log2(abs(footprint)) + 0.5 * log2(float(w * h)) - log2(max(NoV, 1e-4));
    return tex.SampleLevel(uv, lambda);
}

/**
 * @brief   apply_decals selects at most one decal by coverage and replaces the surface-channels it carries.
 *
 * the decals are walked top first. each covering decal is taken with its alpha as probability,
 * so on average this composites the stack 'over' the receiver.
 *
 * @param   s           the receiver-surface, replaced in place
 * @param   p           world-space position
 * @param   geo_normal  world-space geometric normal, facing the incoming ray
 * @param   NoV         cosine between view-direction and surface, for texture-LOD
 * @param   footprint   world-space width of the pixel-footprint (ray-cone width)
 * @param   decals      the decal-array
 * @param   indices     decal-indices, sorted top first
 * @param   first       first used element of 'indices'
 * @param   count       number of used elements of 'indices'
 * @param   textures    the bound texture-array
 * @param   rng_state   random-state
 *
 * @return  true if a decal was taken
 */
public bool apply_decals(inout decal_surface_t s, float3 p, float3 geo_normal, float NoV, float footprint,
                         Ptr<decal_t, Access.Read> decals, Ptr<uint, Access.Read> indices, uint first, uint count,
                         Sampler2D textures[], inout uint rng_state)
{
    for(uint i = first; i < first + count; ++i)
    {
        let d = decals + indices[i];
        const float4 p4 = float4(p, 1.0);
        const float3 q = float3(dot(d->world_to_box[0], p4), dot(d->world_to_box[1], p4), dot(d->world_to_box[2], p4));
        if(any(abs(q) > 1.0)) { continue; }

        // box-axes in world-space: the uv-axes x/z and the projection-axis y
        const float3 axis_x = normalize(d->world_to_box[0].xyz);
        const float3 axis_y = normalize(d->world_to_box[1].xyz);
        const float3 axis_z = normalize(d->world_to_box[2].xyz);

        // fade toward the box-faces along y, and with the angle to the projection-axis
        float fade = pow(max(1.0 - abs(q.y), 1e-6), q.y > 0.0 ? d->upper_fade : d->lower_fade);
        if(d->normal_fade > 0.0) { fade *= smoothstep(d->normal_fade, 1.0, dot(geo_normal, axis_y) * 0.5 + 0.5); }

        // uv spans the box in x/z, so uv-area per world-area is |row_x| * |row_z| / 4
        const float2 uv = q.xz * 0.5 + 0.5;
        const float lod_constant = 0.5 * log2(0.25 * length(d->world_to_box[0].xyz) * length(d->world_to_box[2].xyz));

        float4 color = d->base_color;
        if(d->base_color_index != 0)
        {
            color *= sample_decal_texture(textures[NonUniformResourceIndex(d->base_color_index)], uv, NoV, footprint,
                                          lod_constant);
        }

        // the color-alpha masks every channel
        if(utils::rnd(rng_state) >= color.a * fade) { continue; }

        if((d->channels & uint(DecalChannel::Color)) != 0) { s.albedo = lerp(s.albedo, color.rgb, d->albedo_mix); }

        // a normal needs a normal-map, the decal has no flat normal of its own
        if((d->channels & uint(DecalChannel::Normal)) != 0 && d->normal_index != 0)
        {
            float3 n;
            n.xy = 2.0 * (sample_decal_texture(textures[NonUniformResourceIndex(d->normal_index)], uv, NoV, footprint,
                                               lod_constant)
                                  .xy -
                          float2(0.5));
            n.z = sqrt(max(0.0, 1.0 - n.x * n.x - n.y * n.y));

            // tangent along +u (box-x), bitangent along -v (box -z), normal along box-y
            n = normalize(mul(n, float3x3(axis_x, -axis_z, axis_y)));

            // hemisphere clamp
            s.normal = normalize(n + max(0, -dot(n, geo_normal) + 1e-3) * geo_normal);
        }

        if((d->channels & uint(DecalChannel::AoRoughMetal)) != 0)
        {
            float3 ao_rough_metal = float3(1.0);
            if(d->ao_rough_metal_index != 0)
            {
                ao_rough_metal = sample_decal_texture(textures[NonUniformResourceIndex(d->ao_rough_metal_index)], uv,
                                                      NoV, footprint, lod_constant)
                                         .rgb;
            }
            s.occlusion = d->occlusion * ao_rough_metal.x;
            s.roughness = d->roughness * ao_rough_metal.y;
            s.metalness = d->metalness * ao_rough_metal.z;
        }

        // same rule as materials: a texture scales a non-zero factor, or replaces a zero one
        if((d->channels & uint(DecalChannel::Emission)) != 0)
        {
            float3 emission = d->emission;
            if(d->emission_index != 0)
            {
                float3 tex = sample_decal_texture(textures[NonUniformResourceIndex(d->emission_index)], uv, NoV,
                                                  footprint, lod_constant)
                                     .rgb;
                emission = any(emission > 0.0) ? emission * tex : tex;
            }
            s.emission = emission * d->emissive_strength;
        }
        return true;
    }
    return false;
}

}// namespace utils

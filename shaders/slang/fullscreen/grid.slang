import "../renderer/types.slang";
import "../utils/color.slang";
import "../utils/sampling.slang";

struct grid_params_t
{
    float4x4 projection_view;
    float4x4 projection_inverse;
    float4x4 view_inverse;
    float4 plane;
    uint color;
    uint color_x;
    uint color_z;

    //! line-width in pixels
    float line_width;

    //! center of the distance-fade, in plane-coordinates
    float2 fade_center;

    //! spacing of the finest level
    float cell_size;

    //! transition from the finest to the next level, in [0, 1]
    float level_fract;

    //! applied to output-depth. slightly larger than one (reverse-z): bias towards the camera, zero: far-plane
    float depth_scale;
    bool ortho;
    bool axis;
};

[[vk::binding(0, 0)]] ConstantBuffer<grid_params_t> grid_params;

[[vk::push_constant]]
renderer::push_constants_t push_constants;

//! number of levels drawn, each has ten times the spacing of the previous
static const int num_levels = 3;

//! distance in cells, where a level is faded out
static const float fade_cells = 75.0;

//! cell-size range in pixels, where lines fade out
static const float2 cell_fade_px = float2(2.0, 8.0);

//! opacity of minor lines, relative to major lines
static const float minor_alpha = 0.35;

//! width of axis-lines, relative to grid-lines
static const float axis_width = 1.5;

struct plane_hit_t
{
    float3 pos;

    //! derivatives of pos with respect to pixel-coordinates
    float3 ddx;
    float3 ddy;
    float3 ray_direction;
};

bool intersect_plane(float2 frag_coord, out plane_hit_t hit)
{
    hit = {};
    float3x3 view_rot = float3x3(grid_params.view_inverse[0].xyz,
                                 grid_params.view_inverse[1].xyz,
                                 grid_params.view_inverse[2].xyz);
    float3 eye = float3(grid_params.view_inverse[0][3],
                        grid_params.view_inverse[1][3],
                        grid_params.view_inverse[2][3]);

    // view-space position and its derivatives, affine in pixel-coordinates
    float2 d_px = 2.0 / push_constants.size;
    float3 p = mul(grid_params.projection_inverse, float4(frag_coord * d_px - 1.0, 1, 1)).xyz;
    float3 p_ddx = mul(view_rot, float3(grid_params.projection_inverse[0][0] * d_px.x, 0, 0));
    float3 p_ddy = mul(view_rot, float3(0, grid_params.projection_inverse[1][1] * d_px.y, 0));
    p = mul(view_rot, p);

    float3 n = grid_params.plane.xyz;
    float3 origin = grid_params.ortho ? eye + p : eye;
    float3 direction = grid_params.ortho ? -float3(view_rot[0][2], view_rot[1][2], view_rot[2][2]) : p;
    float denom = dot(direction, n);
    if(abs(denom) < 1e-6) { return false; }

    float t = -(dot(origin, n) + grid_params.plane.w) / denom;
    float scale = grid_params.ortho ? 1.0 : t;
    hit.pos = origin + t * direction;
    hit.ddx = scale * (p_ddx - direction * dot(p_ddx, n) / denom);
    hit.ddy = scale * (p_ddy - direction * dot(p_ddy, n) / denom);
    hit.ray_direction = normalize(direction);
    return grid_params.ortho || t >= 0.0;
}

//! coverage of a line, dist and width in pixels
float2 line_coverage(float2 dist, float width) { return saturate(0.5 * width + 0.5 - dist); }

struct FragOutput
{
    float4 color : SV_Target;
    float depth : SV_Depth;
};

[[shader("pixel")]]
FragOutput fragment_main(float4 sv_position : SV_Position)
{
    FragOutput o;
    o.color = float4(0);
    o.depth = 0.0;

    plane_hit_t hit;
    if(!intersect_plane(sv_position.xy, hit)) { return o; }

    float3 n = grid_params.plane.xyz;
    float3x3 frame = utils::local_frame(n);
    float2 uv = mul(frame, hit.pos).xy;
    float2 uv_ddx = mul(frame, hit.ddx).xy;
    float2 uv_ddy = mul(frame, hit.ddy).xy;

    // size of a pixel on the plane
    float2 px = max(float2(length(float2(uv_ddx.x, uv_ddy.x)), length(float2(uv_ddx.y, uv_ddy.y))), 1e-12);
    float fade_dist = grid_params.ortho ? 0.0 : length(uv - grid_params.fade_center) / fade_cells;

    // grid-lines. lines of a level are also lines of the finer levels -> max
    float alpha = 0.0;
    float cell = grid_params.cell_size;
    float level_fade = 1.0;

    for(int i = 0; i < num_levels; ++i, cell *= 10.0)
    {
        float2 coverage = line_coverage(abs(frac(uv / cell + 0.5) - 0.5) * cell / px, grid_params.line_width);
        coverage *= smoothstep(cell_fade_px.x, cell_fade_px.y, cell / px);

        // axis-lines replace the grid-lines below
        if(grid_params.axis) { coverage *= step(0.5 * cell, abs(uv)); }

        level_fade = 1.0 - saturate(fade_dist / cell);
        float visibility = saturate(i + 1.0 - grid_params.level_fract);
        float emphasis = saturate(i - grid_params.level_fract);
        alpha = max(alpha, max(coverage.x, coverage.y) * visibility * lerp(minor_alpha, 1.0, emphasis) * level_fade);
    }
    float4 color = utils::color_cast(grid_params.color);
    color.a *= alpha;

    // axis-lines, blended on top. share the fade of the coarsest level
    if(grid_params.axis)
    {
        float2 coverage = line_coverage(abs(uv) / px, axis_width * grid_params.line_width);
        float4 axis_color = utils::color_cast(coverage.y >= coverage.x ? grid_params.color_x : grid_params.color_z);
        axis_color.a *= max(coverage.x, coverage.y) * level_fade;

        float a = axis_color.a + color.a * (1.0 - axis_color.a);
        color = float4(lerp(color.rgb, axis_color.rgb, axis_color.a / max(a, 1e-6)), a);
    }

    // fade at flat angles
    float flatness = 1.0 - abs(dot(hit.ray_direction, n));
    color.a *= 1.0 - flatness * flatness * flatness;
    o.color = color;

    // depth and its change towards neighbor-pixels, scene-depth is jittered by sub-pixel offsets
    float4 proj = mul(grid_params.projection_view, float4(hit.pos, 1.0));
    float depth = proj.z / proj.w;
    float4 proj_ddx = mul(grid_params.projection_view, float4(hit.ddx, 0.0));
    float4 proj_ddy = mul(grid_params.projection_view, float4(hit.ddy, 0.0));
    float slope = (abs(proj_ddx.z - depth * proj_ddx.w) + abs(proj_ddy.z - depth * proj_ddy.w)) / abs(proj.w);
    o.depth = saturate((depth + slope) * grid_params.depth_scale);
    return o;
}

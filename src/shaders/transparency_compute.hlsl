// GPU implementation of build_transparency_cache / rebuild_transparency_cache.
// One workgroup per submap; [numthreads(12, 12, 1)] maps one thread to one tile.
//   SV_GroupID.x       = submap record index
//   SV_GroupThreadID.x = sx (0..11)
//   SV_GroupThreadID.y = sy (0..11)
//
// Binding layout (SDL3 GPU / shadercross HLSL conventions):
//   space0  read-only storage buffers  (t registers)
//   space1  read-write storage buffers (u registers)
//   space2  uniform / cbuffer          (b registers)

static const float LIGHT_TRANSPARENCY_OPEN_AIR = 0.038376418216;
static const float LIGHT_TRANSPARENCY_SOLID    = 0.0;
static const uint  SEEY                        = 12;

// transparency_submap_in contains four tile arrays followed by three offsets.
// Address it as 32-bit words to stay within the DXIL structured-buffer stride limit.
static const uint TILES_PER_SUBMAP = 144;
static const uint HEADER_OFFSET = 4 * TILES_PER_SUBMAP;
static const uint SUBMAP_WORDS = HEADER_OFFSET + 3;

cbuffer Constants : register(b0, space2)
{
    float sight_penalty; // weather penalty; 1.0 = clear sky
    int   cache_y;       // flat level-cache y-stride (= SEEY * mapsize)
    uint  num_submaps;   // number of entries in submap_in
    uint  output_offset; // float elements from the start of full_transparency_out
};

StructuredBuffer<uint>                 submap_in   : register(t0, space0);
StructuredBuffer<uint>                 ter_lut     : register(t1, space0);
StructuredBuffer<uint>                 furn_lut    : register(t2, space0);

RWStructuredBuffer<float> compact_transparency_out : register(u0, space1);
RWStructuredBuffer<float> full_transparency_out    : register(u1, space1);

[numthreads(12, 12, 1)]
void main(uint3 group_id : SV_GroupID, uint3 thread_id : SV_GroupThreadID)
{
    if (group_id.x >= num_submaps) {
        return;
    }

    uint sx   = thread_id.x;
    uint sy   = thread_id.y;
    uint tile = sx * SEEY + sy;

    uint base = group_id.x * SUBMAP_WORDS;
    uint header = base + HEADER_OFFSET;

    // Both terrain and furniture must pass light, as in submap::rebuild_transparency_cache.
    bool ter_transparent  = ter_lut[submap_in[base + tile]]   != 0;
    bool furn_transparent = furn_lut[submap_in[base + 1 * TILES_PER_SUBMAP + tile]] != 0;

    float value;
    if (ter_transparent && furn_transparent) {
        value = LIGHT_TRANSPARENCY_OPEN_AIR;
        if (submap_in[base + 3 * TILES_PER_SUBMAP + tile] != 0) {
            value *= sight_penalty;
        }
        value *= asfloat(submap_in[base + 2 * TILES_PER_SUBMAP + tile]);
    } else {
        value = LIGHT_TRANSPARENCY_SOLID;
    }

    int cx = asint(submap_in[header]) + (int)sx;
    int cy = asint(submap_in[header + 1]) + (int)sy;
    compact_transparency_out[group_id.x * TILES_PER_SUBMAP + tile] = value;
    full_transparency_out[output_offset + submap_in[header + 2] + cx * cache_y + cy] = value;
}

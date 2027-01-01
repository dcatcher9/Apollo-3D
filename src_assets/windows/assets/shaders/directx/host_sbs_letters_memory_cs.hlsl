// The depth and the place of every text over time. Its right depth is the 95 % point of the scene
// under its letters. Every text is compared with the texts of a moment ago:
//
//   new    nothing like it stood there, or the scene was cut: it takes its right depth at once
//   same   its letters lie on the same letters: it holds still while its depth fits, that is not
//          more than SLACK behind the right one and not more than ROOM in front of it. Outside of
//          that it goes forward within NEAR seconds and back to the edge within AWAY seconds. Where
//          letters were added it goes forward at once
//   moved  the same letters a little further on, or a text in the place of one that was itself new
//          or moving a moment ago (running text, credits): it glides after its right depth
//
// A text that is gone is remembered for KEEP seconds. Its place sideways and up and down is taken
// and held together with its depth: where the scene is even under it, it goes along with the scene's
// own move, so that a wrong mask on an even surface does no harm.
#include "include/sbs_reprojection_v2_common.hlsl"
#include "include/host_sbs_shared_text_matte.hlsl"
#include "include/host_sbs_text_groups_common.hlsl"
#include "include/scene_depth.hlsl"

// One point per Point() pixels: number + 1 of the text whose letter is in its middle, and above the
// low 8 bits the colour that was seen there.
RWTexture2D<uint> Memory : register(u6);
RWStructuredBuffer<float4> ShiftOut : register(u7);  // LetterShift

static const uint SAME_PERCENT = 85u;   // letters in the same place with their colour kept
static const uint INK_PERCENT = 95u;    // or whatever their colour
static const uint MOVED_PERCENT = 55u;  // enough for a text that has moved a little, if
static const uint ALIKE_PERCENT = 80u;  // the smaller of the two is this large
static const uint GROWN_PERCENT = 110u; // more than the most it ever had: letters were added
static const float NEAR_SECONDS = 0.2f;
static const float AWAY_SECONDS = 1.0f;
static const float SLACK = 0.15f / 200.0f;
static const float ROOM = 0.5f / 200.0f;
static const float KEEP_SECONDS = 0.4f;
static const float SHORT_SECONDS = 0.1f;  // a text that has not stood longer than this may be a running one
static const float SIDE = 0.004f;         // letters stay this far inside the picture's sides
static const uint COLOUR_KEPT = 63u;      // of 255 in every channel: less than a quarter of the range

float Read(uint at) { return asfloat(Table[at]); }
void Write(uint at, float value) { Table[at] = asuint(value); }

// ---- Before anything else: how much time has passed, and does the memory still count? ----

groupshared uint remembered;
groupshared float3 follow;  // depth * x + y, places * z

[numthreads(256, 1, 1)]
void begin_main(uint lane : SV_GroupIndex) {
    if (lane == 0u) {
        uint2 source;
        bool may_show = SubtitleRenderAuthorized(source) && all(Picture == subtitle_render_source.zw) &&
            all(Origin == uint2(TextIdentity[16u], TextIdentity[17u])) &&
            all(Origin + Extent == uint2(TextIdentity[18u], TextIdentity[19u])) &&
            ParallaxState[0].in_front + ParallaxState[0].behind > 0.0f;  // without depth the letters lie where they are
        // A clock that runs backwards belongs to another picture sequence. The same picture drawn
        // again passes no time, and after a second or more everything has arrived.
        uint low = Clock.x - Table[STEP_CLOCK];
        uint high = Clock.y - Table[STEP_CLOCK + 1u] - uint(Clock.x < Table[STEP_CLOCK]);
        bool first = Table[STEP_STARTED] == 0u || int(high) < 0;
        float seconds = first ? 0.0f : high != 0u || low >= 1000000u ? 1.0f : float(low) * 1e-6f;
        bool cut = first;
        remembered = first ? 0u : Table[STEP_COUNT];
        float3 along = float3(1.0f, 0.0f, 1.0f);
        if (WarpAuthorized()) {
            uint cuts = ParallaxState[0].cuts, pictures = ParallaxState[0].pictures;
            cut = cut || cuts != Table[STEP_CUTS] || pictures < Table[STEP_PICTURES];
            // The viewer's two numbers scale the whole scene. What is held goes along with it; out
            // of a flat scene there is nothing to take along.
            float behind = ParallaxState[0].behind;
            float2 setting = float2(ParallaxState[0].in_front + behind, behind);
            float2 old = float2(Read(STEP_SETTING), Read(STEP_SETTING + 1u));
            if (!first && any(setting != old)) {
                if (old.x > 0.0f) {
                    along.x = SceneDepth(setting.x) / SceneDepth(old.x);
                    along.y = (old.y * along.x - setting.y) / 200.0f * ParallaxState[0].page;
                    along.z = along.x;  // sizes follow the same shift ratio
                } else cut = true;
            }
            Table[STEP_STARTED] = 1u;
            Table[STEP_CUTS] = cuts;
            Table[STEP_PICTURES] = pictures;
            Write(STEP_SETTING, setting.x);
            Write(STEP_SETTING + 1u, setting.y);
        }
        follow = along;
        Table[STEP_CLOCK] = Clock.x;
        Table[STEP_CLOCK + 1u] = Clock.y;
        Table[STEP_SHOWN] = uint(may_show);
        Table[STEP_BEFORE] = remembered;
        Table[STEP_CUT] = uint(cut);
        Write(STEP_SECONDS, seconds);
        Write(STEP_NEAR, 1.0f - exp(-seconds / NEAR_SECONDS));
        Write(STEP_AWAY, 1.0f - exp(-seconds / AWAY_SECONDS));
        Table[STEP_FOUND] = Table[STEP_TEXTS] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane < remembered) {
        uint now = ENTRIES_NOW + ENTRY_WORDS * lane, before = ENTRIES_BEFORE + ENTRY_WORDS * lane;
        [unroll] for (uint word = 0u; word < ENTRY_WORDS; ++word) {
            uint value = Table[now + word];
            if (word == ENTRY_DEPTH) value = asuint(asfloat(value) * follow.x + follow.y);
            if (word == ENTRY_MOVE || word == ENTRY_MOVE + 1u) value = asuint(asfloat(value) * follow.z);
            Table[before + word] = value;
        }
    }
    if (lane < TABLE_TEXTS) Table[FATES_AT + lane] = 0u;
}

// ---- Points ----

uint2 PixelOfPoint(uint2 at) { return at * Point() + Point() / 2u; }

// The colour the viewer sees in a point, as the mean of four samples across it.
uint PointColour(uint2 at) {
    float3 sum = 0.0f;
    [unroll] for (uint i = 0u; i < 4u; ++i) {
        uint2 pixel = at * Point() + (1u + 2u * uint2(i & 1u, i >> 1u)) * Point() / 4u;
        sum += SubtitleDisplayRoundTrip(SourceColor.Load(int3(subtitle_render_source.xy + min(pixel, Picture - 1u), 0)).rgb);
    }
    uint3 codes = uint3(round(saturate(0.25f * sum) * 255.0f));
    return codes.x | codes.y << 8u | codes.z << 16u;
}

bool ColourKept(uint a, uint b) {
    int3 one = int3(a & 255u, a >> 8u & 255u, a >> 16u & 255u);
    int3 other = int3(b & 255u, b >> 8u & 255u, b >> 16u & 255u);
    return all(abs(one - other) <= int(COLOUR_KEPT));
}

// Counts the points of every text, and the points that it shares with a text of a moment ago.
[numthreads(16, 16, 1)]
void compare_main(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID) {
    uint tile = Store[MemoryTilesAt + MemoryGrid().x * MemoryGrid().y + group.x];
    uint2 at = MEMORY_TILE * uint2(tile % MemoryGrid().x, tile / MemoryGrid().x) + local.xy;
    if (!IsLetter(PixelOfPoint(at))) return;
    uint number = TextNumber(PixelOfPoint(at)), old;
    if (number == 0u || number > TABLE_TEXTS) return;
    InterlockedAdd(Table[POINTS_AT + number - 1u], 1u, old);
    uint point_before = Memory[at], before = point_before & 255u;
    if (before == 0u || before > Table[STEP_BEFORE]) return;
    uint pair = PairAt(number - 1u, before - 1u);
    InterlockedAdd(Table[pair], 1u, old);
    if (ColourKept(PointColour(at), point_before >> 8u)) InterlockedAdd(Table[pair + 1u], 1u, old);
}

// ---- One text's new depth and place ----

float FromKey(uint key) { return asfloat(key ^ ((key >> 31u) ? 0x80000000u : 0xffffffffu)); }

// More than half of the smaller of two boxes lies in the other, across and down.
bool SamePlace(int4 a, int4 b) {
    int2 both = min(a.zw, b.zw) - max(a.xy, b.xy), smaller = min(a.zw - a.xy, b.zw - b.xy);
    return all(2 * both > smaller);
}

// What the texts of a moment ago say about this one, out of a part of them.
struct Match {
    float same, moved;               // how much of the smaller of both is shared, below 0 for no such text
    uint same_text, moved_text, place_text;
    float depth, stood;              // of all texts with the same letters the nearest and the longest
    uint most;
};
static const uint NO_TEXT = 0xffffffffu;

Match Nothing() {
    Match match;
    match.same = match.moved = -1.0f;
    match.same_text = match.moved_text = match.place_text = NO_TEXT;
    match.depth = -1.0f;
    match.stood = 0.0f;
    match.most = 0u;
    return match;
}

groupshared Match matches[64];
groupshared float4 placed;  // LetterShift of this text
groupshared uint shown;

// Only the original video interior draws letters. Convert the visible edges from desktop UV
// to pixels of the analysis and keep the visible part of this text inside them in both eyes.
// Adjust the shared move after updating memory so a change of fit cannot become a held shift.
float2 KeepLettersInside(int4 box, float depth, float2 move) {
    [branch] if (HasVideoPicture()) {
        float4 video = round(video_picture_uv * LetterSourceSize().xyxy) - float4(subtitle_render_source.xyxy);
        float2 first = max(float2(box.xy), video.xy);
        float2 end = min(float2(box.zw + 1), video.zw);
        if (all(first < end)) {
            float2 low = (video.xy - first) / float2(Picture);
            float2 high = (video.zw - end) / float2(Picture);
            if (video.y > 0.0f || video.w < Picture.y) move.y = clamp(move.y, low.y, high.y);
            if (video.x > 0.0f || video.z < Picture.x) {
                // If both eyes cannot fit, share the shortage evenly and keep the disparity.
                float centre = 0.5f * (low.x + high.x);
                float margin = SIDE * (video.z - video.x) / float(Picture.x);
                float room = max(0.0f, 0.5f * (high.x - low.x) - abs(depth) - margin);
                move.x = clamp(move.x, centre - room, centre + room);
                return move;
            }
        }
    }
    float left_side = float(box.x) / float(Picture.x) + move.x - abs(depth);
    float right_side = float(box.z + 1) / float(Picture.x) + move.x + abs(depth);
    move.x += max(0.0f, SIDE - left_side) - max(0.0f, right_side - (1.0f - SIDE));
    return move;
}

[numthreads(64, 1, 1)]
void decide_main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint number = group.x, before = Table[STEP_BEFORE];
    bool exists = number < Table[STEP_TEXTS], has_entry = exists && number < TABLE_TEXTS;
    uint text = TextAt(Store[OrderAt + number]);
    uint points = has_entry ? Table[POINTS_AT + number] : 0u;
    int4 box = int4(Store[text + TEXT_BOX], Store[text + TEXT_BOX + 1u], Store[text + TEXT_BOX + 2u], Store[text + TEXT_BOX + 3u]);

    Match mine = Nothing();
    if (has_entry) {
        [loop] for (uint other = lane; other < before; other += 64u) {
            uint pair = PairAt(number, other), entry = ENTRIES_BEFORE + ENTRY_WORDS * other;
            uint lay = Table[pair], kept = Table[pair + 1u];
            Table[pair] = Table[pair + 1u] = 0u;
            // A gap can cross the deadline on the very picture where the text returns.
            // A long frame on its own is not evidence that visible text went away.
            float gone = Read(entry + ENTRY_GONE);
            if (gone > 0.0f && gone + Read(STEP_SECONDS) > KEEP_SECONDS) continue;
            uint had = Table[entry + ENTRY_POINTS];
            uint smaller = max(1u, min(points, had)), larger = max(points, had);
            if (100u * kept >= SAME_PERCENT * smaller || 100u * lay >= INK_PERCENT * smaller) {
                Table[FATES_AT + other] = 1u;
                float share = float(lay) / float(smaller);
                if (share > mine.same) {
                    mine.same = share;
                    mine.same_text = other;
                }
                mine.depth = max(mine.depth, Read(entry + ENTRY_DEPTH));
                mine.stood = max(mine.stood, Read(entry + ENTRY_STOOD));
                mine.most = max(mine.most, Table[entry + ENTRY_MOST]);
            } else if (100u * kept >= MOVED_PERCENT * smaller && 100u * min(points, had) >= ALIKE_PERCENT * larger) {
                float share = float(kept) / float(smaller);
                if (share > mine.moved) {
                    mine.moved = share;
                    mine.moved_text = other;
                }
            }
            int4 stood = int4(Table[entry + ENTRY_BOX], Table[entry + ENTRY_BOX + 1u], Table[entry + ENTRY_BOX + 2u], Table[entry + ENTRY_BOX + 3u]);
            if (Read(entry + ENTRY_STOOD) <= SHORT_SECONDS && gone == 0.0f && SamePlace(box, stood))
                mine.place_text = min(mine.place_text, other);
        }
    }
    matches[lane] = mine;
    GroupMemoryBarrierWithGroupSync();

    if (lane == 0u) {
        // Of equal shares the text that stands first wins.
        [loop] for (uint i = 1u; i < min(before, 64u); ++i) {
            Match part = matches[i];
            if (part.same > mine.same || (part.same == mine.same && part.same_text < mine.same_text)) {
                mine.same = part.same;
                mine.same_text = part.same_text;
            }
            if (part.moved > mine.moved || (part.moved == mine.moved && part.moved_text < mine.moved_text)) {
                mine.moved = part.moved;
                mine.moved_text = part.moved_text;
            }
            mine.place_text = min(mine.place_text, part.place_text);
            mine.depth = max(mine.depth, part.depth);
            mine.stood = max(mine.stood, part.stood);
            mine.most = max(mine.most, part.most);
        }
        bool same = mine.same_text != NO_TEXT;
        uint from = same ? mine.same_text : mine.moved_text != NO_TEXT ? mine.moved_text : mine.place_text;
        if (exists && !same && from != NO_TEXT) Table[FATES_AT + from] = 1u;

        float back = FromKey(Store[text + TEXT_KEYS]), right = FromKey(Store[text + TEXT_KEYS + 1u]);
        // Over an even surface a text goes along with the scene, over a deep one it stands for itself.
        float steps = 1920.0f * (right - back);
        float2 move = float2(int2(Store[text + TEXT_MOVE], Store[text + TEXT_MOVE + 1u])) / MOVE_UNIT / (1.0f + steps * steps);
        float depth = right;
        bool coming = false;
        if (from != NO_TEXT && !Table[STEP_CUT]) {
            uint entry = ENTRIES_BEFORE + ENTRY_WORDS * from;
            float near_share = Read(STEP_NEAR), away_share = Read(STEP_AWAY), goes = 0.0f;
            float held = same ? mine.depth : Read(entry + ENTRY_DEPTH);
            coming = same && right > held + (Table[entry + ENTRY_COMING] ? 0.1f * SLACK : SLACK);
            if (coming) {
                if (100u * points <= GROWN_PERCENT * mine.most) depth = held + near_share * (right - held);
            } else if (!same) {
                depth = held + (right > held ? near_share : away_share) * (right - held);
                goes = away_share;
            } else if (held > right + ROOM) {
                depth = held + away_share * (right + ROOM - held);
                goes = away_share;
            } else depth = held;
            move = lerp(float2(Read(entry + ENTRY_MOVE), Read(entry + ENTRY_MOVE + 1u)), move, goes);
        }
        if (has_entry) {
            uint entry = ENTRIES_NOW + ENTRY_WORDS * number;
            Table[entry + ENTRY_POINTS] = points;
            Table[entry + ENTRY_MOST] = max(points, mine.most);
            Write(entry + ENTRY_DEPTH, depth);
            Write(entry + ENTRY_MOVE, move.x);
            Write(entry + ENTRY_MOVE + 1u, move.y);
            Write(entry + ENTRY_STOOD, same ? mine.stood + Read(STEP_SECONDS) : 0.0f);
            Write(entry + ENTRY_GONE, 0.0f);
            Table[entry + ENTRY_COMING] = uint(coming);
            [unroll] for (uint side = 0u; side < 4u; ++side) Table[entry + ENTRY_BOX + side] = uint(box[side]);
            Table[POINTS_AT + number] = 0u;
        }
        move = KeepLettersInside(box, depth, move);
        placed = float4(depth + move.x, move.y, move.x - depth, move.y) * float2(Picture).xyxy;
        shown = uint(exists);
        if (exists) ShiftOut[number] = placed;
    }
    GroupMemoryBarrierWithGroupSync();

    // The tiles of the letter map that this text may be written to; the next picture wipes them.
    if (shown) {
        uint2 half_size = MapEye(), grid = MapGrid();
        int reach = int(Point()) + 2;
        [unroll] for (uint eye = 0u; eye < 2u; ++eye) {
            float2 way = eye ? placed.zw : placed.xy;
            int2 low = int2(floor((float2(box.xy - reach) + way) / LETTER_MAP_STEP));
            int2 high = int2(floor((float2(box.zw + reach) + way) / LETTER_MAP_STEP)) + 1;
            if (any(high < 0) || any(low >= int2(half_size))) continue;
            uint2 first = (uint2(max(low, 0)) + uint2(0u, eye * half_size.y)) / TILE;
            uint2 last = (uint2(min(high, int2(half_size) - 1)) + uint2(0u, eye * half_size.y)) / TILE;
            uint2 count = last - first + 1u;
            [loop] for (uint i = lane; i < count.x * count.y; i += 64u)
                Store[MapTilesAt + (first.y + i / count.x) * grid.x + first.x + i % count.x] = TILE_WRITTEN;
        }
    }
}

// ---- What becomes of the texts of a moment ago that none of these is ----

groupshared uint stays[8];

[numthreads(256, 1, 1)]
void settle_main(uint lane : SV_GroupIndex) {
    if (lane < 8u) stays[lane] = 0u;
    GroupMemoryBarrierWithGroupSync();
    uint before = Table[STEP_BEFORE], now = min(Table[STEP_TEXTS], TABLE_TEXTS);
    uint old = ENTRIES_BEFORE + ENTRY_WORDS * lane;
    bool there = lane < before, stay = false;
    float gone = 0.0f;
    if (there && !Table[STEP_CUT] && !Table[FATES_AT + lane]) {
        gone = Read(old + ENTRY_GONE) + Read(STEP_SECONDS);
        stay = gone <= KEEP_SECONDS;
    }
    if (stay) InterlockedOr(stays[lane >> 5u], 1u << (lane & 31u));
    GroupMemoryBarrierWithGroupSync();
    uint ahead = 0u, all_stay = 0u;
    [unroll] for (uint i = 0u; i < 8u; ++i) {
        all_stay += countbits(stays[i]);
        if (i < (lane >> 5u)) ahead += countbits(stays[i]);
        if (i == (lane >> 5u)) ahead += countbits(stays[i] & ((1u << (lane & 31u)) - 1u));
    }
    stay = stay && now + ahead < TABLE_TEXTS;
    if (stay) {
        uint entry = ENTRIES_NOW + ENTRY_WORDS * (now + ahead);
        [unroll] for (uint word = 0u; word < ENTRY_WORDS; ++word) Table[entry + word] = Table[old + word];
        Write(entry + ENTRY_GONE, gone);
    }
    if (there) Table[FATES_AT + lane] = stay ? now + ahead + 1u : 0u;
    if (lane == 0u) Table[STEP_COUNT] = min(now + all_stay, TABLE_TEXTS);
}

// ---- Points once more: these letters, and between them those of texts that are kept in mind ----

groupshared uint used;

[numthreads(16, 16, 1)]
void remember_main(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint lane : SV_GroupIndex) {
    uint tile = Store[MemoryTilesAt + MemoryGrid().x * MemoryGrid().y + group.x];
    uint2 at = MEMORY_TILE * uint2(tile % MemoryGrid().x, tile / MemoryGrid().x) + local.xy;
    if (lane == 0u) used = 0u;
    GroupMemoryBarrierWithGroupSync();
    uint number = IsLetter(PixelOfPoint(at)) ? TextNumber(PixelOfPoint(at)) : 0u;
    uint value = 0u;
    if (number != 0u && number <= TABLE_TEXTS) value = number | PointColour(at) << 8u;
    else {
        uint point_before = Memory[at], before = point_before & 255u;
        uint now = before != 0u && before <= Table[STEP_BEFORE] ? Table[FATES_AT + before - 1u] : 0u;
        if (now) value = now | (point_before & 0xffffff00u);
    }
    Memory[at] = value;
    if (value) InterlockedOr(used, 1u);
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0u) Store[MemoryTilesAt + tile] = used ? TILE_WRITTEN : 0u;
}

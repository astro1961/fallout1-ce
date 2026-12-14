#include "game/light.h"

#include <algorithm>
#include <stdint.h>
#include <string.h>

#include "game/map_defs.h"
#include "game/object.h"
#include "game/perk.h"
#include "game/tile.h"

namespace fallout {

// 0x5057E0
static int ambient_light = LIGHT_LEVEL_MAX;

// 0x59CF1C
static int tile_intensity[ELEVATION_COUNT][HEX_GRID_SIZE];

// Parallel accumulated RGB light color per hex tile (intensity * tint / 256).
static int64_t tile_color_r[ELEVATION_COUNT][HEX_GRID_SIZE];
static int64_t tile_color_g[ELEVATION_COUNT][HEX_GRID_SIZE];
static int64_t tile_color_b[ELEVATION_COUNT][HEX_GRID_SIZE];
static int64_t tile_color_weight[ELEVATION_COUNT][HEX_GRID_SIZE];

// 0x46CA70
int light_init()
{
    light_reset_tiles();
    return 0;
}

// 0x46CA70
void light_reset()
{
    light_reset_tiles();
}

// 0x46CA70
void light_exit()
{
    light_reset_tiles();
}

// 0x46CA78
int light_get_ambient()
{
    return ambient_light;
}

// 0x46CA88
void light_set_ambient(int new_ambient_light, bool refresh_screen)
{
    int normalized;
    int old_ambient_light;

    normalized = new_ambient_light + perk_level(PERK_NIGHT_VISION) * LIGHT_LEVEL_NIGHT_VISION_BONUS;

    if (normalized < LIGHT_LEVEL_MIN) {
        normalized = LIGHT_LEVEL_MIN;
    }

    if (normalized > LIGHT_LEVEL_MAX) {
        normalized = LIGHT_LEVEL_MAX;
    }

    old_ambient_light = ambient_light;
    ambient_light = normalized;

    if (refresh_screen) {
        if (old_ambient_light != normalized) {
            tile_refresh_display();
        }
    }
}

// 0x46CA80
void light_increase_ambient(int value, bool refresh_screen)
{
    light_set_ambient(ambient_light + value, refresh_screen);
}

// 0x46CAD4
void light_decrease_ambient(int value, bool refresh_screen)
{
    light_set_ambient(ambient_light - value, refresh_screen);
}

// 0x46CAE8
int light_get_tile(int elevation, int tile)
{
    int intensity;

    if (!elevationIsValid(elevation)) {
        return 0;
    }

    if (!hexGridTileIsValid(tile)) {
        return 0;
    }

    intensity = tile_intensity[elevation][tile];
    if (intensity >= LIGHT_LEVEL_MAX) {
        intensity = LIGHT_LEVEL_MAX;
    }

    return intensity;
}

// 0x46CB2C
int light_get_tile_true(int elevation, int tile)
{
    if (!elevationIsValid(elevation)) {
        return 0;
    }

    if (!hexGridTileIsValid(tile)) {
        return 0;
    }

    return tile_intensity[elevation][tile];
}

// 0x46CB54
void light_set_tile(int elevation, int tile, int lightIntensity)
{
    if (!elevationIsValid(elevation)) {
        return;
    }

    if (!hexGridTileIsValid(tile)) {
        return;
    }

    tile_intensity[elevation][tile] = lightIntensity;
}

// 0x46CB78
void light_add_to_tile(int elevation, int tile, int lightIntensity)
{
    if (!elevationIsValid(elevation)) {
        return;
    }

    if (!hexGridTileIsValid(tile)) {
        return;
    }

    tile_intensity[elevation][tile] += lightIntensity;
}

// 0x46CBB0
void light_subtract_from_tile(int elevation, int tile, int lightIntensity)
{
    if (!elevationIsValid(elevation)) {
        return;
    }

    if (!hexGridTileIsValid(tile)) {
        return;
    }

    tile_intensity[elevation][tile] -= lightIntensity;
}

void light_add_color_to_tile(int elevation, int tile, int intensity, int tintR, int tintG, int tintB)
{
    if (!elevationIsValid(elevation) || !hexGridTileIsValid(tile) || intensity <= 0) {
        return;
    }

    int64_t w = static_cast<int64_t>(intensity);
    tile_color_r[elevation][tile] += w * static_cast<int64_t>(tintR);
    tile_color_g[elevation][tile] += w * static_cast<int64_t>(tintG);
    tile_color_b[elevation][tile] += w * static_cast<int64_t>(tintB);
    tile_color_weight[elevation][tile] += w;
}

void light_subtract_color_from_tile(int elevation, int tile, int intensity, int tintR, int tintG, int tintB)
{
    if (!elevationIsValid(elevation) || !hexGridTileIsValid(tile) || intensity <= 0) {
        return;
    }

    int64_t w = static_cast<int64_t>(intensity);
    tile_color_r[elevation][tile] -= w * static_cast<int64_t>(tintR);
    tile_color_g[elevation][tile] -= w * static_cast<int64_t>(tintG);
    tile_color_b[elevation][tile] -= w * static_cast<int64_t>(tintB);
    tile_color_weight[elevation][tile] -= w;

    if (tile_color_weight[elevation][tile] <= 0) {
        tile_color_r[elevation][tile] = 0;
        tile_color_g[elevation][tile] = 0;
        tile_color_b[elevation][tile] = 0;
        tile_color_weight[elevation][tile] = 0;
    }
}

void light_get_ambient_tint(int ambient, int* outR, int* outG, int* outB)
{
    // Bright outdoor daylight stays 100% neutral (256, 256, 256).
    // Dusk, night, and dark caves gently shift toward cool moonlight blue
    // so warm fires/lamps pop with rich contrast.
    constexpr int kDayThreshold = 49152; // 75% light
    int r = 256;
    int g = 256;
    int b = 256;

    if (ambient < kDayThreshold) {
        int clamped = std::max(ambient, LIGHT_LEVEL_MIN);
        int darkFactor = ((kDayThreshold - clamped) * 256) / (kDayThreshold - LIGHT_LEVEL_MIN);
        darkFactor = std::clamp(darkFactor, 0, 256);
        // Very subtle cool-white shift in darkness (stays harmonious with Fallout's warm ochre palette).
        r = 256 - ((10 * darkFactor) >> 8); // down to 246
        g = 256 - ((5 * darkFactor) >> 8);  // down to 251
        b = 256;
    }

    if (outR != NULL) *outR = r;
    if (outG != NULL) *outG = g;
    if (outB != NULL) *outB = b;
}

void light_get_tile_tint(int elevation, int tile, int ambient, int* outR, int* outG, int* outB)
{
    int ambR = 256;
    int ambG = 256;
    int ambB = 256;
    light_get_ambient_tint(ambient, &ambR, &ambG, &ambB);

    if (!elevationIsValid(elevation) || !hexGridTileIsValid(tile)) {
        if (outR != NULL) *outR = ambR;
        if (outG != NULL) *outG = ambG;
        if (outB != NULL) *outB = ambB;
        return;
    }

    int64_t w = tile_color_weight[elevation][tile];
    if (w <= 0) {
        if (outR != NULL) *outR = ambR;
        if (outG != NULL) *outG = ambG;
        if (outB != NULL) *outB = ambB;
        return;
    }

    int localR = static_cast<int>(std::clamp<int64_t>(tile_color_r[elevation][tile] / w, 96, 300));
    int localG = static_cast<int>(std::clamp<int64_t>(tile_color_g[elevation][tile] / w, 96, 300));
    int localB = static_cast<int>(std::clamp<int64_t>(tile_color_b[elevation][tile] / w, 96, 300));

    // Blend local colored emitters with ambient sky/cave light proportionally to
    // local vs ambient strength so fires glow warmly at night without tinting midday sun.
    int64_t ambWeight = static_cast<int64_t>(std::max(ambient, 0));
    int64_t localWeight = std::min<int64_t>(w, LIGHT_LEVEL_MAX);
    int64_t totalWeight = ambWeight + localWeight;
    if (totalWeight <= 0) {
        if (outR != NULL) *outR = ambR;
        if (outG != NULL) *outG = ambG;
        if (outB != NULL) *outB = ambB;
        return;
    }

    int finalR = static_cast<int>((ambR * ambWeight + localR * localWeight) / totalWeight);
    int finalG = static_cast<int>((ambG * ambWeight + localG * localWeight) / totalWeight);
    int finalB = static_cast<int>((ambB * ambWeight + localB * localWeight) / totalWeight);

    if (outR != NULL) *outR = finalR;
    if (outG != NULL) *outG = finalG;
    if (outB != NULL) *outB = finalB;
}

// 0x46CBEC
void light_reset_tiles()
{
    int elevation;
    int tile;

    for (elevation = 0; elevation < ELEVATION_COUNT; elevation++) {
        for (tile = 0; tile < HEX_GRID_SIZE; tile++) {
            tile_intensity[elevation][tile] = 655;
        }
    }

    memset(tile_color_r, 0, sizeof(tile_color_r));
    memset(tile_color_g, 0, sizeof(tile_color_g));
    memset(tile_color_b, 0, sizeof(tile_color_b));
    memset(tile_color_weight, 0, sizeof(tile_color_weight));
}

} // namespace fallout

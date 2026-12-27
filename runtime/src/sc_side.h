// SoulCalibur IV's side select screen: the pictures of what each player holds.
#pragma once

#include <cstdint>
#include <vector>

namespace scc::side
{
    // The texture for this draw (scc_draw_texture in the Xenia patch): 0 = the game's own.
    uint32_t DrawTexture(uint32_t phys, uint32_t format, uint32_t w, uint32_t h, float x);
    // Physical memory as the renderer sees it.
    void SetWindow(const uint8_t* physical);
    // Which of our pictures is at this address (0: none), and that picture.
    int Ours(const uint8_t* data);
    bool Picture(int kind, uint32_t format, uint32_t w, uint32_t h, bool tiled, uint32_t endian, uint32_t pitch,
                 const uint8_t* data, uint32_t& scale, std::vector<uint8_t>* rgba);
}

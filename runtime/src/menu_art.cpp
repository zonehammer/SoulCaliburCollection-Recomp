// Puts the files in the program as they are (.incbin): no tool, no copy next to the exe.
#include "menu_art.h"

#include <cstring>

#ifdef _WIN32
#define ART_SECTION ".section .rdata,\"dr\"\n"
#else
#define ART_SECTION ".section .rodata\n"
#endif
#define ART(name, file)                                                                                     \
    __asm__(ART_SECTION ".balign 16\n.globl scc_art_" #name "\nscc_art_" #name ":\n.incbin \"" SCC_ART_DIR "/" file \
            "\"\n.globl scc_art_" #name "_end\nscc_art_" #name "_end:\n.byte 0\n.text\n");                 \
    extern "C" const uint8_t scc_art_##name[], scc_art_##name##_end[];

ART(menu, "art/menu.png")
ART(box, "art/box.png")
ART(bar, "art/bar.png")
ART(stroke, "art/stroke.png")
// The side select screen's (sc_side.cpp).
ART(side_playstation, "art_side/side_playstation.png")
ART(side_keyboard, "art_side/side_keyboard.png")
ART(side_light1, "art_side/side_light1.png")
ART(side_light2, "art_side/side_light2.png")
ART(side_light1_keyboard, "art_side/side_light1_keyboard.png")
ART(side_light2_keyboard, "art_side/side_light2_keyboard.png")

namespace scc::menu_art
{
    const File* Find(const char* name)
    {
#define FILE_(n) { #n, scc_art_##n, size_t(scc_art_##n##_end - scc_art_##n) }
        static const File files[] = { FILE_(menu), FILE_(box), FILE_(bar), FILE_(stroke),
                                      FILE_(side_playstation), FILE_(side_keyboard),
                                      FILE_(side_light1), FILE_(side_light2),
                                      FILE_(side_light1_keyboard), FILE_(side_light2_keyboard) };
        for (const File& f : files)
            if (!std::strcmp(f.name, name))
                return &f;
        return nullptr;
    }
}

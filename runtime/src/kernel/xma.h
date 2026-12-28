// XMA decoder hardware (silent stand-in), see xma.cpp.
#pragma once
#include <cstdint>

namespace scc
{
    void InitXma();
    // A store to the APU registers (0x7FEA0000-0x7FEAFFFF); `value` as the device sees it.
    bool XmaMmioWrite(uint32_t address, uint32_t value);
    void XmaCsv(const char* what, uint32_t a, uint32_t b);   // tests
    uint32_t XmaAllocateContext();
    void XmaReleaseContext(uint32_t guest);
}

#pragma once

#include "bffnt_button_remap.h"
#include "title_quit.h"

namespace nx::title_quit {
using namespace detail;
constexpr uint32_t pane_bytes = 512;

inline void put32(uint8_t* p, uint32_t value) {
    std::memcpy(p, &value, 4);
}

// Grow one member of a little-endian SARC. Both nested archives share
// one insertion point. Preserve alignment of every following file.
inline bool grow_member(uint8_t*& data, size_t& size, const char* name) {
    if (size < 40 || std::memcmp(data, "SARC", 4) || rd32_le(data + 8) != size ||
        rd16_le(data + 6) != 0xfeff || std::memcmp(data + 20, "SFAT", 4)) return false;
    const size_t count = rd16_le(data + 26), strings = 40 + count * 16;
    const size_t base = rd32_le(data + 12);
    if (strings > base || base > size) return false;
    uint8_t* target = nullptr;
    for (size_t i = 0; i < count; ++i) {
        auto* entry = data + 32 + i * 16;
        const auto attr = rd32_le(entry + 4);
        const size_t offset = strings + (attr & 0xffffff) * 4;
        if (rd32_le(entry + 8) > rd32_le(entry + 12) || rd32_le(entry + 12) > size - base) return false;
        if ((attr >> 24) && offset + std::strlen(name) < base &&
            !std::memcmp(data + offset, name, std::strlen(name) + 1)) target = entry;
    }
    if (!target) return false;
    const auto start = rd32_le(target + 8), end = rd32_le(target + 12);
    for (size_t i = 0; i < count; ++i) {
        auto* entry = data + 32 + i * 16;
        if (entry == target) continue;
        if (rd32_le(entry + 8) >= end) {
            put32(entry + 8, rd32_le(entry + 8) + pane_bytes);
            put32(entry + 12, rd32_le(entry + 12) + pane_bytes);
        } else if (rd32_le(entry + 12) > start) return false;
    }
    put32(target + 12, end + pane_bytes);
    put32(data + 8, uint32_t(size) + pane_bytes);
    data += base + start;
    size = end - start;
    return true;
}

inline bool patch_layout(const std::vector<uint8_t>& raw, std::vector<uint8_t>& out) {
    std::vector<uint8_t> archive;
    if (!unyaz0(raw.data(), raw.size(), archive)) return false;
    auto* layout = archive.data();
    size_t size = archive.size();
    if (!grow_member(layout, size, "layout.lyarc") ||
        !grow_member(layout, size, "blyt/SeasonSelect.bflyt") ||
        size < 20 || std::memcmp(layout, "FLYT", 4) || rd32_le(layout + 12) != size ||
        rd16_le(layout + 6) != 20) return false;
    const unsigned count = rd16_le(layout + 16);
    const uint8_t* source = nullptr;
    size_t pos = 20, insert = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (pos + 8 > size) return false;
        const auto* section = layout + pos;
        const auto len = rd32_le(section + 4);
        if (len < 8 || len > size - pos) return false;
        if (!std::memcmp(section, "pae1", 4)) insert = pos;
        if (len >= 168 && !std::memcmp(section, "txt1", 4) &&
            !std::memcmp(section + 12, "Txt2PShare", 11) && rd32_le(section + 100) == 168) source = section;
        pos += len;
    }
    if (!insert || !source || pos != size || count == 65535) return false;

    // Clone the title's text material and font as a separate RootPane child.
    // Keep the copyright intact and drop the template's message lookup.
    uint8_t pane[pane_bytes]{};
    std::memcpy(pane, source, 168);
    put32(pane + 4, pane_bytes);
    std::memcpy(pane + 12, "TxtPCQuit", 10);
    pane[94] = 0x24;
    auto field = [&](int off, float value) { std::memcpy(pane + off, &value, 4); };
    field(44, 115); field(48, -322);
    field(76, 400); field(80, 42);
    field(112, 24); field(116, 29);
    put32(pane + 128, 0);
    const auto text = prompt();
    const auto bytes = (text.size() + 1) * 2;
    if (bytes > pane_bytes - 168) return false;
    wr16_le(pane + 84, pane_bytes - 168);
    wr16_le(pane + 86, uint16_t(bytes));
    std::memcpy(pane + 168, text.c_str(), bytes);
    put32(layout + 12, uint32_t(size) + pane_bytes);
    wr16_le(layout + 16, uint16_t(count + 1));
    archive.insert(archive.begin() + (layout - archive.data()) + insert, pane, pane + pane_bytes);
    wrap_raw_yaz0(archive, out);
    std::memcpy(out.data() + 8, raw.data() + 8, 8);
    return true;
}
} // namespace nx::title_quit

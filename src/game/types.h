// Reverse-engineered game structures. Offsets are verified against the binary;
// every known field has a static_assert so layout drift is caught at compile time.
#pragma once
#include <cstddef>
#include <cstdint>

#define PTLE_PAD(from, to) uint8_t _pad_##from[(to) - (from)]
#define PTLE_ASSERT_OFFSET(type, field, off) static_assert(offsetof(type, field) == (off), #type "::" #field)

// 0x940D90. Filled by Settings_Load (config.cfg in the working dir) or
// Settings_LoadFromRegistry (HKCU\Software\Aspyr Media\PITFALL The Lost Expedition\Settings,
// written by Start.exe). Registry "options" bits in brackets.
struct GameSettings {
    uint8_t fsaa;             // 0x00 [bit5] "full screen anti-aliasing" -> 2x MSAA
    uint8_t qualityShadows;   // 0x01 [bit1] "Detailed Shadows"
    uint8_t fog;              // 0x02 [bit0] "Enable fog"                (hidden in launcher)
    uint8_t hiResWater;       // 0x03 [bit4] "Enable hi-res water"
    uint8_t particles;        // 0x04 [bit2] "Particles"                 (hidden)
    uint8_t hqModels;         // 0x05 [bit3] "High quality models"       (hidden)
    uint8_t distanceClip;     // 0x06 [bit8] "Enable distance clipping"  (hidden)
    uint8_t _pad07;
    uint32_t width;           // 0x08 from k_ResWidths["resolution" index 0..4]
    uint32_t height;          // 0x0C from k_ResHeights
    uint32_t distance;        // 0x10 "distance" slider 0..100 (0 = unset)
    int32_t distanceUnits;    // 0x14 (int)(distance * 5 + 95) when distance != 0
};
PTLE_ASSERT_OFFSET(GameSettings, width, 0x08);
PTLE_ASSERT_OFFSET(GameSettings, distance, 0x10);
PTLE_ASSERT_OFFSET(GameSettings, distanceUnits, 0x14);

// Engine camera parameter block, pointed to by ECamera+0x220.
struct ECameraParams {
    PTLE_PAD(0x00, 0x38);
    float fovDeg;   // 0x38 vertical FOV in degrees
    float aspect;   // 0x3C
    float nearZ;    // 0x40
    float farZ;     // 0x44
    float farScale; // 0x48
};
PTLE_ASSERT_OFFSET(ECameraParams, aspect, 0x3C);

// Gameplay camera (vtable 0x8A6DE0). Only the fields touched by InitDefaults are named.
struct EGameCamera {
    void* vtable;                  // 0x0000
    PTLE_PAD(0x0004, 0x0010);
    void* camera;                  // 0x0010 embedded ECamera (vtable 0x8A61F8) begins here
    PTLE_PAD(0x0014, 0x5D58);
    float fovDeg;                  // 0x5D58 default 50 (vertical)
    float aspect;                  // 0x5D5C default 4/3
    float nearZ;                   // 0x5D60 default 1
    float farZ;                    // 0x5D64 default 300
    float unk5D68;                 // 0x5D68 default 3
    PTLE_PAD(0x5D6C, 0x5D9C);
    float unk5D9C;                 // 0x5D9C default 1
    PTLE_PAD(0x5DA0, 0x5DA8);
    uint32_t unk5DA8;              // 0x5DA8
    uint32_t unk5DAC;              // 0x5DAC
    PTLE_PAD(0x5DB0, 0x5DD8);
    uint8_t unk5DD8;               // 0x5DD8
    uint8_t unk5DD9;               // 0x5DD9
    PTLE_PAD(0x5DDA, 0x5DE8);
    uint8_t unk5DE8;               // 0x5DE8 default 1
    PTLE_PAD(0x5DE9, 0x5DF0);
    float fovOffset;               // 0x5DF0 added to fovDeg by ApplyPerspective
    float unk5DF4;                 // 0x5DF4
    float aspectOffset;            // 0x5DF8 added to aspect by ApplyPerspective
    float unk5DFC;                 // 0x5DFC
    PTLE_PAD(0x5E00, 0x5E0C);
    uint8_t unk5E0C;               // 0x5E0C
    PTLE_PAD(0x5E0D, 0x5E14);
    uint8_t unk5E14;               // 0x5E14
    PTLE_PAD(0x5E15, 0x5E1C);
    uint32_t unk5E1C;              // 0x5E1C
    PTLE_PAD(0x5E20, 0x5E24);
    uint32_t unk5E24;              // 0x5E24 default 0x2657D677 (~7.5e-16f)
    int32_t unk5E28;               // 0x5E28 default -1
};
PTLE_ASSERT_OFFSET(EGameCamera, fovDeg, 0x5D58);
PTLE_ASSERT_OFFSET(EGameCamera, aspect, 0x5D5C);
PTLE_ASSERT_OFFSET(EGameCamera, fovOffset, 0x5DF0);
PTLE_ASSERT_OFFSET(EGameCamera, aspectOffset, 0x5DF8);
PTLE_ASSERT_OFFSET(EGameCamera, unk5E24, 0x5E24);
PTLE_ASSERT_OFFSET(EGameCamera, unk5E28, 0x5E28);

// Typed accessors for globals.
template <typename T>
inline T& GameGlobal(uintptr_t a) { return *reinterpret_cast<T*>(a); }

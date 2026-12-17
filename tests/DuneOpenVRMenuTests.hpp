#pragma once

#include "mods/vr/DuneWorldOffMenu.hpp"

template<class Expect> void test_dune_openvr_menu(const Expect& expect) {
    namespace d = uevr::dune_menu;
    d::Observation openvr{4, 1, 0x50000, 0x60000, 15, 1000000000, true};
    expect(d::current_openvr(openvr, 4, 0x50000, 1100000000), "OpenVR can use a fresh world-off observation without a world image");
    expect(!d::current_openvr(openvr, 4, 0x50000, 1100000001) &&
        !d::current_openvr(openvr, 5, 0x50000, 1000000000) &&
        !d::current_openvr(openvr, 4, 0x50008, 1000000000), "stale, different runtime and different viewport observations cannot arm OpenVR");
    openvr.request = 9;
    expect(!d::current_openvr(openvr, 4, 0x50000, 1000000000), "an unrelated lease does not authorize an OpenVR world-off menu");
    openvr.request = 1;
    openvr.world_disabled = false;
    expect(!d::current_openvr(openvr, 4, 0x50000, 1000000000), "OpenVR does not replace an ordinary world-rendered view");
}

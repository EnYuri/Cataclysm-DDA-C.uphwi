#include "catch/catch.hpp"
#include "cata_utility.h"
#include "map/mapbuffer.h"
#include "map/mapdata.h"
#include "map/submap.h"
#include "mapgen/mapgen.h"
#include "mapgen/mapgen_constructor.h"
#include "mapgen/mapgen_functions.h"
#include "mapgen/mapgendata.h"
#include "options_helpers.h"
#include "type_id.h"

TEST_CASE("monster placement optionally multiplies the group pack size", "[mapgen][mongroup]") {
    const override_option density("SPAWN_DENSITY", "1.0");
    const auto restore_time = restore_on_out_of_scope(calendar::turn);
    calendar::turn = calendar::start_of_cataclysm + 1_days;
    mapbuffer buffer;
    for (int x = 0; x < 2; ++x) {
        for (int y = 0; y < 2; ++y) {
            const tripoint_abs_sm pos(x, y, 0);
            auto sm = std::make_unique<submap>(pos, buffer.get_dimension_id());
            sm->set_all_ter(t_dirt);
            REQUIRE(buffer.add_submap(pos, sm));
        }
    }
    mapgen_constructor constructor(buffer);
    mapgendata dat(constructor, mapgendata::dummy_settings);
    REQUIRE(run_mapgen_update_func("test_place_pack", dat, false));
    auto* const tile = buffer.lookup_submap_in_memory(tripoint_abs_sm::zero());
    REQUIRE(tile != nullptr);
    REQUIRE(tile->spawns.size() == 2);
    for (const auto& spawn : tile->spawns) {
        CHECK(spawn.count == (spawn.pos.x() == 0 ? 2 : 6));
    }
}

TEST_CASE("connects_to", "[mapgen][connects]") {
    // connects_to returns true if a given oter connects to a given cardinal
    // compass direction, identified by an integer, clockwise from 0:North

    int north = 0;
    int east = 1;
    int south = 2;
    int west = 3;

    // oter suffixes must be one of the following (order matters):
    // ne, ns, es, nes, wn, ew, new, sw, nsw, esw, nesw

    SECTION("two-way connections") {
        // North/South
        CHECK(connects_to(oter_id("sewer_ns"), north));
        CHECK_FALSE(connects_to(oter_id("sewer_ns"), east));
        CHECK(connects_to(oter_id("sewer_ns"), south));
        CHECK_FALSE(connects_to(oter_id("sewer_ns"), west));

        // East/West
        CHECK_FALSE(connects_to(oter_id("sewer_ew"), north));
        CHECK(connects_to(oter_id("sewer_ew"), east));
        CHECK_FALSE(connects_to(oter_id("sewer_ew"), south));
        CHECK(connects_to(oter_id("sewer_ew"), west));

        // North/East
        CHECK(connects_to(oter_id("sewer_ne"), north));
        CHECK(connects_to(oter_id("sewer_ne"), east));
        CHECK_FALSE(connects_to(oter_id("sewer_ne"), south));
        CHECK_FALSE(connects_to(oter_id("sewer_ne"), west));

        // East/South
        CHECK_FALSE(connects_to(oter_id("sewer_es"), north));
        CHECK(connects_to(oter_id("sewer_es"), east));
        CHECK(connects_to(oter_id("sewer_es"), south));
        CHECK_FALSE(connects_to(oter_id("sewer_es"), west));

        // South/West
        CHECK_FALSE(connects_to(oter_id("sewer_sw"), north));
        CHECK_FALSE(connects_to(oter_id("sewer_sw"), east));
        CHECK(connects_to(oter_id("sewer_sw"), south));
        CHECK(connects_to(oter_id("sewer_sw"), west));

        // West/North
        CHECK(connects_to(oter_id("sewer_wn"), north));
        CHECK_FALSE(connects_to(oter_id("sewer_wn"), east));
        CHECK_FALSE(connects_to(oter_id("sewer_wn"), south));
        CHECK(connects_to(oter_id("sewer_wn"), west));
    }

    SECTION("three-way connections") {
        // North/East/South
        CHECK(connects_to(oter_id("sewer_nes"), north));
        CHECK(connects_to(oter_id("sewer_nes"), east));
        CHECK(connects_to(oter_id("sewer_nes"), south));
        CHECK_FALSE(connects_to(oter_id("sewer_nes"), west));

        // East/South/West
        CHECK_FALSE(connects_to(oter_id("sewer_esw"), north));
        CHECK(connects_to(oter_id("sewer_esw"), east));
        CHECK(connects_to(oter_id("sewer_esw"), south));
        CHECK(connects_to(oter_id("sewer_esw"), west));

        // South/West/North
        CHECK(connects_to(oter_id("sewer_nsw"), north));
        CHECK_FALSE(connects_to(oter_id("sewer_nsw"), east));
        CHECK(connects_to(oter_id("sewer_nsw"), south));
        CHECK(connects_to(oter_id("sewer_nsw"), west));

        // West/North/East
        CHECK(connects_to(oter_id("sewer_new"), north));
        CHECK(connects_to(oter_id("sewer_new"), east));
        CHECK_FALSE(connects_to(oter_id("sewer_new"), south));
        CHECK(connects_to(oter_id("sewer_new"), west));
    }

    SECTION("four-way connections") {
        // North/East/South/West
        CHECK(connects_to(oter_id("sewer_nesw"), north));
        CHECK(connects_to(oter_id("sewer_nesw"), east));
        CHECK(connects_to(oter_id("sewer_nesw"), south));
        CHECK(connects_to(oter_id("sewer_nesw"), west));
    }
}

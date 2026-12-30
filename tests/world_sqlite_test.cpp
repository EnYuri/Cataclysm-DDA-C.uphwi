#include "avatar.h"
#include "cata_utility.h"
#include "catacharset.h"
#include "catch/catch.hpp"
#include "coordinates.h"
#include "debug_log_capture.h"
#include "filesystem.h"
#include "game.h"
#include "init.h"
#include "map/mapbuffer.h"
#include "map/mapbuffer_registry.h"
#include "map/submap.h"
#include "sqlite3.h"
#include "sqlite_file_prefix.h"
#include "thread_pool.h"
#include "world.h"

#include <algorithm>
#include <atomic>
#include <istream>
#include <memory>
#include <ostream>
#include <ranges>
#include <stdexcept>
#include <string>

namespace {

auto concurrent_test_omt(const int index) -> tripoint_abs_omt {
    return {10000 + index, 20000 + index, 0};
}

const auto dimension_save_omt = tripoint_abs_omt(31000, 32000, 0);
const auto dimension_save_om = point_abs_om(33000, 34000);
const auto dimension_save_mmr = tripoint_abs_mmr::zero();

auto write_empty_json(std::ostream& out) -> void { out << "[]"; }

auto read_empty_json(JsonIn& jsin) -> void {
    jsin.start_array();
    jsin.end_array();
}

auto write_text(std::ostream& out) -> void { out << "data"; }

auto read_text(std::istream& in) -> void {
    auto value = std::string{};
    in >> value;
}

auto dimension_data_file(const std::string& dim_id) -> std::string {
    return "dimension_data_" + dim_id + ".gsav";
}

auto assure_legacy_dimension_dirs(world& w, const std::string& dim_id) -> void {
    const auto segment_addr = project_to<coords::seg>(dimension_save_omt);
    const auto segment_dir =
        "dimensions/" + dim_id + "/maps/" + std::to_string(segment_addr.x()) + "."
        + std::to_string(segment_addr.y()) + "." + std::to_string(segment_addr.z());
    const auto save_id = base64_encode(g->u.get_save_id());

    REQUIRE(w.assure_dir_exist("dimensions"));
    REQUIRE(w.assure_dir_exist("dimensions/" + dim_id));
    REQUIRE(w.assure_dir_exist("dimensions/" + dim_id + "/maps"));
    REQUIRE(w.assure_dir_exist(segment_dir));
    REQUIRE(w.assure_dir_exist(save_id + "dimensions"));
    REQUIRE(w.assure_dir_exist(save_id + "dimensions/" + dim_id));
    REQUIRE(w.assure_dir_exist(save_id + ".mm1"));
    REQUIRE(w.assure_dir_exist(save_id + ".mm1/dimensions"));
    REQUIRE(w.assure_dir_exist(save_id + ".mm1/dimensions/" + dim_id));
}

auto write_player_dimension_records(world& w, const std::string& dim_id) -> void {
    REQUIRE(w.write_overmap_player_visibility(dim_id, dimension_save_om, write_text));
    REQUIRE(w.write_player_mm_omt(dim_id, dimension_save_mmr, write_empty_json));
}

auto write_dimension_save_records(world& w, const std::string& dim_id) -> void {
    if (w.info->world_save_format == save_format::V1) { assure_legacy_dimension_dirs(w, dim_id); }
    REQUIRE(w.write_map_omt(dim_id, dimension_save_omt, write_empty_json));
    REQUIRE(w.write_overmap(dim_id, dimension_save_om, write_text));
    write_player_dimension_records(w, dim_id);
    REQUIRE(w.write_to_file(dimension_data_file(dim_id), write_empty_json));
}

auto check_player_dimension_records(world& w, const std::string& dim_id, bool expected) -> void {
    CAPTURE(dim_id, expected);
    CHECK(w.read_overmap_player_visibility(dim_id, dimension_save_om, read_text) == expected);
    CHECK(w.read_player_mm_omt(dim_id, dimension_save_mmr, read_empty_json) == expected);
}

auto check_dimension_save_records(world& w, const std::string& dim_id, bool expected) -> void {
    CAPTURE(dim_id, expected);
    CHECK(w.read_map_omt(dim_id, dimension_save_omt, read_empty_json) == expected);
    CHECK(w.read_overmap(dim_id, dimension_save_om, read_text) == expected);
    check_player_dimension_records(w, dim_id, expected);
    CHECK(w.file_exist(dimension_data_file(dim_id)) == expected);
}

} // namespace

TEST_CASE("legacy world conversion preserves dimension records and committed characters",
          "[world][sqlite]") {
    WORLDINFO legacy;
    legacy.world_name = "legacy_conversion_" + get_pid_string();
    legacy.world_save_format = save_format::V1;
    WORLDINFO current;
    current.world_name = "sqlite_conversion_" + get_pid_string();
    current.world_save_format = save_format::V2_COMPRESSED_SQLITE3;
    REQUIRE_FALSE(dir_exist(legacy.folder_path()));
    REQUIRE_FALSE(dir_exist(current.folder_path()));
    const auto cleanup = on_out_of_scope([&]() {
        remove_tree(current.folder_path());
        remove_tree(legacy.folder_path());
    });
    world source(&legacy);
    write_dimension_save_records(source, "other");
    const auto name = save_t::from_save_id(g->u.get_save_id());
    REQUIRE(source.write_to_file(name.base_path() + SAVE_EXTENSION, write_empty_json));
    REQUIRE(source.write_to_file(name.base_path() + ".ready-player", write_text));
    world converted(&current);
    converted.convert_from_v1(legacy);
    check_dimension_save_records(converted, "other", true);
    current.discover_player_saves();
    REQUIRE(current.save_exists(name));
    REQUIRE(converted.read_from_file(current.player_save_filename(name), [](std::istream& in) {
        std::string contents;
        in >> contents;
        CHECK(contents == "data");
    }));
}

TEST_CASE("sqlite map database accepts concurrent map writes", "[world][sqlite]") {
    auto* const w = g->get_active_world();
    REQUIRE(w != nullptr);
    REQUIRE(w->info->world_save_format == save_format::V2_COMPRESSED_SQLITE3);

    static constexpr auto write_count = 64;
    const auto dim_id = "sqlite_concurrent_" + get_pid_string();

    parallel_for(0, write_count, [&](const auto i) {
        const auto omt_addr = concurrent_test_omt(i);
        if (!w->write_map_omt(dim_id, omt_addr, [](std::ostream& out) { out << "[]"; })) {
            throw std::runtime_error("failed to write sqlite map omt");
        }
    });

    const auto all_written =
        std::ranges::all_of(std::views::iota(0, write_count), [&](const auto i) {
            const auto omt_addr = concurrent_test_omt(i);
            return w->read_map_omt(dim_id, omt_addr, [](JsonIn& jsin) {
                jsin.start_array();
                jsin.end_array();
            });
        });
    CHECK(all_written);
}

TEST_CASE("sqlite save rollback preserves resident and evicted map data", "[world][sqlite]") {
    const auto evicted = GENERATE(false, true);
    CAPTURE(evicted);
    auto* const w = g->get_active_world();
    REQUIRE(w != nullptr);
    REQUIRE(w->info->world_save_format == save_format::V2_COMPRESSED_SQLITE3);
    const auto dim = dimension_id("sqlite_save_rollback_" + get_pid_string());
    const auto cleanup = on_out_of_scope([&]() {
        w->rollback_save_tx();
        MAPBUFFER_REGISTRY.unload_dimension(dim);
        CHECK(w->delete_dimension_data(dim.str()));
    });
    const auto restore_mapgen = restore_on_out_of_scope<bool>(disable_mapgen);
    disable_mapgen = false;
    auto& buffer = MAPBUFFER_REGISTRY.get(dim);
    const auto base = project_to<coords::sm>(dimension_save_omt);
    for (const auto offset : {point_zero, point_east, point_south, point_south_east}) {
        const auto pos = base + offset;
        auto sm = std::make_unique<submap>(pos, dim);
        sm->set_all_ter(ter_id("t_floor"));
        sm->set_ter(point_sm_ms::zero(), ter_id("t_rock"));
        REQUIRE(buffer.add_submap(pos, sm));
    }
    if (evicted) { buffer.unload_omt(dimension_save_omt); }
    REQUIRE_FALSE(w->has_dimension_data(dim.str()));
    w->start_save_tx();
    buffer.save(false, false, false);
    w->rollback_save_tx();
    CHECK_FALSE(w->is_save_tx_active());
    CHECK_FALSE(w->has_dimension_data(dim.str()));

    w->start_save_tx();
    buffer.save(false, false, false);
    w->commit_save_tx();
    REQUIRE(w->has_dimension_data(dim.str()));
    buffer.clear();
    buffer.preload_omt(dimension_save_omt);
    buffer.drain_pending_submap_destroy();
    const auto* restored = buffer.lookup_submap_in_memory(base);
    REQUIRE(restored != nullptr);
    CHECK(restored->get_ter(point_sm_ms::zero()) == ter_id("t_rock"));
    CHECK(restored->get_ter(point_sm_ms(1, 1)) == ter_id("t_floor"));
}

TEST_CASE(
    "sqlite player connections opened during saves participate in rollback", "[world][sqlite]") {
    auto* const w = g->get_active_world();
    REQUIRE(w != nullptr);
    REQUIRE(w->info->world_save_format == save_format::V2_COMPRESSED_SQLITE3);
    const auto dim = "sqlite_player_rollback_" + get_pid_string();
    const auto cleanup = on_out_of_scope([&]() {
        w->rollback_save_tx();
        CHECK(w->delete_dimension_data(dim));
    });
    w->release_player_db();
    w->start_save_tx();
    REQUIRE(w->write_player_mm_omt(dim, dimension_save_mmr, write_empty_json));
    w->rollback_save_tx();
    CHECK_FALSE(w->is_save_tx_active());
    CHECK_FALSE(w->read_player_mm_omt(dim, dimension_save_mmr, read_empty_json));
    w->start_save_tx();
    REQUIRE(w->write_player_mm_omt(dim, dimension_save_mmr, write_empty_json));
    w->commit_save_tx();
    CHECK(w->read_player_mm_omt(dim, dimension_save_mmr, read_empty_json));
}

/// Change the save ID with dirty player records and reopen the destination after commit or rollback.
TEST_CASE("player database rename respects the save transaction", "[world][sqlite]") {
    auto* const w = g->get_active_world();
    REQUIRE(w != nullptr);
    REQUIRE(w->info->world_save_format == save_format::V2_COMPRESSED_SQLITE3);
    const auto original = g->u.get_save_id();
    const auto first = "rename_source_" + get_pid_string();
    const auto second = "rename_destination_" + get_pid_string();
    const auto db_path = [&](const std::string& id) {
        return w->info->folder_path() + "/" + base64_encode(id) + ".sqlite3";
    };
    REQUIRE_FALSE(file_exist(db_path(first)));
    REQUIRE_FALSE(file_exist(db_path(second)));
    w->release_player_db();
    const auto cleanup = on_out_of_scope([&]() {
        w->rollback_save_tx();
        w->release_player_db();
        g->u.set_save_id(original);
        for (const auto& id : {first, second}) {
            if (file_exist(db_path(id))) { remove_file(db_path(id)); }
        }
    });
    g->u.set_save_id(first);
    write_player_dimension_records(*w, "baseline");
    w->start_save_tx();
    write_player_dimension_records(*w, "pending");
    g->u.set_save_id(second);
    check_player_dimension_records(*w, "pending", true);
    REQUIRE_FALSE(file_exist(db_path(second)));
    bool committed = false;
    SECTION("occupied destination is preserved") {
        sqlite3* existing = nullptr;
        REQUIRE(sqlite3_open(db_path(second).c_str(), &existing) == SQLITE_OK);
        const auto release = on_out_of_scope([&]() { sqlite3_close(existing); });
        REQUIRE(sqlite3_exec(existing, "CREATE TABLE marker(value); INSERT INTO marker VALUES(42);",
                             nullptr, nullptr, nullptr) == SQLITE_OK);
        CHECK_FALSE(w->info->save_id_available(second));
        REQUIRE_THROWS_AS(w->commit_save_tx(), std::ios_base::failure);
        CHECK_FALSE(w->is_save_tx_active());
        CHECK(g->u.get_save_id() == first);
        check_player_dimension_records(*w, "pending", false);
        sqlite3_stmt* marker = nullptr;
        REQUIRE(sqlite3_prepare_v2(existing, "SELECT value FROM marker", -1, &marker, nullptr) == SQLITE_OK);
        const auto finalize = on_out_of_scope([&]() { sqlite3_finalize(marker); });
        REQUIRE(sqlite3_step(marker) == SQLITE_ROW);
        CHECK(sqlite3_column_int(marker, 0) == 42);
        return;
    }
    SECTION("a character save without a database also reserves the name") {
        const auto path = w->info->folder_path() + "/" + base64_encode(second) + SAVE_EXTENSION;
        REQUIRE(create_file_exclusively(path));
        const auto remove_marker = on_out_of_scope([&]() { remove_file(path); });
        CHECK_FALSE(w->info->save_id_available(second));
        REQUIRE_THROWS_AS(w->commit_save_tx(), std::ios_base::failure);
        CHECK(g->u.get_save_id() == first);
        CHECK(file_exist(path));
        CHECK_FALSE(file_exist(db_path(second)));
        check_player_dimension_records(*w, "pending", false);
        return;
    }
    SECTION("commit") {
        w->commit_save_tx();
        committed = true;
        CHECK(file_exist(db_path(second)));
    }
    SECTION("rollback") { w->rollback_save_tx(); }
    check_player_dimension_records(*w, "baseline", true);
    check_player_dimension_records(*w, "pending", committed);
    write_player_dimension_records(*w, "destination_only");
    w->release_player_db();
    check_player_dimension_records(*w, "destination_only", true);
    w->release_player_db();
    g->u.set_save_id(first);
    check_player_dimension_records(*w, "baseline", true);
    check_player_dimension_records(*w, "destination_only", false);
}

TEST_CASE("world discovery and load use only a committed pending player file", "[world][sqlite]") {
    auto* const w = g->get_active_world();
    REQUIRE(w != nullptr);
    REQUIRE(w->info->world_save_format == save_format::V2_COMPRESSED_SQLITE3);
    const auto original = g->u.get_save_id();
    const auto name = save_t::from_save_id("pending_player_" + get_pid_string());
    const auto base = name.base_path();
    const auto staged = base + ".pending-player-123";
    const auto abandoned = base + ".pending-player-124";
    const auto folder = w->info->folder_path() + "/";
    REQUIRE(w->info->save_id_available(name.decoded_name()));
    REQUIRE_FALSE(file_exist(folder + staged));
    REQUIRE_FALSE(file_exist(folder + abandoned));
    const auto restore_list = restore_on_out_of_scope(w->info->world_saves);
    w->release_player_db();
    const auto cleanup = on_out_of_scope([&]() {
        w->rollback_save_tx();
        w->release_player_db();
        g->u.set_save_id(original);
        for (const auto& file : {staged, abandoned, base + SAVE_EXTENSION, base + ".sqlite3"}) {
            if (file_exist(folder + file)) { remove_file(folder + file); }
        }
    });
    g->u.set_save_id(name.decoded_name());
    REQUIRE(w->write_to_file(staged, write_text));
    REQUIRE(w->write_to_file(abandoned, write_text));
    SECTION("legacy worlds distinguish ready files from uncommitted writes") {
        const auto restore_format = restore_on_out_of_scope(w->info->world_save_format);
        w->info->world_save_format = save_format::V1;
        const auto ready = base + ".ready-player";
        const auto remove_ready = on_out_of_scope([&]() { remove_file(folder + ready); });
        w->info->discover_player_saves();
        CHECK_FALSE(w->info->save_exists(name));
        REQUIRE(rename_file(folder + staged, folder + ready));
        w->info->discover_player_saves();
        CHECK(w->info->save_exists(name));
        CHECK(w->info->player_save_filename(name) == ready);
        return;
    }
    SECTION("SQLite worlds match the committed filename") {
        w->info->discover_player_saves();
        CHECK_FALSE(w->info->save_exists(name));
        w->start_save_tx();
        w->commit_save_tx(staged);
        w->info->discover_player_saves();
        CHECK(w->info->save_exists(name));
        CHECK(w->info->player_save_filename(name) == staged);
        REQUIRE(w->write_to_file(base + SAVE_EXTENSION, write_text));
        CHECK(w->info->player_save_filename(name) == staged);
        REQUIRE(rename_file(folder + staged, folder + base + SAVE_EXTENSION));
        CHECK(w->info->player_save_filename(name) == base + SAVE_EXTENSION);
    }
}

TEST_CASE("locked player database leaves map data uncommitted and permits retry", "[world][sqlite]") {
    auto* const w = g->get_active_world();
    REQUIRE(w != nullptr);
    REQUIRE(w->info->world_save_format == save_format::V2_COMPRESSED_SQLITE3);
    const auto dim = "sqlite_partial_commit_" + get_pid_string();
    auto* reader = static_cast<sqlite3*>(nullptr);
    const auto cleanup = on_out_of_scope([&]() {
        sqlite3_close(reader);
        w->rollback_save_tx();
        CHECK(w->delete_dimension_data(dim));
    });
    CHECK_FALSE(w->read_player_mm_omt(dim, dimension_save_mmr, read_empty_json));
    const auto player_db_path =
        w->info->folder_path() + "/" + base64_encode(get_avatar().get_save_id()) + ".sqlite3";
    REQUIRE(sqlite3_open(player_db_path.c_str(), &reader) == SQLITE_OK);
    // A held reader prevents the save from acquiring the player write lock.
    REQUIRE(sqlite3_exec(reader, "BEGIN; SELECT * FROM files;", nullptr, nullptr, nullptr)
            == SQLITE_OK);
    const auto errors = capture_debug_errors_during([&]() {
        REQUIRE_THROWS_AS(w->start_save_tx(), std::ios_base::failure);
    });
    CHECK(errors == "Failed to execute sqlite statement: database is locked\n");
    CHECK_FALSE(w->is_save_tx_active());
    CHECK_FALSE(w->read_map_omt(dim, dimension_save_omt, read_empty_json));
    CHECK_FALSE(w->read_player_mm_omt(dim, dimension_save_mmr, read_empty_json));
    REQUIRE(sqlite3_exec(reader, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
    w->start_save_tx();
    REQUIRE(w->write_map_omt(dim, dimension_save_omt, write_empty_json));
    REQUIRE(w->write_player_mm_omt(dim, dimension_save_mmr, write_empty_json));
    w->commit_save_tx();
    CHECK(w->read_player_mm_omt(dim, dimension_save_mmr, read_empty_json));
}

TEST_CASE("dimension prefix queries report SQLite errors", "[world][sqlite]") {
    const auto operation = GENERATE(as<std::string>{}, "prepare", "bind", "read", "delete");
    auto* db = static_cast<sqlite3*>(nullptr);
    const auto cleanup = on_out_of_scope([&]() { sqlite3_close(db); });
    REQUIRE(sqlite3_open(":memory:", &db) == SQLITE_OK);
    const auto* sql =
        operation == "prepare" ? "CREATE TABLE unrelated(path TEXT)"
        : operation == "read"
            ? "CREATE VIEW files AS SELECT abs(-9223372036854775808) AS path"
            : "CREATE TABLE files(path TEXT);"
              "INSERT INTO files VALUES('dimensions/query_error/record');"
              "CREATE TRIGGER reject_delete BEFORE DELETE ON files "
              "BEGIN SELECT RAISE(ABORT, 'forced deletion failure'); END;";
    REQUIRE(sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
    auto prefix = std::string("dimensions/query_error/");
    if (operation == "bind") {
        sqlite3_limit(db, SQLITE_LIMIT_LENGTH, 8);
        prefix.append(sqlite3_limit(db, SQLITE_LIMIT_LENGTH, -1), 'x');
    }
    CAPTURE(operation);
    const auto result = query_sqlite_file_prefix(
        db, prefix,
        operation == "delete" ? sqlite_prefix_operation::erase : sqlite_prefix_operation::exists);
    REQUIRE_FALSE(result.has_value());
    const auto* expected_error =
        operation == "prepare" ? "no such table: files"
        : operation == "bind"  ? "Failed to bind parameter"
        : operation == "read"
            ? "integer overflow"
            : "forced deletion failure";
    CHECK(result.error().find(expected_error) != std::string::npos);
    CHECK(sqlite3_next_stmt(db, nullptr) == nullptr);
    CHECK(sqlite3_exec(db, "SELECT 1", nullptr, nullptr, nullptr) == SQLITE_OK);
}

TEST_CASE("dimension prefix queries preserve literal prefix boundaries", "[world][sqlite]") {
    auto* db = static_cast<sqlite3*>(nullptr);
    const auto cleanup = on_out_of_scope([&]() { sqlite3_close(db); });
    REQUIRE(sqlite3_open(":memory:", &db) == SQLITE_OK);
    REQUIRE(
        sqlite3_exec(
            db,
            "CREATE TABLE files(path TEXT PRIMARY KEY);"
            "INSERT INTO files VALUES('dimensions/pocket_1%/map'), ('dimensions/pocket_1%/seen'),"
            "('dimensions/pocket_1%_extra/map'), ('dimensions/pocketX1other/map');",
            nullptr, nullptr, nullptr)
        == SQLITE_OK);
    const auto exists = sqlite_prefix_operation::exists;
    CHECK(query_sqlite_file_prefix(db, "dimensions/pocket_1%/", exists) == SQLITE_ROW);
    CHECK(query_sqlite_file_prefix(db, "dimensions/pocket_1%/", sqlite_prefix_operation::erase)
          == SQLITE_DONE);
    CHECK(sqlite3_changes(db) == 2);
    CHECK(query_sqlite_file_prefix(db, "dimensions/pocket_1%/", exists) == SQLITE_DONE);
    CHECK(query_sqlite_file_prefix(db, "dimensions/pocket_1%_extra/", exists) == SQLITE_ROW);
    CHECK(query_sqlite_file_prefix(db, "dimensions/pocketX1other/", exists) == SQLITE_ROW);
    CHECK(query_sqlite_file_prefix(db, "", exists) == SQLITE_ROW);
    CHECK(sqlite3_next_stmt(db, nullptr) == nullptr);
}

TEST_CASE("delete_dimension_data rejects unsafe dimension ids", "[world]") {
    auto* const w = g->get_active_world();
    REQUIRE(w != nullptr);

    CHECK_FALSE(w->delete_dimension_data(""));
    CHECK_FALSE(w->delete_dimension_data("."));
    CHECK_FALSE(w->delete_dimension_data(".."));
    CHECK_FALSE(w->delete_dimension_data("lua/test"));
    CHECK_FALSE(w->delete_dimension_data("lua\\test"));
    CHECK_FALSE(w->delete_dimension_data(std::string("lua") + '\0' + "test"));
}

TEST_CASE("delete_dimension_data removes sqlite dimension save data", "[world][sqlite]") {
    auto* const w = g->get_active_world();
    REQUIRE(w != nullptr);
    REQUIRE(w->info->world_save_format == save_format::V2_COMPRESSED_SQLITE3);
    const auto dim_id = "sqlite_delete_dimension_" + get_pid_string();
    const auto sibling_dim_id = dim_id + "_extra";
    const auto original_save_id = g->u.get_save_id();
    const auto other_save_id = "sqlite_dimension_other_player_" + get_pid_string();
    const auto original_world_saves = w->info->world_saves;
    const auto other_db_path =
        w->info->folder_path() + "/" + base64_encode(other_save_id) + ".sqlite3";
    const auto restore_player = on_out_of_scope([&]() {
        w->release_player_db();
        g->u.set_save_id(original_save_id);
        w->info->world_saves = original_world_saves;
        if (file_exist(other_db_path)) { remove_file(other_db_path); }
    });
    w->info->add_save(save_t::from_save_id(original_save_id));
    w->info->add_save(save_t::from_save_id(other_save_id));

    write_dimension_save_records(*w, dim_id);
    write_dimension_save_records(*w, sibling_dim_id);
    check_dimension_save_records(*w, dim_id, true);
    check_dimension_save_records(*w, sibling_dim_id, true);

    w->release_player_db();
    g->u.set_save_id(other_save_id);
    write_player_dimension_records(*w, dim_id);
    write_player_dimension_records(*w, sibling_dim_id);
    check_player_dimension_records(*w, dim_id, true);
    check_player_dimension_records(*w, sibling_dim_id, true);

    w->release_player_db();
    g->u.set_save_id(original_save_id);
    CHECK(w->has_dimension_data(dim_id));
    REQUIRE(w->delete_dimension_data(dim_id));
    check_dimension_save_records(*w, dim_id, false);
    check_dimension_save_records(*w, sibling_dim_id, true);

    w->release_player_db();
    g->u.set_save_id(other_save_id);
    check_player_dimension_records(*w, dim_id, false);
    check_player_dimension_records(*w, sibling_dim_id, true);

    w->release_player_db();
    g->u.set_save_id(original_save_id);
    REQUIRE(w->delete_dimension_data(sibling_dim_id));
}

TEST_CASE("delete_dimension_data removes legacy dimension save data", "[world]") {
    auto* const w = g->get_active_world();
    REQUIRE(w != nullptr);
    const auto original_format = w->info->world_save_format;
    const auto restore_format = on_out_of_scope([&]() {
        w->info->world_save_format = original_format;
    });
    w->info->world_save_format = save_format::V1;
    const auto dim_id = "legacy_delete_dimension_" + get_pid_string();
    const auto sibling_dim_id = dim_id + "_extra";

    write_dimension_save_records(*w, dim_id);
    write_dimension_save_records(*w, sibling_dim_id);
    check_dimension_save_records(*w, dim_id, true);
    check_dimension_save_records(*w, sibling_dim_id, true);

    CHECK(w->has_dimension_data(dim_id));
    REQUIRE(w->delete_dimension_data(dim_id));
    check_dimension_save_records(*w, dim_id, false);
    check_dimension_save_records(*w, sibling_dim_id, true);
    REQUIRE(w->delete_dimension_data(sibling_dim_id));
}

TEST_CASE("sqlite map database accepts concurrent map reads", "[world][sqlite]") {
    auto* const w = g->get_active_world();
    REQUIRE(w != nullptr);
    REQUIRE(w->info->world_save_format == save_format::V2_COMPRESSED_SQLITE3);

    static constexpr auto read_count = 64;
    const auto dim_id = "sqlite_concurrent_reads_" + get_pid_string();

    std::ranges::for_each(std::views::iota(0, read_count), [&](const auto i) {
        const auto omt_addr = concurrent_test_omt(i + read_count);
        REQUIRE(w->write_map_omt(dim_id, omt_addr, [](std::ostream& out) { out << "[]"; }));
    });

    auto all_read = std::atomic_bool{true};
    const auto read_empty_array = [](JsonIn& jsin) {
        jsin.start_array();
        jsin.end_array();
    };
    parallel_for(0, read_count, [&](const auto i) {
        const auto omt_addr = concurrent_test_omt(i + read_count);
        if (!w->read_map_omt(dim_id, omt_addr, read_empty_array)) {
            all_read.store(false, std::memory_order_relaxed);
        }
    });

    CHECK(all_read.load(std::memory_order_relaxed));
}

TEST_CASE("sqlite_read_that_throws_does_not_hide_later_writes", "[world][sqlite]") {
    auto* const w = g->get_active_world();
    REQUIRE(w->info->world_save_format == save_format::V2_COMPRESSED_SQLITE3);
    const auto dim_id = "sqlite_failed_read_" + get_pid_string();
    const auto write = [&](const std::string& text) {
        return w->write_overmap(dim_id, dimension_save_om, [&](std::ostream& out) { out << text; });
    };

    REQUIRE(write("old"));
    CHECK_THROWS(w->read_overmap(dim_id, dimension_save_om, [](std::istream&) {
        throw std::runtime_error("bad save data");
    }));
    REQUIRE(write("new"));

    auto value = std::string{};
    REQUIRE(w->read_overmap(dim_id, dimension_save_om, [&](std::istream& in) { in >> value; }));
    CHECK(value == "new");
}

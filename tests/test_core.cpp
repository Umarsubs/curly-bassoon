// test_core.cpp - plain-main asserts, no framework.
// Build (from NewEngine/):
//   g++ -std=c++17 -Isrc tests/test_core.cpp src/core/engine.cpp
//       src/lobby/lobby.cpp src/assets/map_import.cpp
//       src/assets/fastfile.cpp -lz -o /tmp/test_core && /tmp/test_core
#include <app/a11y_wiring.h>
#include <app/character_loader.h>
#include <app/cod4_paths.h>
#include <app/accessibility.h>
#include <app/lobby_app.h>
#include <app/map_app.h>
#include <app/profile.h>
#include <app/settings.h>
#include <audio/audio.h>
#include <audio/audio_output.h>
#include <audio/voice_chat.h>
#include <game/squad.h>
#include <audio/synth.h>
#include <assets/fastfile.h>
#include <assets/map_import.h>
#include <assets/material_decode.h>
#include <assets/sound_decode.h>
#include <assets/xmodel_decode.h>
#include <assets/cooker.h>
#include <assets/obj_import.h>
#include <assets/pack.h>
#include <assets/texture_compress.h>
#include <app/model_viewer.h>
#include <core/engine.h>
#include <core/frame_stats.h>
#include <core/graphics_quality.h>
#include <core/math.h>
#include <core/spatial_grid.h>
#include <render/perf_plan.h>
#include <render/matrix_packing.h>
#include <scene/mesh_lod.h>
#include <scene/perf.h>
#include <game/biome.h>
#include <game/campaign.h>
#include <game/coop.h>
#include <game/horde.h>
#include <game/buildings.h>
#include <game/consumables.h>
#include <game/editor.h>
#include <game/environment.h>
#include <game/modes.h>
#include <game/weapon.h>
#include <game/airdrop.h>
#include <game/drop.h>
#include <game/postmatch.h>
#include <game/replay.h>
#include <game/spectate.h>
#include <game/theater.h>
#include <game/terrain.h>
#include <game/training.h>
#include <game/vehicle.h>
#include <game/aircraft.h>
#include <game/roads.h>
#include <game/water.h>
#include <net/net.h>
#include <net/discovery.h>
#include <net/session.h>
#include <net/socket.h>
#include <net/validation.h>
#include <server/dedicated_server.h>
#include <lobby/lobby.h>
#include <mods/mod_package.h>
#include <mods/mod_sync.h>
#include <mods/mods.h>
#include <ui/expressions.h>
#include <ui/font.h>
#include <ui/ui.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

static int g_checks = 0, g_failures = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_failures; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_NEAR(a, b, eps) CHECK(std::fabs((a) - (b)) <= (eps))

static void TestMath() {
    using namespace ne;
    Vec3 a{1, 2, 3}, b{4, -5, 6};
    CHECK_NEAR(a.Dot(b), 12.0f, 1e-5f);
    Vec3 c = Vec3{1, 0, 0}.Cross(Vec3{0, 1, 0});
    CHECK_NEAR(c.z, 1.0f, 1e-5f);
    CHECK_NEAR(Vec3({3, 4, 0}).Length(), 5.0f, 1e-5f);
    CHECK_NEAR(Lerp(0, 10, 0.25f), 2.5f, 1e-5f);
    CHECK_NEAR(Clamp(5, 0, 1), 1.0f, 1e-5f);
    CHECK_NEAR(Smoothstep(0, 1, 0.5f), 0.5f, 1e-5f);
    Vec3 r = Quat::AxisAngle({0, 0, 1}, 90).Rotate({1, 0, 0});
    CHECK_NEAR(r.x, 0.0f, 1e-4f);
    CHECK_NEAR(r.y, 1.0f, 1e-4f);
    Mat4 t = Mat4::Translation({10, 0, 0}) * Mat4::Scale({2, 2, 2});
    CHECK_NEAR(t.m[3][0], 20.0f, 1e-5f); // row-vector: T then S scales offset
    Bounds bounds{{0, 0, 0}, {2, 4, 6}};
    CHECK_NEAR(bounds.Center().y, 2.0f, 1e-5f);
}

static void TestConfig() {
    ne::Config cfg;
    cfg.Set("ui_lobbyEnable", "1", true);
    cfg.Set("r_fov", "80.5");
    cfg.Set("name", "Charles");
    CHECK(cfg.GetBool("ui_lobbyEnable"));
    CHECK(cfg.GetInt("ui_lobbyEnable") == 1);
    CHECK_NEAR(cfg.GetFloat("r_fov"), 80.5f, 1e-4f);
    CHECK(cfg.Get("name") == "Charles");
    CHECK(cfg.Get("missing", "fallback") == "fallback");
    CHECK(!cfg.GetBool("missing"));
    const char* path = "/tmp/ne_test_config.cfg";
    CHECK(cfg.SaveArchived(path));
    ne::Config loaded;
    CHECK(loaded.LoadFile(path));
    CHECK(loaded.GetBool("ui_lobbyEnable"));
}

static void TestCod4Paths() {
    using namespace ne::app;
    // Default + configured path searched first, common installs after.
    auto roots = Cod4SearchRoots("");
    CHECK(!roots.empty());
    CHECK(roots.front() == std::filesystem::path(kDefaultCod4Path));
    CHECK(std::string(kDefaultCod4Path) == "D:/Games/Call of Duty 4");
    auto custom = Cod4SearchRoots("E:/My Games/CoD4");
    CHECK(custom.front() == std::filesystem::path("E:/My Games/CoD4"));
    bool hasDefault = false, hasSteam = false;
    for (const auto& r : custom) {
        hasDefault |= r == std::filesystem::path(kDefaultCod4Path);
        hasSteam |= r.string().find("steamapps/common/Call of Duty 4") !=
                    std::string::npos;
    }
    CHECK(hasDefault);
    CHECK(hasSteam);
    // No duplicates when configured path is also a common install.
    auto dup = Cod4SearchRoots(kDefaultCod4Path);
    CHECK(std::count(dup.begin(), dup.end(),
                     std::filesystem::path(kDefaultCod4Path)) == 1);
    // Zone dir / .ff paths normalize back to the game root.
    CHECK(NormalizeCod4Root("D:/Games/Call of Duty 4/zone/english") ==
          std::filesystem::path("D:/Games/Call of Duty 4"));
    CHECK(NormalizeCod4Root(
              "D:/Games/Call of Duty 4/zone/english/lobby_assets.ff") ==
          std::filesystem::path("D:/Games/Call of Duty 4"));
    // Config plumbing: game.cod4Path, default when unset/empty.
    ne::Config cfg;
    CHECK(Cod4PathFromConfig(cfg) == kDefaultCod4Path);
    cfg.Set(kCod4PathConfigKey, "F:/CoD4");
    CHECK(Cod4PathFromConfig(cfg) == "F:/CoD4");
    cfg.Set(kCod4PathConfigKey, "");
    CHECK(Cod4PathFromConfig(cfg) == kDefaultCod4Path);
    SetConfiguredCod4Path("F:/CoD4");
    CHECK(ConfiguredCod4Path() == "F:/CoD4");
    SetConfiguredCod4Path("");
    CHECK(ConfiguredCod4Path() == kDefaultCod4Path);
}

static void TestExpressions() {
    using namespace engine::ui;
    ExpressionContext ctx;
    ctx.fps = 60; ctx.ping = 25; ctx.virtualWidth = 853;
    CHECK_NEAR(Expression("1 + 2 * 3").evalNumber(ctx), 7, 1e-9);
    CHECK_NEAR(Expression("lerp(0, 100, 0.5)").evalNumber(ctx), 50, 1e-9);
    CHECK_NEAR(Expression("clamp(5, 0, 1)").evalNumber(ctx), 1, 1e-9);
    CHECK_NEAR(Expression("smoothstep(0, 1, 0.5)").evalNumber(ctx), 0.5, 1e-9);
    CHECK_NEAR(Expression("getFPS()").evalNumber(ctx), 60, 1e-9);
    CHECK_NEAR(Expression("virtualWidth()").evalNumber(ctx), 853, 1e-9);
    CHECK(Expression("getPing() < 50").evalBool(ctx));
    CHECK(Expression("formatTime(65000)").evalString(ctx) == "1:05");
    CHECK(Expression("substr(\"lobby\", 1, 3)").evalString(ctx) == "obb");
    CHECK(Expression("strcat(\"Lv. \", 42)").evalString(ctx) == "Lv. 42");
    CHECK(!Expression("1 +").eval(ctx).has_value());
}

static void TestUiLayout() {
    using namespace engine::ui;
    auto root = Node::make("root");
    root->setLayout(Layout::Column, 4);
    root->setSize(200, 300);
    auto a = root->add("a"); a->setSize(140, 30);
    auto b = root->add("b"); b->setSize(140, 26);
    root->layoutTree(Rect{0, 0, 640, 480});
    CHECK_NEAR(a->rect().y, 0.0f, 0.01f);
    CHECK_NEAR(b->rect().y, 34.0f, 0.01f); // 30 + spacing 4
    CHECK_NEAR(a->rect().w, 140.0f, 0.01f);
    CHECK(root->find("b") == b);

    auto row = Node::make("row");
    row->setLayout(Layout::Row, 10);
    row->setSize(300, 50);
    auto r1 = row->add("r1"); r1->setSize(100, 50);
    auto r2 = row->add("r2"); r2->setSize(100, 50);
    row->layoutTree(Rect{0, 0, 640, 480});
    CHECK_NEAR(r2->rect().x, 110.0f, 0.01f);
}

static void TestLobbyFlow() {
    using namespace engine::lobby;
    ItemCatalog catalog;
    bool started = false, ready = false;
    Lobby::Events events;
    events.onStartMatchmaking = [&](const PlaySelection&) { started = true; };
    events.onMatchReady = [&](const PlaySelection&) { ready = true; };
    Lobby lobby(catalog, events);
    CHECK(lobby.screen() == Screen::Showcase);
    lobby.back(); // ESC at home: no-op, never falls into gameplay
    CHECK(lobby.screen() == Screen::Showcase);
    lobby.show(Screen::Inventory);
    CHECK(lobby.screen() == Screen::Inventory);
    lobby.back();
    CHECK(lobby.screen() == Screen::Showcase);
    lobby.setMode(PlayMode::Solo);
    CHECK(lobby.pressPlay());
    CHECK(started);
    CHECK(lobby.matchmaking().state == QueueState::Searching);
    lobby.update(1.0);
    CHECK(lobby.matchmaking().searchSeconds >= 1.0);
    lobby.matchFound();
    CHECK(ready);
    auto ui = lobby.buildUi();
    CHECK(ui != nullptr);
    // Regression: lobby backdrop must not cover the 3D showcase
    // (screenshot was UI on black). No opaque fullscreen rect,
    // and a ModelViewport command must be present.
    ui->layoutTree({0, 0, 1920, 1080});
    bool hasViewport = false, opaqueFullscreen = false;
    for (const auto& cmd : ui->drawList()) {
        if (cmd.kind == engine::ui::DrawCommand::Kind::ModelViewport)
            hasViewport = true;
        if (cmd.kind == engine::ui::DrawCommand::Kind::Rect &&
            cmd.rect.w >= 1920 * 0.95f && cmd.rect.h >= 1080 * 0.95f &&
            cmd.color.a > 0.0f)
            opaqueFullscreen = true;
    }
    CHECK(hasViewport);
    CHECK(!opaqueFullscreen);
    // Regression (stacked screens screenshot): exactly one lobby
    // screen in the draw list. Sub-screens carry no showcase
    // menu column/plate, and switching screens never leaves the
    // previous sheet in the tree.
    {
        auto countId = [](engine::ui::Node::Ptr root,
                          const char* id) {
            int n = 0;
            std::vector<engine::ui::Node*> stack{root.get()};
            while (!stack.empty()) {
                auto* node = stack.back(); stack.pop_back();
                if (node->id == id) ++n;
                for (auto& c : node->children())
                    stack.push_back(c.get());
            }
            return n;
        };
        lobby.show(Screen::Campaign);
        auto camp = lobby.buildUi();
        CHECK(countId(camp, "campaign_sheet") == 1);
        CHECK(countId(camp, "play_sheet") == 0);
        CHECK(countId(camp, "menu_column") == 0);
        CHECK(countId(camp, "player_plate") == 0);
        lobby.show(Screen::PlaySelect);
        auto play = lobby.buildUi();
        CHECK(play.get() != camp.get());
        CHECK(countId(play, "play_sheet") == 1);
        CHECK(countId(play, "play_title") == 1);
        CHECK(countId(play, "campaign_sheet") == 0);
        CHECK(countId(play, "menu_column") == 0);
        // Rebuild is cached per screen (PLAY built once).
        CHECK(lobby.buildUi().get() == play.get());
        lobby.show(Screen::Showcase);
        auto home = lobby.buildUi();
        CHECK(countId(home, "menu_column") == 1);
        CHECK(countId(home, "play_sheet") == 0);
        CHECK(countId(home, "campaign_sheet") == 0);
        ui = home;
    }
    // Regression: lobby menu button text overflowed its button
    // (SEASON PASS). Every menu-column button's estimated text
    // width must fit its rect at 1600x900 too.
    ui->layoutTree({0, 0, 1600, 900});
    for (const char* id : {"play", "campaign", "inventory",
                           "missions", "season_pass", "ranked_menu",
                           "party", "servers", "theater", "mods"}) {
        auto node = ui->find(id);
        CHECK(node != nullptr);
        if (!node) continue;
        const float estW = float(node->text.size()) *
                           node->style.fontSize * 0.55f;
        CHECK(estW <= node->rect().w - 8.0f);
        CHECK(node->rect().right() <= 1600.0f - 24.0f);
    }
}

static const char* kTestMap = R"MAP(
{
"classname" "worldspawn"
{
( 0 0 0 ) ( 64 64 0 ) ( 0 64 0 ) caulk 0 0 0 1 1 0 0 0
( 0 0 64 ) ( 64 64 64 ) ( 64 0 64 ) brick/wall01 0 0 0 1 1 0 0 0
( 0 0 0 ) ( 0 64 64 ) ( 0 0 64 ) brick/wall01 0 0 0 1 1 0 0 0
( 64 0 0 ) ( 64 64 64 ) ( 64 64 0 ) brick/wall01 0 0 0 1 1 0 0 0
( 0 0 0 ) ( 64 0 64 ) ( 64 0 0 ) brick/wall01 0 0 0 1 1 0 0 0
( 0 64 0 ) ( 64 64 64 ) ( 0 64 64 ) brick/wall01 0 0 0 1 1 0 0 0
}
}
{
"classname" "mp_dm_spawn"
"origin" "32 32 80"
"angle" "90"
}
{
"classname" "light"
"origin" "32 32 200"
"radius" "500"
"_color" "1 0.9 0.8"
}
)MAP";

static void TestMapImport() {
    using namespace ne::assets;
    std::string error;
    std::vector<std::string> warnings;
    auto source = ParseMapText("test", kTestMap, error, &warnings);
    CHECK(source != nullptr);
    if (!source) { std::printf("map error: %s\n", error.c_str()); return; }
    CHECK(source->entities.size() == 3);
    CHECK(source->entities[0].brushes.size() == 1);
    CHECK(source->entities[0].brushes[0].sides.size() == 6);

    MapImportOptions options;
    options.unitsToMeters = 1.0f; // keep raw units for easy asserts
    auto data = CookMap(*source, options, error);
    CHECK(data != nullptr);
    if (!data) return;
    CHECK(data->collision.size() == 1);
    CHECK(data->collision[0].planes.size() == 6);
    CHECK(data->spawns.size() == 1);
    CHECK_NEAR(data->spawns[0].yaw, 90.0f, 0.01f);
    CHECK(data->lights.size() == 1);
    CHECK_NEAR(data->lights[0].radius, 500.0f, 0.01f);
    // caulk side must not render; brick sides form one surface group.
    CHECK(data->surfaces.size() == 1);
    if (!data->surfaces.empty()) {
        CHECK(data->surfaces[0].materialName == "brick/wall01");
        CHECK(data->surfaces[0].indexCount == 5 * 6); // 5 faces x 2 tris
    }
    CHECK(SurfaceForMaterial("metal/plate") == ne::physics::Surface::Metal);
    CHECK(SurfaceForMaterial("common/caulk") == ne::physics::Surface::Concrete);

    auto bad = ParseMapText("bad", "{ \"classname\" ", error);
    CHECK(bad == nullptr);
    CHECK(!error.empty());
}

// Builtin zlib/DEFLATE inflater vs Python zlib vectors (generated with
// zlib.compress / compressobj; plaintext rebuilt here deterministically).
// This is the path Windows MinGW builds take (no zlib.h there), so it is
// exercised directly even where system zlib exists.
static void TestBuiltinInflate() {
    using namespace ne::assets::ff;
    auto fromHex = [](const char* hex) {
        std::vector<uint8_t> bytes;
        auto nib = [](char c) {
            return c <= '9' ? c - '0' : c - 'a' + 10;
        };
        for (size_t i = 0; hex[i] && hex[i + 1]; i += 2)
            bytes.push_back(uint8_t(nib(hex[i]) * 16 + nib(hex[i + 1])));
        return bytes;
    };
    InflateFn inflate = BuiltinInflate();
    std::string error;
    auto checkVector = [&](const char* hex,
                           const std::vector<uint8_t>& expected) {
        std::vector<uint8_t> comp = fromHex(hex);
        std::vector<uint8_t> out;
        error.clear();
        bool ok = inflate(comp.data(), comp.size(), kMaxInflatedZone,
                          out, error);
        if (!ok) std::printf("builtin inflate error: %s\n", error.c_str());
        CHECK(ok);
        CHECK(out == expected);
    };

    // Empty stream.
    checkVector("78da030000000001", {});
    // Fixed-Huffman block (Z_FIXED strategy).
    {
        std::vector<uint8_t> expected;
        const char* line = "hello hello hello, lobby character!\n";
        for (int i = 0; i < 4; ++i)
            expected.insert(expected.end(), line, line + std::strlen(line));
        checkVector("7801cb48cdc9c957c840903a0a39f94949950ac919894589c"
                    "925a9458a5c1974540300ad563361",
                    expected);
    }
    // Stored block (level 0).
    {
        std::vector<uint8_t> expected(300);
        for (size_t i = 0; i < expected.size(); ++i)
            expected[i] = uint8_t((i * 7 + 3) % 256);
        checkVector(
            "7801012c01d3fe030a11181f262d343b424950575e656c737a81888f969da4ab"
            "b2b9c0c7ced5dce3eaf1f8ff060d141b222930373e454c535a61686f767d848b"
            "9299a0a7aeb5bcc3cad1d8dfe6edf4fb020910171e252c333a41484f565d646b"
            "727980878e959ca3aab1b8bfc6cdd4dbe2e9f0f7fe050c131a21282f363d444b"
            "525960676e757c838a91989fa6adb4bbc2c9d0d7dee5ecf3fa01080f161d242b"
            "323940474e555c636a71787f868d949ba2a9b0b7bec5ccd3dae1e8eff6fd040b"
            "121920272e353c434a51585f666d747b828990979ea5acb3bac1c8cfd6dde4eb"
            "f2f900070e151c232a31383f464d545b626970777e858c939aa1a8afb6bdc4cb"
            "d2d9e0e7eef5fc030a11181f262d343b424950575e656c737a81888f969da4ab"
            "b2b9c0c7ced5dce3eaf1f8ff060d141b222930a0b492e3",
            expected);
    }
    // Dynamic-Huffman block (level 9, varied text).
    {
        const char* words[] = {"body_mp_usmc_assault",
                               "head_mp_usmc_tactical_mich",
                               "casual_stand_idle", "material", "xmodel",
                               "xanim", "lobby", "zone", "texture", "shader"};
        std::string text;
        for (int i = 0; i < 120; ++i) {
            if (i) text += '\n';
            text += words[i % 10];
            text += ' ';
            text += std::to_string(i);
        }
        checkVector(
            "78da85d44b6ec3201080e13da7e008bc1fa7b1b08d144b765cc5584a7afa76c1"
            "0c5402ba84d52798f9e773fd4cc7d7745fc73285eb0af79e28238f1856bc4e61"
            "49db12f6e9d89607e56409d7fd7bba5278aed3b6ee910a7284145f5bd8a924ef"
            "e35ce34e157987e776504df6739e3fd490eff319a92529bed3fd8ad491eb11d6"
            "f8a29ecc2d051f335a0e5e41384a3850385878c6f0a2e1c8e11d8f187a44f35d"
            "2a8f408f008f008fc81e513c023da2e391438f6c7964fd51e891e091e091d923"
            "8b47a247763c6ae8512d8faa3caa4c0e78147854f6a8e251e8511d8f1e7a74cb"
            "a32b8f468fc651068fce1e5d3c1a3dbae331438f69794ce531e831e031b85bd9"
            "638ac7a0c7743c76e8b12d8fad3c163d163c163c1696bd782c7a6cc7e3861ed7"
            "f2b8cae3d0e3c0e3c0e3b2c755f5418feb78fcd0e35b1e5f793c7a3c783c787c"
            "f6f8e2f12587dd1e8e83c89a45647512596922c32832ac22832cb2aa8bac8491"
            "f564ffa5ba29fb13ebaad625d7a5d718ecbad855b2b9ff01de524c69",
            std::vector<uint8_t>(text.begin(), text.end()));
    }
    // Long matches: 70k zeros from a 91-byte stream.
    checkVector("78daedc13101000000c2a0f54f6d094fa0000000000000000000000000000000"
                "0000000000000000000000000000000000000000000000000000000000000000"
                "000000000000000000000000000000000000000080b701117f0001",
                std::vector<uint8_t>(70000, 0));
    // Far-back distance (~30.5k) repeat.
    {
        std::vector<uint8_t> expected;
        for (int i = 0; i < 512; ++i)
            expected.push_back(uint8_t((i * 37 + 11) % 256));
        expected.insert(expected.end(), 30000, 0);
        for (int i = 0; i < 512; ++i)
            expected.push_back(uint8_t((i * 37 + 11) % 256));
        checkVector(
            "78daedddd7221600004061291a3fd1908848a9b4086953140dd2d652942d9451"
            "b490ca4c68102a4553940a591525924ac32a6554565a32a2f912ee9cef0dce13"
            "1c81daaa5d671e34f4d758b3f75c5ed300adf55ee70bbe0e9ebed1e7d29366e9"
            "59e687e28b5a65752cfc135ffe94d7b50e4a2af9a538dfeec8adf2bf23173884"
            "a556f418bd78dbf1f4ca5e2a4b5c22b26a7a4f58b623eadec77eaa2b3d4edfaf"
            "175737d973f6e127c929eb3ce31e7d1934cd74ffc5c2ef43669a1dbcf2ac4546"
            "7b8b5fc28b76b9b95681d78b3b15e6d906df2cfba364b03534e58d90f222a763"
            "69ef7a8e35720ecfac161dbfd42df2ee87be9356b89fcaa9139bbc7a774c6ea3"
            "84e6da7db1f99f074edde07de1f137a9199b0e5c7efa63e8eccdbe579fb70d9b"
            "631970ed55c7703d9bc3374a7f8fd0b70f497efd6fd442c7a3b7df0a8f31dc7e"
            "22a34a649cb1ebc93beffb4c5cbe333abb56d0cdfb8500000000000000000000"
            "0000000000000000000000000000000000000000000000000000000000000000"
            "00a08b08f8e576ebfeffc443fe10",
            expected);
    }

    // Zip-bomb cap: 70k zeros must stop at maxOut.
    {
        std::vector<uint8_t> comp = fromHex(
            "78daedc13101000000c2a0f54f6d094fa0000000000000000000000000000000"
                "0000000000000000000000000000000000000000000000000000000000000000"
                "000000000000000000000000000000000000000080b701117f0001");
        std::vector<uint8_t> out;
        CHECK(!inflate(comp.data(), comp.size(), 1000, out, error));
        CHECK(out.size() <= 1000);
        CHECK(error.find("cap") != std::string::npos);
    }
    // Corrupt Adler-32, truncated stream, bad header check, preset dict.
    {
        std::vector<uint8_t> comp = fromHex(
            "7801cb48cdc9c957c840903a0a39f94949950ac919894589c925a9458a5c1974"
            "540300ad563361");
        std::vector<uint8_t> out;
        std::vector<uint8_t> badAdler = comp;
        badAdler.back() ^= 0xFF;
        CHECK(!inflate(badAdler.data(), badAdler.size(),
                       kMaxInflatedZone, out, error));
        CHECK(error.find("Adler") != std::string::npos);
        out.clear();
        CHECK(!inflate(comp.data(), comp.size() / 2, kMaxInflatedZone,
                       out, error));
        CHECK(!error.empty());
        std::vector<uint8_t> badHeader = comp;
        badHeader[1] ^= 0x01;
        out.clear();
        CHECK(!inflate(badHeader.data(), badHeader.size(),
                       kMaxInflatedZone, out, error));
        std::vector<uint8_t> preset = fromHex(
            "78f9062c0215cb00110a60120019910449");
        out.clear();
        CHECK(!inflate(preset.data(), preset.size(), kMaxInflatedZone,
                       out, error));
        CHECK(error.find("dictionary") != std::string::npos);
    }
    // A real (Python-zlib-compressed) synthetic zone opens through the
    // builtin inflater -- the lobby_assets.ff path on Windows.
    {
        ne::platform::FileData file;
        file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8); file.bytes.insert(file.bytes.end(), {5,0,0,0});
        std::vector<uint8_t> comp = fromHex(
            "78da4b6064c00e041870029096ff40c00ca54180919161080001277c7ec20692f2"
            "532ae3730be24b8b7393e3138b8b134b734a48b11100ff14151c");
        file.bytes.insert(file.bytes.end(), comp.begin(), comp.end());
        Zone zone;
        CHECK(zone.Open(file, BuiltinInflate(), error));
        if (!zone.IsOpen()) std::printf("zone error: %s\n", error.c_str());
        CHECK(zone.Find("body_mp_usmc_assault", AssetType::XModel) !=
              nullptr);
        // DefaultInflate (zlib here, builtin on MinGW) agrees.
        Zone zone2;
        CHECK(zone2.Open(file, DefaultInflate(), error));
        CHECK(zone2.Assets().size() == 1);
    }
}

static void TestFastFile() {
    using namespace ne::assets::ff;
    CHECK(std::string(AssetTypeName(AssetType::XModel)) == "xmodel");
    CHECK(std::string(AssetTypeName(AssetType::XAnim)) == "xanim");

    // Synthetic retail stream: XFile(44) + XAssetList(16) +
    // script strings + asset array + XModel + inline name.
    std::vector<uint8_t> image(sizeof(XFileHeader) +
                               sizeof(XAssetListHeader) + 512, 0);
    auto put32 = [&](size_t off, uint32_t v) {
        std::memcpy(image.data() + off, &v, 4);
    };
    put32(0, uint32_t(image.size()));       // size
    put32(8 + 4 * 4, 4096);                 // blockSize[4] virtual
    size_t listOff = sizeof(XFileHeader);
    put32(listOff + 0, 2);                  // stringCount
    put32(listOff + 4, kPtrFollow);         // strings
    put32(listOff + 8, 1);                  // assetCount
    put32(listOff + 12, kPtrFollow);        // assets
    size_t cur = listOff + sizeof(XAssetListHeader);
    put32(cur, kPtrFollow); put32(cur + 4, kPtrFollow); cur += 8;
    std::memcpy(image.data() + cur, "tag_origin", 11); cur += 11;
    std::memcpy(image.data() + cur, "j_head", 7); cur += 7;
    put32(cur, uint32_t(AssetType::XModel));
    put32(cur + 4, kPtrFollow); cur += 8;
    size_t model = cur; cur += 220;
    put32(model, kPtrFollow);               // name
    image[model + 4] = 1;                   // numBones
    image[model + 5] = 1;                   // numRootBones
    std::memcpy(image.data() + cur, "body_mp_usmc_assault", 21);

    ne::platform::FileData file;
    file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8); file.bytes.insert(file.bytes.end(), {5,0,0,0});
    file.bytes.insert(file.bytes.end(), image.begin(), image.end());
    InflateFn identity = [](const uint8_t* d, size_t n, size_t,
                            std::vector<uint8_t>& out, std::string&) {
        out.assign(d, d + n);
        return true;
    };
    Zone zone;
    std::string error;
    CHECK(zone.Open(file, identity, error));
    if (!zone.IsOpen()) std::printf("zone error: %s\n", error.c_str());
    CHECK(zone.Assets().size() == 1);
    CHECK(zone.WalkedAssets() == 1);
    CHECK(zone.ScriptStrings().size() == 2 &&
          zone.ScriptStrings()[1] == "j_head");
    CHECK(uint32_t(AssetType::XModel) == 3); // retail id, not 4
    const ZoneAsset* found = zone.Find("body_mp_usmc_assault",
                                       AssetType::XModel);
    CHECK(found != nullptr);
    CHECK(found && found->headerOffset == model);

    // Zone cache: same path opens once, shared instance returned.
    {
        const char* path = "/tmp/ne_zone_cache_test.ff";
        // Wrap the synthetic image in a stored-block zlib stream so
        // OpenZoneCached's DefaultInflate can read it.
        std::vector<uint8_t> ff(kMagicUnsigned, kMagicUnsigned + 8);
        ff.insert(ff.end(), {5, 0, 0, 0, 0x78, 0x01, 1});
        uint16_t len = uint16_t(image.size());
        ff.push_back(uint8_t(len)); ff.push_back(uint8_t(len >> 8));
        ff.push_back(uint8_t(~len)); ff.push_back(uint8_t(~len >> 8));
        ff.insert(ff.end(), image.begin(), image.end());
        uint32_t a = 1, b = 0;
        for (uint8_t byte : image) {
            a = (a + byte) % 65521; b = (b + a) % 65521;
        }
        uint32_t adler = (b << 16) | a;
        for (int i = 3; i >= 0; --i) ff.push_back(uint8_t(adler >> (i * 8)));
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(ff.data()), ff.size());
        out.close();
        std::string cacheError;
        auto z1 = OpenZoneCached(path, cacheError);
        auto z2 = OpenZoneCached(path, cacheError);
        CHECK(z1 && z1 == z2);
        CHECK(z1 && z1->Find("body_mp_usmc_assault",
                             AssetType::XModel) != nullptr);
        CHECK(CachedZoneCount() >= 1);
        auto missing = OpenZoneCached("/tmp/ne_no_such_zone.ff",
                                      cacheError);
        CHECK(!missing && !cacheError.empty());
    }

    ne::platform::FileData bad;
    bad.bytes = {'N', 'O', 'P', 'E', '!', '!', '!', '!'};
    Zone zone2;
    CHECK(!zone2.Open(bad, identity, error));
    CHECK(!error.empty());
}


static void TestSoundDecode() {
    using namespace ne::assets;
    using namespace ne::assets::ff;
    auto makeZone = [](uint32_t format, uint32_t bits, uint32_t channels,
                       const std::vector<uint8_t>& data, uint32_t blockSize,
                       uint32_t frames) {
        std::vector<uint8_t> image(sizeof(XFileHeader) +
            sizeof(XAssetListHeader) + 512, 0);
        const uint32_t base = uint32_t(sizeof(XFileHeader) +
            sizeof(XAssetListHeader));
        auto put32 = [&](uint32_t rel, uint32_t v) {
            std::memcpy(image.data() + base + rel, &v, 4);
        };
        auto putAbs = [&](size_t off, uint32_t v) {
            std::memcpy(image.data() + off, &v, 4);
        };
        putAbs(0, uint32_t(image.size())); putAbs(8, 512);
        size_t list = sizeof(XFileHeader);
        putAbs(list + 8, 1); putAbs(list + 12, kPtrFollow);
        put32(0, uint32_t(AssetType::LoadedSound));
        put32(4, kPtrFollow);
        put32(8, kPtrFollow);           // name
        put32(8 + 4, format);
        put32(8 + 12, uint32_t(data.size()));
        put32(8 + 16, 22050);
        put32(8 + 20, bits);
        put32(8 + 24, channels);
        put32(8 + 28, frames);
        put32(8 + 32, blockSize);
        put32(8 + 40, kPtrFollow);      // data
        std::memcpy(image.data() + base + 52, "weap_m4_fire", 13);
        std::memcpy(image.data() + base + 65, data.data(), data.size());
        ne::platform::FileData file;
        file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8);
        file.bytes.insert(file.bytes.end(), {5,0,0,0});
        file.bytes.insert(file.bytes.end(), image.begin(), image.end());
        InflateFn identity = [](const uint8_t* d, size_t n, size_t,
            std::vector<uint8_t>& out, std::string&) {
            out.assign(d, d + n); return true;
        };
        Zone zone; std::string error;
        CHECK(zone.Open(file, identity, error));
        return zone;
    };
    {   // PCM16 mono
        std::vector<uint8_t> data = {0,0, 0,64, 0,192, 255,127};
        Zone zone = makeZone(1, 16, 1, data, 0, 4);
        std::string error;
        auto s = FindLoadedSound(zone, "m4_fire", error);
        CHECK(s && s->samples.size() == 4 && s->sampleRate == 22050);
        CHECK(s && s->samples[1] > 0.49f && s->samples[2] < -0.49f);
    }
    {   // IMA ADPCM mono, one 8-byte block = 9 frames
        std::vector<uint8_t> data = {0,0,0,0, 0x77,0x77,0x77,0x77};
        Zone zone = makeZone(17, 4, 1, data, 8, 9);
        std::string error;
        auto s = FindLoadedSound(zone, "m4", error);
        CHECK(s && s->samples.size() == 9);
        CHECK(s && s->samples.back() > s->samples.front());
    }
    {   // Unsupported format reports why
        std::vector<uint8_t> data = {0,0,0,0};
        Zone zone = makeZone(99, 16, 1, data, 0, 1);
        std::string error;
        CHECK(!FindLoadedSound(zone, "m4", error));
        CHECK(!error.empty());
    }
}


static void TestRetailStreamLayout() {
    using namespace ne::assets;
    using namespace ne::assets::ff;
    // Zone: material with inline techset containing one follow
    // technique (decl+shader+args), then a loadedsound, then an
    // xanim using retail category layout. Walk must consume all.
    std::vector<uint8_t> image(sizeof(XFileHeader) +
                               sizeof(XAssetListHeader) + 8192, 0);
    const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader));
    auto put32 = [&](uint32_t rel, uint32_t v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto put16 = [&](uint32_t rel, uint16_t v) {
        std::memcpy(image.data() + base + rel, &v, 2);
    };
    auto put8 = [&](uint32_t rel, uint8_t v) { image[base + rel] = v; };
    auto putStr = [&](uint32_t rel, const char* s) {
        std::memcpy(image.data() + base + rel, s, std::strlen(s) + 1);
        return uint32_t(std::strlen(s) + 1);
    };
    auto putAbs32 = [&](size_t off, uint32_t v) {
        std::memcpy(image.data() + off, &v, 4);
    };
    putAbs32(0, uint32_t(image.size()));
    size_t listOff = sizeof(XFileHeader);
    putAbs32(listOff + 8, 3);             // assetCount
    putAbs32(listOff + 12, kPtrFollow);
    uint32_t cur = 0;
    put32(cur, uint32_t(AssetType::Material)); put32(cur + 4, kPtrFollow);
    put32(cur + 8, uint32_t(AssetType::LoadedSound));
    put32(cur + 12, kPtrFollow);
    put32(cur + 16, uint32_t(AssetType::XAnim));
    put32(cur + 20, kPtrFollow);
    cur += 24;
    // Material: 1 texture (inline image), techset inline.
    uint32_t mat = cur; cur += 80;
    put32(mat, kPtrFollow); put8(mat + 58, 1);
    put32(mat + 64, kPtrFollow); put32(mat + 68, kPtrFollow);
    cur += putStr(cur, "mtl_test");
    uint32_t tech = cur; cur += 148;
    put32(tech, kPtrFollow);
    put32(tech + 12, kPtrFollow);         // techniques[0] follow
    cur += putStr(cur, "lit_test");
    uint32_t technique = cur; cur += 8;   // header
    put32(technique, kPtrFollow);         // name
    put16(technique + 6, 1);              // passCount
    uint32_t pass = cur; cur += 20;
    put32(pass, kPtrFollow);              // vertexDecl inline 100B
    put32(pass + 4, kPtrFollow);          // vertexShader inline
    put8(pass + 12, 1);                   // perPrimArgCount
    put32(pass + 16, kPtrFollow);         // args inline
    cur += 100;                           // decl
    uint32_t shader = cur; cur += 16;
    put32(shader, kPtrFollow);            // shader name
    put32(shader + 8, kPtrFollow);        // program non-null
    put16(shader + 12, 2);                // programSize DWORDs
    cur += putStr(cur, "vs_test");
    cur += 8;                             // program
    uint32_t arg = cur; cur += 8;
    put16(arg, 1);                        // type literal
    put32(arg + 4, kPtrFollow);
    cur += 16;                            // literal floats
    cur += putStr(cur, "tech_test");      // technique name last
    uint32_t table = cur; cur += 12;
    put32(table, MaterialNameHash("colorMap")); put8(table + 7, 2);
    put32(table + 8, kPtrFollow);
    uint32_t img = cur; cur += 36;
    put32(img, 3); put32(img + 4, kPtrFollow);
    put16(img + 24, 4); put16(img + 26, 4); put32(img + 32, kPtrFollow);
    cur += putStr(cur, "test_col");
    put8(cur, 1); put16(cur + 2, 4); put16(cur + 4, 4);
    put32(cur + 8, uint32_t('D') | uint32_t('X') << 8 |
                       uint32_t('T') << 16 | uint32_t('1') << 24);
    put32(cur + 12, 8); cur += 16 + 8;
    // LoadedSound PCM16.
    uint32_t snd = cur; cur += 44;
    put32(snd, kPtrFollow); put32(snd + 4, 1); put32(snd + 12, 8);
    put32(snd + 16, 22050); put32(snd + 20, 16); put32(snd + 24, 1);
    put32(snd + 28, 4); put32(snd + 40, kPtrFollow);
    cur += putStr(cur, "weap_test_fire");
    cur += 8;
    // XAnim: 2 bones. Rot: cat0 x1 (identity, sequential), cat3 x1
    // (static quat z,w). Trans: cat7 x1 bone byte 1, cat8 x1 bone 0.
    // dataByte = trans bone bytes [1,0]; dataShort = static quat.
    uint32_t anim = cur; cur += 88;
    put32(anim, kPtrFollow);
    put16(anim + 4, 2);                   // dataByteCount
    put16(anim + 6, 2);                   // dataShortCount
    put16(anim + 8, 3);                   // dataIntCount
    put16(anim + 14, 30);                 // numframes
    put8(anim + 16, 1);                   // loop
    put8(anim + 18 + 0, 1); put8(anim + 18 + 3, 1);
    put8(anim + 18 + 7, 1); put8(anim + 18 + 8, 1);
    put8(anim + 18 + 9, 2);               // total
    float rate = 30.0f;
    std::memcpy(image.data() + base + anim + 40, &rate, 4);
    put32(anim + 48, kPtrFollow);         // names
    put32(anim + 52, kPtrFollow);         // dataByte
    put32(anim + 56, kPtrFollow);         // dataShort
    put32(anim + 60, kPtrFollow);         // dataInt
    cur += putStr(cur, "test_idle");
    put16(cur, 0); put16(cur + 2, 1); cur += 4; // name ids (no strings)
    put8(cur, 1); put8(cur + 1, 0); cur += 2;   // trans bone bytes
    put16(cur, 0); put16(cur + 2, 32767); cur += 4; // static quat
    float trans[3] = {1, 2, 3};
    std::memcpy(image.data() + base + cur, trans, 12); cur += 12;

    ne::platform::FileData file;
    file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8);
    file.bytes.insert(file.bytes.end(), {5, 0, 0, 0});
    file.bytes.insert(file.bytes.end(), image.begin(), image.end());
    InflateFn identity = [](const uint8_t* d, size_t n, size_t,
                            std::vector<uint8_t>& out, std::string&) {
        out.assign(d, d + n); return true;
    };
    Zone zone; std::string error, warnings;
    CHECK(zone.Open(file, identity, error));
    CHECK(zone.WalkedAssets() == 3);
    if (!zone.WalkStopReason().empty())
        std::printf("walk stop: %s\n", zone.WalkStopReason().c_str());
    auto material = DecodeMaterialByName(zone, "mtl_test", {}, error,
                                         &warnings);
    CHECK(material && material->def.colorMap == "test_col");
    auto sound = FindLoadedSound(zone, "test_fire", error);
    CHECK(sound && sound->samples.size() == 4);
    auto decoded = DecodeXAnimByName(zone, "test_idle", error, &warnings);
    CHECK(decoded != nullptr);
    CHECK(warnings.find("out of range") == std::string::npos);
    CHECK(decoded && decoded->tracks.size() == 2);
    // Retail layout: packed arrays captured verbatim, evaluated
    // by XAnimCalcParts (no keyframe conversion).
    CHECK(decoded && decoded->retail != nullptr);
    CHECK(decoded && decoded->retail->dataByte.size() == 2 &&
          decoded->retail->dataByte[0] == 1 &&
          decoded->retail->dataByte[1] == 0);
    CHECK(decoded && decoded->tracks[0].rotCategory == 0 &&
          decoded->tracks[0].transCategory == 8);
    CHECK(decoded && decoded->tracks[1].rotCategory == 3 &&
          decoded->tracks[1].transCategory == 7);
    if (decoded && decoded->retail) {
        uint8_t identity[128];
        for (int i = 0; i < 128; ++i) identity[i] = uint8_t(i);
        ne::cod::DObjAnimMat mats[128]{};
        uint32_t ignore[4] = {0, 0, 0, 0};
        ne::cod::XAnimAudit audit;
        ne::cod::XAnimCalcParts(*decoded->retail, identity, 0.0f,
                                1.0f, 1.0f, mats, ignore, &audit);
        CHECK(audit.Exact(*decoded->retail) && audit.badBone == 0);
        CHECK(mats[0].quat[3] == 1.0f);          // cat0 identity
        CHECK(mats[1].quat[3] > 0.999f);         // cat3 static zw
        CHECK(mats[1].trans[2] == 3.0f);         // cat7 static trans
    }
}



static void TestCommonMpAssetWalk() {
    using namespace ne::assets::ff;
    // common_mp.ff walked only 2: sound/fx/weapon/font/menu types
    // were unmodelled. Zone: sound, fx, impactfx, weapon (nested
    // gunXModel viewmodel_m4), font, menulist(menu+item), mapents,
    // comworld, gameworld_mp, then a top-level xmodel. All walk.
    std::vector<uint8_t> image(sizeof(XFileHeader) +
                               sizeof(XAssetListHeader) + 65536, 0);
    const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader));
    auto put32 = [&](uint32_t rel, uint32_t v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto putStr = [&](uint32_t rel, const char* s) {
        std::memcpy(image.data() + base + rel, s, std::strlen(s) + 1);
        return uint32_t(std::strlen(s) + 1);
    };
    auto putAbs32 = [&](size_t off, uint32_t v) {
        std::memcpy(image.data() + off, &v, 4);
    };
    const AssetType types[] = {AssetType::Sound, AssetType::Fx,
        AssetType::ImpactFx, AssetType::Weapon, AssetType::Font,
        AssetType::MenuList, AssetType::MapEnts, AssetType::ComWorld,
        AssetType::GameWorldMp, AssetType::XModel};
    const uint32_t count = 10;
    putAbs32(0, uint32_t(image.size())); putAbs32(8, 65536);
    size_t listOff = sizeof(XFileHeader);
    putAbs32(listOff + 8, count); putAbs32(listOff + 12, kPtrFollow);
    for (uint32_t i = 0; i < count; ++i) {
        put32(8 * i, uint32_t(types[i]));
        put32(8 * i + 4, kPtrFollow);
    }
    uint32_t cur = 8 * count;
    auto xmodel = [&](const char* name) {
        uint32_t m = cur; cur += 220;
        put32(m, kPtrFollow);
        image[base + m + 4] = 1; image[base + m + 5] = 1;
        cur += putStr(cur, name);
    };
    // sound: list + 1 alias + streamed soundfile + speakerMap
    { uint32_t s = cur; cur += 12;
      put32(s, kPtrFollow); put32(s + 4, kPtrFollow); put32(s + 8, 1);
      cur += putStr(cur, "weap_m4_fire");
      uint32_t a = cur; cur += 92;
      put32(a, kPtrFollow); put32(a + 16, kPtrFollow);
      put32(a + 88, kPtrFollow);
      cur += putStr(cur, "weap_m4_fire");
      uint32_t sf = cur; cur += 12; image[base + sf] = 2;
      put32(sf + 4, kPtrFollow); put32(sf + 8, kPtrFollow);
      cur += putStr(cur, "weapons/m4"); cur += putStr(cur, "fire.wav");
      uint32_t sm = cur; cur += 408; put32(sm + 4, kPtrFollow);
      cur += putStr(cur, "default"); }
    // fx: 1 elem, material visual inline slot, effect name string
    { uint32_t f = cur; cur += 32;
      put32(f, kPtrFollow); put32(f + 16, 1); put32(f + 28, kPtrFollow);
      cur += putStr(cur, "fx_muzzle");
      uint32_t e = cur; cur += 252;
      image[base + e + 176] = 0; image[base + e + 177] = 1;
      put32(e + 216, kPtrFollow);
      cur += putStr(cur, "fx_impact"); }
    // impactfx: table 12x132 all null fx slots
    { uint32_t f = cur; cur += 8;
      put32(f, kPtrFollow); put32(f + 4, kPtrFollow);
      cur += putStr(cur, "impact_default"); cur += 12 * 132; }
    // weapon: name, gunXModel[0] nested viewmodel, bounce array
    { uint32_t wp = cur; cur += 2168;
      put32(wp, kPtrFollow); put32(wp + 12, kPtrFollow);
      put32(wp + 520, kPtrFollow);
      cur += putStr(cur, "m4_mp");
      xmodel("viewmodel_m4");
      cur += 116; } // bounceSound[29] nulls
    // font: name + glyphs
    { uint32_t f = cur; cur += 24;
      put32(f, kPtrFollow); put32(f + 8, 2); put32(f + 20, kPtrFollow);
      cur += putStr(cur, "fonts/big"); cur += 48; }
    // menulist -> menu -> 1 item with statement
    { uint32_t ml = cur; cur += 12;
      put32(ml, kPtrFollow); put32(ml + 4, 1); put32(ml + 8, kPtrFollow);
      cur += putStr(cur, "ui_mp/menus.txt");
      uint32_t ptrs = cur; cur += 4; put32(ptrs, kPtrFollow);
      uint32_t menu = cur; cur += 284;
      put32(menu, kPtrFollow);        // window.name
      put32(menu + 164, 1);           // itemCount
      put32(menu + 280, kPtrFollow);  // items
      cur += putStr(cur, "main");
      uint32_t iptr = cur; cur += 4; put32(iptr, kPtrFollow);
      uint32_t item = cur; cur += 372;
      put32(item, kPtrFollow); put32(item + 224, kPtrFollow);
      cur += putStr(cur, "play_btn"); cur += putStr(cur, "PLAY"); }
    // mapents
    { uint32_t m = cur; cur += 12;
      put32(m, kPtrFollow); put32(m + 4, kPtrFollow); put32(m + 8, 5);
      cur += putStr(cur, "maps/mp/mp_test");
      std::memcpy(image.data() + base + cur, "{}\n\0\0", 5); cur += 5; }
    // comworld: 1 light with defName after array
    { uint32_t c = cur; cur += 16;
      put32(c, kPtrFollow); put32(c + 8, 1); put32(c + 12, kPtrFollow);
      cur += putStr(cur, "maps/mp/mp_test");
      uint32_t light = cur; cur += 68; put32(light + 64, kPtrFollow);
      cur += putStr(cur, "sun"); }
    // gameworld_mp
    { uint32_t g = cur; cur += 4; put32(g, kPtrFollow);
      cur += putStr(cur, "maps/mp/mp_test"); }
    xmodel("body_mp_usmc_assault");

    ne::platform::FileData file;
    file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8);
    file.bytes.insert(file.bytes.end(), {5, 0, 0, 0});
    file.bytes.insert(file.bytes.end(), image.begin(), image.end());
    InflateFn identity = [](const uint8_t* d, size_t n, size_t,
                            std::vector<uint8_t>& out, std::string&) {
        out.assign(d, d + n); return true;
    };
    Zone zone; std::string error;
    CHECK(zone.Open(file, identity, error));
    if (!zone.EnumerationComplete())
        std::printf("walk stop: %s\n", zone.WalkStopReason().c_str());
    CHECK(zone.WalkedAssets() == count);
    CHECK(zone.EnumerationComplete());
    CHECK(zone.Find("viewmodel_m4", AssetType::XModel) != nullptr);
    CHECK(zone.Find("m4_mp", AssetType::Weapon) != nullptr);
    CHECK(zone.Find("body_mp_usmc_assault", AssetType::XModel) != nullptr);
}


static void TestScanRejectsAnimNameFalseXModel() {
    using namespace ne::assets;
    using namespace ne::assets::ff;
    // Regression (Charles common_mp.ff, walked 2): scan invented
    // xmodels from WeaponDef.szXAnims strings (viewmodel_m4_mp_brock
    // is an xanim name) and shadowed real headers with false
    // candidates earlier in the stream. Scan now requires full
    // header plausibility + dry-run stream skip.
    std::vector<uint8_t> image(sizeof(XFileHeader) +
                               sizeof(XAssetListHeader) + 16384, 0);
    const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader));
    auto put32 = [&](uint32_t rel, uint32_t v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto put16 = [&](uint32_t rel, uint16_t v) {
        std::memcpy(image.data() + base + rel, &v, 2);
    };
    auto putF = [&](uint32_t rel, float v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto putStr = [&](uint32_t rel, const char* s) {
        std::memcpy(image.data() + base + rel, s, std::strlen(s) + 1);
        return uint32_t(std::strlen(s) + 1);
    };
    auto putAbs32 = [&](size_t off, uint32_t v) {
        std::memcpy(image.data() + off, &v, 4);
    };
    putAbs32(0, uint32_t(image.size()));
    size_t listOff = sizeof(XFileHeader);
    putAbs32(listOff + 8, 1); putAbs32(listOff + 12, kPtrFollow);
    put32(0, uint32_t(AssetType::XModel)); put32(4, kPtrFollow);
    uint32_t cur = 8;
    // Walk-stopper: implausible bone count.
    put32(cur, kPtrFollow); image[base + cur + 4] = 200; cur += 220;
    cur += putStr(cur, "walk_stopper");
    // False candidates passing the old weak check (name at +220,
    // sane counts/radius) but with garbage pointer fields.
    auto falseHeader = [&](const char* name) {
        uint32_t f = cur; cur += 220;
        put32(f, kPtrFollow);
        image[base + f + 4] = 2; image[base + f + 5] = 1;
        image[base + f + 6] = 1;
        put32(f + 32, 0xDEADBEEFu); // surfs: not follow/alias/null
        putF(f + 168, 10.0f);
        put16(f + 196, 1);
        cur += putStr(cur, name);
    };
    falseHeader("viewmodel_m4_mp_brock"); // anim name, not an xmodel
    falseHeader("viewmodel_m4_mp");       // shadow candidate
    // Real viewmodel_m4_mp: 1 bone, 1 surf, 3 verts, 1 tri,
    // materialHandles alias (unrecorded slot -> fallback material).
    uint32_t model = cur; cur += 220;
    put32(model, kPtrFollow);
    image[base + model + 4] = 1; image[base + model + 5] = 1;
    image[base + model + 6] = 1;
    for (uint32_t off : {8u, 24u, 28u, 32u, 36u, 164u})
        put32(model + off, kPtrFollow);
    put16(model + 40 + 4, 1); // lod0 numsurfs
    putF(model + 168, 10.0f);
    putF(model + 172, -5); putF(model + 176, -5); putF(model + 180, 0);
    putF(model + 184, 5); putF(model + 188, 5); putF(model + 192, 10);
    put16(model + 196, 1); put32(model + 204, 4096);
    cur += putStr(cur, "viewmodel_m4_mp");
    put16(cur, 0); cur += 2;              // boneNames
    cur += 1;                             // partClassification
    putF(cur + 12, 1.0f); cur += 32;      // baseMat quat w
    uint32_t surf = cur; cur += 56;
    put16(surf + 2, 3); put16(surf + 4, 1);
    put32(surf + 12, kPtrFollow);         // triIndices
    put32(surf + 28, kPtrFollow);         // verts0
    put32(surf + 32, 1);                  // vertListCount
    put32(surf + 36, kPtrFollow);         // vertList
    const float verts[3][3] = {{0,0,0},{4,0,0},{0,4,8}};
    for (auto& v : verts) {
        putF(cur, v[0]); putF(cur + 4, v[1]); putF(cur + 8, v[2]);
        cur += 32;
    }
    put16(cur + 2, 3); cur += 12;         // vertList: bone0, 3 verts
    put16(cur, 0); put16(cur + 2, 1); put16(cur + 4, 2); cur += 6;
    put32(cur, 0x40001001u); cur += 4;    // materialHandles alias
    cur += 40;                            // boneInfo

    ne::platform::FileData file;
    file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8);
    file.bytes.insert(file.bytes.end(), {5, 0, 0, 0});
    file.bytes.insert(file.bytes.end(), image.begin(), image.end());
    InflateFn identity = [](const uint8_t* d, size_t n, size_t,
                            std::vector<uint8_t>& out, std::string&) {
        out.assign(d, d + n); return true;
    };
    Zone zone; std::string error;
    CHECK(zone.Open(file, identity, error));
    CHECK(!zone.EnumerationComplete()); // scan recovery path
    CHECK(zone.Find("viewmodel_m4_mp_brock", AssetType::XModel) == nullptr);
    const ZoneAsset* found = zone.Find("viewmodel_m4_mp", AssetType::XModel);
    CHECK(found != nullptr);
    CHECK(found && found->headerOffset == base + model);
    auto decoded = DecodeXModelByName(zone, "viewmodel_m4_mp", error);
    if (!decoded) std::printf("m4 decode: %s\n", error.c_str());
    CHECK(decoded && decoded->vertices.size() == 3);
    CHECK(decoded && decoded->indices.size() == 3);
}

static void TestXModelWalkAndSaneBounds() {
    using namespace ne::assets;
    using namespace ne::assets::ff;
    // Regression (Charles lobby_assets.ff): walk stopped at first
    // xmodel, material names empty, bounds +-10000. Causes were
    // PhysPreset sndAliasPrefix@28 (not 40), collision-tree offsets
    // nodeCount@24/nodes@28/leafCount@32/leafs@36, RawFile/StringTable/
    // LightDef field offsets, and bounds over outlier verts.
    std::vector<uint8_t> image(sizeof(XFileHeader) +
                               sizeof(XAssetListHeader) + 8192, 0);
    const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader));
    auto put32 = [&](uint32_t rel, uint32_t v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto put16 = [&](uint32_t rel, uint16_t v) {
        std::memcpy(image.data() + base + rel, &v, 2);
    };
    auto put8 = [&](uint32_t rel, uint8_t v) { image[base + rel] = v; };
    auto putF = [&](uint32_t rel, float v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto putStr = [&](uint32_t rel, const char* s) {
        std::memcpy(image.data() + base + rel, s, std::strlen(s) + 1);
        return uint32_t(std::strlen(s) + 1);
    };
    auto putAbs32 = [&](size_t off, uint32_t v) {
        std::memcpy(image.data() + off, &v, 4);
    };
    putAbs32(0, uint32_t(image.size()));
    size_t listOff = sizeof(XFileHeader);
    putAbs32(listOff, 1); putAbs32(listOff + 4, kPtrFollow);
    putAbs32(listOff + 8, 5); putAbs32(listOff + 12, kPtrFollow);
    uint32_t cur = 0;
    put32(cur, kPtrFollow); cur += 4;             // script string ptrs
    cur += putStr(cur, "tag_origin");
    const AssetType types[5] = {AssetType::PhysPreset, AssetType::XModel,
        AssetType::RawFile, AssetType::StringTable, AssetType::LightDef};
    for (auto ty : types) {
        put32(cur, uint32_t(ty)); put32(cur + 4, kPtrFollow); cur += 8;
    }
    // PhysPreset: name@0, sndAliasPrefix@28, both inline.
    uint32_t phys = cur; cur += 44;
    put32(phys, kPtrFollow); put32(phys + 28, kPtrFollow);
    cur += putStr(cur, "phys_test");
    cur += putStr(cur, "test_prefix");
    // XModel: 1 bone, 1 surf, 4 verts (1 outlier), nested material.
    uint32_t model = cur; cur += 220;
    put32(model, kPtrFollow);
    put8(model + 4, 1); put8(model + 5, 1); put8(model + 6, 1);
    put32(model + 8, kPtrFollow);                 // boneNames
    put32(model + 24, kPtrFollow);                // partClassification
    put32(model + 28, kPtrFollow);                // baseMat
    put32(model + 32, kPtrFollow);                // surfs
    put32(model + 36, kPtrFollow);                // materialHandles
    put32(model + 164, kPtrFollow);               // boneInfo
    putF(model + 168, 40.0f);                     // radius
    put16(model + 40 + 4, 1);                     // lod0 numsurfs
    put16(model + 196, 1);                        // numLods
    cur += putStr(cur, "body_test");
    put16(cur, 0); cur += 2;                      // bone name id
    cur += 1;                                     // partClassification[1]
    cur += 32;                                    // baseMat[1]
    uint32_t surf = cur; cur += 56;
    put16(surf + 2, 4); put16(surf + 4, 2);       // verts/tris
    put32(surf + 12, kPtrFollow);                 // triIndices
    put32(surf + 28, kPtrFollow);                 // verts0
    put32(surf + 32, 1);                          // vertListCount
    put32(surf + 36, kPtrFollow);                 // vertList
    const float verts[4][3] = {{0,0,0},{10,0,0},{0,10,70},{9999,0,0}};
    for (auto& v : verts) {
        putF(cur, v[0]); putF(cur + 4, v[1]); putF(cur + 8, v[2]);
        cur += 32;
    }
    uint32_t vlist = cur; cur += 12;
    put16(vlist + 2, 4); put16(vlist + 6, 2);
    put32(vlist + 8, kPtrFollow);                 // collisionTree
    uint32_t tree = cur; cur += 40;
    put32(tree + 24, 1); put32(tree + 28, kPtrFollow);
    put32(tree + 32, 1); put32(tree + 36, kPtrFollow);
    cur += 16; cur += 2;                          // node + leaf
    const uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
    for (uint16_t i : idx) { put16(cur, i); cur += 2; }
    put32(cur, kPtrFollow); cur += 4;             // material handle
    uint32_t mat = cur; cur += 80;
    put32(mat, kPtrFollow);
    cur += putStr(cur, "mtl_body_test");
    cur += 40;                                    // boneInfo
    // RawFile: name@0 len@4 buffer@8.
    uint32_t raw = cur; cur += 12;
    put32(raw, kPtrFollow); put32(raw + 4, 3); put32(raw + 8, kPtrFollow);
    cur += putStr(cur, "test.txt");
    cur += putStr(cur, "abc");
    // StringTable: name@0 cols@4 rows@8 values@12.
    uint32_t st = cur; cur += 16;
    put32(st, kPtrFollow); put32(st + 4, 2); put32(st + 8, 1);
    put32(st + 12, kPtrFollow);
    cur += putStr(cur, "test_table");
    put32(cur, kPtrFollow); put32(cur + 4, kPtrFollow); cur += 8;
    cur += putStr(cur, "a"); cur += putStr(cur, "b");
    // LightDef: name@0 attenuation.image@4, nested image.
    uint32_t light = cur; cur += 16;
    put32(light, kPtrFollow); put32(light + 4, kPtrFollow);
    cur += putStr(cur, "light_test");
    uint32_t img = cur; cur += 36;
    put32(img + 32, kPtrFollow);
    cur += putStr(cur, "light_img");

    ne::platform::FileData file;
    file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8);
    file.bytes.insert(file.bytes.end(), {5, 0, 0, 0});
    file.bytes.insert(file.bytes.end(), image.begin(), image.end());
    InflateFn identity = [](const uint8_t* d, size_t n, size_t,
                            std::vector<uint8_t>& out, std::string&) {
        out.assign(d, d + n); return true;
    };
    Zone zone; std::string error;
    CHECK(zone.Open(file, identity, error));
    CHECK(zone.WalkedAssets() == 5);
    CHECK(zone.EnumerationComplete());
    if (!zone.WalkStopReason().empty())
        std::printf("walk stop: %s\n", zone.WalkStopReason().c_str());
    // Nested material/image recorded for by-name decode.
    CHECK(zone.Find("mtl_body_test", AssetType::Material) != nullptr);
    CHECK(zone.Find("light_img", AssetType::Image) != nullptr);
    auto decoded = DecodeXModelByName(zone, "body_test", error);
    CHECK(decoded != nullptr);
    if (!decoded) std::printf("xmodel error: %s\n", error.c_str());
    CHECK(decoded && decoded->saneVertices == 3);
    CHECK(decoded && decoded->vertices.size() == 4);
    CHECK(decoded && decoded->maxs.x == 10.0f && decoded->maxs.z == 70.0f);
    CHECK(decoded && decoded->vertices[3].pos.x == 10.0f); // clamped
    CHECK(decoded && !decoded->lods.empty() &&
          decoded->lods[0].surfaces[0].materialName == "mtl_body_test");
    CHECK(decoded && !decoded->lods.empty() &&
          decoded->lods[0].surfaces[0].materialOffset != 0);
    auto material = DecodeMaterialByName(zone, "mtl_body_test", {},
                                         error, nullptr);
    CHECK(material != nullptr);
}

static void TestXModelBlendBoneOffset() {
    using namespace ne::assets;
    using namespace ne::assets::ff;
    // Regression (Charles lobby screenshot): head exploded into spikes.
    // vertsBlend entries are boneOffset = boneIndex << 6, base bone
    // first then (blendBone, weight) pairs (KisakCOD
    // xmodel_load_obj.cpp). Decoder read pairs first and raw bone
    // values, clamping to bone 255.
    std::vector<uint8_t> image(sizeof(XFileHeader) +
                               sizeof(XAssetListHeader) + 8192, 0);
    const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader));
    auto put32 = [&](uint32_t rel, uint32_t v) {
        std::memcpy(image.data() + base + rel, &v, 4); };
    auto put16 = [&](uint32_t rel, uint16_t v) {
        std::memcpy(image.data() + base + rel, &v, 2); };
    auto putF = [&](uint32_t rel, float v) {
        std::memcpy(image.data() + base + rel, &v, 4); };
    auto putStr = [&](uint32_t rel, const char* s) {
        std::memcpy(image.data() + base + rel, s, std::strlen(s) + 1);
        return uint32_t(std::strlen(s) + 1); };
    auto putAbs32 = [&](size_t off, uint32_t v) {
        std::memcpy(image.data() + off, &v, 4); };
    putAbs32(0, uint32_t(image.size()));
    size_t listOff = sizeof(XFileHeader);
    putAbs32(listOff, 1); putAbs32(listOff + 4, kPtrFollow);
    putAbs32(listOff + 8, 1); putAbs32(listOff + 12, kPtrFollow);
    uint32_t cur = 0;
    put32(cur, kPtrFollow); cur += 4;
    cur += putStr(cur, "tag_origin");
    put32(cur, uint32_t(AssetType::XModel));
    put32(cur + 4, kPtrFollow); cur += 8;
    uint32_t model = cur; cur += 220;
    put32(model, kPtrFollow);
    image[base + model + 4] = 3; // numBones
    image[base + model + 5] = 3; // numRootBones
    image[base + model + 6] = 1; // numSurfs
    put32(model + 8, kPtrFollow);
    put32(model + 24, kPtrFollow);
    put32(model + 28, kPtrFollow);
    put32(model + 32, kPtrFollow);
    put32(model + 36, kPtrFollow);
    put32(model + 164, kPtrFollow);
    putF(model + 168, 40.0f);
    put16(model + 44, 1); put16(model + 196, 1);
    cur += putStr(cur, "body_blend");
    for (int i = 0; i < 3; ++i) { put16(cur, 0); cur += 2; }
    cur += 3;      // partClassification
    cur += 96;     // baseMat[3]
    uint32_t surf = cur; cur += 56;
    put16(surf + 2, 2); put16(surf + 4, 1);
    put16(surf + 18, 2); // blendCounts[1] = 2 verts, 2 weights each
    put32(surf + 12, kPtrFollow);
    put32(surf + 24, kPtrFollow); // vertsBlend
    put32(surf + 28, kPtrFollow); // verts0
    // vertsBlend: [base, blend, weight] per vert, boneOffset<<6.
    const uint16_t blend[6] = {2 << 6, 1 << 6, 16384,
                               1 << 6, 2 << 6, 32768};
    for (uint16_t s : blend) { put16(cur, s); cur += 2; }
    // PackedTexCoords retail pack (com_pack.cpp): u=0.5, v=0.25.
    auto packHalf = [](float coord) {
        uint32_t bits; std::memcpy(&bits, &coord, 4);
        int low14 = int((2 * bits) ^ 0x80000000u) >> 14;
        low14 = std::clamp(low14, -16384, 0x3FFF);
        return uint16_t((low14 & 0x3FFF) | ((bits >> 16) & 0xC000));
    };
    for (int i = 0; i < 2; ++i) {
        putF(cur, float(i * 10)); putF(cur + 8, 60.0f);
        put32(cur + 20, uint32_t(packHalf(0.25f)) |
                        (uint32_t(packHalf(0.5f)) << 16));
        cur += 32;
    }
    const uint16_t idx[3] = {0, 1, 0};
    for (uint16_t i : idx) { put16(cur, i); cur += 2; }
    put32(cur, 0); cur += 4; // material handle null
    cur += 120;              // boneInfo[3]
    ne::platform::FileData file;
    file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8);
    file.bytes.insert(file.bytes.end(), {5, 0, 0, 0});
    file.bytes.insert(file.bytes.end(), image.begin(), image.end());
    InflateFn identity = [](const uint8_t* d, size_t n, size_t,
                            std::vector<uint8_t>& out, std::string&) {
        out.assign(d, d + n); return true; };
    Zone zone; std::string error;
    CHECK(zone.Open(file, identity, error));
    auto decoded = DecodeXModelByName(zone, "body_blend", error);
    CHECK(decoded != nullptr);
    if (!decoded) std::printf("blend xmodel error: %s\n", error.c_str());
    CHECK(decoded && decoded->vertices.size() == 2);
    if (decoded && decoded->vertices.size() == 2) {
        const auto& a = decoded->vertices[0];
        const auto& b = decoded->vertices[1];
        CHECK(a.boneIndex[0] == 2 && a.boneIndex[1] == 1);
        CHECK(std::fabs(a.boneWeight[1] - 0.25f) < 0.01f);
        CHECK(std::fabs(a.boneWeight[0] - 0.75f) < 0.01f);
        CHECK(b.boneIndex[0] == 1 && b.boneIndex[1] == 2);
        CHECK(std::fabs(b.boneWeight[1] - 0.5f) < 0.01f);
        // PackedTexCoords is CoD custom pack, not IEEE half
        // (flat orange forearms when read as half).
        CHECK(std::fabs(a.uv.x - 0.5f) < 0.001f);
        CHECK(std::fabs(a.uv.y - 0.25f) < 0.001f);
    }
}

static void TestBlockAliasResolution() {
    using namespace ne::assets;
    using namespace ne::assets::ff;
    // Regression (Charles lobby 2026-12-28): body surfaces carried
    // material handles 0x4000fc45 / 0x40017fd9 / 0x40017fe1 --
    // block aliases ((4<<28)|virtualSlotPos)+1 pointing at the
    // materialHandles slot the material was first loaded through.
    // They resolved to nothing, so 9/12 surfaces stayed grey.
    // Zone: top-level material, model A loads mtl_body follow in
    // its handle slot, model B aliases that slot + loads
    // mtl_second inserted (-2), model C aliases the inserted slot
    // and the top-level material's asset-array slot.
    // Virtual layout (walker simulation must reproduce it):
    //   assets array 32 (slots at +4/+12/+20/+28)
    //   "mtl_top" 32..40
    //   A: name 40..47 boneNames 48..50 part 50..51 baseMat
    //      52..84 surfs 84..140 vertList 140..152 handles 152..156
    //      "mtl_body" 156..165 boneInfo 168..208
    //   B: name 208..215 boneNames 216..218 part 218..219 baseMat
    //      220..252 surfs 252..364 vertLists 364..388 handles
    //      388..396 inserted slot 396..400 "mtl_second" 400..411
    //      boneInfo 412..452
    //   C: name 452..459 boneNames 460..462 part 462..463 baseMat
    //      464..496 surfs 496..608 vertLists 608..632 handles
    //      632..640 boneInfo 640..680
    std::vector<uint8_t> image(sizeof(XFileHeader) +
                               sizeof(XAssetListHeader) + 16384, 0);
    const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader));
    auto put32 = [&](uint32_t rel, uint32_t v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto put16 = [&](uint32_t rel, uint16_t v) {
        std::memcpy(image.data() + base + rel, &v, 2);
    };
    auto put8 = [&](uint32_t rel, uint8_t v) { image[base + rel] = v; };
    auto putF = [&](uint32_t rel, float v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto putStr = [&](uint32_t rel, const char* s) {
        std::memcpy(image.data() + base + rel, s, std::strlen(s) + 1);
        return uint32_t(std::strlen(s) + 1);
    };
    auto putAbs32 = [&](size_t off, uint32_t v) {
        std::memcpy(image.data() + off, &v, 4);
    };
    putAbs32(0, uint32_t(image.size()));
    putAbs32(8 + 4 * 4, 680); // blockSize[virtual]
    size_t listOff = sizeof(XFileHeader);
    putAbs32(listOff + 8, 4); putAbs32(listOff + 12, kPtrFollow);
    uint32_t cur = 0;
    const AssetType types[4] = {AssetType::Material, AssetType::XModel,
                                AssetType::XModel, AssetType::XModel};
    for (auto ty : types) {
        put32(cur, uint32_t(ty)); put32(cur + 4, kPtrFollow); cur += 8;
    }
    // Top-level material mtl_top (no techset/textures).
    uint32_t topMat = cur; cur += 80;
    put32(topMat, kPtrFollow);
    cur += putStr(cur, "mtl_top");
    auto buildModel = [&](const char* name, int numSurfs,
                          const std::vector<uint32_t>& handles,
                          const std::vector<const char*>& inlineMats) {
        uint32_t model = cur; cur += 220;
        put32(model, kPtrFollow);
        put8(model + 4, 1); put8(model + 5, 1);
        put8(model + 6, uint8_t(numSurfs));
        put32(model + 8, kPtrFollow);
        put32(model + 24, kPtrFollow);
        put32(model + 28, kPtrFollow);
        put32(model + 32, kPtrFollow);
        put32(model + 36, kPtrFollow);
        put32(model + 164, kPtrFollow);
        putF(model + 168, 40.0f);
        put16(model + 44, uint16_t(numSurfs));
        put16(model + 196, 1);
        cur += putStr(cur, name);
        put16(cur, 0); cur += 2;      // boneNames
        cur += 1;                     // partClassification
        cur += 32;                    // baseMat
        uint32_t surfs = cur; cur += 56 * numSurfs;
        for (int s = 0; s < numSurfs; ++s) {
            uint32_t sb = surfs + 56 * s;
            put16(sb + 2, 4); put16(sb + 4, 2);
            put32(sb + 12, kPtrFollow);
            put32(sb + 28, kPtrFollow);
            put32(sb + 32, 1);
            put32(sb + 36, kPtrFollow);
        }
        for (int s = 0; s < numSurfs; ++s) {
            const float verts[4][3] = {{0,0,0},{10,0,0},{0,10,70},
                                       {10,10,70}};
            for (auto& v : verts) {
                putF(cur, v[0]); putF(cur + 4, v[1]);
                putF(cur + 8, v[2]); cur += 32;
            }
            uint32_t vlist = cur; cur += 12;
            put16(vlist + 2, 4); put16(vlist + 6, 2);
            const uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
            for (uint16_t i : idx) { put16(cur, i); cur += 2; }
        }
        for (uint32_t h : handles) { put32(cur, h); cur += 4; }
        for (const char* m : inlineMats) {
            if (!m) continue;
            uint32_t mat = cur; cur += 80;
            put32(mat, kPtrFollow);
            cur += putStr(cur, m);
        }
        cur += 40;                    // boneInfo
    };
    buildModel("body_a", 1, {kPtrFollow}, {"mtl_body"});
    buildModel("body_b", 2,
               {BlockAliasFixup(4, 152), kPtrTemp},
               {nullptr, "mtl_second"});
    buildModel("body_c", 2,
               {BlockAliasFixup(4, 396), BlockAliasFixup(4, 4)},
               {nullptr, nullptr});

    ne::platform::FileData file;
    file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8);
    file.bytes.insert(file.bytes.end(), {5, 0, 0, 0});
    file.bytes.insert(file.bytes.end(), image.begin(), image.end());
    InflateFn identity = [](const uint8_t* d, size_t n, size_t,
                            std::vector<uint8_t>& out, std::string&) {
        out.assign(d, d + n); return true;
    };
    Zone zone; std::string error;
    CHECK(zone.Open(file, identity, error));
    CHECK(zone.WalkedAssets() == 4);
    CHECK(zone.EnumerationComplete());
    if (!zone.WalkStopReason().empty())
        std::printf("alias walk stop: %s\n",
                    zone.WalkStopReason().c_str());
    // Block accounting exact: virtual ends at blockSize[4].
    CHECK(zone.BlockPosition(4) == 680);
    CHECK(zone.AliasSlotCount() == 6);
    const ZoneAsset* rec =
        zone.ResolveAlias(BlockAliasFixup(4, 152), AssetType::Material);
    CHECK(rec && rec->name == "mtl_body" && rec->headerOffset != 0);
    rec = zone.ResolveAlias(BlockAliasFixup(4, 396), AssetType::Material);
    CHECK(rec && rec->name == "mtl_second");
    rec = zone.ResolveAlias(BlockAliasFixup(4, 4), AssetType::Material);
    CHECK(rec && rec->name == "mtl_top");
    // Wrong type / unknown slot / temp block do not resolve.
    CHECK(zone.ResolveAlias(BlockAliasFixup(4, 152),
                            AssetType::XModel) == nullptr);
    CHECK(zone.ResolveAlias(BlockAliasFixup(4, 200),
                            AssetType::Material) == nullptr);
    CHECK(zone.ResolveAlias(BlockAliasFixup(0, 152),
                            AssetType::Material) == nullptr);
    // Charles's handle shape: 0x4000fc45 = virtual slot 0xfc44.
    uint32_t blk = 0, pos = 0;
    CHECK(DecodeBlockAlias(0x4000fc45u, blk, pos) && blk == 4 &&
          pos == 0xfc44u);
    CHECK(DecodeBlockAlias(0x40017fd9u, blk, pos) && blk == 4 &&
          pos == 0x17fd8u);
    // Surfaces decode with the aliased materials assigned.
    auto b = DecodeXModelByName(zone, "body_b", error);
    CHECK(b && !b->lods.empty() && b->lods[0].surfaces.size() == 2);
    CHECK(b && b->lods[0].surfaces[0].materialName == "mtl_body");
    CHECK(b && b->lods[0].surfaces[0].materialOffset != 0);
    CHECK(b && b->lods[0].surfaces[1].materialName == "mtl_second");
    auto c = DecodeXModelByName(zone, "body_c", error);
    CHECK(c && !c->lods.empty() && c->lods[0].surfaces.size() == 2);
    CHECK(c && c->lods[0].surfaces[0].materialName == "mtl_second");
    CHECK(c && c->lods[0].surfaces[1].materialName == "mtl_top");
    CHECK(c && c->lods[0].surfaces[1].materialOffset != 0);
    if (c && !c->lods.empty()) {
        auto mat = DecodeMaterialAt(
            zone, c->lods[0].surfaces[0].materialOffset, {}, error,
            nullptr);
        CHECK(mat != nullptr);
    }
}

static void TestInsertedNonAssetSlots() {
    using namespace ne::assets;
    using namespace ne::assets::ff;
    // Regression (Charles lobby 2026-12-28): simulated virtual
    // block ended 544 short (2244949/2245493) and alias handles
    // 0x40017fd9/0x40017fe1 (surfaces 6/8/9) never resolved.
    // Root cause: inserted (-2) pointers allocate a 4-byte alias
    // slot in virtual (DB_InsertPointer) even for the two
    // non-asset pointers -- GfxImage texture.loadDef
    // (unlinker load_r_image.cpp:21-25) and MssSound data
    // (load_snd_driver.cpp:44-48). The walker skipped both slots,
    // drifting virtual 4 bytes per embedded image (544 = 136
    // slots) and shifting every later recorded handle slot.
    // Zone: material+image (loadDef -2), loaded sound (data -2),
    // model A loads mtl_a follow, model B aliases A's handle slot.
    // Virtual layout (inserted slots marked *):
    //   assets 32; "mtl_img" 32..40; textureTable 40..52 (image
    //   slot 48); "img_a" 52..58; *loadDef slot 60..64;
    //   "snd_a" 64..70; *data slot 72..76;
    //   A: name 76..83 boneNames 84..86 part 86..87 baseMat
    //      88..120 surfs 120..176 vertList 176..188 handles
    //      188..192 "mtl_a" 192..198 boneInfo 200..240
    //   B: name 240..247 boneNames 248..250 part 250..251 baseMat
    //      252..284 surfs 284..340 vertList 340..352 handles
    //      352..356 boneInfo 356..396
    // Without the inserted slots A's handle lands at 176 and B's
    // alias to 188 misses, exactly Charles's failure shape.
    std::vector<uint8_t> image(sizeof(XFileHeader) +
                               sizeof(XAssetListHeader) + 16384, 0);
    const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader));
    auto put32 = [&](uint32_t rel, uint32_t v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto put16 = [&](uint32_t rel, uint16_t v) {
        std::memcpy(image.data() + base + rel, &v, 2);
    };
    auto put8 = [&](uint32_t rel, uint8_t v) { image[base + rel] = v; };
    auto putF = [&](uint32_t rel, float v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto putStr = [&](uint32_t rel, const char* s) {
        std::memcpy(image.data() + base + rel, s, std::strlen(s) + 1);
        return uint32_t(std::strlen(s) + 1);
    };
    auto putAbs32 = [&](size_t off, uint32_t v) {
        std::memcpy(image.data() + off, &v, 4);
    };
    putAbs32(0, uint32_t(image.size()));
    putAbs32(8 + 4 * 4, 396); // blockSize[virtual]
    size_t listOff = sizeof(XFileHeader);
    putAbs32(listOff + 8, 4); putAbs32(listOff + 12, kPtrFollow);
    uint32_t cur = 0;
    const AssetType types[4] = {AssetType::Material,
                                AssetType::LoadedSound,
                                AssetType::XModel, AssetType::XModel};
    for (auto ty : types) {
        put32(cur, uint32_t(ty)); put32(cur + 4, kPtrFollow); cur += 8;
    }
    // Material mtl_img, one texture slot, image with -2 loadDef.
    uint32_t mat = cur; cur += 80;
    put32(mat, kPtrFollow);
    put8(mat + 58, 1);                    // textureCount
    put32(mat + 68, kPtrFollow);          // textureTable
    cur += putStr(cur, "mtl_img");
    uint32_t table = cur; cur += 12;
    put8(table + 7, 2);                   // semantic colorMap
    put32(table + 8, kPtrFollow);         // image
    uint32_t img = cur; cur += 36;
    put32(img + 4, kPtrTemp);             // texture.loadDef inserted
    put32(img + 32, kPtrFollow);          // name
    cur += putStr(cur, "img_a");
    cur += 16;                            // loadDef, resourceSize 0
    // LoadedSound snd_a, data inserted (-2).
    uint32_t snd = cur; cur += 44;
    put32(snd, kPtrFollow);
    put32(snd + 12, 4);                   // data_len
    put32(snd + 40, kPtrTemp);            // data inserted
    cur += putStr(cur, "snd_a");
    cur += 4;                             // sound data (temp)
    auto buildModel = [&](const char* name, uint32_t handle,
                          const char* inlineMat) {
        uint32_t model = cur; cur += 220;
        put32(model, kPtrFollow);
        put8(model + 4, 1); put8(model + 5, 1); put8(model + 6, 1);
        put32(model + 8, kPtrFollow);
        put32(model + 24, kPtrFollow);
        put32(model + 28, kPtrFollow);
        put32(model + 32, kPtrFollow);
        put32(model + 36, kPtrFollow);
        put32(model + 164, kPtrFollow);
        putF(model + 168, 40.0f);
        put16(model + 44, 1);
        put16(model + 196, 1);
        cur += putStr(cur, name);
        put16(cur, 0); cur += 2;          // boneNames
        cur += 1;                         // partClassification
        cur += 32;                        // baseMat
        uint32_t surf = cur; cur += 56;
        put16(surf + 2, 4); put16(surf + 4, 2);
        put32(surf + 12, kPtrFollow);     // triIndices
        put32(surf + 28, kPtrFollow);     // verts0
        put32(surf + 32, 1);              // vertListCount
        put32(surf + 36, kPtrFollow);     // vertList
        const float verts[4][3] = {{0,0,0},{10,0,0},{0,10,70},
                                   {10,10,70}};
        for (auto& v : verts) {
            putF(cur, v[0]); putF(cur + 4, v[1]);
            putF(cur + 8, v[2]); cur += 32;
        }
        uint32_t vlist = cur; cur += 12;
        put16(vlist + 2, 4); put16(vlist + 6, 2);
        const uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
        for (uint16_t i : idx) { put16(cur, i); cur += 2; }
        put32(cur, handle); cur += 4;     // materialHandles[0]
        if (inlineMat) {
            uint32_t m = cur; cur += 80;
            put32(m, kPtrFollow);
            cur += putStr(cur, inlineMat);
        }
        cur += 40;                        // boneInfo
    };
    buildModel("body_a", kPtrFollow, "mtl_a");
    buildModel("body_b", BlockAliasFixup(4, 188), nullptr);

    ne::platform::FileData file;
    file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8);
    file.bytes.insert(file.bytes.end(), {5, 0, 0, 0});
    file.bytes.insert(file.bytes.end(), image.begin(), image.end());
    InflateFn identity = [](const uint8_t* d, size_t n, size_t,
                            std::vector<uint8_t>& out, std::string&) {
        out.assign(d, d + n); return true;
    };
    Zone zone; std::string error;
    CHECK(zone.Open(file, identity, error));
    CHECK(zone.WalkedAssets() == 4);
    CHECK(zone.EnumerationComplete());
    // Block accounting exact only if both inserted slots counted.
    CHECK(zone.BlockPosition(4) == 396);
    const ZoneAsset* rec =
        zone.ResolveAlias(BlockAliasFixup(4, 188), AssetType::Material);
    CHECK(rec && rec->name == "mtl_a" && rec->headerOffset != 0);
    rec = zone.ResolveAlias(BlockAliasFixup(4, 48), AssetType::Image);
    CHECK(rec && rec->name == "img_a");
    auto b = DecodeXModelByName(zone, "body_b", error);
    CHECK(b && !b->lods.empty() && b->lods[0].surfaces.size() == 1);
    CHECK(b && b->lods[0].surfaces[0].materialName == "mtl_a");
    CHECK(b && b->lods[0].surfaces[0].materialOffset != 0);
}

// Exact retail walker: 9-block ends, tempPeak, alias type-check,
// menu field order (common_mp callvote.menu stop).
static void TestExactWalkerBlocks() {
    using namespace ne::assets::ff;
    auto openZone = [](std::vector<uint8_t>& image, Zone& zone) {
        ne::platform::FileData file;
        file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8);
        file.bytes.insert(file.bytes.end(), {5, 0, 0, 0});
        file.bytes.insert(file.bytes.end(), image.begin(), image.end());
        InflateFn identity = [](const uint8_t* d, size_t n, size_t,
                                std::vector<uint8_t>& out, std::string&) {
            out.assign(d, d + n); return true;
        };
        std::string error;
        return zone.Open(file, identity, error);
    };
    // Zone A: script string + 1 material. Virtual: string ptrs 0..4,
    // "tag_origin" 4..15, assets 16..24 (slot 20), name 24..34.
    // TEMP: XAssetList 16, material struct 80 -> peak 96.
    {
        std::vector<uint8_t> image(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader) + 4096, 0);
        const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                       sizeof(XAssetListHeader));
        auto put32 = [&](uint32_t rel, uint32_t v) {
            std::memcpy(image.data() + base + rel, &v, 4);
        };
        auto putAbs32 = [&](size_t off, uint32_t v) {
            std::memcpy(image.data() + off, &v, 4);
        };
        putAbs32(0, uint32_t(image.size()));
        putAbs32(8 + 0 * 4, 96);  // temp = tempPeak
        putAbs32(8 + 4 * 4, 34);  // virtual
        size_t listOff = sizeof(XFileHeader);
        putAbs32(listOff + 0, 1); putAbs32(listOff + 4, kPtrFollow);
        putAbs32(listOff + 8, 1); putAbs32(listOff + 12, kPtrFollow);
        put32(0, kPtrFollow);
        std::memcpy(image.data() + base + 4, "tag_origin", 11);
        put32(15, uint32_t(AssetType::Material)); // stream rel
        put32(19, kPtrFollow);
        uint32_t mat = 24; // stream rel; struct bytes follow array
        // stream order: ptrs(4)+str(11)=15, assets 8 -> mat at 23?
        // XString align0: 4+11=15; assets array align3 -> virtual
        // pad to 16, stream has no pad. Recompute: mat stream rel 23.
        mat = 23;
        put32(mat, kPtrFollow);
        std::memcpy(image.data() + base + mat + 80, "mtl_exact", 10);
        Zone zone;
        CHECK(openZone(image, zone));
        CHECK(zone.WalkedAssets() == 1);
        CHECK(zone.TempPeak() == 96);
        CHECK(zone.BlockPosition(0) == 96);
        CHECK(zone.BlockPosition(4) == 34);
        CHECK(zone.ScriptStrings().size() == 1 &&
              zone.ScriptStrings()[0] == "tag_origin");
        AliasTarget t;
        CHECK(zone.ResolveAliasTarget(BlockAliasFixup(4, 20),
                                      "Material", t));
        CHECK(t.name == "mtl_exact" && t.topLevel && t.slotPos == 20);
        CHECK(!zone.ResolveAliasTarget(BlockAliasFixup(4, 20),
                                       "XModel", t));
        CHECK(zone.WalkDiagnostics().find("temp 96/96") !=
              std::string::npos);
        CHECK(zone.WalkDiagnostics().find("virtual 34/34") !=
              std::string::npos);
    }
    // Zone B: menu with onOpen string + visibleExp 1 entry.
    // Old field order read visibleExp count from onOpen pointer.
    {
        std::vector<uint8_t> image(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader) + 4096, 0);
        const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                       sizeof(XAssetListHeader));
        auto put32 = [&](uint32_t rel, uint32_t v) {
            std::memcpy(image.data() + base + rel, &v, 4);
        };
        auto putAbs32 = [&](size_t off, uint32_t v) {
            std::memcpy(image.data() + off, &v, 4);
        };
        auto putStr = [&](uint32_t rel, const char* s) {
            std::memcpy(image.data() + base + rel, s,
                        std::strlen(s) + 1);
            return uint32_t(std::strlen(s) + 1);
        };
        putAbs32(0, uint32_t(image.size()));
        size_t listOff = sizeof(XFileHeader);
        putAbs32(listOff + 8, 1); putAbs32(listOff + 12, kPtrFollow);
        put32(0, uint32_t(AssetType::Menu)); put32(4, kPtrFollow);
        uint32_t menu = 8; uint32_t cur = menu + 284;
        put32(menu + 0, kPtrFollow);      // window name
        put32(menu + 156, kPtrFollow);    // font
        put32(menu + 196, kPtrFollow);    // onOpen
        put32(menu + 212, 1);             // visibleExp numEntries
        put32(menu + 216, kPtrFollow);    // visibleExp entries
        cur += putStr(cur, "ui_mp/scriptmenus/callvote.menu");
        cur += putStr(cur, "fonts/consoleFont");
        cur += putStr(cur, "open callvote");
        put32(cur, kPtrFollow); cur += 4; // entry ptr
        uint32_t entry = cur; cur += 12;
        put32(entry, 0);                  // operator
        Zone zone;
        CHECK(openZone(image, zone));
        CHECK(zone.WalkedAssets() == 1);
        CHECK(zone.EnumerationComplete());
        if (!zone.WalkStopReason().empty())
            std::printf("menu walk stop: %s\n",
                        zone.WalkStopReason().c_str());
        CHECK(zone.Assets()[0].name ==
              "ui_mp/scriptmenus/callvote.menu");
    }
    // Zone C: alias slot type mismatch is a hard stop.
    // Material top-level (slot 12), model handle aliases it as
    // Material (ok) -- instead second asset is XAnim aliasing
    // material slot: ConvertAlias must fail the walk.
    {
        std::vector<uint8_t> image(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader) + 4096, 0);
        const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                       sizeof(XAssetListHeader));
        auto put32 = [&](uint32_t rel, uint32_t v) {
            std::memcpy(image.data() + base + rel, &v, 4);
        };
        auto putAbs32 = [&](size_t off, uint32_t v) {
            std::memcpy(image.data() + off, &v, 4);
        };
        putAbs32(0, uint32_t(image.size()));
        size_t listOff = sizeof(XFileHeader);
        putAbs32(listOff + 8, 2); putAbs32(listOff + 12, kPtrFollow);
        put32(0, uint32_t(AssetType::Material)); put32(4, kPtrFollow);
        put32(8, uint32_t(AssetType::XAnim));
        put32(12, BlockAliasFixup(4, 4)); // aliases material slot
        uint32_t mat = 16;
        put32(mat, kPtrFollow);
        std::memcpy(image.data() + base + mat + 80, "mtl_x", 6);
        Zone zone;
        CHECK(openZone(image, zone));
        CHECK(zone.WalkedAssets() == 1);
        CHECK(!zone.EnumerationComplete());
        CHECK(zone.WalkStopReason().find("type mismatch") !=
              std::string::npos);
    }
}

static void TestFollowSlotInVirtualArray() {
    using namespace ne::assets;
    using namespace ne::assets::ff;
    // A follow (-1) asset pointer whose field lives inside a
    // virtual allocation registers that field as the alias slot
    // (DB_RegisterAliasSlot on &*varMaterialHandle). Callers that
    // cannot pass slotPos (fx elemDefs visuals here; also impact
    // mark arrays, gfxworld materials) must still record it, or
    // later aliases to that slot never resolve.
    // Virtual: assets 16; "fx_a" 16..21; elemDefs 24..276
    // (visual material slot at 24+188=212); "mtl_fx" 276..283;
    // model name 283..290 boneNames 290..292 part 292..293
    // baseMat 296..328 surfs 328..384 vertList 384..396 handles
    // 396..400 boneInfo 400..440.
    std::vector<uint8_t> image(sizeof(XFileHeader) +
                               sizeof(XAssetListHeader) + 16384, 0);
    const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader));
    auto put32 = [&](uint32_t rel, uint32_t v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto put16 = [&](uint32_t rel, uint16_t v) {
        std::memcpy(image.data() + base + rel, &v, 2);
    };
    auto put8 = [&](uint32_t rel, uint8_t v) { image[base + rel] = v; };
    auto putF = [&](uint32_t rel, float v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto putStr = [&](uint32_t rel, const char* s) {
        std::memcpy(image.data() + base + rel, s, std::strlen(s) + 1);
        return uint32_t(std::strlen(s) + 1);
    };
    auto putAbs32 = [&](size_t off, uint32_t v) {
        std::memcpy(image.data() + off, &v, 4);
    };
    putAbs32(0, uint32_t(image.size()));
    putAbs32(8 + 4 * 4, 440); // blockSize[virtual]
    size_t listOff = sizeof(XFileHeader);
    putAbs32(listOff + 8, 2); putAbs32(listOff + 12, kPtrFollow);
    uint32_t cur = 0;
    const AssetType types[2] = {AssetType::Fx, AssetType::XModel};
    for (auto ty : types) {
        put32(cur, uint32_t(ty)); put32(cur + 4, kPtrFollow); cur += 8;
    }
    uint32_t fx = cur; cur += 32;
    put32(fx, kPtrFollow);                // name
    put32(fx + 16, 1);                    // elem count
    put32(fx + 28, kPtrFollow);           // elemDefs
    cur += putStr(cur, "fx_a");
    uint32_t elem = cur; cur += 252;
    put8(elem + 176, 0);                  // elemType: material visual
    put8(elem + 177, 1);                  // visualCount
    put32(elem + 188, kPtrFollow);        // visuals.material
    uint32_t mat = cur; cur += 80;
    put32(mat, kPtrFollow);
    cur += putStr(cur, "mtl_fx");
    uint32_t model = cur; cur += 220;
    put32(model, kPtrFollow);
    put8(model + 4, 1); put8(model + 5, 1); put8(model + 6, 1);
    put32(model + 8, kPtrFollow);
    put32(model + 24, kPtrFollow);
    put32(model + 28, kPtrFollow);
    put32(model + 32, kPtrFollow);
    put32(model + 36, kPtrFollow);
    put32(model + 164, kPtrFollow);
    putF(model + 168, 40.0f);
    put16(model + 44, 1);
    put16(model + 196, 1);
    cur += putStr(cur, "body_a");
    put16(cur, 0); cur += 2;
    cur += 1;
    cur += 32;
    uint32_t surf = cur; cur += 56;
    put16(surf + 2, 4); put16(surf + 4, 2);
    put32(surf + 12, kPtrFollow);
    put32(surf + 28, kPtrFollow);
    put32(surf + 32, 1);
    put32(surf + 36, kPtrFollow);
    const float verts[4][3] = {{0,0,0},{10,0,0},{0,10,70},{10,10,70}};
    for (auto& v : verts) {
        putF(cur, v[0]); putF(cur + 4, v[1]);
        putF(cur + 8, v[2]); cur += 32;
    }
    uint32_t vlist = cur; cur += 12;
    put16(vlist + 2, 4); put16(vlist + 6, 2);
    const uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
    for (uint16_t i : idx) { put16(cur, i); cur += 2; }
    put32(cur, BlockAliasFixup(4, 212)); cur += 4;
    cur += 40;                            // boneInfo

    ne::platform::FileData file;
    file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8);
    file.bytes.insert(file.bytes.end(), {5, 0, 0, 0});
    file.bytes.insert(file.bytes.end(), image.begin(), image.end());
    InflateFn identity = [](const uint8_t* d, size_t n, size_t,
                            std::vector<uint8_t>& out, std::string&) {
        out.assign(d, d + n); return true;
    };
    Zone zone; std::string error;
    CHECK(zone.Open(file, identity, error));
    CHECK(zone.WalkedAssets() == 2);
    CHECK(zone.BlockPosition(4) == 440);
    const ZoneAsset* rec =
        zone.ResolveAlias(BlockAliasFixup(4, 212), AssetType::Material);
    CHECK(rec && rec->name == "mtl_fx" && rec->headerOffset != 0);
    auto b = DecodeXModelByName(zone, "body_a", error);
    CHECK(b && !b->lods.empty() && b->lods[0].surfaces.size() == 1);
    CHECK(b && b->lods[0].surfaces[0].materialName == "mtl_fx");
}

static void TestMapZoneAssetWalk() {
    using namespace ne::assets::ff;
    // Synthetic map zone (unlinker_pc load_cm_local/load_r_bsp/
    // load_g_bsp): ClipMap + GfxWorld + GameWorldSp + RawFile
    // sentinel. Runtime-block pointers are follow on purpose: they
    // must consume no stream bytes or the sentinel desyncs.
    std::vector<uint8_t> image(sizeof(XFileHeader) +
                               sizeof(XAssetListHeader) + 16384, 0);
    const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader));
    auto put32 = [&](uint32_t rel, uint32_t v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto put16 = [&](uint32_t rel, uint16_t v) {
        std::memcpy(image.data() + base + rel, &v, 2);
    };
    auto putStr = [&](uint32_t rel, const char* s) {
        std::memcpy(image.data() + base + rel, s, std::strlen(s) + 1);
        return uint32_t(std::strlen(s) + 1);
    };
    auto putAbs32 = [&](size_t off, uint32_t v) {
        std::memcpy(image.data() + off, &v, 4);
    };
    putAbs32(0, uint32_t(image.size()));
    size_t listOff = sizeof(XFileHeader);
    putAbs32(listOff + 8, 4); putAbs32(listOff + 12, kPtrFollow);
    uint32_t cur = 0;
    const AssetType types[4] = {AssetType::ClipMapPvs,
        AssetType::GfxWorld, AssetType::GameWorldSp, AssetType::RawFile};
    for (auto ty : types) {
        put32(cur, uint32_t(ty)); put32(cur + 4, kPtrFollow); cur += 8;
    }
    auto nestedXModel = [&](const char* name) {
        uint32_t m = cur; cur += 220;
        put32(m, kPtrFollow);
        image[base + m + 4] = 1; image[base + m + 5] = 1;
        cur += putStr(cur, name);
    };
    auto nestedImage = [&](const char* name) {
        uint32_t im = cur; cur += 36;
        put32(im + 32, kPtrFollow);
        cur += putStr(cur, name);
    };
    // ---- ClipMap 284 ----
    uint32_t cm = cur; cur += 284;
    put32(cm, kPtrFollow);                        // name
    put32(cm + 8, 1); put32(cm + 12, kPtrFollow); // planes
    put32(cm + 16, 1); put32(cm + 20, kPtrFollow);// staticModels
    put32(cm + 24, 1); put32(cm + 28, kPtrFollow);// materials
    put32(cm + 32, 1); put32(cm + 36, kPtrFollow);// brushsides
    put32(cm + 40, 3); put32(cm + 44, kPtrFollow);// brushEdges
    put32(cm + 48, 1); put32(cm + 52, kPtrFollow);// nodes
    put32(cm + 56, 1); put32(cm + 60, kPtrFollow);// leafs
    put32(cm + 64, 1); put32(cm + 68, kPtrFollow);// leafbrushNodes
    put32(cm + 72, 2); put32(cm + 76, kPtrFollow);// leafbrushes
    put32(cm + 80, 1); put32(cm + 84, kPtrFollow);// leafsurfaces
    put32(cm + 88, 1); put32(cm + 92, kPtrFollow);// verts
    put32(cm + 96, 1); put32(cm + 100, kPtrFollow);// triIndices
    put32(cm + 104, kPtrFollow);                  // triEdgeIsWalkable
    put32(cm + 108, 1); put32(cm + 112, kPtrFollow);// borders
    put32(cm + 116, 1); put32(cm + 120, kPtrFollow);// partitions
    put32(cm + 124, 1); put32(cm + 128, kPtrFollow);// aabbTrees
    put32(cm + 132, 1); put32(cm + 136, kPtrFollow);// cmodels
    put16(cm + 140, 1); put32(cm + 144, kPtrFollow);// brushes
    put32(cm + 148, 1); put32(cm + 152, 4);
    put32(cm + 156, kPtrFollow);                  // visibility
    put32(cm + 164, kPtrFollow);                  // mapEnts
    put32(cm + 168, kPtrFollow);                  // box_brush
    put16(cm + 244, 1);                           // dynEntCount[0]
    put32(cm + 248, kPtrFollow);                  // dynEntDefList[0]
    put32(cm + 256, kPtrFollow);                  // pose (runtime)
    put32(cm + 264, kPtrFollow);                  // client (runtime)
    put32(cm + 272, kPtrFollow);                  // coll (runtime)
    cur += putStr(cur, "maps/mp/mp_test.d3dbsp");
    cur += 20;                                    // plane
    uint32_t sm = cur; cur += 80;                 // static model
    put32(sm + 4, kPtrFollow);
    nestedXModel("static_model_test");
    cur += 72;                                    // dmaterial
    cur += 12;                                    // brushside (plane 0)
    cur += 3;                                     // brushEdges
    cur += 8;                                     // node
    cur += 44;                                    // leaf
    cur += 4;                                     // leafbrushes (first!)
    uint32_t lbn = cur; cur += 20;                // leafbrushNode
    put16(lbn + 2, 1); put32(lbn + 8, kPtrFollow);
    cur += 2;                                     // its brushes
    cur += 4;                                     // leafsurfaces
    cur += 12;                                    // vert
    cur += 6;                                     // triIndices
    cur += 4;                                     // triEdgeIsWalkable
    cur += 28;                                    // border
    uint32_t part = cur; cur += 12;               // partition
    put32(part + 8, kPtrFollow);
    cur += 28;                                    // its one border
    cur += 32;                                    // aabbTree
    cur += 72;                                    // cmodel
    cur += 80;                                    // brush (sides 0)
    cur += 4;                                     // visibility
    uint32_t ents = cur; cur += 12;               // MapEnts nested
    put32(ents, kPtrFollow); put32(ents + 4, kPtrFollow);
    put32(ents + 8, 8);
    cur += putStr(cur, "maps/mp/mp_test.ents");
    cur += 8;                                     // entityString
    cur += 80;                                    // box_brush
    cur += 96;                                    // dynEntDef (ptrs 0)
    // ---- GfxWorld 732 ----
    uint32_t gw = cur; cur += 732;
    put32(gw, kPtrFollow); put32(gw + 4, kPtrFollow); // name/baseName
    put32(gw + 8, 1);                             // planeCount
    put32(gw + 12, 1);                            // nodeCount
    put32(gw + 16, 3); put32(gw + 20, kPtrFollow);// indices
    put32(gw + 24, 1);                            // surfaceCount
    put32(gw + 32, 1); put32(gw + 36, kPtrFollow);// skyStartSurfs
    put32(gw + 40, kPtrFollow);                   // skyImage
    put32(gw + 48, 2);                            // vertexCount
    put32(gw + 52, kPtrFollow);                   // vd.vertices
    put32(gw + 60, 4); put32(gw + 64, kPtrFollow);// vld
    put32(gw + 200, kPtrFollow);                  // sunLight
    put32(gw + 220, 1);                           // primaryLightCount
    put32(gw + 224, 1);                           // cullGroupCount
    put32(gw + 228, 1); put32(gw + 232, kPtrFollow);// reflectionProbes
    put32(gw + 236, kPtrFollow);                  // refl textures (rt)
    put32(gw + 240, 1);                           // dpvsPlanes.cellCount
    put32(gw + 244, kPtrFollow);                  // dpvs planes
    put32(gw + 248, kPtrFollow);                  // dpvs nodes
    put32(gw + 252, kPtrFollow);                  // sceneEntCellBits rt
    put32(gw + 260, kPtrFollow);                  // cells
    put32(gw + 264, 1); put32(gw + 268, kPtrFollow);// lightmaps
    // lightGrid @272: rowAxis 0, mins 0, maxs 2
    put16(gw + 272 + 14, 2);
    put32(gw + 272 + 28, kPtrFollow);             // rowDataStart
    put32(gw + 272 + 32, 3); put32(gw + 272 + 36, kPtrFollow);
    put32(gw + 272 + 40, 1); put32(gw + 272 + 44, kPtrFollow);
    put32(gw + 272 + 48, 1); put32(gw + 272 + 52, kPtrFollow);
    put32(gw + 328, kPtrFollow);                  // lm primary tex rt
    put32(gw + 336, 1); put32(gw + 340, kPtrFollow);// models
    put32(gw + 372, 1); put32(gw + 376, kPtrFollow);// materialMemory
    put32(gw + 544, kPtrFollow);                  // cellCasterBits rt
    put32(gw + 572, kPtrFollow);                  // shadowGeom
    put32(gw + 576, kPtrFollow);                  // lightRegion
    put32(gw + 580, 1);                           // dpvs.smodelCount
    put32(gw + 584, 1); put32(gw + 588, 1);       // static surfs
    put32(gw + 652, kPtrFollow);                  // sortedSurfIndex
    put32(gw + 656, kPtrFollow);                  // smodelInsts
    put32(gw + 660, kPtrFollow);                  // surfaces
    put32(gw + 664, kPtrFollow);                  // cullGroups
    put32(gw + 668, kPtrFollow);                  // smodelDrawInsts
    put32(gw + 672, kPtrFollow);                  // surfaceMaterials rt
    cur += putStr(cur, "maps/mp/mp_test");
    cur += putStr(cur, "mp_test");
    cur += 6;                                     // indices
    cur += 4;                                     // skyStartSurfs
    nestedImage("sky_test");
    cur += 64;                                    // sunLight (def 0)
    uint32_t probe = cur; cur += 16;              // reflection probe
    put32(probe + 12, kPtrFollow);
    nestedImage("refl_test");
    cur += 20;                                    // dpvs plane
    cur += 2;                                     // dpvs node
    uint32_t cell = cur; cur += 56;               // cell
    put32(cell + 24, 1); put32(cell + 28, kPtrFollow);
    put32(cell + 32, 1); put32(cell + 36, kPtrFollow);
    put32(cell + 40, 1); put32(cell + 44, kPtrFollow);
    image[base + cell + 48] = 1; put32(cell + 52, kPtrFollow);
    uint32_t aabb = cur; cur += 44;               // aabb tree
    put16(aabb + 34, 1); put32(aabb + 36, kPtrFollow);
    cur += 2;                                     // smodelIndexes
    uint32_t portal = cur; cur += 68;             // portal
    put32(portal + 36, kPtrFollow);
    image[base + portal + 40] = 2;
    cur += 24;                                    // portal vertices
    cur += 4;                                     // cell cullGroups
    cur += 1;                                     // cell refl probes
    uint32_t lm = cur; cur += 8;                  // lightmap array
    put32(lm, kPtrFollow);
    nestedImage("lightmap_test");
    cur += 6;                                     // rowDataStart
    cur += 3;                                     // rawRowData
    cur += 4;                                     // lightgrid entry
    cur += 168;                                   // lightgrid colors
    cur += 56;                                    // brush model
    uint32_t mm = cur; cur += 8;                  // materialMemory
    put32(mm, kPtrFollow);
    uint32_t mat = cur; cur += 80;                // nested material
    put32(mat, kPtrFollow);
    cur += putStr(cur, "mtl_map_test");
    cur += 44 * 2;                                // world vertices
    cur += 4;                                     // vertex layer data
    // sun materials 0, outdoorImage 0, runtime arrays: no bytes
    uint32_t shadow = cur; cur += 12;             // shadowGeom
    put16(shadow, 1); put16(shadow + 2, 1);
    put32(shadow + 4, kPtrFollow); put32(shadow + 8, kPtrFollow);
    cur += 2; cur += 2;
    uint32_t region = cur; cur += 8;              // lightRegion
    put32(region, 1); put32(region + 4, kPtrFollow);
    uint32_t hull = cur; cur += 80;
    put32(hull + 72, 1); put32(hull + 76, kPtrFollow);
    cur += 20;                                    // hull axis
    cur += 4;                                     // sortedSurfIndex
    cur += 28;                                    // smodelInst
    cur += 48;                                    // surface (material 0)
    cur += 32;                                    // cullGroup
    uint32_t draw = cur; cur += 76;               // smodelDrawInst
    put32(draw + 56, kPtrFollow);
    nestedXModel("draw_model_test");
    // ---- GameWorldSp 44 ----
    uint32_t gs = cur; cur += 44;
    put32(gs, kPtrFollow);
    put32(gs + 4, 1); put32(gs + 8, kPtrFollow);  // path nodes
    put32(gs + 12, kPtrFollow);                   // basenodes (runtime)
    put32(gs + 20, kPtrFollow);                   // chainNodeForNode
    put32(gs + 24, kPtrFollow);                   // nodeForChainNode
    put32(gs + 28, 3); put32(gs + 32, kPtrFollow);// pathVis
    put32(gs + 36, 1); put32(gs + 40, kPtrFollow);// nodeTree
    cur += putStr(cur, "maps/mp/mp_test_game");
    uint32_t node = cur; cur += 128;              // pathnode
    put16(node + 62, 1); put32(node + 64, kPtrFollow);
    cur += 12;                                    // link
    cur += 2; cur += 2;                           // chain arrays
    cur += 3;                                     // pathVis
    uint32_t tree = cur; cur += 16;               // pathnode tree
    put32(tree, 0xFFFFFFFFu);                     // axis -1 (leaf)
    put32(tree + 8, 2); put32(tree + 12, kPtrFollow);
    cur += 4;                                     // tree nodes
    // ---- RawFile sentinel ----
    uint32_t raw = cur; cur += 12;
    put32(raw, kPtrFollow); put32(raw + 4, 3);
    put32(raw + 8, kPtrFollow);
    cur += putStr(cur, "sentinel.txt");
    cur += putStr(cur, "abc");

    ne::platform::FileData file;
    file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8);
    file.bytes.insert(file.bytes.end(), {5, 0, 0, 0});
    file.bytes.insert(file.bytes.end(), image.begin(), image.end());
    InflateFn identity = [](const uint8_t* d, size_t n, size_t,
                            std::vector<uint8_t>& out, std::string&) {
        out.assign(d, d + n); return true;
    };
    Zone zone; std::string error;
    CHECK(zone.Open(file, identity, error));
    if (!zone.EnumerationComplete())
        std::printf("map zone walk stop: %s\n",
                    zone.WalkStopReason().c_str());
    CHECK(zone.WalkedAssets() == 4);
    CHECK(zone.EnumerationComplete());
    CHECK(zone.Find("maps/mp/mp_test.d3dbsp",
                    AssetType::ClipMapPvs) != nullptr);
    CHECK(zone.Find("maps/mp/mp_test", AssetType::GfxWorld) != nullptr);
    CHECK(zone.Find("maps/mp/mp_test_game",
                    AssetType::GameWorldSp) != nullptr);
    CHECK(zone.Find("sentinel.txt", AssetType::RawFile) != nullptr);
    // Nested assets recorded for decoders.
    CHECK(zone.Find("static_model_test", AssetType::XModel) != nullptr);
    CHECK(zone.Find("draw_model_test", AssetType::XModel) != nullptr);
    CHECK(zone.Find("mtl_map_test", AssetType::Material) != nullptr);
    CHECK(zone.Find("sky_test", AssetType::Image) != nullptr);
    CHECK(zone.Find("lightmap_test", AssetType::Image) != nullptr);
    CHECK(zone.Find("maps/mp/mp_test.ents",
                    AssetType::MapEnts) != nullptr);
}

static void TestMaterialDecode() {
    using namespace ne::assets;
    using namespace ne::assets::ff;
    // Synthetic zone, block 0 layout (offsets relative to block base):
    //   0    asset array (1 material)
    //   64   Material (80) + inline: name, texture table, 2 inline
    //        GfxImages (name + loadDef), constants, state bits
    //   1024 MaterialTechniqueSet (148) + name
    std::vector<uint8_t> image(sizeof(XFileHeader) +
                               sizeof(XAssetListHeader) + 2048, 0);
    const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader));
    auto put32 = [&](uint32_t rel, uint32_t v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto put16 = [&](uint32_t rel, uint16_t v) {
        std::memcpy(image.data() + base + rel, &v, 2);
    };
    auto put8 = [&](uint32_t rel, uint8_t v) { image[base + rel] = v; };
    auto putStr = [&](uint32_t rel, const char* s) {
        std::memcpy(image.data() + base + rel, s, std::strlen(s) + 1);
        return uint32_t(std::strlen(s) + 1);
    };
    auto fourcc = [](const char* s) {
        return uint32_t(uint8_t(s[0])) | uint32_t(uint8_t(s[1])) << 8 |
               uint32_t(uint8_t(s[2])) << 16 | uint32_t(uint8_t(s[3])) << 24;
    };
    // Headers (absolute offsets).
    auto putAbs32 = [&](size_t off, uint32_t v) {
        std::memcpy(image.data() + off, &v, 4);
    };
    putAbs32(0, uint32_t(image.size()));
    putAbs32(8, 2048); // blockSize[0]
    size_t listOff = sizeof(XFileHeader);
    putAbs32(listOff + 8, 1);             // assetCount
    putAbs32(listOff + 12, kPtrFollow);   // assetsPtr
    put32(0, uint32_t(AssetType::Material));
    put32(4, kPtrFollow);                 // headerPtr

    const uint32_t mat = 8;
    put32(mat + 0, kPtrFollow);           // info.name inline
    put8(mat + 5, 7);                     // sortKey
    put8(mat + 24 + 7, 0xFF);             // TECHNIQUE_LIT absent
    put8(mat + 24 + 9, 1);                // LIT_SUN_SHADOW -> entry 1
    put8(mat + 24 + 4, 0);                // UNLIT -> entry 0 (blend)
    put8(mat + 58, 2);                    // textureCount
    put8(mat + 59, 1);                    // constantCount
    put8(mat + 60, 2);                    // stateBitsCount
    put32(mat + 64, kPtrFollow);          // techniqueSet inline
    put32(mat + 68, kPtrFollow);          // textureTable inline
    put32(mat + 72, kPtrFollow);          // constantTable inline
    put32(mat + 76, kPtrFollow);          // stateBitsTable inline

    uint32_t cur = mat + 80;
    cur += putStr(cur, "mtl_body");
    put32(cur, kPtrFollow);               // techset name
    cur += 148;
    cur += putStr(cur, "lit_alpha");
    // techniques[34] are inside the 148B struct (null here); retail
    // streams no extra pointer array after the name.
    const uint32_t table = cur; cur += 24;
    // Slot 0: colorMap, semantic 2, inline image.
    put32(table + 0, MaterialNameHash("colorMap"));
    put8(table + 7, 2);
    put32(table + 8, kPtrFollow);
    // Slot 1: normalMap, semantic 5, inline image.
    put32(table + 12, MaterialNameHash("normalMap"));
    put8(table + 12 + 7, 5);
    put32(table + 12 + 8, kPtrFollow);
    auto writeImage = [&](const char* name, const char* fmt,
                          uint32_t pixelBytes) {
        uint32_t img = cur; cur += 36;
        put32(img + 0, 3);                // mapType 2D
        put32(img + 4, kPtrFollow);       // texture loadDef inline
        put16(img + 24, 4); put16(img + 26, 4); // width/height
        put32(img + 32, kPtrFollow);      // name inline
        cur += putStr(cur, name);
        put8(cur + 0, 1);                 // levelCount
        put16(cur + 2, 4); put16(cur + 4, 4);
        put32(cur + 8, fourcc(fmt));
        put32(cur + 12, pixelBytes);
        for (uint32_t i = 0; i < pixelBytes; ++i)
            put8(cur + 16 + i, uint8_t(0xA0 + i));
        cur += 16 + pixelBytes;
    };
    writeImage("body_col", "DXT1", 8);
    writeImage("body_nml", "ATI2", 16);
    // Constant: colorTint = (0.5, 0.25, 1, 1)
    put32(cur + 0, MaterialNameHash("colorTint"));
    std::memcpy(image.data() + base + cur + 4, "colorTint", 10);
    float tint[4] = {0.5f, 0.25f, 1.0f, 1.0f};
    std::memcpy(image.data() + base + cur + 16, tint, 16);
    cur += 32;
    // State bits entry 0 (UNLIT): srcAlpha/invSrcAlpha blend, no
    // depth write. Entry 1 (LIT_SUN_SHADOW): src=one dst=zero,
    // alphaTest GE_128, cull back, depthWrite on. Decoder must
    // pick the lit entry, not unlit (back gear through torso).
    put32(cur + 0, (4u) | (5u << 4));
    put32(cur + 4, 0u);
    put32(cur + 8, (1u) | (0u << 4) | (3u << 12) | (2u << 14));
    put32(cur + 12, 1u);
    cur += 16;

    ne::platform::FileData file;
    file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8); file.bytes.insert(file.bytes.end(), {5,0,0,0});
    file.bytes.insert(file.bytes.end(), image.begin(), image.end());
    InflateFn identity = [](const uint8_t* d, size_t n, size_t,
                            std::vector<uint8_t>& out, std::string&) {
        out.assign(d, d + n);
        return true;
    };
    Zone zone;
    std::string error, warnings;
    CHECK(zone.Open(file, identity, error));
    auto material = DecodeMaterialByName(zone, "mtl_body", {}, error,
                                         &warnings);
    CHECK(material != nullptr);
    if (!material) std::printf("material error: %s\n", error.c_str());
    if (material) {
        CHECK(material->def.name == "mtl_body");
        CHECK(material->def.techniqueSet == "lit_alpha");
        CHECK(material->def.colorMap == "body_col");
        CHECK(material->def.normalMap == "body_nml");
        CHECK(material->textures.size() == 2);
        const auto* color = material->FindSlot("colorMap");
        CHECK(color && color->texture && color->embedded);
        CHECK(color && color->texture->format == PixelFormat::BC1);
        CHECK(color && color->texture->width == 4);
        const auto* normal = material->FindSlot("normalMap");
        CHECK(normal && normal->texture &&
              normal->texture->format == PixelFormat::BC5);
        CHECK(material->def.blend == BlendMode::AlphaTest);
        CHECK(material->def.cull == CullMode::Back);
        CHECK(material->def.depthWrite);
        CHECK(material->hasStateBits);
        CHECK_NEAR(material->def.tint.x, 0.5f, 1e-5f);
        CHECK(material->constants.size() == 1);
    }
    auto missing = DecodeMaterialByName(zone, "mtl_nope", {}, error);
    CHECK(missing == nullptr);
    CHECK(!error.empty());
}


static void TestMaterialSlotCascadeAndIwd() {
    using namespace ne::assets;
    using namespace ne::assets::ff;
    // Regression (Charles lobby_assets.ff): first slot (specular,
    // generated ~..._spc~hash image) loadDef rejected, consumed=0
    // desynced cursor, normal/color slots read pixel bytes as
    // GfxImage headers ("header implausible"), 0 color textures.
    // Bad slot must be skipped by size; later slots must decode.
    std::vector<uint8_t> image(sizeof(XFileHeader) +
                               sizeof(XAssetListHeader) + 4096, 0);
    const uint32_t base = uint32_t(sizeof(XFileHeader) +
                                   sizeof(XAssetListHeader));
    auto put32 = [&](uint32_t rel, uint32_t v) {
        std::memcpy(image.data() + base + rel, &v, 4);
    };
    auto put16 = [&](uint32_t rel, uint16_t v) {
        std::memcpy(image.data() + base + rel, &v, 2);
    };
    auto put8 = [&](uint32_t rel, uint8_t v) { image[base + rel] = v; };
    auto putStr = [&](uint32_t rel, const char* s) {
        std::memcpy(image.data() + base + rel, s, std::strlen(s) + 1);
        return uint32_t(std::strlen(s) + 1);
    };
    auto fourcc = [](const char* s) {
        return uint32_t(uint8_t(s[0])) | uint32_t(uint8_t(s[1])) << 8 |
               uint32_t(uint8_t(s[2])) << 16 | uint32_t(uint8_t(s[3])) << 24;
    };
    auto putAbs32 = [&](size_t off, uint32_t v) {
        std::memcpy(image.data() + off, &v, 4);
    };
    putAbs32(0, uint32_t(image.size()));
    size_t listOff = sizeof(XFileHeader);
    putAbs32(listOff + 8, 1);
    putAbs32(listOff + 12, kPtrFollow);
    put32(0, uint32_t(AssetType::Material));
    put32(4, kPtrFollow);
    const uint32_t mat = 8;
    put32(mat, kPtrFollow);
    put8(mat + 58, 3); // textureCount
    put32(mat + 68, kPtrFollow); // textureTable (techset null)
    uint32_t cur = mat + 80;
    cur += putStr(cur, "mc/mtl_accessories_mp");
    const uint32_t table = cur; cur += 36;
    // Retail order in Charles's zone: specular, normal, color.
    put32(table, MaterialNameHash("specularMap")); put8(table + 7, 8);
    put32(table + 8, kPtrFollow);
    put32(table + 12, MaterialNameHash("normalMap")); put8(table + 19, 5);
    put32(table + 20, kPtrFollow);
    put32(table + 24, MaterialNameHash("colorMap")); put8(table + 31, 2);
    put32(table + 32, kPtrFollow);
    auto writeImage = [&](const char* name, uint32_t format,
                          uint32_t pixelBytes, uint8_t levels = 1) {
        uint32_t img = cur; cur += 36;
        put32(img, 3);
        put32(img + 4, kPtrFollow);
        put16(img + 24, 4); put16(img + 26, 4);
        put32(img + 32, kPtrFollow);
        cur += putStr(cur, name);
        put8(cur, levels);
        put16(cur + 2, 4); put16(cur + 4, 4);
        put32(cur + 8, format);
        put32(cur + 12, pixelBytes);
        cur += 16 + pixelBytes;
    };
    // Retail delayLoadPixels: 16B loadDef header, levels 0,
    // resourceSize 0, pixels external in main/*.iwd. consumed
    // must be 16 (not 0) or every later slot desyncs.
    writeImage("~accessories_mp_spc~deadbeef", fourcc("DXT5"), 0, 0);
    writeImage("accessories_nml", fourcc("ATI2"), 0, 0);
    writeImage("accessories_col", fourcc("DXT1"), 8, 0); // levels 0
    ne::platform::FileData file;
    file.bytes.assign(kMagicUnsigned, kMagicUnsigned + 8);
    file.bytes.insert(file.bytes.end(), {5, 0, 0, 0});
    file.bytes.insert(file.bytes.end(), image.begin(), image.end());
    InflateFn identity = [](const uint8_t* d, size_t n, size_t,
                            std::vector<uint8_t>& out, std::string&) {
        out.assign(d, d + n);
        return true;
    };
    Zone zone;
    std::string error, warnings;
    CHECK(zone.Open(file, identity, error));
    auto material = DecodeMaterialByName(zone, "mc/mtl_accessories_mp",
                                         {}, error, &warnings);
    CHECK(material != nullptr);
    if (material) {
        CHECK(material->textures.size() == 3);
        const auto* color = material->FindSlot("colorMap");
        CHECK(color && color->imageName == "accessories_col");
        CHECK(color && color->texture && color->embedded);
        CHECK(color && color->imageWidth == 4 &&
              color->imageFormat == "DXT1");
        const auto* normal = material->FindSlot("normalMap");
        CHECK(normal && !normal->texture &&
              normal->imageName == "accessories_nml");
        const auto* spec = material->FindSlot("specularMap");
        CHECK(spec && !spec->texture &&
              spec->imageName == "~accessories_mp_spc~deadbeef");
    }
    CHECK(warnings.find("header implausible") == std::string::npos);
    CHECK(warnings.find("loadDef implausible") == std::string::npos);

    // External .iwi inside main/*.iwd (retail layout; loose
    // raw/images does not exist on a retail install).
    namespace fs = std::filesystem;
    fs::path root = fs::temp_directory_path() / "ne_iwd_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "main", ec);
    // Minimal .iwi (retail GfxImageFileHeader): 28B header, 4x4
    // DXT1, NOMIPMAPS flag, fileSizeForPicmip[0] = file size,
    // pixel data right after the header.
    std::vector<uint8_t> iwi(28 + 8, 0);
    std::memcpy(iwi.data(), "IWi", 3);
    iwi[3] = 6; iwi[4] = 0x0B; iwi[5] = 0x02; // NOMIPMAPS
    uint16_t dim = 4;
    std::memcpy(iwi.data() + 6, &dim, 2);
    std::memcpy(iwi.data() + 8, &dim, 2);
    uint32_t fileSize = uint32_t(iwi.size());
    std::memcpy(iwi.data() + 12, &fileSize, 4);
    for (int i = 0; i < 8; ++i) iwi[28 + i] = uint8_t(0xA0 + i);
    // Zip (stored) with one entry images/ext_col.iwi.
    std::string entryName = "images/ext_col.iwi";
    std::vector<uint8_t> zip;
    auto z32 = [&](uint32_t v) {
        for (int i = 0; i < 4; ++i) zip.push_back(uint8_t(v >> (8 * i)));
    };
    auto z16 = [&](uint16_t v) {
        zip.push_back(uint8_t(v)); zip.push_back(uint8_t(v >> 8));
    };
    z32(0x04034b50); z16(20); z16(0); z16(0); z16(0); z16(0);
    z32(0); z32(uint32_t(iwi.size())); z32(uint32_t(iwi.size()));
    z16(uint16_t(entryName.size())); z16(0);
    zip.insert(zip.end(), entryName.begin(), entryName.end());
    zip.insert(zip.end(), iwi.begin(), iwi.end());
    uint32_t cdOff = uint32_t(zip.size());
    z32(0x02014b50); z16(20); z16(20); z16(0); z16(0); z16(0); z16(0);
    z32(0); z32(uint32_t(iwi.size())); z32(uint32_t(iwi.size()));
    z16(uint16_t(entryName.size())); z16(0); z16(0); z16(0); z16(0);
    z32(0); z32(0);
    zip.insert(zip.end(), entryName.begin(), entryName.end());
    uint32_t cdSize = uint32_t(zip.size()) - cdOff;
    z32(0x06054b50); z16(0); z16(0); z16(1); z16(1);
    z32(cdSize); z32(cdOff); z16(0);
    {
        std::ofstream out(root / "main" / "iw_99.iwd",
                          std::ios::binary);
        out.write(reinterpret_cast<const char*>(zip.data()),
                  std::streamsize(zip.size()));
    }
    std::string extError;
    auto tex = LoadExternalIwi("ext_col", {root.string()}, extError);
    CHECK(tex != nullptr);
    if (!tex) std::printf("iwd error: %s\n", extError.c_str());
    CHECK(tex && tex->width == 4 && tex->format == PixelFormat::BC1);
    CHECK(tex && tex->MipCount() == 1 && tex->pixels.size() == 8 &&
          tex->pixels[0] == 0xA0 && tex->pixels[7] == 0xA7);
    fs::remove_all(root, ec);

    // Retail .iwi mip order: smallest mip first after the header
    // (KisakCOD Image_LoadDxtc). 8x8 DXT1 chain = 1x1,2x2,4x4,8x8
    // blocks of 8,8,8,32 bytes. fileSizeForPicmip holds file
    // sizes, not offsets -- reading them as offsets was the
    // washed/glitchy texture bug.
    {
        std::vector<uint8_t> img(28 + 8 + 8 + 8 + 32, 0);
        std::memcpy(img.data(), "IWi", 3);
        img[3] = 6; img[4] = 0x0B;
        uint16_t d8 = 8;
        std::memcpy(img.data() + 6, &d8, 2);
        std::memcpy(img.data() + 8, &d8, 2);
        uint32_t fs0 = uint32_t(img.size());
        std::memcpy(img.data() + 12, &fs0, 4);
        std::memset(img.data() + 28, 0x11, 8);        // 1x1
        std::memset(img.data() + 36, 0x22, 8);        // 2x2
        std::memset(img.data() + 44, 0x33, 8);        // 4x4
        std::memset(img.data() + 52, 0x44, 32);       // 8x8 base
        ne::platform::FileData fd;
        fd.bytes = img;
        std::string iwiError;
        auto decoded = DecodeIwi("chain", fd, iwiError);
        CHECK(decoded && decoded->MipCount() == 4);
        CHECK(decoded && decoded->MipData(0)[0] == 0x44);
        CHECK(decoded && decoded->MipData(1)[0] == 0x33);
        CHECK(decoded && decoded->MipData(2)[0] == 0x22);
        CHECK(decoded && decoded->MipData(3)[0] == 0x11);
    }
}

static void TestTextureData() {
    using namespace ne::assets;
    // Row pitch: block rows for BC, width*bpp uncompressed.
    CHECK(RowPitchBytes(64, PixelFormat::BC1) == 16 * 8);
    CHECK(RowPitchBytes(65, PixelFormat::BC3) == 17 * 16);
    CHECK(RowPitchBytes(64, PixelFormat::RGBA8) == 64 * 4);
    CHECK(RowPitchBytes(64, PixelFormat::R8) == 64);

    std::string error;
    TextureData tex;
    tex.width = tex.height = 64;
    tex.format = PixelFormat::BC3;
    BuildMipTable(tex, 3);
    tex.pixels.resize(tex.mips.back().offset + tex.mips.back().size);
    CHECK(ValidateTextureData(tex, error));

    TextureData truncated = tex;
    truncated.pixels.resize(16); // mips now out of bounds
    CHECK(!ValidateTextureData(truncated, error));
    CHECK(!error.empty());

    TextureData badFormat = tex;
    badFormat.format = PixelFormat::Unknown;
    CHECK(!ValidateTextureData(badFormat, error));

    TextureData tooManyMips = tex;
    BuildMipTable(tooManyMips, 12); // 64px allows at most 7
    tooManyMips.pixels.assign(1 << 20, 0);
    CHECK(!ValidateTextureData(tooManyMips, error));

    TextureData cube;
    cube.width = cube.height = 32;
    cube.format = PixelFormat::BC1;
    cube.cubemap = true;
    BuildMipTable(cube, 2);
    cube.pixels.resize(cube.mips.back().offset + cube.mips.back().size);
    CHECK(cube.MipCount() == 2);
    CHECK(ValidateTextureData(cube, error));
}

// Room: floor slab + 4 walls + sky ceiling, spawn facing +X wall.
static std::string BoxBrush(int x0, int y0, int z0, int x1, int y1, int z1,
                            const char* material) {
    char buf[1024];
    std::snprintf(buf, sizeof(buf),
        "{\n"
        "( %d %d %d ) ( %d %d %d ) ( %d %d %d ) %s 0 0 0 1 1 0 0 0\n"
        "( %d %d %d ) ( %d %d %d ) ( %d %d %d ) %s 0 0 0 1 1 0 0 0\n"
        "( %d %d %d ) ( %d %d %d ) ( %d %d %d ) %s 0 0 0 1 1 0 0 0\n"
        "( %d %d %d ) ( %d %d %d ) ( %d %d %d ) %s 0 0 0 1 1 0 0 0\n"
        "( %d %d %d ) ( %d %d %d ) ( %d %d %d ) %s 0 0 0 1 1 0 0 0\n"
        "( %d %d %d ) ( %d %d %d ) ( %d %d %d ) %s 0 0 0 1 1 0 0 0\n"
        "}\n",
        x0, y0, z0, x1, y1, z0, x0, y1, z0, material,
        x0, y0, z1, x1, y1, z1, x1, y0, z1, material,
        x0, y0, z0, x0, y1, z1, x0, y0, z1, material,
        x1, y0, z0, x1, y1, z1, x1, y1, z0, material,
        x0, y0, z0, x1, y0, z1, x1, y0, z0, material,
        x0, y1, z0, x1, y1, z1, x0, y1, z1, material);
    return buf;
}

static std::string MakeRoomMap() {
    std::string map = "{\n\"classname\" \"worldspawn\"\n";
    map += BoxBrush(-256, -256, -32, 256, 256, 0, "concrete/floor");
    map += BoxBrush(256, -256, 0, 288, 256, 192, "brick/wall01");
    map += BoxBrush(-288, -256, 0, -256, 256, 192, "brick/wall01");
    map += BoxBrush(-256, 256, 0, 256, 288, 192, "metal/panel");
    map += BoxBrush(-256, -288, 0, 256, -256, 192, "metal/panel");
    map += BoxBrush(-256, -256, 192, 256, 256, 224, "sky");
    map += "}\n"
           "{\n\"classname\" \"info_player_start\"\n"
           "\"origin\" \"-128 0 16\"\n\"angle\" \"180\"\n}\n"
           "{\n\"classname\" \"mp_dm_spawn\"\n"
           "\"origin\" \"0 0 16\"\n\"angle\" \"0\"\n}\n"
           "{\n\"classname\" \"light\"\n\"origin\" \"0 0 160\"\n"
           "\"radius\" \"500\"\n}\n";
    return map;
}

static void TestMapSession() {
    using namespace ne::app;
    std::string map = MakeRoomMap();

    MapSession session;
    session.match.botCount = 0; // free-roam range: no bots/zone/loot
    session.match.squadBotCount = 0; // legacy solo
    session.match.zoneEnabled = false;
    session.match.lootCount = 0;
    std::string error;
    CHECK(LoadMapText("test_room", map, session.map, error));
    if (!session.loaded()) {
        std::printf("map session error: %s\n", error.c_str());
        return;
    }
    // Sky surface dropped; concrete/brick/metal groups remain.
    CHECK(session.map.surfaces.size() == 3);
    CHECK(session.map.world.BrushCount() == 6);
    // mp_dm_spawn beats info_player_start; feet snapped to floor.
    CHECK(session.map.spawn.classname == "mp_dm_spawn");
    CHECK_NEAR(session.map.spawn.origin.z, 0.05f, 0.01f);

    session.Spawn();
    CHECK_NEAR(session.YawDeg(), 0.0f, 0.01f);
    // Mouse look: raw +DX is mouse-right and must turn the view
    // right (yaw increases in MapSession's rendered convention);
    // raw +DY is mouse-down and pitch decreases.
    CHECK(!session.invertMouseX);
    CHECK(!session.invertMouseY);
    MapInput look;
    look.lookDX = 100.0f;
    look.lookDY = 50.0f;
    session.Tick(look, 1.0f / 60.0f);
    CHECK_NEAR(session.YawDeg(), 11.0f, 0.1f);
    CHECK_NEAR(session.PitchDeg(), -5.5f, 0.1f);
    // Optional inversion flips each mouse axis independently.
    session.Spawn();
    session.invertMouseX = true;
    session.invertMouseY = true;
    session.Tick(look, 1.0f / 60.0f);
    CHECK_NEAR(session.YawDeg(), -11.0f, 0.1f);
    CHECK_NEAR(session.PitchDeg(), 5.5f, 0.1f);
    session.invertMouseX = false;
    session.invertMouseY = false;
    session.Spawn();

    // Walk +X for 3 s: east wall face at 256 units = 6.50 m stops
    // the capsule (radius 0.35) before it.
    MapInput walk;
    walk.moveForward = 1.0f;
    for (int i = 0; i < 180; ++i) session.Tick(walk, 1.0f / 60.0f);
    ne::Vec3 pos = session.player.s.position;
    CHECK(pos.x > 3.0f);
    CHECK(pos.x < 6.30f);
    CHECK_NEAR(pos.y, 0.0f, 0.05f);
    CHECK(pos.z > -0.05f && pos.z < 0.25f);
    CHECK(session.player.s.grounded);

    // Jump rises, then lands back on the floor.
    MapInput jump;
    jump.jump = true;
    session.Tick(jump, 1.0f / 60.0f);
    float peak = session.player.s.position.z;
    MapInput idle;
    for (int i = 0; i < 120; ++i) {
        session.Tick(idle, 1.0f / 60.0f);
        peak = std::max(peak, session.player.s.position.z);
    }
    CHECK(peak > 0.3f);
    CHECK(session.player.s.position.z < 0.25f);
    CHECK(session.player.s.grounded);

    // Missing file is an error, not a crash.
    LoadedMap missing;
    CHECK(!LoadMapFile("map_source/does_not_exist.map", missing, error));
    CHECK(!error.empty());
    CHECK(ne::app::MapMaterialColor("brick/wall01").r > 0.4f);

    // CoD4 viewmodel selection: retail _mp candidates first, then
    // keyword-token variants present in the zones (plain before
    // silencer/gold, m4 must not match the m40a3 sniper).
    {
        using namespace ne::app;
        auto ar = CodViewModelCandidates(0);
        CHECK(!ar.empty() && ar[0] == "viewmodel_m4_mp");
        CHECK(CodViewModelCandidates(1)[0] == "viewmodel_mp5_mp");
        CHECK(CodViewModelCandidates(2)[0] == "viewmodel_m40a3_mp");
        CHECK(CodViewModelCandidates(3)[0] == "viewmodel_m1014_mp");
        CHECK(CodViewModelCandidates(3)[2] ==
              "viewmodel_winchester1200_mp");
        CHECK(CodViewModelCandidates(4)[0] == "viewmodel_beretta_mp");
        CHECK(CodViewModelCandidates(9).empty());

        std::vector<std::string> zoneModels = {
            "viewmodel_m40a3_mp", "viewmodel_m4_silencer_mp",
            "viewmodel_m4_acog_mp", "viewmodel_ak47_mp",
            "viewmodel_desert_eagle", "viewmodel_desert_eagle_gold_mp",
            "viewmodel_beretta_mp", "body_mp_usmc_assault",
        };
        auto rankedAr = RankCodViewModelNames(0, zoneModels);
        // Exact candidates lead, in retail order.
        CHECK(rankedAr[0] == "viewmodel_m4_mp");
        CHECK(rankedAr[1] == "viewmodel_m4");
        // Variants follow; sniper never leaks into the AR list.
        auto has = [](const std::vector<std::string>& v,
                      const char* n) {
            return std::find(v.begin(), v.end(), n) != v.end();
        };
        CHECK(!has(rankedAr, "viewmodel_m40a3_mp"));
        CHECK(has(rankedAr, "viewmodel_m4_silencer_mp"));
        auto posOf = [](const std::vector<std::string>& v,
                        const char* n) {
            return std::find(v.begin(), v.end(), n) - v.begin();
        };
        // Plain ak47 candidate is exact, so it precedes variants.
        CHECK(posOf(rankedAr, "viewmodel_ak47_mp") <
              posOf(rankedAr, "viewmodel_m4_silencer_mp"));
        auto rankedPistol = RankCodViewModelNames(4, zoneModels);
        CHECK(rankedPistol[0] == "viewmodel_beretta_mp");
        // Plain desert eagle (exact) before its gold variant.
        CHECK(posOf(rankedPistol, "viewmodel_desert_eagle") <
              posOf(rankedPistol, "viewmodel_desert_eagle_gold_mp"));

        // Map material fallback: decals excluded, mc/ preferred,
        // whole-token keyword beats substring (wood > woodland),
        // character body materials deprioritised.
        std::vector<std::string> zoneMats = {
            "mc/gfx_bullethit_sand", "mc/gfx_impact_concrete01",
            "gfx_dirtchunks", "s/small_grass", "mc/mtl_grass_field",
            "mc/mtl_usmc_woodland_body_mp", "mc/mtl_wood_planks",
            "wood_fence", "terrain_sand",
        };
        auto sand = CodMapMaterialFallbackCandidates("sand", zoneMats);
        CHECK(sand.size() == 1 && sand[0] == "terrain_sand");
        auto grass = CodMapMaterialFallbackCandidates("grass", zoneMats);
        CHECK(grass.size() == 2 && grass[0] == "mc/mtl_grass_field");
        auto wood = CodMapMaterialFallbackCandidates("wood", zoneMats);
        CHECK(!wood.empty() && wood[0] == "mc/mtl_wood_planks");
        CHECK(CodMapMaterialFallbackCandidates("dirt", zoneMats)
                  .empty()); // only gfx_dirtchunks carries it
    }
}

static void TestMapWeapons() {
    using namespace ne::app;
    constexpr float kDt = 1.0f / 60.0f;
    MapSession session;
    session.match.botCount = 0; // free-roam range: no bots/zone/loot
    session.match.squadBotCount = 0; // legacy solo
    session.match.zoneEnabled = false;
    session.match.lootCount = 0;
    std::string error;
    CHECK(LoadMapText("test_room", MakeRoomMap(), session.map, error));
    if (!session.loaded()) return;
    session.Spawn();
    auto tick = [&](const MapInput& in, int frames) {
        for (int i = 0; i < frames; ++i) session.Tick(in, kDt);
    };
    MapInput idle;

    // Loadout: AR first, full mag; draw timer blocks instant fire.
    CHECK(session.WeaponIndex() == 0);
    CHECK(session.CurrentWeapon().def->name == "AR-416");
    CHECK(session.CurrentWeapon().mag == 30);
    MapInput fire;
    fire.fire = true;
    session.Tick(fire, kDt);
    CHECK(session.ShotsFired() == 0); // still raising the gun
    tick(idle, 40);
    CHECK(session.DrawProgress01() >= 1.0f);

    // AR auto fire: projectiles cross the room and mark the wall.
    const float pitchBefore = session.PitchDeg();
    session.Tick(fire, kDt);
    CHECK(session.ShotsFired() >= 1);
    CHECK(session.MuzzleFlash01() > 0.0f);
    CHECK(session.ViewKick() > 0.0f);
    tick(fire, 29); // 0.5 s total at 750 rpm
    CHECK(session.ShotsFired() >= 5);
    CHECK(session.CurrentWeapon().mag == 30 - (int)session.ShotsFired());
    CHECK(session.HitsLanded() >= 3);
    CHECK(!session.Impacts().empty());
    CHECK(session.Impacts().back().point.x > 5.0f); // east wall
    CHECK(session.LastHitDamage() > 10.0f);
    CHECK(session.PitchDeg() > pitchBefore); // recoil climbed the aim
    CHECK(session.HitmarkerTimer() > 0.0f);

    // ADS: blend to 1, FOV zooms in, spread tightens.
    session.Spawn();
    tick(idle, 40);
    const float hipSpread = session.SpreadDeg();
    MapInput ads;
    ads.ads = true;
    tick(ads, 40);
    CHECK(session.AdsBlend() > 0.99f);
    CHECK(session.CurrentFovYDeg() < session.fovYDeg - 10.0f);
    CHECK(session.SpreadDeg() < hipSpread * 0.2f);
    tick(idle, 40);
    CHECK(session.AdsBlend() < 0.01f);

    // Switch to SMG (key 2): hitscan impact lands the same tick.
    MapInput slot2;
    slot2.weaponSlot = 1;
    session.Tick(slot2, kDt);
    CHECK(session.WeaponIndex() == 1);
    CHECK(session.CurrentWeapon().def->name == "SMG-9");
    CHECK(session.CurrentWeapon().mag == 32);
    const uint32_t shotsBefore = session.ShotsFired();
    session.Tick(fire, kDt);
    CHECK(session.ShotsFired() == shotsBefore); // draw blocks fire
    tick(idle, 30);
    const uint32_t hitsBefore = session.HitsLanded();
    MapInput tap;
    tap.fire = true;
    tap.firePressed = true;
    session.Tick(tap, kDt);
    CHECK(session.ShotsFired() == shotsBefore + 1);
    CHECK(session.HitsLanded() == hitsBefore + 1); // hitscan, no travel
    CHECK(session.Projectiles().empty());

    // Fire-mode cycle: auto -> semi -> burst (SMG def order).
    MapInput mode;
    mode.cycleFireMode = true;
    session.Tick(mode, kDt);
    CHECK(session.CurrentWeapon().mode == ne::game::FireMode::Semi);
    session.Tick(mode, kDt);
    CHECK(session.CurrentWeapon().mode == ne::game::FireMode::Burst);

    // Reload: R refills the mag from reserve after the timer.
    const int magBefore = session.CurrentWeapon().mag;
    const int reserveBefore = session.CurrentWeapon().reserve;
    CHECK(magBefore < 32);
    MapInput reload;
    reload.reload = true;
    session.Tick(reload, kDt);
    CHECK(session.CurrentWeapon().Reloading());
    CHECK(session.ReloadProgress01() < 0.5f);
    tick(idle, 120); // 2 s > tactical reload
    CHECK(!session.CurrentWeapon().Reloading());
    CHECK(session.CurrentWeapon().mag == 32);
    CHECK(session.CurrentWeapon().reserve ==
          reserveBefore - (32 - magBefore));

    // Empty-mag auto reload: hold fire in auto until dry + refill.
    session.Tick(mode, kDt); // burst -> auto
    CHECK(session.CurrentWeapon().mode == ne::game::FireMode::Auto);
    tick(fire, 60 * 6); // 32 rounds at 950 rpm + reload + more fire
    CHECK(session.ShotsFired() > shotsBefore + 32);
    CHECK(session.CurrentWeapon().reserve < reserveBefore);

    // Sniper (key 3): bolt, one scoped shot, 4x FOV, cooldown.
    MapInput slot3;
    slot3.weaponSlot = 2;
    session.Tick(slot3, kDt);
    CHECK(session.WeaponIndex() == 2);
    CHECK(session.CurrentWeapon().def->name == "SR-98");
    CHECK(session.CurrentWeapon().mag == 5);
    tick(idle, 50);
    tick(ads, 60);
    CHECK(session.AdsBlend() > 0.99f);
    CHECK_NEAR(session.CurrentFovYDeg(), session.fovYDeg / 4.0f, 0.5f);
    const uint32_t sniperShots = session.ShotsFired();
    const uint32_t sniperHits = session.HitsLanded();
    MapInput scopedShot;
    scopedShot.ads = true;
    scopedShot.fire = true;
    scopedShot.firePressed = true;
    session.Tick(scopedShot, kDt);
    CHECK(session.ShotsFired() == sniperShots + 1);
    CHECK(session.CurrentWeapon().mag == 4);
    tick(scopedShot, 10); // bolt cooldown: held trigger does not refire
    CHECK(session.ShotsFired() == sniperShots + 1);
    tick(idle, 10);
    CHECK(session.HitsLanded() > sniperHits); // round reached the wall
    CHECK(session.LastHitDamage() > 80.0f);

    // Sprint blocks ADS + fire.
    session.Spawn();
    tick(idle, 40);
    MapInput sprintFire;
    sprintFire.moveForward = 1.0f;
    sprintFire.sprint = true;
    sprintFire.ads = true;
    sprintFire.fire = true;
    const uint32_t sprintShots = session.ShotsFired();
    tick(sprintFire, 30);
    CHECK(session.ShotsFired() == sprintShots);
    CHECK(session.AdsBlend() < 0.01f);

    // Impact marks age out.
    CHECK(!session.Impacts().empty() || session.HitsLanded() == 0);
    session.Spawn();
    tick(idle, 40);
    session.Tick(tap, kDt); // AR tap: one projectile
    tick(idle, 30);
    CHECK(!session.Impacts().empty());
    tick(idle, 60 * 16); // > 15 s decal life
    CHECK(session.Impacts().empty());

    // Viewmodel geometry per slot + muzzle pose in front of the eye.
    for (int slot = 0; slot < kWeaponSlots; ++slot) {
        ViewModel vm = BuildViewModel(slot);
        CHECK(!vm.parts.empty());
        size_t indices = 0;
        for (const auto& part : vm.parts) indices += part.mesh.indices.size();
        CHECK(indices > 300);
        CHECK(vm.muzzleLocal.x > 0.4f);
        CHECK(vm.sightLocal.z > 0.05f);
    }
    CHECK(BuildViewModel(2).muzzleLocal.x >
          BuildViewModel(0).muzzleLocal.x);
    CHECK(!BuildUnitQuad().indices.empty());
    CHECK(!BuildUnitBox().indices.empty());
    CHECK(!BuildMuzzleFlashMesh().indices.empty());
    ne::Vec3 muzzle = session.MuzzleWorld();
    ne::Vec3 eye = session.Eye();
    CHECK((muzzle - eye).Length() > 0.5f);
    CHECK((muzzle - eye).Length() < 1.6f);
    CHECK(muzzle.x > eye.x); // facing +X at spawn
}

static void TestAttachmentsLootInventory() {
    using namespace ne::app;
    using namespace ne::game;
    constexpr float kDt = 1.0f / 60.0f;

    // Catalog + compatibility + stat effects on a bare Weapon.
    CHECK(AttachmentCatalogDef(AttachmentId::Scope4x).adsZoom == 4.0f);
    CHECK(AttachmentFits(WeaponClass::AR, AttachmentId::Scope4x));
    CHECK(!AttachmentFits(WeaponClass::SMG, AttachmentId::Scope4x));
    CHECK(!AttachmentFits(WeaponClass::Shotgun,
                          AttachmentId::Suppressor));
    CHECK(!AttachmentFits(WeaponClass::Pistol, AttachmentId::Grip));
    CHECK(AttachmentFits(WeaponClass::Pistol, AttachmentId::Laser));
    auto randHalf = [](void*) { return 0.5f; };
    Weapon plain, kitted;
    plain.Init(&MapCatalogWeaponDef(0), 90);
    kitted.Init(&MapCatalogWeaponDef(0), 90);
    const float hipPlain = plain.CurrentSpreadDeg(0.0f, 1.0f);
    kitted.Attach(&AttachmentCatalogDef(AttachmentId::Laser));
    kitted.Attach(&AttachmentCatalogDef(AttachmentId::Grip));
    kitted.Attach(&AttachmentCatalogDef(AttachmentId::Compensator));
    kitted.Attach(&AttachmentCatalogDef(AttachmentId::ExtendedMag));
    kitted.Attach(&AttachmentCatalogDef(AttachmentId::Scope2x));
    CHECK(kitted.CurrentSpreadDeg(0.0f, 1.0f) < hipPlain * 0.6f);
    CHECK(kitted.MagCapacity() == 40);
    CHECK_NEAR(kitted.AdsZoom(), 2.0f, 0.01f); // optic replaces irons
    CHECK(kitted.RecoilScale() < 0.6f);
    ShotResult a = plain.TryFire(true, true, 0.0f, 1.0f, {}, {1, 0, 0},
                                 nullptr, 1, randHalf, nullptr);
    ShotResult b = kitted.TryFire(true, true, 0.0f, 1.0f, {}, {1, 0, 0},
                                  nullptr, 1, randHalf, nullptr);
    CHECK(a.fired && b.fired);
    CHECK(b.recoilPitchDeg < a.recoilPitchDeg * 0.65f);
    Weapon quiet;
    quiet.Init(&MapCatalogWeaponDef(0), 90);
    quiet.Attach(&AttachmentCatalogDef(AttachmentId::Suppressor));
    CHECK(quiet.Suppressed());
    CHECK(quiet.SoundScale() < 0.5f && quiet.FlashScale() < 0.3f);
    Weapon sgCap, p9Cap;
    sgCap.Init(&MapCatalogWeaponDef(3), 12);
    sgCap.Attach(&AttachmentCatalogDef(AttachmentId::ExtendedMag));
    CHECK(sgCap.MagCapacity() == 8); // tube: +2, not +10
    p9Cap.Init(&MapCatalogWeaponDef(4), 45);
    p9Cap.Attach(&AttachmentCatalogDef(AttachmentId::ExtendedMag));
    CHECK(p9Cap.MagCapacity() == 20);

    // Viewmodels: shotgun/pistol bases + every attachment overlay.
    for (int id = 0; id < kWeaponCatalogCount; ++id) {
        ViewModel vm = BuildViewModel(id);
        size_t indices = 0;
        for (const auto& part : vm.parts)
            indices += part.mesh.indices.size();
        CHECK(indices > 250);
        for (int att = 0; att < int(AttachmentId::Count); ++att) {
            ViewModel overlay = BuildAttachmentModel(id, att);
            CHECK(!overlay.parts.empty());
        }
    }
    CHECK(BuildViewModel(4).muzzleLocal.x <
          BuildViewModel(3).muzzleLocal.x);

    // Match loot mix: weapons + attachments + crates, all classes.
    MapSession session;
    session.match.botCount = 0;
    session.match.squadBotCount = 0; // legacy solo
    session.match.zoneEnabled = false;
    session.match.lootCount = 30;
    session.match.vehicleCount = 0;
    session.match.dropEnabled = false;
    std::string error;
    CHECK(LoadMapText("test_room", MakeRoomMap(), session.map, error));
    if (!session.loaded()) return;
    session.Spawn();
    CHECK(session.Loot().size() == 30);
    int weapons = 0, attachments = 0, crates = 0;
    bool gunSeen[kWeaponCatalogCount] = {};
    bool attSeen[int(AttachmentId::Count)] = {};
    for (const LootPickup& loot : session.Loot()) {
        if (loot.kind == LootKind::Weapon) {
            ++weapons;
            CHECK(loot.weaponId >= 0 &&
                  loot.weaponId < kWeaponCatalogCount);
            CHECK(loot.mag > 0 && loot.reserve > 0);
            gunSeen[loot.weaponId] = true;
        } else if (loot.kind == LootKind::Attachment) {
            ++attachments;
            attSeen[loot.attachmentId] = true;
        } else ++crates;
    }
    // 6-slot rotation: weapon/attachment/throwable/ammo/heal/gear.
    CHECK(weapons == 5 && attachments == 5 && crates == 20);
    for (bool seen : gunSeen) CHECK(seen);
    int attKinds = 0;
    for (bool seen : attSeen) attKinds += seen ? 1 : 0;
    CHECK(attKinds == 5);
    // Starting signature attachments.
    CHECK(session.WeaponAt(0).Attachment(AttachSlot::Optic) &&
          session.WeaponAt(0).Attachment(AttachSlot::Optic)->id ==
              AttachmentId::RedDot);
    CHECK(session.WeaponAt(1).HasLaser());
    CHECK_NEAR(session.WeaponAt(2).AdsZoom(), 4.0f, 0.01f);

    auto tick = [&](const MapInput& in, int frames) {
        for (int i = 0; i < frames; ++i) session.Tick(in, kDt);
    };
    MapInput idle;
    tick(idle, 40);

    // Ground shotgun: E swaps, grip + ammo travel, AR drops in place.
    const LootPickup* sgLoot = nullptr;
    for (const LootPickup& loot : session.Loot())
        if (loot.kind == LootKind::Weapon && loot.weaponId == 3) {
            sgLoot = &loot;
            break;
        }
    CHECK(sgLoot != nullptr);
    if (!sgLoot) return;
    session.player.s.position = sgLoot->position;
    CHECK(session.NearbyLoot() && session.NearbyLoot()->id == sgLoot->id);
    MapInput use;
    use.interact = true;
    session.Tick(use, kDt);
    CHECK(session.CurrentWeaponId() == 3);
    CHECK(session.CurrentWeapon().def->name == "SG-12");
    CHECK(session.CurrentWeapon().mag == 6);
    CHECK(session.CurrentWeapon().reserve == 18);
    CHECK(session.CurrentWeapon().Attachment(AttachSlot::Grip) !=
          nullptr);
    bool arDropped = false;
    for (const LootPickup& loot : session.Loot())
        if (!loot.taken && loot.kind == LootKind::Weapon &&
            loot.weaponId == 0 &&
            loot.attachments[size_t(AttachSlot::Optic)] ==
                int(AttachmentId::RedDot))
            arDropped = true;
    CHECK(arDropped);
    // F swaps back to the AR.
    session.Tick(idle, kDt);
    MapInput swapF;
    swapF.vehicleToggle = true;
    session.Tick(swapF, kDt);
    CHECK(session.CurrentWeaponId() == 0);
    CHECK(session.CurrentWeapon().mag == 30);
    session.Tick(idle, kDt);

    // Attachment pickup goes to the backpack.
    session.DropGroundAttachment(session.player.s.position,
                                 int(AttachmentId::Suppressor));
    CHECK(session.PickupNearbyLoot());
    CHECK(session.Backpack().size() == 1);
    CHECK(session.GiveAttachment(int(AttachmentId::Scope2x)));
    CHECK(session.GiveAttachment(int(AttachmentId::ExtendedMag)));
    CHECK(session.GiveAttachment(int(AttachmentId::Scope4x)));
    // 4x does not fit the SMG.
    CHECK(!session.AttachFromBackpack(3, 1));
    CHECK(session.Backpack().size() == 4);

    // Tab opens the inventory; combat input is suppressed inside.
    MapInput tab;
    tab.inventoryToggle = true;
    session.Tick(tab, kDt);
    CHECK(session.InventoryOpen());
    CHECK(!session.WeaponVisible());
    const ne::Vec3 posBefore = session.player.s.position;
    const uint32_t shotsBefore = session.ShotsFired();
    MapInput fight;
    fight.moveForward = 1.0f;
    fight.fire = true;
    fight.lookDX = 200.0f;
    tick(fight, 30);
    CHECK(session.ShotsFired() == shotsBefore);
    CHECK((session.player.s.position - posBefore).Length() < 0.05f);
    // Cursor 0 = suppressor: Enter attaches it to the held AR.
    MapInput confirm;
    confirm.inventoryConfirm = true;
    session.Tick(confirm, kDt);
    session.Tick(idle, kDt);
    CHECK(session.CurrentWeapon().Suppressed());
    CHECK(session.Backpack().size() == 3);
    // Next backpack row is the 2x: Enter swaps it for the red dot.
    session.Tick(confirm, kDt);
    session.Tick(idle, kDt);
    CHECK_NEAR(session.CurrentWeapon().AdsZoom(), 2.0f, 0.01f);
    CHECK(session.Backpack()[0] == int(AttachmentId::RedDot));
    // Navigate down to the extended mag and attach: cap 30 -> 40.
    MapInput down;
    down.inventoryDown = true;
    session.Tick(down, kDt);
    session.Tick(idle, kDt);
    CHECK(session.InventoryCursor() == 1);
    session.Tick(confirm, kDt);
    session.Tick(idle, kDt);
    CHECK(session.CurrentWeapon().MagCapacity() == 40);
    // G drops the selected backpack item (red dot) to the ground.
    const size_t lootBefore = session.Loot().size();
    MapInput drop;
    drop.inventoryDrop = true;
    session.Tick(drop, kDt);
    session.Tick(idle, kDt);
    CHECK(session.Loot().size() == lootBefore + 1);
    CHECK(session.Loot().back().kind == LootKind::Attachment);
    // Tab closes; 2x ADS FOV is half the hip FOV.
    session.Tick(tab, kDt);
    CHECK(!session.InventoryOpen());
    tick(idle, 40);
    MapInput ads;
    ads.ads = true;
    tick(ads, 60);
    CHECK_NEAR(session.CurrentFovYDeg(), session.fovYDeg / 2.0f, 1.0f);
    tick(idle, 40);

    // Reload fills the extended mag; detaching returns excess.
    MapInput reload;
    reload.reload = true;
    session.Tick(reload, kDt);
    tick(idle, 180);
    CHECK(session.CurrentWeapon().mag == 40);
    const int reserveBefore = session.CurrentWeapon().reserve;
    CHECK(session.DetachToBackpack(0, AttachSlot::Mag));
    CHECK(session.CurrentWeapon().mag == 30);
    CHECK(session.CurrentWeapon().reserve == reserveBefore + 10);

    // Shotgun + pistol from the ground, fired for real.
    session.Spawn();
    tick(idle, 40);
    session.DropGroundWeapon(session.player.s.position, 3, 6, 12);
    CHECK(session.PickupNearbyLoot());
    CHECK(session.CurrentWeaponId() == 3);
    tick(idle, 40);
    MapInput tap;
    tap.fire = true;
    tap.firePressed = true;
    const uint32_t hits0 = session.HitsLanded();
    session.Tick(tap, kDt);
    CHECK(session.CurrentWeapon().mag == 5);
    CHECK(session.HitsLanded() >= hits0 + 3); // pellet cone on wall
    session.DropGroundWeapon(session.player.s.position, 4, 15, 45);
    CHECK(session.PickupNearbyLoot());
    CHECK(session.CurrentWeapon().def->name == "P9");
    tick(idle, 30);
    const uint32_t shots0 = session.ShotsFired();
    session.Tick(tap, kDt);
    MapInput held;
    held.fire = true;
    tick(held, 20); // semi: held trigger does not refire
    CHECK(session.ShotsFired() == shots0 + 1);
    CHECK(session.CurrentWeapon().mag == 14);

    // Suppressed gunshot sound event carries the quiet volume.
    session.Spawn();
    tick(idle, 40);
    CHECK(session.GiveAttachment(int(AttachmentId::Suppressor)));
    CHECK(session.AttachFromBackpack(0, 0));
    session.DrainSoundEvents();
    session.Tick(tap, kDt);
    bool quietShot = false;
    for (const SoundEvent& e : session.DrainSoundEvents())
        if (e.type == SoundEventType::Gunshot && e.local &&
            e.volume < 0.5f)
            quietShot = true;
    CHECK(quietShot);

    // Shotgun/pistol synth buffers exist.
    ne::audio::SoundBank bank;
    CHECK(!bank.Get(ne::audio::SoundId::GunshotShotgun).samples.empty());
    CHECK(!bank.Get(ne::audio::SoundId::GunshotPistol).samples.empty());
}

static void TestBattleRoyale() {
    using namespace ne::app;
    constexpr float kDt = 1.0f / 60.0f;
    MapSession session;
    session.match.botCount = 0; // zone/loot first, bots after
    session.match.squadBotCount = 0; // legacy solo
    session.match.lootCount = 6;
    session.match.zoneWaitSec = 0.2f;
    session.match.zoneShrinkSec = 2.0f;
    std::string error;
    CHECK(LoadMapText("test_room", MakeRoomMap(), session.map, error));
    if (!session.loaded()) return;
    session.Spawn();
    auto tick = [&](const MapInput& in, int frames) {
        for (int i = 0; i < frames; ++i) session.Tick(in, kDt);
    };
    MapInput idle;

    // Match setup: loot spawned, gamemode records wired.
    CHECK(session.Bots().empty());
    CHECK(session.Loot().size() == 6);
    CHECK(session.PlayersAlive() == 1);
    CHECK(session.Match().phase == ne::game::MatchPhase::Playing);
    CHECK(session.Match().zone.s.radius > 5.0f);
    CHECK(!session.MatchOver());
    // Mannequin / crate / zone geometry builders.
    CHECK(BuildBotMesh().size() >= 5);
    CHECK(!BuildLootCrate().indices.empty());
    CHECK(BuildZoneCylinder().indices.size() == 64 * 6);

    // Zone shrinks after the wait; timer runs.
    const float radius0 = session.Match().zone.s.radius;
    tick(idle, 60); // 1 s: wait 0.2 + shrinking
    CHECK(session.Match().zone.s.shrinking);
    CHECK(session.Match().zone.s.radius < radius0);

    // Loot pickup: stand on a crate, tap E, effect applies.
    const LootPickup* crate = nullptr;
    for (const LootPickup& loot : session.Loot())
        if (!loot.taken) { crate = &loot; break; }
    CHECK(crate != nullptr);
    if (crate) {
        session.player.s.position = crate->position;
        session.player.s.health = 40.0f;
        const int reserve0 = session.CurrentWeapon().reserve;
        CHECK(session.NearbyLoot() != nullptr);
        MapInput use;
        use.interact = true;
        session.Tick(use, kDt);
        CHECK(session.NearbyLoot() == nullptr ||
              session.NearbyLoot()->id != crate->id);
        CHECK(!session.PickupMessage().empty());
        bool taken = false;
        for (const LootPickup& loot : session.Loot())
            if (loot.id == crate->id) taken = loot.taken;
        CHECK(taken);
        // First loot in the rotation is a ground weapon (swap), so
        // accept any real effect: heal/armor/ammo or a gun swap.
        CHECK(session.player.s.health > 40.0f ||
              session.PlayerArmor() > 0.0f ||
              session.CurrentWeapon().reserve >= reserve0 ||
              session.CurrentWeaponId() != 0 ||
              session.Consumables().TotalThrowables() > 1);
    }

    // Bots spawn inside the room, alive, gamemode-wired.
    session.match.botCount = 3;
    session.match.squadBotCount = 0; // legacy solo
    session.match.zoneEnabled = false;
    session.Spawn();
    CHECK(session.Bots().size() == 3);
    CHECK(session.PlayersAlive() == 4);
    for (const Bot& bot : session.Bots()) {
        CHECK(bot.alive);
        CHECK(bot.health == 100.0f);
        CHECK(std::fabs(bot.position.x) < 7.0f);
        CHECK(std::fabs(bot.position.y) < 7.0f);
        CHECK(bot.position.z < 1.0f); // on the floor, not the roof
    }

    // Shooting a bot: aim at the nearest and fire until a hit lands.
    tick(idle, 40); // draw timer
    // Teleport via const_cast-free path: bots move on their own, so
    // instead aim at the nearest bot and fire until a hit lands.
    // (Deterministic seed; bot may strafe, so allow several seconds
    // and re-aim every frame.)
    const float botHealth0 = session.Bots()[0].health +
                             session.Bots()[1].health +
                             session.Bots()[2].health;
    bool damaged = false;
    for (int frame = 0; frame < 60 * 8 && !damaged; ++frame) {
        const Bot* target = nullptr;
        float best = 1e9f;
        for (const Bot& bot : session.Bots()) {
            if (!bot.alive) continue;
            float d = (bot.position - session.player.s.position).Length();
            if (d < best) { best = d; target = &bot; }
        }
        if (!target) break;
        ne::Vec3 to = target->Chest() - session.Eye();
        float wantYaw = ne::RadToDeg(std::atan2(to.y, to.x));
        float wantPitch = ne::RadToDeg(
            std::atan2(to.z, std::sqrt(to.x * to.x + to.y * to.y)));
        MapInput aim;
        aim.lookDX = (wantYaw - session.YawDeg()) /
                     session.mouseSensitivityDeg;
        aim.lookDY = (session.PitchDeg() - wantPitch) /
                     session.mouseSensitivityDeg;
        aim.ads = true;
        aim.fire = frame > 30; // settle ADS first
        session.Tick(aim, kDt);
        float total = 0.0f;
        for (const Bot& bot : session.Bots()) total += bot.health;
        damaged = total < botHealth0 - 1.0f;
        if (!session.player.s.alive) break; // bots may win the duel
    }
    CHECK(damaged || !session.player.s.alive);

    // Bots acquire + fire: fresh match, idle player takes damage
    // (or a bot at least shoots) within a few seconds in the room.
    session.match.zoneEnabled = false; // isolate bot damage
    session.Spawn();
    const float hp0 = session.player.s.health;
    uint32_t botShots = 0;
    for (int frame = 0; frame < 60 * 10; ++frame) {
        session.Tick(idle, kDt);
        botShots = 0;
        for (const Bot& bot : session.Bots()) botShots += bot.shotsFired;
        if (session.player.s.health < hp0 - 1.0f) break;
    }
    CHECK(botShots > 0);
    CHECK(session.player.s.health < hp0 ||
          session.PlayerArmor() < 50.0f || botShots > 10);

    // Zone damage: tiny wait/shrink, player pinned outside final
    // circle takes damage / dies to zone.
    session.match.zoneEnabled = true;
    session.match.botCount = 0;
    session.match.squadBotCount = 0; // legacy solo
    session.match.lootCount = 0;
    session.match.zoneWaitSec = 0.05f;
    session.match.zoneShrinkSec = 0.5f;
    session.match.zonePhases = 3;
    session.Spawn();
    CHECK(session.PlayersAlive() == 1);
    // Move to a corner, farFollow from wherever the circle ends.
    session.player.s.position = {-6.0f, -6.0f, 0.05f};
    bool hurt = false;
    for (int frame = 0; frame < 60 * 20; ++frame) {
        // Keep the player pinned in the corner.
        session.player.s.position.x = -6.0f;
        session.player.s.position.y = -6.0f;
        session.Tick(idle, kDt);
        if (session.player.s.health < 99.0f || !session.player.s.alive) {
            hurt = true;
            break;
        }
        if (session.Match().zone.s.radius < 2.0f &&
            !session.PlayerOutsideZone())
            break; // circle landed on the corner; nothing to prove
    }
    CHECK(hurt || session.Match().zone.s.radius < 2.0f);
    CHECK(session.Match().zone.s.phase >= 1);
}

static void TestSynthAudio() {
    using namespace ne::audio;
    SoundBank bank;
    for (int i = 0; i < (int)SoundId::Count; ++i) {
        const SoundBuffer& buf = bank.Get((SoundId)i);
        CHECK(buf.sampleRate == 48000);
        CHECK(buf.DurationSec() > 0.02f);
        if (buf.loop) { // rain/wind beds loop seamlessly: the
            // wrap step is no bigger than a normal adjacent step
            CHECK(buf.DurationSec() > 3.0f);
            float maxStep = 0.0f;
            for (size_t j = 1; j < buf.samples.size(); ++j)
                maxStep = std::max(
                    maxStep,
                    std::fabs(buf.samples[j] - buf.samples[j - 1]));
            CHECK(std::fabs(buf.samples.front() -
                            buf.samples.back()) <= maxStep);
        } else {
            CHECK(buf.DurationSec() < 3.0f); // thunder rumbles on
        }
        float peak = 0.0f, energy = 0.0f;
        for (float v : buf.samples) {
            peak = std::max(peak, std::fabs(v));
            energy += v * v;
        }
        CHECK(peak > 0.1f);   // audible
        CHECK(peak <= 0.96f); // never clips
        CHECK(energy > 0.0f);
        CHECK(SoundName((SoundId)i) != nullptr);
    }
    // Distinct characters: sniper tail longer than SMG, click shortest.
    CHECK(bank.Get(SoundId::GunshotSniper).DurationSec() >
          bank.Get(SoundId::GunshotSMG).DurationSec());
    CHECK(bank.Get(SoundId::UiClick).DurationSec() < 0.15f);
    CHECK(bank.Get(SoundId::ZoneWarning).DurationSec() > 0.5f);

    // Mixer: UI click renders non-silent stereo, then decays to idle.
    Mixer mixer;
    mixer.Play(&bank.Get(SoundId::UiClick), Bus::Ui, {}, 1.0f, 1.0f, false);
    float out[4800 * 2];
    mixer.Mix(out, 4800);
    float peak = 0.0f;
    for (float v : out) peak = std::max(peak, std::fabs(v));
    CHECK(peak > 0.05f);
    CHECK(peak <= 1.0f);

    // Engine: silent fallback off-Windows still accepts voices.
    AudioEngine audio;
    CHECK(audio.Init());
    CHECK(audio.backendName() != nullptr);
    audio.SetVolumes(0.9f, 0.7f, 0.9f, 1.0f, 0.8f);
    audio.SetListener({0, 0, 1.6f}, {1, 0, 0}, {0, 0, 1});
    CHECK(audio.PlayUi(SoundId::UiClick) != 0);
    CHECK(audio.PlayGunshot(0, {0, 0, 1.6f}, true) != 0);
    CHECK(audio.PlayGunshot(-1, {10, 0, 1.6f}, false) != 0);
    // Weather loop voice: start, ride volume, stop.
    const uint32_t rainVoice =
        audio.PlayLoop(SoundId::RainLoop, Bus::Ambience, 0.4f);
    CHECK(rainVoice != 0);
    CHECK(audio.VoicePlaying(rainVoice));
    audio.SetVoiceVolume(rainVoice, 0.8f);
    audio.StopVoice(rainVoice);
    CHECK(!audio.VoicePlaying(rainVoice));
    audio.Shutdown();
}

static void TestSettingsProfile() {
    using namespace engine::lobby;
    // Settings <-> Config round-trip with clamping.
    ne::Config cfg;
    cfg.Set("input.mouseSensitivity", "5.0"); // out of range -> clamp
    cfg.Set("input.invertX", "1");
    // input.invertY omitted: default remains false.
    cfg.Set("game.fov", "95");
    cfg.Set("audio.masterVolume", "0.5");
    cfg.Set("window.fullscreen", "1");
    cfg.Set("render.quality", "3");
    ne::app::Settings settings;
    settings.Load(cfg);
    CHECK_NEAR(settings.mouseSensitivity, 1.0f, 1e-4f);
    CHECK(settings.invertX);
    CHECK(!settings.invertY);
    CHECK_NEAR(settings.fov, 95.0f, 1e-4f);
    CHECK_NEAR(settings.masterVolume, 0.5f, 1e-4f);
    CHECK(settings.fullscreen);
    CHECK(settings.quality == 3);
    CHECK(settings.MsaaSamples() >= 4);
    settings.fov = 88.0f;
    settings.invertY = true;
    settings.Store(cfg);
    CHECK(cfg.Get("input.invertX") == "1");
    CHECK(cfg.Get("input.invertY") == "1");
    ne::app::Settings reloaded;
    reloaded.Load(cfg);
    CHECK_NEAR(reloaded.fov, 88.0f, 1e-4f);
    CHECK(reloaded.invertX);
    CHECK(reloaded.invertY);
    CHECK(reloaded.fullscreen);

    // Settings screen: +/- buttons change values + fire the event.
    ItemCatalog catalog;
    Lobby::Events events;
    int settingsEvents = 0;
    events.onSettingsChanged = [&](const LobbySettings&) { ++settingsEvents; };
    Lobby lobby(catalog, events);
    lobby.show(Screen::Settings);
    auto ui = lobby.buildUi();
    CHECK(ui != nullptr);
    auto fovUp = ui->find("set_fov_up");
    CHECK(fovUp != nullptr);
    const float fovBefore = lobby.settings().fov;
    if (fovUp && fovUp->onClick) fovUp->onClick(*fovUp);
    CHECK_NEAR(lobby.settings().fov, fovBefore + 1.0f, 1e-4f);
    CHECK(settingsEvents == 1);
    auto fsToggle = lobby.buildUi()->find("set_fullscreen");
    CHECK(fsToggle != nullptr);
    if (fsToggle && fsToggle->onClick) fsToggle->onClick(*fsToggle);
    CHECK(lobby.settings().fullscreen);
    CHECK(settingsEvents == 2);

    // Profile save/load round-trip.
    auto addDef = [&](const char* id, Slot slot) {
        ItemDef def;
        def.id = id; def.name = id; def.slot = slot;
        catalog.add(def);
    };
    addDef("head_test", Slot::Head);
    addDef("torso_test", Slot::Torso);
    Lobby saved(catalog);
    saved.profile().name = "Charles The Great";
    saved.profile().level = 42;
    saved.profile().xp = 640;
    saved.profile().title = "Chicken Dinner";
    std::uint64_t headUid = saved.inventory().add("head_test");
    saved.inventory().add("torso_test");
    saved.inventory().grant("bp", 12500);
    saved.inventory().grant("gcoin", 450);
    CHECK(saved.equip(headUid));
    const char* path = "/tmp/ne_test_profile.txt";
    CHECK(ne::app::SaveProfile(path, saved));

    Lobby loaded(catalog);
    std::string error;
    CHECK(ne::app::LoadProfile(path, loaded, &error));
    CHECK(loaded.profile().name == "Charles The Great");
    CHECK(loaded.profile().level == 42);
    CHECK(loaded.profile().xp == 640);
    CHECK(loaded.profile().title == "Chicken Dinner");
    CHECK(loaded.inventory().owns("head_test"));
    CHECK(loaded.inventory().owns("torso_test"));
    CHECK(loaded.inventory().currency("bp") == 12500);
    CHECK(loaded.inventory().currency("gcoin") == 450);
    const ItemDef* equipped = loaded.inventory().equippedDef(Slot::Head);
    CHECK(equipped != nullptr && equipped->id == "head_test");
    CHECK(loaded.party().local() != nullptr);
    if (loaded.party().local()) {
        CHECK(loaded.party().local()->name == "Charles The Great");
        CHECK(loaded.party().local()->level == 42);
    }
    // Missing profile is an error, not a crash.
    Lobby untouched(catalog);
    CHECK(!ne::app::LoadProfile("/tmp/ne_no_such_profile.txt", untouched,
                                 &error));
    CHECK(!error.empty());
}


static void TestGraphicsQuality() {
    using namespace engine::lobby;
    // Preset table: monotonic shadow/SSAO/resolution, derived values.
    ne::GraphicsQuality g;
    g.ApplyPreset(0); // Low
    CHECK(g.preset == 0 && g.shadowQuality == 1 && g.ssao == 0);
    CHECK(!g.bloom && !g.motionBlur);
    CHECK_NEAR(g.resolutionScale, 0.75f, 1e-4f);
    CHECK(g.ShadowMapSize() == 512 && g.ShadowPcfRadius() == 0);
    CHECK(g.MsaaSamples() == 1 && !g.SsaoEnabled());
    CHECK(g.RenderWidth(1920) == 1440 && g.RenderHeight(1080) == 810);
    g.ApplyPreset(1); // Medium
    CHECK(g.ShadowMapSize() == 1024 && g.ShadowPcfRadius() == 1);
    CHECK(g.SsaoEnabled() && g.SsaoSamples() == 8 && g.bloom);
    g.ApplyPreset(2); // High (default)
    CHECK(g.ShadowMapSize() == 2048 && g.ShadowPcfRadius() == 2);
    CHECK_NEAR(g.resolutionScale, 1.0f, 1e-4f);
    CHECK(g.MsaaSamples() == 4 && !g.motionBlur);
    g.ApplyPreset(3); // Ultra
    CHECK(g.ShadowMapSize() == 4096 && g.ssao == 2);
    CHECK(g.SsaoSamples() == 16 && g.motionBlur && g.MsaaSamples() == 8);
    CHECK(g.MatchesPreset(3) && !g.MatchesPreset(2));
    // Preset apply preserves the F4 overlay pref; individual edit
    // marks Custom without changing the edited value.
    g.showFrameStats = true;
    g.ApplyPreset(0);
    CHECK(g.showFrameStats);
    g.shadowQuality = 0; // shadows off
    g.MarkCustom();
    CHECK(g.preset == 4 && !g.ShadowsEnabled());
    CHECK(g.ShadowMapSize() == 0 && g.ShadowStrength() == 0.0f);
    CHECK(std::string(ne::GraphicsPresetName(4)) == "Custom");
    CHECK(std::string(ne::ShadowQualityName(0)) == "Off");
    CHECK(std::string(ne::SsaoName(1)) == "Lite");
    // Clamping: out-of-range + NaN reset to defaults, tiny render size.
    g.preset = 99; g.shadowQuality = -3; g.ssao = 7;
    g.resolutionScale = std::nan("");
    g.bloomIntensity = 5.0f; g.motionBlurStrength = -1.0f;
    g.ClampAll();
    CHECK(g.preset == 4 && g.shadowQuality == 0 && g.ssao == 2);
    CHECK_NEAR(g.resolutionScale, 1.0f, 1e-4f);
    CHECK_NEAR(g.bloomIntensity, 1.0f, 1e-4f);
    CHECK_NEAR(g.motionBlurStrength, 0.0f, 1e-4f);
    g.resolutionScale = 0.5f;
    CHECK(g.RenderWidth(20) == 16); // floor, never degenerate
    CHECK(g.RenderWidth(0) == 16);

    // Settings persistence: preset-only config seeds the table;
    // individual keys override and drift becomes Custom.
    {
        ne::Config cfg;
        cfg.Set("render.quality", "0");
        ne::app::Settings st;
        st.Load(cfg);
        CHECK(st.quality == 0 && st.graphics.shadowQuality == 1);
        CHECK(!st.graphics.bloom);
        CHECK_NEAR(st.graphics.resolutionScale, 0.75f, 1e-4f);
    }
    {
        ne::Config cfg;
        cfg.Set("render.quality", "2");       // claims High...
        cfg.Set("render.shadowQuality", "4"); // ...but Ultra shadows
        cfg.Set("render.motionBlur", "1");
        cfg.Set("render.resolutionScale", "1.25");
        cfg.Set("render.showFrameStats", "1");
        cfg.Set("game.fov", "90");
        ne::app::Settings st;
        st.Load(cfg);
        CHECK(st.quality == 4); // drift detected -> Custom
        CHECK(st.graphics.shadowQuality == 4 && st.graphics.motionBlur);
        CHECK_NEAR(st.graphics.resolutionScale, 1.25f, 1e-4f);
        CHECK(st.graphics.showFrameStats);
        CHECK_NEAR(st.fov, 90.0f, 1e-4f);
        st.Store(cfg);
        ne::app::Settings re;
        re.Load(cfg);
        CHECK(re.quality == 4 && re.graphics == st.graphics);
        CHECK(cfg.Get("render.shadowQuality") == "4");
        CHECK(cfg.Get("render.showFrameStats") == "1");
    }
    {
        ne::app::Settings st;
        st.ApplyQualityPreset(3);
        CHECK(st.quality == 3 && st.graphics.preset == 3);
        CHECK(st.MsaaSamples() == 8);
        CHECK(std::string(st.QualityName()) == "Ultra");
    }

    // Settings screen rows: preset applies the table, individual
    // rows mark Custom, toggles flip, every edit fires the event.
    {
        ItemCatalog catalog;
        Lobby::Events events;
        int ev = 0;
        events.onSettingsChanged = [&](const LobbySettings&) { ++ev; };
        Lobby lobby(catalog, events);
        lobby.show(Screen::Settings);
        auto click = [&](const char* id) {
            auto node = lobby.buildUi()->find(id);
            CHECK(node != nullptr);
            if (node && node->onClick) node->onClick(*node);
        };
        click("set_quality_up"); // High -> Ultra, whole table live
        CHECK(lobby.settings().quality == 3);
        CHECK(lobby.settings().graphics.shadowQuality == 4);
        CHECK(lobby.settings().graphics.motionBlur);
        click("set_shadow_down"); // Ultra -> High shadows = Custom
        CHECK(lobby.settings().quality == 4);
        CHECK(lobby.settings().graphics.shadowQuality == 3);
        click("set_ssao_down");
        CHECK(lobby.settings().graphics.ssao == 1);
        click("set_bloom"); // toggle off
        CHECK(!lobby.settings().graphics.bloom);
        click("set_motionBlur");
        CHECK(!lobby.settings().graphics.motionBlur);
        const float resBefore = lobby.settings().graphics.resolutionScale;
        click("set_resScale_up");
        CHECK_NEAR(lobby.settings().graphics.resolutionScale,
                   resBefore + 0.05f, 1e-4f);
        click("set_bloomIntensity_up");
        click("set_motionBlurStrength_down");
        click("set_frameStats"); // pref: does not disturb Custom
        CHECK(lobby.settings().graphics.showFrameStats);
        CHECK(lobby.settings().quality == 4);
        CHECK(ev == 9);
        // FOV row still live-edits alongside graphics.
        const float fovBefore = lobby.settings().fov;
        click("set_fov_up");
        CHECK_NEAR(lobby.settings().fov, fovBefore + 1.0f, 1e-4f);
        // Preset row escapes Custom in both directions.
        click("set_quality_down");
        CHECK(lobby.settings().quality == 3);
        lobby.settings(); // (state readback only)
    }

    // Frame stats: averages, percentiles, 1% low, overlay lines.
    {
        ne::FrameStatsTracker t;
        CHECK(t.SampleCount() == 0 && t.Fps() == 0.0f);
        t.Push(0.0f); t.Push(-1.0f); t.Push(std::nan(""));
        CHECK(t.SampleCount() == 0); // junk ignored
        for (int i = 0; i < 99; ++i) t.Push(1.0f / 60.0f, 100, 500000, 7);
        t.Push(0.1f, 120, 600000, 9); // one 100ms hitch
        CHECK(t.SampleCount() == 100);
        CHECK(t.Last().drawCalls == 120 && t.Last().culled == 9);
        CHECK_NEAR(t.PercentileMs(50.0f), 1000.0f / 60.0f, 0.2f);
        CHECK(t.P99Ms() > 1000.0f / 60.0f);  // hitch in the tail
        CHECK(t.OnePercentLowFps() < 20.0f);
        CHECK(t.AvgFps() > 50.0f && t.AvgFps() < 60.0f);
        CHECK_NEAR(t.WorstMs(), 100.0f, 0.1f);
        auto bars = t.GraphBars(60);
        CHECK(bars.size() == 60);
        CHECK(bars.back() > 1.0f);           // hitch bar last, capped
        auto lines = t.Lines("RES 1920X1080 @100% HIGH");
        CHECK(lines.size() == 4);
        CHECK(lines[0].rfind("FPS ", 0) == 0);
        CHECK(lines[1].find("1% LOW") != std::string::npos);
        CHECK(lines[2].find("DRAW 120") != std::string::npos);
        CHECK(lines[3].find("1920X1080") != std::string::npos);
        // Overlay quads: hidden = empty, visible = panel+text+graph.
        CHECK(ne::app::FrameStatsQuads(t, "X").empty());
        t.Toggle();
        CHECK(t.visible);
        auto quads = ne::app::FrameStatsQuads(t, "RES 1920X1080 @100% HIGH");
        CHECK(quads.size() > 100); // panel + glyphs + 60 bars
        for (const auto& q : quads) CHECK(q.w > 0 && q.h > 0);
        // Ring wraps: old samples fall out of the window.
        for (int i = 0; i < 300; ++i) t.Push(1.0f / 120.0f);
        CHECK(t.SampleCount() == ne::FrameStatsTracker::kCapacity);
        CHECK_NEAR(t.AvgMs(), 1000.0f / 120.0f, 0.2f);
        CHECK(t.OnePercentLowFps() > 100.0f); // hitch aged out
    }
}

static void TestCosmeticsShopEmotes() {
    using namespace engine::lobby;
    // Rarity colours: distinct, and shop sorting is rarity-first.
    CHECK(rarityColor(Rarity::Common) != rarityColor(Rarity::Mythic));
    CHECK(rarityColor(Rarity::Epic) != rarityColor(Rarity::Legendary));

    ItemCatalog catalog;
    auto add = [&](const char* id, Slot slot, Rarity rarity,
                   std::uint32_t color, int style, int price = 0,
                   const char* currency = "bp", int emote = 0) {
        ItemDef def;
        def.id = id; def.name = id; def.slot = slot; def.rarity = rarity;
        def.color = color; def.accentColor = 0xf2a007; def.style = style;
        def.price = price; def.currency = currency; def.emote = emote;
        catalog.add(def);
    };
    add("head_cap", Slot::Head, Rarity::Common, 0x6b7a52, 0);
    add("head_crown", Slot::Head, Rarity::Legendary, 0xd4af37, 3, 420,
        "gcoin");
    add("torso_vest", Slot::Torso, Rarity::Epic, 0x525c40, 1);
    add("torso_coat", Slot::Torso, Rarity::Legendary, 0x7a1f24, 2, 9800);
    add("legs_cargo", Slot::Legs, Rarity::Common, 0x454a38, 0);
    add("pack_medic", Slot::Backpack, Rarity::Rare, 0xe8e8e8, 1, 3600);
    add("emote_wave", Slot::Emote, Rarity::Common, 0, 0, 0, "bp",
        (int)EmoteKind::Wave);
    add("emote_dance", Slot::Emote, Rarity::Epic, 0, 0, 7500, "bp",
        (int)EmoteKind::Dance);
    add("emote_sit", Slot::Emote, Rarity::Rare, 0, 0, 2800, "bp",
        (int)EmoteKind::Sit);

    Lobby lobby(catalog);
    auto& inv = lobby.inventory();
    inv.add("head_cap"); inv.add("torso_vest"); inv.add("legs_cargo");
    inv.add("emote_wave");
    inv.grant("bp", 10000);
    inv.grant("gcoin", 450);

    // Look resolution: defaults, then equipped overrides.
    CosmeticLook look = lobby.look();
    CHECK(look.helmetStyle == 1 && look.outfitStyle == 1);
    for (const auto& item : inv.all()) lobby.equip(item.uid);
    look = lobby.look();
    CHECK(look.helmet == 0x6b7a52 && look.helmetStyle == 0);
    CHECK(look.torso == 0x525c40 && look.legs == 0x454a38);
    CHECK(lobby.showcase().look.helmetStyle == 0);
    CHECK(lobby.equippedEmoteKind() == EmoteKind::Wave);

    // Shop rules: offers priced only, rarity first.
    auto offers = shopOffers(catalog);
    CHECK(offers.size() == 5);
    CHECK(offers[0]->rarity == Rarity::Legendary);
    // Buy: spends, adds, equips.
    CHECK(lobby.buy("pack_medic") == BuyResult::Ok);
    CHECK(inv.currency("bp") == 6400);
    CHECK(inv.owns("pack_medic"));
    CHECK(inv.equippedDef(Slot::Backpack) != nullptr &&
          inv.equippedDef(Slot::Backpack)->id == "pack_medic");
    CHECK(lobby.look().backpackStyle == 1);
    CHECK(!lobby.shopMessage().empty());
    // Already owned / not for sale / unknown: no spend.
    CHECK(lobby.buy("pack_medic") == BuyResult::AlreadyOwned);
    CHECK(lobby.buy("head_cap") == BuyResult::NotForSale);
    CHECK(lobby.buy("nope") == BuyResult::UnknownItem);
    CHECK(inv.currency("bp") == 6400);
    // Cant afford: no spend, not owned.
    CHECK(lobby.buy("torso_coat") == BuyResult::CantAfford);
    CHECK(inv.currency("bp") == 6400 && !inv.owns("torso_coat"));
    // Premium currency path.
    CHECK(lobby.buy("head_crown") == BuyResult::Ok);
    CHECK(inv.currency("gcoin") == 30);
    CHECK(lobby.look().helmetStyle == 3);

    // Emotes: owned only, equip previews, wave ends by itself.
    CHECK(lobby.playEmote(EmoteKind::Wave));
    CHECK(lobby.emote().active());
    CHECK(!lobby.playEmote(EmoteKind::Dance)); // not owned yet
    lobby.update(3.0);
    CHECK(!lobby.emote().active());
    CHECK(lobby.buy("emote_dance") == BuyResult::CantAfford);
    inv.grant("bp", 5000);
    CHECK(lobby.buy("emote_dance") == BuyResult::Ok);
    CHECK(lobby.emote().kind == EmoteKind::Dance); // purchase previews
    CHECK(lobby.equippedEmoteKind() == EmoteKind::Dance);
    lobby.stopEmote();
    EmoteState sit;
    sit.play(EmoteKind::Sit);
    CHECK(sit.tick(30.0f) && sit.active()); // sit holds
    EmoteState dance;
    dance.play(EmoteKind::Dance);
    CHECK(dance.tick(1.0f));
    CHECK(!dance.tick(10.0f) && !dance.active());

    // Mannequin pose offsets.
    MannequinPose wave = mannequinPose(EmoteKind::Wave, 1.0f);
    CHECK(wave.armRDeg < -80.0f && wave.hideGun);
    MannequinPose dancePose = mannequinPose(EmoteKind::Dance, 0.4f);
    CHECK(dancePose.bob > 0.0f && dancePose.armLDeg < -40.0f);
    MannequinPose sitPose = mannequinPose(EmoteKind::Sit, 1.0f);
    CHECK(sitPose.drop > 0.4f && sitPose.legsDeg < -70.0f);
    MannequinPose walk = mannequinPose(EmoteKind::None, 0.0f, 1.57f);
    CHECK(walk.bob > 0.03f && !walk.hideGun);

    // Bot/remote looks: deterministic + varied.
    CHECK(lookForSeed(42).torso == lookForSeed(42).torso);
    bool varied = false;
    for (std::uint32_t seed = 1; seed < 40; ++seed)
        if (lookForSeed(seed).torso != lookForSeed(0).torso) varied = true;
    CHECK(varied);
    CHECK(emoteForSeed(7) != EmoteKind::None);

    // Presets: save current, change outfit, re-apply restores.
    CHECK(lobby.savePreset(0, "Gold"));
    CHECK(lobby.activePreset() == 0);
    CHECK(!lobby.savePreset(kPresetSlots));
    for (const auto& item : inv.all())
        if (item.defId == "head_cap") lobby.equip(item.uid);
    CHECK(lobby.look().helmetStyle == 0);
    CHECK(lobby.applyPreset(0));
    CHECK(lobby.look().helmetStyle == 3);
    CHECK(lobby.equippedEmoteKind() == EmoteKind::Dance);
    CHECK(!lobby.applyPreset(1)); // empty
    CHECK(lobby.clearPreset(0));
    CHECK(lobby.presets()[0].empty());
    CHECK(lobby.savePreset(2, "Saved Look"));

    // Customize + Shop screens build and their buttons work.
    lobby.show(Screen::Customize);
    auto customizeUi = lobby.buildUi();
    CHECK(customizeUi->find("customize_grid") != nullptr);
    CHECK(customizeUi->find("emote_Wave") != nullptr);
    CHECK(customizeUi->find("preset_save_0") != nullptr);
    auto saveBtn = customizeUi->find("preset_save_0");
    if (saveBtn && saveBtn->onClick) saveBtn->onClick(*saveBtn);
    CHECK(!lobby.presets()[0].empty());
    lobby.show(Screen::Shop);
    auto shopUi = lobby.buildUi();
    CHECK(shopUi->find("shop_torso_coat") != nullptr);
    CHECK(shopUi->find("shop_balances") != nullptr);
    lobby.back();
    CHECK(lobby.screen() == Screen::Showcase);

    // Profile round-trip: presets + active + equipped emote survive.
    const char* path = "/tmp/ne_test_cosmetics_profile.txt";
    CHECK(ne::app::SaveProfile(path, lobby));
    Lobby loaded(catalog);
    std::string error;
    CHECK(ne::app::LoadProfile(path, loaded, &error));
    CHECK(loaded.presets().size() == (size_t)kPresetSlots);
    CHECK(!loaded.presets()[0].empty());
    CHECK(loaded.presets()[2].name == "Saved Look");
    CHECK(loaded.activePreset() == 0);
    CHECK(loaded.equippedEmoteKind() == EmoteKind::Dance);
    CHECK(loaded.look().helmetStyle == 3);
    CHECK(loaded.applyPreset(2));

    // Procedural mannequin: articulated parts + style variants.
    using namespace ne::app;
    auto base = BuildBotMesh(CosmeticLook{});
    bool hasArm = false, hasLegs = false, hasGun = false;
    for (const BotPart& part : base) {
        CHECK(!part.mesh.indices.empty());
        if (part.kind == BotPartKind::ArmR) {
            hasArm = true;
            CHECK_NEAR(part.pivot.z, 1.42f, 0.01f);
        }
        if (part.kind == BotPartKind::Legs) hasLegs = true;
        if (part.kind == BotPartKind::Gun) hasGun = true;
    }
    CHECK(hasArm && hasLegs && hasGun);
    auto boundsOf = [](const std::vector<BotPart>& parts,
                       BotPartKind kind) {
        ne::Bounds b{{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
        for (const BotPart& part : parts) {
            if (part.kind != kind) continue;
            b.mins.x = std::min(b.mins.x, part.mesh.bounds.mins.x);
            b.mins.y = std::min(b.mins.y, part.mesh.bounds.mins.y);
            b.mins.z = std::min(b.mins.z, part.mesh.bounds.mins.z);
            b.maxs.x = std::max(b.maxs.x, part.mesh.bounds.maxs.x);
            b.maxs.y = std::max(b.maxs.y, part.mesh.bounds.maxs.y);
            b.maxs.z = std::max(b.maxs.z, part.mesh.bounds.maxs.z);
        }
        return b;
    };
    CosmeticLook dragon; dragon.backpackStyle = 2;
    CosmeticLook medic; medic.backpackStyle = 1;
    CHECK(boundsOf(BuildBotMesh(dragon), BotPartKind::Backpack).maxs.y >
          boundsOf(BuildBotMesh(medic), BotPartKind::Backpack).maxs.y +
              0.1f); // wings are wider
    CosmeticLook coat; coat.outfitStyle = 2;
    CosmeticLook jacket; jacket.outfitStyle = 0;
    CHECK(boundsOf(BuildBotMesh(coat), BotPartKind::Outfit).mins.z <
          boundsOf(BuildBotMesh(jacket), BotPartKind::Outfit).mins.z -
              0.1f); // coat skirt hangs lower
    CosmeticLook crown; crown.helmetStyle = 3;
    CosmeticLook cap; cap.helmetStyle = 0;
    CHECK(boundsOf(BuildBotMesh(crown), BotPartKind::Helmet).maxs.z >
          boundsOf(BuildBotMesh(cap), BotPartKind::Helmet).maxs.z);

    // Showcase cosmetic meshes: every style builds geometry.
    for (int i = 0; i < 5; ++i) {
        CHECK(!BuildHelmetMesh(i).indices.empty());
        CHECK(!BuildHelmetAccentMesh(i).indices.empty());
    }
    for (int i = 0; i < 4; ++i) {
        CHECK(!BuildBackpackMesh(i).indices.empty());
        CHECK(!BuildBackpackAccentMesh(i).indices.empty());
        CHECK(!BuildOutfitMesh(i).indices.empty());
        CHECK(!BuildOutfitAccentMesh(i).indices.empty());
    }

    // Bone lookup is case-insensitive (zones: "j_spine4", code:
    // "J_Spine4"); exact match put the lobby head at the feet.
    {
        ne::Skeleton s;
        int root = s.AddBone("tag_origin", -1, {{0, 0, 0}, {}, {1, 1, 1}});
        int pelvis = s.AddBone("j_pelvis", root, {{0, 0, 100}, {}, {1, 1, 1}});
        int spine4 = s.AddBone("j_spine4", pelvis, {{0, 0, 55}, {}, {1, 1, 1}});
        s.FinalizeBindPose();
        CHECK(s.Find("J_Spine4") == spine4);
        CHECK(s.Find("J_SPINE4") == spine4);
        ne::Pose pose; pose.ResetToBind(s); pose.Evaluate(s);
        // Composed bind chain: neck at 155cm, not root (0,0,0).
        CHECK_NEAR(pose.BoneWorldPosition(s, "J_Spine4").z, 155.0f, 0.01f);
    }

    // Skeletal emote clips move the right bones.
    ne::Skeleton skel = ne::MakeHumanoidSkeleton();
    auto boneAt = [&](const ne::AnimClip& clip, float t,
                      const char* bone) {
        ne::Pose pose;
        ne::SampleClip(clip, skel, t, pose);
        pose.Evaluate(skel);
        return pose.BoneWorldPosition(skel, bone);
    };
    ne::AnimClip waveClip = MakeEmoteClip(skel, EmoteKind::Wave);
    CHECK(waveClip.duration > 2.0f && !waveClip.loop);
    CHECK(boneAt(waveClip, 1.0f, "j_wrist_ri").z >
          boneAt(waveClip, 0.0f, "j_wrist_ri").z + 20.0f);
    ne::AnimClip sitClip = MakeEmoteClip(skel, EmoteKind::Sit);
    CHECK(boneAt(sitClip, 1.0f, "j_pelvis").z <
          boneAt(sitClip, 0.0f, "j_pelvis").z - 30.0f);
    CHECK(boneAt(sitClip, 1.0f, "j_ankle_le").x >
          boneAt(sitClip, 0.0f, "j_ankle_le").x + 20.0f);
    ne::AnimClip danceClip = MakeEmoteClip(skel, EmoteKind::Dance);
    CHECK(danceClip.loop);
    CHECK(std::fabs(boneAt(danceClip, 0.0f, "j_pelvis").y -
                    boneAt(danceClip, 0.5f, "j_pelvis").y) > 3.0f);

    // CoD4 bots: character loads in metres for the map (cm in the
    // lobby); height sanity is scale-relative, run clip is opt-in
    // data with procedural fallback when absent.
    CHECK(CharacterHeightPlausible(180.0f, 2.54f));   // lobby cm
    CHECK(CharacterHeightPlausible(1.80f, 0.0254f));  // in-game m
    CHECK(!CharacterHeightPlausible(180.0f, 0.0254f));
    CHECK(!CharacterHeightPlausible(1.80f, 2.54f));
    CHECK(!CharacterHeightPlausible(0.0f, 0.0254f));
    {
        CharacterLoadDesc desc;
        CHECK(!desc.runName.empty());
        LoadedCharacter placeholder = MakePlaceholderCharacter();
        CHECK(!placeholder.fromFastfile);
        CHECK(!placeholder.hasRunAnim);
        CHECK(placeholder.run.tracks.empty());
        CHECK(placeholder.hasHead);
    }
    {
        // Retail DObj method (KisakCOD xanim_calc.cpp
        // DObjCalcAnim + dobj_skel.cpp CalcSkelNonRootBones):
        // clear rotTrans, accumulate categories, unmapped bones
        // get model bind quat, non-root trans = parent *
        // (animTrans + modelTrans), root trans absolute.
        ne::Skeleton skel;
        skel.codRetail = true;
        skel.AddBone("tag_origin", -1, {{0, 0, 0}, {}, {1, 1, 1}});
        skel.bones[0].isRoot = true;
        ne::Transform spineBind; spineBind.position = {0, 0, 50};
        skel.AddBone("j_spine4", 0, spineBind);
        ne::Transform headBind; headBind.position = {0, 0, 40};
        skel.AddBone("j_head", 1, headBind);
        ne::Transform armBind;
        armBind.position = {0, 20, 0};
        armBind.rotation = ne::Quat::AxisAngle({1, 0, 0}, 90.0f);
        skel.AddBone("j_shoulder_le", 1, armBind); // absent from anim
        skel.models.push_back({0, 4, 1, -1});
        skel.FinalizeBindPose();
        ne::assets::AnimData anim;
        anim.name = "casual_stand_idle"; anim.frameRate = 30;
        anim.frameCount = 30; anim.looped = true;
        auto addTrack = [&](const char* bone, int rotCat, int transCat,
                            ne::assets::Vec3 pos) {
            ne::assets::AnimBoneTrack track;
            track.boneName = bone;
            track.rotCategory = rotCat;
            track.transCategory = transCat;
            if (transCat >= 5 && transCat < 8)
                track.posKeys.push_back({0.0f, pos});
            if (rotCat > 0)
                track.rotKeys.push_back({0.0f, {0, 0, 0, 1}});
            anim.tracks.push_back(track);
        };
        addTrack("tag_origin", 0, 7, {0, 0, 10}); // root absolute
        addTrack("j_spine4", 0, 8, {});           // cat8 zero offset
        addTrack("j_head", 4, 7, {0, 0, 2});      // offset on model
        addTrack("j_missing", 4, 7, {9, 9, 9});   // animToModel 127
        ne::AnimClip clip = ConvertCodAnim(anim, skel, 1.0f);
        CHECK(clip.codRetail);
        ne::Pose pose;
        ne::SampleClip(clip, skel, 0.0f, pose);
        pose.Evaluate(skel);
        CHECK(std::fabs(pose.BoneWorldPosition(skel, "j_head").z -
                        102.0f) < 0.01f);
        // Absent arm: DObjCalcAnim post-pass bind quat, NOT
        // identity (identity exploded Charles's arms).
        int arm = skel.Find("j_shoulder_le");
        CHECK(arm >= 0 && !pose.retailAnim[size_t(arm)].mapped);
        CHECK(std::fabs(pose.retailAnim[size_t(arm)].mat.quat[0] -
                        armBind.rotation.x) < 0.001f);
        CHECK(std::fabs(pose.retailAnim[size_t(arm)].mat.quat[3] -
                        armBind.rotation.w) < 0.001f);
        // Cat 0 accumulation: quat.w += weightScale from cleared 0.
        CHECK(std::fabs(pose.retailAnim[1].mat.quat[3] - 1.0f) < 0.001f);
        CHECK(pose.retailAnim[1].mat.transWeight > 0.0f); // cat 8
        std::string report = CodRetailPoseReport(clip, skel);
        CHECK(report.find("j_shoulder_le[m0") != std::string::npos);
        CHECK(report.find("j_spine4[m1 r0 t8") != std::string::npos);
    }
    {
        // Mapped bone with no rotation category: accumulated quat
        // stays zero -> CalcSkel sets w=1 identity. Root-with-
        // parent (head submodel) + duplicate meld + hidePartBits.
        ne::Skeleton skel;
        skel.codRetail = true;
        skel.AddBone("tag_origin", -1, {{0, 0, 0}, {}, {1, 1, 1}});
        skel.bones[0].isRoot = true;
        ne::Transform spineBind;
        spineBind.position = {0, 0, 100};
        spineBind.rotation = ne::Quat::AxisAngle({0, 0, 1}, 90.0f);
        skel.AddBone("j_spine4", 0, spineBind);
        // Head submodel root attached at j_spine4, child offset +X
        // in head space (rotated to +Y by spine yaw).
        skel.AddBone("j_head_root", 1, {{0, 0, 0}, {}, {1, 1, 1}});
        skel.bones[2].isRoot = true;
        skel.bones[2].modelIndex = 1;
        skel.bones[2].modelParent = 1;
        skel.AddBone("j_head", 2, {{10, 0, 5}, {}, {1, 1, 1}});
        skel.bones[3].modelIndex = 1;
        // Duplicate of spine (melded model).
        skel.AddBone("j_spine4_dup", 1, {{0, 0, 0}, {}, {1, 1, 1}});
        skel.bones[4].duplicateOf = 1;
        skel.bones[4].modelIndex = 2;
        skel.models.push_back({0, 2, 1, -1});
        skel.models.push_back({2, 2, 1, 1});
        skel.models.push_back({4, 1, 0, -1});
        ne::Skeleton::SetPartBit(skel.hidePartBits, 3);
        skel.FinalizeBindPose();
        ne::assets::AnimData anim;
        anim.name = "idle"; anim.frameRate = 30;
        anim.frameCount = 30; anim.looped = true;
        ne::assets::AnimBoneTrack spine;
        spine.boneName = "j_spine4";
        spine.rotCategory = -1; // mapped, no rotation category
        spine.transCategory = 8;
        anim.tracks.push_back(spine);
        ne::AnimClip clip = ConvertCodAnim(anim, skel, 1.0f);
        ne::Pose pose;
        ne::SampleClip(clip, skel, 0.0f, pose);
        pose.Evaluate(skel);
        // Spine anim quat identity (mapped, cleared), world at
        // model trans; head root follows spine, head child hidden
        // via hidePartBits keeps cleared zero mat.
        CHECK(std::fabs(pose.retailAnim[1].mat.quat[3]) < 0.001f);
        CHECK(std::fabs(pose.retailWorld[1].quat[3] - 1.0f) < 0.001f);
        CHECK(std::fabs(pose.BoneWorldPosition(skel, "j_head_root").z -
                        100.0f) < 0.01f);
        CHECK(std::fabs(pose.retailWorld[3].trans[0]) < 0.001f &&
              std::fabs(pose.retailWorld[3].trans[2]) < 0.001f);
        // Duplicate copies source world mat exactly.
        CHECK(std::fabs(pose.retailWorld[4].trans[2] - 100.0f) < 0.01f);
        CHECK(std::fabs(pose.retailWorld[4].quat[3] -
                        pose.retailWorld[1].quat[3]) < 0.001f);
    }
    {
        // Quat order: QuatMultiplyEquals(parent,child) KisakCOD
        // com_math.cpp:2395 = Hamilton parent*child (cross-term
        // signs), but trans rotation is
        // MatrixTransformVectorQuatTrans (axis^T), NOT standard
        // Quat::Rotate -- Rotate displaced spine/clavicle/wrist
        // in Charles's idle (spine z105 vs bind 131). Bind pose
        // must reproduce composed bind world (10,10,0).
        ne::Skeleton skel;
        skel.codRetail = true;
        skel.AddBone("tag_origin", -1, {{0, 0, 0}, {}, {1, 1, 1}});
        skel.bones[0].isRoot = true;
        ne::Transform parentBind;
        parentBind.rotation = ne::Quat::AxisAngle({0, 0, 1}, 90.0f);
        skel.AddBone("j_spine4", 0, parentBind);
        ne::Transform childBind;
        childBind.position = {10, 0, 0};
        childBind.rotation = ne::Quat::AxisAngle({1, 0, 0}, 90.0f);
        skel.AddBone("j_clavicle_le", 1, childBind);
        skel.AddBone("j_wrist_le", 2, {{0, 0, 10}, {}, {1, 1, 1}});
        // Head submodel bone: baseMat is model-local (identity),
        // inverseBind must not fold in the spine attach (z=100
        // parent chain would give translation -100).
        skel.AddBone("j_head", 1, {{0, 0, 0}, {}, {1, 1, 1}});
        skel.bones[4].isRoot = true;
        skel.bones[4].modelIndex = 1;
        skel.bones[4].modelParent = 1;
        skel.bones[4].baseWorld = ne::Mat4::Identity();
        skel.bones[4].hasBaseWorld = true;
        skel.models.push_back({0, 4, 1, -1});
        skel.models.push_back({4, 1, 1, 1});
        skel.FinalizeBindPose();
        CHECK(std::fabs(skel.bones[4].inverseBind.m[3][2]) < 0.01f);
        ne::assets::AnimData anim;
        anim.name = "idle"; anim.frameRate = 30;
        anim.frameCount = 30; anim.looped = true;
        ne::AnimClip clip = ConvertCodAnim(anim, skel, 1.0f);
        ne::Pose pose;
        ne::SampleClip(clip, skel, 0.0f, pose);
        pose.Evaluate(skel);
        ne::Vec3 wrist = pose.BoneWorldPosition(skel, "j_wrist_le");
        CHECK(std::fabs(wrist.x - 10.0f) < 0.1f);
        CHECK(std::fabs(wrist.y - 10.0f) < 0.1f);
        CHECK(std::fabs(wrist.z) < 0.1f);
        std::string report = CodRetailPoseReport(clip, skel);
        CHECK(report.find("bindVsIdle0:") != std::string::npos);
        CHECK(report.find("j_wrist_le bind") != std::string::npos);
    }
    {
        // Verbatim KisakCOD pose math (cod_pose_math.h):
        // known quat axis, QuatMultiplyEquals order, and
        // skinning identity at bind pose from axis/trans only.
        const float s45 = 0.70710678f;
        ne::cod::DObjAnimMat z90{};
        z90.quat[0] = 0; z90.quat[1] = 0;
        z90.quat[2] = s45; z90.quat[3] = s45;
        z90.trans[0] = 1; z90.trans[1] = 2; z90.trans[2] = 3;
        z90.transWeight = 2.0f;
        float axis[3][3];
        ne::cod::ConvertQuatToMat(&z90, axis);
        // ConvertQuatToMat z90: axis[0]=(0,1,0), axis[1]=(-1,0,0).
        CHECK_NEAR(axis[0][0], 0.0f, 0.001f);
        CHECK_NEAR(axis[0][1], 1.0f, 0.001f);
        CHECK_NEAR(axis[1][0], -1.0f, 0.001f);
        CHECK_NEAR(axis[1][1], 0.0f, 0.001f);
        CHECK_NEAR(axis[2][2], 1.0f, 0.001f);
        float v[3] = {10, 0, 0};
        ne::cod::MatrixTransformVectorQuatTransEquals(&z90, v);
        CHECK_NEAR(v[0], 1.0f, 0.001f);
        CHECK_NEAR(v[1], 12.0f, 0.001f);
        CHECK_NEAR(v[2], 3.0f, 0.001f);
        // Non-unit quat: transWeight=2/|q|^2 must give same axis
        // (normalising first would too, dropping it would not).
        ne::cod::DObjAnimMat z90big = z90;
        z90big.quat[2] = 2 * s45; z90big.quat[3] = 2 * s45;
        z90big.transWeight = 2.0f / 4.0f;
        float axisBig[3][3];
        ne::cod::ConvertQuatToMat(&z90big, axisBig);
        CHECK_NEAR(axisBig[0][1], 1.0f, 0.001f);
        CHECK_NEAR(axisBig[1][0], -1.0f, 0.001f);
        // QuatMultiplyEquals(parent z90, child x90) verbatim.
        float child[4] = {s45, 0, 0, s45};
        ne::cod::QuatMultiplyEquals(z90.quat, child);
        CHECK_NEAR(child[0], 0.5f, 0.001f);
        CHECK_NEAR(child[1], 0.5f, 0.001f);
        CHECK_NEAR(child[2], 0.5f, 0.001f);
        CHECK_NEAR(child[3], 0.5f, 0.001f);
        // Bind reproduction + skinning identity: baseMat is the
        // world bind, empty retail clip = DObjCalcBaseSkel.
        ne::Skeleton skel;
        skel.codRetail = true;
        skel.AddBone("tag_origin", -1, {{0, 0, 0}, {}, {1, 1, 1}});
        skel.bones[0].isRoot = true;
        ne::Transform spineBind;
        spineBind.position = {0, 0, 50};
        spineBind.rotation = ne::Quat::AxisAngle({0, 0, 1}, 90.0f);
        skel.AddBone("j_spine4", 0, spineBind);
        skel.AddBone("j_wrist_le", 1, {{10, 0, 0}, {}, {1, 1, 1}});
        skel.models.push_back({0, 3, 1, -1});
        // baseMat: root identity; spine z90 at (0,0,50);
        // wrist z90 at (0,10,50) (bind world).
        auto setBase = [&](int i, float qz, float qw,
                           float tx, float ty, float tz) {
            ne::Bone& b = skel.bones[size_t(i)];
            b.baseMat.quat[0] = 0; b.baseMat.quat[1] = 0;
            b.baseMat.quat[2] = qz; b.baseMat.quat[3] = qw;
            b.baseMat.trans[0] = tx; b.baseMat.trans[1] = ty;
            b.baseMat.trans[2] = tz;
            b.baseMat.transWeight = 2.0f;
            b.hasBaseMat = true;
        };
        setBase(0, 0, 1, 0, 0, 0);
        setBase(1, s45, s45, 0, 0, 50);
        setBase(2, s45, s45, 0, 10, 50);
        skel.FinalizeBindPose();
        ne::AnimClip clip;
        clip.codRetail = true;
        clip.duration = 1.0f;
        ne::Pose pose;
        ne::SampleClip(clip, skel, 0.0f, pose);
        pose.Evaluate(skel);
        ne::Vec3 wrist = pose.BoneWorldPosition(skel, "j_wrist_le");
        CHECK_NEAR(wrist.x, 0.0f, 0.01f);
        CHECK_NEAR(wrist.y, 10.0f, 0.01f);
        CHECK_NEAR(wrist.z, 50.0f, 0.01f);
        for (size_t i = 0; i < 3; ++i) {
            for (int a = 0; a < 3; ++a)
                for (int b = 0; b < 3; ++b)
                    CHECK_NEAR(pose.skinning[i].m[a][b],
                               a == b ? 1.0f : 0.0f, 0.001f);
            CHECK_NEAR(pose.skinning[i].m[3][0], 0.0f, 0.001f);
            CHECK_NEAR(pose.skinning[i].m[3][1], 0.0f, 0.001f);
            CHECK_NEAR(pose.skinning[i].m[3][2], 0.0f, 0.001f);
        }
        std::string report = CodRetailPoseReport(clip, skel);
        CHECK(report.find("bindVsIdle0:") != std::string::npos);
        CHECK(report.find("j_wrist_le bind 0 10 50 idle 0 10 50") !=
              std::string::npos);
    }
    {
        // Sway clip remains placeholder-only; it composes with
        // non-identity bind quats instead of replacing them.
        ne::Skeleton skel;
        skel.AddBone("tag_origin", -1, {{0, 0, 0}, {}, {1, 1, 1}});
        ne::Transform shoulderBind;
        shoulderBind.position = {-8, 20, 144};
        shoulderBind.rotation =
            ne::Quat::AxisAngle({0, 0, 1}, 80.0f);
        skel.AddBone("j_shoulder_le", 0, shoulderBind);
        skel.FinalizeBindPose();
        ne::AnimClip sway = MakeIdleSwayClip(skel);
        CHECK(!sway.codRetail);
        ne::Pose pose;
        ne::SampleClip(sway, skel, 0.0f, pose);
        int arm = skel.Find("j_shoulder_le");
        CHECK(arm >= 0);
        CHECK(pose.local[size_t(arm)].rotation.z > 0.6f);
    }

    // In-match: player emote (T), third-person camera, cancel on move;
    // bots spawn wearing deterministic outfits.
    MapSession session;
    session.match.botCount = 4;
    session.match.squadBotCount = 0; // legacy solo
    session.match.zoneEnabled = false;
    session.match.lootCount = 0;
    session.match.vehicleCount = 0;
    session.match.dropEnabled = false;
    CHECK(LoadMapText("test_room", MakeRoomMap(), session.map, error));
    if (!session.loaded()) return;
    CosmeticLook playerLook;
    playerLook.torso = 0x7a1f24;
    playerLook.outfitStyle = 2;
    session.SetPlayerCosmetics(playerLook, EmoteKind::Sit);
    session.Spawn();
    CHECK(session.Bots().size() == 4);
    bool botLooksVaried = false;
    for (const Bot& bot : session.Bots()) {
        CHECK(bot.emoteCooldown > 0.0f);
        if (bot.look.torso != session.Bots()[0].look.torso)
            botLooksVaried = true;
    }
    CHECK(botLooksVaried);
    CHECK(session.PlayerLook().torso == 0x7a1f24);
    CHECK(session.WeaponVisible());
    MapInput emoteKey;
    emoteKey.emoteToggle = true;
    session.Tick(emoteKey, 1.0f / 60.0f);
    CHECK(session.PlayerEmoting());
    CHECK(session.PlayerEmote().kind == EmoteKind::Sit);
    CHECK(!session.WeaponVisible());
    session.Tick(MapInput{}, 1.0f / 60.0f);
    float camDist =
        (session.CameraEye() - session.player.s.position).Length();
    CHECK(camDist > 2.5f); // pulled back to see the emote
    MapInput move;
    move.moveForward = 1.0f;
    session.Tick(move, 1.0f / 60.0f);
    CHECK(!session.PlayerEmoting()); // movement cancels
    CHECK(session.TogglePlayerEmote());
    CHECK(session.TogglePlayerEmote() == false); // toggle off
    CHECK(!session.PlayerEmoting());
}

static void TestSoundEvents() {
    using namespace ne::app;
    constexpr float kDt = 1.0f / 60.0f;
    MapSession session;
    session.match.botCount = 0;
    session.match.squadBotCount = 0; // legacy solo
    session.match.zoneEnabled = false;
    session.match.lootCount = 0;
    std::string error;
    CHECK(LoadMapText("test_room", MakeRoomMap(), session.map, error));
    if (!session.loaded()) return;
    session.Spawn();
    CHECK(session.DrainSoundEvents().empty());
    auto countType = [](const std::vector<SoundEvent>& events,
                        SoundEventType type) {
        int n = 0;
        for (auto& e : events) if (e.type == type) ++n;
        return n;
    };
    MapInput idle;
    for (int i = 0; i < 40; ++i) session.Tick(idle, kDt); // draw gun
    session.DrainSoundEvents();

    // Fire -> gunshot cue; reload -> reload cue.
    MapInput fire;
    fire.fire = true;
    for (int i = 0; i < 10; ++i) session.Tick(fire, kDt);
    auto events = session.DrainSoundEvents();
    CHECK(countType(events, SoundEventType::Gunshot) >= 1);
    MapInput reload;
    reload.reload = true;
    session.Tick(reload, kDt);
    events = session.DrainSoundEvents();
    CHECK(countType(events, SoundEventType::Reload) == 1);

    // Weapon switch cue.
    MapInput swap;
    swap.weaponSlot = 1;
    session.Tick(swap, kDt);
    events = session.DrainSoundEvents();
    CHECK(countType(events, SoundEventType::WeaponSwitch) == 1);

    // Walking emits footsteps by distance.
    session.Spawn();
    MapInput walk;
    walk.moveForward = 1.0f;
    for (int i = 0; i < 180; ++i) session.Tick(walk, kDt);
    events = session.DrainSoundEvents();
    CHECK(countType(events, SoundEventType::Footstep) >= 1);
}


static void TestNetSerialization() {
    using namespace ne;
    // Input round-trip (quantised).
    game::PlayerInput in;
    in.tick = 4242; in.moveForward = 1.0f; in.moveRight = -0.5f;
    in.yawDeg = 123.0f; in.pitchDeg = -30.0f;
    in.jump = true; in.fire = true; in.leanRight = true;
    net::BitWriter w; net::WriteInput(w, in);
    net::BitReader r{w.data.data(), w.data.size()};
    game::PlayerInput out = net::ReadInput(r);
    CHECK(r.ok);
    CHECK(out.tick == 4242);
    CHECK_NEAR(out.moveForward, 1.0f, 0.01f);
    CHECK_NEAR(out.moveRight, -0.5f, 0.01f);
    CHECK_NEAR(out.yawDeg, 123.0f, 0.05f);
    CHECK_NEAR(out.pitchDeg, -30.0f, 0.05f);
    CHECK(out.jump && out.fire && out.leanRight && !out.sprint);

    // Snapshot full + delta round-trip.
    net::Snapshot snap;
    snap.tick = 100; snap.lastInputTick = 99;
    net::EntityState e;
    e.id = 7; e.position = {10.5f, -20.25f, 3.0f};
    e.yawDeg = 45; e.pitchDeg = 10; e.health = 73; e.alive = true;
    e.weaponId = 2; e.stance = 1; e.moveState = 2;
    snap.entities.push_back(e);
    e.id = 8; e.position = {-100, 50, 0}; e.health = 100;
    snap.entities.push_back(e);
    net::BitWriter w2; net::WriteSnapshot(w2, snap, nullptr);
    net::BitReader r2{w2.data.data(), w2.data.size()};
    net::Snapshot decoded;
    CHECK(net::ReadSnapshot(r2, decoded, nullptr));
    CHECK(decoded.tick == 100 && decoded.entities.size() == 2);
    CHECK_NEAR(decoded.entities[0].position.x, 10.5f, 0.05f);
    CHECK_NEAR(decoded.entities[0].position.y, -20.25f, 0.05f);
    CHECK_NEAR(decoded.entities[0].health, 73.0f, 1.0f);
    CHECK(decoded.entities[0].weaponId == 2);
    // Delta: only entity 7 moves; entity 8 unchanged marker.
    net::Snapshot snap2 = snap;
    snap2.tick = 103;
    snap2.entities[0].position.x += 5.0f;
    snap2.entities[0].pitchDeg = 20.0f; // pitch-only change must send
    net::BitWriter w3; net::WriteSnapshot(w3, snap2, &snap);
    CHECK(w3.data.size() < w2.data.size());
    net::BitReader r3{w3.data.data(), w3.data.size()};
    net::Snapshot decoded2;
    CHECK(net::ReadSnapshot(r3, decoded2, &snap));
    CHECK_NEAR(decoded2.entities[0].position.x, 15.5f, 0.05f);
    CHECK_NEAR(decoded2.entities[0].pitchDeg, 20.0f, 0.5f);
    CHECK_NEAR(decoded2.entities[1].position.x, -100.0f, 0.05f);
    // Delta against wrong baseline is rejected.
    net::Snapshot wrong = snap; wrong.tick = 55;
    net::BitReader r4{w3.data.data(), w3.data.size()};
    net::Snapshot decoded3;
    CHECK(!net::ReadSnapshot(r4, decoded3, &wrong));

    // Interpolator: midpoint between two snapshots.
    net::Interpolator interp;
    interp.renderDelaySec = 0.0f;
    interp.Push(snap);
    interp.Push(snap2);
    net::EntityState mid;
    CHECK(interp.Sample(7, 101.5f / 60.0f, 60.0f, mid));
    CHECK_NEAR(mid.position.x, 13.0f, 0.1f);
    CHECK(!interp.Sample(999, 101.5f / 60.0f, 60.0f, mid));

    // Address parsing (no sockets: sandbox may block UDP).
    net::Address addr;
    CHECK(net::Address::Parse("127.0.0.1", 27960, addr));
    CHECK(addr.port == 27960);
    CHECK(addr.ToString().find("127.0.0.1") != std::string::npos);
    CHECK(net::Address::Parse("localhost", 1234, addr));
    CHECK(!net::Address::Parse("999.999.999.999", 1, addr));
    CHECK(net::kDefaultPort == 27960);
}

static void TestTerrain() {
    using namespace ne;
    game::TerrainParams tp;
    tp.seed = 1337; tp.sizeMeters = 400.0f; tp.resolution = 129;
    game::TerrainMap tm = game::BuildTerrainMap(tp);
    CHECK(tm.valid());
    const game::Terrain& t = *tm.terrain;
    game::TerrainStats stats = t.Stats();
    CHECK(stats.landFraction > 0.15f && stats.landFraction < 0.95f);
    CHECK(stats.maxHeight > 5.0f);
    // Island: corners underwater, somewhere near centre is land.
    CHECK(t.IsUnderwater(-195.0f, -195.0f));
    CHECK(t.IsUnderwater(195.0f, 195.0f));
    CHECK(tm.zone.radius > 50.0f && tm.zone.radius <= 200.0f);
    CHECK(t.HeightAt(tm.zone.center.x, tm.zone.center.y) > 0.0f);
    // Normal is unit, mostly up on gentle ground.
    Vec3 n = t.NormalAt(tm.spawnPoints[0].x, tm.spawnPoints[0].y);
    CHECK_NEAR(n.Length(), 1.0f, 0.01f);
    CHECK(n.z > 0.5f);
    // Deterministic: same seed, same heights. (Raw terrain vs
    // raw: tm.terrain has town pads flattened into it.)
    auto t2 = game::Terrain::Create(tp);
    auto t3 = game::Terrain::Create(tp);
    CHECK(t2 && t2->valid() && t3 && t3->valid());
    CHECK_NEAR(t2->HeightAt(10, 20), t3->HeightAt(10, 20), 1e-6f);
    // Raycast straight down onto the island hits the surface.
    Vec3 c = tm.zone.center;
    physics::Hit hit = t.RaycastTerrain({c.x, c.y, c.z + 100.0f},
                                        {0, 0, -1}, 300.0f);
    CHECK(hit.hit);
    CHECK_NEAR(hit.point.z, t.HeightAt(c.x, c.y), 0.25f);
    // Props: scattered, none underwater.
    CHECK(!tm.props.empty());
    bool propsDry = true;
    for (const auto& prop : tm.props)
        if (prop.position.z < -0.5f) propsDry = false;
    CHECK(propsDry);
    // Spawns + loot on land.
    CHECK(tm.spawnPoints.size() >= 8);
    bool spawnsDry = true;
    for (const Vec3& p : tm.spawnPoints)
        if (p.z < 0.0f) spawnsDry = false;
    CHECK(spawnsDry);
    CHECK(!tm.lootPoints.empty());
    bool lootDry = true;
    for (const Vec3& p : tm.lootPoints)
        if (p.z < -0.1f) lootDry = false;
    CHECK(lootDry);
    // Surfaces carry geometry.
    size_t tris = 0;
    for (const auto& surf : tm.surfaces) tris += surf.TriangleCount();
    CHECK(tris > 1000);

    // Physics: player walks on the heightfield and stays grounded.
    app::LoadedMap map = game::ToLoadedMap(tm);
    CHECK(map.valid());
    CHECK(!map.surfaces.empty());
    float ground = map.world.GroundHeight(
        {c.x, c.y, c.z + 50.0f}, 0.0f, 200.0f);
    CHECK_NEAR(ground, t.HeightAt(c.x, c.y), 0.5f);
    game::PlayerController player;
    Vec3 spawn = tm.spawnPoints[0];
    player.Spawn(spawn + Vec3{0, 0, 0.1f}, tm.spawnYawDeg);
    game::PlayerInput walk;
    walk.moveForward = 1.0f;
    walk.yawDeg = tm.spawnYawDeg;
    // 1 s uphill from spawn (longer walks hit the 50-degree slope
    // limit and slide, which is the physics working as designed).
    for (int i = 0; i < 60; ++i)
        player.Step(walk, 1.0f / 60.0f, &map.world);
    float expected = t.HeightAt(player.s.position.x,
                                player.s.position.y);
    CHECK(player.s.grounded);
    CHECK_NEAR(player.s.position.z, expected, 0.6f);
    CHECK((player.s.position - spawn).Length() > 2.0f); // moved

    // MapSession on terrain: match starts, bots/loot placed.
    app::MapSession session;
    session.map = game::ToLoadedMap(tm);
    session.match.botCount = 4;
    session.match.squadBotCount = 0; // legacy solo
    session.match.lootCount = 6;
    session.match.hasZoneSeed = true;
    session.match.zoneCenter = tm.zone.center;
    session.match.zoneRadius = tm.zone.radius;
    session.match.spawnPoints = tm.spawnPoints;
    session.match.lootPoints = tm.lootPoints;
    session.Spawn();
    CHECK(session.Bots().size() == 4);
    CHECK(session.Loot().size() == 6);
    bool botsDry = true;
    for (const auto& bot : session.Bots())
        if (bot.position.z < -0.5f) botsDry = false;
    CHECK(botsDry);
    CHECK_NEAR(session.Match().zone.s.radius, tm.zone.radius, 1.0f);
    // Remote players: set, hitbox, authoritative snap.
    app::RemotePlayer remote;
    remote.id = 5; remote.name = "FRIEND";
    remote.position = session.player.s.position + Vec3{5, 0, 0};
    remote.health = 80;
    session.SetRemotePlayers({remote});
    CHECK(session.RemotePlayers().size() == 1);
    physics::Hit rh = session.map.world.Raycast(
        {session.Eye(), Vec3{1, 0, 0}, 50.0f});
    CHECK(rh.hit && rh.entity == 10005u);
    float corr = session.ApplyAuthoritative(
        session.player.s.position + Vec3{10, 0, 0}, {}, 55.0f, true);
    CHECK(corr > 9.0f);
    CHECK_NEAR(session.player.s.health, 55.0f, 0.01f);
}


static void TestBuildings() {
    using namespace ne;
    game::TerrainParams tp;
    tp.seed = 1337; tp.sizeMeters = 400.0f; tp.resolution = 129;
    game::TerrainMap tm = game::BuildTerrainMap(tp);
    CHECK(tm.valid());
    const game::BuildingSet& bs = tm.buildings;
    // Towns on flat land, houses in clusters, markers + indoor loot.
    CHECK(bs.towns.size() >= 2);
    CHECK(bs.buildings.size() >= 8);
    CHECK(tm.minimapMarkers.size() ==
          bs.towns.size() + bs.buildings.size());
    bool townLabels = true, markersInBounds = true;
    for (const game::MinimapMarker& m : tm.minimapMarkers) {
        if (m.kind == game::MinimapMarkerKind::Town && m.label.empty())
            townLabels = false;
        if (m.position.x < tm.bounds.mins.x ||
            m.position.x > tm.bounds.maxs.x ||
            m.position.y < tm.bounds.mins.y ||
            m.position.y > tm.bounds.maxs.y)
            markersInBounds = false;
    }
    CHECK(townLabels);
    CHECK(markersInBounds);
    for (const game::Town& town : bs.towns) {
        CHECK(town.buildingCount >= 3);
        CHECK(town.center.z > 0.9f); // dry pad above water
        // Pad is flat where the houses stand.
        CHECK_NEAR(tm.terrain->HeightAt(town.center.x, town.center.y),
                   town.center.z, 0.6f);
    }
    int compounds = 0, crates = 0, barrels = 0, twoStorey = 0;
    for (const game::Building& b : bs.buildings) {
        compounds += b.compound ? 1 : 0;
        twoStorey += b.floors >= 2 ? 1 : 0;
        CHECK(b.lootCount >= 2);
        CHECK(b.bounds.maxs.z > b.center.z + 2.5f);
    }
    for (const game::BuildingProp& p : bs.props) {
        crates += p.kind == game::BuildingPropKind::Crate ? 1 : 0;
        barrels += p.kind == game::BuildingPropKind::Barrel ? 1 : 0;
    }
    CHECK(compounds >= 1);
    CHECK(crates >= 8);
    CHECK(barrels >= 4);
    CHECK(twoStorey >= 1);
    CHECK(bs.collisionBrushes > int(bs.buildings.size()) * 20);
    // Indoor loot really is inside its building, on a floor.
    CHECK(tm.buildingLootPoints.size() == bs.loot.size());
    CHECK(bs.loot.size() >= bs.buildings.size() * 2);
    bool lootInside = true, lootUpstairs = false, lootRoof = false;
    for (const game::BuildingLootPoint& lp : bs.loot) {
        const game::Building& b = bs.buildings[size_t(lp.buildingIndex)];
        if (!b.ContainsXZ(lp.position, 0.01f)) lootInside = false;
        float expectZ = b.center.z +
                        (lp.floor == 2
                             ? b.floorHeight * float(b.floors) + 0.25f
                             : b.floorHeight * float(lp.floor));
        if (std::fabs(lp.position.z - expectZ) > 0.05f)
            lootInside = false;
        lootUpstairs = lootUpstairs || lp.floor == 1;
        lootRoof = lootRoof || lp.floor == 2;
    }
    CHECK(lootInside);
    CHECK(lootUpstairs);
    CHECK(lootRoof);
    // Building geometry merged into surfaces; props/spawns/outdoor
    // loot kept out of houses.
    bool buildingSurface = false;
    for (const auto& surf : tm.surfaces)
        if (surf.materialName.rfind("buildings/", 0) == 0 &&
            !surf.indices.empty())
            buildingSurface = true;
    CHECK(buildingSurface);
    bool propsClear = true;
    for (const auto& prop : tm.props)
        if (game::PointInBuilding(bs, prop.position, 0.4f, false))
            propsClear = false;
    CHECK(propsClear);
    bool spawnsClear = true, outdoorClear = true;
    for (const Vec3& p : tm.spawnPoints)
        if (game::PointInBuilding(bs, p, 0.0f, true)) spawnsClear = false;
    for (const Vec3& p : tm.lootPoints)
        if (game::PointInBuilding(bs, p, 0.0f, false))
            outdoorClear = false;
    CHECK(spawnsClear);
    CHECK(outdoorClear);

    // Deterministic: same seed, same towns/buildings.
    game::TerrainMap tm2 = game::BuildTerrainMap(tp);
    CHECK(tm2.buildings.towns.size() == bs.towns.size());
    CHECK(tm2.buildings.buildings.size() == bs.buildings.size());
    if (!bs.towns.empty() && !tm2.buildings.towns.empty())
        CHECK_NEAR(tm2.buildings.towns[0].center.x,
                   bs.towns[0].center.x, 0.01f);
    // Config semantics: townCount 0 = off, 1 = one town.
    game::TerrainMapOptions off;
    off.buildings.townCount = 0;
    off.buildings.enabled = false;
    game::TerrainMap tmOff = game::BuildTerrainMap(tp, {}, off);
    CHECK(tmOff.buildings.empty());
    CHECK(tmOff.buildingLootPoints.empty());
    CHECK(tmOff.minimapMarkers.empty());
    game::TerrainMapOptions one;
    one.buildings.townCount = 1;
    game::TerrainMap tmOne = game::BuildTerrainMap(tp, {}, one);
    CHECK(tmOne.buildings.towns.size() == 1);
    CHECK(!tmOne.buildings.buildings.empty());

    // Walk helper: player controller against the real world.
    auto walk = [&](Vec3 start, float yawDeg, float seconds) {
        game::PlayerController player;
        player.Spawn(start, yawDeg);
        game::PlayerInput in;
        in.moveForward = 1.0f;
        in.yawDeg = yawDeg;
        int steps = int(seconds * 60.0f);
        for (int i = 0; i < steps; ++i)
            player.Step(in, 1.0f / 60.0f, &tm.world);
        return player;
    };

    // Door opening is real: walk from the street through the gate
    // (compound preferred) and the front door into the house.
    const game::Building* doorHouse = nullptr;
    for (const game::Building& b : bs.buildings)
        if (b.compound && b.kind != game::BuildingKind::Warehouse)
            doorHouse = &b;
    if (!doorHouse) doorHouse = &bs.buildings[0];
    {
        float outYaw = DegToRad(doorHouse->doorYawDeg);
        Vec3 outward{std::cos(outYaw), std::sin(outYaw), 0};
        Vec3 start = doorHouse->doorPosition + outward * 5.5f;
        start.z = tm.terrain->HeightAt(start.x, start.y) + 0.05f;
        auto player = walk(start, doorHouse->doorYawDeg + 180.0f, 3.5f);
        CHECK(doorHouse->ContainsXZ(player.s.position, -0.3f, false));
        CHECK_NEAR(player.s.position.z, doorHouse->center.z, 0.45f);
    }
    // Wall blocks, window opening passes (raycast scan of the
    // front facade at window height, excluding the door).
    {
        const game::Building* house = nullptr;
        for (const game::Building& b : bs.buildings)
            if (b.width >= 8.4f && !b.compound &&
                b.kind != game::BuildingKind::Warehouse)
                house = &b;
        CHECK(house != nullptr);
        if (house) {
            float hw = house->width * 0.5f, hd = house->depth * 0.5f;
            Vec3 dir = house->ToWorld({0, 1, 0}) - house->center;
            dir.z = 0;
            dir = dir.Normalized();
            auto rayAt = [&](float localX, float localZ) {
                Vec3 origin = house->ToWorld({localX, -hd - 6.0f, localZ});
                return tm.world.Raycast({origin, dir, 40.0f},
                                        physics::Layer::World);
            };
            physics::Hit wall = rayAt(-hw + 0.45f, 1.5f);
            CHECK(wall.hit && wall.dist > 5.4f && wall.dist < 6.6f);
            int windowPasses = 0;
            Vec3 doorLocal = house->ToLocal(house->doorPosition);
            for (float x = -hw + 0.6f; x <= hw - 0.6f; x += 0.25f) {
                if (std::fabs(x - doorLocal.x) < 1.0f) continue;
                physics::Hit h = rayAt(x, 1.55f);
                if (!h.hit || h.dist > 6.35f) ++windowPasses;
            }
            CHECK(windowPasses >= 2); // a window hole, not a texture
            // Sill below the window still blocks.
            physics::Hit sill = rayAt(doorLocal.x + 2.7f, 0.5f);
            CHECK(sill.hit && sill.dist < 7.2f);
        }
    }
    // Interior stairs: ground -> second floor along the back wall.
    for (const game::Building& b : bs.buildings) {
        if (b.floors < 2) continue;
        float hw = b.width * 0.5f, hd = b.depth * 0.5f;
        Vec3 start = b.ToWorld({-hw + 1.3f, hd - 0.85f, 0.05f});
        auto player = walk(start, b.yawDeg, 4.0f); // local +X
        CHECK(player.s.position.z > b.center.z + b.floorHeight - 0.6f);
        break;
    }
    // Exterior stairs: flat-roof house, ground -> roof.
    for (const game::Building& b : bs.buildings) {
        if (b.kind != game::BuildingKind::House ||
            b.roof != game::RoofKind::Flat)
            continue;
        float hw = b.width * 0.5f, hd = b.depth * 0.5f;
        Vec3 start = b.ToWorld({hw + 0.85f, -hd + 0.1f, -0.13f});
        // Up the side flight (local +Y) to the balcony, left
        // along it (local -X), then through the back parapet
        // gap onto the roof (local -Y). Pauses kill momentum.
        game::PlayerController player;
        player.Spawn(start, b.yawDeg + 90.0f);
        game::PlayerInput in;
        in.moveForward = 1.0f;
        in.yawDeg = b.yawDeg + 90.0f;
        for (int i = 0; i < 115; ++i)
            player.Step(in, 1.0f / 60.0f, &tm.world);
        CHECK(player.s.position.z >
              b.center.z + b.floorHeight - 0.1f);
        in.moveForward = 0.0f;
        for (int i = 0; i < 25; ++i)
            player.Step(in, 1.0f / 60.0f, &tm.world);
        in.moveForward = 1.0f;
        in.yawDeg = b.yawDeg + 180.0f;
        for (int i = 0; i < 24; ++i)
            player.Step(in, 1.0f / 60.0f, &tm.world);
        in.moveForward = 0.0f;
        for (int i = 0; i < 25; ++i)
            player.Step(in, 1.0f / 60.0f, &tm.world);
        in.moveForward = 1.0f;
        in.yawDeg = b.yawDeg - 90.0f;
        for (int i = 0; i < 80; ++i)
            player.Step(in, 1.0f / 60.0f, &tm.world);
        Vec3 local = b.ToLocal(player.s.position);
        CHECK(b.ContainsXZ(player.s.position, 0.2f, false));
        CHECK_NEAR(player.s.position.z,
                   b.center.z + b.floorHeight + 0.25f, 0.4f);
        (void)local;
        break;
    }
    // Roof flight: two-storey flat roof, upstairs -> roof.
    for (const game::Building& b : bs.buildings) {
        if (b.floors < 2 || b.roof != game::RoofKind::Flat) continue;
        float hw = b.width * 0.5f, hd = b.depth * 0.5f;
        Vec3 start = b.ToWorld(
            {hw - 0.95f, hd - 1.15f, b.floorHeight + 0.05f});
        auto player = walk(start, b.yawDeg - 90.0f, 5.0f); // local -Y
        CHECK(player.s.position.z >
              b.center.z + b.floorHeight * 2.0f - 0.35f);
        break;
    }
    // MapSession wiring: indoor loot share + minimap markers.
    {
        app::MapSession session;
        session.map = game::ToLoadedMap(tm);
        session.match.botCount = 0;
        session.match.squadBotCount = 0; // legacy solo
        session.match.lootCount = 20;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        session.match.hasZoneSeed = true;
        session.match.zoneCenter = tm.zone.center;
        session.match.zoneRadius = tm.zone.radius;
        session.match.spawnPoints = tm.spawnPoints;
        session.match.lootPoints = tm.lootPoints;
        session.match.buildingLootPoints = tm.buildingLootPoints;
        session.match.minimapMarkers = tm.minimapMarkers;
        session.Spawn();
        CHECK(session.Loot().size() == 20);
        CHECK(session.MinimapMarkers().size() ==
              tm.minimapMarkers.size());
        int indoor = 0;
        for (const app::LootPickup& loot : session.Loot())
            for (const Vec3& p : tm.buildingLootPoints)
                if ((loot.position - p).Length() < 0.01f) ++indoor;
        CHECK(indoor >= 10); // ~60% of 20, spread across buildings
    }
}

// Big flat driving range: ~200 m floor, walls farFollow away, spawn centre.
static std::string MakeRangeMap() {
    std::string map = "{\n\"classname\" \"worldspawn\"\n";
    map += BoxBrush(-4000, -4000, -32, 4000, 4000, 0, "concrete/floor");
    map += BoxBrush(4000, -4000, 0, 4032, 4000, 400, "brick/wall01");
    map += BoxBrush(-4032, -4000, 0, -4000, 4000, 400, "brick/wall01");
    map += BoxBrush(-4000, 4000, 0, 4000, 4032, 400, "metal/panel");
    map += BoxBrush(-4000, -4032, 0, 4000, -4000, 400, "metal/panel");
    map += "}\n"
           "{\n\"classname\" \"mp_dm_spawn\"\n"
           "\"origin\" \"0 0 16\"\n\"angle\" \"0\"\n}\n";
    return map;
}

static void TestVehicles() {
    using namespace ne::app;
    constexpr float kDt = 1.0f / 60.0f;

    // Procedural meshes: buggy/chute/plane/wheel all have geometry,
    // buggy is car-sized, canopy wider than the player.
    auto buggy = BuildBuggyMesh();
    CHECK(buggy.size() >= 6);
    size_t buggyIdx = 0;
    ne::Bounds bb{{1e9f, 1e9f, 1e9f}, {-1e9f, -1e9f, -1e9f}};
    for (const auto& part : buggy) {
        buggyIdx += part.mesh.indices.size();
        bb.mins.x = std::min(bb.mins.x, part.mesh.bounds.mins.x);
        bb.maxs.x = std::max(bb.maxs.x, part.mesh.bounds.maxs.x);
        bb.mins.y = std::min(bb.mins.y, part.mesh.bounds.mins.y);
        bb.maxs.y = std::max(bb.maxs.y, part.mesh.bounds.maxs.y);
        bb.maxs.z = std::max(bb.maxs.z, part.mesh.bounds.maxs.z);
    }
    CHECK(buggyIdx > 900);
    CHECK(bb.maxs.x - bb.mins.x > 3.4f && bb.maxs.x - bb.mins.x < 4.2f);
    CHECK(bb.maxs.y - bb.mins.y > 1.7f && bb.maxs.y - bb.mins.y < 2.3f);
    CHECK(bb.maxs.z > 0.95f); // roll cage top
    CHECK(!BuildWheelMesh().indices.empty());
    auto chute = BuildParachuteMesh();
    CHECK(chute.size() >= 3);
    float chuteMaxY = 0;
    for (const auto& part : chute)
        chuteMaxY = std::max(chuteMaxY, part.mesh.bounds.maxs.y);
    CHECK(chuteMaxY > 2.8f);
    auto plane = BuildPlaneMesh();
    CHECK(plane.size() >= 3);
    float planeSpan = 0;
    for (const auto& part : plane)
        planeSpan = std::max(planeSpan, part.mesh.bounds.maxs.y -
                                            part.mesh.bounds.mins.y);
    CHECK(planeSpan > 24.0f);

    // Direct physics: suspension settle from a drop, accel, steer,
    // drift, reverse, flip recovery on flat ground (null world).
    {
        ne::game::Vehicle v;
        v.Reset({0, 0, 2.2f}, 0.0f);
        v.occupied = true;
        ne::game::VehicleInput idle;
        for (int i = 0; i < 180; ++i) v.Step(idle, kDt, nullptr);
        CHECK(v.GroundedWheels() == 4);
        CHECK_NEAR(v.position.z, v.cfg.rideHeight, 0.12f);
        CHECK(std::fabs(v.velocity.z) < 0.6f); // bounce settled

        ne::game::VehicleInput gas;
        gas.throttle = 1.0f;
        for (int i = 0; i < 240; ++i) v.Step(gas, kDt, nullptr);
        CHECK(v.ForwardSpeed() > 16.0f);      // properly quick
        CHECK(v.position.x > 35.0f);
        CHECK(v.SpeedKmh() > 55.0f);

        // Steering right turns the nose right (yaw decreases).
        float yaw0 = v.yawDeg;
        ne::game::VehicleInput turn = gas;
        turn.steer = 1.0f;
        for (int i = 0; i < 60; ++i) v.Step(turn, kDt, nullptr);
        CHECK(v.yawDeg < yaw0 - 8.0f);
        CHECK(v.steerDeg > 3.0f);

        // Handbrake drift: velocity lags the nose (lateral speed).
        ne::game::Vehicle d;
        d.Reset({0, 0, d.cfg.rideHeight}, 0.0f);
        d.occupied = true;
        for (int i = 0; i < 180; ++i) d.Step(gas, kDt, nullptr);
        ne::game::VehicleInput drift;
        drift.throttle = 0.4f;
        drift.steer = 1.0f;
        drift.handbrake = true;
        float maxLat = 0.0f;
        for (int i = 0; i < 45; ++i) {
            d.Step(drift, kDt, nullptr);
            maxLat = std::max(maxLat, std::fabs(d.LateralSpeed()));
        }
        CHECK(maxLat > 2.0f); // sliding sideways = drift

        // Brake then reverse.
        ne::game::VehicleInput rev;
        rev.throttle = -1.0f;
        for (int i = 0; i < 300; ++i) d.Step(rev, kDt, nullptr);
        CHECK(d.ForwardSpeed() < -3.0f);
        CHECK(d.ForwardSpeed() > -d.cfg.maxReverse - 4.5f);

        // Flip recovery: upside down + slow -> righted automatically.
        ne::game::Vehicle f;
        f.Reset({0, 0, f.cfg.rideHeight + 0.5f}, 30.0f);
        f.rollDeg = 172.0f;
        f.occupied = true;
        bool sawFlipped = false;
        for (int i = 0; i < 300; ++i) {
            f.Step(idle, kDt, nullptr);
            sawFlipped = sawFlipped || f.flipped;
        }
        CHECK(sawFlipped);
        CHECK(!f.flipped);
        CHECK(std::fabs(f.rollDeg) < 25.0f);
        CHECK_NEAR(f.yawDeg, 30.0f, 2.0f); // heading kept
    }

    // Slope: heightfield hill, buggy pitches with the ground and
    // can climb it.
    {
        struct Slope : ne::physics::Heightfield {
            float HeightAt(float x, float) const override {
                return x * 0.22f; // ~12.4 degree ramp
            }
            bool Contains(float, float) const override { return true; }
        };
        ne::physics::World world;
        world.SetHeightfield(std::make_shared<Slope>());
        ne::game::Vehicle v;
        v.Reset({0, 0, 0.22f * 0.0f + v.cfg.rideHeight}, 0.0f);
        v.occupied = true;
        ne::game::VehicleInput gas;
        gas.throttle = 1.0f;
        for (int i = 0; i < 300; ++i) v.Step(gas, kDt, &world);
        CHECK(v.position.x > 18.0f);       // climbed
        CHECK(v.pitchDeg > 6.0f);          // nose up on the ramp
        CHECK(v.GroundedWheels() >= 3);
        CHECK_NEAR(v.position.z, v.position.x * 0.22f + v.cfg.rideHeight,
                   0.45f);
    }

    // Session integration on the range: spawn, F enter, drive,
    // chase camera, F exit, wall crash damage, bots ignore driver.
    {
        MapSession session;
        session.match.botCount = 0;
        session.match.squadBotCount = 0; // legacy solo
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 3;
        session.match.dropEnabled = false;
        std::string error;
        CHECK(LoadMapText("range", MakeRangeMap(), session.map, error));
        if (!session.loaded()) return;
        session.Spawn();
        CHECK(session.Vehicles().size() == 3);
        CHECK(!session.Driving());
        CHECK(!session.Dropping());
        const ne::Vec3 v0 = session.Vehicles()[0].position;
        CHECK(std::fabs(v0.z - 0.58f) < 0.25f); // on the floor
        // Walk to the buggy (teleport next to it), prompt shows.
        session.player.s.position = v0 + ne::Vec3{2.2f, 0, -0.5f};
        CHECK(session.NearbyVehicle() != nullptr);
        CHECK(session.VehiclePrompt().find("DRIVE") !=
              std::string::npos);
        MapInput pressF;
        pressF.vehicleToggle = true;
        session.Tick(pressF, kDt);
        CHECK(session.Driving());
        CHECK(!session.WeaponVisible());
        CHECK(session.VehiclePrompt().find("EXIT") !=
              std::string::npos);
        // Chase camera sits behind/above the buggy.
        ne::Vec3 cam = session.CameraEye();
        CHECK((cam - session.DrivingVehicle()->position).Length() >
              5.0f);
        CHECK(cam.z > session.DrivingVehicle()->position.z + 0.8f);
        // Drive forward 4 s (release F first so no exit edge).
        MapInput drive;
        drive.moveForward = 1.0f;
        float dist0 = session.DrivingVehicle()->position.x;
        for (int i = 0; i < 240; ++i) session.Tick(drive, kDt);
        CHECK(session.Driving());
        CHECK(session.DrivingVehicle()->Speed() > 12.0f);
        CHECK(std::fabs(session.DrivingVehicle()->position.x - dist0) +
                  std::fabs(session.DrivingVehicle()->position.y) >
              25.0f);
        // Player rides in the seat.
        CHECK((session.player.s.position -
               session.DrivingVehicle()->position)
                  .Length() < 1.2f);
        // Shooting does nothing while driving.
        uint32_t shots = session.ShotsFired();
        MapInput fireDrive = drive;
        fireDrive.fire = true;
        for (int i = 0; i < 30; ++i) session.Tick(fireDrive, kDt);
        CHECK(session.ShotsFired() == shots);
        // Brake to a stop, exit with F, back on foot beside buggy.
        MapInput brake;
        brake.moveForward = -1.0f;
        for (int i = 0; i < 240 &&
                        session.DrivingVehicle()->Speed() > 0.4f;
             ++i)
            session.Tick(brake, kDt);
        MapInput idle;
        session.Tick(idle, kDt);
        session.Tick(pressF, kDt);
        CHECK(!session.Driving());
        CHECK(session.WeaponVisible());
        CHECK(session.player.s.grounded);
        CHECK((session.player.s.position -
               session.Vehicles()[0].position)
                  .Length() < 4.5f);

        // Wall crash: point the buggy at the east wall, floor it.
        session.player.s.position =
            session.Vehicles()[0].position + ne::Vec3{2.2f, 0, -0.5f};
        session.Tick(idle, kDt);
        session.Tick(pressF, kDt);
        CHECK(session.Driving());
        ne::game::Vehicle* v = session.VehicleAt(0);
        CHECK(v != nullptr);
        if (v) {
            v->position = {92.0f, 0.0f, v->cfg.rideHeight};
            v->velocity = {};
            v->yawDeg = 0.0f; // +X, wall face at ~101.6 m
            session.player.s.yawDeg = 0.0f;
        }
        float health0 = session.player.s.health;
        float vHealth0 = session.DrivingVehicle()->health;
        for (int i = 0; i < 360; ++i) session.Tick(drive, kDt);
        CHECK(session.DrivingVehicle()->position.x < 101.0f);
        CHECK(session.DrivingVehicle()->health < vHealth0);
        CHECK(session.player.s.health <= health0); // crash hurt/held
    }

    // Bots ignore the driver: no targeting, no player damage.
    {
        MapSession session;
        session.match.botCount = 3;
        session.match.squadBotCount = 0; // legacy solo
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 1;
        session.match.dropEnabled = false;
        std::string error;
        CHECK(LoadMapText("range", MakeRangeMap(), session.map, error));
        if (!session.loaded()) return;
        session.Spawn();
        session.player.s.position =
            session.Vehicles()[0].position + ne::Vec3{2.2f, 0, -0.5f};
        MapInput pressF;
        pressF.vehicleToggle = true;
        session.Tick(pressF, kDt);
        CHECK(session.Driving());
        // Park the bots near the buggy; they must not acquire driver.
        MapInput idle;
        bool targeted = false;
        for (int i = 0; i < 60 * 6; ++i) {
            session.Tick(idle, kDt);
            for (const Bot& bot : session.Bots())
                if (bot.alive && bot.targetId == 0 &&
                    bot.state == BotState::Combat)
                    targeted = true;
        }
        CHECK(!targeted);
        CHECK(session.player.s.health >= 99.0f);
    }

    // game.vehicles = 0: no buggies, F does nothing.
    {
        MapSession session;
        session.match.botCount = 0;
        session.match.squadBotCount = 0; // legacy solo
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        std::string error;
        CHECK(LoadMapText("range", MakeRangeMap(), session.map, error));
        session.Spawn();
        CHECK(session.Vehicles().empty());
        MapInput pressF;
        pressF.vehicleToggle = true;
        session.Tick(pressF, kDt);
        CHECK(!session.Driving());
    }
}

static void TestParachuteDrop() {
    using namespace ne::app;
    constexpr float kDt = 1.0f / 60.0f;

    // Small map: drop auto-skips even when enabled.
    {
        MapSession session;
        session.match.botCount = 0;
        session.match.squadBotCount = 0; // legacy solo
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = true;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        session.Spawn();
        CHECK(!session.Dropping());
        CHECK(session.player.s.position.z < 1.0f);
    }

    // Terrain drop: plane -> F jump -> freefall -> auto chute ->
    // landing -> zone starts, player alive on the ground.
    ne::game::TerrainParams tp;
    tp.seed = 1337; tp.sizeMeters = 400.0f; tp.resolution = 129;
    ne::game::TerrainMap tm = ne::game::BuildTerrainMap(tp);
    CHECK(tm.valid());
    if (!tm.valid()) return;
    auto makeSession = [&](MapSession& session) {
        session.map = ne::game::ToLoadedMap(tm);
        session.match.botCount = 0;
        session.match.squadBotCount = 0; // legacy solo
        session.match.lootCount = 0;
        session.match.vehicleCount = 2;
        session.match.dropEnabled = true;
        session.match.hasZoneSeed = true;
        session.match.zoneCenter = tm.zone.center;
        session.match.zoneRadius = tm.zone.radius;
        session.match.spawnPoints = tm.spawnPoints;
        session.match.lootPoints = tm.lootPoints;
        session.Spawn();
    };
    {
        MapSession session;
        makeSession(session);
        CHECK(session.Dropping());
        CHECK(session.Drop().phase == ne::game::DropPhase::Plane);
        CHECK(session.Drop().altitudeAboveGround > 60.0f);
        CHECK(session.Vehicles().size() == 2);
        CHECK(session.VehiclePrompt().find("JUMP") !=
              std::string::npos);
        CHECK(!session.WeaponVisible());
        const float zoneRadius0 = session.Match().zone.s.radius;
        MapInput idle;
        ne::Vec3 plane0 = session.Drop().planePos;
        for (int i = 0; i < 120; ++i) session.Tick(idle, kDt);
        CHECK(session.Drop().phase == ne::game::DropPhase::Plane);
        CHECK((session.Drop().planePos - plane0).Length() > 60.0f);
        CHECK_NEAR(session.Match().zone.s.radius, zoneRadius0, 0.01f);
        // Jump with F.
        MapInput pressF;
        pressF.vehicleToggle = true;
        session.Tick(pressF, kDt);
        CHECK(session.Drop().phase == ne::game::DropPhase::Freefall);
        CHECK(session.VehiclePrompt().find("DEPLOY") !=
              std::string::npos);
        // Freefall accelerates toward terminal, W dives faster.
        MapInput dive;
        dive.moveForward = 1.0f;
        float minVz = 0.0f;
        for (int i = 0; i < 240; ++i) {
            session.Tick(dive, kDt);
            minVz = std::min(minVz, session.player.s.velocity.z);
            if (session.Drop().phase !=
                ne::game::DropPhase::Freefall)
                break;
        }
        CHECK(minVz < -35.0f);
        // Auto-deploy then landing (bounded loop).
        bool sawChute = session.Drop().phase ==
                        ne::game::DropPhase::Chute;
        float chuteVz = 0.0f;
        for (int i = 0; i < 60 * 90 && session.Dropping(); ++i) {
            session.Tick(idle, kDt);
            if (session.Drop().phase == ne::game::DropPhase::Chute) {
                sawChute = true;
                chuteVz = session.player.s.velocity.z;
            }
        }
        CHECK(sawChute);
        CHECK(chuteVz > -10.0f); // canopy descent, not freefall
        CHECK(!session.Dropping());
        CHECK(session.Drop().phase == ne::game::DropPhase::Landed);
        CHECK(session.player.s.alive);
        CHECK(session.player.s.health >= 99.0f); // soft landing
        float ground = tm.terrain->HeightAt(
            session.player.s.position.x, session.player.s.position.y);
        CHECK_NEAR(session.player.s.position.z, ground, 1.2f);
        CHECK(session.Match().phase == ne::game::MatchPhase::Playing);
        CHECK(session.WeaponVisible());
        // On foot again: walking works after landing.
        ne::Vec3 landed = session.player.s.position;
        MapInput walk;
        walk.moveForward = 1.0f;
        for (int i = 0; i < 90; ++i) session.Tick(walk, kDt);
        CHECK((session.player.s.position - landed).Length() > 1.0f);
    }

    // Early deploy with F + steering under canopy; forced jump at
    // the end of the plane path if the player never jumps.
    {
        MapSession session;
        makeSession(session);
        MapInput pressF;
        pressF.vehicleToggle = true;
        MapInput idle;
        session.Tick(idle, kDt);
        session.Tick(pressF, kDt); // jump
        CHECK(session.Drop().phase == ne::game::DropPhase::Freefall);
        session.Tick(idle, kDt);   // release F
        session.Tick(pressF, kDt); // deploy early
        CHECK(session.Drop().phase == ne::game::DropPhase::Chute);
        CHECK(session.Drop().altitudeAboveGround > 55.0f);
        // Steer: look right, body yaw follows.
        float yaw0 = session.Drop().yawDeg;
        MapInput steer;
        steer.lookDX = 400.0f; // mouse right = yaw increases
        session.Tick(steer, kDt);
        for (int i = 0; i < 90; ++i) session.Tick(idle, kDt);
        float dyaw = session.Drop().yawDeg - yaw0;
        while (dyaw > 180.0f) dyaw -= 360.0f;
        while (dyaw < -180.0f) dyaw += 360.0f;
        CHECK(dyaw > 10.0f);
    }
    {
        MapSession session;
        makeSession(session);
        MapInput idle;
        bool forced = false;
        for (int i = 0; i < 60 * 30; ++i) {
            session.Tick(idle, kDt);
            if (session.Drop().phase ==
                ne::game::DropPhase::Freefall) {
                forced = true;
                break;
            }
        }
        CHECK(forced); // path ended, auto-jumped
    }

    // game.drop = 0 on terrain: normal ground spawn.
    {
        MapSession session;
        session.map = ne::game::ToLoadedMap(tm);
        session.match.botCount = 0;
        session.match.squadBotCount = 0; // legacy solo
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        session.match.hasZoneSeed = true;
        session.match.zoneCenter = tm.zone.center;
        session.match.zoneRadius = tm.zone.radius;
        session.match.spawnPoints = tm.spawnPoints;
        session.match.lootPoints = tm.lootPoints;
        session.Spawn();
        CHECK(!session.Dropping());
        CHECK(session.Match().phase == ne::game::MatchPhase::Playing);
    }
}

static void TestAircraftDamageRepair() {
    using namespace ne::app;
    using namespace ne::game;
    constexpr float kDt = 1.0f / 60.0f;

    // Procedural meshes: heli long + rotor wide, plane wingspan.
    auto heliMesh = BuildHelicopterMesh();
    CHECK(heliMesh.size() >= 5);
    float heliLen = 0;
    for (const auto& part : heliMesh)
        heliLen = std::max(heliLen, part.mesh.bounds.maxs.x -
                                        part.mesh.bounds.mins.x);
    CHECK(heliLen > 8.0f && heliLen < 11.0f);
    auto lightPlane = BuildLightPlaneMesh();
    CHECK(lightPlane.size() >= 5);
    float span = 0;
    for (const auto& part : lightPlane)
        span = std::max(span, part.mesh.bounds.maxs.y -
                                  part.mesh.bounds.mins.y);
    CHECK(span > 11.0f && span < 13.0f);
    auto rotor = BuildMainRotorMesh(5.4f);
    CHECK(rotor.bounds.maxs.x - rotor.bounds.mins.x > 10.0f);
    CHECK(!BuildTailRotorMesh().indices.empty());
    CHECK(!BuildPropMesh(1.15f).indices.empty());

    // Damage ladder + power loss + puffs.
    CHECK(VehicleDamageStateFor(100, 100) ==
          VehicleDamageState::Intact);
    CHECK(VehicleDamageStateFor(60, 100) ==
          VehicleDamageState::Scuffed);
    CHECK(VehicleDamageStateFor(40, 100) ==
          VehicleDamageState::LightSmoke);
    CHECK(VehicleDamageStateFor(20, 100) ==
          VehicleDamageState::HeavySmoke);
    CHECK(VehicleDamageStateFor(10, 100) ==
          VehicleDamageState::Burning);
    CHECK(VehicleDamageStateFor(0, 100) ==
          VehicleDamageState::Wreck);
    {
        VehicleDamage dmg;
        float hp = 100.0f;
        auto ev = dmg.Tick(hp, 100.0f, true, kDt);
        CHECK(dmg.state == VehicleDamageState::Intact);
        CHECK(dmg.PowerScale() == 1.0f);
        CHECK(VehicleDamagePuffs(dmg, {}, {}, 1.0f, 7).empty());
        hp = 40.0f;
        ev = dmg.Tick(hp, 100.0f, true, kDt);
        CHECK(ev.enteredSmoke);
        CHECK(dmg.Smoking() && !dmg.Burning());
        CHECK(dmg.PowerScale() < 1.0f);
        auto puffs = VehicleDamagePuffs(dmg, {0, 0, 1}, {}, 2.0f, 7);
        CHECK(puffs.size() >= 8);
        bool anyFire = false;
        for (const auto& p : puffs) anyFire |= p.kind == 1;
        CHECK(!anyFire); // smoke only until it catches
        hp = 12.0f;
        ev = dmg.Tick(hp, 100.0f, true, kDt);
        CHECK(ev.enteredFire);
        CHECK(dmg.Burning());
        CHECK(ev.occupantDamage > 0.0f); // seated driver burns
        puffs = VehicleDamagePuffs(dmg, {0, 0, 1}, {10, 0, 0}, 2.0f, 7);
        anyFire = false;
        bool anySmoke = false;
        for (const auto& p : puffs) {
            anyFire |= p.kind == 1;
            anySmoke |= p.kind == 0;
        }
        CHECK(anyFire && anySmoke);
        // Burning hull burns itself out to a wreck.
        float hpBefore = hp;
        for (int i = 0; i < 60 * 10 && hp > 0.0f; ++i)
            dmg.Tick(hp, 100.0f, false, kDt);
        CHECK(hp < hpBefore);
        CHECK(hp == 0.0f);
        CHECK(dmg.state == VehicleDamageState::Wreck);
        CHECK(dmg.PowerScale() == 0.0f);
        // Wrecks cannot be repaired back to life.
        CHECK(dmg.Repair(hp, 100.0f, 60.0f) == 0.0f);
        CHECK(hp == 0.0f);
        // Repair restores + clears smoke, capped at max.
        hp = 25.0f;
        dmg.Tick(hp, 100.0f, false, kDt);
        CHECK(dmg.state == VehicleDamageState::HeavySmoke);
        float gained = dmg.Repair(hp, 100.0f, 60.0f);
        CHECK_NEAR(gained, 60.0f, 0.01f);
        CHECK(dmg.state == VehicleDamageState::Intact);
        CHECK(dmg.Repair(hp, 100.0f, 60.0f) <= 15.01f);
        CHECK(hp == 100.0f);
    }
    // Repair kit inventory + channel timing.
    {
        ConsumableInventory bag;
        CHECK(bag.AddRepairKit(9) == RepairKit().carryCap);
        CHECK(bag.RepairKitCount() == RepairKit().carryCap);
        CHECK(bag.SpendRepairKit());
        bag.Clear();
        CHECK(bag.RepairKitCount() == 0);
        RepairChannel channel;
        CHECK(channel.Start(200000));
        CHECK(!channel.Start(0)); // one at a time
        bool done = false;
        for (int i = 0; i < 60 * 10 && !done; ++i)
            done = channel.Tick(kDt);
        CHECK(done);
        CHECK_NEAR(RepairChannel::RepairAmount(200.0f), 120.0f, 0.01f);
    }

    // Helicopter direct: spool, lift, hover, translate, yaw, land.
    {
        Aircraft heli;
        heli.Reset(AircraftKind::Helicopter,
                   {0, 0, heli.cfg.clearance}, 0.0f);
        heli.occupied = true;
        AircraftInput up;
        up.collective = 1.0f;
        for (int i = 0; i < 60 * 5; ++i) heli.Step(up, kDt, nullptr);
        CHECK(heli.spool01 > 0.9f);
        CHECK(heli.Airborne());
        CHECK(heli.altitudeAgl > 14.0f);
        CHECK(heli.BailoutHeight());
        // Hover hold: hands off collective, altitude roughly kept.
        float alt0 = heli.position.z;
        AircraftInput idle;
        for (int i = 0; i < 60 * 2; ++i) heli.Step(idle, kDt, nullptr);
        CHECK(std::fabs(heli.position.z - alt0) < 3.0f);
        // Forward tilt (W = pitchAxis -1) drives it forward.
        AircraftInput fwd;
        fwd.pitchAxis = -1.0f;
        for (int i = 0; i < 60 * 4; ++i) heli.Step(fwd, kDt, nullptr);
        CHECK(heli.pitchDeg < -8.0f);
        CHECK(heli.ForwardSpeed() > 9.0f);
        CHECK(heli.position.x > 12.0f);
        // Pedal yaw right decreases yaw (CCW-positive world).
        float yaw0 = heli.yawDeg;
        AircraftInput pedal;
        pedal.yawAxis = 1.0f;
        for (int i = 0; i < 60; ++i) heli.Step(pedal, kDt, nullptr);
        CHECK(heli.yawDeg < yaw0 - 12.0f);
        // Descend and land softly, hull intact.
        AircraftInput down;
        down.collective = -1.0f;
        for (int i = 0; i < 60 * 20 && !heli.grounded; ++i)
            heli.Step(down, kDt, nullptr);
        CHECK(heli.grounded);
        CHECK(heli.health > heli.cfg.maxHealth * 0.9f);
        // Hard landing: dropped fast with no pilot bends the hull.
        Aircraft dropped;
        dropped.Reset(AircraftKind::Helicopter, {0, 0, 26.0f}, 0.0f);
        dropped.grounded = false;
        dropped.velocity = {0, 0, -13.0f};
        bool hard = false;
        for (int i = 0; i < 60 * 6 && !dropped.grounded; ++i) {
            auto ev = dropped.Step(idle, kDt, nullptr);
            hard |= ev.hardLanding;
        }
        CHECK(dropped.grounded);
        CHECK(hard);
        CHECK(dropped.health < dropped.cfg.maxHealth);
    }

    // Plane direct: ground roll, rotate, climb, bank turn, stall.
    {
        Aircraft plane;
        plane.Reset(AircraftKind::Plane,
                    {0, 0, plane.cfg.clearance}, 0.0f);
        plane.occupied = true;
        bool tookOff = false;
        for (int i = 0; i < 60 * 25; ++i) {
            AircraftInput in;
            in.throttleAxis = 1.0f;
            in.pitchAxis = plane.ForwardSpeed() > 19.0f ? 1.0f : 0.0f;
            auto ev = plane.Step(in, kDt, nullptr);
            tookOff |= ev.tookOff;
            if (plane.altitudeAgl > 16.0f) break;
        }
        CHECK(tookOff);
        CHECK(plane.Airborne());
        CHECK(plane.altitudeAgl > 10.0f);
        CHECK(plane.ForwardSpeed() > plane.cfg.stallSpeed);
        CHECK(plane.throttle01 > 0.9f);
        // Bank right turns the nose right.
        float yaw0 = plane.yawDeg;
        AircraftInput bank;
        bank.rollAxis = 1.0f;
        bank.pitchAxis = 0.25f;
        for (int i = 0; i < 60 * 3; ++i) plane.Step(bank, kDt, nullptr);
        CHECK(plane.rollDeg > 18.0f);
        CHECK(plane.yawDeg < yaw0 - 8.0f);
        // Stall: slow + nose up mushes down with the nose dropping.
        Aircraft slow;
        slow.Reset(AircraftKind::Plane, {0, 0, 90.0f}, 0.0f);
        slow.grounded = false;
        slow.occupied = true;
        slow.spool01 = 1.0f;
        slow.velocity = {8.0f, 0, 0};
        AircraftInput pull;
        pull.pitchAxis = 1.0f;
        bool sawStall = false;
        for (int i = 0; i < 60 * 2; ++i) {
            auto ev = slow.Step(pull, kDt, nullptr);
            sawStall |= ev.stalled || slow.stalled;
        }
        CHECK(sawStall);
        CHECK(slow.velocity.z < -2.0f);
        CHECK(slow.pitchDeg < 4.0f); // nose dropped despite pull
    }

    // Session: spawn both, fly the heli, parachute bailout, land.
    {
        MapSession session;
        session.match.botCount = 0;
        session.match.squadBotCount = 0;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.aircraftCount = 2;
        session.match.dropEnabled = false;
        std::string error;
        CHECK(LoadMapText("range", MakeRangeMap(), session.map, error));
        if (!session.loaded()) return;
        session.Spawn();
        CHECK(session.Aircraft().size() == 2);
        if (session.Aircraft().size() != 2) return;
        CHECK(session.Aircraft()[0].kind ==
              AircraftKind::Helicopter);
        CHECK(session.Aircraft()[1].kind == AircraftKind::Plane);
        CHECK(session.Consumables().RepairKitCount() == 1);
        // Enter the heli.
        session.player.s.position =
            session.Aircraft()[0].position + ne::Vec3{3.4f, 0, -1.0f};
        CHECK(session.NearbyAircraft() != nullptr);
        CHECK(session.VehiclePrompt().find("HELICOPTER") !=
              std::string::npos);
        MapInput pressF;
        pressF.vehicleToggle = true;
        MapInput idle;
        session.Tick(pressF, kDt);
        CHECK(session.Flying());
        CHECK(!session.WeaponVisible());
        CHECK((session.CameraEye() -
               session.FlyingAircraft()->position)
                  .Length() > 9.0f);
        // Hold Space: spool + climb to bailout height.
        MapInput climb;
        climb.jump = true;
        climb.handbrake = true;
        for (int i = 0; i < 60 * 7; ++i) session.Tick(climb, kDt);
        CHECK(session.Flying());
        CHECK(session.FlyingAircraft()->altitudeAgl > 18.0f);
        CHECK(session.VehiclePrompt().find("BAIL OUT") !=
              std::string::npos);
        // W tilts forward and translates.
        MapInput fwd = climb;
        fwd.moveForward = 1.0f;
        for (int i = 0; i < 60 * 3; ++i) session.Tick(fwd, kDt);
        CHECK(session.FlyingAircraft()->Speed() > 7.0f);
        // F bails out into the parachute drop.
        session.Tick(idle, kDt);
        session.Tick(pressF, kDt);
        CHECK(!session.Flying());
        CHECK(session.Dropping());
        // Deploy (if still freefall) and ride the canopy down.
        session.Tick(idle, kDt);
        if (session.Drop().phase == DropPhase::Freefall)
            session.Tick(pressF, kDt);
        for (int i = 0; i < 60 * 60 && session.Dropping(); ++i)
            session.Tick(idle, kDt);
        CHECK(!session.Dropping());
        CHECK(session.player.s.alive);
        CHECK(session.player.s.health > 80.0f);
        // Plane: enter + ground exit (no parachute on the deck).
        session.player.s.position =
            session.Aircraft()[1].position + ne::Vec3{3.6f, 0, -1.0f};
        session.Tick(idle, kDt);
        CHECK(session.NearbyAircraft() != nullptr);
        session.Tick(pressF, kDt);
        CHECK(session.Flying());
        CHECK(session.FlyingAircraft()->kind == AircraftKind::Plane);
        session.Tick(idle, kDt);
        session.Tick(pressF, kDt);
        CHECK(!session.Flying());
        CHECK(!session.Dropping());
    }

    // Session repair: damaged heli + key 7 channel, cancel, wreck.
    {
        MapSession session;
        session.match.botCount = 0;
        session.match.squadBotCount = 0;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 1;
        session.match.aircraftCount = 1;
        session.match.dropEnabled = false;
        std::string error;
        CHECK(LoadMapText("range", MakeRangeMap(), session.map, error));
        if (!session.loaded()) return;
        session.Spawn();
        CHECK(session.Aircraft().size() == 1);
        if (session.Aircraft().empty()) return;
        MapInput idle;
        Aircraft* heli = session.AircraftAt(0);
        CHECK(heli != nullptr);
        heli->health = heli->cfg.maxHealth * 0.40f;
        session.player.s.position =
            heli->position + ne::Vec3{3.6f, 0, -1.0f};
        session.Tick(idle, kDt); // classify damage state
        CHECK(heli->damage.state == VehicleDamageState::LightSmoke);
        CHECK(session.VehiclePrompt().find("REPAIR") !=
              std::string::npos);
        MapInput key7;
        key7.consumableKey = 3;
        session.Tick(key7, kDt);
        CHECK(session.Repairing());
        for (int i = 0; i < 60 && session.Repairing(); ++i)
            session.Tick(idle, kDt);
        CHECK(session.RepairProgress01() > 0.1f);
        for (int i = 0; i < 60 * 8 && session.Repairing(); ++i)
            session.Tick(idle, kDt);
        CHECK(!session.Repairing());
        CHECK(heli->health > heli->cfg.maxHealth * 0.95f);
        CHECK(heli->damage.state == VehicleDamageState::Intact);
        CHECK(session.Consumables().RepairKitCount() == 0);
        // Cancel keeps the kit: damage it again, start, sprint off.
        session.GiveRepairKit(1);
        heli->health = heli->cfg.maxHealth * 0.5f;
        session.Tick(key7, kDt);
        CHECK(session.Repairing());
        MapInput sprint;
        sprint.sprint = true;
        sprint.moveForward = 1.0f;
        session.Tick(sprint, kDt);
        CHECK(!session.Repairing());
        CHECK(session.Consumables().RepairKitCount() == 1);
        // Burning hull burns down; wreck refuses repair + entry.
        heli->health = heli->cfg.maxHealth * 0.10f;
        float hp0 = heli->health;
        for (int i = 0; i < 60; ++i) session.Tick(idle, kDt);
        CHECK(heli->damage.Burning());
        CHECK(heli->health < hp0);
        heli->health = 0.0f;
        session.Tick(idle, kDt);
        CHECK(heli->damage.state == VehicleDamageState::Wreck);
        CHECK(session.NearbyAircraft() == nullptr);
        CHECK(!session.PressRepairKey());
        CHECK(session.Consumables().RepairKitCount() == 1);
        // Repair-kit loot pickup into the bag (cap-aware).
        session.DropGroundRepairKit(session.player.s.position, 1);
        CHECK(session.PickupNearbyLoot());
        CHECK(session.Consumables().RepairKitCount() == 2);
        // Buggy damage states share the same ladder.
        if (!session.Vehicles().empty()) {
            Vehicle* buggy = session.VehicleAt(0);
            buggy->health = buggy->cfg.maxHealth * 0.20f;
            session.Tick(idle, kDt);
            CHECK(buggy->damage.state ==
                  VehicleDamageState::HeavySmoke);
            CHECK(buggy->damage.PowerScale() < 0.7f);
        }
    }

    // game.aircraft = 0: nothing spawns.
    {
        MapSession session;
        session.match.botCount = 0;
        session.match.squadBotCount = 0;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.aircraftCount = 0;
        session.match.dropEnabled = false;
        std::string error;
        CHECK(LoadMapText("range", MakeRangeMap(), session.map, error));
        session.Spawn();
        CHECK(session.Aircraft().empty());
    }
}

static void TestEnvironmentWeatherEditor() {
    using namespace ne::app;
    using namespace ne::game;
    constexpr float kDt = 1.0f / 60.0f;

    // Weather parsing / names.
    CHECK(ParseWeather("rain") == WeatherKind::Rain);
    CHECK(ParseWeather("STORM") == WeatherKind::Storm);
    CHECK(ParseWeather("foggy") == WeatherKind::Fog);
    CHECK(ParseWeather("bogus", WeatherKind::Rain) ==
          WeatherKind::Rain);
    CHECK(std::string(WeatherName(WeatherKind::Overcast)) ==
          "overcast");

    // Day/night: noon bright + high sun, midnight dark + night
    // factor, dawn warm, clock advances and wraps, frozen clock.
    {
        EnvironmentConfig cfg;
        cfg.timeOfDay = 12.0f;
        cfg.dayLengthSec = 1200.0f;
        Environment env(cfg);
        CHECK(env.State().sunElevationDeg > 50.0f);
        CHECK(env.State().dayFactor > 0.95f);
        CHECK(env.State().nightFactor < 0.05f);
        CHECK(env.State().lightIntensity > 1.0f);
        CHECK(env.State().lightDirection.z < -0.7f); // sun overhead
        const float noonAmbient = env.State().ambient.r;
        env.SetTimeOfDay(0.0f);
        CHECK(env.State().sunElevationDeg < -40.0f);
        CHECK(env.State().nightFactor > 0.95f);
        CHECK(env.State().lightIntensity < 0.25f); // moonlight
        CHECK(env.State().ambient.r < noonAmbient * 0.4f);
        CHECK(env.State().zenith.b > env.State().zenith.r);
        env.SetTimeOfDay(6.4f); // just after sunrise: warm + low
        CHECK(env.State().duskFactor > 0.4f);
        CHECK(env.State().lightColor.r > env.State().lightColor.b);
        CHECK(env.ClockText() == "06:24");
        env.SetTimeOfDay(23.9f);
        for (int i = 0; i < 60 * 30; ++i) env.Tick(kDt); // 30 s
        // 30 s of a 1200 s day = 0.6 h, wrapping past midnight.
        CHECK(env.TimeOfDay() > 0.3f && env.TimeOfDay() < 0.7f);
        cfg.dayLengthSec = 0.0f; // frozen
        cfg.timeOfDay = 18.5f;
        Environment frozen(cfg);
        for (int i = 0; i < 600; ++i) frozen.Tick(kDt);
        CHECK_NEAR(frozen.TimeOfDay(), 18.5f, 0.001f);
        CHECK(frozen.State().nightFactor > 0.3f); // dusk into night
    }

    // Weather presets: fog density, rain, wind, sun dimming.
    {
        auto settled = [](WeatherKind kind) {
            EnvironmentConfig cfg;
            cfg.timeOfDay = 12.0f;
            cfg.weather = kind;
            return Environment(cfg);
        };
        Environment clear = settled(WeatherKind::Clear);
        Environment rain = settled(WeatherKind::Rain);
        Environment storm = settled(WeatherKind::Storm);
        Environment fog = settled(WeatherKind::Fog);
        CHECK(clear.State().rainIntensity01 == 0.0f);
        CHECK(rain.State().rainIntensity01 > 0.5f);
        CHECK(storm.State().rainIntensity01 > 0.9f);
        CHECK(fog.State().fogDensity01 >
              rain.State().fogDensity01);
        CHECK(rain.State().fogDensity01 >
              clear.State().fogDensity01 + 0.2f);
        CHECK(storm.State().windSpeed > rain.State().windSpeed);
        CHECK(rain.State().windSpeed > clear.State().windSpeed);
        CHECK(rain.State().lightIntensity <
              clear.State().lightIntensity * 0.6f);
        CHECK(rain.State().cloudCover01 > 0.9f);
        // Live switch eases instead of snapping.
        clear.SetWeather(WeatherKind::Rain);
        clear.Tick(kDt);
        CHECK(clear.State().rainIntensity01 > 0.0f);
        CHECK(clear.State().rainIntensity01 < 0.2f);
        for (int i = 0; i < 60 * 20; ++i) clear.Tick(kDt);
        CHECK(clear.State().rainIntensity01 > 0.55f);
        // Storm lightning strikes eventually (deterministic seed).
        bool struck = false;
        for (int i = 0; i < 60 * 40 && !struck; ++i) {
            storm.Tick(kDt);
            struck = storm.ConsumeLightningStrike() ||
                     storm.State().lightning01 > 0.3f;
        }
        CHECK(struck);
    }

    // Rain particles: active count scales, drops fall + drift
    // with wind, pool stays in the camera box.
    {
        RainSystem rain;
        rain.Tick(kDt, {0, 0, 2}, {6, 0, 0}, 0.0f);
        CHECK(rain.ActiveCount() == 0);
        rain.Tick(kDt, {0, 0, 2}, {6, 0, 0}, 0.65f);
        CHECK(rain.ActiveCount() > 600);
        const ne::Vec3 before = rain.Drops()[0].position;
        for (int i = 0; i < 30; ++i)
            rain.Tick(kDt, {0, 0, 2}, {6, 0, 0}, 0.65f);
        CHECK(rain.Drops()[0].velocity.z < -10.0f);
        CHECK(rain.Drops()[0].velocity.x > 2.0f); // wind slant
        (void)before;
        for (int i = 0; i < rain.ActiveCount(); ++i) {
            const ne::Vec3 p = rain.Drops()[(size_t)i].position;
            CHECK(std::fabs(p.x) <= RainSystem::kBoxHalfXY + 1.0f);
            CHECK(p.z > -3.0f &&
                  p.z < 2.0f + RainSystem::kBoxHeight + 1.0f);
        }
    }

    // Wind carries the canopy and drifts projectiles.
    {
        auto dropDrift = [](ne::Vec3 wind) {
            ParachuteDrop drop;
            drop.Begin({0, 0, 0}, 200.0f, 0.0f, 0.0f, 0.5f);
            DropInput in;
            in.lookYawDeg = 0.0f;
            in.jumpPressed = true;
            drop.Step(in, kDt, nullptr);
            in.jumpPressed = false;
            in.deployPressed = true;
            in.wind = wind;
            drop.Step(in, kDt, nullptr);
            in.deployPressed = false;
            const float x0 = drop.position.x;
            const float y0 = drop.position.y;
            for (int i = 0; i < 60 * 6; ++i)
                drop.Step(in, kDt, nullptr);
            return std::pair<float, float>{drop.position.x - x0,
                                           drop.position.y - y0};
        };
        const auto calm = dropDrift({});
        const auto windy = dropDrift({0, 9.0f, 0}); // crosswind +Y
        CHECK(windy.second > calm.second + 12.0f);
        CHECK(std::fabs(windy.first - calm.first) < 6.0f);

        ne::physics::World empty;
        WeaponDef def;
        def.dragK = 0.00035f;
        auto shoot = [&](ne::Vec3 wind) {
            std::vector<Projectile> rounds;
            Projectile p;
            p.pos = {0, 0, 2};
            p.vel = {500.0f, 0, 0};
            p.def = &def;
            rounds.push_back(p);
            std::vector<ne::physics::Hit> hits;
            for (int i = 0; i < 120; ++i)
                StepProjectiles(rounds, kDt, empty, hits, wind);
            return rounds.empty() ? ne::Vec3{} : rounds[0].pos;
        };
        const ne::Vec3 calmShot = shoot({});
        const ne::Vec3 windyShot = shoot({0, 10.0f, 0});
        CHECK(windyShot.y > calmShot.y + 0.15f); // drifted +Y
        CHECK(calmShot.x > 500.0f);              // still flew farFollow
    }

    // Editor layout text round-trip + file + bad lines.
    {
        EditorLayout layout;
        layout.mapName = "mp_lobby";
        layout.hasEnvironment = true;
        layout.timeOfDay = 18.5f;
        layout.weather = WeatherKind::Rain;
        Editor editor;
        editor.layout = layout;
        editor.selectedKind = EditorObjectKind::Prop;
        editor.selectedVariant = 0;
        editor.Place({10.24f, -4.26f, 0.0f}); // snaps to 0.5 grid
        CHECK_NEAR(editor.layout.objects[0].position.x, 10.0f, 0.01f);
        CHECK_NEAR(editor.layout.objects[0].position.y, -4.5f, 0.01f);
        editor.CycleKind(1); // building
        editor.CycleVariant(1);
        editor.RotateGhost(45.0f);
        editor.Place({30, 8, 1.5f});
        editor.CycleKind(1); // vehicle
        editor.Place({5, 5, 0});
        editor.CycleKind(1); // loot
        editor.CycleVariant(1); // health
        editor.Place({6, 5, 0});
        CHECK(editor.layout.objects.size() == 4);
        CHECK(editor.SelectedLabel() == "LOOT HEALTH");
        const std::string text =
            SerializeEditorLayout(editor.layout);
        EditorLayout parsed;
        int skipped = -1;
        CHECK(ParseEditorLayout(text + "garbage line here\n"
                                       "object prop nope 1 2 3 0\n",
                                parsed, skipped));
        CHECK(skipped == 2);
        CHECK(parsed.objects.size() == 4);
        CHECK(parsed.mapName == "mp_lobby");
        CHECK(parsed.hasEnvironment);
        CHECK_NEAR(parsed.timeOfDay, 18.5f, 0.01f);
        CHECK(parsed.weather == WeatherKind::Rain);
        CHECK(parsed.objects[1].kind == EditorObjectKind::Building);
        CHECK_NEAR(parsed.objects[1].yawDeg, 45.0f, 0.01f);
        CHECK(parsed.objects[3].variant == 1);
        const char* path = "/tmp/ne_test_layout.txt";
        std::string error;
        CHECK(SaveEditorLayoutFile(path, editor.layout, error));
        EditorLayout loaded;
        CHECK(LoadEditorLayoutFile(path, loaded, error));
        CHECK(loaded.objects.size() == 4);
        CHECK(!LoadEditorLayoutFile("/tmp/ne_no_layout.txt", loaded,
                                    error));
        CHECK(!error.empty());
        // Delete-nearest by footprint.
        CHECK(editor.DeleteNearest({30.5f, 8.0f, 1.5f}) != 0);
        CHECK(editor.layout.objects.size() == 3);
        CHECK(editor.DeleteNearest({500, 500, 0}) == 0);
    }

    // Session integration: night rain match, F1 editor fly +
    // place/delete every kind, save, reload into a fresh session.
    {
        const char* layoutPath = "/tmp/ne_test_editor_layout.txt";
        std::remove(layoutPath);
        MapSession session;
        session.match.botCount = 0;
        session.match.squadBotCount = 0; // legacy solo
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        session.match.timeOfDay = 23.0f; // night
        session.match.dayLengthSec = 0.0f; // frozen for asserts
        session.match.weather = WeatherKind::Rain;
        session.match.editorLayoutPath = layoutPath;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        if (!session.loaded()) return;
        session.Spawn();
        CHECK(session.Environment().nightFactor > 0.9f);
        CHECK(session.Environment().rainIntensity01 > 0.5f);
        MapInput idle;
        session.Tick(idle, kDt);
        CHECK(session.Rain().ActiveCount() > 400);
        // F2 weather + F3 time keys.
        MapInput weatherKey;
        weatherKey.weatherCycle = true;
        session.Tick(weatherKey, kDt);
        CHECK(session.Environment().weather == WeatherKind::Storm);
        session.Tick(idle, kDt);
        MapInput timeKey;
        timeKey.timeAdvance = true;
        session.Tick(timeKey, kDt);
        CHECK_NEAR(session.Environment().timeOfDay, 0.0f, 0.01f);

        // Enter editor, fly forward/up, aim down at the floor.
        const size_t brushesBefore = session.map.world.BrushCount();
        MapInput toggle;
        toggle.editorToggle = true;
        session.Tick(toggle, kDt);
        CHECK(session.EditorActive());
        CHECK(!session.WeaponVisible());
        const ne::Vec3 camBefore = session.CameraEye();
        MapInput fly;
        fly.moveForward = 1.0f;
        fly.editorUp = true;
        for (int i = 0; i < 12; ++i) session.Tick(fly, kDt);
        CHECK((session.CameraEye() - camBefore).Length() > 2.0f);
        MapInput aimDown;
        aimDown.lookDY = 400.0f; // pitch down hard
        session.Tick(aimDown, kDt);
        CHECK(session.CameraPitchDeg() < -40.0f);
        CHECK(session.EditorAimPoint().z < 1.0f); // floor

        auto place = [&](MapInput in) {
            in.editorPlace = true;
            session.Tick(in, kDt);
            session.Tick(idle, kDt);
            // Strafe sideways so placements do not stack.
            MapInput strafe;
            strafe.moveRight = 1.0f;
            for (int i = 0; i < 8; ++i) session.Tick(strafe, kDt);
        };
        place(MapInput{}); // prop crate (default selection)
        CHECK(session.Editor().layout.objects.size() == 1);
        CHECK(session.map.world.BrushCount() == brushesBefore + 1);
        MapInput cycleKind;
        cycleKind.editorCycleKind = true;
        session.Tick(cycleKind, kDt);
        session.Tick(idle, kDt);
        CHECK(session.Editor().selectedKind ==
              EditorObjectKind::Building);
        place(MapInput{});
        CHECK(session.Editor().layout.objects.size() == 2);
        // Hollow building = 8 collision boxes (walls/door/roof).
        CHECK(session.map.world.BrushCount() ==
              brushesBefore + 1 + 8);
        session.Tick(cycleKind, kDt);
        session.Tick(idle, kDt);
        place(MapInput{}); // vehicle
        CHECK(session.Vehicles().size() == 1);
        CHECK(session.Vehicles()[0].editorId != 0);
        session.Tick(cycleKind, kDt);
        session.Tick(idle, kDt);
        MapInput variant;
        variant.editorCycleVariant = 1; // health loot
        session.Tick(variant, kDt);
        place(MapInput{});
        CHECK(session.Loot().size() == 1);
        CHECK(session.Loot()[0].kind == LootKind::HealItem);
        CHECK(session.Loot()[0].editorId != 0);

        // Save via F5, delete the loot, load via F9 restores it.
        MapInput save;
        save.editorSave = true;
        session.Tick(save, kDt);
        session.Tick(idle, kDt);
        // Strafe back so the aim point is over the loot again.
        MapInput strafeBack;
        strafeBack.moveRight = -1.0f;
        for (int i = 0; i < 8; ++i) session.Tick(strafeBack, kDt);
        MapInput del;
        del.editorDelete = true;
        session.Tick(del, kDt);
        session.Tick(idle, kDt);
        CHECK(session.Editor().layout.objects.size() == 3);
        MapInput load;
        load.editorLoad = true;
        session.Tick(load, kDt);
        session.Tick(idle, kDt);
        CHECK(session.Editor().layout.objects.size() == 4);
        CHECK(session.Loot().size() == 1);
        // Layout env snapshot applied (storm at midnight saved).
        CHECK(session.LayoutEnvironmentApplied());

        // Exit editor: back to the player body, weapon up.
        session.Tick(toggle, kDt);
        CHECK(!session.EditorActive());
        CHECK(session.WeaponVisible());

        // Fresh session auto-loads the saved layout on spawn.
        MapSession session2;
        session2.match = session.match;
        session2.match.timeOfDay = 10.5f;
        session2.match.weather = WeatherKind::Clear;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session2.map,
                          error));
        session2.Spawn();
        CHECK(session2.Editor().layout.objects.size() == 4);
        CHECK(session2.Vehicles().size() == 1);
        CHECK(session2.Loot().size() == 1);
        CHECK(session2.map.world.BrushCount() ==
              brushesBefore + 1 + 8);
        CHECK(session2.LayoutEnvironmentApplied());
        CHECK(session2.Environment().weather ==
              WeatherKind::Storm);
    }
}


static void TestSquadSystem() {
    using namespace ne;
    using namespace ne::app;

    // ---- party of 4: slots, bot fill, cap, slot reuse ----------
    {
        game::SquadParty party;
        CHECK(party.AddMember(1, "CHARLES", game::MemberKind::Local,
                              0) == 0);
        CHECK(party.FillWithBots({{100, "VIPER"}, {101, "HAVOC"},
                              {102, "JACKAL"}}) == 3);
        CHECK(party.Size() == 4 && party.IsFull());
        CHECK(party.AddMember(9, "EXTRA", game::MemberKind::Lan) ==
              -1);
        CHECK(party.Leader()->id == 1);
        CHECK(party.Member(100)->kind == game::MemberKind::Bot);
        CHECK(party.Member(100)->slot == 1);
        CHECK(party.Member(102)->slot == 3);
        CHECK(party.RemoveMember(101));
        CHECK(party.Size() == 3);
        CHECK(party.AddMember(7, "LANMATE", game::MemberKind::Lan) ==
              2); // freed slot reused
        CHECK(party.IsMember(7) && !party.IsMember(101));
    }

    // ---- HUD rows: health, armor, distance, downed, speaking ---
    {
        game::SquadParty party;
        party.AddMember(1, "YOU", game::MemberKind::Local, 0);
        party.AddMember(2, "VIPER", game::MemberKind::Bot, 1);
        party.SyncMember(1, {0, 0, 0}, 80, 100, 50,
                         game::MemberState::Alive);
        party.SyncMember(2, {30, 40, 0}, 25, 100, 0,
                         game::MemberState::Alive);
        party.SetSpeaking(2, true, 0.7f);
        auto rows = party.HudRows(1);
        CHECK(rows.size() == 2);
        CHECK(rows[0].isLocal && rows[0].name == "YOU");
        CHECK_NEAR(rows[0].health01, 0.8f, 0.001f);
        CHECK_NEAR(rows[0].armor01, 0.5f, 0.001f);
        CHECK_NEAR(rows[1].distance, 50.0f, 0.01f);
        CHECK(rows[1].speaking);
        CHECK_NEAR(rows[1].voiceLevel, 0.7f, 0.001f);
        // Downed arms bleedout; row shows the bleedout fraction.
        party.SyncMember(2, {30, 40, 0}, 0, 100, 0,
                         game::MemberState::Downed);
        CHECK(party.Member(2)->Downed());
        CHECK_NEAR(party.Member(2)->bleedoutRemaining,
                   party.cfg.bleedoutSec, 0.001f);
        party.Update(15.0f);
        rows = party.HudRows(1);
        CHECK_NEAR(rows[1].bleedout01, 0.75f, 0.01f);
        // Revive channel: hold still in range for reviveTimeSec.
        party.SyncMember(1, {29, 40, 0}, 80, 100, 50,
                         game::MemberState::Alive);
        CHECK(party.NearestDownedTeammate(1, 10.0f) != nullptr);
        CHECK(party.StartRevive(1, 2));
        bool completed = false;
        for (int i = 0; i < 600 && party.ReviveActive(); ++i)
            completed = party.UpdateRevive(1.0f / 60.0f, 0.0f) ==
                        game::ReviveResult::Completed;
        CHECK(completed);
        CHECK(!party.Member(2)->Downed());
        CHECK_NEAR(party.Member(2)->health, party.cfg.reviveHealth,
                   0.001f);
        // Interrupt: moving reviver breaks the channel.
        party.SyncMember(2, {30, 40, 0}, 0, 100, 0,
                         game::MemberState::Downed);
        CHECK(party.StartRevive(1, 2));
        party.UpdateRevive(0.5f, 0.0f);
        CHECK(party.ReviveActive());
        party.UpdateRevive(0.1f, 3.0f); // reviver sprinting
        CHECK(!party.ReviveActive());
        // Bleedout expiry is reported to the authority.
        party.Update(party.cfg.bleedoutSec + 1.0f);
        bool expired = false;
        for (const auto& e : party.DrainEvents())
            expired = expired || e.type == game::SquadEvent::Type::
                                            BleedoutExpired;
        CHECK(expired);
    }

    // ---- pings: one per owner, replace, rate limit, clear, life -
    {
        game::SquadParty party;
        party.AddMember(1, "YOU", game::MemberKind::Local, 0);
        party.AddMember(2, "VIPER", game::MemberKind::Bot, 1);
        CHECK(party.PlacePing(1, game::PingKind::Go, {10, 0, 0}));
        CHECK(party.PlacePing(2, game::PingKind::Enemy, {20, 0, 0}));
        CHECK(party.Pings().size() == 2);
        CHECK(!party.PlacePing(1, game::PingKind::Loot, {11, 0, 0}));
        party.Update(party.cfg.pingRateLimitSec + 0.01f);
        CHECK(party.PlacePing(1, game::PingKind::Loot, {11, 0, 0}));
        CHECK(party.Pings().size() == 2); // replaced, not stacked
        bool lootPing = false;
        for (const auto& ping : party.Pings())
            lootPing = lootPing || (ping.ownerId == 1 &&
                                    ping.kind == game::PingKind::Loot);
        CHECK(lootPing);
        CHECK(party.ClearPing(1));
        CHECK(party.Pings().size() == 1);
        party.Update(party.cfg.pingLifeSec + 0.1f);
        CHECK(party.Pings().empty()); // expired
        CHECK(std::string(game::PingKindLabel(game::PingKind::Enemy)) ==
              "ENEMY");
    }

    // ---- formation + follow math --------------------------------
    {
        using game::Formation;
        Vec3 slot1 = game::FormationOffset(1, Formation::Wedge, 4.5f);
        Vec3 slot2 = game::FormationOffset(2, Formation::Wedge, 4.5f);
        CHECK(slot1.x < 0 && slot1.y > 0); // behind-left of leader
        CHECK(slot2.x < 0 && slot2.y < 0); // behind-right
        Vec3 line = game::FormationOffset(2, Formation::Line, 4.0f);
        CHECK_NEAR(line.x, 0.0f, 0.001f);
        CHECK_NEAR(std::fabs(line.y), 5.6f, 0.001f);
        Vec3 col = game::FormationOffset(3, Formation::Column, 4.0f);
        CHECK_NEAR(col.x, -15.6f, 0.001f);
        // Leader facing +Y: wedge slot rotates with the leader.
        Vec3 target = game::FormationTarget({100, 100, 0}, 90.0f, 1,
                                            Formation::Wedge, 4.5f);
        CHECK(target.y < 100.0f && target.x < 100.0f);
        // Follow: at slot = hold, farFollow = sprint/catch-up/teleport.
        game::FollowConfig followCfg;
        // Slot 1 wedge point for a leader at origin facing +X.
        Vec3 slotPoint = game::FormationTarget({0, 0, 0}, 0, 1,
                                               Formation::Wedge,
                                               4.5f);
        auto hold = game::ComputeFollow(slotPoint, {0, 0, 0}, 0,
                                        {0, 0, 0}, 1, followCfg);
        CHECK(hold.holdPosition && hold.speed == 0.0f);
        auto walk = game::ComputeFollow({-9, 4, 0}, {0, 0, 0}, 0,
                                        {0, 0, 0}, 1, followCfg);
        CHECK(!walk.holdPosition && walk.speed > 2.0f &&
              walk.speed < 6.0f);
        auto sprint = game::ComputeFollow({-25, 0, 0}, {0, 0, 0}, 0,
                                          {0, 0, 0}, 1, followCfg);
        CHECK(sprint.speed > 6.5f && sprint.sprinting);
        auto farFollow = game::ComputeFollow({-100, 0, 0}, {0, 0, 0}, 0,
                                       {0, 0, 0}, 1, followCfg);
        CHECK(farFollow.teleportSuggested);
        // Separation pushes away from a close neighbour.
        Vec3 sep = game::SeparationOffset({0, 0, 0}, {{0.5f, 0, 0}});
        CHECK(sep.x < -0.1f);
        CHECK(game::ParseFormation("column") == Formation::Column);
        CHECK(game::ParseFormation("junk") == Formation::Wedge);
    }

    // ---- HUD projection + minimap -------------------------------
    {
        // Eye at origin looking +X (yaw 0): ahead = centre screen.
        auto ahead = game::ProjectWorldToScreen(
            {50, 0, 1.6f}, {0, 0, 1.6f}, 0, 0, 75, 16.0f / 9.0f,
            1920, 1080);
        CHECK(ahead.onScreen);
        CHECK_NEAR(ahead.x, 960.0f, 2.0f);
        CHECK_NEAR(ahead.y, 540.0f, 2.0f);
        CHECK_NEAR(ahead.distance, 50.0f, 0.01f);
        // Behind: clamped to an edge, flagged off-screen.
        auto behind = game::ProjectWorldToScreen(
            {-50, 0, 1.6f}, {0, 0, 1.6f}, 0, 0, 75, 16.0f / 9.0f,
            1920, 1080);
        CHECK(!behind.onScreen);
        CHECK(behind.x >= 36.0f && behind.x <= 1920.0f - 36.0f);
        CHECK(behind.y >= 36.0f && behind.y <= 1080.0f - 36.0f);
        // Minimap: north-up, clamped to the box.
        auto mp = game::WorldToMinimap({0, 50, 0}, {-100, -100, 0},
                                       {100, 100, 0}, 1000, 20, 200);
        CHECK_NEAR(mp.x, 1100.0f, 0.01f);
        CHECK_NEAR(mp.y, 70.0f, 0.01f); // +Y is up on the map
        CHECK(!mp.clamped);
        mp = game::WorldToMinimap({10000, 0, 0}, {-100, -100, 0},
                                  {100, 100, 0}, 1000, 20, 200);
        CHECK_NEAR(mp.x, 1200.0f, 0.01f); // clamped east edge
        CHECK(mp.clamped);
    }

    // ---- voice: mu-law, meter, stub capture, PTT packets --------
    {
        for (float v : {-0.9f, -0.25f, 0.0f, 0.25f, 0.9f}) {
            float back = audio::MuLawDecodeSample(audio::MuLawEncodeSample(v));
            CHECK_NEAR(back, v, 0.03f);
        }
        audio::LevelMeter meter;
        float silence[320] = {};
        meter.Update(silence, 320);
        CHECK(meter.Level01() < 0.01f);
        float tone[320];
        for (int i = 0; i < 320; ++i)
            tone[i] = 0.5f * std::sin(2.0f * 3.14159265f * 220.0f *
                                       i / 16000.0f);
        for (int f = 0; f < 10; ++f) meter.Update(tone, 320);
        CHECK(meter.Level01() > 0.3f);
        CHECK(meter.Db() > -20.0f && meter.Db() < 0.0f);

        audio::StubVoiceCapture stub;
        CHECK(!stub.Available()); // honest: no mic API yet
        float frame[320];
        CHECK(stub.ReadFrame(frame, 320));
        CHECK(frame[0] == 0.0f && frame[100] == 0.0f);
        stub.mode = audio::StubVoiceCapture::Mode::TestTone;
        stub.ReadFrame(frame, 320);
        float peak = 0;
        for (float v : frame) peak = std::max(peak, std::fabs(v));
        CHECK(peak > 0.1f);

        // PTT: packets flow while held, End packet on release.
        audio::VoiceChat voice;
        voice.SetLocalId(1);
        voice.SetPushToTalk(true);
        for (int i = 0; i < 30; ++i) voice.Tick(1.0f / 60.0f, &stub);
        auto packets = voice.DrainOutgoing();
        CHECK(packets.size() >= 20); // ~0.5 s at 50 packets/s
        CHECK(packets[0].flags & audio::kVoiceFlagStart);
        CHECK(voice.Transmitting());
        CHECK(voice.LocalLevel01() > 0.1f); // test tone on meter
        voice.SetPushToTalk(false);
        voice.Tick(1.0f / 60.0f, &stub);
        packets = voice.DrainOutgoing();
        CHECK(packets.size() == 1);
        CHECK(packets[0].flags & audio::kVoiceFlagEnd);
        CHECK(!voice.Transmitting());
        // Packet wire round-trip.
        std::vector<uint8_t> bytes =
            audio::SerializeVoicePacket(packets[0]);
        CHECK(!bytes.empty());
        audio::VoicePacket decoded;
        CHECK(audio::ParseVoicePacket(bytes.data(), bytes.size(),
                                      decoded));
        CHECK(decoded.senderId == 1 && decoded.seq == packets[0].seq);
        CHECK(!audio::ParseVoicePacket(bytes.data(), 3, decoded));
    }

    // ---- voice receive: jitter buffer, order, concealment -------
    {
        audio::VoiceChat rx;
        rx.SetLocalId(1);
        auto makePacket = [](uint32_t seq) {
            audio::VoicePacket p;
            p.senderId = 2;
            p.seq = seq;
            p.payload.assign(
                audio::kVoiceFrameSamples,
                audio::MuLawEncodeSample(0.1f + float(seq) * 0.1f));
            return p;
        };
        // Out of order + duplicate: playback waits for jitter depth.
        rx.OnPacket(makePacket(0));
        rx.OnPacket(makePacket(2));
        rx.OnPacket(makePacket(1));
        rx.OnPacket(makePacket(1)); // duplicate dropped
        CHECK(rx.Stats().packetsDropped >= 1);
        CHECK(rx.IsSpeaking(2));
        CHECK(rx.AnyoneSpeaking());
        for (int i = 0; i < 10; ++i) rx.Tick(0.02f, nullptr);
        auto frames = rx.DrainPlayback();
        CHECK(frames.size() == 3);
        // Amplitude encodes seq: playback must be 0,1,2 in order.
        CHECK(std::fabs(frames[0].samples[0] - 0.1f) < 0.05f);
        CHECK(std::fabs(frames[1].samples[0] - 0.2f) < 0.05f);
        CHECK(std::fabs(frames[2].samples[0] - 0.3f) < 0.05f);
        // Gap: seq 4 without 3 -> silence concealment, then 4.
        rx.OnPacket(makePacket(4));
        for (int i = 0; i < 12; ++i) rx.Tick(0.02f, nullptr);
        frames = rx.DrainPlayback();
        bool sawConceal = false, sawFour = false;
        for (const auto& f : frames) {
            sawConceal = sawConceal || f.concealed;
            sawFour = sawFour ||
                      std::fabs(f.samples[0] - 0.5f) < 0.05f;
        }
        CHECK(sawConceal && sawFour);
        // Own packets and muted senders are dropped.
        audio::VoicePacket own = makePacket(9);
        own.senderId = 1;
        rx.OnPacket(own);
        rx.MuteSender(2, true);
        rx.OnPacket(makePacket(10));
        for (int i = 0; i < 10; ++i) rx.Tick(0.02f, nullptr);
        CHECK(rx.DrainPlayback().empty());
    }

    // ---- mixer voice stream -------------------------------------
    {
        audio::Mixer mixer;
        std::vector<float> samples(1600, 0.5f); // 100 ms at 16 kHz
        mixer.PushVoiceSamples(7, samples.data(), 1600, 16000, 1.0f);
        CHECK(mixer.VoiceStreamCount() == 1);
        CHECK(mixer.VoiceBufferedSamples(7) == 1600);
        std::vector<float> out(4800 * 2, 0.0f); // 100 ms stereo 48k
        mixer.Mix(out.data(), 4800);
        float peak = 0;
        for (float v : out) peak = std::max(peak, std::fabs(v));
        CHECK(peak > 0.05f); // voice reached the mix
        CHECK(mixer.VoiceBufferedSamples(7) < 100);
        mixer.PushVoiceSamples(7, samples.data(), 1600, 16000, 1.0f);
        mixer.ClearVoiceStream(7);
        CHECK(mixer.VoiceStreamCount() == 0);
    }

    // ---- net snapshot carries squad + downed --------------------
    {
        net::Snapshot snap;
        snap.tick = 10;
        net::EntityState e;
        e.id = 5;
        e.position = {1, 2, 0};
        e.health = 0;
        e.alive = true;
        e.moveState = uint8_t(game::MoveState::Downed);
        e.squadId = 2;
        e.squadSlot = 3;
        snap.entities.push_back(e);
        net::BitWriter w;
        net::WriteSnapshot(w, snap, nullptr);
        net::BitReader r{w.data.data(), w.data.size()};
        net::Snapshot decoded;
        CHECK(net::ReadSnapshot(r, decoded, nullptr));
        CHECK(decoded.entities.size() == 1);
        CHECK(decoded.entities[0].squadId == 2);
        CHECK(decoded.entities[0].squadSlot == 3);
        CHECK(decoded.entities[0].Downed());
    }

    // ---- session integration: solo party of 4 -------------------
    {
        MapSession session;
        session.match.botCount = 4;      // one enemy squad
        session.match.squadBotCount = 3; // + 3 bot squadmates
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        session.match.playerName = "CHARLES";
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        session.Spawn();
        CHECK(session.Bots().size() == 7);
        CHECK(session.Squad().Size() == 4);
        CHECK(session.Squad().Member(session.LocalSquadId())->name ==
              "CHARLES");
        int squadBots = 0, enemyBots = 0;
        for (const Bot& bot : session.Bots()) {
            if (bot.isSquadmate) {
                ++squadBots;
                CHECK(bot.squadId == 0);
                CHECK(bot.squadSlot >= 1 && bot.squadSlot <= 3);
                // Spawned in formation near the player.
                CHECK((bot.position - session.player.s.position)
                          .Length() < 12.0f);
            } else {
                ++enemyBots;
                CHECK(bot.squadId == 1);
            }
        }
        CHECK(squadBots == 3 && enemyBots == 4);
        CHECK(session.PlayersAlive() == 8);
        auto rows = session.SquadHudRows();
        CHECK(rows.size() == 4);
        CHECK(rows[0].isLocal);

        // Ping from aim (facing +X at the wall): placed, queued for
        // LAN relay, squad bots take the order.
        MapInput input;
        input.pingPressed = true;
        session.Tick(input, 1.0f / 60.0f);
        CHECK(session.SquadPings().size() == 1);
        CHECK(session.DrainLocalPings().size() == 1);
        bool ordered = false;
        for (const Bot& bot : session.Bots())
            ordered = ordered ||
                      (bot.isSquadmate && bot.squadOrderTimer > 0.0f);
        CHECK(ordered);
        // Pinging the same spot again clears the mark.
        for (int i = 0; i < 40; ++i)
            session.Tick(MapInput{}, 1.0f / 60.0f);
        session.Tick(input, 1.0f / 60.0f);
        CHECK(session.SquadPings().empty());

        // Voice PTT with the test-tone stub: packets + meter.
        session.match.voiceTestTone = true;
        session.Spawn(); // re-arm capture in test-tone mode
        MapInput talk;
        talk.voicePushToTalk = true;
        for (int i = 0; i < 30; ++i)
            session.Tick(talk, 1.0f / 60.0f);
        CHECK(session.VoiceTransmitting());
        CHECK(session.VoiceLevel01() > 0.05f);
        CHECK(session.DrainVoicePackets().size() >= 15);
        session.Tick(MapInput{}, 1.0f / 60.0f); // release
        CHECK(!session.VoiceTransmitting());
    }

    // ---- session: downed + bot revive + player revive -----------
    {
        MapSession session;
        session.match.botCount = 0;
        session.match.squadBotCount = 3;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        session.Spawn();
        // Lethal damage with squad up: downed, not dead.
        session.DamagePlayer(1000.0f, 999);
        CHECK(session.player.s.alive);
        CHECK(session.PlayerDowned());
        CHECK(session.PlayerBleedoutRemaining() > 30.0f);
        CHECK(!session.WeaponVisible());
        // A bot squadmate comes and revives (8 s channel).
        bool revived = false;
        for (int i = 0; i < 60 * 30 && !revived; ++i) {
            session.Tick(MapInput{}, 1.0f / 60.0f);
            revived = !session.PlayerDowned() &&
                      session.player.s.alive;
        }
        CHECK(revived);
        CHECK(session.player.s.health >= 29.0f);

        // Down a squad bot; player holds E to revive.
        Bot* mate = nullptr;
        for (Bot& bot : session.Bots())
            if (bot.isSquadmate) mate = &bot;
        CHECK(mate != nullptr);
        mate->position = session.player.s.position + ne::Vec3{1.5f, 0, 0};
        mate->armor = 0;
        session.DamageBot(*mate, 1000.0f, 999);
        CHECK(mate->alive && mate->downed);
        // Keep the other bots from stealing the revive: down them
        // too is messy - instead stand on the target and hold E;
        // either the player or a bot completes it, both prove the
        // channel. Player prompt must exist first.
        CHECK(session.RevivePromptTarget() != nullptr);
        MapInput hold;
        hold.interact = true;
        bool mateUp = false;
        for (int i = 0; i < 60 * 20 && !mateUp; ++i) {
            session.Tick(hold, 1.0f / 60.0f);
            mateUp = mate->alive && !mate->downed;
        }
        CHECK(mateUp);
        CHECK(mate->health >= 29.0f);
    }

    // ---- session: squad wipe + follow ----------------------------
    {
        MapSession session;
        session.match.botCount = 0;
        session.match.squadBotCount = 1;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        session.Spawn();
        Bot* mate = nullptr;
        for (Bot& bot : session.Bots())
            if (bot.isSquadmate) mate = &bot;
        CHECK(mate != nullptr);
        // Follow: teleport the player across the room; the bot
        // closes the distance (formation slot behind the leader).
        session.player.s.position = {6.0f, 5.0f, 0.05f};
        const float before =
            (mate->position - session.player.s.position).Length();
        for (int i = 0; i < 60 * 8; ++i)
            session.Tick(MapInput{}, 1.0f / 60.0f);
        const float after =
            (mate->position - session.player.s.position).Length();
        CHECK(after < before);
        CHECK(after < 8.0f);
        // Wipe: mate downed, then player downed -> both die.
        mate->armor = 0;
        session.DamageBot(*mate, 1000.0f, 999);
        CHECK(mate->downed);
        session.DamagePlayer(1000.0f, 999);
        for (int i = 0; i < 60 * 2; ++i)
            session.Tick(MapInput{}, 1.0f / 60.0f);
        CHECK(!session.player.s.alive);
        CHECK(!mate->alive);
    }

    // ---- session: LAN squad roster + relayed ping/voice ---------
    {
        MapSession session;
        session.match.botCount = 0;
        session.match.squadBotCount = 0; // LAN: humans only
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        session.Spawn();
        session.SetLanSquad(5, 1, {{5, "CHARLES", 1},
                                   {6, "VIPER", 2},
                                   {7, "HAVOC", 0}});
        CHECK(session.Squad().Size() == 3);
        CHECK(session.LocalSquadId() == 5);
        CHECK(session.Squad().Member(5)->slot == 1);
        CHECK(session.Squad().Member(7)->slot == 0);
        // Remote positions feed HUD distance.
        RemotePlayer remote;
        remote.id = 6;
        remote.name = "VIPER";
        remote.position = session.player.s.position + Vec3{30, 0, 0};
        remote.alive = true;
        remote.health = 60;
        remote.squadId = 1;
        remote.squadSlot = 2;
        session.SetRemotePlayers({remote});
        session.Tick(MapInput{}, 1.0f / 60.0f);
        auto rows = session.SquadHudRows();
        CHECK(rows.size() == 3);
        bool sawViper = false;
        for (const auto& row : rows)
            if (row.name == "VIPER") {
                sawViper = true;
                CHECK_NEAR(row.distance, 30.0f, 1.0f);
                CHECK_NEAR(row.health01, 0.6f, 0.01f);
            }
        CHECK(sawViper);
        // Relayed ping from a squadmate lands in the squad.
        game::SquadPing ping;
        ping.ownerId = 6;
        ping.slot = 2;
        ping.kind = game::PingKind::Enemy;
        ping.position = {10, 0, 0};
        ping.life = 12.0f;
        session.OnSquadPing(ping);
        CHECK(session.SquadPings().size() == 1);
        ping.cleared = true;
        session.OnSquadPing(ping);
        CHECK(session.SquadPings().empty());
        // Relayed voice: speaking state + playback frames.
        for (uint32_t seq = 0; seq < 4; ++seq) {
            audio::VoicePacket packet;
            packet.senderId = 6;
            packet.seq = seq;
            packet.payload.assign(audio::kVoiceFrameSamples,
                                  audio::MuLawEncodeSample(0.3f));
            session.OnVoicePacket(packet);
        }
        CHECK(session.Squad().Member(6)->speaking);
        for (int i = 0; i < 20; ++i)
            session.Tick(MapInput{}, 0.02f);
        CHECK(!session.DrainVoicePlayback().empty());
    }
}

static void TestPostMatchAirdrop() {
    using namespace ne::app;
    using namespace ne::game;
    constexpr float kDt = 1.0f / 60.0f;

    // ---- replay recorder: sampling, interpolation, prune, extract
    {
        ReplayRecorder rec;
        rec.cfg.sampleIntervalSec = 0.1f;
        rec.cfg.retainSec = 2.0f;
        rec.Begin(0.0f);
        for (int i = 0; i <= 40; ++i) {
            float t = i * 0.1f;
            if (!rec.Due(t)) continue;
            ReplaySample killer;
            killer.t = t; killer.id = 7;
            killer.position = {t * 2.0f, 0, 0};
            killer.yawDeg = 170.0f + t * 10.0f; // wraps past 180
            killer.pitchDeg = -5.0f;
            killer.health = 80.0f;
            killer.weaponId = 0;
            rec.AddSample(killer);
            ReplaySample victim;
            victim.t = t; victim.id = 0;
            victim.position = {10, 0, 0};
            victim.alive = t < 3.0f;
            rec.AddSample(victim);
            rec.CommitFrame(t);
        }
        rec.AddEvent({2.9f, ReplayEventKind::Hit, 7, 0, {5, 0, 1},
                      34.0f, true});
        CHECK(rec.OldestTime() >= 1.9f); // ring pruned to retainSec
        ReplayClip clip = rec.Extract(2.0f, 4.0f);
        CHECK(clip.Has(7) && clip.Has(0));
        CHECK(clip.EventsBetween(2.0f, 4.0f).size() == 1);
        ReplaySample mid;
        CHECK(clip.SampleAt(7, 2.55f, mid));
        CHECK_NEAR(mid.position.x, 5.1f, 0.05f); // interpolated
        CHECK(!clip.SampleAt(99, 2.5f, mid));
        ReplaySample dead;
        CHECK(clip.SampleAt(0, 3.5f, dead));
        CHECK(!dead.alive);
    }

    // ---- rewards curve + XP level-ups
    {
        PlayerMatchStats local;
        local.kills = 5;
        local.damageDealt = 800.0f;
        local.survivalSec = 900.0f;
        auto win = ComputeRewards(local, 1, 25, true);
        auto mid = ComputeRewards(local, 10, 25, false);
        auto last = ComputeRewards(local, 25, 25, false);
        CHECK(win.totalBp > mid.totalBp && mid.totalBp > last.totalBp);
        CHECK(win.totalXp > mid.totalXp && mid.totalXp > last.totalXp);
        CHECK(win.winBonusBp > 0 && mid.winBonusBp == 0);
        CHECK(win.totalBp == win.placementBp + win.killBp +
                                 win.damageBp + win.survivalBp +
                                 win.winBonusBp);
        CHECK(!win.Lines().empty());
        int level = 1, xp = 900, next = 1000;
        int gained = ApplyXp(level, xp, next, 2500);
        CHECK(gained >= 2);
        CHECK(level == 1 + gained);
        CHECK(xp < next);
        CHECK(FormatSurvival(754.0f) == "12:34");
    }

    // ---- post-match flow: killcam -> recap -> results -> lobby
    {
        ReplayRecorder rec;
        rec.Begin(0.0f);
        for (int i = 0; i <= 60; ++i) {
            float t = i * 0.1f;
            ReplaySample k;
            k.t = t; k.id = 3; k.position = {t, 5, 0};
            k.yawDeg = 90.0f; k.pitchDeg = -3.0f;
            rec.AddSample(k);
            ReplaySample v;
            v.t = t; v.id = 0; v.position = {t, 15, 0};
            v.alive = t < 5.0f;
            rec.AddSample(v);
            rec.CommitFrame(t);
        }
        DeathRecap recap;
        recap.valid = true;
        recap.killerId = 3;
        recap.killerName = "VIPER";
        recap.weapon = "AR-416";
        recap.distanceM = 10.0f;
        recap.timeOfDeath = 5.0f;
        PlayerMatchStats local;
        local.name = "PLAYER"; local.isLocal = true;
        local.kills = 2; local.damageDealt = 300.0f;
        local.survivalSec = 300.0f;
        auto results = BuildResults(42, 7, 25, 100, false, false,
                                    local, {local}, recap);
        CHECK(results.placement == 7);
        CHECK(results.rewards.totalBp > 0);
        CHECK(results.StatLines().size() >= 2);
        CHECK(results.SquadLines().size() == 1);

        PostMatchFlow flow;
        flow.BeginDeath(results, rec.Extract(0.0f, 6.0f));
        CHECK(flow.phase == PostMatchPhase::Killcam);
        flow.Tick(1.0f, false, false);
        auto cam = flow.Camera();
        CHECK(cam.valid && cam.fromKiller);
        CHECK_NEAR(cam.eye.y, 5.0f, 0.01f);
        CHECK_NEAR(cam.eye.z, 1.62f, 0.01f);
        CHECK_NEAR(cam.yawDeg, 90.0f, 0.01f);
        CHECK(flow.SecondsToDeath() > 3.0f);
        auto ev = flow.Tick(0.0f, true, false); // ESC skips killcam
        CHECK(ev.enteredRecap);
        CHECK(flow.phase == PostMatchPhase::Recap);
        ev = flow.Tick(0.0f, false, true);
        CHECK(ev.enteredResults);
        ev = flow.Tick(0.0f, false, true);
        CHECK(ev.backToLobby);
        CHECK(flow.phase == PostMatchPhase::Done);

        // Zone death: no killer track, orbit camera; win: results.
        DeathRecap zoneRecap = recap;
        zoneRecap.killerId = 0xFFFFFFFFu;
        zoneRecap.killerName = "THE ZONE";
        zoneRecap.weapon = "ZONE";
        auto zoneResults = BuildResults(43, 12, 25, 100, false, false,
                                        local, {local}, zoneRecap);
        PostMatchFlow zoneFlow;
        zoneFlow.BeginDeath(zoneResults, rec.Extract(0.0f, 6.0f));
        CHECK(zoneFlow.phase == PostMatchPhase::Killcam);
        zoneFlow.Tick(0.5f, false, false);
        auto orbit = zoneFlow.Camera();
        CHECK(orbit.valid && !orbit.fromKiller);
        // Killcam auto-advances at clip end.
        ev = zoneFlow.Tick(30.0f, false, false);
        CHECK(ev.enteredRecap);

        PostMatchFlow winFlow;
        winFlow.BeginResults(BuildResults(44, 1, 25, 100, true, false,
                                          local, {local}, DeathRecap{}));
        CHECK(winFlow.phase == PostMatchPhase::Results);
        CHECK(winFlow.results.Headline().find("WINNER") == 0);
    }

    // ---- airdrop system: schedule, plane, crate, smoke, loot
    {
        AirdropSystem drops;
        drops.cfg.firstDropSec = 5.0f;
        drops.cfg.intervalSec = 20.0f;
        drops.cfg.maxDrops = 2;
        drops.cfg.warnDistance = 110.0f; // 2 s of plane flight
        drops.cfg.planeAltitude = 65.0f;
        drops.cfg.smokeSec = 10.0f;
        drops.Begin();
        auto ground = [](ne::Vec3) { return 0.0f; };
        uint32_t rng = 12345;
        auto rand01 = [](void* ctx) {
            uint32_t& x = *static_cast<uint32_t*>(ctx);
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            return float(x >> 8) * (1.0f / 16777216.0f);
        };
        bool announced = false, released = false, landed = false,
             smokeOut = false;
        for (int i = 0; i < 60 * 60 && !smokeOut; ++i) {
            auto events = drops.Update(kDt, {0, 0, 0}, 200.0f,
                                       {1.0f, 0, 0}, true, ground,
                                       rand01, &rng);
            for (const auto& e : events) {
                announced |= e.kind == AirdropEventKind::Announced;
                released |= e.kind == AirdropEventKind::Released;
                landed |= e.kind == AirdropEventKind::Landed;
                smokeOut |= e.kind == AirdropEventKind::SmokeOut;
            }
        }
        CHECK(announced && released && landed && smokeOut);
        CHECK(drops.dropsLaunched >= 1);
        CHECK(!drops.crates.empty());
        const AirdropCrate& crate = drops.crates[0];
        CHECK(crate.phase == AirdropPhase::Done);
        CHECK_NEAR(crate.position.z, 0.05f, 0.1f);
        // Drop point stayed inside the zone fraction.
        CHECK(std::sqrt(crate.target.x * crate.target.x +
                        crate.target.y * crate.target.y) <=
              200.0f * drops.cfg.zoneFraction + 1.0f);

        // Smoke puffs while landed.
        AirdropCrate smoking = crate;
        smoking.phase = AirdropPhase::Landed;
        smoking.smokeRemaining = 60.0f;
        auto puffs = AirdropSmokePuffs(smoking, 3.0f, {2, 0, 0});
        CHECK(puffs.size() == 14);
        CHECK(puffs[0].alpha01 > 0.0f);
        CHECK(puffs.back().position.z > smoking.position.z);

        // High-tier loot roll: kitted sniper + armor + heal + ammo.
        auto loot = RollAirdropLoot(rand01, &rng);
        CHECK(loot.size() >= 4);
        CHECK(loot[0].kind == AirdropLootItem::Kind::Weapon);
        CHECK(loot[0].weaponId == 2); // SR-98 crate gun
        CHECK(loot[0].gunAttachments.size() == 2);
        bool armor = false, heal = false;
        for (const auto& item : loot) {
            armor |= item.kind == AirdropLootItem::Kind::Armor &&
                     item.amount >= 100;
            heal |= item.kind == AirdropLootItem::Kind::Heal;
        }
        CHECK(armor && heal);
    }

    // ---- session integration: stats, death -> killcam -> results
    {
        MapSession session;
        session.match.botCount = 8;
        session.match.squadBotCount = 3;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        session.match.airdropFirstSec = 10000.0f; // manual drop only
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        if (!session.loaded()) return;
        session.Spawn();
        for (int i = 0; i < 120; ++i) session.Tick(MapInput{}, kDt);
        CHECK(session.Replay().SampleCount() > 100); // 12 chars @10Hz
        CHECK(session.MatchTime() > 1.5f);

        // Kill credit + headshot/longest-kill stats.
        Bot& victim = session.Bots()[0];
        victim.armor = 0;
        victim.position = session.player.s.position +
                          ne::Vec3{25, 0, 0};
        session.DamageBot(victim, 60.0f, 0, "SR-98", false);
        CHECK(session.LocalStats().damageDealt >= 59.0f);
        session.DamageBot(victim, 1000.0f, 0, "SR-98", true);
        if (victim.downed) // squadmates up: finish it
            session.DamageBot(victim, 1000.0f, 0, "SR-98", true);
        CHECK(!victim.alive);
        CHECK(session.Kills() == 1);
        CHECK(session.LocalStats().headshots == 1);
        CHECK(session.LocalStats().longestKillM > 20.0f);

        // Airdrop in-session: plane -> crate -> high-tier loot.
        ne::Vec3 dropAt = session.player.s.position +
                          ne::Vec3{3, 3, 0};
        dropAt.z = session.player.s.position.z;
        session.LaunchAirdropAt(dropAt, 0.0f);
        CHECK(session.Airdrops().crates.size() == 1);
        bool landed = false;
        for (int i = 0; i < 60 * 40 && !landed; ++i) {
            session.player.s.health = 100.0f; // bots are shooting
            session.player.s.downed = false;
            session.Tick(MapInput{}, kDt);
            landed = session.Airdrops().crates[0].phase ==
                     AirdropPhase::Landed;
        }
        CHECK(landed);
        CHECK(session.Airdrops().crates[0].Smoking());
        const LootPickup* crateGun = nullptr;
        int airdropLoot = 0;
        for (const LootPickup& loot : session.Loot()) {
            if (!loot.fromAirdrop || loot.taken) continue;
            ++airdropLoot;
            if (loot.kind == LootKind::Weapon) crateGun = &loot;
        }
        CHECK(airdropLoot >= 4);
        CHECK(crateGun != nullptr);
        if (crateGun) {
            CHECK(crateGun->weaponId == 2); // SR-98
            int attachCount = 0;
            for (int a : crateGun->attachments)
                if (a >= 0) ++attachCount;
            CHECK(attachCount == 2); // 4x + suppressor
            // Loot it: stand on the gun and pick it up.
            session.player.s.position = crateGun->position;
            CHECK(session.PickupNearbyLoot());
            CHECK(session.CurrentWeapon().def->name == "SR-98");
        }

        // Death: killer bot shoots the player down (no squadmates
        // up -> straight to killcam, not downed).
        for (Bot& bot : session.Bots())
            if (bot.isSquadmate) {
                bot.alive = false;
                bot.downed = false;
            }
        Bot& killer = session.Bots()[1];
        killer.position = session.player.s.position +
                          ne::Vec3{18, 0, 0};
        killer.yawDeg = 180.0f;
        session.Tick(MapInput{}, kDt); // record killer position
        session.DamagePlayer(40.0f, killer.id, "shot", "AR-416",
                             false);
        session.DamagePlayer(1000.0f, killer.id, "shot", "AR-416",
                             true);
        CHECK(!session.player.s.alive);
        CHECK(session.MatchOver());
        CHECK(session.Placement() >= 1);
        const PostMatchFlow& pm = session.PostMatch();
        CHECK(pm.phase == PostMatchPhase::Killcam);
        CHECK(pm.results.valid);
        CHECK(pm.results.recap.valid);
        CHECK(pm.results.recap.killerId == killer.id);
        CHECK(pm.results.recap.killerName == killer.name);
        CHECK(pm.results.recap.weapon == "AR-416");
        CHECK(pm.results.recap.headshot);
        CHECK(pm.results.recap.distanceM > 10.0f);
        CHECK(pm.results.recap.hits.size() >= 1);
        CHECK(pm.results.local.kills == 1);
        CHECK(pm.results.local.damageDealt >= 59.0f);
        CHECK(pm.results.local.survivalSec > 1.0f);
        CHECK(pm.results.squad.size() == 4); // player + 3 squad bots
        CHECK(pm.results.rewards.totalBp > 0);
        CHECK(pm.results.rewards.totalXp > 0);
        CHECK(!pm.clip.Empty());
        CHECK(pm.clip.Has(killer.id) && pm.clip.Has(0));
        // Killcam camera sits at the killer's recorded eyes
        // (seek to just before the fatal moment first).
        for (int i = 0; i < 60 * 5; ++i)
            session.Tick(MapInput{}, kDt);
        CHECK(session.CameraEye().x > killer.position.x - 3.0f);
        CHECK_NEAR(session.CameraYawDeg(), 180.0f, 25.0f);

        // ESC skip -> recap, Enter -> results, Enter -> done.
        MapInput skip;
        skip.postMatchSkip = true;
        session.Tick(skip, kDt);
        CHECK(pm.phase == PostMatchPhase::Recap);
        session.Tick(MapInput{}, kDt); // release edge
        MapInput confirm;
        confirm.postMatchConfirm = true;
        session.Tick(confirm, kDt);
        CHECK(pm.phase == PostMatchPhase::Results);
        session.Tick(MapInput{}, kDt);
        session.Tick(confirm, kDt);
        CHECK(pm.phase == PostMatchPhase::Done);

        // Finalize returns the same card (lobby pays it once).
        auto finalResults = session.FinalizeResults(false);
        CHECK(finalResults.valid);
        CHECK(finalResults.matchId == pm.results.matchId);

        // Lobby: rewards applied to BP/XP exactly once + Results UI.
        using namespace engine::lobby;
        ItemCatalog catalog;
        Lobby lobby(catalog);
        lobby.inventory().grant("bp", 100);
        lobby.profile().level = 3;
        lobby.profile().xp = 0;
        lobby.profile().xpForNextLevel = 100000;
        CHECK(lobby.showResults(finalResults));
        CHECK(lobby.screen() == Screen::Results);
        CHECK(lobby.inventory().currency("bp") ==
              100 + finalResults.rewards.totalBp);
        CHECK(lobby.profile().xp == finalResults.rewards.totalXp);
        CHECK(lobby.lastResults().rewardsApplied);
        // Re-delivery does not double-pay.
        CHECK(!lobby.showResults(finalResults));
        CHECK(lobby.inventory().currency("bp") ==
              100 + finalResults.rewards.totalBp);
        auto ui = lobby.buildUi();
        CHECK(ui != nullptr);
        CHECK(ui->find("results_title") != nullptr);
        CHECK(ui->find("results_lobby") != nullptr);
        lobby.back(); // ESC: Results -> showcase
        CHECK(lobby.screen() == Screen::Showcase);
    }

    // ---- win + quit-early results
    {
        MapSession session;
        session.match.botCount = 4; // one enemy squad
        session.match.squadBotCount = 0;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        session.match.airdropsEnabled = false;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        if (!session.loaded()) return;
        session.Spawn();
        // Quit-early card while alive.
        auto quit = session.FinalizeResults(true);
        CHECK(quit.valid && quit.quitEarly);
        CHECK(quit.placement >= 1);
        CHECK(quit.rewards.totalBp > 0);

        session.Spawn(); // fresh match for the win
        for (Bot& bot : session.Bots()) {
            bot.armor = 0;
            session.DamageBot(bot, 1000.0f, 0, "AR-416", false);
            if (bot.downed)
                session.DamageBot(bot, 1000.0f, 0, "AR-416", false);
        }
        for (int i = 0; i < 30; ++i) session.Tick(MapInput{}, kDt);
        CHECK(session.MatchOver());
        CHECK(session.Placement() == 1);
        CHECK(session.PostMatch().phase == PostMatchPhase::Results);
        CHECK(session.PostMatch().results.won);
        CHECK(session.PostMatch().results.rewards.winBonusBp > 0);
        CHECK(session.Kills() == 4);
    }
}

static void TestProgressionRankedMissionsPass() {
    using namespace engine::lobby;
    // Fixed clock: 2026-01-31 01:00 UTC (season 1, variant-0 boards).
    const std::int64_t now0 = kSeasonAnchor + 30 * kSecondsPerDay + 3600;

    // ---- leagues / divisions
    CHECK(leagueForPoints(0) == League::Bronze);
    CHECK(leagueForPoints(999) == League::Bronze);
    CHECK(leagueForPoints(1000) == League::Silver);
    CHECK(leagueForPoints(6000) == League::Ace);
    CHECK(leagueForPoints(7500) == League::Conqueror);
    CHECK(leagueForPoints(99999) == League::Conqueror);
    CHECK(leagueLabel(0) == "Bronze V");
    CHECK(leagueLabel(999) == "Bronze I");
    CHECK(leagueLabel(1000) == "Silver V");
    CHECK(leagueLabel(2400) == "Gold III");
    CHECK(leagueLabel(7400) == "Ace I");
    CHECK(leagueLabel(7500) == "Conqueror");
    CHECK(leagueInfo(2400).pointsToNextLeague == 600);
    CHECK(leagueInfo(2400).nextLeague == League::Platinum);
    CHECK(!leagueInfo(8000).hasNext);
    CHECK(seasonRewardBp(League::Bronze) == 500);
    CHECK(seasonRewardBp(League::Conqueror) == 20000);

    // ---- ranked delta curve
    auto win = computeRankedDelta(1, 25, 5, 600.0f, true, false);
    CHECK(win.placement == 45);
    CHECK(win.kills == 20);
    CHECK(win.damage == 6);
    CHECK(win.total == 71);
    auto last = computeRankedDelta(25, 25, 0, 0.0f, false, false);
    CHECK(last.total == -25);
    auto tenth = computeRankedDelta(10, 25, 0, 0.0f, false, false);
    CHECK(tenth.total > 0); // top-10 always gains
    auto quit = computeRankedDelta(20, 25, 2, 100.0f, false, true);
    CHECK(quit.quitPenalty == -15);
    CHECK(computeRankedDelta(1, 25, 20, 5000.0f, true, false).kills == 40);

    // ---- seasons + periods
    CHECK(seasonAt(kSeasonAnchor).id == 1);
    CHECK(seasonAt(kSeasonAnchor - 1000).id == 1);
    CHECK(seasonAt(kSeasonAnchor + 60 * kSecondsPerDay).id == 2);
    CHECK(seasonForId(2).name() == "Season 2");
    CHECK(seasonForId(1).daysRemaining(kSeasonAnchor) == 60);
    CHECK(seasonSoftResetPoints(800) == 400);
    CHECK(seasonSoftResetPoints(2000) == 500);
    CHECK(seasonSoftResetPoints(8000) == 6500);
    // 2026-12-28 is a Monday: weekly board rolls at its midnight.
    const std::int64_t monday = kSeasonAnchor + 361 * kSecondsPerDay;
    CHECK(weekPeriod(monday) == weekPeriod(monday + 6 * kSecondsPerDay));
    CHECK(weekPeriod(monday - 1) == weekPeriod(monday) - 1);
    CHECK(secondsUntilWeeklyReset(monday) == 7 * kSecondsPerDay);
    CHECK(secondsUntilDailyReset(monday + 12 * 3600) == 12 * 3600);

    // ---- mission boards (variant 0 at now0)
    auto daily = missionsFor(MissionCadence::Daily, dayPeriod(now0));
    CHECK(daily.size() == 5);
    CHECK(daily[0].id == "daily_kills" && daily[0].target == 5);
    CHECK(daily[1].id == "daily_damage" && daily[1].target == 500);
    CHECK(daily[2].id == "daily_top10" && daily[2].target == 1);
    CHECK(daily[3].id == "daily_revives" && daily[3].target == 2);
    CHECK(daily[4].id == "daily_loot" && daily[4].target == 15);
    auto weekly = missionsFor(MissionCadence::Weekly, weekPeriod(now0));
    CHECK(weekly[0].id == "weekly_kills" && weekly[0].target == 30);
    CHECK(weekly[4].rewardPassXp == 100);

    // ---- applyMatch: missions + pass XP + ranked, deduped
    auto makeResults = [](std::uint64_t matchId, int placement, bool won,
                          int kills, float damage, int revives, int loot) {
        ne::game::PlayerMatchStats local;
        local.name = "PLAYER";
        local.isLocal = true;
        local.kills = kills;
        local.damageDealt = damage;
        local.revives = revives;
        local.lootPickedUp = loot;
        return ne::game::BuildResults(matchId, placement, 25, 100, won,
                                      false, local, {}, {});
    };
    {
        ProgressionState prog;
        auto update = prog.applyMatch(
            makeResults(777, 3, false, 6, 650.0f, 2, 20), true, true, now0);
        CHECK(update.applied && update.ranked);
        CHECK(update.missionsCompleted.size() == 5); // whole daily board
        CHECK(prog.missionState("daily_kills").progress == 5); // capped
        CHECK(prog.missionState("weekly_kills").progress == 6);
        CHECK(prog.missionState("weekly_loot").progress == 20);
        CHECK(prog.missionState("weekly_top10").progress == 1);
        CHECK(update.passXpGained == 32); // 10 + 6*2 kills + 10 top10
        CHECK(prog.pass.xp == 32);
        CHECK(update.rankedDelta.total == 67); // 37 place + 24 + 6
        CHECK(prog.ranked.points == 67);
        CHECK(prog.ranked.matches == 1 && prog.ranked.top10s == 1);
        CHECK(prog.claimableMissions() == 5);
        // Re-delivery of the same match applies nothing.
        auto dup = prog.applyMatch(
            makeResults(777, 3, false, 6, 650.0f, 2, 20), true, true, now0);
        CHECK(!dup.applied);
        CHECK(prog.ranked.points == 67);
        // Claim one mission: pass XP banks, second claim fails.
        MissionDef def;
        int tiers = -1;
        CHECK(prog.claimMission("daily_kills", def, tiers));
        CHECK(def.rewardBp == 200 && def.rewardPassXp == 20);
        CHECK(prog.pass.xp == 52);
        CHECK(!prog.claimMission("daily_kills", def, tiers));
        CHECK(!prog.claimMission("weekly_kills", def, tiers)); // incomplete

        // Next day (Sunday): daily board resets, weekly survives.
        auto nextDay = prog.refresh(now0 + kSecondsPerDay);
        CHECK(nextDay.dailyReset && !nextDay.weeklyReset);
        CHECK(prog.missionState("daily_kills").progress == 0);
        CHECK(!prog.missionState("daily_kills").claimed);
        CHECK(prog.missionState("weekly_kills").progress == 6);
        // Monday: weekly board resets too.
        auto mondayRefresh = prog.refresh(now0 + 2 * kSecondsPerDay);
        CHECK(mondayRefresh.weeklyReset);
        CHECK(prog.missionState("weekly_kills").progress == 0);
        // Clock backwards never resurrects an old board.
        auto back = prog.refresh(now0);
        CHECK(!back.dailyReset && !back.weeklyReset);
    }

    // ---- season pass tiers / rewards / claims
    {
        CHECK(passReward(1, false).amount == 110);
        CHECK(passReward(5, false).isItem);
        CHECK(passReward(5, false).itemDefId == "backpack_desert");
        CHECK(passReward(5, true).currency == "gcoin");
        CHECK(passReward(5, true).amount == 30);
        CHECK(passReward(50, true).itemDefId == "torso_crimson_coat");
        ProgressionState prog;
        prog.refresh(now0);
        CHECK(prog.addPassXp(550) == 5);
        CHECK(prog.pass.tier() == 5);
        CHECK(prog.pass.claimable(5, false));
        CHECK(!prog.pass.claimable(5, true)); // premium not owned
        CHECK(!prog.pass.claimable(6, false)); // tier not reached
        PassReward reward;
        CHECK(prog.claimPassTier(5, false, reward) && reward.isItem);
        CHECK(!prog.claimPassTier(5, false, reward)); // already claimed
        prog.pass.premium = true; // retroactive unlock
        CHECK(prog.pass.claimable(5, true));
        CHECK(prog.claimPassTier(5, true, reward));
        CHECK(reward.currency == "gcoin" && reward.amount == 30);
        CHECK(prog.addPassXp(100000) == kPassTiers - 5); // capped
        CHECK(prog.pass.tier() == kPassTiers);
    }

    // ---- season rollover: reward + soft reset + pass reset
    {
        ProgressionState prog;
        prog.refresh(now0);
        prog.ranked.points = 6500;
        prog.ranked.seasonBestPoints = 6800;
        prog.pass.xp = 2000;
        prog.pass.premium = true;
        prog.missions["daily_kills"] = MissionState{5, true};
        auto rolled = prog.refresh(kSeasonAnchor + 61 * kSecondsPerDay);
        CHECK(rolled.seasonRolled);
        CHECK(rolled.prevSeasonId == 1);
        CHECK(rolled.prevSeasonLeague == League::Ace);
        CHECK(rolled.seasonRewardBp == 12000);
        CHECK(prog.seasonId == 2);
        CHECK(prog.prevSeasonPoints == 6800);
        CHECK(prog.ranked.points == 5000); // 6500 - 1500
        CHECK(prog.ranked.seasonBestPoints == 5000);
        CHECK(prog.pass.xp == 0 && !prog.pass.premium);
        CHECK(prog.missions.empty());
        auto again = prog.refresh(kSeasonAnchor + 62 * kSecondsPerDay);
        CHECK(!again.seasonRolled && again.seasonRewardBp == 0);
    }

    // ---- lobby integration: results -> screens -> claims
    {
        ItemCatalog catalog;
        ItemDef backpack;
        backpack.id = "backpack_desert";
        backpack.name = "Desert Rucksack";
        backpack.slot = Slot::Backpack;
        catalog.add(backpack);
        Lobby lobby(catalog);
        lobby.setClock(now0);
        lobby.inventory().grant("bp", 1000);
        lobby.inventory().grant("gcoin", 700);
        lobby.setRanked(true);
        auto results = makeResults(999, 1, true, 8, 900.0f, 3, 30);
        CHECK(lobby.showResults(results));
        CHECK(lobby.lastResults().ranked);
        CHECK(lobby.progression().ranked.points > 0);
        CHECK(lobby.lastProgressionUpdate().ranked);
        CHECK(lobby.progression().pass.xp == 56); // 10+16+10+20 win
        auto ui = lobby.buildUi();
        CHECK(ui->find("results_ranked") != nullptr);
        CHECK(ui->find("results_pass") != nullptr);
        CHECK(ui->find("results_mission") != nullptr);
        lobby.back();
        ui = lobby.buildUi(); // showcase menu carries the new entries
        CHECK(ui->find("missions") != nullptr);
        CHECK(ui->find("season_pass") != nullptr);
        CHECK(ui->find("ranked_menu") != nullptr);
        CHECK(ui->find("player_league") != nullptr);

        lobby.show(Screen::Missions);
        ui = lobby.buildUi();
        CHECK(ui->find("missions_title") != nullptr);
        CHECK(ui->find("mission_daily_kills") != nullptr);
        CHECK(ui->find("mission_weekly_loot") != nullptr);
        auto claimBtn = ui->find("claim_daily_kills");
        CHECK(claimBtn != nullptr && claimBtn->enabled);
        const int bpBefore = lobby.inventory().currency("bp");
        if (claimBtn && claimBtn->onClick) claimBtn->onClick(*claimBtn);
        CHECK(lobby.inventory().currency("bp") == bpBefore + 200);
        CHECK(lobby.progression().missionState("daily_kills").claimed);
        CHECK(lobby.progression().pass.xp == 76); // +20 mission XP

        // Jump the pass to tier 5 and claim through the screen.
        ProgressionState prog = lobby.progression();
        prog.pass.xp = 550;
        lobby.setProgression(prog);
        lobby.show(Screen::SeasonPass);
        ui = lobby.buildUi();
        CHECK(ui->find("pass_title") != nullptr);
        auto freeBtn = ui->find("pass_free_5");
        CHECK(freeBtn != nullptr && freeBtn->enabled);
        if (freeBtn && freeBtn->onClick) freeBtn->onClick(*freeBtn);
        CHECK(lobby.inventory().owns("backpack_desert")); // milestone item
        auto buyBtn = ui->find("pass_buy");
        CHECK(buyBtn != nullptr);
        if (buyBtn && buyBtn->onClick) buyBtn->onClick(*buyBtn);
        CHECK(lobby.progression().pass.premium);
        CHECK(lobby.inventory().currency("gcoin") == 100); // 700 - 600
        ui = lobby.buildUi();
        auto premiumBtn = ui->find("pass_premium_5");
        CHECK(premiumBtn != nullptr && premiumBtn->enabled);
        if (premiumBtn && premiumBtn->onClick)
            premiumBtn->onClick(*premiumBtn);
        CHECK(lobby.inventory().currency("gcoin") == 130); // +30 G reward
        CHECK(!lobby.buySeasonPass()); // already premium
        ui = lobby.buildUi();
        auto claimAll = ui->find("pass_claim_all");
        CHECK(claimAll != nullptr);
        if (claimAll && claimAll->onClick) claimAll->onClick(*claimAll);
        CHECK(lobby.progression().pass.claimableCount() == 0);

        lobby.show(Screen::Ranked);
        ui = lobby.buildUi();
        CHECK(ui->find("ranked_league") != nullptr);
        CHECK(ui->find("ladder_Conqueror") != nullptr);
        auto toggle = ui->find("ranked_toggle");
        CHECK(toggle != nullptr);
        if (toggle && toggle->onClick) toggle->onClick(*toggle);
        CHECK(!lobby.selection().ranked);
        lobby.back();
        CHECK(lobby.screen() == Screen::Showcase);
    }

    // ---- training matches feed nothing
    {
        ItemCatalog catalog;
        Lobby lobby(catalog);
        lobby.setClock(now0);
        lobby.setMode(PlayMode::Training);
        lobby.setRanked(true);
        CHECK(lobby.showResults(makeResults(555, 1, true, 9, 900.0f, 2, 40)));
        CHECK(!lobby.lastResults().ranked);
        CHECK(lobby.progression().ranked.points == 0);
        CHECK(lobby.progression().pass.xp == 0);
        CHECK(lobby.progression().missionState("daily_kills").progress == 0);
    }

    // ---- profile persistence round-trip + reload dedupe
    {
        ItemCatalog catalog;
        Lobby saved(catalog);
        saved.setClock(now0);
        ProgressionState prog = saved.progression();
        prog.ranked.points = 2350;
        prog.ranked.bestPoints = 2600;
        prog.ranked.seasonBestPoints = 2350;
        prog.ranked.matches = 40;
        prog.ranked.wins = 3;
        prog.ranked.top10s = 12;
        prog.ranked.kills = 180;
        prog.pass.xp = 1250;
        prog.pass.premium = true;
        prog.pass.claimedFree = 0xFFF; // tiers 1..12
        prog.missions["daily_kills"] = MissionState{3, false};
        prog.lastMatchId = 4242;
        saved.setProgression(prog);
        saved.inventory().grant("bp", 500);
        const char* path = "/tmp/ne_test_progression_profile.txt";
        CHECK(ne::app::SaveProfile(path, saved));

        Lobby loaded(catalog);
        loaded.setClock(now0); // pinned before load: no board reset
        std::string error;
        CHECK(ne::app::LoadProfile(path, loaded, &error));
        CHECK(loaded.progression().ranked.points == 2350);
        CHECK(leagueLabel(loaded.progression().ranked.points) ==
              "Gold IV"); // 2350 RP: 350 into Gold
        CHECK(loaded.progression().ranked.matches == 40);
        CHECK(loaded.progression().pass.xp == 1250);
        CHECK(loaded.progression().pass.premium);
        CHECK(loaded.progression().pass.claimed(12, false));
        CHECK(!loaded.progression().pass.claimed(13, false));
        CHECK(loaded.progression().missionState("daily_kills").progress ==
              3);
        CHECK(loaded.inventory().currency("bp") == 500);
        // Same match re-delivered after reload: BP pays (fresh lobby)
        // but progression does not double-apply.
        loaded.setRanked(true);
        CHECK(loaded.showResults(
            makeResults(4242, 1, true, 8, 900.0f, 3, 30)));
        CHECK(loaded.progression().ranked.points == 2350);
        CHECK(loaded.progression().pass.xp == 1250);
    }

    // ---- season rollover paid on profile load
    {
        ItemCatalog catalog;
        Lobby saved(catalog);
        saved.setClock(kSeasonAnchor + 10 * kSecondsPerDay);
        ProgressionState prog = saved.progression();
        prog.ranked.points = 6500;
        prog.ranked.seasonBestPoints = 6800;
        prog.pass.xp = 2000;
        prog.pass.premium = true;
        saved.setProgression(prog);
        saved.inventory().grant("bp", 1000);
        const char* path = "/tmp/ne_test_progression_rollover.txt";
        CHECK(ne::app::SaveProfile(path, saved));

        Lobby loaded(catalog);
        loaded.setClock(kSeasonAnchor + 61 * kSecondsPerDay); // season 2
        std::string error;
        CHECK(ne::app::LoadProfile(path, loaded, &error));
        CHECK(loaded.progression().seasonId == 2);
        CHECK(loaded.progression().ranked.points == 5000);
        CHECK(loaded.progression().pass.xp == 0);
        CHECK(!loaded.progression().pass.premium);
        CHECK(loaded.inventory().currency("bp") == 1000 + 12000);
    }

    // ---- old profile without progression keys leaves it untouched
    {
        const char* path = "/tmp/ne_test_old_profile.txt";
        std::FILE* f = std::fopen(path, "w");
        CHECK(f != nullptr);
        if (f) {
            std::fprintf(f, "version=1\nname=OLD%%20TIMER\nlevel=7\n"
                            "currency.bp=321\n");
            std::fclose(f);
        }
        ItemCatalog catalog;
        Lobby lobby(catalog);
        lobby.setClock(now0);
        ProgressionState prog = lobby.progression();
        prog.ranked.points = 1234;
        lobby.setProgression(prog);
        std::string error;
        CHECK(ne::app::LoadProfile(path, lobby, &error));
        CHECK(lobby.profile().name == "OLD TIMER");
        CHECK(lobby.progression().ranked.points == 1234);
    }
}


static void TestTrainingCustomBots() {
    using namespace ne::game;
    // ---- bot difficulty presets: monotonic, Regular = old tuning
    const auto recruit = BotSkillPreset(BotSkill::Recruit);
    const auto regular = BotSkillPreset(BotSkill::Regular);
    const auto veteran = BotSkillPreset(BotSkill::Veteran);
    const auto elite = BotSkillPreset(BotSkill::Elite);
    CHECK_NEAR(regular.reactionSec, 0.55f, 1e-6f);
    CHECK_NEAR(regular.damageScale, 0.55f, 1e-6f);
    CHECK(recruit.reactionSec > regular.reactionSec);
    CHECK(regular.reactionSec > veteran.reactionSec);
    CHECK(veteran.reactionSec > elite.reactionSec);
    CHECK(recruit.aimErrorBase > elite.aimErrorBase);
    CHECK(recruit.damageScale < regular.damageScale);
    CHECK(elite.damageScale > veteran.damageScale);
    CHECK(recruit.acquireRange < elite.acquireRange);
    CHECK(recruit.pauseMinSec > elite.pauseMinSec);
    CHECK(ParseBotSkill("ELITE") == BotSkill::Elite);
    CHECK(ParseBotSkill("easy") == BotSkill::Recruit);
    CHECK(ParseBotSkill("mixed") == BotSkill::Mixed);
    CHECK(ParseBotSkill("bogus") == BotSkill::Regular);
    CHECK(NextBotSkill(BotSkill::Elite) == BotSkill::Mixed);
    CHECK(NextBotSkill(BotSkill::Mixed) == BotSkill::Recruit);
    // Mixed: deterministic per seed/index, varied, squad floor.
    bool varied = false;
    BotSkill first = ResolveBotSkill(BotSkill::Mixed, 0, 1234, false);
    for (int i = 0; i < 40; ++i) {
        BotSkill a = ResolveBotSkill(BotSkill::Mixed, i, 1234, false);
        CHECK(a == ResolveBotSkill(BotSkill::Mixed, i, 1234, false));
        if (a != first) varied = true;
        CHECK(ResolveBotSkill(BotSkill::Mixed, i, 1234, true) !=
              BotSkill::Recruit);
    }
    CHECK(varied);
    CHECK(ResolveBotSkill(BotSkill::Veteran, 3, 9, false) ==
          BotSkill::Veteran);

    // ---- damage numbers: stack, pop, expire, disable
    DamageNumberSystem numbers;
    CHECK(numbers.Add({0, 0, 1}, 24.0f, false, false, 105));
    CHECK(numbers.Add({0, 0, 1}, 24.0f, true, false, 105));
    CHECK(numbers.Numbers().size() == 1); // stacked
    CHECK_NEAR(numbers.Numbers()[0].amount, 48.0f, 1e-4f);
    CHECK(numbers.Numbers()[0].headshot);
    CHECK(numbers.Numbers()[0].Text() == "48");
    CHECK(numbers.Add({1, 0, 1}, 90.0f, false, true, 106));
    CHECK(numbers.Numbers().size() == 2);
    CHECK(numbers.Numbers()[1].Scale() >
          numbers.Numbers()[0].Scale() * 0.9f); // kill pops bigger
    numbers.Tick(0.4f);
    CHECK(numbers.Numbers()[0].Alpha() > 0.0f);
    CHECK(numbers.Numbers()[0].Offset().z > 0.25f); // rising
    numbers.Tick(1.0f);
    CHECK(numbers.Numbers().empty()); // expired
    numbers.enabled = false;
    CHECK(!numbers.Add({0, 0, 1}, 10.0f, false, false, 105));
    CHECK(numbers.Numbers().empty());

    // ---- aim trainer: layout, kinds, animation
    TrainingRange range;
    range.cfg.enabled = true;
    range.cfg.drill = TrainingDrill::Mixed;
    range.cfg.targetCount = 12;
    range.Reset({0, 0, 0}, 0.0f); // facing +X
    CHECK(range.Targets().size() == 12);
    int statics = 0, movers = 0, popups = 0;
    for (const auto& t : range.Targets()) {
        if (t.kind == TargetKind::Static) ++statics;
        if (t.kind == TargetKind::Moving) ++movers;
        if (t.kind == TargetKind::PopUp) ++popups;
        CHECK(t.position.x > 5.0f); // fanned in front
        CHECK(t.Entity() >= kTrainingEntityBase);
    }
    CHECK(statics == 4 && movers == 4 && popups == 4);
    // Movers strafe, pop-ups raise and lower over a cycle.
    const TrainingTarget* mover = nullptr;
    for (const auto& t : range.Targets())
        if (t.kind == TargetKind::Moving) { mover = &t; break; }
    CHECK(mover != nullptr);
    const float moverY0 = mover->position.y;
    bool moverMoved = false, popupUp = false, popupDown = false;
    for (int i = 0; i < 600; ++i) { // 10 s
        range.Tick(1.0f / 60.0f);
        if (std::fabs(mover->position.y - moverY0) > 0.5f)
            moverMoved = true;
        for (const auto& t : range.Targets())
            if (t.kind == TargetKind::PopUp) {
                if (t.Active()) popupUp = true;
                if (t.visible01 < 0.2f) popupDown = true;
            }
    }
    CHECK(moverMoved);
    CHECK(popupUp && popupDown);
    // Scoring: body hit, bullseye hit, kill, respawn, streak.
    range.Reset({0, 0, 0}, 0.0f);
    const uint32_t staticEntity = range.Targets()[0].Entity();
    range.RecordShot();
    auto hit1 = range.OnHit(staticEntity, 30.0f, false);
    CHECK(hit1.hit && !hit1.killed && hit1.scoreGained >= 10);
    range.RecordShot();
    auto hit2 = range.OnHit(staticEntity, 30.0f, true);
    CHECK(hit2.headshot && hit2.scoreGained > hit1.scoreGained);
    auto kill = range.OnHit(staticEntity, 100.0f, true);
    CHECK(kill.killed);
    CHECK(range.stats.kills == 1);
    CHECK(range.stats.headshots == 2);
    CHECK(range.stats.streak == 3);
    CHECK(range.stats.bestStreak == 3);
    CHECK_NEAR(range.stats.Accuracy(), 1.5f, 1e-4f); // 3 hits/2 shots
    CHECK(!range.OnHit(staticEntity, 10.0f, false).hit); // down
    range.RecordMiss();
    CHECK(range.stats.streak == 0);
    for (int i = 0; i < 180; ++i) range.Tick(1.0f / 60.0f);
    CHECK(range.Targets()[0].alive); // respawned
    CHECK_NEAR(range.Targets()[0].health, 100.0f, 1e-4f);
    CHECK(range.HudLine().find("SCORE") != std::string::npos);
    // Drill filters.
    range.cfg.drill = TrainingDrill::PopUp;
    range.Reset({0, 0, 0}, 0.0f);
    for (const auto& t : range.Targets())
        CHECK(t.kind == TargetKind::PopUp);
    CHECK(ParseTrainingDrill("pop-up") == TrainingDrill::PopUp);
    CHECK(NextTrainingDrill(TrainingDrill::PopUp) ==
          TrainingDrill::Mixed);

    // ---- custom match options
    CustomMatchOptions custom;
    custom.botCount = 500;
    custom.zoneSpeed = 2.0f;
    custom.lootDensity = 0.5f;
    custom.timeOfDay = 25.5f;
    custom.ClampAll();
    CHECK(custom.botCount == 99);
    CHECK_NEAR(custom.timeOfDay, 1.5f, 1e-4f);
    CHECK_NEAR(custom.ZoneWaitSec(25.0f), 12.5f, 1e-4f);
    CHECK(custom.EffectiveLootCount(30) == 15);
    custom.zoneSpeed = 0.0f;
    CHECK(!custom.ZoneEnabled());
    CHECK(custom.ZoneSpeedLabel() == "Off");
    CHECK(StepBotCount(12, 1) == 19);
    CHECK(StepBotCount(12, -1) == 8);
    CHECK_NEAR(StepZoneSpeed(1.0f, 1), 1.5f, 1e-4f);
    CHECK_NEAR(StepZoneSpeed(0.5f, -1), 0.0f, 1e-4f);
    CHECK_NEAR(StepLootDensity(1.0f, -1), 0.5f, 1e-4f);
    CHECK_NEAR(StepTimeOfDay(10.5f, 1), 13.0f, 1e-4f);
    CHECK(NextWeather(WeatherKind::Fog) == WeatherKind::Clear);
    CHECK(!TerrainPresetFor(MapTerrainKind::AuthoredMap).enabled);
    CHECK(TerrainPresetFor(MapTerrainKind::Island).enabled);
    CHECK(TerrainPresetFor(MapTerrainKind::Island).Key() !=
          TerrainPresetFor(MapTerrainKind::Hills).Key());
    CHECK(TerrainPresetFor(MapTerrainKind::IslandXL).sizeMeters >
          TerrainPresetFor(MapTerrainKind::Island).sizeMeters);
    custom.botSkill = BotSkill::Veteran;
    custom.mapTerrain = MapTerrainKind::Hills;
    CHECK(custom.Summary().find("Veteran") != std::string::npos);
    CHECK(custom.Summary().find("Hills") != std::string::npos);

    // ---- lobby PLAY select: custom + training panels
    {
        using namespace engine::lobby;
        ItemCatalog catalog;
        Lobby lobby(catalog);
        lobby.show(Screen::PlaySelect);
        lobby.setMode(PlayMode::Custom);
        auto ui = lobby.buildUi();
        CHECK(ui->find("custom_title") != nullptr);
        CHECK(ui->find("custom_bots_up") != nullptr);
        CHECK(ui->find("custom_bot_skill_value") != nullptr);
        CHECK(ui->find("custom_zone_up") != nullptr);
        CHECK(ui->find("custom_loot_up") != nullptr);
        CHECK(ui->find("custom_map_value") != nullptr);
        CHECK(ui->find("custom_time_up") != nullptr);
        CHECK(ui->find("custom_weather_value") != nullptr);
        const int bots0 = lobby.selection().custom.botCount;
        auto botsUp = ui->find("custom_bots_up");
        if (botsUp && botsUp->onClick) botsUp->onClick(*botsUp);
        CHECK(lobby.selection().custom.botCount > bots0);
        auto skillBtn = lobby.buildUi()->find("custom_bot_skill_value");
        if (skillBtn && skillBtn->onClick) skillBtn->onClick(*skillBtn);
        CHECK(lobby.selection().custom.botSkill ==
              BotSkill::Veteran); // Regular -> Veteran
        auto mapBtn = lobby.buildUi()->find("custom_map_value");
        if (mapBtn && mapBtn->onClick) mapBtn->onClick(*mapBtn);
        CHECK(lobby.selection().custom.mapTerrain ==
              MapTerrainKind::Island);
        auto dmgBtn =
            lobby.buildUi()->find("custom_damage_numbers_value");
        if (dmgBtn && dmgBtn->onClick) dmgBtn->onClick(*dmgBtn);
        CHECK(!lobby.selection().custom.damageNumbers);
        CHECK(!lobby.selection().training.damageNumbers); // synced

        lobby.setMode(PlayMode::Training);
        ui = lobby.buildUi();
        CHECK(ui->find("training_title") != nullptr);
        CHECK(ui->find("training_drill_value") != nullptr);
        CHECK(ui->find("training_targets_up") != nullptr);
        auto drillBtn = ui->find("training_drill_value");
        if (drillBtn && drillBtn->onClick) drillBtn->onClick(*drillBtn);
        CHECK(lobby.selection().training.drill ==
              TrainingDrill::Static); // Mixed -> Static
        const int targets0 = lobby.selection().training.targetCount;
        auto targetsUp = lobby.buildUi()->find("training_targets_up");
        if (targetsUp && targetsUp->onClick)
            targetsUp->onClick(*targetsUp);
        CHECK(lobby.selection().training.targetCount == targets0 + 2);
        // Selection travels through pressPlay untouched.
        PlaySelection captured;
        Lobby::Events events;
        events.onStartMatchmaking =
            [&](const PlaySelection& sel) { captured = sel; };
        Lobby lobby2(catalog, events);
        lobby2.setMode(PlayMode::Custom);
        lobby2.stepCustomBotCount(1);
        lobby2.cycleCustomBotSkill();
        CHECK(lobby2.pressPlay());
        CHECK(captured.mode == PlayMode::Custom);
        CHECK(captured.custom.botCount == 19);
        CHECK(captured.custom.botSkill == BotSkill::Veteran);
    }

    // ---- session integration: range targets are shootable,
    // damage numbers spawn, bot skill lands on spawned bots.
    {
        using namespace ne::app;
        constexpr float kDt = 1.0f / 60.0f;
        MapSession session;
        session.match.training.enabled = true;
        session.match.training.drill = TrainingDrill::Static;
        session.match.training.targetCount = 6;
        session.match.botCount = 5; // training must override
        session.match.squadBotCount = 3;
        session.match.lootCount = 0;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        if (!session.loaded()) return;
        session.Spawn();
        CHECK(session.TrainingActive());
        CHECK(session.Bots().empty());
        CHECK(session.Training().Targets().size() == 6);
        CHECK(session.Training().ActiveCount() == 6);
        MapInput idle;
        for (int i = 0; i < 40; ++i) session.Tick(idle, kDt);
        // Aim at the nearest target and fire until a hit lands.
        const auto& target = session.Training().Targets()[0];
        bool hitLanded = false;
        for (int i = 0; i < 240 && !hitLanded; ++i) {
            ne::Vec3 eye = session.Eye();
            ne::Vec3 to = target.position - eye;
            session.player.s.yawDeg =
                ne::RadToDeg(std::atan2(to.y, to.x));
            session.player.s.pitchDeg = ne::RadToDeg(std::atan2(
                to.z, std::sqrt(to.x * to.x + to.y * to.y)));
            MapInput fire;
            fire.fire = true;
            fire.firePressed = (i % 12 == 0);
            session.Tick(fire, kDt);
            hitLanded = session.Training().stats.hits > 0;
        }
        CHECK(hitLanded);
        CHECK(session.Training().stats.score > 0);
        CHECK(session.Training().stats.shots > 0);
        CHECK(!session.DamageNumbers().Numbers().empty());
        CHECK(session.DamageNumbers().Numbers()[0].amount > 0.0f);
        // No results card for a range session.
        CHECK(!session.FinalizeResults(true).valid);

        // Bot skill: fixed preset + mixed squad floor.
        session.match.training.enabled = false;
        session.match.botCount = 4;
        session.match.squadBotCount = 2;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.botSkill = BotSkill::Elite;
        session.Spawn();
        CHECK(session.Bots().size() == 6);
        for (const Bot& bot : session.Bots())
            CHECK(bot.skill == BotSkill::Elite);
        session.match.botSkill = BotSkill::Mixed;
        session.Spawn();
        for (const Bot& bot : session.Bots())
            if (bot.isSquadmate)
                CHECK(bot.skill != BotSkill::Recruit);
    }
}


static void TestSwimmingBoatsRoads() {
    using namespace ne;
    constexpr float kDt = 1.0f / 60.0f;

    // ---- swimming: enter, surface swim, pose, weapon stowed ----
    {
        game::SwimController swim;
        game::PlayerState s;
        s.position = {0, 0, -1.2f}; // feet in chest-deep water
        s.stamina = 100.0f;
        game::SwimInput in;
        in.moveForward = 1.0f;
        in.yawDeg = 0.0f;
        game::SwimEvents ev = swim.Step(s, in, -3.0f, 0.0f, kDt);
        CHECK(ev.enteredWater);
        CHECK(swim.mode == game::SwimMode::Surface);
        CHECK(swim.WeaponDisabled());
        CHECK(s.move == game::MoveState::Swim);
        for (int i = 0; i < 180; ++i) swim.Step(s, in, -3.0f, 0.0f, kDt);
        CHECK(s.position.x > 4.0f);            // actually swimming
        CHECK(swim.pose.headAboveWater);
        CHECK(swim.pose.bodyPitchDeg < -40.0f); // prone stroke pose
        CHECK_NEAR(swim.oxygen, 100.0f, 0.01f); // breathing at surface
        CHECK(s.position.z > -1.75f && s.position.z < -0.8f); // floats

        // Sprint-swim drains stamina and goes faster.
        float stamina0 = s.stamina;
        float x0 = s.position.x;
        in.sprint = true;
        for (int i = 0; i < 120; ++i) swim.Step(s, in, -3.0f, 0.0f, kDt);
        CHECK(s.stamina < stamina0 - 10.0f);
        CHECK(s.position.x - x0 > 5.0f);
        in.sprint = false;

        // Dive (Ctrl): head under, oxygen drains; Space surfaces.
        in.crouch = true;
        bool submerged = false;
        for (int i = 0; i < 180; ++i) {
            game::SwimEvents e = swim.Step(s, in, -6.0f, 0.0f, kDt);
            submerged = submerged || e.submerged;
        }
        CHECK(submerged);
        CHECK(swim.mode == game::SwimMode::Diving);
        CHECK(!swim.pose.headAboveWater);
        CHECK(swim.oxygen < 92.0f);
        CHECK(s.position.z < -1.8f);
        in.crouch = false;
        in.jump = true;
        in.moveForward = 0.0f;
        for (int i = 0; i < 240 && swim.mode != game::SwimMode::Surface;
             ++i)
            swim.Step(s, in, -6.0f, 0.0f, kDt);
        CHECK(swim.mode == game::SwimMode::Surface);
        float o2 = swim.oxygen;
        in.jump = false;
        for (int i = 0; i < 120; ++i) swim.Step(s, in, -6.0f, 0.0f, kDt);
        CHECK(swim.oxygen > o2); // refills at the surface

        // Drowning at zero oxygen.
        swim.oxygen = 0.01f;
        in.crouch = true;
        float drown = 0.0f;
        for (int i = 0; i < 240; ++i)
            drown += swim.Step(s, in, -6.0f, 0.0f, kDt).drownDamage;
        CHECK(drown > 1.0f);
        in.crouch = false;
        in.jump = true;
        for (int i = 0; i < 300 && swim.mode != game::SwimMode::Surface;
             ++i)
            swim.Step(s, in, -6.0f, 0.0f, kDt);
        in.jump = false;

        // Shore exit: bottom rises to wading depth -> stand up.
        in.moveForward = 1.0f;
        game::SwimEvents exitEv;
        for (int i = 0; i < 60 && !exitEv.exitedShore; ++i)
            exitEv = swim.Step(s, in, -0.5f, 0.0f, kDt);
        CHECK(exitEv.exitedShore);
        CHECK(!swim.Swimming());
        CHECK(s.grounded);
        CHECK_NEAR(s.position.z, -0.48f, 0.05f);
        CHECK(!swim.WeaponDisabled());

        // Mantle out onto a low bank with Space.
        game::SwimController swim2;
        game::PlayerState s2;
        s2.position = {0, 0, -1.3f};
        game::SwimInput in2;
        in2.moveForward = 1.0f;
        swim2.Step(s2, in2, -2.2f, 0.0f, kDt);
        CHECK(swim2.Swimming());
        in2.jump = true;
        game::SwimEvents mev = swim2.Step(
            s2, in2, -1.4f, 0.0f, kDt, 0.6f, Vec3{1.2f, 0, 0.6f});
        CHECK(mev.mantledOut);
        CHECK(!swim2.Swimming());
        CHECK_NEAR(s2.position.x, 1.2f, 0.01f);
        CHECK(s2.position.z > 0.5f);

        // Wading slowdown; standing on a bridge over deep water is dry.
        game::SwimController swim3;
        game::PlayerState s3;
        s3.position = {0, 0, -0.6f};
        swim3.UpdateDry(s3, -0.6f, 0.0f, kDt);
        CHECK(swim3.mode == game::SwimMode::Wading);
        CHECK(swim3.WadeSpeedScale() < 0.85f);
        s3.position.z = 2.3f; // bridge deck
        swim3.UpdateDry(s3, -4.0f, 0.0f, kDt);
        CHECK(swim3.mode == game::SwimMode::Dry);
        CHECK_NEAR(swim3.WadeSpeedScale(), 1.0f, 0.001f);
    }

    // ---- boat: mesh, drive, steer, wake, beach, reverse off ----
    {
        auto boatMesh = app::BuildBoatMesh();
        CHECK(boatMesh.size() >= 5);
        Bounds bb{{1e9f, 1e9f, 1e9f}, {-1e9f, -1e9f, -1e9f}};
        for (const auto& part : boatMesh) {
            bb.mins.x = std::min(bb.mins.x, part.mesh.bounds.mins.x);
            bb.maxs.x = std::max(bb.maxs.x, part.mesh.bounds.maxs.x);
            bb.mins.y = std::min(bb.mins.y, part.mesh.bounds.mins.y);
            bb.maxs.y = std::max(bb.maxs.y, part.mesh.bounds.maxs.y);
            bb.maxs.z = std::max(bb.maxs.z, part.mesh.bounds.maxs.z);
        }
        CHECK(bb.maxs.x - bb.mins.x > 6.2f && bb.maxs.x - bb.mins.x < 7.2f);
        CHECK(bb.maxs.y - bb.mins.y > 2.2f && bb.maxs.y - bb.mins.y < 2.8f);
        CHECK(bb.maxs.z > 0.8f);

        game::Boat boat;
        boat.Reset({0, 0, 0}, 0.0f);
        boat.occupied = true;
        game::BoatInput gas;
        gas.throttle = 1.0f;
        for (int i = 0; i < 360; ++i) boat.Step(gas, kDt, nullptr, 0.0f);
        CHECK(boat.ForwardSpeed() > 10.0f);
        CHECK(boat.position.x > 35.0f);
        CHECK(boat.afloat && !boat.beached);
        CHECK(!boat.wake.empty());
        CHECK(boat.wake.back().Alpha() > 0.0f);
        CHECK(boat.wake.back().Width() > 1.0f);
        CHECK(boat.pitchDeg > 1.0f); // planing bow-up trim
        float yaw0 = boat.yawDeg;
        game::BoatInput turn = gas;
        turn.steer = 1.0f; // right
        for (int i = 0; i < 90; ++i) boat.Step(turn, kDt, nullptr, 0.0f);
        CHECK(boat.yawDeg < yaw0 - 8.0f);
        // Reverse brakes, then backs up.
        game::BoatInput rev;
        rev.throttle = -1.0f;
        for (int i = 0; i < 360; ++i) boat.Step(rev, kDt, nullptr, 0.0f);
        CHECK(boat.ForwardSpeed() < -1.5f);
        CHECK(boat.CanEnter(boat.position + Vec3{2, 0, 0}) == false);
        boat.occupied = false;
        CHECK(boat.CanEnter(boat.position + Vec3{2, 0, -1}));
        CHECK(!boat.CanEnter(boat.position + Vec3{30, 0, 0}));
    }
    {
        // Beach landing on a synthetic shore, then reverse off.
        auto terrain = std::make_shared<game::Terrain>();
        const int res = 65;
        std::vector<float> heights(size_t(res) * res);
        for (int iy = 0; iy < res; ++iy)
            for (int ix = 0; ix < res; ++ix) {
                float x = -100.0f + 200.0f * float(ix) / (res - 1);
                heights[size_t(iy) * res + ix] =
                    Clamp((x - 15.0f) * 0.22f, -5.0f, 6.0f);
            }
        CHECK(terrain->SetHeights(heights, 200.0f, 0.0f));
        physics::World world;
        CHECK(terrain->InstallInWorld(world));
        game::Boat boat;
        boat.Reset({-15, 0, 0}, 0.0f);
        boat.occupied = true;
        game::BoatInput gas;
        gas.throttle = 1.0f;
        for (int i = 0; i < 60 * 14; ++i)
            boat.Step(gas, kDt, &world, 0.0f);
        CHECK(boat.beached);
        CHECK(boat.Speed() < 1.6f);
        CHECK(boat.position.x > 8.0f && boat.position.x < 19.0f);
        float beachedX = boat.position.x;
        game::BoatInput rev;
        rev.throttle = -1.0f;
        for (int i = 0; i < 60 * 6; ++i)
            boat.Step(rev, kDt, &world, 0.0f);
        CHECK(boat.position.x < beachedX - 3.0f); // dragged back off
        CHECK(!boat.beached);
    }

    // ---- roads: synthetic inlet must bridge ---------------------
    {
        auto terrain = std::make_shared<game::Terrain>();
        const int res = 129;
        std::vector<float> heights(size_t(res) * res);
        for (int iy = 0; iy < res; ++iy)
            for (int ix = 0; ix < res; ++ix) {
                float x = -200.0f + 400.0f * float(ix) / (res - 1);
                float ax = std::fabs(x);
                float h = ax < 16.0f ? -4.0f
                          : ax > 30.0f ? 6.0f
                                       : Lerp(-4.0f, 6.0f,
                                              (ax - 16.0f) / 14.0f);
                heights[size_t(iy) * res + ix] = h;
            }
        CHECK(terrain->SetHeights(heights, 400.0f, 0.0f));
        game::BuildingSet bs;
        game::Town ta, tb;
        ta.name = "West"; ta.center = {-110, 0, 6}; ta.radius = 25;
        tb.name = "East"; tb.center = {110, 0, 6}; tb.radius = 25;
        bs.towns = {ta, tb};
        game::RoadNetwork roads =
            game::GenerateRoads(*terrain, bs, game::RoadParams{});
        CHECK(roads.edges.size() == 1);
        CHECK(!roads.bridges.empty());
        CHECK(roads.edges[0].hasBridge);
        CHECK(roads.totalLength > 200.0f);
        CHECK(!roads.minimapLines.empty());
        bool bridgeLine = false;
        for (const auto& line : roads.minimapLines)
            bridgeLine = bridgeLine || line.bridge;
        CHECK(bridgeLine);
        CHECK(roads.DistanceToRoad(-110, 0) < 2.0f);
        CHECK(roads.DistanceToRoad(0, 120) > 40.0f);
        float deck = roads.BridgeDeckAt(0, 0);
        CHECK(deck > 2.0f); // deck clears the water
        // Land ribbon flattened into the heightfield.
        CHECK_NEAR(terrain->HeightAt(-70, 0), 6.0f, 0.8f);
        // Meshes: dirt + bridge materials present.
        auto meshes = game::BuildRoadMeshes(roads, *terrain);
        bool dirt = false, bridgeDeck = false, rail = false;
        for (const auto& m : meshes) {
            dirt = dirt || m.materialName == "roads/dirt";
            bridgeDeck = bridgeDeck ||
                         m.materialName == "roads/bridge_deck";
            rail = rail || m.materialName == "roads/bridge_rail";
            CHECK(!m.indices.empty());
        }
        CHECK(dirt && bridgeDeck && rail);
        // Collision: ray down at mid-bridge hits the deck, and a
        // player capsule can stand/walk on it.
        physics::World world;
        CHECK(terrain->InstallInWorld(world));
        int brushes = game::AddRoadCollision(world, roads);
        CHECK(brushes > 6);
        float ground = world.GroundHeight({0, 0, deck + 3.0f}, 0.0f,
                                          30.0f);
        CHECK_NEAR(ground, deck, 0.35f);
        game::PlayerController walker;
        walker.Spawn({-8, 0, deck + 0.1f}, 0.0f);
        game::PlayerInput walk;
        walk.moveForward = 1.0f;
        for (int i = 0; i < 240; ++i)
            walker.Step(walk, kDt, &world);
        CHECK(walker.s.position.x > 2.0f);   // crossed the inlet
        CHECK(walker.s.position.z > 1.8f);   // stayed on the deck
        CHECK(walker.s.grounded);
    }

    // ---- roads/boats on the real island + session integration ---
    {
        game::TerrainParams tp;
        tp.seed = 1337; tp.sizeMeters = 400.0f; tp.resolution = 129;
        game::TerrainMap tm = game::BuildTerrainMap(tp);
        CHECK(tm.valid());
        CHECK(tm.buildings.towns.size() >= 2);
        CHECK(tm.roads.edges.size() >= tm.buildings.towns.size() - 1);
        CHECK(tm.roads.totalLength > 100.0f);
        CHECK(!tm.roads.minimapLines.empty());
        bool dirtSurface = false;
        for (const auto& surf : tm.surfaces)
            dirtSurface = dirtSurface ||
                          surf.materialName == "roads/dirt";
        CHECK(dirtSurface);
        // No props left standing on the road ribbon.
        bool propsOffRoad = true;
        for (const auto& prop : tm.props)
            if (tm.roads.NearRoad(prop.position,
                                  tm.roads.width * 0.5f + 0.5f))
                propsOffRoad = false;
        CHECK(propsOffRoad);
        // Boat spawns float in wadeable depth near shore.
        CHECK(!tm.boatSpawns.empty());
        for (const auto& spawn : tm.boatSpawns) {
            float depth = tm.terrain->waterLevel() -
                          tm.terrain->HeightAt(spawn.position.x,
                                               spawn.position.y);
            CHECK(depth > 0.7f && depth < 4.2f);
        }

        app::MapSession session;
        session.map = game::ToLoadedMap(tm);
        session.match.botCount = 0;
        session.match.squadBotCount = 0;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        session.match.zoneEnabled = false;
        session.match.hasZoneSeed = true;
        session.match.zoneCenter = tm.zone.center;
        session.match.zoneRadius = tm.zone.radius;
        session.match.spawnPoints = tm.spawnPoints;
        session.match.minimapMarkers = tm.minimapMarkers;
        session.match.minimapRoadLines = tm.roads.minimapLines;
        session.match.boatSpawns = tm.boatSpawns;
        session.match.hasWater = true;
        session.match.waterLevel = tm.terrain->waterLevel();
        session.match.boatCount = 4;
        session.Spawn();
        CHECK(session.Boats().size() == tm.boatSpawns.size());
        CHECK(!session.Swimming());
        CHECK(session.WeaponVisible());

        // Teleport into deep water: swim starts, weapon stowed,
        // firing does nothing.
        Vec3 deep{0, 0, -1.3f};
        bool foundDeep = false;
        for (float y = -190; y < 190 && !foundDeep; y += 4.0f)
            for (float x = -190; x < 190; x += 4.0f)
                if (tm.terrain->HeightAt(x, y) < -2.5f) {
                    deep = {x, y, -1.3f};
                    foundDeep = true;
                    break;
                }
        CHECK(foundDeep);
        session.player.s.position = deep;
        session.player.s.velocity = {};
        session.player.s.yawDeg = 0.0f;
        app::MapInput swimIn;
        swimIn.moveForward = 1.0f;
        swimIn.fire = true;
        for (int i = 0; i < 90; ++i) session.Tick(swimIn, kDt);
        CHECK(session.Swimming());
        CHECK(!session.WeaponVisible());
        CHECK(session.ShotsFired() == 0);
        CHECK(session.VehiclePrompt().find("SWIMMING") !=
              std::string::npos);

        // Boat: stand beside it, F to drive, throttle, F to exit.
        const game::Boat& boat0 = session.Boats()[0];
        session.player.s.position =
            boat0.position + Vec3{2.0f, 0, -1.0f};
        session.player.s.velocity = {};
        app::MapInput idle;
        session.Tick(idle, kDt);
        CHECK(session.NearbyBoat() != nullptr);
        CHECK(session.VehiclePrompt().find("BOAT") !=
              std::string::npos);
        app::MapInput pressF;
        pressF.vehicleToggle = true;
        session.Tick(pressF, kDt);
        CHECK(session.Boating());
        CHECK(!session.Swimming());
        CHECK(!session.WeaponVisible());
        app::MapInput drive;
        drive.moveForward = 1.0f;
        for (int i = 0; i < 300; ++i) session.Tick(drive, kDt);
        CHECK(session.Boating());
        CHECK(session.DrivingBoat()->Speed() > 2.0f);
        CHECK(!session.DrivingBoat()->wake.empty());
        session.Tick(pressF, kDt);
        CHECK(!session.Boating());
    }
}

static void TestConsumablesGear() {
    using namespace ne::app;
    using namespace ne::game;
    using ne::Vec3;
    constexpr float kDt = 1.0f / 60.0f;

    // ---- defs + pure math -------------------------------------------
    CHECK(ThrowableDefFor(ThrowableKind::Frag).blastDamage >= 100.0f);
    CHECK(ThrowableDefFor(ThrowableKind::Frag).cookable);
    CHECK(ThrowableDefFor(ThrowableKind::Molotov).igniteOnImpact);
    CHECK(HealDefFor(HealKind::Bandage).healCap == 75.0f);
    CHECK(HealDefFor(HealKind::Medkit).useSec >
          HealDefFor(HealKind::Bandage).useSec);
    // Explosion falloff: core > mid > edge > outside; cover cuts it.
    float core = ExplosionDamageAt(ThrowableKind::Frag, 1.0f);
    float mid = ExplosionDamageAt(ThrowableKind::Frag, 5.0f);
    float edge = ExplosionDamageAt(ThrowableKind::Frag, 8.5f);
    CHECK(core > mid && mid > edge && edge > 0.0f);
    CHECK(ExplosionDamageAt(ThrowableKind::Frag, 20.0f) == 0.0f);
    CHECK(ExplosionDamageAt(ThrowableKind::Frag, 3.0f, 0.12f) <
          ExplosionDamageAt(ThrowableKind::Frag, 3.0f, 1.0f) * 0.2f);
    // Flash: facing it blinds most, turned away least, wall = none.
    float facing = FlashBlindSec(ThrowableKind::Flash, {5, 0, 1.6f},
                                 {0, 0, 1.6f}, {1, 0, 0}, true);
    float away = FlashBlindSec(ThrowableKind::Flash, {5, 0, 1.6f},
                               {0, 0, 1.6f}, {-1, 0, 0}, true);
    CHECK(facing > 2.0f && away > 0.0f && away < facing * 0.4f);
    CHECK(FlashBlindSec(ThrowableKind::Flash, {5, 0, 1.6f},
                        {0, 0, 1.6f}, {1, 0, 0}, false) == 0.0f);
    BlindState blind;
    blind.Apply(3.0f);
    CHECK(blind.Blinded() && blind.Intensity01() > 0.9f);
    blind.Tick(2.9f);
    CHECK(blind.Intensity01() < 0.2f);
    blind.Tick(1.0f);
    CHECK(!blind.Blinded());

    // ---- gear levels --------------------------------------------------
    ArmorSet gear;
    gear.vest = MakeGear(GearSlot::Vest, 3);
    gear.helmet = MakeGear(GearSlot::Helmet, 2);
    CHECK(gear.TotalDurability() == 220.0f + 110.0f);
    DamageResult body = gear.ApplyDamage(100.0f, false);
    CHECK_NEAR(body.healthDamage, 45.0f, 0.01f); // Lv3 vest: -55%
    CHECK_NEAR(gear.vest.durability, 220.0f - 55.0f, 0.01f);
    DamageResult head = gear.ApplyDamage(100.0f, true);
    CHECK_NEAR(head.healthDamage, 60.0f, 0.01f); // Lv2 helmet: -40%
    CHECK(head.hitSlot == GearSlot::Helmet);
    DamageResult zone = gear.ApplyDamage(50.0f, false, 1.0f);
    CHECK(zone.healthDamage == 50.0f && zone.absorbed == 0.0f);
    DamageResult fire = gear.ApplyDamage(40.0f, false, 0.5f);
    CHECK(fire.healthDamage > 25.0f && fire.healthDamage < 40.0f);
    // Broken piece stops protecting; equip only upgrades.
    ArmorSet worn;
    worn.vest = MakeGear(GearSlot::Vest, 1, 5.0f);
    DamageResult breakHit = worn.ApplyDamage(100.0f, false);
    CHECK(breakHit.brokePiece && worn.vest.durability == 0.0f);
    CHECK(worn.ApplyDamage(100.0f, false).healthDamage == 100.0f);
    GearPiece takenOff;
    CHECK(worn.Equip(MakeGear(GearSlot::Vest, 2), takenOff));
    CHECK(takenOff.level == 1);
    CHECK(!worn.Equip(MakeGear(GearSlot::Vest, 1), takenOff));
    CHECK(worn.vest.level == 2);

    // ---- inventory caps + smart picks ---------------------------------
    ConsumableInventory bag;
    CHECK(bag.AddThrowable(ThrowableKind::Frag, 10) ==
          ConsumableInventory::kThrowableCap);
    CHECK(bag.AddHeal(HealKind::Medkit, 10) ==
          ConsumableInventory::kMedkitCap);
    bag.Clear();
    bag.AddThrowable(ThrowableKind::Smoke, 1);
    bag.AddThrowable(ThrowableKind::Molotov, 1);
    CHECK(bag.NextThrowable(ThrowableKind::Frag) ==
          ThrowableKind::Smoke);
    CHECK(bag.NextThrowable(ThrowableKind::Smoke) ==
          ThrowableKind::Molotov);
    bag.AddHeal(HealKind::Bandage, 2);
    bag.AddHeal(HealKind::Medkit, 1);
    HealKind pick;
    CHECK(bag.PickHeal(30.0f, 100.0f, pick) &&
          pick == HealKind::Medkit); // badly hurt: medkit
    CHECK(bag.PickHeal(65.0f, 100.0f, pick) &&
          pick == HealKind::Bandage); // top-up: bandage
    CHECK(bag.PickHeal(90.0f, 100.0f, pick) &&
          pick == HealKind::Medkit); // past bandage cap
    CHECK(!bag.PickHeal(100.0f, 100.0f, pick));

    // ---- use channel + animation pose ---------------------------------
    UseChannel channel;
    CHECK(channel.Start(HealKind::Bandage));
    CHECK(!channel.Start(HealKind::Medkit)); // busy
    for (int i = 0; i < 120; ++i) CHECK(!channel.Tick(kDt)); // 2 s
    CHECK_NEAR(channel.Progress01(), 0.5f, 0.02f);
    UsePose pose = channel.Pose();
    CHECK(pose.handRaise01 > 0.8f);
    CHECK(channel.Phase() == UsePhase::Apply);
    bool done = false;
    for (int i = 0; i < 180 && !done; ++i) done = channel.Tick(kDt);
    CHECK(done && !channel.active);
    UseChannel drink;
    drink.Start(HealKind::EnergyDrink);
    for (int i = 0; i < 110; ++i) drink.Tick(kDt);
    CHECK(drink.Pose().tiltDeg > 30.0f); // tipping the can back
    BoostMeter boost;
    boost.Add(40.0f);
    CHECK(boost.SpeedScale() > 1.0f);
    float regen = 0.0f;
    for (int i = 0; i < 600; ++i) regen += boost.Tick(kDt, 50.0f, 100.0f);
    CHECK(regen > 5.0f && boost.points < 40.0f);

    // ---- throwable sim (no world: flat floor) -------------------------
    {
        ThrowableSystem sys;
        Vec3 vel = ThrowVelocity(ThrowableKind::Frag, {1, 0, 0.2f},
                                 {}, 1.0f);
        CHECK(vel.x > 10.0f && vel.z > 2.0f); // arced, not flat
        sys.Throw(ThrowableKind::Frag, {0, 0, 1.6f}, vel, 0);
        int bounces = 0;
        bool detonated = false;
        Vec3 blast;
        for (int i = 0; i < 60 * 6 && !detonated; ++i) {
            for (const auto& ev : sys.Update(kDt, nullptr)) {
                if (ev.kind == ThrowableEventKind::Bounced) ++bounces;
                if (ev.kind == ThrowableEventKind::Detonated) {
                    detonated = true;
                    blast = ev.position;
                }
            }
        }
        CHECK(detonated && bounces >= 1); // bounced, then fuse popped
        CHECK(blast.x > 5.0f);            // travelled downrange
        CHECK(sys.thrown.empty());
    }
    {
        ThrowableSystem sys;
        sys.Throw(ThrowableKind::Smoke, {0, 0, 1.0f}, {2, 0, 2}, 0);
        bool started = false;
        for (int i = 0; i < 60 * 5; ++i) {
            for (const auto& ev : sys.Update(kDt, nullptr))
                if (ev.kind == ThrowableEventKind::SmokeStarted)
                    started = true;
            if (started && sys.smokes.size() == 1 &&
                sys.smokes[0].radius > 3.0f)
                break;
        }
        CHECK(started && sys.smokes.size() == 1);
        Vec3 c = sys.smokes[0].center;
        CHECK(sys.SmokeDensityAt(c + Vec3{0, 0, 1.0f}) > 0.3f);
        // Sight line through the volume is opaque; beside it is clear.
        CHECK(sys.SmokeOcclusion01(c + Vec3{-12, 0, 1.2f},
                                   c + Vec3{12, 0, 1.2f}) > 0.55f);
        CHECK(sys.SmokeOcclusion01(c + Vec3{-12, 14, 1.2f},
                                   c + Vec3{12, 14, 1.2f}) < 0.05f);
        CHECK(!SmokePuffsFor(sys.smokes[0], 1.0f, {}).empty());
    }
    {
        ThrowableSystem sys;
        sys.Throw(ThrowableKind::Molotov, {0, 0, 1.6f}, {6, 0, 1}, 7);
        bool fire = false;
        for (int i = 0; i < 60 * 3 && !fire; ++i)
            for (const auto& ev : sys.Update(kDt, nullptr))
                if (ev.kind == ThrowableEventKind::FireStarted)
                    fire = true;
        CHECK(fire && sys.fires.size() == 1); // impact ignition
        uint32_t owner = 0;
        float dmg = sys.FireDamageAt(sys.fires[0].center, 1.0f, &owner);
        CHECK(dmg > 10.0f && owner == 7);
        CHECK(sys.FireDamageAt(sys.fires[0].center + Vec3{20, 0, 0},
                               1.0f) == 0.0f);
        CHECK(!FirePuffsFor(sys.fires[0], 1.0f).empty());
    }

    // ---- session: starter kit, keys 4/5/6, loot, gear -----------------
    MapSession session;
    session.match.botCount = 0;
    session.match.squadBotCount = 0;
    session.match.zoneEnabled = false;
    session.match.lootCount = 0;
    session.match.vehicleCount = 0;
    session.match.dropEnabled = false;
    session.match.airdropsEnabled = false;
    std::string error;
    CHECK(LoadMapText("test_room", MakeRoomMap(), session.map, error));
    if (!session.loaded()) return;
    auto tick = [&](const MapInput& in, int frames) {
        for (int i = 0; i < frames; ++i) session.Tick(in, kDt);
    };
    MapInput idle;
    session.Spawn();
    tick(idle, 30);
    CHECK(session.Consumables().ThrowableCount(ThrowableKind::Frag) ==
          1);
    CHECK(session.Consumables().HealCount(HealKind::Bandage) == 2);
    CHECK(session.PlayerGear().vest.level == 0);
    CHECK(session.PlayerArmor() == 0.0f);

    // Key 4: throwable mode, cycle, charge + cook, release throws.
    session.GiveThrowable(ThrowableKind::Smoke, 1);
    session.GiveThrowable(ThrowableKind::Flash, 1);
    MapInput key4;
    key4.consumableKey = 0;
    session.Tick(key4, kDt);
    CHECK(session.ThrowableMode());
    CHECK(session.SelectedThrowable() == ThrowableKind::Frag);
    CHECK(!session.WeaponVisible());
    CHECK(!session.ThrowArcPoints().empty());
    session.Tick(key4, kDt); // cycle
    CHECK(session.SelectedThrowable() == ThrowableKind::Smoke);
    session.Tick(key4, kDt);
    CHECK(session.SelectedThrowable() == ThrowableKind::Flash);
    session.Tick(key4, kDt);
    CHECK(session.SelectedThrowable() == ThrowableKind::Frag);
    MapInput holdFire;
    holdFire.fire = true;
    tick(holdFire, 60); // 1 s: charged, frag cooking
    CHECK(session.ThrowCharge01() > 0.9f);
    CHECK(session.ThrowCookSec() > 0.8f);
    CHECK(session.ConsumablePose().handRaise01 > 0.8f);
    session.player.s.pitchDeg = 25.0f;
    session.Tick(idle, kDt); // release
    CHECK(session.Throwables().thrown.size() == 1);
    CHECK(session.Consumables().ThrowableCount(ThrowableKind::Frag) ==
          0);
    CHECK(session.ThrowableMode()); // smoke still stocked, stays up
    CHECK(session.SelectedThrowable() == ThrowableKind::Smoke);
    MapInput key1;
    key1.weaponSlot = 0;
    session.Tick(key1, kDt);
    CHECK(!session.ThrowableMode());
    // Step well clear: a cooked frag bouncing off the room wall
    // can come back, and self-damage is real.
    session.player.s.position = {-5.0f, -5.0f, 0.05f};
    for (int i = 0; i < 60 * 4; ++i) {
        session.player.s.health = 100.0f;
        session.Tick(idle, kDt);
    }
    CHECK(session.Throwables().thrown.empty());
    CHECK(session.player.s.alive);

    // Key 5 heal channel: bandage 50 -> 65, item spent on completion.
    session.Spawn();
    tick(idle, 30);
    session.player.s.health = 50.0f;
    MapInput key5;
    key5.consumableKey = 1;
    session.Tick(key5, kDt);
    CHECK(session.UsingConsumable());
    CHECK(session.UsingKind() == HealKind::Bandage);
    CHECK(!session.WeaponVisible());
    tick(idle, 120);
    CHECK(session.UseProgress01() > 0.4f);
    CHECK(session.ConsumablePose().handRaise01 > 0.5f);
    CHECK(session.player.s.health == 50.0f); // not yet applied
    tick(idle, 180);
    CHECK(!session.UsingConsumable());
    CHECK_NEAR(session.player.s.health, 65.0f, 0.5f);
    CHECK(session.Consumables().HealCount(HealKind::Bandage) == 1);
    // Sprint cancels and keeps the item.
    session.player.s.health = 50.0f;
    session.Tick(key5, kDt);
    CHECK(session.UsingConsumable());
    MapInput sprint;
    sprint.sprint = true;
    sprint.moveForward = 1.0f;
    session.Tick(sprint, kDt);
    CHECK(!session.UsingConsumable());
    CHECK(session.Consumables().HealCount(HealKind::Bandage) == 1);
    // Medkit at low HP, bandage cap at 75.
    session.GiveHeal(HealKind::Medkit, 1);
    session.player.s.health = 30.0f;
    session.Tick(key5, kDt);
    CHECK(session.UsingKind() == HealKind::Medkit);
    tick(idle, 60 * 9);
    CHECK_NEAR(session.player.s.health, 100.0f, 0.5f);
    session.player.s.health = 70.0f;
    session.Tick(key5, kDt);
    tick(idle, 60 * 5);
    CHECK_NEAR(session.player.s.health, 75.0f, 0.5f);

    // Key 6 drink: boost meter, HP regen, speed scale.
    session.GiveHeal(HealKind::EnergyDrink, 1);
    session.player.s.health = 80.0f;
    MapInput key6;
    key6.consumableKey = 2;
    session.Tick(key6, kDt);
    CHECK(session.UsingConsumable() &&
          session.UsingKind() == HealKind::EnergyDrink);
    tick(idle, 60 * 4);
    CHECK(session.BoostPoints() > 25.0f);
    float hpAfterDrink = session.player.s.health;
    tick(idle, 60 * 5);
    CHECK(session.player.s.health > hpAfterDrink + 2.0f);
    CHECK(session.player.s.speedScale > 1.0f);

    // Gear loot: equip, reject worse, headshot routes to helmet.
    session.Spawn();
    tick(idle, 30);
    session.DropGroundGear(session.player.s.position,
                           MakeGear(GearSlot::Vest, 2));
    CHECK(session.PickupNearbyLoot());
    CHECK(session.PlayerGear().vest.level == 2);
    CHECK(session.PlayerArmor() > 100.0f);
    session.DropGroundGear(session.player.s.position,
                           MakeGear(GearSlot::Vest, 1));
    CHECK(!session.PickupNearbyLoot()); // worse vest stays down
    CHECK(session.PlayerGear().vest.level == 2);
    session.DropGroundGear(session.player.s.position,
                           MakeGear(GearSlot::Helmet, 3));
    // Nearest loot is the helmet (dropped last, same spot: highest id
    // wins ties in NearbyLoot via distance then id ordering).
    bool helmetOn = false;
    for (int i = 0; i < 4 && !helmetOn; ++i) {
        session.PickupNearbyLoot();
        helmetOn = session.PlayerGear().helmet.level == 3;
    }
    CHECK(helmetOn);
    float vestBefore = session.PlayerGear().vest.durability;
    float helmBefore = session.PlayerGear().helmet.durability;
    session.player.s.health = 100.0f;
    session.DamagePlayer(50.0f, 99, "shot", "AR-416", true);
    CHECK(session.PlayerGear().helmet.durability < helmBefore);
    CHECK(session.PlayerGear().vest.durability == vestBefore);
    CHECK(session.player.s.health > 70.0f); // Lv3 helmet ate most
    float hpBeforeZone = session.player.s.health;
    session.DamagePlayer(20.0f, 0xFFFFFFFFu, "zone", "ZONE", false,
                         1.0f);
    CHECK_NEAR(hpBeforeZone - session.player.s.health, 20.0f, 0.5f);

    // Throwable / heal loot pickup into the bag.
    session.DropGroundThrowable(session.player.s.position,
                                ThrowableKind::Molotov, 2);
    CHECK(session.PickupNearbyLoot());
    CHECK(session.Consumables().ThrowableCount(
              ThrowableKind::Molotov) == 2);
    session.DropGroundHeal(session.player.s.position,
                           HealKind::EnergyDrink, 2);
    CHECK(session.PickupNearbyLoot());
    CHECK(session.Consumables().HealCount(HealKind::EnergyDrink) ==
          2);

    // Loot mix: every class in the 7-slot rotation.
    session.match.lootCount = 35;
    session.Spawn();
    CHECK(session.Loot().size() == 35);
    int kindCount[9] = {};
    for (const LootPickup& loot : session.Loot())
        kindCount[size_t(loot.kind)]++;
    CHECK(kindCount[size_t(LootKind::Weapon)] == 5);
    CHECK(kindCount[size_t(LootKind::Attachment)] == 5);
    CHECK(kindCount[size_t(LootKind::Throwable)] == 5);
    CHECK(kindCount[size_t(LootKind::Ammo)] == 5);
    CHECK(kindCount[size_t(LootKind::HealItem)] == 5);
    CHECK(kindCount[size_t(LootKind::Gear)] == 5);
    CHECK(kindCount[size_t(LootKind::RepairKit)] == 5);
    session.match.lootCount = 0;

    // ---- session effects on bots: frag / flash / smoke / molotov ----
    session.match.botCount = 1;
    session.Spawn();
    tick(idle, 30);
    CHECK(session.Bots().size() == 1);
    // Frag: underhand toss, pin the bot at the landing spot, run.
    {
        Bot& bot = session.Bots()[0];
        bot.weapon.mag = 0;
        bot.weapon.reserve = 0;
        Vec3 start = session.player.s.position;
        session.player.s.yawDeg = 0.0f;
        session.player.s.pitchDeg = 0.0f;
        session.Tick(key4, kDt);
        MapInput toss;
        toss.ads = true; // RMB underhand
        session.Tick(toss, kDt);
        CHECK(session.Throwables().thrown.size() == 1);
        session.player.s.position = start + Vec3{-5.0f, -5.0f, 0};
        float botHp = bot.health + bot.armor;
        for (int i = 0; i < 60 * 5; ++i) {
            Bot& b = session.Bots()[0];
            b.position = start + Vec3{2.2f, 0, 0};
            b.velocity = {};
            session.player.s.health = 100.0f;
            session.Tick(idle, kDt);
            if (!b.alive || b.downed) break;
        }
        Bot& after = session.Bots()[0];
        CHECK(!after.alive || after.downed ||
              after.health + after.armor < botHp - 15.0f);
    }
    // Flash: toss at your feet looking down, get blinded.
    session.Spawn();
    tick(idle, 30);
    session.Bots()[0].weapon.mag = 0;
    session.Bots()[0].weapon.reserve = 0;
    session.GiveThrowable(ThrowableKind::Flash, 1);
    session.Tick(key4, kDt); // frag selected
    session.Tick(key4, kDt); // cycle to flash
    CHECK(session.SelectedThrowable() == ThrowableKind::Flash);
    session.player.s.pitchDeg = -55.0f;
    {
        MapInput toss;
        toss.ads = true;
        session.Tick(toss, kDt);
    }
    bool blinded = false;
    for (int i = 0; i < 60 * 3 && !blinded; ++i) {
        session.player.s.pitchDeg = -55.0f;
        session.Tick(idle, kDt);
        blinded = session.PlayerBlind01() > 0.3f;
    }
    CHECK(blinded);
    // Smoke: volume up, standing in it fogs the player.
    session.Spawn();
    tick(idle, 30);
    session.Bots()[0].weapon.mag = 0;
    session.Bots()[0].weapon.reserve = 0;
    session.GiveThrowable(ThrowableKind::Smoke, 1);
    session.Tick(key4, kDt);
    session.Tick(key4, kDt);
    CHECK(session.SelectedThrowable() == ThrowableKind::Smoke);
    {
        MapInput toss;
        toss.ads = true;
        session.Tick(toss, kDt);
    }
    tick(idle, 60 * 4);
    CHECK(session.Throwables().smokes.size() == 1);
    if (!session.Throwables().smokes.empty()) {
        session.player.s.position =
            session.Throwables().smokes[0].center;
        session.Tick(idle, kDt);
        CHECK(session.PlayerSmokeDensity01() > 0.25f);
    }
    // Molotov: fire zone burns a pinned bot.
    session.Spawn();
    tick(idle, 30);
    session.GiveThrowable(ThrowableKind::Molotov, 1);
    session.Tick(key4, kDt);
    session.Tick(key4, kDt);
    CHECK(session.SelectedThrowable() == ThrowableKind::Molotov);
    {
        Vec3 start = session.player.s.position;
        Bot& bot = session.Bots()[0];
        bot.weapon.mag = 0;
        bot.weapon.reserve = 0;
        MapInput toss;
        toss.ads = true;
        session.Tick(toss, kDt);
        session.player.s.position = start + Vec3{-5.0f, 5.0f, 0};
        float botHp = bot.health + bot.armor;
        for (int i = 0; i < 60 * 4; ++i) {
            Bot& b = session.Bots()[0];
            b.position = start + Vec3{2.2f, 0, 0};
            b.velocity = {};
            session.player.s.health = 100.0f;
            session.Tick(idle, kDt);
        }
        CHECK(session.Throwables().fires.size() == 1);
        Bot& after = session.Bots()[0];
        CHECK(!after.alive || after.downed ||
              after.health + after.armor < botHp - 8.0f);
    }
}

static void TestValidationDiscovery() {
    using namespace ne;
    // ---- input sanity ---------------------------------------------
    {
        net::ClientValidator v;
        v.Reset(0.0);
        game::PlayerInput in;
        in.moveForward = 1.0f;
        in.moveRight = 1.0f; // legal diagonal
        auto verdict = v.ValidateInput(in, 0.0, 750.0f, false);
        CHECK(!verdict.clamped);
        CHECK(v.Score(0.0) == 0.0f);

        in.moveForward = 2.0f;
        in.moveRight = 2.0f; // speed multiplier attempt
        verdict = v.ValidateInput(in, 0.1, 750.0f, false);
        CHECK(verdict.clamped);
        CHECK_NEAR(std::sqrt(in.moveForward * in.moveForward +
                             in.moveRight * in.moveRight),
                   1.4142f, 0.01f);

        in = game::PlayerInput{};
        in.moveForward = std::nanf("");
        in.pitchDeg = 200.0f;
        verdict = v.ValidateInput(in, 0.2, 750.0f, false);
        CHECK(in.moveForward == 0.0f);
        CHECK_NEAR(in.pitchDeg, 89.0f, 0.01f);
        CHECK(verdict.violation == net::Violation::BadInput);

        // Contradictory buttons normalise silently.
        float scoreBefore = v.Score(0.3);
        in = game::PlayerInput{};
        in.leanLeft = in.leanRight = true;
        in.prone = in.sprint = true;
        v.ValidateInput(in, 0.3, 750.0f, false);
        CHECK(!in.leanLeft && !in.leanRight && !in.sprint);
        CHECK_NEAR(v.Score(0.3), scoreBefore, 0.01f);

        // Fire while downed strips without scoring (client lag).
        in = game::PlayerInput{};
        in.fire = true;
        verdict = v.ValidateInput(in, 0.4, 750.0f, true);
        CHECK(!in.fire && !verdict.fireStripped);
    }
    // ---- angle snap -------------------------------------------------
    {
        net::ClientValidator v;
        v.Reset(0.0);
        game::PlayerInput in;
        in.yawDeg = 0.0f;
        v.ValidateInput(in, 0.0, 750.0f, false);
        in.yawDeg = 30.0f; // fast flick, legal
        auto verdict = v.ValidateInput(in, 1.0 / 60, 750.0f, false);
        CHECK(verdict.violation == net::Violation::None);
        in.yawDeg = -150.0f; // 180 snap in one tick
        verdict = v.ValidateInput(in, 2.0 / 60, 750.0f, false);
        CHECK(verdict.violation == net::Violation::AngleSnap);
        // Clamped to a 120-degree step from the previous yaw (30).
        CHECK_NEAR(std::fabs(in.yawDeg - 30.0f), 120.0f, 0.01f);
    }
    // ---- fire rate --------------------------------------------------
    {
        // Holding full-auto: one edge, never stripped.
        net::ClientValidator v;
        v.Reset(0.0);
        int stripped = 0;
        for (int i = 0; i < 180; ++i) {
            game::PlayerInput in;
            in.fire = true;
            if (v.ValidateInput(in, i / 60.0, 750.0f, false)
                    .fireStripped)
                ++stripped;
        }
        CHECK(stripped == 0);
        CHECK(v.Score(3.0) == 0.0f);
    }
    {
        // Semi pistol clicked 6x/s: legal (450 rpm = 7.5/s).
        net::ClientValidator v;
        v.Reset(0.0);
        int stripped = 0;
        for (int i = 0; i < 180; ++i) {
            game::PlayerInput in;
            in.fire = (i % 10) == 0;
            if (v.ValidateInput(in, i / 60.0,
                                net::WeaponRpmForCatalogId(4), false)
                    .fireStripped)
                ++stripped;
        }
        CHECK(stripped == 0);
    }
    {
        // Rapid-fire macro toggling every other tick on a pistol,
        // and bolt-action spam: both stripped + scored.
        net::ClientValidator v;
        v.Reset(0.0);
        int stripped = 0;
        for (int i = 0; i < 120; ++i) {
            game::PlayerInput in;
            in.fire = (i % 2) == 0;
            if (v.ValidateInput(in, i / 60.0,
                                net::WeaponRpmForCatalogId(4), false)
                    .fireStripped)
                ++stripped;
        }
        CHECK(stripped > 0);
        CHECK(v.Score(2.0) > 0.0f);

        net::ClientValidator bolt;
        bolt.Reset(0.0);
        stripped = 0;
        for (int i = 0; i < 120; ++i) {
            game::PlayerInput in;
            in.fire = (i % 5) == 0; // 12 edges/s, SR-98 cycles 1.1/s
            if (bolt.ValidateInput(in, i / 60.0,
                                   net::WeaponRpmForCatalogId(2), false)
                    .fireStripped)
                ++stripped;
        }
        CHECK(stripped > 0);
        CHECK_NEAR(net::WeaponRpmForCatalogId(0), 750.0f, 0.1f);
        CHECK_NEAR(net::WeaponRpmForCatalogId(1), 950.0f, 0.1f);
        CHECK(net::WeaponRpmForCatalogId(99) >= 900.0f);
    }
    // ---- input tick rate + packet rate ------------------------------
    {
        net::ClientValidator v;
        v.Reset(0.0);
        bool ok = true;
        for (uint32_t tick = 1; tick <= 180; ++tick)
            ok = v.NoteInputTicks(tick, tick / 60.0) && ok;
        CHECK(ok); // honest 60 Hz
        CHECK(!v.NoteInputTicks(180 + 500, 3.0)); // tick jump flood
        CHECK(v.Score(3.0) > 0.0f);

        net::ClientValidator flood;
        flood.Reset(0.0);
        int accepted = 0;
        for (uint32_t tick = 1; tick <= 300; ++tick)
            if (flood.NoteInputTicks(tick, 0.0)) ++accepted;
        CHECK(accepted < 60); // burst allowance only

        net::ClientValidator packets;
        packets.Reset(0.0);
        int allowed = 0;
        for (int i = 0; i < 1000; ++i)
            if (packets.AllowPacket(0.0, false)) ++allowed;
        CHECK(allowed == 120); // packet burst
        CHECK(packets.Stats().packetsRateLimited > 0);
        net::ClientValidator inputs;
        inputs.Reset(0.0);
        allowed = 0;
        for (int i = 0; i < 1000; ++i)
            if (inputs.AllowPacket(0.0, true)) ++allowed;
        CHECK(allowed == 60); // tighter input-packet burst
        // Buckets refill with time.
        CHECK(packets.AllowPacket(10.0, false));
    }
    // ---- speed / teleport -------------------------------------------
    {
        net::ClientValidator v;
        v.Reset(0.0);
        Vec3 pos{0.1f, 0, 0}, vel{6, 0, 0};
        auto move = v.ValidateMovement({0, 0, 0}, pos, vel, 1.0f / 60,
                                       0.0);
        CHECK(!move.reverted && !move.clamped);

        pos = {50, 0, 0};
        vel = {0, 0, 0};
        move = v.ValidateMovement({0, 0, 0}, pos, vel, 1.0f / 60, 0.1);
        CHECK(move.reverted);
        CHECK(move.violation == net::Violation::Teleport);
        CHECK(pos.x == 0.0f && vel.x == 0.0f);
        CHECK_NEAR(v.Score(0.1), 25.0f, 0.01f);

        pos = {0.1f, 0, 0};
        vel = {30, 0, 0}; // speedhack velocity
        move = v.ValidateMovement({0, 0, 0}, pos, vel, 1.0f / 60, 0.2);
        CHECK(move.clamped && !move.reverted);
        CHECK_NEAR(vel.x, 12.0f, 0.01f);

        pos = {5000, 0, 0}; // out of world bounds
        vel = {};
        move = v.ValidateMovement({0, 0, 0}, pos, vel, 1.0f / 60, 0.3);
        CHECK(move.reverted);

        pos = {std::nanf(""), 0, 0};
        move = v.ValidateMovement({1, 2, 3}, pos, vel, 1.0f / 60, 0.4);
        CHECK(move.reverted && pos.x == 1.0f);

        // Falling fast is legal; host-exempt moves skip checks.
        pos = {0, 0, 9.3f};
        vel = {0, 0, -40};
        move = v.ValidateMovement({0, 0, 10}, pos, vel, 1.0f / 60, 0.5);
        CHECK(!move.reverted && !move.clamped);
        pos = {100, 0, 0};
        move = v.ValidateMovement({0, 0, 0}, pos, vel, 1.0f / 60, 0.6,
                                  true);
        CHECK(!move.reverted && pos.x == 100.0f);
    }
    // ---- scoring: warn, kick, decay ---------------------------------
    {
        net::ClientValidator v;
        v.Reset(0.0);
        v.AddScore(net::Violation::Teleport, 25.0f, 0.0);
        v.AddScore(net::Violation::Teleport, 25.0f, 0.0);
        CHECK(v.ShouldWarn(0.0));
        CHECK(!v.ShouldKick(0.0));
        v.AddScore(net::Violation::Teleport, 50.0f, 0.0);
        CHECK(v.ShouldKick(0.0));
        CHECK(!v.ShouldKick(30.0)); // decayed by clean time
        CHECK_NEAR(v.Score(30.0), 40.0f, 0.01f);
    }
    // ---- name filter + chat filter ----------------------------------
    {
        net::ValidationConfig cfg;
        auto name = [&](const std::string& raw,
                        std::vector<std::string> taken = {}) {
            return net::ValidatePlayerName(raw, cfg, taken);
        };
        CHECK(name("Charles").ok);
        CHECK(name("  Charles   The  Great ").name ==
              "Charles The Great");
        CHECK(name("").name == "PLAYER");
        CHECK(name("!!!").name == "PLAYER");
        CHECK(!name("admin").ok);
        CHECK(!name("Admin2").ok);
        CHECK(!name("SERVER").ok);
        CHECK(!name("f.u.c.k").ok);  // separator evasion
        CHECK(!name("sh1t").ok);     // leetspeak evasion
        CHECK(name("assassin").ok);  // no Scunthorpe problem
        CHECK(name("class").ok);
        CHECK(name("Charles", {"Charles"}).name == "Charles (2)");
        CHECK(name("charles", {"Charles", "Charles (2)"}).name ==
              "charles (3)");
        net::ValidationConfig noFilter = cfg;
        noFilter.nameFilter = false;
        CHECK(net::ValidatePlayerName("admin", noFilter, {}).ok);
        net::ValidationConfig extra = cfg;
        extra.extraBlockedWords = {"banana"};
        CHECK(!net::ValidatePlayerName("BananaFan", extra, {}).ok);

        bool changed = false;
        CHECK(net::FilterChatText("hello friend", cfg, &changed) ==
              "hello friend");
        CHECK(!changed);
        CHECK(net::FilterChatText("you shit head", cfg, &changed) ==
              "you *** head");
        CHECK(changed);
        CHECK(net::FilterChatText("sh1t", cfg) == "***");
        net::ValidationConfig noChat = cfg;
        noChat.chatFilter = false;
        CHECK(net::FilterChatText("shit", noChat) == "shit");

        // Config plumbing.
        ne::Config config;
        config.Set("net.validation", "0");
        config.Set("net.maxSpeed", "9.5");
        config.Set("net.blockedWords", "banana, kiwi");
        net::ValidationConfig fromCfg =
            net::ValidationConfig::FromConfig(config);
        CHECK(!fromCfg.enabled);
        CHECK_NEAR(fromCfg.maxHorizontalSpeed, 9.5f, 0.01f);
        CHECK(fromCfg.extraBlockedWords.size() == 2);
    }
    // ---- discovery wire format --------------------------------------
    {
        net::Address from{0xC0A80105u, 50000}; // 192.168.1.5
        auto query = net::EncodeDiscoveryQuery(12345);
        net::DiscoveryPacket packet;
        CHECK(net::DecodeDiscoveryPacket(query.data(), query.size(),
                                         from, packet));
        CHECK(packet.type == net::DiscoveryMsg::Query);
        CHECK(packet.nonce == 12345);

        net::ServerInfo info;
        info.name = "Charles's game";
        info.map = "mp_lobby";
        info.mode = "Squad";
        info.address = {0x0A000001u, 27960}; // payload IP is ignored
        info.players = 3;
        info.maxPlayers = 16;
        info.protocolVersion = net::kProtocolVersion;
        auto reply = net::EncodeDiscoveryReply(info, 777, false);
        CHECK(reply.size() < 256);
        CHECK(net::DecodeDiscoveryPacket(reply.data(), reply.size(),
                                         from, packet));
        CHECK(packet.type == net::DiscoveryMsg::Reply);
        CHECK(packet.nonce == 777);
        CHECK(packet.info.name == "Charles's game");
        CHECK(packet.info.map == "mp_lobby");
        CHECK(packet.info.players == 3 && packet.info.maxPlayers == 16);
        CHECK(packet.info.address.ipv4 == from.ipv4); // source IP wins
        CHECK(packet.info.address.port == 27960);
        CHECK(packet.info.HostString() == "192.168.1.5");
        CHECK(packet.info.compatible);
        CHECK(!packet.info.Full());

        info.protocolVersion = 99;
        auto future = net::EncodeDiscoveryReply(info, 1, true);
        CHECK(net::DecodeDiscoveryPacket(future.data(), future.size(),
                                         from, packet));
        CHECK(packet.type == net::DiscoveryMsg::Announce);
        CHECK(!packet.info.compatible);

        // Malformed packets are dropped, never crash.
        CHECK(!net::DecodeDiscoveryPacket(nullptr, 0, from, packet));
        std::vector<uint8_t> junk = {'N', 'E', 'D', '1', 2, 1};
        CHECK(!net::DecodeDiscoveryPacket(junk.data(), junk.size(),
                                          from, packet));
        auto badPlayers = reply;
        badPlayers[13] = 99; // players byte > maxPlayers
        CHECK(!net::DecodeDiscoveryPacket(badPlayers.data(),
                                          badPlayers.size(), from,
                                          packet));
        auto badMagic = reply;
        badMagic[0] = 'X';
        CHECK(!net::DecodeDiscoveryPacket(badMagic.data(),
                                          badMagic.size(), from,
                                          packet));
        std::vector<uint8_t> oversize(300, 0);
        std::memcpy(oversize.data(), reply.data(), reply.size());
        CHECK(!net::DecodeDiscoveryPacket(oversize.data(),
                                          oversize.size(), from,
                                          packet));
    }
    // ---- announcer query handling + rate limit ----------------------
    {
        net::LanAnnouncer announcer;
        net::ServerInfo info;
        info.name = "Host Game";
        info.map = "Island (terrain)";
        info.mode = "Squad";
        info.address = {0, 27960};
        info.players = 1;
        info.maxPlayers = 16;
        announcer.SetInfo(info);
        net::Address browserAddr{0xC0A80106u, 40000};
        auto query = net::EncodeDiscoveryQuery(42);
        std::vector<uint8_t> reply;
        int replies = 0;
        std::vector<uint8_t> firstReply;
        for (int i = 0; i < 10; ++i)
            if (announcer.ProcessDatagram(query.data(), query.size(),
                                          browserAddr, 100.0, reply)) {
                ++replies;
                if (firstReply.empty()) firstReply = reply;
            }
        reply = firstReply;
        CHECK(replies >= 1 && replies <= 4); // per-source rate limit
        CHECK(announcer.Stats().repliesRateLimited > 0);
        net::DiscoveryPacket packet;
        CHECK(net::DecodeDiscoveryPacket(reply.data(), reply.size(),
                                         net::Address{0xC0A80107u, 27961},
                                         packet));
        CHECK(packet.nonce == 42);
        CHECK(packet.info.name == "Host Game");
        CHECK(packet.info.map == "Island (terrain)");
        // Garbage and non-queries get no reply.
        std::vector<uint8_t> junk = {1, 2, 3};
        CHECK(!announcer.ProcessDatagram(junk.data(), junk.size(),
                                         browserAddr, 100.0, reply));
        auto announce = net::EncodeDiscoveryReply(info, 1, true);
        CHECK(!announcer.ProcessDatagram(announce.data(),
                                         announce.size(), browserAddr,
                                         100.0, reply));
    }
    // ---- browser list: dedupe, update, sort, expiry -----------------
    {
        net::ServerBrowser browser;
        net::DiscoveryConfig cfg;
        cfg.discoveryPort = 0; // no listen socket in the sandbox
        std::string error;
        bool started = browser.Start(cfg, error);
        auto feed = [&](uint32_t ip, const char* name, int players,
                        int maxPlayers, double now, bool announce) {
            net::ServerInfo info;
            info.name = name;
            info.map = "mp_lobby";
            info.mode = "Squad";
            info.address = {0, 27960};
            info.players = players;
            info.maxPlayers = maxPlayers;
            info.protocolVersion = net::kProtocolVersion;
            auto bytes = net::EncodeDiscoveryReply(info, 0, announce);
            return browser.ProcessDatagram(bytes.data(), bytes.size(),
                                           net::Address{ip, 27961},
                                           now);
        };
        CHECK(feed(0xC0A80105u, "Alpha", 2, 16, 0.0, false));
        CHECK(feed(0xC0A80106u, "Bravo", 8, 16, 0.0, true));
        CHECK(browser.ServerCount() == 2);
        // Same endpoint again: update, not duplicate.
        CHECK(feed(0xC0A80105u, "Alpha", 5, 16, 1.0, false));
        CHECK(browser.ServerCount() == 2);
        auto servers = browser.Servers();
        CHECK(servers.size() == 2);
        // No ping samples yet: most players first.
        CHECK(servers[0].name == "Bravo");
        CHECK(servers[1].players == 5);
        // Queries and garbage do not enter the list.
        auto query = net::EncodeDiscoveryQuery(1);
        CHECK(!browser.ProcessDatagram(query.data(), query.size(),
                                       net::Address{0xC0A80105u, 1},
                                       1.0));
        CHECK(browser.ServerCount() == 2);
        if (started) {
            // Both expire after the timeout with no refresh.
            for (int i = 0; i < 60; ++i) browser.Tick(0.25f);
            CHECK(browser.ServerCount() == 0);
            CHECK(browser.Stats().serversExpired == 2);
            browser.Stop();
        } else {
            std::printf("note: browser socket unavailable (%s), "
                        "expiry checks skipped\n", error.c_str());
        }
    }
    // ---- lobby server-browser screen --------------------------------
    {
        using namespace engine::lobby;
        ItemCatalog catalog;
        Lobby::Events events;
        int refreshes = 0, hosts = 0;
        ServerBrowserEntry joined;
        events.onRefreshServers = [&] { ++refreshes; };
        events.onHostServer = [&] { ++hosts; };
        events.onJoinServer = [&](const ServerBrowserEntry& e) {
            joined = e;
        };
        Lobby lobby(catalog, events);
        auto showcase = lobby.buildUi();
        CHECK(showcase->find("servers") != nullptr);
        lobby.show(Screen::ServerBrowser);
        CHECK(lobby.screen() == Screen::ServerBrowser);
        CHECK(!lobby.joinSelectedServer()); // nothing listed yet
        ServerBrowserEntry full;
        full.name = "Full Server";
        full.host = "192.168.1.5";
        full.players = full.maxPlayers = 16;
        ServerBrowserEntry open;
        open.name = "Open Server";
        open.map = "mp_lobby";
        open.host = "192.168.1.6";
        open.port = 27960;
        open.players = 3;
        open.pingMs = 12;
        lobby.setServerEntries({full, open}, "2 server(s) on the LAN");
        CHECK(lobby.serverEntries().size() == 2);
        // Default selection skips the full server.
        CHECK(lobby.selectedServer() != nullptr);
        CHECK(lobby.selectedServer()->name == "Open Server");
        auto ui = lobby.buildUi();
        CHECK(ui->find("servers_join") != nullptr);
        CHECK(ui->find("server_row_1") != nullptr);
        CHECK(lobby.joinSelectedServer());
        CHECK(joined.host == "192.168.1.6" && joined.port == 27960);
        lobby.selectServer(0);
        CHECK(!lobby.joinSelectedServer()); // full
        CHECK(lobby.refreshServers() && refreshes == 1);
        CHECK(lobby.hostServer() && hosts == 1);
        lobby.back();
        CHECK(lobby.screen() == Screen::Showcase);
    }
    // Weapon id rides input (protocol v3) for fire-rate checks.
    {
        game::PlayerInput in;
        in.tick = 7;
        in.weaponId = 4;
        net::BitWriter w;
        net::WriteInput(w, in);
        net::BitReader r{w.data.data(), w.data.size()};
        game::PlayerInput out = net::ReadInput(r);
        CHECK(r.ok && out.weaponId == 4);
    }
    // ---- guarded UDP loopback (sandbox may block UDP) ---------------
    {
        net::NetServer server;
        std::string error;
        net::ValidationConfig vcfg;
        server.SetValidationConfig(vcfg);
        server.SetServerName("Test Host");
        if (server.Start(0, 16, error)) {
            server.AddLocalPlayer("Host");
            net::NetClient client;
            bool connecting = client.Connect(
                "127.0.0.1", server.Port(), "Guest", error);
            bool connected = false;
            if (connecting) {
                for (int i = 0; i < 240 && !connected; ++i) {
                    server.Tick(1.0f / 60, nullptr);
                    client.Tick(1.0f / 60);
                    connected = client.State() ==
                                net::ClientState::Connected;
                }
            }
            if (connected) {
                CHECK(server.PlayerCount() == 2);
                CHECK(client.ServerName() == "Test Host");
                client.Disconnect();
                for (int i = 0; i < 60; ++i) {
                    server.Tick(1.0f / 60, nullptr);
                    client.Tick(1.0f / 60);
                }
                // Blocked name is rejected with a reason.
                net::NetClient bad;
                if (bad.Connect("127.0.0.1", server.Port(), "admin",
                                error)) {
                    for (int i = 0; i < 240; ++i) {
                        server.Tick(1.0f / 60, nullptr);
                        bad.Tick(1.0f / 60);
                        if (bad.State() == net::ClientState::Failed)
                            break;
                    }
                    CHECK(bad.State() == net::ClientState::Failed);
                    CHECK(server.Stats().namesRejected >= 1);
                }
            } else {
                std::printf("note: UDP loopback unavailable, net "
                            "integration checks skipped\n");
            }
            server.Stop();
        }
        // Discovery loopback: announcer -> browser query/reply.
        net::LanAnnouncer announcer;
        net::DiscoveryConfig dcfg;
        dcfg.discoveryPort = 0; // ephemeral, unicast query below
        net::ServerInfo info;
        info.name = "Loopback Host";
        info.map = "mp_lobby";
        info.address = {0, 27960};
        info.players = 1;
        info.maxPlayers = 16;
        if (announcer.Start(dcfg, info, error)) {
            net::ServerBrowser browser;
            if (browser.Start(dcfg, error)) {
                browser.QueryAddress(
                    net::Address::Loopback(announcer.Port()));
                for (int i = 0; i < 120; ++i) {
                    announcer.Tick(1.0f / 60);
                    browser.Tick(1.0f / 60);
                    if (browser.ServerCount() > 0) break;
                }
                if (browser.ServerCount() > 0) {
                    auto servers = browser.Servers();
                    CHECK(servers[0].name == "Loopback Host");
                    CHECK(servers[0].HostString() == "127.0.0.1");
                    CHECK(servers[0].pingMs >= 0.0f);
                } else {
                    std::printf("note: UDP loopback unavailable, "
                                "discovery integration skipped\n");
                }
                browser.Stop();
            }
            announcer.Stop();
        }
    }
}


static void TestSpectateTheater() {
    using namespace ne::app;
    using namespace ne::game;
    constexpr float kDt = 1.0f / 60.0f;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path tmpDir = fs::temp_directory_path(ec) / "ne_theater_test";
    fs::remove_all(tmpDir, ec);
    fs::create_directories(tmpDir, ec);
    const std::string dir = tmpDir.string();

    // ---- spectate controller: cycle, auto-advance, free-cam ----
    {
        auto target = [](uint32_t id, int slot, ne::Vec3 pos,
                         bool alive = true, bool downed = false) {
            SpectateTarget t;
            t.id = id; t.slot = slot; t.position = pos;
            t.name = "MATE" + std::to_string(slot);
            t.yawDeg = 90.0f; t.alive = alive; t.downed = downed;
            return t;
        };
        std::vector<SpectateTarget> mates = {
            target(11, 1, {10, 0, 0}), target(12, 2, {20, 0, 0}),
            target(13, 3, {30, 0, 0}, true, true), // downed: watchable
            target(14, 4, {40, 0, 0}, false),       // dead: skipped
        };
        SpectateController spec;
        CHECK(!spec.Active());
        CHECK(spec.Begin(mates, {0, 0, 0}, 0.0f, 0.0f));
        CHECK(spec.Active() && spec.TargetId() == 11);
        CHECK_NEAR(spec.Camera().eye.x, 10.0f, 0.01f);
        CHECK_NEAR(spec.Camera().eye.z, 1.62f, 0.01f);
        SpectateInput in;
        in.cycleNext = true;
        CHECK(spec.Tick(kDt, in, mates));
        CHECK(spec.TargetId() == 12);
        in = SpectateInput{}; in.cycleNext = true;
        spec.Tick(kDt, in, mates);
        CHECK(spec.TargetId() == 13); // downed teammate
        CHECK_NEAR(spec.Camera().eye.z, 0.55f, 0.01f); // prone eye
        in = SpectateInput{}; in.cycleNext = true;
        spec.Tick(kDt, in, mates);
        CHECK(spec.TargetId() == 11); // wraps, dead skipped
        in = SpectateInput{}; in.cyclePrev = true;
        spec.Tick(kDt, in, mates);
        CHECK(spec.TargetId() == 13);
        // Watched teammate dies: auto-advance to next up.
        mates[2].alive = false; mates[2].downed = false;
        spec.Tick(kDt, SpectateInput{}, mates);
        CHECK(spec.TargetId() == 11);
        CHECK(!spec.Exhausted());
        // Third-person view toggle + orbit.
        in = SpectateInput{}; in.toggleView = true;
        spec.Tick(kDt, in, mates);
        CHECK(spec.View() == SpectateView::ThirdPerson);
        float dist = (spec.Camera().eye - ne::Vec3{10, 0, 1.25f}).Length();
        CHECK(dist > 3.0f && dist < 6.0f);
        // Free-cam: seeded at current camera, flies forward.
        ne::Vec3 before = spec.Camera().eye;
        in = SpectateInput{}; in.toggleFreeCam = true;
        spec.Tick(kDt, in, mates);
        CHECK(spec.FreeCam());
        CHECK_NEAR(spec.Camera().eye.x, before.x, 0.01f);
        in = SpectateInput{}; in.moveForward = 1.0f;
        for (int i = 0; i < 60; ++i) spec.Tick(kDt, in, mates);
        CHECK((spec.Camera().eye - before).Length() > 3.0f);
        in = SpectateInput{}; in.toggleFreeCam = true;
        spec.Tick(kDt, in, mates);
        CHECK(!spec.FreeCam() && spec.TargetId() == 11);
        // Squad wiped: exhausted (even the signal the session ends on).
        for (auto& m : mates) m.alive = false;
        spec.Tick(kDt, SpectateInput{}, mates);
        CHECK(spec.Exhausted());
        SpectateController empty;
        CHECK(!empty.Begin(mates, {0, 0, 0}, 0.0f, 0.0f));
    }

    // ---- replay file: roundtrip, library, prune, corruption ----
    ReplayFile replay;
    {
        replay.meta.matchId = 4242;
        replay.meta.recordedAtUnix = 1767000000;
        replay.meta.mapName = "mp_lobby";
        replay.meta.mapPath = "map_source/mp_lobby.map";
        replay.meta.modeName = "Squad";
        replay.meta.playerName = "PLAYER";
        replay.meta.placement = 3;
        replay.meta.totalSquads = 25;
        replay.meta.totalPlayers = 4;
        replay.meta.kills = 5;
        replay.meta.durationSec = 20.0f;
        replay.roster = {{0, "PLAYER", 0, 0, true},
                         {1, "VIPER", 1, 0, false},
                         {2, "MATE", 0, 1, false}};
        replay.clip.start = 0.0f;
        replay.clip.end = 20.0f;
        for (int i = 0; i <= 200; ++i) {
            float t = i * 0.1f;
            for (uint32_t id = 0; id < 3; ++id) {
                ReplaySample s;
                s.t = t; s.id = id;
                s.position = {t * 2.0f + id * 10.0f, float(id), 0};
                s.yawDeg = 45.0f; s.health = 100.0f - t;
                s.alive = !(id == 1 && t >= 10.0f);
                s.weaponId = 0;
                replay.clip.samples.push_back(s);
            }
            if (i % 10 == 0) {
                ReplayZoneSample z;
                z.t = t; z.center = {0, 0, 0};
                z.radius = 500.0f - t * 10.0f;
                z.targetCenter = {10, 0, 0};
                z.targetRadius = 300.0f;
                replay.clip.zone.push_back(z);
            }
        }
        replay.clip.events.push_back(
            {10.0f, ReplayEventKind::Death, 0, 1, {20, 0, 0}, 0, true});
        std::string error;
        std::string path = SaveReplayToLibrary(dir, replay, 20, error);
        CHECK(!path.empty());
        auto entries = ListReplays(dir);
        CHECK(entries.size() == 1);
        if (!entries.empty()) {
            CHECK(entries[0].meta.placement == 3);
            CHECK(entries[0].meta.kills == 5);
            CHECK(entries[0].fileSize > 0);
            ReplayFile loaded;
            CHECK(LoadReplayFile(entries[0].path, loaded, error));
            CHECK(loaded.roster.size() == 3);
            CHECK(loaded.clip.samples.size() ==
                  replay.clip.samples.size());
            CHECK(loaded.clip.zone.size() == replay.clip.zone.size());
            ReplaySample mid;
            CHECK(loaded.clip.SampleAt(0, 5.05f, mid));
            CHECK_NEAR(mid.position.x, 10.1f, 0.05f);
            // Corrupt one byte: checksum must reject it.
            std::fstream f(entries[0].path,
                           std::ios::in | std::ios::out |
                               std::ios::binary);
            f.seekp(60);
            char byte = 0;
            f.seekg(60); f.get(byte);
            f.seekp(60); f.put(char(byte ^ 0xFF));
            f.close();
            ReplayFile bad;
            CHECK(!LoadReplayFile(entries[0].path, bad, error));
        }
        // Prune: keep only the newest 2 of 3 saves.
        for (int i = 0; i < 3; ++i) {
            ReplayFile extra = replay;
            extra.meta.matchId = 5000 + i;
            extra.meta.recordedAtUnix = 1767000100 + i;
            CHECK(!SaveReplayToLibrary(dir, extra, 2, error).empty());
        }
        entries = ListReplays(dir);
        CHECK(entries.size() == 2);
        if (entries.size() == 2)
            CHECK(entries[0].meta.matchId == 5002); // newest first
        CHECK(ListReplays(dir + "/missing").empty());
    }

    // ---- theater player: transport, speed, cameras, markers ----
    {
        TheaterPlayer player;
        player.Load(replay);
        CHECK(player.Loaded() && player.Playing());
        CHECK(player.TargetId() == 0);
        CHECK_NEAR(player.Duration(), 20.0f, 0.01f);
        player.Tick(1.0f, TheaterInput{});
        CHECK_NEAR(player.Time(), 1.0f, 0.01f);
        TheaterInput in; in.pauseToggle = true;
        player.Tick(1.0f, in);
        CHECK(!player.Playing());
        CHECK_NEAR(player.Time(), 1.0f, 0.01f); // paused: no advance
        in = TheaterInput{}; in.seekForward = true;
        player.Tick(0.0f, in);
        CHECK_NEAR(player.Time(), 6.0f, 0.01f); // +5 s step
        player.Seek01(0.25f);
        CHECK_NEAR(player.Time(), 5.0f, 0.01f);
        CHECK_NEAR(player.Progress01(), 0.25f, 0.01f);
        in = TheaterInput{}; in.scrubAxis = 1.0f; // hold D scrub
        player.Tick(1.0f, in);
        CHECK(player.Time() > 5.5f);
        player.SetSpeed(2.0f);
        CHECK_NEAR(player.Speed(), 2.0f, 0.01f);
        player.CycleSpeed(+1);
        CHECK_NEAR(player.Speed(), 4.0f, 0.01f);
        player.CycleSpeed(-10);
        CHECK_NEAR(player.Speed(), 0.25f, 0.01f);
        // Cameras: first -> third (orbit) -> free (fly) -> first.
        CHECK(player.CameraMode() == TheaterCameraMode::FirstPerson);
        CHECK(player.Camera().valid);
        in = TheaterInput{}; in.cameraCycle = true;
        player.Tick(0.0f, in);
        CHECK(player.CameraMode() == TheaterCameraMode::ThirdPerson);
        in = TheaterInput{}; in.cameraCycle = true;
        player.Tick(0.0f, in);
        CHECK(player.CameraMode() == TheaterCameraMode::FreeCam);
        ne::Vec3 eyeBefore = player.Camera().eye;
        in = TheaterInput{}; in.moveForward = 1.0f;
        for (int i = 0; i < 60; ++i) player.Tick(kDt, in);
        CHECK((player.Camera().eye - eyeBefore).Length() > 3.0f);
        in = TheaterInput{}; in.cameraCycle = true;
        player.Tick(0.0f, in);
        CHECK(player.CameraMode() == TheaterCameraMode::FirstPerson);
        // Cycle watched player through the roster.
        in = TheaterInput{}; in.cycleNext = true;
        auto ev = player.Tick(0.0f, in);
        CHECK(ev.targetChanged && player.TargetId() == 1);
        CHECK(player.TargetName() == "VIPER");
        // Death markers + jump.
        CHECK(player.DeathMarkers().size() == 1);
        player.Seek(0.0f);
        CHECK(player.JumpToNextDeath());
        CHECK_NEAR(player.Time(), 8.0f, 0.01f); // 2 s before death
        // States + zone at playhead.
        CHECK(player.States().size() == 3);
        ReplayZoneSample zone;
        CHECK(player.ZoneState(zone));
        CHECK(zone.radius < 500.0f);
        CHECK(!player.HudLine().empty());
        // Play to the end: stops, ended event.
        player.Seek(19.9f);
        player.Play();
        ev = player.Tick(1.0f, TheaterInput{});
        CHECK(ev.ended && !player.Playing());
        CHECK_NEAR(player.Time(), 20.0f, 0.01f);
    }

    // ---- lobby theater screen state ----
    {
        using namespace engine::lobby;
        ItemCatalog catalog;
        Lobby::Events events;
        std::string playedPath;
        events.onPlayReplay =
            [&](const ReplayLibraryEntry& entry) {
                playedPath = entry.path;
            };
        Lobby lobby(catalog, events);
        lobby.setReplayDir(dir);
        CHECK(lobby.replays().size() == 2);
        CHECK(lobby.selectedReplay() != nullptr);
        lobby.show(Screen::Theater);
        CHECK(lobby.screen() == Screen::Theater);
        auto root = lobby.buildUi();
        CHECK(root != nullptr);
        CHECK(lobby.playSelectedReplay());
        CHECK(!playedPath.empty());
        lobby.selectReplay(1);
        CHECK(lobby.deleteSelectedReplay());
        CHECK(lobby.replays().size() == 1);
        lobby.back();
        CHECK(lobby.screen() == Screen::Showcase);
    }

    // ---- session: death -> spectate -> wipe -> save -> theater ----
    {
        MapSession session;
        session.match.botCount = 8;
        session.match.squadBotCount = 3;
        session.match.zoneEnabled = true;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        session.match.airdropFirstSec = 10000.0f;
        session.match.replayDir = dir;
        session.match.replayMapName = "test_room";
        session.match.replayModeName = "Squad";
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        if (!session.loaded()) return;
        session.Spawn();
        for (int i = 0; i < 120; ++i) {
            session.player.s.health = 100.0f;
            session.player.s.downed = false;
            session.Tick(MapInput{}, kDt);
        }
        CHECK(session.Replay().SampleCount() > 200); // full match
        Bot& killer = session.Bots()[1];
        killer.position = session.player.s.position + ne::Vec3{10, 0, 0};
        session.DamagePlayer(1000.0f, killer.id, "shot", "AR-416");
        CHECK(session.PlayerDowned()); // squad up: downed first
        CHECK(!session.Spectating());
        session.DamagePlayer(1000.0f, killer.id, "shot", "AR-416");
        CHECK(!session.player.s.alive);
        CHECK(session.Spectating()); // teammates up: spectate them
        CHECK(!session.MatchOver());
        CHECK(session.PostMatch().phase == PostMatchPhase::None);
        CHECK(!session.SpectateTargetName().empty());
        CHECK(session.CameraEye().z > 0.0f);
        uint32_t firstTarget = session.Spectate().TargetId();
        // Cycle to the next teammate (edge via held flag).
        MapInput next; next.spectateNext = true;
        session.Tick(next, kDt);
        session.Tick(MapInput{}, kDt);
        CHECK(session.Spectate().TargetId() != firstTarget);
        // Free-cam toggle + fly, then back.
        MapInput freeCam; freeCam.spectateFreeCam = true;
        session.Tick(freeCam, kDt);
        session.Tick(MapInput{}, kDt);
        CHECK(session.Spectate().FreeCam());
        ne::Vec3 eyeBefore = session.CameraEye();
        MapInput fly; fly.moveForward = 1.0f;
        for (int i = 0; i < 60; ++i) session.Tick(fly, kDt);
        CHECK((session.CameraEye() - eyeBefore).Length() > 2.0f);
        session.Tick(freeCam, kDt);
        session.Tick(MapInput{}, kDt);
        CHECK(!session.Spectate().FreeCam());
        // Wipe the squad: spectate ends into post-match + save.
        for (Bot& bot : session.Bots()) {
            if (!bot.isSquadmate) continue;
            session.DamageBot(bot, 1000.0f, killer.id, "AR-416");
            if (bot.alive)
                session.DamageBot(bot, 1000.0f, killer.id, "AR-416");
            CHECK(!bot.alive);
        }
        for (int i = 0; i < 10 && session.Spectating(); ++i)
            session.Tick(MapInput{}, kDt);
        CHECK(!session.Spectating());
        CHECK(session.MatchOver());
        CHECK(session.Placement() > 0);
        CHECK(session.PostMatch().phase == PostMatchPhase::Killcam ||
              session.PostMatch().phase == PostMatchPhase::Recap);
        CHECK(session.PostMatch().results.recap.killerId == killer.id);
        CHECK(!session.SavedReplayPath().empty());
        CHECK(fs::exists(session.SavedReplayPath(), ec));
        ReplayFile saved;
        CHECK(LoadReplayFile(session.SavedReplayPath(), saved, error));
        CHECK(saved.meta.placement == session.Placement());
        CHECK(saved.meta.mapName == "test_room");
        CHECK(saved.roster.size() == 12); // player + 8 + 3
        CHECK(saved.clip.samples.size() > 200);
        CHECK(saved.clip.Duration() > 2.0f);
        bool sawDeath = false;
        for (const auto& e : saved.clip.events)
            if (e.kind == ReplayEventKind::Death && e.target == 0)
                sawDeath = true;
        CHECK(sawDeath);
        // Theater playback of the saved replay in-session.
        session.BeginTheater(saved);
        CHECK(session.TheaterActive());
        CHECK(session.Theater().Camera().valid);
        MapInput pause; pause.theaterPause = true;
        session.Tick(pause, kDt);
        session.Tick(MapInput{}, kDt);
        CHECK(!session.Theater().Playing());
        float t0 = session.Theater().Time();
        MapInput seek; seek.theaterSeekForward = true;
        session.Tick(seek, kDt);
        session.Tick(MapInput{}, kDt);
        // +5 s step, clamped at the short replay's end.
        CHECK(session.Theater().Time() > t0 + 2.0f);
        session.TheaterSeek01(0.5f);
        CHECK_NEAR(session.Theater().Progress01(), 0.5f, 0.02f);
        MapInput cam; cam.theaterCamera = true;
        session.Tick(cam, kDt);
        session.Tick(MapInput{}, kDt);
        CHECK(session.Theater().CameraMode() ==
              TheaterCameraMode::ThirdPerson);
        uint32_t watched = session.Theater().TargetId();
        MapInput cyc; cyc.theaterNextPlayer = true;
        session.Tick(cyc, kDt);
        session.Tick(MapInput{}, kDt);
        CHECK(session.Theater().TargetId() != watched);
        session.EndTheater();
        CHECK(!session.TheaterActive());
    }

    // ---- session: squad wins while spectating -> #1 results ----
    {
        MapSession session;
        session.match.botCount = 4; // one enemy squad
        session.match.squadBotCount = 3;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        session.match.airdropFirstSec = 10000.0f;
        session.match.replayDir = dir;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        if (!session.loaded()) return;
        session.Spawn();
        for (int i = 0; i < 60; ++i) {
            session.player.s.health = 100.0f;
            session.player.s.downed = false;
            session.Tick(MapInput{}, kDt);
        }
        uint32_t killerId = session.Bots()[0].id;
        session.DamagePlayer(1000.0f, killerId, "shot", "AR-416");
        session.DamagePlayer(1000.0f, killerId, "shot", "AR-416");
        CHECK(session.Spectating());
        for (Bot& bot : session.Bots()) {
            if (bot.isSquadmate) continue;
            session.DamageBot(bot, 1000.0f, 0, "AR-416");
            if (bot.alive)
                session.DamageBot(bot, 1000.0f, 0, "AR-416");
        }
        for (int i = 0; i < 30 && session.Spectating(); ++i)
            session.Tick(MapInput{}, kDt);
        CHECK(!session.Spectating());
        CHECK(session.Placement() == 1);
        CHECK(session.PostMatch().results.won);
        CHECK(!session.SavedReplayPath().empty());
    }

    fs::remove_all(tmpDir, ec);
}

static void TestGameModes() {
    using namespace ne::game;
    constexpr float kDt = 1.0f / 60.0f;
    auto roster = [](int team0, int team1) {
        std::vector<ModePlayer> rows;
        uint32_t id = 0;
        for (int i = 0; i < team0; ++i, ++id)
            rows.push_back({id, "A" + std::to_string(id), 0});
        for (int i = 0; i < team1; ++i, ++id)
            rows.push_back({id, "B" + std::to_string(id), 1});
        return rows;
    };

    // ---- pure: Team Deathmatch score / respawn / win ----
    {
        ModeConfig cfg = DefaultModeConfig(ModeKind::TeamDeathmatch);
        cfg.scoreLimit = 3;
        cfg.respawnDelaySec = 2.0f;
        cfg.timeLimitSec = 600.0f;
        ModeMatch m;
        m.Init(ModeKind::TeamDeathmatch, cfg, roster(2, 2));
        m.Start();
        CHECK(m.Active() && !m.Ended());
        CHECK(!m.CanDamage(0, 1));       // friendly fire off
        CHECK(m.CanDamage(0, 2));        // enemy
        m.OnKill(0, 2, false);
        CHECK(m.TeamScoreInt(0) == 1);
        CHECK(m.Player(2)->deaths == 1);
        CHECK(!m.Player(2)->alive);
        // Respawn timer fires, spawn protection gates damage.
        auto events = m.Tick(2.1f);
        bool respawnReady = false;
        for (auto& e : events)
            if (e.type == ModeEvent::Type::RespawnReady &&
                e.actor == 2)
                respawnReady = true;
        CHECK(respawnReady);
        m.MarkRespawned(2);
        CHECK(m.Player(2)->alive);
        CHECK(!m.CanDamage(0, 2)); // protected
        m.Tick(cfg.spawnProtectionSec + 0.1f);
        CHECK(m.CanDamage(0, 2));
        // Suicide costs a point.
        m.OnKill(2, 2, false);
        CHECK(m.TeamScoreInt(1) == 0);
        m.MarkRespawned(2);
        m.OnKill(0, 2, false);
        m.OnKill(1, 3, false);
        CHECK(m.Ended());
        CHECK(m.winnerTeam == 0);
        CHECK(m.LocalWon(0));
        CHECK(m.LocalPlacement(0) == 1);
        CHECK(m.LocalPlacement(2) == 2);
        CHECK(m.Headline(0).find("VICTORY") == 0);
        CHECK(m.ScoreboardLines(0).size() >= 6);
        CHECK(!m.HudLines(0).empty());
    }
    // TDM time-limit draw.
    {
        ModeConfig cfg = DefaultModeConfig(ModeKind::TeamDeathmatch);
        cfg.timeLimitSec = 10.0f;
        ModeMatch m;
        m.Init(ModeKind::TeamDeathmatch, cfg, roster(1, 1));
        m.Start();
        m.Tick(11.0f);
        CHECK(m.Ended() && m.winnerTeam == -1);
        CHECK(m.Headline(0).find("DRAW") == 0);
    }

    // ---- pure: Domination capture / contested / score tick ----
    {
        ModeConfig cfg = DefaultModeConfig(ModeKind::Domination);
        cfg.scoreLimit = 10;
        cfg.captureTimeSec = 4.0f;
        cfg.scorePerPointSec = 1.0f;
        cfg.timeLimitSec = 600.0f;
        ModeMatch m;
        m.Init(ModeKind::Domination, cfg, roster(2, 2),
               {ne::Vec3{-20, 0, 0}, ne::Vec3{0, 0, 0}, ne::Vec3{20, 0, 0}});
        m.Start();
        CHECK(m.points.size() == 3);
        CHECK(m.points[1].label == 'B');
        // Player alone on B captures in captureTimeSec.
        m.SetPosition(0, {0, 0, 0}, true);
        m.SetPosition(1, {-40, 0, 0}, true);
        m.SetPosition(2, {40, 0, 0}, true);
        m.SetPosition(3, {40, 5, 0}, true);
        for (int i = 0; i < 60 * 3; ++i) m.Tick(kDt);
        CHECK(m.points[1].owner == -1); // not yet (4 s solo)
        CHECK(m.points[1].progress > 0.5f);
        for (int i = 0; i < 60 * 2; ++i) m.Tick(kDt);
        CHECK(m.points[1].owner == 0);
        CHECK(m.Player(0)->captures == 1);
        CHECK(m.Player(0)->score >= cfg.captureScore);
        float scoreAfterCapture = m.teamScore[0];
        m.Tick(2.0f);
        CHECK(m.teamScore[0] > scoreAfterCapture + 1.5f);
        // Enemy steps on: contested, meter frozen.
        float frozen = m.points[1].progress;
        m.SetPosition(2, {0, 0, 0}, true);
        m.Tick(1.0f);
        CHECK(m.points[1].contested);
        CHECK_NEAR(m.points[1].progress, frozen, 0.001f);
        // Player leaves: enemy neutralizes then captures B.
        m.SetPosition(0, {-40, 0, 0}, true);
        bool sawNeutral = false, sawCapture = false;
        for (int i = 0; i < 60 * 12 && !m.Ended(); ++i) {
            for (auto& e : m.Tick(kDt)) {
                if (e.type == ModeEvent::Type::Neutralized)
                    sawNeutral = true;
                if (e.type == ModeEvent::Type::Captured &&
                    e.team == 1)
                    sawCapture = true;
            }
        }
        CHECK(sawNeutral);
        CHECK(sawCapture);
        CHECK(m.points[1].owner == 1);
        // Held point ticks to the score limit.
        for (int i = 0; i < 60 * 30 && !m.Ended(); ++i) m.Tick(kDt);
        CHECK(m.Ended());
        CHECK(m.winnerTeam == 1);
        CHECK(m.HudLines(0)[1].find("B:ENEMY") !=
              std::string::npos);
    }

    // ---- pure: Gun Game ladder / demotion / knife win ----
    {
        ModeConfig cfg = DefaultModeConfig(ModeKind::GunGame);
        cfg.respawnDelaySec = 1.0f;
        std::vector<ModePlayer> rows;
        for (uint32_t i = 0; i < 3; ++i)
            rows.push_back({i, "P" + std::to_string(i), int(i)});
        ModeMatch m;
        m.Init(ModeKind::GunGame, cfg, rows);
        m.Start();
        CHECK(m.StageOf(0).catalogId == 4); // pistol first
        CHECK(m.CanDamage(0, 1) && m.CanDamage(1, 2)); // FFA
        m.OnKill(0, 1, false);
        CHECK(m.Player(0)->stage == 1);
        CHECK(m.StageOf(0).catalogId == 1); // SMG
        m.MarkRespawned(1);
        // Knife kill demotes the victim, advances the killer.
        m.OnKill(2, 0, true);
        CHECK(m.Player(0)->stage == 0);
        CHECK(m.Player(2)->stage == 1);
        m.MarkRespawned(0);
        // Suicide does not advance.
        m.OnKill(0, 0, false);
        CHECK(m.Player(0)->stage == 0);
        m.MarkRespawned(0);
        // Climb to the knife rung, then the winning kill.
        const int last = int(cfg.gunLadder.size()) - 1;
        for (int i = 0; i < last && !m.Ended(); ++i) {
            m.OnKill(0, 1, false);
            m.MarkRespawned(1);
        }
        CHECK(m.Player(0)->stage == last);
        CHECK(m.MeleeOnly(0));
        CHECK(m.GunGameLeader()->id == 0);
        m.OnKill(0, 1, true);
        CHECK(m.Ended());
        CHECK(m.winnerId == 0);
        CHECK(m.LocalWon(0));
        CHECK(m.LocalPlacement(0) == 1);
        CHECK(m.Headline(0).find("VICTORY") == 0);
    }

    // ---- pure: Infection countdown / spread / survivor win ----
    {
        ModeConfig cfg = DefaultModeConfig(ModeKind::Infection);
        cfg.infectionDelaySec = 5.0f;
        cfg.timeLimitSec = 60.0f;
        cfg.seed = 12345;
        std::vector<ModePlayer> rows;
        for (uint32_t i = 0; i < 6; ++i)
            rows.push_back({i, "P" + std::to_string(i), 0});
        ModeMatch m;
        m.Init(ModeKind::Infection, cfg, rows);
        m.Start();
        CHECK(m.phase == ModePhase::Countdown);
        CHECK(m.InfectedCount() == 0);
        m.Tick(5.1f);
        CHECK(m.phase == ModePhase::Playing);
        CHECK(m.InfectedCount() == 1);
        uint32_t first = 0xFFFFFFFFu;
        for (auto& p : m.players)
            if (p.infected) first = p.id;
        CHECK(first != 0xFFFFFFFFu);
        CHECK(m.MeleeOnly(first));
        // Same-side damage blocked, cross-side allowed.
        uint32_t survivor = first == 0 ? 1 : 0;
        CHECK(m.CanDamage(first, survivor));
        CHECK(!m.CanDamage(survivor, survivor == 1 ? 2 : 1) ||
              m.IsInfected(survivor == 1 ? 2 : 1));
        // Conversion spreads; converted stay in the match.
        m.ConvertToInfected(survivor, first);
        CHECK(m.InfectedCount() == 2);
        CHECK(m.Player(survivor)->alive);
        CHECK(m.Player(first)->infections == 1);
        // Survivor kills an infected: respawns as infected.
        uint32_t other = 0;
        for (auto& p : m.players)
            if (!p.infected) other = p.id;
        m.OnKill(other, first, false);
        CHECK(!m.Player(first)->alive);
        CHECK(m.Player(first)->infected);
        auto events = m.Tick(cfg.respawnDelaySec + 0.1f);
        bool ready = false;
        for (auto& e : events)
            if (e.type == ModeEvent::Type::RespawnReady &&
                e.actor == first)
                ready = true;
        CHECK(ready);
        m.MarkRespawned(first);
        // Infect everyone left: infected win immediately.
        for (auto& p : m.players)
            if (!p.infected) m.ConvertToInfected(p.id, first);
        CHECK(m.Ended());
        CHECK(m.winnerTeam == 1);
    }
    {
        // Survivors hold to the clock: survivor win.
        ModeConfig cfg = DefaultModeConfig(ModeKind::Infection);
        cfg.infectionDelaySec = 1.0f;
        cfg.timeLimitSec = 20.0f;
        std::vector<ModePlayer> rows;
        for (uint32_t i = 0; i < 4; ++i)
            rows.push_back({i, "P" + std::to_string(i), 0});
        ModeMatch m;
        m.Init(ModeKind::Infection, cfg, rows);
        m.Start();
        m.Tick(21.0f);
        CHECK(m.Ended());
        CHECK(m.winnerTeam == 0);
        CHECK(m.SurvivorCount() == 3);
    }

    // ---- lobby: PLAY select offers + configures arcade modes ----
    {
        using namespace engine::lobby;
        ItemCatalog catalog;
        Lobby lobby(catalog);
        lobby.show(Screen::PlaySelect);
        auto ui = lobby.buildUi();
        CHECK(ui->find("mode_TDM") != nullptr);
        CHECK(ui->find("mode_Domination") != nullptr);
        CHECK(ui->find("mode_Gun Game") != nullptr);
        CHECK(ui->find("mode_Infection") != nullptr);
        lobby.setMode(PlayMode::TeamDeathmatch);
        CHECK(lobby.selection().arcade.scoreLimit == 50);
        CHECK(!lobby.selection().ranked);
        lobby.stepArcadeScoreLimit(1);
        CHECK(lobby.selection().arcade.scoreLimit == 60);
        lobby.stepArcadePlayers(-1);
        CHECK(lobby.selection().arcade.teamSize == 5);
        lobby.stepArcadeTimeLimit(1);
        CHECK(lobby.selection().arcade.timeLimitSec == 660.0f);
        ui = lobby.buildUi();
        CHECK(ui->find("arcade_score_value") != nullptr);
        CHECK(ui->find("arcade_rules") != nullptr);
        lobby.setMode(PlayMode::Domination);
        CHECK(lobby.selection().arcade.scoreLimit == 200);
        lobby.setMode(PlayMode::GunGame);
        ui = lobby.buildUi();
        CHECK(ui->find("arcade_score_value") == nullptr);
        CHECK(lobby.pressPlay());
        CHECK(lobby.matchmaking().state == QueueState::Searching);
        lobby.cancelMatchmaking();
        lobby.setMode(PlayMode::Infection);
        CHECK(lobby.selection().arcade.infectionPlayers == 12);
    }

    // ---- session: TDM roster, friendly fire, win + results ----
    {
        using namespace ne::app;
        MapSession session;
        session.match.mode = ModeKind::TeamDeathmatch;
        session.match.modeConfig =
            DefaultModeConfig(ModeKind::TeamDeathmatch);
        session.match.modeConfig.teamSize = 2;
        session.match.modeConfig.scoreLimit = 2;
        session.match.modeConfig.respawnDelaySec = 0.5f;
        session.match.zoneEnabled = false;
        session.match.vehicleCount = 0;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        if (!session.loaded()) return;
        session.Spawn();
        CHECK(session.ModeActive());
        CHECK(session.Bots().size() == 3); // 2 enemy + 1 teammate
        CHECK(session.Loot().empty());
        int enemies = 0, teammates = 0;
        for (auto& bot : session.Bots())
            (bot.team == 1 ? enemies : teammates)++;
        CHECK(enemies == 2 && teammates == 1);
        CHECK(!session.ModeHudLines().empty());
        CHECK(session.ModeHudLines()[0].find("TDM") == 0);
        // Friendly fire blocked.
        for (auto& bot : session.Bots())
            if (bot.team == 0) {
                session.DamageBot(bot, 1000.0f, 0, "AR-416");
                CHECK(bot.alive);
            }
        // Two enemy kills reach the score limit.
        for (auto& bot : session.Bots())
            if (bot.team == 1)
                session.DamageBot(bot, 1000.0f, 0, "AR-416");
        CHECK(session.Mode().Ended());
        CHECK(session.MatchOver());
        CHECK(session.Placement() == 1);
        CHECK(session.Results().valid);
        CHECK(session.Results().won);
        CHECK(session.Results().modeName == "Team Deathmatch");
        CHECK(session.Results().Headline().find("VICTORY") == 0);
        CHECK(session.Results().squad.size() == 4);
        CHECK(session.FinalizeResults(false).valid);
    }
    // Session: TDM death respawns instead of spectate/results.
    {
        using namespace ne::app;
        MapSession session;
        session.match.mode = ModeKind::TeamDeathmatch;
        session.match.modeConfig =
            DefaultModeConfig(ModeKind::TeamDeathmatch);
        session.match.modeConfig.teamSize = 2;
        session.match.modeConfig.scoreLimit = 50;
        session.match.modeConfig.respawnDelaySec = 0.5f;
        session.match.zoneEnabled = false;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        if (!session.loaded()) return;
        session.Spawn();
        uint32_t enemyId = 0;
        for (auto& bot : session.Bots())
            if (bot.team == 1) enemyId = bot.id;
        session.DamagePlayer(1000.0f, enemyId, "shot", "AR-416");
        CHECK(!session.player.s.alive);
        CHECK(!session.Spectating());
        CHECK(!session.MatchOver());
        CHECK(session.Mode().TeamScoreInt(1) == 1);
        for (int i = 0; i < 90; ++i) session.Tick(MapInput{}, kDt);
        CHECK(session.player.s.alive); // respawned
        CHECK(session.player.s.health > 0.0f);
    }

    // ---- session: Domination capture wins ----
    {
        using namespace ne::app;
        MapSession session;
        session.match.mode = ModeKind::Domination;
        session.match.modeConfig =
            DefaultModeConfig(ModeKind::Domination);
        session.match.modeConfig.teamSize = 2;
        session.match.modeConfig.scoreLimit = 20;
        session.match.modeConfig.captureTimeSec = 1.0f;
        session.match.modeConfig.scorePerPointSec = 50.0f;
        session.match.modeConfig.respawnDelaySec = 30.0f;
        session.match.zoneEnabled = false;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        if (!session.loaded()) return;
        session.Spawn();
        CHECK(session.Mode().points.size() == 3);
        CHECK(session.ModeHudLines()[0].find("DOMINATION") == 0);
        // Clear the enemy team, then stand on B.
        for (auto& bot : session.Bots())
            if (bot.team == 1)
                session.DamageBot(bot, 1000.0f, 0, "AR-416");
        session.player.s.position =
            session.Mode().points[1].position;
        for (int i = 0; i < 60 * 4 && !session.MatchOver(); ++i) {
            session.player.s.health = 100.0f;
            session.Tick(MapInput{}, kDt);
            session.player.s.position =
                session.Mode().points[1].position;
        }
        CHECK(session.Mode().points[1].owner == 0);
        CHECK(session.MatchOver());
        CHECK(session.Results().Headline().find("VICTORY") == 0);
        CHECK(session.Results().modeName == "Domination");
    }

    // ---- session: Gun Game ladder + knife finish ----
    {
        using namespace ne::app;
        MapSession session;
        session.match.mode = ModeKind::GunGame;
        session.match.modeConfig =
            DefaultModeConfig(ModeKind::GunGame);
        session.match.modeConfig.freeForAllPlayers = 3;
        session.match.modeConfig.respawnDelaySec = 0.2f;
        session.match.modeConfig.spawnProtectionSec = 0.0f;
        session.match.zoneEnabled = false;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        if (!session.loaded()) return;
        session.Spawn();
        CHECK(session.Bots().size() == 2);
        CHECK(session.CurrentWeaponId() == 4); // pistol rung
        session.SwitchWeapon(1);               // locked in Gun Game
        CHECK(session.WeaponIndex() == 0);
        auto killBotAndRespawn = [&](Bot& bot) {
            session.player.s.health = 100.0f;
            session.DamageBot(bot, 1000.0f, 0, "AR-416");
            for (int i = 0; i < 30; ++i) {
                session.player.s.health = 100.0f;
                session.Tick(MapInput{}, kDt);
            }
        };
        killBotAndRespawn(session.Bots()[0]);
        CHECK(session.Mode().Player(0)->stage == 1);
        CHECK(session.CurrentWeaponId() == 1); // SMG rung
        // Climb to the knife.
        const int last =
            int(session.Mode().cfg.gunLadder.size()) - 1;
        for (int i = 0; i < 24 &&
                        session.Mode().Player(0)->stage < last;
             ++i)
            killBotAndRespawn(session.Bots()[0]);
        CHECK(session.Mode().Player(0)->stage == last);
        CHECK(session.PlayerMeleeOnly());
        CHECK(!session.WeaponVisible());
        // Knife the bot in front of the player to win.
        Bot& victim = session.Bots()[0];
        if (!victim.alive)
            for (int i = 0; i < 30 && !victim.alive; ++i)
                session.Tick(MapInput{}, kDt);
        session.player.s.yawDeg = 0.0f; // facing +X
        victim.position =
            session.player.s.position + ne::Vec3{1.5f, 0, 0};
        MapInput swing;
        swing.fire = true;
        swing.firePressed = true;
        session.Tick(swing, kDt);
        CHECK(!victim.alive);
        CHECK(session.MatchOver());
        CHECK(session.Results().won);
        CHECK(session.Results().modeName == "Gun Game");
    }

    // ---- session: Infection countdown + conversion ----
    {
        using namespace ne::app;
        MapSession session;
        session.match.mode = ModeKind::Infection;
        session.match.modeConfig =
            DefaultModeConfig(ModeKind::Infection);
        session.match.modeConfig.infectionPlayers = 4;
        session.match.modeConfig.infectionDelaySec = 0.5f;
        session.match.modeConfig.timeLimitSec = 120.0f;
        session.match.zoneEnabled = false;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        if (!session.loaded()) return;
        session.Spawn();
        CHECK(session.Bots().size() == 3);
        CHECK(session.Mode().InfectedCount() == 0);
        for (int i = 0; i < 35; ++i) {
            session.player.s.health = 100000.0f;
            session.Tick(MapInput{}, kDt);
        }
        CHECK(session.Mode().InfectedCount() >= 1);
        if (!session.Mode().IsInfected(0)) {
            // Lethal infected hit converts instead of killing.
            uint32_t infectedId = 0;
            for (auto& bot : session.Bots())
                if (bot.infected) infectedId = bot.id;
            CHECK(infectedId != 0);
            session.player.s.health = 100.0f;
            session.DamagePlayer(1000.0f, infectedId, "infected",
                                 "INFECTED");
            CHECK(session.Mode().IsInfected(0));
            CHECK(session.player.s.alive);
            CHECK(session.PlayerMeleeOnly());
            CHECK(session.player.s.health ==
                  session.Mode().cfg.infectedHealth);
        } else {
            // Player is first infected: convert a survivor bot.
            for (auto& bot : session.Bots()) {
                if (bot.infected) continue;
                session.DamageBot(bot, 1000.0f, 0, "INFECTED");
                CHECK(bot.infected);
                CHECK(bot.alive);
                break;
            }
        }
        CHECK(session.ModeHudLines()[0].find("INFECTION") == 0);
        CHECK(!session.MatchOver());
    }
}


static void TestMapPresetsSeedEditor() {
    using namespace ne;
    using namespace ne::game;

    // ---- catalog: snow + desert are real presets
    CHECK(MapPresets().size() == 5);
    const MapPreset* snow = FindMapPreset("vikendi");
    const MapPreset* desert = FindMapPreset("miramar");
    CHECK(snow && snow->biome == BiomeKind::Snow && !snow->authored);
    CHECK(desert && desert->biome == BiomeKind::Desert);
    CHECK(FindMapPreset("snow") == snow);
    CHECK(FindMapPreset("desert") == desert);
    CHECK(FindMapPreset("nope") == nullptr);
    CHECK(ParseBiome("arctic") == BiomeKind::Snow);
    CHECK(ParseBiome("sand") == BiomeKind::Desert);
    // Palettes really differ (snow ground near-white, desert sand).
    CHECK(SnowPalette().ground.r > 0.8f);
    CHECK(DesertPalette().ground.r > DesertPalette().ground.b + 0.2f);
    CHECK(SnowPalette().snowLineFraction < 0.2f);
    CHECK(DesertPalette().snowLineFraction > 1.0f);
    // Prop profiles: no cacti in snow, no pines in desert.
    CHECK(PropProfileForBiome(BiomeKind::Snow).maxCacti == 0);
    CHECK(PropProfileForBiome(BiomeKind::Snow).maxPines >
          PropProfileForBiome(BiomeKind::Temperate).maxPines);
    CHECK(PropProfileForBiome(BiomeKind::Desert).maxCacti > 0);
    CHECK(PropProfileForBiome(BiomeKind::Desert).maxPines == 0);

    // ---- seed parsing: number / hex / word / default
    uint32_t seed = 99;
    CHECK(ParseTerrainSeed("", seed) && seed == 0);
    CHECK(ParseTerrainSeed("default", seed) && seed == 0);
    CHECK(ParseTerrainSeed("4242", seed) && seed == 4242);
    CHECK(ParseTerrainSeed("0x1234", seed) && seed == 0x1234);
    CHECK(ParseTerrainSeed("-1", seed) && seed == 0xFFFFFFFFu);
    uint32_t word1 = 0, word2 = 0;
    CHECK(ParseTerrainSeed("snowy day", word1) && word1 != 0);
    CHECK(ParseTerrainSeed("Snowy Day", word2) && word2 == word1);
    CHECK(!ParseTerrainSeed(std::string(60, 'x'), seed));
    CHECK(NextRandomSeed(1337) == NextRandomSeed(1337));
    CHECK(NextRandomSeed(1337) != 1337);
    CHECK(FormatTerrainSeed(0).empty());
    CHECK(FormatTerrainSeed(42) == "42");

    // ---- measured previews (low-res real heightfield)
    MapPreviewStats snowPrev = ComputeMapPreviewStats(*snow);
    CHECK(snowPrev.seed == snow->seed);
    CHECK(snowPrev.landFraction > 0.2f &&
          snowPrev.landFraction < 0.85f);
    CHECK(snowPrev.peakMeters > 20.0f);
    CHECK(snowPrev.estimatedTowns >= 2);
    CHECK(snowPrev.estimatedProps > 500);
    CHECK(snowPrev.SummaryLine().find("seed") != std::string::npos);
    CHECK(snowPrev.DetailLine(*snow).find("Snow") !=
          std::string::npos);
    MapPreviewStats desertPrev = ComputeMapPreviewStats(*desert);
    CHECK(desertPrev.landFraction > 0.2f);
    CHECK(desertPrev.DetailLine(*desert).find("Desert") !=
          std::string::npos);
    MapPreviewStats customPrev =
        ComputeMapPreviewStats(*snow, 777001);
    CHECK(customPrev.seed == 777001);
    CHECK(customPrev.landFraction != snowPrev.landFraction ||
          customPrev.peakMeters != snowPrev.peakMeters);
    const MapPreset* training = FindMapPreset("training");
    CHECK(ComputeMapPreviewStats(*training).authored);

    // ---- terrain presets from kinds / map ids + custom seed
    CHECK(TerrainPresetFor(MapTerrainKind::SnowIsland).biome ==
          BiomeKind::Snow);
    CHECK(TerrainPresetFor(MapTerrainKind::DesertIsland).biome ==
          BiomeKind::Desert);
    CHECK(TerrainPresetFor(MapTerrainKind::DesertIsland)
              .duneAmplitude > 0.0f);
    CHECK(NextMapTerrain(MapTerrainKind::FlatRange) ==
          MapTerrainKind::SnowIsland);
    CHECK(NextMapTerrain(MapTerrainKind::SnowIsland) ==
          MapTerrainKind::DesertIsland);
    CHECK(NextMapTerrain(MapTerrainKind::DesertIsland) ==
          MapTerrainKind::AuthoredMap);
    CHECK(MapTerrainKindForMapId("vikendi") ==
          MapTerrainKind::SnowIsland);
    CHECK(MapTerrainKindForMapId("miramar") ==
          MapTerrainKind::DesertIsland);
    TerrainPreset seeded =
        TerrainPresetForMapId("vikendi", 123456);
    CHECK(seeded.enabled && seeded.seed == 123456);
    CHECK(seeded.Key() != TerrainPresetForMapId("vikendi").Key());
    CHECK(seeded.Key() != TerrainPresetForMapId("miramar").Key());
    CustomMatchOptions custom;
    custom.mapTerrain = MapTerrainKind::SnowIsland;
    custom.terrainSeed = 42;
    CHECK(custom.Summary().find("Snow Island") !=
          std::string::npos);
    CHECK(custom.Summary().find("seed 42") != std::string::npos);

    // ---- built snow island: pine-heavy, no cacti, snow surface
    {
        TerrainParams tp = TerrainParamsForPreset(*snow);
        tp.sizeMeters = 400.0f;
        tp.resolution = 129;
        TerrainMap tm = BuildTerrainMap(tp);
        CHECK(tm.valid());
        int pines = 0, trees = 0, cacti = 0, dead = 0;
        for (const PropInstance& prop : tm.props) {
            pines += prop.type == PropType::Pine;
            trees += prop.type == PropType::Tree;
            cacti += prop.type == PropType::Cactus;
            dead += prop.type == PropType::DeadTree;
        }
        CHECK(pines > trees);
        CHECK(cacti == 0);
        CHECK(dead > 0);
        bool snowSurface = false, snowMaterial = false;
        for (const TerrainMesh& mesh : tm.surfaces)
            if (mesh.materialName == "terrain/snow") {
                snowMaterial = true;
                CHECK(mesh.color.r > 0.85f);
            }
        for (const Vec3& spawn : tm.spawnPoints)
            if (tm.terrain->SurfaceAt(spawn.x, spawn.y) ==
                physics::Surface::Snow)
                snowSurface = true;
        CHECK(snowMaterial);
        CHECK(snowSurface);
        CHECK(tm.spawnPoints.size() >= 8);
        // Same custom seed = same island; different seed differs.
        TerrainParams tp2 = TerrainParamsForPreset(*snow, 777001);
        tp2.sizeMeters = 400.0f; tp2.resolution = 129;
        auto a = Terrain::Create(tp2);
        auto b = Terrain::Create(tp2);
        CHECK(a && b);
        CHECK_NEAR(a->HeightAt(10, 20), b->HeightAt(10, 20), 1e-6f);
        CHECK(std::fabs(a->HeightAt(10, 20) -
                        tm.terrain->HeightAt(10, 20)) > 0.01f ||
              std::fabs(a->HeightAt(-60, 40) -
                        tm.terrain->HeightAt(-60, 40)) > 0.01f);
    }
    // ---- built desert island: cacti/snags, no pines, sand surface
    {
        TerrainParams tp = TerrainParamsForPreset(*desert);
        tp.sizeMeters = 400.0f;
        tp.resolution = 129;
        CHECK(tp.duneAmplitude > 0.0f);
        TerrainMap tm = BuildTerrainMap(tp);
        CHECK(tm.valid());
        int pines = 0, cacti = 0, dead = 0;
        for (const PropInstance& prop : tm.props) {
            pines += prop.type == PropType::Pine;
            cacti += prop.type == PropType::Cactus;
            dead += prop.type == PropType::DeadTree;
        }
        CHECK(cacti > 10);
        CHECK(dead > 0);
        CHECK(pines == 0);
        bool cactusMesh = false, sandSurface = false;
        for (const TerrainMesh& mesh : tm.surfaces)
            if (mesh.materialName == "props/cactus" &&
                !mesh.indices.empty())
                cactusMesh = true;
        for (const Vec3& spawn : tm.spawnPoints)
            if (tm.terrain->SurfaceAt(spawn.x, spawn.y) ==
                physics::Surface::Sand)
                sandSurface = true;
        CHECK(cactusMesh);
        CHECK(sandSurface);
        CHECK(tm.spawnPoints.size() >= 8);
        CHECK(!tm.lootPoints.empty());
    }

    // ---- lobby PLAY: cards, preview, seed box
    {
        using namespace engine::lobby;
        ItemCatalog catalog;
        Lobby lobby(catalog);
        CHECK(lobby.maps().size() == 5);
        bool allAvailable = true;
        for (const MapInfo& map : lobby.maps())
            allAvailable = allAvailable && map.available;
        CHECK(allAvailable); // Vikendi no longer greyed out
        CHECK(lobby.setMap("vikendi"));
        CHECK(lobby.selection().custom.mapTerrain ==
              MapTerrainKind::SnowIsland);
        CHECK(lobby.effectiveTerrainSeed() == snow->seed);
        MapPreviewStats preview = lobby.selectedMapPreview();
        CHECK(preview.landFraction > 0.2f);
        CHECK(lobby.setTerrainSeedText("snowy"));
        CHECK(lobby.selection().terrainSeed == HashSeedText("snowy"));
        CHECK(lobby.selection().custom.terrainSeed ==
              lobby.selection().terrainSeed);
        CHECK(lobby.selectedMapPreview().seed ==
              lobby.selection().terrainSeed);
        const uint32_t beforeStep = lobby.effectiveTerrainSeed();
        lobby.stepTerrainSeed(1);
        CHECK(lobby.effectiveTerrainSeed() == beforeStep + 1);
        lobby.randomizeTerrainSeed();
        CHECK(lobby.effectiveTerrainSeed() != beforeStep + 1);
        lobby.clearTerrainSeed();
        CHECK(lobby.selection().terrainSeed == 0);
        CHECK(lobby.effectiveTerrainSeed() == snow->seed);
        // Keyboard entry: type, backspace, commit; then cancel.
        lobby.beginSeedEdit();
        for (char c : std::string("desertx")) lobby.seedEditInput(c);
        lobby.seedEditBackspace();
        CHECK(lobby.seedEditText() == "desert");
        CHECK(lobby.commitSeedEdit());
        CHECK(lobby.selection().seedText == "desert");
        lobby.beginSeedEdit();
        lobby.seedEditInput('9');
        lobby.cancelSeedEdit();
        CHECK(lobby.selection().seedText == "desert");
        lobby.clearTerrainSeed();
        // PLAY UI: cards + preview + seed controls exist, clicks work.
        lobby.show(Screen::PlaySelect);
        auto ui = lobby.buildUi();
        CHECK(ui->find("map_vikendi") != nullptr);
        CHECK(ui->find("map_miramar") != nullptr);
        CHECK(ui->find("map_vikendi_biome") != nullptr);
        CHECK(ui->find("map_preview_stats") != nullptr);
        CHECK(ui->find("map_preview_detail") != nullptr);
        CHECK(ui->find("seed_value") != nullptr);
        CHECK(ui->find("seed_random") != nullptr);
        auto miramarBtn = ui->find("map_miramar");
        if (miramarBtn && miramarBtn->onClick)
            miramarBtn->onClick(*miramarBtn);
        CHECK(lobby.selection().mapId == "miramar");
        CHECK(lobby.selection().custom.mapTerrain ==
              MapTerrainKind::DesertIsland);
        auto shuffleBtn = lobby.buildUi()->find("seed_random");
        if (shuffleBtn && shuffleBtn->onClick)
            shuffleBtn->onClick(*shuffleBtn);
        CHECK(lobby.selection().terrainSeed != 0);
        // Custom terrain cycle syncs the card back.
        lobby.setMode(PlayMode::Custom);
        for (int i = 0; i < 8 &&
                        lobby.selection().custom.mapTerrain !=
                            MapTerrainKind::SnowIsland;
             ++i)
            lobby.cycleCustomMapTerrain();
        CHECK(lobby.selection().mapId == "vikendi");
    }

    // ---- editor improvements (core)
    {
        Editor editor;
        CHECK(EditorVariantCount(EditorObjectKind::Prop) == 9);
        CHECK(EditorVariantCount(EditorObjectKind::Building) == 4);
        CHECK(EditorVariantCount(EditorObjectKind::Loot) == 4);
        CHECK(std::string(EditorVariantName(EditorObjectKind::Prop,
                                            7)) == "cactus");
        // Snap modes.
        editor.Place({10.24f, -4.26f, 0.0f});
        CHECK_NEAR(editor.layout.objects[0].position.x, 10.0f, 0.01f);
        editor.CycleSnapStep(); // 1 m
        CHECK_NEAR(editor.SnapPoint({10.6f, 0, 0}).x, 11.0f, 0.01f);
        editor.CycleSnapStep(); // 2 m
        editor.CycleSnapStep(); // 5 m
        editor.CycleSnapStep(); // off
        CHECK_NEAR(editor.SnapPoint({10.24f, 0, 0}).x, 10.24f, 0.01f);
        editor.CycleSnapStep(); // back to 0.5
        CHECK(editor.SnapLabel().find("SNAP") == 0);
        // Angle snap quantises rotation.
        editor.ghostYawDeg = 0.0f;
        editor.RotateGhost(15.0f);
        CHECK_NEAR(editor.ghostYawDeg, 15.0f, 0.01f);
        editor.CycleAngleSnap(); // 45: 15+45 quantises to 45
        editor.RotateGhost(45.0f);
        CHECK_NEAR(editor.ghostYawDeg, 45.0f, 0.01f);
        editor.angleSnapDeg = 15.0f;
        editor.ghostYawDeg = 0.0f;
        // Undo/redo place + delete.
        CHECK(editor.CanUndo());
        const size_t placed = editor.layout.objects.size();
        editor.Place({20, 0, 0});
        CHECK(editor.layout.objects.size() == placed + 1);
        CHECK(editor.Undo());
        CHECK(editor.layout.objects.size() == placed);
        CHECK(editor.Redo());
        CHECK(editor.layout.objects.size() == placed + 1);
        CHECK(editor.DeleteNearest({20, 0, 0}) != 0);
        CHECK(editor.Undo());
        CHECK(editor.layout.objects.size() == placed + 1);
        // Pick + duplicate + transform selected.
        editor.selectedKind = EditorObjectKind::Prop;
        editor.selectedVariant = 7; // cactus
        editor.Place({30, 10, 1.0f});
        const uint32_t cactusId = editor.selectedId;
        editor.selectedVariant = 0;
        CHECK(editor.PickNearest({30.2f, 10.1f, 1.0f}) == cactusId);
        CHECK(editor.selectedVariant == 7);
        const EditorObject* copy =
            editor.DuplicateAt({36, 10, 1.0f}, {30, 10, 1.0f});
        CHECK(copy && copy->variant == 7 && copy->id != cactusId);
        CHECK(editor.MoveSelectedTo({38.24f, 12.0f, 2.0f}));
        CHECK_NEAR(editor.Selected()->position.x, 38.0f, 0.01f);
        CHECK(editor.RotateSelected(15.0f));
        CHECK(editor.ScaleSelected(2.0f));
        CHECK_NEAR(editor.Selected()->scale, 2.0f, 0.01f);
        // Brush: stamps only when spaced apart.
        editor.selectedKind = EditorObjectKind::Prop;
        editor.selectedVariant = 2; // sandbags
        editor.ghostScale = 1.0f;
        editor.EndBrush();
        const size_t beforeBrush = editor.layout.objects.size();
        CHECK(editor.TryBrushPlace({0, 30, 0}));
        CHECK(!editor.TryBrushPlace({1, 30, 0})); // too close
        CHECK(editor.TryBrushPlace({6, 30, 0}));
        CHECK(editor.layout.objects.size() == beforeBrush + 2);
        editor.EndBrush();
        // Clear is undoable; summary counts kinds.
        CHECK(editor.layout.SummaryLine().find("OBJECTS") !=
              std::string::npos);
        const int cleared = editor.ClearAll();
        CHECK(cleared > 0 && editor.layout.objects.empty());
        CHECK(editor.Undo());
        CHECK(int(editor.layout.objects.size()) == cleared);
        // Layout v2: biome/seed + new variants round-trip.
        editor.layout.biome = "snow";
        editor.layout.terrainSeed = 1917;
        editor.layout.mapName = "terrain_snow_1917";
        const std::string text = SerializeEditorLayout(editor.layout);
        CHECK(text.find("biome snow") != std::string::npos);
        CHECK(text.find("seed 1917") != std::string::npos);
        CHECK(text.find("cactus") != std::string::npos);
        EditorLayout parsed;
        int skipped = -1;
        CHECK(ParseEditorLayout(text, parsed, skipped));
        CHECK(skipped == 0);
        CHECK(parsed.biome == "snow" && parsed.terrainSeed == 1917);
        CHECK(parsed.objects.size() == editor.layout.objects.size());
    }

    // ---- editor session: undo/duplicate/brush/clear entities
    {
        using namespace ne::app;
        constexpr float kDt = 1.0f / 60.0f;
        const char* layoutPath = "/tmp/ne_test_editor_v2.txt";
        std::remove(layoutPath);
        MapSession session;
        session.match.botCount = 0;
        session.match.squadBotCount = 0;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        session.match.editorLayoutPath = layoutPath;
        session.match.editorAutoLoad = false;
        session.match.biomeName = "snow";
        session.match.terrainSeed = 1917;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        if (!session.loaded()) return;
        session.Spawn();
        const size_t brushesBefore = session.map.world.BrushCount();
        MapInput idle;
        MapInput toggle;
        toggle.editorToggle = true;
        session.Tick(toggle, kDt);
        CHECK(session.EditorActive());
        MapInput aimDown;
        aimDown.lookDY = 400.0f;
        session.Tick(aimDown, kDt);
        // Place, duplicate at aim, undo the duplicate.
        MapInput place;
        place.editorPlace = true;
        session.Tick(place, kDt);
        session.Tick(idle, kDt);
        CHECK(session.Editor().layout.objects.size() == 1);
        CHECK(session.map.world.BrushCount() == brushesBefore + 1);
        MapInput dup;
        dup.editorDuplicate = true;
        session.Tick(dup, kDt);
        session.Tick(idle, kDt);
        CHECK(session.Editor().layout.objects.size() == 2);
        CHECK(session.map.world.BrushCount() == brushesBefore + 2);
        MapInput undo;
        undo.editorUndo = true;
        session.Tick(undo, kDt);
        session.Tick(idle, kDt);
        CHECK(session.Editor().layout.objects.size() == 1);
        CHECK(session.map.world.BrushCount() == brushesBefore + 1);
        MapInput redo;
        redo.editorRedo = true;
        session.Tick(redo, kDt);
        session.Tick(idle, kDt);
        CHECK(session.Editor().layout.objects.size() == 2);
        // Pick + snap cycles do not crash / change selection.
        MapInput pick;
        pick.editorPick = true;
        session.Tick(pick, kDt);
        session.Tick(idle, kDt);
        CHECK(session.Editor().selectedId != 0);
        MapInput snap;
        snap.editorSnapCycle = true;
        session.Tick(snap, kDt);
        session.Tick(idle, kDt);
        CHECK_NEAR(session.Editor().snapStep, 1.0f, 0.01f);
        // Save stamps biome/seed; clear + undo restores entities.
        CHECK(session.SaveEditorLayout(error));
        EditorLayout saved;
        CHECK(LoadEditorLayoutFile(layoutPath, saved, error));
        CHECK(saved.biome == "snow" && saved.terrainSeed == 1917);
        MapInput clear;
        clear.editorClear = true;
        session.Tick(clear, kDt);
        session.Tick(idle, kDt);
        CHECK(session.Editor().layout.objects.empty());
        CHECK(session.map.world.BrushCount() == brushesBefore);
        session.Tick(undo, kDt);
        session.Tick(idle, kDt);
        CHECK(session.Editor().layout.objects.size() == 2);
        CHECK(session.map.world.BrushCount() == brushesBefore + 2);
    }
}


// Performance pass: spatial grid (brushes/props/bots), distance
// LOD, frustum-cull stats, draw batching, memory report. Prints
// [perf] before/after benchmark lines; hard checks are on
// candidate counts / equivalence (timing is printed, and only
// loosely checked, so a loaded CI box cannot flake it).
static void TestPerformance() {
    using namespace ne;
    auto nowMs = [] {
        return std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };
    uint32_t rng = 0xC0FFEEu;
    auto randf = [&] {
        rng = rng * 1664525u + 1013904223u;
        return float(rng >> 8) / float(1u << 24);
    };

    // ---- spatial grid unit behaviour ------------------------------
    {
        SpatialGrid grid(10.0f);
        grid.Insert(0, {{0, 0, 0}, {5, 5, 3}});
        grid.Insert(1, {{100, 100, 0}, {105, 105, 3}});
        grid.Insert(2, {{2, 2, 0}, {2, 2, 0}});       // degenerate
        grid.Insert(3, {{-500, -500, 0}, {500, 500, 9}}); // huge
        std::vector<int> out;
        grid.QueryPoint({2, 2, 1}, out);
        CHECK(out.size() == 3); // 0 + both overflow, not 1
        grid.QueryRadius({102, 102, 0}, 5.0f, out);
        CHECK(out.size() == 3); // 1 + overflow
        grid.QuerySegment({-50, 2, 1}, {50, 2, 1}, 0.0f, out);
        bool saw0 = false, saw1 = false;
        for (int id : out) { saw0 |= id == 0; saw1 |= id == 1; }
        CHECK(saw0 && !saw1);
        grid.Update(1, {{1, 1, 0}, {4, 4, 3}}); // bot moved
        grid.QueryPoint({2, 2, 1}, out);
        CHECK(out.size() == 4);
        grid.Remove(0);
        grid.QueryPoint({2, 2, 1}, out);
        CHECK(out.size() == 3);
        auto st = grid.Stats();
        CHECK(st.items == 3 && st.overflow == 2 && st.queries >= 5);
        CHECK(st.candidatesReturned > 0);
        // A 1e6 m segment clips to occupied cells, never walks space.
        double t0 = nowMs();
        grid.QuerySegment({0, 0, 0}, {1e6f, 1e6f, 0}, 0.0f, out);
        CHECK(nowMs() - t0 < 50.0);
    }

    // ---- physics broadphase: equivalence + benchmark --------------
    {
        physics::World world;
        int entity = 1;
        for (int y = 0; y < 63; ++y)
            for (int x = 0; x < 63; ++x) {
                auto b = game::MakeBoxBrush(
                    {x * 12.0f, y * 12.0f, 2.0f}, {1.0f, 1.0f, 2.0f},
                    0.0f, physics::Surface::Concrete);
                b.entity = uint32_t(entity++);
                world.AddBrush(b);
            }
        const int brushCount = int(world.BrushCount()); // 3969 props
        for (int i = 0; i < 200; ++i) { // bots as dynamic capsules
            Vec3 p{randf() * 744.0f, randf() * 744.0f, 0.0f};
            physics::DynamicCapsule c;
            c.body = {p + Vec3{0, 0, 0.35f}, p + Vec3{0, 0, 1.43f},
                      0.35f};
            c.entity = uint32_t(1000 + i);
            world.AddDynamicCapsule(c);
        }
        struct TestRay { Vec3 o, d; };
        std::vector<TestRay> rays;
        for (int i = 0; i < 3000; ++i) {
            float a = randf() * 6.2831853f;
            rays.push_back({{randf() * 744.0f, randf() * 744.0f,
                             1.0f + randf() * 3.0f},
                            {std::cos(a), std::sin(a),
                             (randf() - 0.5f) * 0.2f}});
            rays.back().d = rays.back().d.Normalized();
        }
        auto runRays = [&] {
            int hits = 0;
            double distSum = 0;
            for (auto& r : rays) {
                auto h = world.Raycast({r.o, r.d, 400.0f});
                if (h.hit) { ++hits; distSum += h.dist; }
            }
            return std::pair<int, double>{hits, distSum};
        };
        // Equivalence on a sample, exact entity + distance.
        for (int i = 0; i < 300; ++i) {
            world.SetSpatialGridEnabled(false);
            auto brute = world.Raycast({rays[i].o, rays[i].d, 400.0f});
            world.SetSpatialGridEnabled(true);
            auto grid = world.Raycast({rays[i].o, rays[i].d, 400.0f});
            CHECK(brute.hit == grid.hit);
            if (brute.hit) {
                CHECK(brute.entity == grid.entity);
                CHECK_NEAR(brute.dist, grid.dist, 1e-4f);
            }
        }
        // Point / move equivalence.
        for (int i = 0; i < 50; ++i) {
            Vec3 p{randf() * 744.0f, randf() * 744.0f, 1.0f};
            world.SetSpatialGridEnabled(false);
            bool bruteIn = world.PointInBrush(p);
            auto bruteMove = world.MoveCapsule(
                {{p.x, p.y, 0.35f}, {p.x, p.y, 1.43f}, 0.35f},
                {3.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
            world.SetSpatialGridEnabled(true);
            CHECK(world.PointInBrush(p) == bruteIn);
            auto gridMove = world.MoveCapsule(
                {{p.x, p.y, 0.35f}, {p.x, p.y, 1.43f}, 0.35f},
                {3.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
            CHECK_NEAR(gridMove.position.x, bruteMove.position.x, 1e-4f);
            CHECK_NEAR(gridMove.position.y, bruteMove.position.y, 1e-4f);
            CHECK(gridMove.grounded == bruteMove.grounded);
        }
        // Benchmark: same 3000 rays, brute vs grid.
        world.SetSpatialGridEnabled(false);
        double t0 = nowMs();
        auto bruteRes = runRays();
        double bruteMs = nowMs() - t0;
        world.SetSpatialGridEnabled(true);
        runRays(); // warm: builds the grid
        world.ResetSpatialStats();
        t0 = nowMs();
        auto gridRes = runRays();
        double gridMs = nowMs() - t0;
        auto st = world.GetSpatialStats();
        double avgCand = st.brushGrid.queries > 0
            ? double(st.brushGrid.candidatesReturned) /
                  double(st.brushGrid.queries)
            : 0.0;
        std::printf("[perf] raycast %d brushes + 200 bots, 3000 rays: "
                    "brute %.2f ms -> grid %.2f ms (%.1fx), hits %d, "
                    "avg brush candidates %.1f/%d, cells %d overflow %d\n",
                    brushCount, bruteMs, gridMs,
                    gridMs > 0 ? bruteMs / gridMs : 0.0, gridRes.first,
                    avgCand, brushCount, st.brushGrid.cells,
                    st.brushGrid.overflow);
        CHECK(bruteRes.first == gridRes.first);
        CHECK_NEAR(bruteRes.second, gridRes.second, 1e-3f);
        CHECK(avgCand < brushCount / 20.0);
        CHECK(gridMs < bruteMs);
        // Mutation after the grid is built: add + remove by entity.
        auto extra = game::MakeBoxBrush({6.0f, 6.0f, 1.0f},
                                        {0.5f, 0.5f, 1.0f}, 0.0f,
                                        physics::Surface::Wood);
        extra.entity = 777777u;
        world.AddBrush(extra);
        auto h = world.Raycast({{0, 6, 1}, {1, 0, 0}, 50.0f});
        CHECK(h.hit && h.entity == 777777u);
        CHECK(world.RemoveBrushesByEntity(777777u) == 1);
        h = world.Raycast({{0, 6, 1}, {1, 0, 0}, 50.0f});
        CHECK(!h.hit || h.entity != 777777u);
        // Degenerate-bounds brush still collides via overflow.
        auto ghost = game::MakeBoxBrush({20.0f, 6.0f, 1.0f},
                                        {0.5f, 0.5f, 1.0f}, 0.0f,
                                        physics::Surface::Wood);
        ghost.bounds = {{0, 0, 0}, {0, 0, 0}};
        ghost.entity = 888888u;
        world.AddBrush(ghost);
        h = world.Raycast({{10, 6, 1}, {1, 0, 0}, 50.0f});
        CHECK(h.hit && h.entity == 888888u);
        CHECK(world.GetSpatialStats().brushGrid.overflow >= 1);
    }

    // ---- props/bots radius queries vs brute -----------------------
    {
        SpatialGrid props, bots(16.0f);
        std::vector<Vec3> propPos, botPos;
        for (int i = 0; i < 5000; ++i) {
            Vec3 p{(randf() - 0.5f) * 800.0f, (randf() - 0.5f) * 800.0f,
                   0.0f};
            propPos.push_back(p);
            props.Insert(i, {{p.x - 1, p.y - 1, 0}, {p.x + 1, p.y + 1, 5}});
        }
        for (int i = 0; i < 100; ++i) {
            Vec3 p{(randf() - 0.5f) * 800.0f, (randf() - 0.5f) * 800.0f,
                   0.0f};
            botPos.push_back(p);
            bots.Insert(i, {{p.x - 0.35f, p.y - 0.35f, 0},
                            {p.x + 0.35f, p.y + 0.35f, 1.8f}});
        }
        std::vector<int> out;
        double t0 = nowMs();
        int gridHits = 0;
        for (int q = 0; q < 1000; ++q) {
            Vec3 c{(randf() - 0.5f) * 800.0f, (randf() - 0.5f) * 800.0f,
                   0.0f};
            props.QueryRadius(c, 40.0f, out);
            gridHits += int(out.size());
        }
        double gridMs = nowMs() - t0;
        rng = 0x1234567u; // brute gets its own centres; counts only
        t0 = nowMs();
        int bruteHits = 0;
        for (int q = 0; q < 1000; ++q) {
            Vec3 c{(randf() - 0.5f) * 800.0f, (randf() - 0.5f) * 800.0f,
                   0.0f};
            for (Vec3 p : propPos)
                if ((p - c).Length() <= 41.0f) ++bruteHits;
        }
        double bruteMs = nowMs() - t0;
        std::printf("[perf] prop radius-40 queries x1000 over 5000 "
                    "props: brute %.2f ms -> grid %.2f ms, hits %d/%d\n",
                    bruteMs, gridMs, gridHits, bruteHits);
        CHECK(gridHits > 0 && bruteHits > 0);
        CHECK(gridMs < bruteMs);
        // Exact bot neighbourhood vs brute force.
        Vec3 c = botPos[0];
        bots.QueryRadius(c, 60.0f, out);
        int expect = 0;
        for (Vec3 p : botPos)
            if (std::hypot(p.x - c.x, p.y - c.y) <= 60.35f) ++expect;
        CHECK(int(out.size()) == expect);
    }

    // ---- LOD policy ------------------------------------------------
    {
        using namespace perf;
        auto prop = DefaultLodPolicy(LodCategory::Prop);
        auto building = DefaultLodPolicy(LodCategory::Building);
        auto terrain = DefaultLodPolicy(LodCategory::Terrain);
        CHECK(PickLod(prop, 10.0f, 2.0f) == 0);
        CHECK(PickLod(prop, 100.0f, 2.0f) == 1);
        CHECK(PickLod(prop, 200.0f, 2.0f) == 2);
        CHECK(PickLod(prop, 400.0f, 2.0f) == 3);
        CHECK(PickLod(prop, 600.0f, 2.0f) == -1);      // culled
        CHECK(PickLod(building, 5000.0f, 8.0f) == 3);  // never culled
        CHECK(PickLod(terrain, 5000.0f, 32.0f) == 3);
        // Small props drop sooner than big ones at one distance.
        CHECK(PickLod(prop, 100.0f, 0.3f) >
              PickLod(prop, 100.0f, 8.0f));
        // Hysteresis: just past a threshold keeps the old LOD.
        float edge = prop.thresholds[0] * 1.03f;
        CHECK(PickLod(prop, edge, 2.0f, 0) == 0);
        CHECK(PickLod(prop, edge, 2.0f, -1) == 1);
        CHECK(PickLod(prop, edge, 2.0f, 1) == 1);
        // Quality bias shifts detail.
        CHECK(PickLod(prop, 55.0f, 2.0f, -1, 0.5f) == 1);
        CHECK(PickLod(prop, 55.0f, 2.0f, -1, -0.5f) == 0);
        CHECK(TerrainLodStep(0) == 1 && TerrainLodStep(3) == 8);
        // Real terrain chunks decimate ~4x per LOD step.
        game::TerrainParams tp;
        tp.seed = 42; tp.sizeMeters = 400.0f; tp.resolution = 129;
        auto terr = game::Terrain::Create(tp);
        CHECK(terr && terr->valid());
        auto trisAt = [&](int step) {
            size_t tris = 0;
            for (auto& chunk : game::BuildTerrainChunks(*terr, 64, step))
                tris += chunk.TriangleCount();
            return tris;
        };
        size_t full = trisAt(TerrainLodStep(0));
        size_t lod2 = trisAt(TerrainLodStep(2));
        std::printf("[perf] terrain chunk triangles LOD0 %zu -> "
                    "LOD2 %zu (%.1fx fewer)\n", full, lod2,
                    lod2 ? double(full) / double(lod2) : 0.0);
        CHECK(full > lod2 * 8);
    }

    // ---- frustum cull + batching benchmark ------------------------
    {
        using namespace perf;
        std::vector<PerfItem> items;
        for (int i = 0; i < 6000; ++i) {
            PerfItem item;
            item.id = i;
            Vec3 p{(randf() - 0.5f) * 800.0f, (randf() - 0.5f) * 800.0f,
                   randf() * 10.0f};
            float r = 1.0f + randf() * 4.0f;
            item.bounds = {{p.x - r, p.y - r, p.z},
                           {p.x + r, p.y + r, p.z + r * 2.0f}};
            item.category = LodCategory(i % 4);
            item.materialId = i % 12;
            item.meshId = i % 6;
            item.triangles = 200 + (i % 1800);
            item.transparent = (i % 17 == 0);
            items.push_back(item);
        }
        // Camera at (-350,0,5) looking +X, 90-degree frustum, farFollow 900.
        Frustum frustum;
        const float s = 0.70710678f;
        frustum.planes = {Plane{{s, -s, 0}, 350.0f * s},
                          Plane{{s, s, 0}, 350.0f * s},
                          Plane{{s, 0, -s}, 350.0f * s},
                          Plane{{s, 0, s}, 350.0f * s},
                          Plane{{1, 0, 0}, 349.9f},
                          Plane{{-1, 0, 0}, 550.0f}};
        Vec3 cam{-350.0f, 0.0f, 5.0f};
        double t0 = nowMs();
        CullResult brute;
        for (int rep = 0; rep < 20; ++rep)
            brute = CullItems(items, frustum, cam);
        double bruteMs = (nowMs() - t0) / 20.0;
        SpatialGrid grid;
        std::vector<Bounds> bounds;
        for (auto& item : items) bounds.push_back(item.bounds);
        grid.Rebuild(bounds);
        t0 = nowMs();
        CullResult gridded;
        for (int rep = 0; rep < 20; ++rep)
            gridded = CullWithGrid(items, grid, frustum, cam, 350.0f);
        double gridMs = (nowMs() - t0) / 20.0;
        std::printf("[perf] cull+lod+batch 6000 items: brute %.3f ms "
                    "tested %d -> grid %.3f ms tested %d; %s\n",
                    bruteMs, brute.stats.tested, gridMs,
                    gridded.stats.tested, brute.stats.Line().c_str());
        CHECK(brute.stats.tested == 6000);
        CHECK(gridded.stats.tested < brute.stats.tested / 2);
        CHECK(brute.stats.visible > 0);
        CHECK(brute.stats.culledFrustum > 0);
        CHECK(brute.stats.trianglesAfter < brute.stats.trianglesBefore);
        CHECK(brute.stats.TriangleSaving() > 0.2f);
        CHECK(brute.stats.drawCallsAfter <
              brute.stats.drawCallsBefore / 3);
        int batched = 0;
        bool sawTransparent = false, orderOk = true;
        float lastOpaque = -1.0f, lastTransparent = 1e30f;
        for (auto& batch : brute.batches) {
            batched += int(batch.itemIds.size());
            if (batch.transparent) {
                sawTransparent = true;
                if (batch.nearestDistance > lastTransparent + 1e-3f)
                    orderOk = false;
                lastTransparent = batch.nearestDistance;
            } else {
                if (sawTransparent) orderOk = false;
                if (batch.nearestDistance < lastOpaque - 1e-3f)
                    orderOk = false;
                lastOpaque = batch.nearestDistance;
            }
        }
        CHECK(batched == brute.stats.visible);
        CHECK(orderOk);
        int lodSum = 0;
        for (int n : brute.stats.lodCounts) lodSum += n;
        CHECK(lodSum == brute.stats.visible);
        // Grid with a huge view distance sees the same visible set.
        CullResult all = CullWithGrid(items, grid, frustum, cam, 5000.0f);
        CHECK(all.stats.visible == brute.stats.visible);
        CHECK(all.stats.drawCallsAfter == brute.stats.drawCallsAfter);
    }

    // ---- texture/mesh memory report --------------------------------
    {
        using namespace perf;
        // BC1 1024^2 full chain: 512 KiB base + ~1/3 mips.
        int64_t bc1 = TextureBytes(1024, 1024, assets::PixelFormat::BC1);
        CHECK(bc1 > 512 * 1024 && bc1 < 512 * 1024 * 4 / 3 + 1024);
        CHECK(TextureBytes(512, 512, assets::PixelFormat::RGBA8, 1) ==
              512 * 512 * 4);
        CHECK(TextureBytes(256, 256, assets::PixelFormat::BC3, 0, true) ==
              6 * TextureBytes(256, 256, assets::PixelFormat::BC3));
        CHECK(TextureBytes(0, 0, assets::PixelFormat::RGBA8) == 0);
        MemoryTracker mem;
        mem.SetBudget(4 * 1024 * 1024);
        mem.AddTextureSpec("terrain/albedo", 1024, 1024,
                           assets::PixelFormat::BC1);
        mem.AddTextureSpec("sky/cubemap", 512, 512,
                           assets::PixelFormat::BC3, 0, true);
        auto checker = assets::MakeCheckerboard(64);
        mem.AddTexture("", *checker);
        mem.AddMesh("props/merged", 120000, 48, 180000); // 48B verts
        mem.AddMesh("buildings/merged", 80000, 48, 120000);
        mem.Add("audio/bank", MemoryKind::Other, 2 * 1024 * 1024);
        MemoryReport report = mem.Report();
        for (auto& line : report.Lines(4))
            std::printf("[perf] %s\n", line.c_str());
        CHECK(report.totalBytes == report.textureBytes +
                                       report.meshBytes +
                                       report.otherBytes);
        CHECK(report.meshBytes ==
              (120000 * 48 + 180000 * 4) + (80000 * 48 + 120000 * 4));
        CHECK(report.Largest() &&
              report.Largest()->name == "props/merged");
        CHECK(report.OverBudget());
        CHECK(FormatBytes(1536) == "1.5 KiB");
        CHECK(report.Lines(2).size() == 3);
    }
}



// Renderer perf plan (render/perf_plan.h): the headless half of
// scene_renderer.h's perf.h consumption - classification, Y-up ->
// Z-up/metre view conversion, grid planner + fallback, LOD
// variants, F4 overlay lines, DXGI memory sizing.

// Regression (2026-12-28 screenshot): parachute view was giant
// warped triangles, lobby character invisible, UI fine. Cause:
// HLSL cbuffers pack matrices column-major by default while every
// CPU matrix is row-major/row-vector, so the shader saw world/
// view/proj transposed. shader.h now compiles with
// D3DCOMPILE_PACK_MATRIX_ROW_MAJOR (tied to this constant by
// static_assert). The projection checks pin the row-vector
// convention the flag exists to preserve: drop camera over the
// island, terrain ahead/below inside the frustum, level horizon.
static void TestMatrixPackingDropCamera() {
    using namespace ne;
    CHECK(render::kHlslPackMatrixRowMajorFlag == (1u << 3));

    // Drop camera as MapGpuScene builds it: player at origin,
    // ALT 159 m, camera 8 m behind / 3.4 m above, pitch -16 deg,
    // game yaw 0 (+X) -> render yaw 90 deg. Z-up -> Y-up point
    // bridge (x, y, z) -> (x, z, -y).
    render::Camera cam;
    cam.pos[0] = -8.0f; cam.pos[1] = 159.0f + 3.4f; cam.pos[2] = 0.0f;
    cam.yaw = DegToRad(90.0f);
    cam.pitch = DegToRad(-16.0f);
    cam.fovY = DegToRad(78.0f);
    cam.aspect = 16.0f / 9.0f;
    cam.nearZ = 0.30f;
    cam.farZ = 2000.0f;
    auto fc = cam.frameConstants(0.0f);
    auto project = [&](Vec3 zUp) {
        // Row-vector: clip = p * viewProj, p in Y-up render space.
        float p[4] = {zUp.x, zUp.z, -zUp.y, 1.0f};
        float clip[4] = {0, 0, 0, 0};
        for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 4; ++i)
                clip[j] += p[i] * fc.viewProj.m[i][j];
        // Behind-camera points get z=-1 sentinel (clip w < 0).
        return Vec3{clip[0] / clip[3], clip[1] / clip[3],
                    clip[3] < 0.0f ? -1.0f : clip[2] / clip[3]};
    };
    // Player under canopy: centre-frame, in front of near plane.
    Vec3 player = project({0, 0, 159.0f});
    CHECK(std::fabs(player.x) < 0.35f);
    CHECK(std::fabs(player.y) < 0.60f);
    CHECK(player.z > 0.0f && player.z < 1.0f);
    // Terrain 120 m ahead on the ground: visible lower frame.
    Vec3 ground = project({120.0f, 0, 0});
    CHECK(std::fabs(ground.x) < 0.2f);
    CHECK(ground.y < 0.0f && ground.y > -1.0f);
    CHECK(ground.z > 0.0f && ground.z < 1.0f);
    // Horizon points left/right at eye height: same NDC y (no
    // diagonal horizon / camera roll), symmetric x.
    Vec3 left = project({400.0f, 300.0f, 162.4f});
    Vec3 right = project({400.0f, -300.0f, 162.4f});
    CHECK_NEAR(left.y, right.y, 1e-4f);
    CHECK_NEAR(left.x, -right.x, 1e-4f);
    // Behind the camera must not project into the frame centre
    // (the transposed-matrix bug smeared geometry everywhere).
    Vec3 behind = project({-200.0f, 0, 159.0f});
    CHECK(behind.z < 0.0f || std::fabs(behind.x) > 1.0f ||
          std::fabs(behind.y) > 1.0f);
}

static void TestPerfPlan() {
    using namespace ne;
    using namespace ne::render::perfplan;
    using perf::LodCategory;

    // Classification + quality bias.
    CHECK(ClassifySurface("terrain/grass") == LodCategory::Terrain);
    CHECK(ClassifySurface("roads/dirt") == LodCategory::Terrain);
    CHECK(ClassifySurface("props/pine") == LodCategory::Prop);
    CHECK(ClassifySurface("buildings/concrete") ==
          LodCategory::Building);
    CHECK(ClassifySurface("bot_uniform") == LodCategory::Character);
    // Unknown merged geometry never distance-culls (Building).
    CHECK(ClassifySurface("some_retail_material") ==
          LodCategory::Building);
    CHECK(ClassifySurface("") == LodCategory::Building);
    CHECK(LodBiasForPreset(0) > 0.0f && LodBiasForPreset(3) < 0.0f);
    CHECK(LodBiasForPreset(2) == 0.0f && LodBiasForPreset(4) == 0.0f);

    // View conversion: render camera looks +Z (Y-up), which is -Y
    // in Z-up scene space; centimetre lobby units scale to metres.
    {
        ne::render::Camera cam;
        cam.pos[0] = 0.0f; cam.pos[1] = 170.0f; cam.pos[2] = -500.0f;
        cam.yaw = 0.0f; cam.pitch = 0.0f;
        cam.fovY = 1.5708f; cam.aspect = 1.0f;
        cam.nearZ = 1.0f; cam.farZ = 8000.0f;
        auto fc = cam.frameConstants(0.0f);
        View view = MakeView(fc.viewProj, cam.pos, cam.farZ, 100.0f);
        CHECK_NEAR(view.cameraMeters.x, 0.0f, 1e-4f);
        CHECK_NEAR(view.cameraMeters.y, 5.0f, 1e-4f);
        CHECK_NEAR(view.cameraMeters.z, 1.7f, 1e-4f);
        CHECK_NEAR(view.viewDistanceMeters, 80.0f, 1e-4f);
        // Character at the origin (5 m ahead) is inside; behind
        // the camera and farFollow to the side are outside.
        CHECK(view.frustum.ContainsPoint({0, 0, 1}));
        CHECK(!view.frustum.ContainsPoint({0, 20, 1}));
        CHECK(!view.frustum.ContainsPoint({50, 0, 1}));
        Bounds scaled = ScaleBounds({{0, 0, 0}, {100, 200, 300}}, 100.0f);
        CHECK_NEAR(scaled.maxs.y, 2.0f, 1e-4f);
        CHECK(BoundsUsable(scaled));
        CHECK(!BoundsUsable(Bounds{})); // unset bounds -> fallback
        CHECK(!BoundsUsable({{0, 0, 0},
                             {std::nan(""), 1, 1}}));
    }

    // Planner: frustum + distance cull, LOD per category,
    // degenerate-bounds fallback, material batching.
    auto makeView = [] {
        ne::render::Camera cam;
        cam.pos[0] = cam.pos[1] = cam.pos[2] = 0.0f;
        cam.yaw = 0.0f; cam.pitch = 0.0f;
        cam.fovY = 1.5708f; cam.aspect = 1.0f;
        cam.nearZ = 0.1f; cam.farZ = 5000.0f;
        auto fc = cam.frameConstants(0.0f);
        return MakeView(fc.viewProj, cam.pos, cam.farZ, 1.0f);
    };
    auto itemAt = [](int id, Vec3 centre, float r, LodCategory cat,
                     int mat, int mesh, bool transparent = false) {
        DrawItem item;
        item.id = id;
        item.boundsMeters = {{centre.x - r, centre.y - r, centre.z - r},
                             {centre.x + r, centre.y + r, centre.z + r}};
        item.category = cat;
        item.materialId = mat;
        item.meshId = mesh;
        item.triangles = 1000;
        item.transparent = transparent;
        return item;
    };
    {
        // Front is -Y in Z-up for this camera.
        std::vector<DrawItem> items;
        items.push_back(itemAt(0, {0, -10, 0}, 1, LodCategory::Prop, 1, 1));
        items.push_back(itemAt(1, {0, -700, 0}, 1, LodCategory::Prop, 1, 1));
        items.push_back(itemAt(2, {0, 10, 0}, 1, LodCategory::Prop, 1, 1));
        items.push_back(itemAt(3, {0, -2000, 0}, 8, LodCategory::Building, 2, 2));
        items.push_back(itemAt(4, {3, -12, 0}, 1, LodCategory::Prop, 1, 1));
        items.push_back(itemAt(5, {0, -20, 0}, 1, LodCategory::Prop, 3, 3, true));
        DrawItem degenerate = itemAt(6, {0, 50, 0}, 1, LodCategory::Prop, 4, 4);
        degenerate.boundsMeters = Bounds{}; // unset: always drawn
        items.push_back(degenerate);

        CullPlanner planner;
        planner.SetItems(items);
        auto plan = planner.Plan(makeView());
        CHECK(plan.stats.tested == 7);
        CHECK(plan.stats.culledDistance == 1); // farFollow prop
        CHECK(plan.stats.culledFrustum == 1);  // behind camera
        CHECK(plan.stats.visible == 5);
        // Items 0+4 share material/mesh/LOD: one batch, so fewer
        // batches than visible items; transparent batch is last.
        CHECK(plan.stats.drawCallsAfter < plan.stats.drawCallsBefore);
        CHECK(plan.batches.back().transparent);
        bool sawDegenerate = false, sawBuildingLod3 = false;
        for (const auto& v : plan.visible) {
            sawDegenerate |= v.id == 6 && v.lod == 0;
            sawBuildingLod3 |= v.id == 3 && v.lod == 3;
        }
        CHECK(sawDegenerate && sawBuildingLod3);
        CHECK(!planner.LastUsedGrid()); // small set: brute force

        // Fallback path: everything drawn at LOD0, nothing culled.
        planner.enabled = false;
        auto fallback = planner.Plan(makeView());
        CHECK(fallback.stats.visible == 7);
        CHECK(fallback.stats.culledFrustum == 0 &&
              fallback.stats.culledDistance == 0);
        CHECK(fallback.stats.lodCounts[0] == 7);
        planner.enabled = true;
    }

    // Grid path + caching + equivalence with brute force.
    {
        std::vector<DrawItem> items;
        uint32_t rng = 0xBEEFu;
        auto randf = [&] {
            rng = rng * 1664525u + 1013904223u;
            return float(rng >> 8) / float(1u << 24);
        };
        for (int i = 0; i < 400; ++i) {
            Vec3 c{(randf() - 0.5f) * 1800.0f,
                   (randf() - 0.75f) * 800.0f, randf() * 10.0f};
            items.push_back(itemAt(i, c, 1.0f + randf() * 3.0f,
                                   LodCategory(i % 4), i % 8, i % 5));
        }
        CullPlanner planner;
        planner.SetItems(items);
        int rebuilds = planner.GridRebuilds();
        planner.SetItems(items); // unchanged: grid cache hit
        CHECK(planner.GridRebuilds() == rebuilds);
        View view = makeView();
        auto plan = planner.Plan(view);
        CHECK(planner.LastUsedGrid());
        CHECK(plan.stats.tested < 400); // grid pruned candidates
        // Same visible set as brute-force perf::CullItems.
        std::vector<perf::PerfItem> perfItems;
        for (const auto& item : items) {
            perf::PerfItem p;
            p.id = item.id; p.bounds = item.boundsMeters;
            p.category = item.category;
            p.materialId = item.materialId; p.meshId = item.meshId;
            p.triangles = item.triangles;
            perfItems.push_back(p);
        }
        auto brute = perf::CullItems(perfItems, view.frustum,
                                     view.cameraMeters);
        CHECK(plan.stats.visible == brute.stats.visible);
        // Moved items rebuild the grid.
        items[0].boundsMeters.mins.x += 50.0f;
        items[0].boundsMeters.maxs.x += 50.0f;
        planner.SetItems(items);
        CHECK(planner.GridRebuilds() == rebuilds + 1);
        std::printf("[perf] planner grid: tested %d/400 visible %d "
                    "batches %d (brute visible %d)\n",
                    plan.stats.tested, plan.stats.visible,
                    plan.stats.drawCallsAfter, brute.stats.visible);
    }

    // LOD hysteresis across frames through the planner.
    {
        CullPlanner planner;
        auto at = [&](float dist) {
            // Half-extent chosen so bounds Radius() == 2 m (the
            // Prop policy reference radius: thresholds unscaled).
            planner.SetItems({itemAt(0, {0, -dist, 0}, 1.1547f,
                                     LodCategory::Prop, 1, 1)});
            return planner.Plan(makeView()).visible.front().lod;
        };
        CHECK(at(55.0f) == 0);
        CHECK(at(62.0f) == 0); // inside hysteresis band: no pop
        CHECK(at(80.0f) == 1);
        CHECK(at(62.0f) == 1); // coming back also sticks
        CHECK(at(50.0f) == 0);
    }

    // LOD variants: unregistered = LOD0 fallback mesh.
    {
        LodVariants variants;
        CHECK(variants.Resolve(7, 3) == 7);
        variants.Register(7, 2, 70);
        CHECK(variants.Resolve(7, 0) == 7);
        CHECK(variants.Resolve(7, 1) == 7);  // no LOD1: base
        CHECK(variants.Resolve(7, 2) == 70);
        CHECK(variants.Resolve(7, 3) == 70); // nearest lower
        CHECK(variants.HasVariant(7, 3) && !variants.HasVariant(7, 1));
        variants.Register(0, 2, 5); // invalid base ignored
        CHECK(variants.RegisteredMeshes() == 1);
    }
    CHECK(ShouldDrawAttachment("weapon", 2));
    CHECK(!ShouldDrawAttachment("weapon", 3));
    CHECK(ShouldDrawAttachment("head", 3));

    // Stats merge + F4 overlay lines + DXGI memory sizing.
    {
        perf::CullStats a, b;
        a.tested = 10; a.visible = 6; a.culledFrustum = 3;
        a.culledDistance = 1; a.lodCounts[0] = 6;
        a.trianglesBefore = 100000; a.trianglesAfter = 60000;
        a.drawCallsBefore = 6; a.drawCallsAfter = 3;
        b = a;
        MergeStats(a, b);
        CHECK(a.tested == 20 && a.visible == 12 &&
              a.drawCallsAfter == 6);
        perf::MemoryTracker mem;
        mem.AddMesh("terrain/grass", 100000, 48, 150000);
        mem.AddTextureSpec("terrain/albedo", 1024, 1024,
                           assets::PixelFormat::BC1);
        auto lines = OverlayLines(a, mem.Report(), true, true);
        CHECK(lines.size() >= 4);
        CHECK(lines[0].rfind("CULL ", 0) == 0);
        CHECK(lines[1].find("PERF ON") != std::string::npos);
        CHECK(lines[1].find("GRID ON") != std::string::npos);
        CHECK(lines[2].rfind("MEM ", 0) == 0);
        bool sawMesh = false;
        for (const auto& line : lines)
            sawMesh |= line.find("terrain/grass") != std::string::npos;
        CHECK(sawMesh);
        auto off = OverlayLines(a, mem.Report(), false, false);
        CHECK(off[1].find("OFF(FALLBACK)") != std::string::npos);

        CHECK(DxgiTextureBytes(28, 64, 64, 1, 1) == 64 * 64 * 4);
        CHECK(DxgiTextureBytes(10, 64, 64, 1, 1) == 64 * 64 * 8);
        CHECK(DxgiTextureBytes(71, 1024, 1024, 0, 1) ==
              perf::TextureBytes(1024, 1024, assets::PixelFormat::BC1));
        CHECK(DxgiTextureBytes(28, 64, 64, 1, 6) == 6 * 64 * 64 * 4);
        CHECK(DxgiTextureBytes(9999, 0, 64, 1, 1) == 0);
    }

    // F4 multi-line overlay: perf lines append under frame stats.
    {
        FrameStatsTracker t;
        for (int i = 0; i < 10; ++i) t.Push(1.0f / 60.0f, 50, 100000, 5);
        auto lines = t.Lines(std::vector<std::string>{
            "RES 1920X1080", "CULL 1/2 VIS 1", "MEM 10.00 MiB"});
        CHECK(lines.size() == 6);
        CHECK(lines[5].rfind("MEM ", 0) == 0);
        t.Toggle();
        auto quads = ne::app::FrameStatsQuads(
            t, std::vector<std::string>{"RES 1920X1080",
                                        "CULL 1/2 VIS 1",
                                        "MEM 10.00 MiB"});
        auto single = ne::app::FrameStatsQuads(t, "RES 1920X1080");
        CHECK(quads.size() > single.size());
    }
}

// Real LOD variant meshes + shadow-pass culling: decimation,
// tile split, terrain chunk lodStep 2/4/8 variants through
// BuildTerrainMap -> ToLoadedMap, authored-map variants, and the
// light-frustum shadow caster plan.
static void TestLodVariantsAndShadow() {
    using namespace ne;
    using app::MapRenderVertex;

    // Decimation: bumpy 65x65 grid (0.25 m spacing, prop-detail
    // scale) shrinks per LOD,
    // indices stay in range, bounds stay put.
    {
        std::vector<MapRenderVertex> verts;
        std::vector<uint32_t> indices;
        for (int y = 0; y < 65; ++y)
            for (int x = 0; x < 65; ++x) {
                MapRenderVertex v;
                v.pos[0] = float(x) * 0.25f;
                v.pos[1] = float(y) * 0.25f;
                v.pos[2] = std::sin(x * 0.3f) * std::cos(y * 0.3f);
                verts.push_back(v);
            }
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x) {
                uint32_t a = uint32_t(y * 65 + x), b = a + 1, c = a + 65;
                indices.insert(indices.end(), {a, b, c, b, c + 1, c});
            }
        auto set = lod::BuildDecimatedLods(
            verts, indices, perf::LodCategory::Prop);
        CHECK(set.has[0] && set.has[1] && set.has[2]);
        size_t base = indices.size() / 3;
        CHECK(set.variants[0].TriangleCount() < base);
        CHECK(set.variants[1].TriangleCount() <
              set.variants[0].TriangleCount());
        CHECK(set.variants[2].TriangleCount() <
              set.variants[1].TriangleCount());
        bool indicesOk = true;
        for (int l = 0; l < 3; ++l)
            for (uint32_t i : set.variants[l].indices)
                indicesOk &= i < set.variants[l].vertices.size();
        CHECK(indicesOk);
        CHECK_NEAR(set.variants[2].bounds.maxs.x, 16.0f, 1.0f);
        std::printf("[lod] grid %zu tris -> lod1 %zu lod2 %zu lod3 %zu\n",
                    base, set.variants[0].TriangleCount(),
                    set.variants[1].TriangleCount(),
                    set.variants[2].TriangleCount());
        // Tiny mesh: no variants (upload would cost more than it saves).
        std::vector<MapRenderVertex> quad(4);
        std::vector<uint32_t> quadIdx = {0, 1, 2, 1, 3, 2};
        auto tiny = lod::BuildDecimatedLods(
            quad, quadIdx, perf::LodCategory::Building);
        CHECK(tiny.VariantCount() == 0);
    }

    // Tile split: farFollow-apart clusters split, a small mesh straddling
    // the origin stays whole.
    {
        auto box = [](float cx, float cy,
                      std::vector<MapRenderVertex>& verts,
                      std::vector<uint32_t>& indices) {
            uint32_t base = uint32_t(verts.size());
            const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
            for (auto& c : corners) {
                MapRenderVertex v;
                v.pos[0] = cx + c[0]; v.pos[1] = cy + c[1]; v.pos[2] = 0;
                verts.push_back(v);
            }
            indices.insert(indices.end(),
                           {base, base + 1, base + 2,
                            base, base + 2, base + 3});
        };
        std::vector<MapRenderVertex> verts;
        std::vector<uint32_t> indices;
        box(0, 0, verts, indices);
        auto one = lod::SplitMeshTiles(verts, indices, 128.0f);
        CHECK(one.size() == 1);
        box(500, 0, verts, indices);
        box(-500, 300, verts, indices);
        auto tiles = lod::SplitMeshTiles(verts, indices, 128.0f);
        // >= 3: a box straddling a tile line splits by triangle
        // centroid, which is fine (bounds grow to contain it).
        CHECK(tiles.size() >= 3);
        size_t tileTris = 0;
        for (auto& t : tiles) tileTris += t.TriangleCount();
        CHECK(tileTris == 6); // nothing lost in the split
    }

    // Terrain chunks: per-chunk material bases with lodStep 2/4/8
    // variants, aggregate triangles quartering per level.
    {
        game::TerrainParams tp;
        tp.seed = 1337; tp.sizeMeters = 400.0f; tp.resolution = 129;
        auto terrain = game::Terrain::Create(tp);
        CHECK(terrain && terrain->valid());
        std::vector<game::TerrainMesh> bases;
        std::vector<game::TerrainSurfaceLods> lods;
        game::BuildTerrainChunkMaterialLods(*terrain, 32, bases, lods);
        CHECK(bases.size() == lods.size());
        CHECK(bases.size() > 16); // 4x4 chunks x materials
        size_t baseTris = 0, lodTris[3] = {0, 0, 0};
        int withVariant[3] = {0, 0, 0};
        bool chunkBounds = true;
        for (size_t i = 0; i < bases.size(); ++i) {
            baseTris += bases[i].TriangleCount();
            // Per-chunk bounds, not whole-map (chunk = 100 m here).
            chunkBounds &= bases[i].bounds.maxs.x -
                               bases[i].bounds.mins.x <=
                           100.5f;
            for (int l = 0; l < 3; ++l)
                if (lods[i].has[l]) {
                    ++withVariant[l];
                    lodTris[l] += lods[i].variants[l].TriangleCount();
                    CHECK(lods[i].variants[l].TriangleCount() <
                          bases[i].TriangleCount());
                }
        }
        CHECK(chunkBounds);
        CHECK(withVariant[0] > int(bases.size()) / 2);
        CHECK(lodTris[0] < baseTris / 2);
        CHECK(lodTris[1] < lodTris[0]);
        CHECK(lodTris[2] < lodTris[1]);
        std::printf("[lod] terrain chunks %zu surfaces %zu tris -> "
                    "lod1 %zu lod2 %zu lod3 %zu\n",
                    bases.size(), baseTris, lodTris[0], lodTris[1],
                    lodTris[2]);
    }

    // Whole map: surfaces/surfaceLods parallel, prop + building
    // tiles carry decimation variants, ToLoadedMap carries them.
    {
        game::TerrainParams tp;
        tp.seed = 1337; tp.sizeMeters = 400.0f; tp.resolution = 129;
        game::TerrainMap tm = game::BuildTerrainMap(tp);
        CHECK(tm.valid());
        CHECK(tm.surfaces.size() == tm.surfaceLods.size());
        int propVariants = 0, buildingVariants = 0, terrainVariants = 0;
        for (size_t i = 0; i < tm.surfaces.size(); ++i) {
            const std::string& name = tm.surfaces[i].materialName;
            int n = tm.surfaceLods[i].VariantCount();
            if (name.rfind("props/", 0) == 0) propVariants += n;
            else if (name.rfind("buildings/", 0) == 0)
                buildingVariants += n;
            else if (name.rfind("terrain/", 0) == 0)
                terrainVariants += n;
            for (int l = 0; l < 3; ++l)
                if (tm.surfaceLods[i].has[l])
                    CHECK(tm.surfaceLods[i].variants[l]
                              .TriangleCount() <
                          tm.surfaces[i].TriangleCount());
        }
        CHECK(propVariants > 0);
        CHECK(buildingVariants > 0);
        CHECK(terrainVariants > 0);
        app::LoadedMap map = game::ToLoadedMap(tm);
        CHECK(map.surfaces.size() == map.surfaceLods.size());
        int loadedVariants = 0;
        for (auto& set : map.surfaceLods)
            loadedVariants += set.VariantCount();
        CHECK(loadedVariants ==
              propVariants + buildingVariants + terrainVariants +
                  [&] { // roads/* variants ride along too
                      int extra = 0;
                      for (size_t i = 0; i < tm.surfaces.size(); ++i)
                          if (tm.surfaces[i].materialName.rfind(
                                  "roads/", 0) == 0)
                              extra += tm.surfaceLods[i].VariantCount();
                      return extra;
                  }());
        std::printf("[lod] terrain map %zu surfaces, variants "
                    "terrain %d props %d buildings %d\n",
                    tm.surfaces.size(), terrainVariants, propVariants,
                    buildingVariants);
    }

    // Authored .map: variants parallel to surfaces.
    {
        app::LoadedMap map;
        std::string error;
        CHECK(app::LoadMapText("test_room", MakeRoomMap(), map, error));
        CHECK(map.surfaces.size() == map.surfaceLods.size());
        CHECK(map.surfaces.size() == 3); // small map: no tile split
    }

    // Shadow caster plan: light ortho box |x|,|y|,|z| <= 45 (Z-up).
    {
        using namespace ne::render::perfplan;
        ne::render::Mat4 vp = ne::render::Mat4::identity();
        vp.m[0][0] = 1.0f / 45.0f;
        vp.m[1][1] = 1.0f / 45.0f;
        vp.m[2][2] = 1.0f / 90.0f;
        vp.m[3][2] = 0.5f;
        auto item = [](int id, Vec3 centre, float r, LodCategory cat) {
            ShadowCasterItem it;
            it.id = id;
            it.boundsMeters = {{centre.x - r, centre.y - r, centre.z - r},
                               {centre.x + r, centre.y + r, centre.z + r}};
            it.category = cat;
            it.triangles = 1000;
            return it;
        };
        std::vector<ShadowCasterItem> items;
        items.push_back(item(0, {0, 0, 0}, 2, LodCategory::Building));
        items.push_back(item(1, {500, 0, 0}, 2, LodCategory::Building));
        items.push_back(item(2, {40, 40, 0}, 1, LodCategory::Prop));
        items.push_back(item(3, {20, 0, 0}, 1, LodCategory::Prop));
        items.push_back(item(4, {44, 0, 0}, 1, LodCategory::Building));
        ShadowCasterItem degenerate = item(5, {500, 0, 0}, 1,
                                           LodCategory::Prop);
        degenerate.boundsMeters = Bounds{};
        items.push_back(degenerate);
        ShadowPlan plan = PlanShadowCasters(items, vp, 1.0f, {0, 0, 0},
                                            45.0f, true);
        CHECK(plan.tested == 6);
        CHECK(plan.culledFrustum == 1);  // farFollow building
        CHECK(plan.culledDistance == 1); // corner prop beyond radius
        CHECK(plan.casters.size() == 4);
        bool sawLod1Building = false, sawDegenerate = false;
        for (auto& c : plan.casters) {
            sawLod1Building |= c.id == 4 && c.lod == 1;
            sawDegenerate |= c.id == 5 && c.lod == 0;
            CHECK(c.id != 1 && c.id != 2);
        }
        CHECK(sawLod1Building && sawDegenerate);
        CHECK(plan.trianglesAfter < plan.trianglesBefore);
        // Fallback: everything casts at LOD0.
        ShadowPlan off = PlanShadowCasters(items, vp, 1.0f, {0, 0, 0},
                                           45.0f, false);
        CHECK(off.casters.size() == items.size());
        CHECK(off.culledFrustum == 0 && off.culledDistance == 0);
        std::printf("[shadow] casters %zu/%d culled frustum %d "
                    "distance %d tri %lld -> %lld\n",
                    plan.casters.size(), plan.tested,
                    plan.culledFrustum, plan.culledDistance,
                    (long long)plan.trianglesBefore,
                    (long long)plan.trianglesAfter);
    }
}



// --- asset pipeline: BC1/BC7 codec, .nepack, cooker, model viewer -----------
static ne::assets::RgbaImage MakeGradientImage(uint32_t w, uint32_t h,
                                               bool alphaRamp) {
    ne::assets::RgbaImage img;
    img.width = w; img.height = h;
    img.pixels.resize(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t* px = img.Texel(x, y);
            px[0] = uint8_t(255 * x / (w - 1));
            px[1] = uint8_t(255 * y / (h - 1));
            px[2] = uint8_t(128 + 100 * std::sin(x / 7.0) *
                                        std::cos(y / 9.0));
            px[3] = alphaRamp ? uint8_t(255 * x / (w - 1)) : 255;
        }
    return img;
}

static std::string MakeCubeObj() {
    return "v -1 -1 0\nv 1 -1 0\nv 1 1 0\nv -1 1 0\n"
           "v -1 -1 2\nv 1 -1 2\nv 1 1 2\nv -1 1 2\n"
           "usemtl red\nf 1 2 3 4\nf 5 8 7 6\nf 1 5 6 2\n"
           "usemtl blue\nf 2 6 7 3\nf 3 7 8 4\nf 4 8 5 1\n";
}

static void TestAssetPipeline() {
    using namespace ne::assets;
    std::string error;

    // BC1/BC7 single blocks: solid colour round-trips near-exactly.
    {
        uint8_t block[64], bc1[8], bc7[16], out[64];
        for (int i = 0; i < 16; ++i) {
            block[i * 4 + 0] = 200; block[i * 4 + 1] = 40;
            block[i * 4 + 2] = 90;  block[i * 4 + 3] = 255;
        }
        EncodeBc1Block(block, bc1);
        DecodeBc1Block(bc1, out);
        CHECK(std::abs(int(out[0]) - 200) <= 4);
        CHECK(std::abs(int(out[1]) - 40) <= 2);
        CHECK(out[3] == 255);
        EncodeBc7Block(block, bc7);
        CHECK(IsBc7Mode6(bc7));
        CHECK(DecodeBc7Block(bc7, out));
        CHECK(std::abs(int(out[0]) - 200) <= 1);
        CHECK(std::abs(int(out[1]) - 40) <= 1);
        CHECK(std::abs(int(out[2]) - 90) <= 1);
        // Non-mode-6 block is reported, not misdecoded.
        uint8_t notMode6[16] = {0x01};
        CHECK(!DecodeBc7Block(notMode6, out));
    }
    // BC1 punch-through alpha: transparent half stays transparent.
    {
        uint8_t block[64], bc1[8], out[64];
        for (int i = 0; i < 16; ++i) {
            bool left = (i % 4) < 2;
            block[i * 4 + 0] = 30; block[i * 4 + 1] = 220;
            block[i * 4 + 2] = 30;
            block[i * 4 + 3] = left ? 255 : 0;
        }
        EncodeBc1Block(block, bc1);
        DecodeBc1Block(bc1, out);
        CHECK(out[3] == 255);       // texel 0 opaque
        CHECK(out[3 * 4 + 3] == 0); // texel 3 transparent
        CHECK(out[1] > 200);        // green survives
    }
    // Whole-texture compression quality + mip chain + odd sizes.
    {
        RgbaImage img = MakeGradientImage(64, 64, false);
        auto bc7 = CompressRgba(img, PixelFormat::BC7, true, true,
                                "grad", error);
        auto bc1 = CompressRgba(img, PixelFormat::BC1, true, true,
                                "grad", error);
        CHECK(bc7 && bc1);
        CHECK(bc7->MipCount() == 7); // 64..1
        CHECK(bc7->pixels.size() == 64 * 64 + 32 * 32 + 16 * 16 +
              8 * 8 + 4 * 4 + 4 * 4 + 4 * 4); // 1B/px + tail blocks... see below
        RgbaImage dec7 = DecompressTexture(*bc7, 0, error);
        RgbaImage dec1 = DecompressTexture(*bc1, 0, error);
        double psnr7 = ImagePsnr(img, dec7, true);
        double psnr1 = ImagePsnr(img, dec1, true);
        std::printf("[bc] gradient PSNR bc7 %.1f dB bc1 %.1f dB\n",
                    psnr7, psnr1);
        CHECK(psnr7 > 36.0);
        CHECK(psnr1 > 26.0);
        CHECK(psnr7 >= psnr1);
        // Alpha ramp: BC7 carries it, BC1 cannot.
        RgbaImage alphaImg = MakeGradientImage(64, 64, true);
        auto bc7a = CompressRgba(alphaImg, PixelFormat::BC7, false,
                                 true, "alpha", error);
        RgbaImage decA = DecompressTexture(*bc7a, 0, error);
        CHECK(ImagePsnr(alphaImg, decA, true) > 32.0);
        // Odd dimensions clamp edge blocks, keep exact size.
        RgbaImage odd = MakeGradientImage(13, 7, false);
        auto oddTex = CompressRgba(odd, PixelFormat::BC7, true, true,
                                   "odd", error);
        RgbaImage oddDec = DecompressTexture(*oddTex, 0, error);
        CHECK(oddDec.width == 13 && oddDec.height == 7);
        CHECK(ImagePsnr(odd, oddDec) > 22.0); // steep 13px gradient
        std::string verr;
        CHECK(ValidateTextureData(*oddTex, verr));
    }
    // Pack round-trip: model + texture + terrain + raw, CRC, determinism.
    {
        PackBuilder builder;
        auto model = ParseObjText("cube", MakeCubeObj(), false, error);
        CHECK(model && model->vertices.size() == 8);
        CHECK(model->indices.size() == 36);
        CHECK(model->lods[0].surfaces.size() == 2);
        builder.AddModel(*model);
        RgbaImage img = MakeGradientImage(32, 32, false);
        auto tex = CompressRgba(img, PixelFormat::BC1, true, true,
                                "tex/grad", error);
        builder.AddTexture(*tex);
        TerrainCookData terrain;
        terrain.name = "isle";
        terrain.resolution = 3;
        terrain.heights = {0, 1, 0, 1, 5, 1, 0, 1, 0};
        builder.AddTerrain(terrain);
        builder.AddRawText("readme.txt", "hello pack");
        std::vector<uint8_t> bytes = builder.Build();
        CHECK(builder.Build() == bytes); // deterministic
        Pack pack;
        CHECK(pack.Open(bytes, error));
        CHECK(pack.Entries().size() == 4);
        CHECK(pack.VerifyAll(error) == 4);
        auto loaded = pack.LoadModel("cube", error);
        CHECK(loaded && loaded->vertices.size() == 8);
        CHECK(loaded->lods[0].surfaces[1].materialName == "blue");
        auto loadedTex = pack.LoadTexture("tex/grad", error);
        CHECK(loadedTex && loadedTex->format == PixelFormat::BC1);
        TerrainCookData loadedTerrain;
        CHECK(pack.LoadTerrain("isle", loadedTerrain, error));
        CHECK(loadedTerrain.heights.size() == 9 &&
              loadedTerrain.heights[4] == 5.0f);
        size_t rawSize = 0;
        const uint8_t* raw = pack.Get("readme.txt", rawSize, error);
        CHECK(raw && rawSize == 10);
        // Corruption is caught by CRC, not silently loaded.
        std::vector<uint8_t> corrupt = bytes;
        corrupt[pack.Find("readme.txt")->offset] ^= 0xFF;
        Pack badPack;
        CHECK(badPack.Open(corrupt, error));
        CHECK(badPack.VerifyAll(error) == -1);
        CHECK(!error.empty());
        // Truncated / wrong magic rejected.
        Pack junk;
        CHECK(!junk.Open({1, 2, 3}, error));
    }
    // Cooker: map + obj + tga + terrain text + raw in one pack.
    {
        PackBuilder builder;
        CookOptions options;
        options.terrain.resolution = 33;
        CookReport report;
        std::string mapText = MakeRoomMap();
        CHECK(CookBytes("maps/room.map",
                        std::vector<uint8_t>(mapText.begin(),
                                             mapText.end()),
                        options, builder, report, error));
        std::string objText = MakeCubeObj();
        CHECK(CookBytes("models/cube.obj",
                        std::vector<uint8_t>(objText.begin(),
                                             objText.end()),
                        options, builder, report, error));
        // 16x16 truecolour TGA.
        std::vector<uint8_t> tga(18, 0);
        tga[2] = 2; tga[12] = 16; tga[14] = 16; tga[16] = 32;
        tga[17] = 0x28;
        for (int i = 0; i < 16 * 16; ++i) {
            tga.push_back(200); tga.push_back(100);
            tga.push_back(uint8_t(i)); tga.push_back(255);
        }
        CHECK(CookBytes("tex/checker.tga", tga, options, builder,
                        report, error));
        std::string terrainText =
            "seed=7\nsize=200\nresolution=33\nbiome=desert\n";
        CHECK(CookBytes("isle.terrain",
                        std::vector<uint8_t>(terrainText.begin(),
                                             terrainText.end()),
                        options, builder, report, error));
        CHECK(CookBytes("notes.txt", {'h', 'i'}, options, builder,
                        report, error));
        CHECK(report.filesCooked == 5);
        Pack pack;
        CHECK(pack.Open(builder.Build(), error));
        CHECK(pack.VerifyAll(error) == int(pack.Entries().size()));
        auto map = pack.LoadMap("maps/room", error);
        CHECK(map && !map->collision.empty());
        CHECK(map && !map->spawns.empty());
        CHECK(map && map->surfaces.size() >= 3); // + sky, dropped later
        auto cookedTex = pack.LoadTexture("tex/checker", error);
        CHECK(cookedTex && cookedTex->format == PixelFormat::BC7);
        CHECK(cookedTex && cookedTex->MipCount() == 5);
        TerrainCookData cookedTerrain;
        CHECK(pack.LoadTerrain("isle", cookedTerrain, error));
        CHECK(cookedTerrain.seed == 7 &&
              cookedTerrain.resolution == 33);
        CHECK(cookedTerrain.biome == 2); // desert
        // Unknown extension with raw fallback off is an error.
        CookOptions strict = options;
        strict.includeRawFallback = false;
        PackBuilder strictBuilder;
        CookReport strictReport;
        CHECK(!CookBytes("x.xyz", {1}, strict, strictBuilder,
                         strictReport, error));
    }
    // Cooker: fastfile -> manifest (+ warning for the stub xmodel).
    {
        using namespace ne::assets::ff;
        std::vector<uint8_t> image(sizeof(XFileHeader) +
                                       sizeof(XAssetListHeader) + 512,
                                   0);
        auto put32 = [&](size_t off, uint32_t v) {
            std::memcpy(image.data() + off, &v, 4);
        };
        uint32_t blockBase = uint32_t(sizeof(XFileHeader) +
                                      sizeof(XAssetListHeader));
        put32(0, uint32_t(image.size()));
        put32(8, 256);
        put32(sizeof(XFileHeader) + 8, 1);  // assetCount
        put32(sizeof(XFileHeader) + 12, kPtrFollow);
        put32(blockBase + 0, uint32_t(AssetType::XModel));
        put32(blockBase + 4, kPtrFollow);
        put32(blockBase + 8, kPtrFollow);   // model name
        image[blockBase + 8 + 4] = 1;       // numBones
        image[blockBase + 8 + 5] = 1;       // numRootBones
        std::memcpy(image.data() + blockBase + 8 + 220, "stub_model", 11);
        // Wrap in a stored-block zlib stream (no zlib dependency in
        // the test): 78 01, stored blocks, adler32.
        std::vector<uint8_t> ffBytes(kMagicUnsigned,
                                     kMagicUnsigned + 8);
        ffBytes.insert(ffBytes.end(), {5, 0, 0, 0}); // version
        ffBytes.push_back(0x78);
        ffBytes.push_back(0x01);
        size_t pos = 0;
        while (pos < image.size()) {
            size_t chunk = std::min<size_t>(65535, image.size() - pos);
            ffBytes.push_back(pos + chunk >= image.size() ? 1 : 0);
            ffBytes.push_back(uint8_t(chunk & 0xFF));
            ffBytes.push_back(uint8_t(chunk >> 8));
            uint16_t nlen = uint16_t(~uint16_t(chunk));
            ffBytes.push_back(uint8_t(nlen & 0xFF));
            ffBytes.push_back(uint8_t(nlen >> 8));
            ffBytes.insert(ffBytes.end(), image.begin() + pos,
                           image.begin() + pos + chunk);
            pos += chunk;
        }
        uint32_t a = 1, b = 0;
        for (uint8_t byte : image) {
            a = (a + byte) % 65521;
            b = (b + a) % 65521;
        }
        uint32_t adler = (b << 16) | a;
        for (int i = 3; i >= 0; --i)
            ffBytes.push_back(uint8_t(adler >> (i * 8)));
        PackBuilder builder;
        CookOptions options;
        CookReport report;
        CHECK(CookBytes("zone/test.ff", ffBytes, options, builder,
                        report, error));
        Pack pack;
        CHECK(pack.Open(builder.Build(), error));
        size_t manifestSize = 0;
        const uint8_t* manifest =
            pack.Get("zone/test/manifest.txt", manifestSize, error);
        CHECK(manifest != nullptr);
        if (manifest) {
            std::string text(reinterpret_cast<const char*>(manifest),
                             manifestSize);
            CHECK(text.find("xmodel stub_model") != std::string::npos);
        }
    }
    // Model viewer: render, orbit changes the image, wireframe,
    // bones, PPM export.
    {
        auto model = ParseObjText("cube", MakeCubeObj(), false, error);
        // Give it a 2-bone skeleton for the overlay path.
        Bone root; root.name = "root"; root.bindPos = {0, 0, 0};
        Bone tip; tip.name = "tip"; tip.parent = 0;
        tip.bindPos = {0, 0, 2};
        model->bones = {root, tip};
        ne::app::ModelViewer viewer;
        CHECK(viewer.LoadModel(model, error));
        ne::app::ViewerOptions vo;
        vo.width = 320; vo.height = 240;
        RgbaImage frame = viewer.Render(vo);
        CHECK(frame.Valid());
        CHECK(viewer.Stats().drawnTriangles == 12);
        size_t nonBg = 0;
        for (size_t i = 0; i < size_t(frame.width) * frame.height; ++i) {
            int r = frame.pixels[i * 4], g = frame.pixels[i * 4 + 1],
                b = frame.pixels[i * 4 + 2];
            int hi = std::max({r, g, b}), lo = std::min({r, g, b});
            if (hi - lo > 40) ++nonBg; // saturated surface vs grey bg
        }
        CHECK(nonBg > 1000);
        viewer.Orbit(90, 0);
        RgbaImage orbited = viewer.Render(vo);
        CHECK(orbited.pixels != frame.pixels);
        vo.wireframe = true;
        vo.showBones = true;
        RgbaImage wired = viewer.Render(vo);
        CHECK(wired.pixels != orbited.pixels);
        const char* ppmPath = "/tmp/ne_viewer_test.ppm";
        CHECK(ne::app::WriteImageFile(wired, ppmPath, error));
        std::ifstream in(ppmPath, std::ios::binary);
        std::string magic;
        in >> magic;
        CHECK(magic == "P6");
        // Zoom clamps / framing.
        float dist = viewer.Distance();
        viewer.Zoom(2.0f);
        CHECK_NEAR(viewer.Distance(), dist * 0.5f, 1e-4f);
        viewer.Frame();
        CHECK(viewer.Distance() > 0);
        // Map + terrain also view.
        PackBuilder builder;
        CookOptions options;
        CookReport report;
        std::string mapText = MakeRoomMap();
        CHECK(CookBytes("room.map",
                        std::vector<uint8_t>(mapText.begin(),
                                             mapText.end()),
                        options, builder, report, error));
        Pack pack;
        CHECK(pack.Open(builder.Build(), error));
        auto map = pack.LoadMap("room", error);
        ne::app::ModelViewer mapViewer;
        CHECK(map && mapViewer.LoadMap(*map, error));
        RgbaImage mapFrame = mapViewer.Render(vo);
        CHECK(mapFrame.Valid() && mapViewer.Stats().triangles > 0);
        TerrainCookData terrain;
        terrain.name = "isle";
        terrain.resolution = 5;
        terrain.sizeMeters = 100;
        terrain.heights.assign(25, 0.0f);
        terrain.heights[12] = 20.0f;
        ne::app::ModelViewer terrainViewer;
        CHECK(terrainViewer.LoadTerrain(terrain, error));
        CHECK(terrainViewer.Render(vo).Valid());
    }
    std::printf("[pipeline] bc/pack/cooker/viewer checks done\n");
}



// ---- protocol v4: map change + reconnect/resume -------------------
static void TestProtocolV4() {
    using namespace ne;
    CHECK(net::kProtocolVersion == 7);
    // Rotation entry seed suffix.
    {
        std::string name;
        uint32_t seed = 99;
        server::ParseMapEntry("miramar@4242", name, seed);
        CHECK(name == "miramar" && seed == 4242);
        server::ParseMapEntry("erangel", name, seed);
        CHECK(name == "erangel" && seed == 0);
        server::ParseMapEntry("vikendi@snowy", name, seed);
        CHECK(name == "vikendi" && seed != 0);
        server::ParseMapEntry("map_source/mp_lobby.map", name, seed);
        CHECK(name == "map_source/mp_lobby.map" && seed == 0);
    }

    // MapInfo wire roundtrip (runs even where UDP is blocked).
    {
        net::MapInfo in;
        in.generation = 9;
        in.name = "vikendi";
        in.terrain = true;
        in.terrainSeed = 1917;
        in.biome = 1;
        in.sizeMeters = 800.0f;
        net::BitWriter w;
        net::WriteMapInfo(w, in);
        net::BitReader r{w.data.data(), w.data.size()};
        net::MapInfo out;
        CHECK(net::ReadMapInfo(r, out) && out == in);
        net::BitReader short_{w.data.data(), 3};
        CHECK(!net::ReadMapInfo(short_, out));
        in.terrain = false; // authored: seed is forced to 0
        net::BitWriter w2;
        net::WriteMapInfo(w2, in);
        net::BitReader r2{w2.data.data(), w2.data.size()};
        CHECK(net::ReadMapInfo(r2, out) && out.terrainSeed == 0 &&
              out.name == "vikendi");
    }
    net::NetServer server;
    server.SetServerName("V4 Host");
    server.SetTimeoutSec(1.0f);
    server.SetResumeGraceSec(30.0f);
    // Opening map set before Start rides in ConnectAccept.
    uint32_t gen = server.SetMapInfo("erangel", true, 4242, 0,
                                     800.0f);
    CHECK(gen == 1 && server.CurrentMap().terrainSeed == 4242);
    std::string error;
    if (!server.Start(0, 8, error)) {
        std::printf("note: UDP loopback unavailable, protocol v4 "
                    "checks skipped (%s)\n", error.c_str());
        return;
    }
    auto tickBoth = [&](net::NetClient& c, int frames) {
        for (int i = 0; i < frames; ++i) {
            server.Tick(1.0f / 60, nullptr);
            c.Tick(1.0f / 60);
        }
    };
    auto connect = [&](net::NetClient& c, const char* name) {
        if (!c.Connect("127.0.0.1", server.Port(), name, error))
            return false;
        for (int i = 0; i < 240; ++i) {
            tickBoth(c, 1);
            if (c.State() == net::ClientState::Connected)
                return true;
            if (c.State() == net::ClientState::Failed) return false;
        }
        return false;
    };

    net::NetClient client;
    client.SetServerTimeoutSec(1.0f);
    if (!connect(client, "V4Guest")) {
        std::printf("note: UDP loopback unavailable, protocol v4 "
                    "client checks skipped\n");
        server.Stop();
        return;
    }
    // Initial map auto-load queue + resume token issued.
    net::MapInfo map;
    CHECK(client.PollMapChange(map));
    CHECK(map.generation == 1 && map.name == "erangel" &&
          map.terrain && map.terrainSeed == 4242);
    CHECK(client.CurrentMap() == map);
    CHECK(!client.PollMapChange(map));
    uint32_t playerId = client.LocalPlayerId();
    uint32_t token = client.ResumeToken();
    CHECK(playerId != 0 && token != 0);

    // Rotation: MapChange arrives once, ack stops the resends.
    gen = server.SetMapInfo("miramar", true, 7, 2, 1000.0f);
    CHECK(gen == 2);
    tickBoth(client, 30);
    CHECK(client.PollMapChange(map));
    CHECK(map.generation == 2 && map.name == "miramar" &&
          map.terrainSeed == 7 && map.biome == 2);
    CHECK(!client.PollMapChange(map)); // deduped resends
    tickBoth(client, 60);              // ack lands
    uint64_t sentAfterAck = server.Stats().mapChangesSent;
    tickBoth(client, 180);             // 3 s: no more resends
    CHECK(server.Stats().mapChangesSent == sentAfterAck);
    CHECK(client.Stats().mapChangesReceived == 2);

    // Drop + auto-reconnect/resume (server still holds the
    // session): same player id, rotated token, one player total,
    // and a map change made while away is delivered on resume.
    server.SetMapInfo("vikendi", true, 1917, 1, 800.0f);
    for (int i = 0; i < 90; ++i) client.Tick(1.0f / 60); // silence
    CHECK(client.IsReconnecting());
    for (int i = 0; i < 240 &&
                client.State() != net::ClientState::Connected;
         ++i)
        tickBoth(client, 1);
    CHECK(client.State() == net::ClientState::Connected);
    CHECK(client.LocalPlayerId() == playerId);
    CHECK(client.ResumeToken() != 0 &&
          client.ResumeToken() != token);
    CHECK(server.PlayerCount() == 1);
    CHECK(server.Stats().resumes >= 1);
    CHECK(client.PollMapChange(map));
    CHECK(map.generation == 3 && map.name == "vikendi" &&
          map.terrainSeed == 1917);

    // Detached resume: server times the player out (grace holds
    // the session), client auto-reconnects and reclaims it.
    token = client.ResumeToken();
    for (int i = 0; i < 150; ++i) server.Tick(1.0f / 60, nullptr);
    CHECK(server.PlayerCount() == 0);
    CHECK(server.DetachedCount() == 1);
    for (int i = 0; i < 90; ++i) client.Tick(1.0f / 60);
    CHECK(client.IsReconnecting());
    for (int i = 0; i < 240 &&
                client.State() != net::ClientState::Connected;
         ++i)
        tickBoth(client, 1);
    CHECK(client.State() == net::ClientState::Connected);
    CHECK(client.LocalPlayerId() == playerId);
    CHECK(client.ResumeToken() != token);
    CHECK(server.DetachedCount() == 0);
    CHECK(server.PlayerCount() == 1);
    CHECK(!client.PollMapChange(map)); // same generation, no reload

    // Kick is terminal: token cleared, no resume.
    server.KickPlayer(playerId, "testing");
    tickBoth(client, 60);
    CHECK(client.State() == net::ClientState::Disconnected);
    CHECK(client.ResumeToken() == 0);
    CHECK(!client.Reconnect(error));
    CHECK(server.DetachedCount() == 0);
    server.Stop();

    // Dedicated rotation drives MapChange incl. @seed entries.
    const char* banPath = "/tmp/ne_v4_bans.txt";
    const char* statsPath = "/tmp/ne_v4_stats.log";
    std::remove(banPath);
    std::remove(statsPath);
    server::DedicatedConfig cfg;
    cfg.name = "V4 Dedicated";
    cfg.port = 0;
    cfg.maxPlayers = 8;
    cfg.mapRotation = {"erangel@4242", "miramar"};
    cfg.mapDurationSec = 0;
    cfg.statsIntervalSec = 0;
    cfg.statsLogPath = statsPath;
    cfg.banFilePath = banPath;
    cfg.discovery.enabled = false;
    server::DedicatedServer srv;
    if (!srv.Start(cfg, error)) {
        std::printf("note: dedicated v4 start failed (%s)\n",
                    error.c_str());
        return;
    }
    CHECK(srv.CurrentMap() == "erangel");
    CHECK(srv.CurrentSeed() == 4242);
    net::NetClient guest;
    bool joined = guest.Connect("127.0.0.1", srv.Port(), "Guest",
                                error);
    for (int i = 0; joined && i < 240 &&
                guest.State() != net::ClientState::Connected;
         ++i) {
        srv.Tick(1.0f / 60);
        guest.Tick(1.0f / 60);
    }
    if (guest.State() == net::ClientState::Connected) {
        CHECK(guest.PollMapChange(map));
        CHECK(map.name == "erangel" && map.terrainSeed == 4242);
        std::string out;
        CHECK(srv.ExecuteCommand("map next", out));
        CHECK(srv.CurrentMap() == "miramar");
        CHECK(srv.CurrentSeed() == 2718); // preset seed
        for (int i = 0; i < 60; ++i) {
            srv.Tick(1.0f / 60);
            guest.Tick(1.0f / 60);
        }
        CHECK(guest.PollMapChange(map));
        CHECK(map.name == "miramar" && map.terrain &&
              map.terrainSeed == 2718 && map.biome == 2);
        uint32_t genBefore = map.generation;
        CHECK(srv.ExecuteCommand("restart", out));
        for (int i = 0; i < 60; ++i) {
            srv.Tick(1.0f / 60);
            guest.Tick(1.0f / 60);
        }
        CHECK(guest.PollMapChange(map));
        CHECK(map.name == "miramar" &&
              map.generation == genBefore + 1);
        guest.Disconnect();
    }
    srv.Stop();
    std::printf("[protocol-v4] map-change/resume checks done\n");
}

static void TestDedicatedServer() {
    using namespace ne;
    // Rotation parsing + config fallbacks/clamps.
    auto rotation = server::ParseMapRotation(
        " mp_lobby, erangel; miramar ,, sanhok ");
    CHECK(rotation.size() == 4 && rotation[0] == "mp_lobby" &&
          rotation[3] == "sanhok");
    CHECK(server::ParseMapRotation("").empty());
    {
        Config config;
        config.Set("net.port", "28000");
        config.Set("net.maxPlayers", "24");
        config.Set("net.serverName", "Fallback Name");
        config.Set("game.map", "map_source/mp_lobby.map");
        auto cfg = server::DedicatedConfig::FromConfig(config);
        CHECK(cfg.port == 28000 && cfg.maxPlayers == 24);
        CHECK(cfg.name == "Fallback Name");
        CHECK(cfg.mapRotation.size() == 1);
        config.Set("server.port", "0"); // 0 = fall back to net.port
        config.Set("server.maxPlayers", "999");
        config.Set("server.mapRotation", "alpha, beta");
        config.Set("server.mapDuration", "-5");
        cfg = server::DedicatedConfig::FromConfig(config);
        CHECK(cfg.port == 28000);
        CHECK(cfg.maxPlayers == net::kMaxPlayersCap);
        CHECK(cfg.mapRotation.size() == 2);
        CHECK(cfg.mapDurationSec == 0);
    }
    // Ban matching: ip or case-insensitive name.
    {
        server::BanEntry byName; byName.name = "Griefer";
        CHECK(byName.Matches("griefer", "10.0.0.9:1"));
        CHECK(!byName.Matches("friend", "10.0.0.9:1"));
        server::BanEntry byIp; byIp.ip = "10.0.0.9";
        CHECK(byIp.Matches("anyone", "10.0.0.9:27960"));
        CHECK(!byIp.Matches("anyone", "10.0.0.10:27960"));
    }

    const char* banPath = "/tmp/ne_dedicated_bans.txt";
    const char* statsPath = "/tmp/ne_dedicated_stats.log";
    std::remove(banPath);
    std::remove(statsPath);
    server::DedicatedConfig cfg;
    cfg.name = "Test Dedicated";
    cfg.port = 0; // ephemeral
    cfg.maxPlayers = 8;
    cfg.mapRotation = {"alpha", "beta"};
    cfg.mapDurationSec = 2.0;
    cfg.statsIntervalSec = 1.0;
    cfg.statsLogPath = statsPath;
    cfg.banFilePath = banPath;
    cfg.discovery.enabled = false; // no announcer port in tests

    server::DedicatedServer srv;
    std::string error, out;
    if (!srv.Start(cfg, error)) {
        std::printf("note: dedicated server start failed (%s), "
                    "integration checks skipped\n", error.c_str());
        return;
    }
    CHECK(srv.IsRunning() && srv.Port() != 0);
    CHECK(srv.CurrentMap() == "alpha" && srv.NextMap() == "beta");
    CHECK(srv.ExecuteCommand("help", out) &&
          out.find("kick") != std::string::npos);
    CHECK(srv.ExecuteCommand("status", out) &&
          out.find("alpha") != std::string::npos);
    CHECK(srv.ExecuteCommand("players", out) &&
          out.find("no players") != std::string::npos);
    CHECK(!srv.ExecuteCommand("frobnicate", out));
    CHECK(!srv.ExecuteCommand("kick nobody", out));
    // A .map that does not exist is rejected, current map kept.
    CHECK(!srv.ExecuteCommand("map no/such_map.map", out));
    CHECK(srv.CurrentMap() == "alpha");
    // Queued console lines run on Tick.
    srv.FeedConsoleLine("say hello from console");
    srv.Tick(1.0f / 60);

    auto tickBoth = [&](net::NetClient& client, int frames) {
        for (int i = 0; i < frames; ++i) {
            srv.Tick(1.0f / 60);
            client.Tick(1.0f / 60);
        }
    };
    auto connect = [&](net::NetClient& client, const char* name) {
        if (!client.Connect("127.0.0.1", srv.Port(), name, error))
            return false;
        for (int i = 0; i < 240; ++i) {
            tickBoth(client, 1);
            if (client.State() == net::ClientState::Connected)
                return true;
            if (client.State() == net::ClientState::Failed)
                return false;
        }
        return false;
    };

    net::NetClient guest;
    if (connect(guest, "Guest")) {
        CHECK(srv.Net().PlayerCount() == 1);
        CHECK(guest.ServerName() == "Test Dedicated");
        CHECK(srv.ExecuteCommand("players", out) &&
              out.find("Guest") != std::string::npos);
        CHECK(srv.ExecuteCommand("say welcome", out));
        tickBoth(guest, 30);
        // Kick by unique substring.
        CHECK(srv.ExecuteCommand("kick gue being rude", out));
        tickBoth(guest, 60);
        CHECK(srv.Net().PlayerCount() == 0);
        // Reconnect, then ban: kicked, persisted, rejoin rejected.
        net::NetClient guest2;
        CHECK(connect(guest2, "Guest"));
        CHECK(srv.ExecuteCommand("ban Guest cheating", out));
        tickBoth(guest2, 60);
        CHECK(srv.Net().PlayerCount() == 0);
        CHECK(srv.Bans().size() == 1);
        CHECK(srv.IsBanned("guest", "127.0.0.1:1"));
        CHECK(srv.IsBanned("someoneelse", "127.0.0.1:1")); // ip too
        {
            std::ifstream in(banPath);
            std::string contents((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
            CHECK(contents.find("Guest") != std::string::npos &&
                  contents.find("cheating") != std::string::npos);
        }
        net::NetClient guest3;
        bool joined = connect(guest3, "Guest");
        tickBoth(guest3, 60); // join event drained -> auto-kick
        CHECK(srv.Net().PlayerCount() == 0);
        CHECK(srv.StatsSnapshot().bannedJoinsRejected >= 1);
        (void)joined;
        // Unban lets them back in; ambiguous selector is refused.
        CHECK(srv.ExecuteCommand("unban Guest", out));
        CHECK(srv.Bans().empty());
        net::NetClient alphaOne, alphaTwo;
        if (connect(alphaOne, "AlphaOne") &&
            connect(alphaTwo, "AlphaTwo")) {
            CHECK(srv.Net().PlayerCount() == 2);
            CHECK(!srv.ExecuteCommand("kick alpha", out));
            CHECK(out.find("ambiguous") != std::string::npos);
            CHECK(srv.ExecuteCommand("kick AlphaOne", out));
            for (int i = 0; i < 60; ++i) {
                srv.Tick(1.0f / 60);
                alphaOne.Tick(1.0f / 60);
                alphaTwo.Tick(1.0f / 60);
            }
            CHECK(srv.Net().PlayerCount() == 1);
            alphaTwo.Disconnect();
            tickBoth(alphaTwo, 30);
        }
    } else {
        std::printf("note: UDP loopback unavailable, dedicated "
                    "client checks skipped\n");
    }

    // Map rotation timer + manual map/restart.
    CHECK(srv.ExecuteCommand("map beta", out));
    CHECK(srv.CurrentMap() == "beta" && srv.NextMap() == "alpha");
    CHECK(srv.ExecuteCommand("restart", out));
    CHECK(srv.MapElapsedSec() == 0);
    for (int i = 0; i < 150; ++i) srv.Tick(1.0f / 60); // > 2 s
    CHECK(srv.CurrentMap() == "alpha"); // auto-rotated beta -> alpha
    CHECK(srv.StatsSnapshot().mapChanges >= 2);
    CHECK(srv.StatsSnapshot().restarts >= 1);
    CHECK(srv.ExecuteCommand("map next", out));
    CHECK(srv.CurrentMap() == "beta");

    // Stats: line format + appended log file (interval + manual).
    CHECK(srv.ExecuteCommand("stats", out));
    CHECK(out.find("stats uptime=") == 0);
    CHECK(out.find("map=beta") != std::string::npos);
    CHECK(out.find("players=") != std::string::npos);
    {
        std::ifstream in(statsPath);
        std::string contents((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
        CHECK(contents.find("# NewEngine dedicated") == 0);
        CHECK(contents.find("stats uptime=") != std::string::npos);
    }
    // Offline ban by ip, listed, removed.
    CHECK(srv.ExecuteCommand("ban 203.0.113.7 spam", out));
    CHECK(srv.IsBanned("whoever", "203.0.113.7:27960"));
    CHECK(srv.ExecuteCommand("bans", out) &&
          out.find("203.0.113.7") != std::string::npos);
    CHECK(srv.ExecuteCommand("unban 203.0.113.7", out));
    CHECK(!srv.ExecuteCommand("unban 203.0.113.7", out));

    CHECK(srv.ExecuteCommand("quit", out));
    CHECK(srv.QuitRequested());
    srv.Stop();
    CHECK(!srv.IsRunning());
    std::printf("[dedicated] server/console/rotation/ban/stats "
                "checks done\n");
}

static void TestLocalizationAccessibility() {
    using namespace ne;
    namespace a11y = ne::accessibility;

    // --- String tables: complete, placeholder-consistent, UTF-8.
    CHECK(loc::ValidateTables().empty());
    for (int l = 0; l < int(loc::Language::Count); ++l) {
        loc::Localizer one;
        one.SetLanguage(loc::Language(l));
        for (int i = 0; i < int(loc::StringId::Count); ++i) {
            const std::string s = one.Get(loc::StringId(i));
            CHECK(!s.empty() && loc::Utf8Valid(s));
        }
    }
    CHECK(loc::ParseLanguage("ur-PK") == loc::Language::Urdu);
    CHECK(loc::ParseLanguage("ES_419") == loc::Language::Spanish);
    CHECK(loc::ParseLanguage("ar") == loc::Language::Arabic);
    CHECK(loc::ParseLanguage("xx") == loc::Language::English);
    CHECK(loc::IsRtl(loc::Language::Urdu) &&
          loc::IsRtl(loc::Language::Arabic) &&
          !loc::IsRtl(loc::Language::English) &&
          !loc::IsRtl(loc::Language::Spanish));

    loc::Localizer en, ur, es, ar;
    ur.SetLanguage(loc::Language::Urdu);
    es.SetLanguage(loc::Language::Spanish);
    ar.SetLanguage(loc::Language::Arabic);
    CHECK(en.Get(loc::StringId::Play) == "PLAY");
    CHECK(ur.Get(loc::StringId::Play) != "PLAY" &&
          loc::ContainsRtlScript(ur.Get(loc::StringId::Play)));
    CHECK(ar.Get(loc::StringId::Settings) !=
          en.Get(loc::StringId::Settings));
    CHECK(es.Get("lobby.play") == "JUGAR");
    CHECK(es.Get("no.such.key") == "no.such.key"); // visible fallback
    CHECK(en.Format(loc::StringId::AliveCount, "42") == "42 ALIVE");
    CHECK(en.Format(loc::StringId::Ammo, "30", "90") == "30 / 90");
    CHECK(ur.Format(loc::StringId::AliveCount, "42").find("42") !=
          std::string::npos);
    // Missing arg leaves the placeholder visible, never blank.
    CHECK(en.Format(loc::StringId::Ammo, "30") == "30 / {1}");

    // External table override + export round-trip.
    {
        loc::Localizer custom;
        std::string errors;
        const int applied = custom.LoadTable(
            loc::Language::English,
            "# comment\nlobby.play = GO\nbogus.key = x\nno equals\n",
            &errors);
        CHECK(applied == 1);
        CHECK(custom.Get(loc::StringId::Play) == "GO");
        CHECK(errors.find("bogus.key") != std::string::npos);
        loc::Localizer roundTrip;
        CHECK(roundTrip.LoadTable(loc::Language::Urdu,
                                  ur.ExportTable(loc::Language::Urdu)) ==
              int(loc::StringId::Count));
        roundTrip.SetLanguage(loc::Language::Urdu);
        CHECK(roundTrip.Get(loc::StringId::Quit) ==
              ur.Get(loc::StringId::Quit));
    }

    // --- RTL layout helpers.
    CHECK(loc::StartAlign(loc::Language::Urdu) ==
          engine::ui::TextAlign::Right);
    CHECK(loc::StartAlign(loc::Language::Spanish) ==
          engine::ui::TextAlign::Left);
    const engine::ui::Rect mirrored =
        loc::MirrorRectX({40, 10, 200, 50}, 1920);
    CHECK_NEAR(mirrored.x, 1680.0f, 1e-4f);
    CHECK(loc::MirrorAnchor(engine::ui::Anchor::TopLeft) ==
          engine::ui::Anchor::TopRight);
    CHECK(loc::MirrorAnchor(engine::ui::Anchor::Center) ==
          engine::ui::Anchor::Center);
    CHECK(loc::Utf8Valid("اردو") && !loc::Utf8Valid("\xC3\x28"));
    CHECK(!loc::ContainsRtlScript("PLAY"));

    // --- Colorblind: simulation collapses red/green for deutan,
    // correction separates them again, palettes stay distinct.
    {
        using engine::ui::Color;
        const Color red = Color::hex(0xE53935), green = Color::hex(0x43A047);
        auto dist = [](Color a, Color b) {
            const float dr = a.r - b.r, dg = a.g - b.g, db = a.b - b.b;
            return std::sqrt(dr * dr + dg * dg + db * db);
        };
        const Color simR = a11y::SimulateColorblind(
            a11y::ColorblindMode::Deuteranopia, red);
        const Color simG = a11y::SimulateColorblind(
            a11y::ColorblindMode::Deuteranopia, green);
        CHECK(dist(simR, simG) < dist(red, green));
        CHECK(dist(a11y::SimulateColorblind(a11y::ColorblindMode::Off, red),
                   red) < 1e-5f);
        const Color grey = a11y::SimulateColorblind(
            a11y::ColorblindMode::Achromatopsia, red);
        CHECK_NEAR(grey.r, grey.g, 1e-4f);
        CHECK_NEAR(grey.g, grey.b, 1e-4f);
        const Color corrR = a11y::CorrectColorblind(
            a11y::ColorblindMode::Deuteranopia, red);
        const Color corrG = a11y::CorrectColorblind(
            a11y::ColorblindMode::Deuteranopia, green);
        CHECK(dist(a11y::SimulateColorblind(
                       a11y::ColorblindMode::Deuteranopia, corrR),
                   a11y::SimulateColorblind(
                       a11y::ColorblindMode::Deuteranopia, corrG)) >
              dist(simR, simG));
        for (int m = 0; m < int(a11y::ColorblindMode::Count); ++m) {
            const auto pal = a11y::HudPaletteFor(a11y::ColorblindMode(m));
            CHECK(dist(pal.enemy, pal.teammate) > 0.25f);
        }
        CHECK(a11y::ParseColorblind("deutan") ==
              a11y::ColorblindMode::Deuteranopia);
        CHECK(std::string(a11y::ColorblindHlsl())
                  .find("ApplyColorblind") != std::string::npos);
    }

    // --- Subtitles: direction/distance, merging, priority, expiry.
    {
        a11y::SubtitleQueue q;
        // Gunshot to the right at 50 m (yaw 0: forward +X, right -Y).
        CHECK(q.Push(a11y::SoundCue::Gunshot, {0, 0, 0}, 0, {0, -50, 0},
                     false, 1.0f, 0.0));
        auto lines = q.Render(en);
        CHECK(lines.size() == 1 &&
              lines[0].find("gunshot") != std::string::npos &&
              lines[0].find("right") != std::string::npos &&
              lines[0].find("mid-distance") != std::string::npos);
        // Auto fire merges into one line with a repeat count.
        q.Push(a11y::SoundCue::Gunshot, {0, 0, 0}, 0, {0, -50, 0}, false,
               1.0f, 0.1);
        q.Push(a11y::SoundCue::Gunshot, {0, 0, 0}, 0, {0, -50, 0}, false,
               1.0f, 0.2);
        lines = q.Render(en);
        CHECK(lines.size() == 1 &&
              lines[0].find("x3") != std::string::npos);
        // Own routine noise is not captioned by default; hurt is.
        CHECK(!q.Push(a11y::SoundCue::Footstep, {0, 0, 0}, 0, {0, 0, 0},
                      true, 1.0f, 0.3));
        CHECK(q.Push(a11y::SoundCue::Hurt, {0, 0, 0}, 0, {0, 0, 0}, true,
                     1.0f, 0.3));
        // Inaudible + disabled captions are dropped.
        CHECK(!q.Push(a11y::SoundCue::Explosion, {0, 0, 0}, 0,
                      {500, 0, 0}, false, 0.01f, 0.3));
        q.settings.soundCaptions = false;
        CHECK(!q.Push(a11y::SoundCue::Explosion, {0, 0, 0}, 0, {10, 0, 0},
                      false, 1.0f, 0.3));
        q.settings.soundCaptions = true;
        // Bearing cardinals + expiry.
        CHECK(a11y::Bearing({0, 0, 0}, 0, {10, 0, 0}) ==
              a11y::Direction8::Front);
        CHECK(a11y::Bearing({0, 0, 0}, 0, {-10, 0, 0}) ==
              a11y::Direction8::Back);
        CHECK(a11y::Bearing({0, 0, 0}, 0, {0, 10, 0}) ==
              a11y::Direction8::Left);
        q.Tick(100.0);
        CHECK(q.Lines().empty());
        // Full queue: explosion evicts footsteps, not vice versa.
        q.settings.maxLines = 2;
        q.Push(a11y::SoundCue::BotFootstep, {0, 0, 0}, 0, {5, 0, 0},
               false, 1.0f, 0.0);
        q.Push(a11y::SoundCue::Reload, {0, 0, 0}, 0, {5, 0, 0}, false,
               1.0f, 0.0);
        CHECK(q.Push(a11y::SoundCue::Explosion, {0, 0, 0}, 0, {5, 0, 0},
                     false, 1.0f, 0.0));
        CHECK(q.Lines().size() == 2 &&
              q.Lines()[0].cue != a11y::SoundCue::BotFootstep);
        // Urdu caption renders localized.
        a11y::SubtitleQueue uq;
        uq.Push(a11y::SoundCue::Explosion, {0, 0, 0}, 0, {0, -5, 0},
                false, 1.0f, 0.0);
        CHECK(loc::ContainsRtlScript(uq.Render(ur)[0]));
    }

    // --- Remap: defaults mirror input.h, capture/conflict/reset,
    // serialize + Config round-trip, screen tree.
    {
        a11y::RemapState remap;
        CHECK(remap.bindings.size() == 22);
        CHECK(remap.Find("jump")->primary == "Space");
        CHECK(remap.Find("fire")->secondary == "Pad:RT");
        CHECK(remap.Validate().empty());
        CHECK(a11y::IsKnownKeyCode("Pad:DUp") &&
              !a11y::IsKnownKeyCode("Banana"));

        remap.BeginCapture("jump");
        CHECK(remap.Capture("Banana") ==
              a11y::CaptureResult::UnknownCode);
        CHECK(remap.Capturing()); // still waiting after a bad code
        CHECK(remap.Capture("Escape") == a11y::CaptureResult::Cancelled);
        CHECK(remap.Find("jump")->primary == "Space");

        // Swap policy: jump takes Shift, sprint takes Space.
        remap.BeginCapture("jump");
        CHECK(remap.Capture("Shift") == a11y::CaptureResult::Applied);
        CHECK(remap.Find("jump")->primary == "Shift");
        CHECK(remap.Find("sprint")->primary == "Space");
        // Reject policy leaves everything alone.
        remap.policy = a11y::ConflictPolicy::Reject;
        remap.BeginCapture("crouch");
        CHECK(remap.Capture("Shift") == a11y::CaptureResult::Conflict);
        CHECK(remap.Find("crouch")->primary == "Ctrl");
        remap.CancelCapture();
        // Steal policy unbinds the other action's slot.
        remap.policy = a11y::ConflictPolicy::Steal;
        remap.BeginCapture("crouch", 1);
        CHECK(remap.Capture("Pad:A") == a11y::CaptureResult::Applied);
        CHECK(remap.Find("jump")->secondary.empty());
        // Binding Escape to menu itself is allowed.
        remap.BeginCapture("menu");
        CHECK(remap.Capture("Escape") == a11y::CaptureResult::Applied);

        const std::string text = remap.Serialize();
        a11y::RemapState restored;
        int skipped = 0;
        CHECK(restored.Deserialize(text + "bind.nope=X|\n", &skipped) ==
              22);
        CHECK(skipped == 1);
        CHECK(restored.Find("jump")->primary == "Shift");
        ne::Config cfg;
        remap.Store(cfg);
        a11y::RemapState fromCfg;
        fromCfg.Load(cfg);
        CHECK(fromCfg.Find("crouch")->secondary == "Pad:A");
        cfg.Set("bind.jump", "Banana|");
        a11y::RemapState guarded;
        guarded.Load(cfg);
        CHECK(guarded.Find("jump")->primary == "Space"); // garbage kept out

        remap.ResetDefaults();
        CHECK(remap.Find("jump")->primary == "Space");
        remap.Unbind("jump", 0);
        remap.Unbind("jump", 1);
        CHECK(!remap.Validate().empty()); // essential unbound warns

        // Screen: rows for every action, capture prompt, click wiring.
        remap.ResetDefaults();
        std::string clicked;
        int clickedSlot = -1;
        auto screen = a11y::BuildRemapScreen(
            ur, remap,
            [&](const std::string& action, int slot) {
                clicked = action;
                clickedSlot = slot;
            },
            nullptr);
        CHECK(screen->find("remap_title") != nullptr);
        CHECK(screen->find("remap_voice_ptt_secondary") != nullptr);
        auto cell = screen->find("remap_jump_primary");
        CHECK(cell != nullptr && cell->text == "Space");
        if (cell && cell->onClick) cell->onClick(*cell);
        CHECK(clicked == "jump" && clickedSlot == 0);
        remap.BeginCapture("jump");
        auto capturing = a11y::BuildRemapScreen(ur, remap, nullptr,
                                                nullptr);
        CHECK(capturing->find("remap_jump_primary")->text ==
              ur.Get(loc::StringId::PressKey));
        screen->layoutTree({0, 0, 1920, 1080});
        CHECK(!screen->drawList().empty());
    }

    // --- Aim assist: pad-only, snap on ADS press, magnetism toward
    // the target, friction slowdown, teammate/invisible ignored.
    {
        a11y::AimAssistSettings assist;
        std::vector<a11y::AimTarget> targets(1);
        targets[0].position = {50, 3, 0}; // ~3.4 deg right of centre
        const float dt = 1.0f / 60.0f;
        auto mouse = a11y::ComputeAimAssist(
            a11y::InputDevice::MouseKeyboard, {0, 0, 0}, 0, 0, 0, 0,
            true, true, dt, targets, assist);
        CHECK(mouse.targetIndex == -1 && mouse.yawDeltaDeg == 0);
        auto snap = a11y::ComputeAimAssist(
            a11y::InputDevice::Gamepad, {0, 0, 0}, 0, 0, 0, 0, true,
            true, dt, targets, assist);
        CHECK(snap.snapped && snap.targetIndex == 0);
        CHECK(snap.yawDeltaDeg > 0 &&
              snap.yawDeltaDeg < 3.43f); // partial, not a hard lock
        CHECK(snap.stickScale < 1.0f);   // friction cone engaged
        // Magnetism: target is at +yaw (left of centre; right is
        // -yaw in this convention), so stick-left pulls toward it
        // and stick-right (away) is never fought.
        auto toward = a11y::ComputeAimAssist(
            a11y::InputDevice::Gamepad, {0, 0, 0}, 0, 0, -1, 0, true,
            false, dt, targets, assist);
        CHECK(toward.yawDeltaDeg > 0);
        auto away = a11y::ComputeAimAssist(
            a11y::InputDevice::Gamepad, {0, 0, 0}, 0, 0, 1, 0, true,
            false, dt, targets, assist);
        CHECK(away.yawDeltaDeg == 0);
        // No ADS hold -> no magnetism (hip fire stays manual).
        auto hip = a11y::ComputeAimAssist(
            a11y::InputDevice::Gamepad, {0, 0, 0}, 0, 0, -1, 0, false,
            false, dt, targets, assist);
        CHECK(hip.yawDeltaDeg == 0);
        // Teammate / occluded / out-of-cone targets are ignored.
        targets[0].hostile = false;
        CHECK(a11y::ComputeAimAssist(a11y::InputDevice::Gamepad,
                                     {0, 0, 0}, 0, 0, 0, 0, true, true,
                                     dt, targets, assist)
                  .targetIndex == -1);
        targets[0].hostile = true;
        targets[0].visible = false;
        CHECK(a11y::ComputeAimAssist(a11y::InputDevice::Gamepad,
                                     {0, 0, 0}, 0, 0, 0, 0, true, true,
                                     dt, targets, assist)
                  .targetIndex == -1);
        targets[0].visible = true;
        targets[0].position = {10, 40, 0}; // farFollow outside the cone
        auto wide = a11y::ComputeAimAssist(
            a11y::InputDevice::Gamepad, {0, 0, 0}, 0, 0, 1, 0, true,
            true, dt, targets, assist);
        CHECK(!wide.snapped && wide.yawDeltaDeg == 0 &&
              wide.stickScale == 1.0f);
        assist.enabled = false;
        targets[0].position = {50, 3, 0};
        CHECK(a11y::ComputeAimAssist(a11y::InputDevice::Gamepad,
                                     {0, 0, 0}, 0, 0, 0, 0, true, true,
                                     dt, targets, assist)
                  .targetIndex == -1);
    }

    // --- Settings persistence + accessibility screen.
    {
        a11y::AccessibilitySettings s;
        s.language = loc::Language::Urdu;
        s.colorblind = a11y::ColorblindMode::Tritanopia;
        s.subtitles.scale = 1.5f;
        s.aimAssist.strength = 0.25f;
        ne::Config cfg;
        s.Store(cfg);
        a11y::AccessibilitySettings loaded;
        loaded.Load(cfg);
        CHECK(loaded.language == loc::Language::Urdu);
        CHECK(loaded.colorblind == a11y::ColorblindMode::Tritanopia);
        CHECK_NEAR(loaded.subtitles.scale, 1.5f, 1e-4f);
        CHECK_NEAR(loaded.aimAssist.strength, 0.25f, 1e-4f);
        cfg.Set("a11y.subtitleScale", "99");
        loaded.Load(cfg);
        CHECK_NEAR(loaded.subtitles.scale, 1.75f, 1e-4f); // clamped

        std::string cycled;
        auto screen = a11y::BuildAccessibilityScreen(
            ur, s, [&](const std::string& id, int) { cycled = id; });
        CHECK(screen->find("a11y_colorblind_value") != nullptr);
        CHECK(screen->find("a11y_language_value")->text ==
              loc::LanguageNativeName(loc::Language::Urdu));
        auto remapBtn = screen->find("a11y_remap");
        CHECK(remapBtn != nullptr);
        if (remapBtn && remapBtn->onClick) remapBtn->onClick(*remapBtn);
        CHECK(cycled == "remap");
        screen->layoutTree({0, 0, 1920, 1080});
        CHECK(!screen->drawList().empty());
    }
    std::printf("[a11y] localization/accessibility checks done\n");
}

// Host wiring (app/a11y_wiring.h + lobby_app/map_app glue):
// language applied to lobby tree + HUD/session, colorblind palette
// + post correction matrix, subtitles from drained sound events,
// remap codes -> platform binding specs + capture, pad aim assist
// inside MapSession look (mouse/teammate/occluded get nothing).
static void TestA11yWiring() {
    using namespace ne::app;
    namespace a11y = ne::accessibility;
    namespace loc = ne::loc;
    using engine::ui::Color;

    // --- Bitmap-font folding: Spanish readable, RTL never blank.
    CHECK(FoldForBitmapFont("PLAY 123") == "PLAY 123");
    CHECK(FoldForBitmapFont("¡VICTORIA!") == "!VICTORIA!");
    CHECK(FoldForBitmapFont("ATRÁS") == "ATRAS");
    CHECK(FoldForBitmapFont("Escuadrón") == "Escuadron");
    {
        loc::Localizer ur;
        ur.SetLanguage(loc::Language::Urdu);
        const std::string folded =
            FoldForBitmapFont(ur.Get(loc::StringId::Play));
        CHECK(!folded.empty());
        CHECK(folded.find_first_not_of('?') == std::string::npos);
        // Subtitle middle dot folds to a dash the HUD font has.
        CHECK(FoldForBitmapFont("[gunshot \xC2\xB7 right]") ==
              "[gunshot - right]");
    }

    // --- Post correction matrix: identity off, daltonize on.
    {
        a11y::AccessibilitySettings s;
        PostColorblind post = MakePostColorblind(s);
        CHECK(post.strength == 0.0f);
        const Color red = Color::hex(0xE53935);
        CHECK(ApplyPostColorblind(post, red).r == red.r);
        s.colorblind = a11y::ColorblindMode::Deuteranopia;
        s.colorblindStrength = 1.0f;
        post = MakePostColorblind(s);
        CHECK(post.strength == 1.0f);
        auto dist = [](Color a, Color b) {
            const float dr = a.r - b.r, dg = a.g - b.g, db = a.b - b.b;
            return std::sqrt(dr * dr + dg * dg + db * db);
        };
        const Color green = Color::hex(0x43A047);
        const Color simR = a11y::SimulateColorblind(s.colorblind, red);
        const Color simG = a11y::SimulateColorblind(s.colorblind, green);
        const Color corrR = ApplyPostColorblind(post, red);
        const Color corrG = ApplyPostColorblind(post, green);
        // After correction + simulation, red/green separate more
        // than they did uncorrected (the point of the matrix).
        CHECK(dist(a11y::SimulateColorblind(s.colorblind, corrR),
                   a11y::SimulateColorblind(s.colorblind, corrG)) >
              dist(simR, simG));
        // Matrix form matches the CPU daltonize it linearises.
        const Color cpu = a11y::CorrectColorblind(s.colorblind, red);
        CHECK(dist(corrR, cpu) < 0.05f);
        s.colorblindStrength = 0.5f;
        CHECK(MakePostColorblind(s).strength == 0.5f);
    }

    // --- Remap codes -> binding specs (platform ordinals).
    {
        BindingSpec spec;
        CHECK(KeyCodeToSpec("W", spec) &&
              spec.kind == BindingKind::Key && spec.code == 1 + 22);
        CHECK(KeyCodeToSpec("Space", spec) && spec.code == 43);
        CHECK(KeyCodeToSpec("MouseLeft", spec) && spec.code == 68);
        CHECK(KeyCodeToSpec("Pad:A", spec) &&
              spec.kind == BindingKind::PadButton && spec.code == 0);
        CHECK(KeyCodeToSpec("Pad:Start", spec) && spec.code == 7);
        CHECK(KeyCodeToSpec("Pad:RT", spec) &&
              spec.kind == BindingKind::PadAxis && spec.code == 5 &&
              spec.sign == 1.0f);
        CHECK(KeyCodeToSpec("Pad:LY-", spec) && spec.code == 1 &&
              spec.sign == -1.0f);
        CHECK(!KeyCodeToSpec("", spec));
        CHECK(!KeyCodeToSpec("Bogus", spec));
        // Every default code translates and round-trips.
        int nonEmpty = 0;
        for (const auto& b : a11y::DefaultBindings())
            for (const std::string& code : {b.primary, b.secondary}) {
                if (code.empty()) continue;
                ++nonEmpty;
                CHECK(KeyCodeToSpec(code, spec));
                CHECK(SpecToKeyCode(spec) == code);
            }
        a11y::RemapState remap;
        CHECK(int(RemapSpecs(remap).size()) == nonEmpty);
        // A captured swap shows up in the specs the host applies:
        // jump W (was move_forward) swaps move_forward to Space.
        remap.BeginCapture("jump", 0);
        CHECK(remap.Capture("W") ==
              a11y::CaptureResult::Applied);
        bool jumpW = false, forwardSpace = false;
        for (const auto& [action, sp] : RemapSpecs(remap)) {
            if (action == "jump" && SpecToKeyCode(sp) == "W")
                jumpW = true;
            if (action == "move_forward" &&
                SpecToKeyCode(sp) == "Space")
                forwardSpace = true;
        }
        CHECK(jumpW && forwardSpace);
        // Unbound slot produces no spec (host clears the action).
        remap.Unbind("jump", 0);
        remap.Unbind("jump", 1);
        for (const auto& [action, sp] : RemapSpecs(remap))
            CHECK(action != "jump");
    }

    // --- Capture snapshot: edges only, Escape wins.
    {
        CaptureSnapshot snap;
        CHECK(CaptureCodeFromSnapshot(snap).empty());
        BindingSpec spec;
        KeyCodeToSpec("R", spec);
        snap.keyPressed[size_t(spec.code)] = true;
        CHECK(CaptureCodeFromSnapshot(snap) == "R");
        KeyCodeToSpec("Escape", spec);
        snap.keyPressed[size_t(spec.code)] = true;
        CHECK(CaptureCodeFromSnapshot(snap) == "Escape");
        snap = CaptureSnapshot{};
        snap.padPressed[0] = true; // Pad:A
        CHECK(CaptureCodeFromSnapshot(snap) == "Pad:A");
        snap = CaptureSnapshot{};
        snap.axes[5] = 0.9f; // RT crossing
        CHECK(CaptureCodeFromSnapshot(snap) == "Pad:RT");
        snap.prevAxes[5] = 0.9f; // held: no recapture
        CHECK(CaptureCodeFromSnapshot(snap).empty());
        snap = CaptureSnapshot{};
        snap.axes[0] = -0.95f; // left stick left
        CHECK(CaptureCodeFromSnapshot(snap) == "Pad:LX-");
        snap.axes[0] = -0.3f; // inside the gate
        CHECK(CaptureCodeFromSnapshot(snap).empty());
    }

    // --- A11yHost: cycle rows, config round-trip incl. binds.
    {
        A11yHost host;
        CHECK(host.Cycle("language", 1));
        CHECK(host.settings.language == loc::Language::Urdu);
        CHECK(host.loc.language == loc::Language::Urdu);
        CHECK(host.Cycle("language", -1));
        CHECK(host.settings.language == loc::Language::English);
        CHECK(host.Cycle("colorblind", 1));
        CHECK(host.settings.colorblind ==
              a11y::ColorblindMode::Protanopia);
        CHECK(host.Palette().enemy.r ==
              a11y::HudPaletteFor(a11y::ColorblindMode::Protanopia)
                  .enemy.r);
        CHECK(host.Cycle("subtitles", 1));
        CHECK(!host.settings.subtitles.enabled);
        CHECK(!host.subtitles.settings.enabled);
        for (int i = 0; i < 10; ++i) host.Cycle("subtitle_size", 1);
        CHECK_NEAR(host.settings.subtitles.scale, 1.75f, 1e-4f);
        for (int i = 0; i < 20; ++i) host.Cycle("aim_strength", -1);
        CHECK_NEAR(host.settings.aimAssist.strength, 0.0f, 1e-4f);
        CHECK(!host.Cycle("remap", 0)); // screen switch, not a value
        host.remap.BeginCapture("reload", 0);
        CHECK(host.remap.Capture("T") ==
              a11y::CaptureResult::Applied);
        CHECK(host.ActionKeyLabel("reload") == "T");
        ne::Config cfg;
        host.Store(cfg);
        A11yHost loaded;
        loaded.Load(cfg);
        CHECK(loaded.settings.colorblind ==
              a11y::ColorblindMode::Protanopia);
        CHECK(loaded.ActionKeyLabel("reload") == "T");
        CHECK(cfg.Get("ui.language") == "en");
        CHECK(cfg.Get("bind.reload").rfind("T|", 0) == 0);
    }

    // --- Lobby tree localization + RTL mirroring (cached tree,
    // language switches in place, counts preserved).
    {
        using namespace engine::ui;
        auto root = Node::make("lobby_root");
        auto col = Node::make("menu_column");
        col->anchor = Anchor::CenterRight;
        col->offset = {-48, 0};
        auto addBtn = [&](const char* id, const char* text) {
            auto n = Node::make(id);
            n->text = text;
            col->add(n);
            return n;
        };
        auto play = addBtn("play", "PLAY");
        auto inv = addBtn("inventory", "Inventory (3 new)");
        auto party = addBtn("party", "Party 2/4");
        auto settings = addBtn("settings", "Settings");
        auto quit = addBtn("quit", "Quit");
        auto ready = addBtn("member_ready", "READY");
        auto mode = addBtn("mode_Solo", "Solo");
        root->add(col);

        loc::Localizer es;
        es.SetLanguage(loc::Language::Spanish);
        bool mirrored = false;
        CHECK(LocalizeLobbyTree(*root, es, mirrored) >= 7);
        CHECK(play->text == "JUGAR");
        CHECK(inv->text == "INVENTARIO (3)");
        CHECK(party->text == "GRUPO 2/4");
        CHECK(settings->text == "AJUSTES");
        CHECK(quit->text == "SALIR");
        CHECK(ready->text == es.Get(loc::StringId::Ready));
        CHECK(mode->text == es.Get(loc::StringId::Solo));
        CHECK(!mirrored && col->anchor == Anchor::CenterRight);

        loc::Localizer ur;
        ur.SetLanguage(loc::Language::Urdu);
        LocalizeLobbyTree(*root, ur, mirrored);
        CHECK(play->text == ur.Get(loc::StringId::Play));
        CHECK(inv->text.find("(3)") != std::string::npos);
        CHECK(mirrored && col->anchor == Anchor::CenterLeft);
        CHECK_NEAR(col->offset.x, 48.0f, 1e-4f);

        loc::Localizer en;
        LocalizeLobbyTree(*root, en, mirrored);
        CHECK(play->text == "PLAY");
        CHECK(settings->text == "SETTINGS");
        CHECK(!mirrored && col->anchor == Anchor::CenterRight);
        CHECK_NEAR(col->offset.x, -48.0f, 1e-4f);
        // Searching state keeps its clock.
        play->text = "SEARCHING 0:03";
        LocalizeLobbyTree(*root, es, mirrored);
        CHECK(play->text.find("0:03") != std::string::npos);
        CHECK(play->text != "SEARCHING 0:03");
    }

    // --- MapSession: language/palette mirror, captions from sound
    // events, pad aim assist in look.
    {
        MapSession session;
        session.match.botCount = 0;
        session.match.squadBotCount = 0;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        A11yHost host;
        host.settings.language = loc::Language::Spanish;
        host.settings.colorblind =
            a11y::ColorblindMode::Deuteranopia;
        host.ApplySettings();
        session.ApplyAccessibility(host);
        CHECK(session.Loc().Get(loc::StringId::Play) == "JUGAR");
        CHECK(session.Palette().enemy.r ==
              a11y::HudPaletteFor(a11y::ColorblindMode::Deuteranopia)
                  .enemy.r);
        session.Spawn();

        // Captions: remote gunshot to the right is captioned in
        // Spanish with direction; own footstep is filtered.
        std::vector<SoundEvent> events;
        SoundEvent shot;
        shot.type = SoundEventType::Gunshot;
        shot.position = {0, -50, 0}; // right of yaw-0 listener
        shot.local = false;
        shot.volume = 1.0f;
        events.push_back(shot);
        SoundEvent step;
        step.type = SoundEventType::Footstep;
        step.position = session.player.s.position;
        step.local = true;
        step.volume = 0.8f;
        events.push_back(step);
        CHECK(session.CaptionSoundEvents(events) == 1);
        std::vector<std::string> lines = session.SubtitleLines();
        CHECK(lines.size() == 1);
        if (!lines.empty()) {
            CHECK(lines[0].find(session.Loc().Get(
                      loc::StringId::CueGunshot)) !=
                  std::string::npos);
            CHECK(lines[0].find(session.Loc().Get(
                      loc::StringId::DirRight)) !=
                  std::string::npos);
        }
        // Expiry through Tick (dt clamped to 0.1: 30 ticks > hold).
        MapInput idle;
        for (int i = 0; i < 30; ++i) session.Tick(idle, 0.1f);
        CHECK(session.SubtitleLines().empty());
        // Captions off in settings: nothing queued.
        host.settings.subtitles.soundCaptions = false;
        host.ApplySettings();
        session.ApplyAccessibility(host);
        CHECK(session.CaptionSoundEvents(events) == 0);
        host.settings.subtitles.soundCaptions = true;
        host.ApplySettings();
        session.ApplyAccessibility(host);

        // Aim assist: hostile bot 5 m ahead, slightly right.
        // Respawn with one real enemy bot (a hand-pushed bot is not
        // in the BR roster, so the match would end as a win and
        // post-match would suppress look), then teleport it.
        session.match.botCount = 1;
        session.Spawn();
        CHECK(!session.Bots().empty());
        if (session.Bots().empty()) return;
        session.Bots()[0].position = {5.0f, -0.5f, 0.0f};
        session.Bots()[0].alive = true;
        session.Bots()[0].isSquadmate = false;
        auto resetLook = [&]() {
            session.player.s.yawDeg = 0.0f;
            session.player.s.pitchDeg = 0.0f;
            session.Bots()[0].position = {5.0f, -0.5f, 0.0f};
            session.Bots()[0].alive = true;
            session.Bots()[0].downed = false;
            session.Bots()[0].isSquadmate = false;
            MapInput off;
            session.Tick(off, 1.0f / 60.0f); // padAds edge reset
            session.player.s.yawDeg = 0.0f;
            session.player.s.pitchDeg = 0.0f;
            session.Bots()[0].position = {5.0f, -0.5f, 0.0f};
        };
        // Mouse ADS frame: no assist, yaw is mouse-only.
        resetLook();
        MapInput mouse;
        mouse.usingGamepad = true;
        mouse.padAds = true;
        mouse.ads = true;
        mouse.lookDX = 10.0f;
        session.Tick(mouse, 1.0f / 60.0f);
        CHECK(session.LastAimAssist().targetIndex == -1);
        CHECK(!session.LastAimAssist().snapped);
        // Teammate: no assist.
        resetLook();
        session.Bots()[0].isSquadmate = true;
        MapInput pad;
        pad.usingGamepad = true;
        pad.padAds = true;
        pad.ads = true;
        session.Tick(pad, 1.0f / 60.0f);
        CHECK(session.LastAimAssist().targetIndex == -1);
        CHECK_NEAR(session.YawDeg(), 0.0f, 0.01f);
        // Occluded (behind the east wall): no assist.
        resetLook();
        session.Bots()[0].position = {20.0f, -2.0f, 0.0f};
        session.Tick(pad, 1.0f / 60.0f);
        CHECK(session.LastAimAssist().targetIndex == -1);
        // Pad ADS press: snap toward the bot (yaw goes negative,
        // part-way to the -5.7 degree bearing, never past it).
        resetLook();
        session.Tick(pad, 1.0f / 60.0f);
        CHECK(session.LastAimAssist().snapped);
        CHECK(session.LastAimAssist().targetIndex >= 0);
        CHECK(session.YawDeg() < -0.5f && session.YawDeg() > -5.7f);
        // Friction: stick held toward target while ADS slows look.
        MapInput stick = pad;
        stick.padLookX = 0.5f; // push right, toward the bot
        session.Tick(stick, 1.0f / 60.0f);
        CHECK(session.LastAimAssist().stickScale < 1.0f);
        // Assist disabled in settings: pad gets nothing.
        host.settings.aimAssist.enabled = false;
        host.ApplySettings();
        session.ApplyAccessibility(host);
        resetLook();
        session.Tick(pad, 1.0f / 60.0f);
        CHECK(session.LastAimAssist().targetIndex == -1);
        CHECK_NEAR(session.YawDeg(), 0.0f, 0.01f);
    }
    std::printf("[a11y] wiring checks done\n");
}



// ---- Font rendering + Arabic shaping --------------------------------
// Synthetic minimal TTF so parser/rasterizer checks run everywhere;
// real system fonts (when present) additionally prove Urdu/Arabic.
namespace {
struct TtfBuilder {
    std::vector<uint8_t> b;
    void U16(uint32_t v) { b.push_back(uint8_t(v >> 8)); b.push_back(uint8_t(v)); }
    void I16(int v) { U16(uint32_t(uint16_t(int16_t(v)))); }
    void U32(uint32_t v) { U16(v >> 16); U16(v); }
    void Tag(const char* t) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(t[i])); }
    void Pad4() { while (b.size() % 4) b.push_back(0); }
    void SetU32(size_t at, uint32_t v) {
        b[at] = uint8_t(v >> 24); b[at + 1] = uint8_t(v >> 16);
        b[at + 2] = uint8_t(v >> 8); b[at + 3] = uint8_t(v);
    }
};
// Glyphs: 0 .notdef box, 1 space, 2 'A' box+counter, 3 'B' composite
// (A scaled 0.5, shifted +100), 4 'C' quadratic arch. upem 1000.
std::vector<uint8_t> MakeTestFont() {
    auto simpleGlyph = [](std::vector<std::vector<std::pair<int, int>>> contours,
                          std::vector<std::vector<bool>> onCurve) {
        TtfBuilder g;
        int xMin = 100000, yMin = 100000, xMax = -100000, yMax = -100000;
        int total = 0;
        for (auto& c : contours) {
            total += int(c.size());
            for (auto& p : c) {
                xMin = std::min(xMin, p.first); xMax = std::max(xMax, p.first);
                yMin = std::min(yMin, p.second); yMax = std::max(yMax, p.second);
            }
        }
        g.I16(int(contours.size())); g.I16(xMin); g.I16(yMin);
        g.I16(xMax); g.I16(yMax);
        int end = -1;
        for (auto& c : contours) { end += int(c.size()); g.U16(end); }
        g.U16(0); // no instructions
        for (size_t c = 0; c < contours.size(); ++c)
            for (size_t i = 0; i < contours[c].size(); ++i)
                g.b.push_back(onCurve[c][i] ? 0x01 : 0x00);
        int px = 0;
        for (auto& c : contours) for (auto& p : c) { g.I16(p.first - px); px = p.first; }
        int py = 0;
        for (auto& c : contours) for (auto& p : c) { g.I16(p.second - py); py = p.second; }
        (void)total;
        g.Pad4();
        return g.b;
    };
    std::vector<std::vector<uint8_t>> glyphs;
    glyphs.push_back(simpleGlyph({{{0, 0}, {500, 0}, {500, 700}, {0, 700}}},
                                 {{true, true, true, true}}));
    glyphs.push_back({}); // space
    glyphs.push_back(simpleGlyph(
        {{{0, 0}, {600, 0}, {600, 700}, {0, 700}},
         {{200, 200}, {200, 500}, {400, 500}, {400, 200}}},
        {{true, true, true, true}, {true, true, true, true}}));
    { // composite B
        TtfBuilder g;
        g.I16(-1); g.I16(100); g.I16(0); g.I16(400); g.I16(350);
        g.U16(0x0002 | 0x0008); // ARGS_ARE_XY | WE_HAVE_A_SCALE
        g.U16(2);               // component = A
        g.b.push_back(100); g.b.push_back(0); // dx, dy (int8)
        g.I16(8192);            // scale 0.5 in F2DOT14
        g.Pad4();
        glyphs.push_back(g.b);
    }
    glyphs.push_back(simpleGlyph(
        {{{0, 0}, {300, 1000}, {600, 0}, {300, 200}}},
        {{true, false, true, true}}));

    std::vector<std::pair<const char*, std::vector<uint8_t>>> tables;
    { TtfBuilder t; t.b.assign(54, 0);
      t.b[19] = 0xE8; t.b[18] = 0x03; // unitsPerEm 1000 at +18
      t.b[51] = 1;                    // indexToLocFormat=1 (long) at +50
      tables.push_back({"head", t.b}); }
    { TtfBuilder t; t.b.assign(32, 0); t.b[5] = 5; // numGlyphs
      tables.push_back({"maxp", t.b}); }
    { TtfBuilder t; t.b.assign(36, 0);
      t.b[4] = 0x03; t.b[5] = 0x20;   // ascent 800
      t.b[6] = 0xFF; t.b[7] = 0x38;   // descent -200
      t.b[35] = 5;                    // numHMetrics
      tables.push_back({"hhea", t.b}); }
    { TtfBuilder t;
      for (int adv : {500, 250, 700, 800, 650}) { t.U16(adv); t.I16(0); }
      tables.push_back({"hmtx", t.b}); }
    { TtfBuilder t; uint32_t off = 0;
      for (auto& g : glyphs) { t.U32(off); off += uint32_t(g.size()); }
      t.U32(off);
      tables.push_back({"loca", t.b}); }
    { TtfBuilder t;
      for (auto& g : glyphs) t.b.insert(t.b.end(), g.begin(), g.end());
      tables.push_back({"glyf", t.b}); }
    { TtfBuilder t; // cmap format 4: space->1, A..C->2..4, terminator
      t.U16(0); t.U16(1); t.U16(3); t.U16(1); t.U32(12);
      t.U16(4); t.U16(16 + 8 * 3); t.U16(0); // format, length, language
      t.U16(6); t.U16(4); t.U16(1); t.U16(0); // segCountX2, search params
      for (int e : {32, 67, 0xFFFF}) t.U16(e); // endCodes
      t.U16(0);                                 // reservedPad
      for (int s : {32, 65, 0xFFFF}) t.U16(s); // startCodes
      t.I16(1 - 32); t.I16(2 - 65); t.I16(1);   // idDeltas
      for (int i = 0; i < 3; ++i) t.U16(0);     // idRangeOffsets
      tables.push_back({"cmap", t.b}); }
    { TtfBuilder t; // kern: A,B -> -50
      t.U16(0); t.U16(1); t.U16(0); t.U16(20); t.b.push_back(0); t.b.push_back(1);
      t.U16(1); t.U16(6); t.U16(0); t.U16(0); // nPairs, search params
      t.U16(2); t.U16(3); t.I16(-50);
      tables.push_back({"kern", t.b}); }
    { TtfBuilder t; // name: platform 3, id 1, "TestFont" UTF-16BE
      t.U16(0); t.U16(1); t.U16(18);
      t.U16(3); t.U16(1); t.U16(0x409); t.U16(1); t.U16(16); t.U16(0);
      for (char c : std::string("TestFont")) { t.b.push_back(0); t.b.push_back(uint8_t(c)); }
      tables.push_back({"name", t.b}); }

    TtfBuilder font;
    font.U32(0x00010000);
    font.U16(uint32_t(tables.size()));
    font.U16(0); font.U16(0); font.U16(0);
    const size_t dirAt = font.b.size();
    for (auto& t : tables) { font.Tag(t.first); font.U32(0); font.U32(0); font.U32(0); }
    for (size_t i = 0; i < tables.size(); ++i) {
        font.Pad4();
        const uint32_t off = uint32_t(font.b.size());
        font.b.insert(font.b.end(), tables[i].second.begin(), tables[i].second.end());
        font.SetU32(dirAt + i * 16 + 8, off);
        font.SetU32(dirAt + i * 16 + 12, uint32_t(tables[i].second.size()));
    }
    return font.b;
}
} // namespace

static void TestArabicShaping() {
    using namespace ne::font;
    // UTF-8 robustness.
    CHECK(DecodeUtf8("A\xFF\xC3").size() == 3);
    CHECK(DecodeUtf8("A\xFF\xC3")[1] == kReplacement);
    CHECK(EncodeUtf8(DecodeUtf8("کھیلیں")) == "کھیلیں");
    // Joining types.
    CHECK(GetJoiningType(0x0628) == JoiningType::DualJoining);   // beh
    CHECK(GetJoiningType(0x0627) == JoiningType::RightJoining);  // alef
    CHECK(GetJoiningType(0x0621) == JoiningType::NonJoining);    // hamza
    CHECK(GetJoiningType(0x064E) == JoiningType::Transparent);   // fatha
    CHECK(GetJoiningType(0x200D) == JoiningType::JoinCausing);   // ZWJ
    CHECK(GetJoiningType(0x06D2) == JoiningType::RightJoining);  // ے
    PresentationForms forms;
    CHECK(GetPresentationForms(0x0679, forms) && forms.initial == 0xFB68); // ٹ
    CHECK(GetPresentationForms(0x06D2, forms) && forms.final == 0xFBAF &&
          forms.initial == 0);
    // سلام: seen-initial, lam-alef ligature (final), meem isolated
    // (alef does not join forward). Visual order reverses the run.
    auto salaam = ShapeTextUtf8("سلام");
    CHECK(salaam.size() == 3);
    if (salaam.size() == 3) {
        CHECK(salaam[0].shaped == 0xFEE1); // meem isolated, leftmost
        CHECK(salaam[1].shaped == 0xFEFC); // lam-alef final
        CHECK(salaam[2].shaped == 0xFEB3); // seen initial, rightmost
        CHECK(salaam[2].form == JoiningForm::Initial);
    }
    // کھیلیں (Urdu "play"): keheh initial ... noon-ghunna final.
    auto khelain = ShapeTextUtf8("کھیلیں");
    CHECK(khelain.size() == 6);
    if (khelain.size() == 6) {
        CHECK(khelain.front().shaped == 0xFB9F); // ں final
        CHECK(khelain.back().shaped == 0xFB90);  // ک initial
        bool medialHeh = false;
        for (auto& s : khelain) medialHeh |= s.shaped == 0xFBAD; // ھ medial
        CHECK(medialHeh);
    }
    // Right-joining letters break the chain: داد all isolated.
    auto daad = ShapeArabic(DecodeUtf8("داد"));
    CHECK(daad.size() == 3);
    for (auto& s : daad) CHECK(s.form == JoiningForm::Isolated);
    // ZWNJ breaks, ZWJ forces, vowel marks are transparent.
    auto zwnj = ShapeArabic({0x0628, 0x200C, 0x0628});
    CHECK(zwnj[0].form == JoiningForm::Isolated && zwnj[1].shaped == 0 &&
          zwnj[2].form == JoiningForm::Isolated);
    auto zwj = ShapeArabic({0x0628, 0x200D, 0x0628});
    CHECK(zwj[0].form == JoiningForm::Initial &&
          zwj[2].form == JoiningForm::Final);
    auto marked = ShapeArabic({0x0628, 0x064E, 0x0628});
    CHECK(marked[0].form == JoiningForm::Initial &&
          marked[2].form == JoiningForm::Final);
    // Lam-alef alone vs after a joining letter.
    CHECK(ShapeArabic({0x0644, 0x0627})[0].shaped == 0xFEFB);
    auto bla = ShapeArabic({0x0628, 0x0644, 0x0627});
    CHECK(bla.size() == 2 && bla[1].shaped == 0xFEFC);
    // Bidi basics: LTR paragraph keeps run order, RTL run reversed;
    // numbers stay left-to-right inside RTL text.
    auto mixed = ShapeTextUtf8("PLAY کھیلیں 100");
    CHECK(mixed.size() == 15);
    if (mixed.size() == 15) {
        CHECK(mixed[0].shaped == 'P' && mixed[5].shaped == 0xFB9F &&
              mixed[12].shaped == '1' && mixed[14].shaped == '0');
    }
    auto rtlNum = ShapeTextUtf8("سلام 100");
    CHECK(!rtlNum.empty() && rtlNum[0].shaped == '1');
    CHECK(!rtlNum.empty() && rtlNum.back().shaped == 0xFEB3);
    std::printf("[font] arabic shaping checks done\n");
}

static void TestFontRendering() {
    using namespace ne::font;
    Font font;
    std::string error;
    CHECK(font.LoadFromMemory(MakeTestFont(), &error));
    if (!font.valid()) std::printf("  test font error: %s\n", error.c_str());
    CHECK(font.familyName() == "TestFont");
    CHECK(font.unitsPerEm() == 1000 && font.numGlyphs() == 5);
    CHECK(font.GlyphId('A') == 2 && font.GlyphId(' ') == 1);
    CHECK(font.GlyphId(0x0628) == 0); // missing -> .notdef
    CHECK_NEAR(font.Advance(2), 700, 0.01f);
    CHECK_NEAR(font.Kerning(2, 3), -50, 0.01f);
    CHECK_NEAR(font.ascent(), 800, 0.01f);
    // Outlines: A has outer + counter; composite B is scaled/shifted;
    // C flattens its quadratic into several segments.
    std::vector<Contour> outline;
    CHECK(font.GetOutline(2, outline) && outline.size() == 2);
    std::vector<std::vector<Point>> polys;
    CHECK(font.GetPolygons(3, 2.0f, polys) && polys.size() == 2);
    float maxX = 0;
    for (auto& p : polys) for (auto& pt : p) maxX = std::max(maxX, pt.x);
    CHECK_NEAR(maxX, 400, 0.01f); // 600*0.5 + 100
    CHECK(font.GetPolygons(4, 2.0f, polys) && polys.size() == 1 &&
          polys[0].size() > 6);
    // Coverage raster: stem solid, counter empty, edges anti-aliased.
    GlyphBitmap cov = RasterizeCoverage(font, 2, 100.0f);
    CHECK(cov.w >= 60 && cov.h >= 70);
    auto covAt = [&](float fx, float fy) {
        int x = int(fx * cov.w), y = int(fy * cov.h);
        return cov.pixels[size_t(y) * cov.w + x];
    };
    CHECK(covAt(0.1f, 0.5f) > 200);  // left stem
    CHECK(covAt(0.5f, 0.5f) < 55);   // counter hole
    // SDF: farFollow outside 0, deep inside high, edge band crosses ~128.
    GlyphBitmap sdf = RasterizeSdf(font, 2, 100.0f, 8);
    CHECK(sdf.pixels[0] == 0);
    int sdfMax = 0;
    bool edgeBand = false;
    for (uint8_t v : sdf.pixels) {
        sdfMax = std::max(sdfMax, int(v));
        edgeBand |= v > 100 && v < 156;
    }
    CHECK(sdfMax > 200 && edgeBand);
    CHECK(SdfAlpha(255) > 0.99f && SdfAlpha(0) < 0.01f);
    // Rejections are clean errors, not crashes.
    Font bad;
    CHECK(!bad.LoadFromMemory({1, 2, 3}, &error) && !error.empty());
    std::vector<uint8_t> otf(64, 0);
    std::memcpy(otf.data(), "OTTO", 4);
    CHECK(!bad.LoadFromMemory(otf, &error));
    CHECK(error.find("CFF") != std::string::npos);

    // Atlas + layout on the synthetic font.
    TextRenderer renderer;
    CHECK(renderer.fonts.AddFont(std::move(font)) == 0);
    const uint64_t version0 = renderer.atlas.version();
    TextStyle style;
    style.fontSize = 100;
    TextLayout layout = renderer.Layout("AB A", style);
    CHECK(layout.quads.size() == 3); // space emits no quad
    // (700 + 800 + 250 + 700 - 50 kern) / 1000 * 100 = 240
    CHECK_NEAR(layout.width, 240, 0.5f);
    CHECK_NEAR(renderer.MeasureWidth("AB A", 100), 240, 0.5f);
    CHECK(renderer.atlas.version() > version0);
    const uint64_t version1 = renderer.atlas.version();
    renderer.Layout("AB A", style); // cached: no re-rasterize
    CHECK(renderer.atlas.version() == version1);
    for (const TextQuad& q : layout.quads)
        CHECK(q.u0 >= 0 && q.u1 <= 1 && q.v0 >= 0 && q.v1 <= 1 && q.w > 0);
    // Wrap + alignment + ellipsis fit.
    style.maxWidth = 150;
    style.wrap = true;
    CHECK(renderer.Layout("AB AB AB", style).lineCount >= 2);
    style.wrap = false;
    style.align = engine::ui::TextAlign::Right;
    TextLayout right = renderer.Layout("A", style);
    CHECK(!right.quads.empty() && right.quads[0].x > 50);
    CHECK(renderer.FitText("ABABABAB", 100, 100).size() < 8);
    // Software SDF render has ink where the glyph is, none in counter.
    GrayBitmap gray = RenderTextGray(renderer, "A", 100);
    int ink = 0;
    for (uint8_t v : gray.pixels) ink += v > 128;
    CHECK(ink > 500);

    // Real fonts when the machine has them: Urdu must shape, lay out
    // and rasterize through the fallback chain.
    TextRenderer real;
    std::string log;
    const int loaded = real.fonts.LoadSystemFonts(&log);
    if (loaded == 0) {
        std::printf("[font] no system fonts, real-font checks skipped\n");
    } else {
        real.PrebakeCommon();
        CHECK(real.atlas.glyphCount() > 100);
        CHECK(real.MeasureWidth("PLAY", 32) > 40);
        CHECK(real.MeasureWidth("کھیلیں", 32) > 20);
        TextStyle urdu;
        urdu.fontSize = 32;
        TextLayout urduLayout = real.Layout("کھیلیں", urdu);
        CHECK(urduLayout.quads.size() == 6);
        // Every quad is a presentation form (connected script), not
        // the disconnected base codepoints.
        for (const TextQuad& q : urduLayout.quads)
            CHECK(q.codepoint >= 0xFB50);
        GrayBitmap urduGray = RenderTextGray(real, "کھیلیں سلام", 48);
        int urduInk = 0;
        for (uint8_t v : urduGray.pixels) urduInk += v > 128;
        CHECK(urduInk > 200);
        // UI/HUD integration: draw list -> SDF quads with the
        // renderer, bitmap quads without it.
        engine::ui::DrawList list;
        engine::ui::DrawCommand text;
        text.kind = engine::ui::DrawCommand::Kind::Text;
        text.rect = {0, 0, 400, 60};
        text.text = "کھیلیں PLAY";
        text.fontSize = 36;
        list.push_back(text);
        auto sdfQuads = ne::app::DrawListToQuads(list, 800, 600, &real);
        int sdfCount = 0;
        for (const auto& q : sdfQuads) {
            sdfCount += q.sdf;
            if (q.sdf) CHECK(q.uv[0] >= 0 && q.uv[2] <= 1 && q.w > 0);
        }
        CHECK(sdfCount >= 10);
        auto bitmapQuads = ne::app::DrawListToQuads(list, 800, 600, nullptr);
        for (const auto& q : bitmapQuads) CHECK(!q.sdf);
        std::printf("[font] real fonts: %d loaded, atlas %dx%d %zu glyphs\n",
                    loaded, real.atlas.width(), real.atlas.height(),
                    real.atlas.glyphCount());
    }
    std::printf("[font] rendering checks done\n");
}

static void TestMods() {
    using namespace ne::mods;
    namespace fs = std::filesystem;
    // Version + sandbox predicates.
    Version v;
    CHECK(Version::Parse("1.2.3", v) && v.major == 1 && v.patch == 3);
    CHECK(Version::Parse("2", v) && v.minor == 0);
    CHECK(!Version::Parse("1.x", v));
    CHECK(!Version::Parse("-1.0", v));
    CHECK(Version({1, 2, 0}).Compare(Version({1, 10, 0})) < 0);
    CHECK(IsSafeRelativePath("maps/range.map"));
    CHECK(!IsSafeRelativePath("../outside.map"));
    CHECK(!IsSafeRelativePath("maps/../../outside.map"));
    CHECK(!IsSafeRelativePath("/etc/passwd"));
    CHECK(!IsSafeRelativePath("C:\\windows\\x.map"));
    CHECK(!IsSafeRelativePath("maps//x.map"));
    CHECK(IsExecutableFileName("evil.dll"));
    CHECK(IsExecutableFileName("run.PS1"));
    CHECK(!IsExecutableFileName("hat.cosmeticdef"));
    CHECK(IsValidModId("my_mod-2"));
    CHECK(!IsValidModId("My Mod"));
    CHECK(IsNamespacedId("alpha.hat", "alpha"));
    CHECK(!IsNamespacedId("hat", "alpha"));
    CHECK(!IsNamespacedId("beta.hat", "alpha"));
    CHECK(BaseWeaponCatalogId("base.ar416") == 0);
    CHECK(BaseWeaponCatalogId("alpha.gun") == -1);

    const fs::path root = "/tmp/ne_mods_test";
    fs::remove_all(root);
    auto write = [&](const fs::path& path, const std::string& text) {
        fs::create_directories(path.parent_path());
        std::ofstream out(path);
        out << text;
    };
    auto manifest = [](const std::string& id,
                       const std::string& extra = "") {
        return "id=" + id + "\nname=" + id + " pack\nversion=1.2.0\n"
               "author=Tester\napi=1\n" + extra;
    };
    // alpha: map + weapon override + cosmetic.
    write(root / "alpha/mod.txt", manifest("alpha"));
    write(root / "alpha/maps/hills.mapdef",
          "id=alpha.hills\nname=Alpha Hills\nbiome=snow\nseed=42\n"
          "sizeMeters=600\ntowns=2\nrecommendedPlayers=24\n");
    write(root / "alpha/weapons/tuned.weapondef",
          "id=alpha.tuned\nreplaces=base.ar416\nname=Tuned AR\n"
          "class=ar\ndamage=25\nrpm=700\nmagSize=40\n");
    write(root / "alpha/cosmetics/cap.cosmeticdef",
          "id=alpha.cap\nname=Alpha Cap\nslot=head\nrarity=rare\n"
          "color=112233\naccentColor=445566\nstyle=0\n");
    // beta: depends on alpha (priority would load it first),
    // overrides alpha's cosmetic.
    write(root / "beta/mod.txt",
          manifest("beta", "priority=-100\ndepends=alpha>=1.0.0\n"));
    write(root / "beta/cosmetics/cap.cosmeticdef",
          "id=beta.cap\nreplaces=alpha.cap\nname=Beta Cap\n"
          "slot=head\nrarity=epic\ncolor=aabbcc\nstyle=3\n");
    // gamma conflicts with beta and loads later: loses.
    write(root / "gamma/mod.txt",
          manifest("gamma", "priority=100\nconflicts=beta\n"));
    // delta: missing dependency. cyc_*: dependency cycle.
    write(root / "delta/mod.txt",
          manifest("delta", "depends=ghost_mod\n"));
    write(root / "cyc_a/mod.txt", manifest("cyc_a", "depends=cyc_b\n"));
    write(root / "cyc_b/mod.txt", manifest("cyc_b", "depends=cyc_a\n"));
    // evil: executable in folder invalidates the whole mod.
    write(root / "evil/mod.txt", manifest("evil"));
    write(root / "evil/payload.dll", "MZ");
    // future: api too new.
    write(root / "future/mod.txt",
          "id=future\nname=Future\nversion=1.0.0\napi=2\n");
    // dup_a/dup_b claim the same id.
    write(root / "dup_a/mod.txt", manifest("dup"));
    write(root / "dup_b/mod.txt", manifest("dup"));
    // sloppy: bad defs are skipped, good def still loads.
    write(root / "sloppy/mod.txt", manifest("sloppy"));
    write(root / "sloppy/maps/escape.mapdef",
          "id=sloppy.escape\nname=Escape\nauthored=1\n"
          "mapFile=../outside.map\n");
    write(root / "sloppy/weapons/cheat.weapondef",
          "id=sloppy.cheat\nname=Cheat Gun\ndamage=99999\n");
    write(root / "sloppy/cosmetics/plain.cosmeticdef",
          "id=plain_hat\nname=Plain\nslot=head\n");
    write(root / "sloppy/cosmetics/paid.cosmeticdef",
          "id=sloppy.paid\nname=Paid\nslot=head\nprice=100\n"
          "currency=gcoin\n");
    write(root / "sloppy/cosmetics/good.cosmeticdef",
          "id=sloppy.good\nname=Good Hat\nslot=head\ncolor=00ff00\n");
    // authored: real .map inside the mod.
    write(root / "authored/mod.txt", manifest("authored"));
    write(root / "authored/maps/range.map", "// dummy map\n");
    write(root / "authored/maps/range.mapdef",
          "id=authored.range\nname=Mod Range\nauthored=1\n"
          "mapFile=maps/range.map\n");

    ModManager manager;
    manager.Scan(root.string());
    const ModInfo* alpha = manager.Find("alpha");
    const ModInfo* beta = manager.Find("beta");
    CHECK(alpha && alpha->Loaded());
    CHECK(beta && beta->Loaded());
    // Dependency loads first despite beta's lower priority.
    CHECK(alpha && beta && alpha->loadIndex < beta->loadIndex);
    CHECK(manager.Find("gamma") &&
          manager.Find("gamma")->status == ModStatus::Conflict);
    CHECK(manager.Find("delta") &&
          manager.Find("delta")->status ==
              ModStatus::MissingDependency);
    CHECK(manager.Find("cyc_a") &&
          manager.Find("cyc_a")->status ==
              ModStatus::DependencyCycle);
    CHECK(manager.Find("cyc_b") &&
          manager.Find("cyc_b")->status ==
              ModStatus::DependencyCycle);
    CHECK(manager.Find("evil") &&
          manager.Find("evil")->status == ModStatus::Invalid);
    CHECK(manager.Find("future") &&
          manager.Find("future")->status ==
              ModStatus::IncompatibleApi);
    int dupLoaded = 0, dupRejected = 0;
    for (const ModInfo& mod : manager.mods())
        if (mod.manifest.id == "dup") {
            dupLoaded += mod.Loaded() ? 1 : 0;
            dupRejected +=
                mod.status == ModStatus::DuplicateId ? 1 : 0;
        }
    CHECK(dupLoaded == 1 && dupRejected == 1);
    const ModInfo* sloppy = manager.Find("sloppy");
    CHECK(sloppy && sloppy->Loaded() && sloppy->HasErrors());
    CHECK(sloppy && sloppy->mapCount == 0 &&
          sloppy->weaponCount == 0 && sloppy->cosmeticCount == 1);
    // Merged content: beta's cosmetic wins by load order.
    const ModCosmeticDef* cap = manager.content().FindCosmetic("alpha.cap");
    CHECK(cap && cap->item.name == "Beta Cap" &&
          cap->sourceMod == "beta");
    CHECK(!manager.content().overrides.empty());
    const ModMapDef* hills = manager.content().FindMap("alpha.hills");
    CHECK(hills && hills->biome == ne::game::BiomeKind::Snow &&
          hills->seed == 42 && !hills->authored);
    const ModMapDef* range =
        manager.content().FindMap("authored.range");
    CHECK(range && range->authored &&
          range->resolvedMapPath.find("range.map") !=
              std::string::npos);
    const ModWeaponDef* tuned =
        manager.content().FindWeapon("base.ar416");
    CHECK(tuned && tuned->def.damage == 25.0f &&
          tuned->def.magSize == 40);
    // Weapon override reaches the loot catalog, then clears.
    ne::app::ClearMapCatalogWeaponOverrides();
    float baseDamage = ne::app::MapCatalogWeaponDef(0).damage;
    if (tuned)
        ne::app::SetMapCatalogWeaponOverride(0, &tuned->def);
    CHECK(ne::app::MapCatalogWeaponDef(0).damage == 25.0f);
    ne::app::ClearMapCatalogWeaponOverrides();
    CHECK(ne::app::MapCatalogWeaponDef(0).damage == baseDamage);

    // Load order + persistence in a clean folder: later wins,
    // moving flips the winner, state survives a rescan.
    const fs::path root2 = "/tmp/ne_mods_order_test";
    fs::remove_all(root2);
    write(root2 / "first/mod.txt", manifest("first"));
    write(root2 / "first/cosmetics/cap.cosmeticdef",
          "id=first.cap\nreplaces=head_cap\nname=First Cap\n"
          "slot=head\ncolor=111111\n");
    write(root2 / "second/mod.txt",
          manifest("second", "priority=10\n"));
    write(root2 / "second/cosmetics/cap.cosmeticdef",
          "id=second.cap\nreplaces=head_cap\nname=Second Cap\n"
          "slot=head\ncolor=222222\n");
    ModManager ordered;
    ordered.Scan(root2.string());
    const ModCosmeticDef* winner =
        ordered.content().FindCosmetic("head_cap");
    CHECK(winner && winner->item.name == "Second Cap");
    CHECK(ordered.MoveInLoadOrder("second", -1));
    winner = ordered.content().FindCosmetic("head_cap");
    CHECK(winner && winner->item.name == "First Cap");
    CHECK(ordered.SetEnabled("first", false));
    winner = ordered.content().FindCosmetic("head_cap");
    CHECK(winner && winner->item.name == "Second Cap");
    ModManager rescanned;
    rescanned.Scan(root2.string());
    CHECK(rescanned.Find("first") &&
          rescanned.Find("first")->status == ModStatus::Disabled);
    CHECK(!rescanned.mods().empty() &&
          rescanned.mods()[0].manifest.id == "second");

    // Lobby integration: map card, catalog cosmetic + grant,
    // Mods screen nodes, toggle via the UI button.
    using namespace engine::lobby;
    ItemCatalog catalog;
    ItemDef baseCap;
    baseCap.id = "head_cap";
    baseCap.name = "Field Cap";
    baseCap.slot = Slot::Head;
    catalog.add(baseCap);
    int modsChanged = 0;
    Lobby::Events events;
    events.onModsChanged = [&](const ModManager&) { ++modsChanged; };
    Lobby lobby(catalog, events);
    lobby.setModsDir(root.string());
    CHECK(modsChanged >= 1);
    CHECK(lobby.findMap("alpha.hills") != nullptr);
    CHECK(lobby.findMap("alpha.hills") &&
          lobby.findMap("alpha.hills")->sourceMod == "alpha");
    CHECK(lobby.setMap("alpha.hills"));
    CHECK(catalog.find("alpha.cap") != nullptr);
    CHECK(lobby.inventory().owns("alpha.cap"));
    auto showcase = lobby.buildUi();
    CHECK(showcase->find("mods") != nullptr);
    lobby.show(Screen::Mods);
    auto modsUi = lobby.buildUi();
    CHECK(modsUi->find("mods_title") != nullptr);
    CHECK(modsUi->find("mods_status") != nullptr);
    CHECK(modsUi->find("mods_select_0") != nullptr);
    CHECK(modsUi->find("mods_toggle_0") != nullptr);
    CHECK(modsUi->find("mods_refresh") != nullptr);
    // Disable alpha through its row toggle: map card and the
    // cosmetic def go away, beta loses its dependency.
    int alphaRow = -1;
    for (int i = 0; i < int(lobby.mods().mods().size()); ++i)
        if (lobby.mods().mods()[size_t(i)].manifest.id == "alpha")
            alphaRow = i;
    CHECK(alphaRow >= 0);
    auto toggle = modsUi->find("mods_toggle_" +
                               std::to_string(alphaRow));
    CHECK(toggle != nullptr);
    if (toggle && toggle->onClick) toggle->onClick(*toggle);
    CHECK(lobby.mods().Find("alpha") &&
          !lobby.mods().Find("alpha")->enabled);
    CHECK(lobby.findMap("alpha.hills") == nullptr);
    CHECK(catalog.find("alpha.cap") == nullptr);
    CHECK(lobby.mods().Find("beta") &&
          lobby.mods().Find("beta")->status ==
              ModStatus::MissingDependency);
    // Re-enable via the lobby API: content comes back.
    lobby.selectMod(alphaRow);
    CHECK(lobby.toggleSelectedMod());
    CHECK(lobby.findMap("alpha.hills") != nullptr);
    CHECK(catalog.find("alpha.cap") != nullptr);
    lobby.back();
    CHECK(lobby.screen() == Screen::Showcase);
    std::printf("[mods] %s\n", lobby.mods().StatusLine().c_str());
}

// ---- mod weapons in loot / .nemod packaging / LAN mod sync --------
static void TestModWeaponsPackageSync() {
    using namespace ne;
    namespace fs = std::filesystem;
    // SHA-256 pinned to the standard vectors.
    CHECK(mods::Sha256Hex("") ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(mods::Sha256Hex("abc") ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    const fs::path root = "/tmp/ne_modpkg_test";
    fs::remove_all(root);
    auto write = [&](const fs::path& path, const std::string& text) {
        fs::create_directories(path.parent_path());
        std::ofstream out(path);
        out << text;
    };
    // alpha: a brand-new DMR (no replaces=) + cosmetic.
    write(root / "src/alpha/mod.txt",
          "id=alpha\nname=Alpha Pack\nversion=1.2.0\nauthor=Tester\n"
          "api=1\n");
    write(root / "src/alpha/weapons/longshot.weapondef",
          "id=alpha.longshot\nname=Longshot DMR\nclass=dmr\n"
          "ammo=heavy\nmodes=semi\nrpm=240\ndamage=48\n"
          "rangeFull=140\nrangeMin=320\nmuzzleVelocity=920\n"
          "adsZoom=3.5\nmagSize=10\nreloadTime=2.6\n");
    write(root / "src/alpha/weapons/belt.weapondef",
          "id=alpha.belt\nname=Belt LMG\nclass=lmg\nammo=medium\n"
          "modes=auto,semi\nrpm=650\ndamage=16\nrangeFull=55\n"
          "rangeMin=160\nmuzzleVelocity=820\nmagSize=100\n"
          "reloadTime=5.0\n");
    write(root / "src/alpha/cosmetics/cap.cosmeticdef",
          "id=alpha.cap\nname=Alpha Cap\nslot=head\ncolor=112233\n");

    // --- packaging: export -> inspect -> deterministic -> import
    std::string error;
    mods::ModPackageInfo info;
    const std::string pkg = (root / "alpha-1.2.0.nemod").string();
    CHECK(mods::ExportModPackage((root / "src/alpha").string(), pkg,
                                 &info, error));
    CHECK(info.id == "alpha" && info.version == "1.2.0" &&
          info.files.size() == 4);
    CHECK(mods::IsModPackageFileName("Alpha.NEMOD"));
    CHECK(!mods::IsModPackageFileName("alpha.zip"));
    mods::ModPackageInfo inspected;
    CHECK(mods::InspectModPackage(pkg, inspected, error));
    CHECK(inspected.id == "alpha" && inspected.api == 1 &&
          inspected.totalBytes == info.totalBytes);
    const std::string pkg2 = (root / "alpha-again.nemod").string();
    CHECK(mods::ExportModPackage((root / "src/alpha").string(), pkg2,
                                 nullptr, error));
    {
        std::ifstream a(pkg, std::ios::binary), b(pkg2, std::ios::binary);
        std::string bytesA((std::istreambuf_iterator<char>(a)),
                           std::istreambuf_iterator<char>());
        std::string bytesB((std::istreambuf_iterator<char>(b)),
                           std::istreambuf_iterator<char>());
        CHECK(!bytesA.empty() && bytesA == bytesB); // deterministic
        CHECK(bytesA.size() > 4 && bytesA[0] == 'P' && bytesA[1] == 'K');
    }
    const fs::path modsDir = root / "mods";
    fs::create_directories(modsDir);
    CHECK(mods::ImportModPackage(pkg, modsDir.string(), false, &info,
                                 error));
    CHECK(info.installedPath == (modsDir / "alpha").string());
    CHECK(fs::exists(modsDir / "alpha/weapons/longshot.weapondef"));
    // Re-import without overwrite fails; with overwrite (update) ok.
    CHECK(!mods::ImportModPackage(pkg, modsDir.string(), false,
                                  nullptr, error));
    CHECK(error.find("already installed") != std::string::npos);
    CHECK(mods::ImportModPackage(pkg, modsDir.string(), true, nullptr,
                                 error));
    // Installed copy checksums identically to the source folder:
    // packaging must not change mod identity for LAN sync.
    std::string srcSum, dstSum;
    CHECK(mods::ModFolderChecksum((root / "src/alpha").string(),
                                  srcSum, error));
    CHECK(mods::ModFolderChecksum((modsDir / "alpha").string(), dstSum,
                                  error));
    CHECK(srcSum.size() == 64 && srcSum == dstSum);
    write(modsDir / "alpha/weapons/longshot.weapondef",
          "id=alpha.longshot\nname=Longshot DMR\ndamage=49\n");
    CHECK(mods::ModFolderChecksum((modsDir / "alpha").string(), dstSum,
                                  error));
    CHECK(dstSum != srcSum); // one stat changed -> new checksum
    CHECK(mods::ImportModPackage(pkg, modsDir.string(), true, nullptr,
                                 error)); // restore pristine

    // Hostile packages: zip-slip, executable, wrapped folder.
    // (Hand-rolled stored-zip writer for shapes Export never makes.)
    auto crc32 = [](const std::string& data) {
        uint32_t crc = 0xFFFFFFFFu;
        for (unsigned char c : data) {
            crc ^= c;
            for (int k = 0; k < 8; ++k)
                crc = (crc & 1) ? (0xEDB88320u ^ (crc >> 1))
                                : (crc >> 1);
        }
        return crc ^ 0xFFFFFFFFu;
    };
    auto writeStoredZip = [&](const fs::path& path,
                              const std::vector<std::pair<std::string,
                                                          std::string>>&
                                  entries) {
        std::string zip;
        auto put16 = [&](uint16_t v) {
            zip.push_back(char(v & 0xFF));
            zip.push_back(char((v >> 8) & 0xFF));
        };
        auto put32 = [&](uint32_t v) {
            for (int i = 0; i < 4; ++i)
                zip.push_back(char((v >> (8 * i)) & 0xFF));
        };
        struct Rec { std::string name; uint32_t crc, size, off; };
        std::vector<Rec> recs;
        for (const auto& [name, data] : entries) {
            recs.push_back({name, crc32(data), uint32_t(data.size()),
                            uint32_t(zip.size())});
            put32(0x04034b50u); put16(20); put16(0); put16(0);
            put16(0); put16(0x21); put32(recs.back().crc);
            put32(recs.back().size); put32(recs.back().size);
            put16(uint16_t(name.size())); put16(0);
            zip += name; zip += data;
        }
        uint32_t cdOff = uint32_t(zip.size());
        for (const Rec& r : recs) {
            put32(0x02014b50u); put16(20); put16(20); put16(0);
            put16(0); put16(0); put16(0x21); put32(r.crc);
            put32(r.size); put32(r.size);
            put16(uint16_t(r.name.size()));
            put16(0); put16(0); put16(0); put16(0);
            put32(0100644u << 16); put32(r.off);
            zip += r.name;
        }
        uint32_t cdSize = uint32_t(zip.size()) - cdOff;
        put32(0x06054b50u); put16(0); put16(0);
        put16(uint16_t(recs.size())); put16(uint16_t(recs.size()));
        put32(cdSize); put32(cdOff); put16(0);
        write(path, zip);
    };
    const std::string manifest =
        "id=evil\nname=Evil\nversion=1.0.0\napi=1\n";
    writeStoredZip(root / "slip.nemod",
                   {{"mod.txt", manifest},
                    {"../outside.weapondef", "id=evil.x\n"}});
    CHECK(!mods::InspectModPackage((root / "slip.nemod").string(),
                                   inspected, error));
    CHECK(error.find("unsafe path") != std::string::npos);
    CHECK(!fs::exists(root / "outside.weapondef"));
    writeStoredZip(root / "exe.nemod",
                   {{"mod.txt", manifest}, {"payload.dll", "MZ"}});
    CHECK(!mods::InspectModPackage((root / "exe.nemod").string(),
                                   inspected, error));
    CHECK(error.find("executable") != std::string::npos);
    // Single wrapping folder unwraps on import.
    writeStoredZip(root / "wrapped.nemod",
                   {{"beta/mod.txt",
                     "id=beta\nname=Beta\nversion=2.0.0\napi=1\n"},
                    {"beta/weapons/gun.weapondef",
                     "id=beta.gun\nname=Beta Gun\nclass=smg\n"
                     "damage=11\nrpm=900\nmagSize=40\n"}});
    CHECK(mods::ImportModPackage((root / "wrapped.nemod").string(),
                                 modsDir.string(), false, &info,
                                 error));
    CHECK(info.id == "beta" &&
          fs::exists(modsDir / "beta/weapons/gun.weapondef"));
    CHECK(mods::ListModPackages(root.string()).size() >= 3);

    // --- sync list from the installed mods + comparisons
    mods::ModManager manager;
    manager.Scan(modsDir.string());
    CHECK(manager.Find("alpha") && manager.Find("alpha")->Loaded());
    CHECK(manager.Find("beta") && manager.Find("beta")->Loaded());
    mods::ModSyncList host = mods::BuildModSyncList(manager);
    CHECK(host.size() == 2 && host.Find("alpha") &&
          host.Find("alpha")->checksum == srcSum);
    CHECK(host.Fingerprint().size() == 16);
    CHECK(mods::CompareModSync(host, host).match);
    {
        mods::ModSyncList empty;
        auto report = mods::CompareModSync(host, empty);
        CHECK(!report.match && report.missing.size() == 2);
        std::string warning = report.WarningText(host);
        CHECK(warning.find("MOD MISMATCH") != std::string::npos);
        CHECK(warning.find("alpha 1.2.0") != std::string::npos);
        auto extra = mods::CompareModSync(empty, host);
        CHECK(extra.extra.size() == 2);
        mods::ModSyncList tweaked = host;
        tweaked.entries[0].checksum.assign(64, '0');
        auto diff = mods::CompareModSync(host, tweaked);
        CHECK(diff.mismatched.size() == 1);
        mods::ModSyncList reordered = host;
        std::swap(reordered.entries[0], reordered.entries[1]);
        auto order = mods::CompareModSync(host, reordered);
        CHECK(order.orderDiffers && !order.match);
    }
    // Wire roundtrip + validation.
    {
        net::BitWriter w;
        net::WriteModSyncList(w, host);
        net::BitReader r{w.data.data(), w.data.size()};
        mods::ModSyncList out;
        CHECK(net::ReadModSyncList(r, out) && out == host);
        mods::ModSyncList bad = host;
        bad.entries[0].checksum = "not-hex";
        net::BitWriter w2;
        net::WriteModSyncList(w2, bad);
        net::BitReader r2{w2.data.data(), w2.data.size()};
        CHECK(!net::ReadModSyncList(r2, out));
        // Input weaponId carries mod catalog ids (6 bits, v5).
        game::PlayerInput in;
        in.weaponId = 9;
        net::BitWriter w3;
        net::WriteInput(w3, in);
        net::BitReader r3{w3.data.data(), w3.data.size()};
        CHECK(net::ReadInput(r3).weaponId == 9);
    }
    // Discovery advertises mod count + fingerprint.
    {
        net::ServerInfo serverInfo;
        serverInfo.name = "Modded Host";
        serverInfo.map = "erangel";
        serverInfo.mode = "Squad";
        serverInfo.address = {0x7F000001u, 27960};
        serverInfo.players = 1;
        serverInfo.maxPlayers = 16;
        serverInfo.protocolVersion = net::kProtocolVersion;
        serverInfo.modCount = int(host.size());
        serverInfo.modChecksum = host.Fingerprint();
        auto packet = net::EncodeDiscoveryReply(serverInfo, 7, false);
        net::DiscoveryPacket decoded;
        CHECK(net::DecodeDiscoveryPacket(
            packet.data(), packet.size(),
            net::Address{0x7F000001u, 27961}, decoded));
        CHECK(decoded.info.modCount == 2 &&
              decoded.info.modChecksum == host.Fingerprint());
    }

    // --- mod weapons in the loot pool, playable, stats viewmodel
    using namespace ne::app;
    ClearMapModWeapons();
    std::vector<ModCatalogWeapon> newGuns;
    for (const mods::ModWeaponDef& weapon : manager.content().weapons)
        if (mods::BaseWeaponCatalogId(weapon.id) < 0)
            newGuns.push_back({weapon.id, weapon.def});
    CHECK(newGuns.size() == 3); // alpha.longshot/belt + beta.gun
    CHECK(SetMapModWeapons(newGuns) == 3);
    CHECK(MapWeaponCatalogCount() == kWeaponCatalogCount + 3);
    int longshotId = MapCatalogWeaponIdForModId("alpha.longshot");
    int beltId = MapCatalogWeaponIdForModId("alpha.belt");
    CHECK(longshotId >= kWeaponCatalogCount &&
          beltId >= kWeaponCatalogCount && beltId != longshotId);
    CHECK(IsMapModWeapon(longshotId) && !IsMapModWeapon(0));
    CHECK(MapCatalogWeaponModId(longshotId) == "alpha.longshot");
    CHECK(MapCatalogWeaponDef(longshotId).name == "Longshot DMR");
    CHECK(MapCatalogReserveAmmo(longshotId) == 60); // 6 mags x 10
    CHECK(MapCatalogGunshotSoundId(longshotId) == 2); // DMR ~ sniper
    CHECK(MapCatalogGunshotSoundId(beltId) == 0);     // LMG ~ AR
    {
        std::vector<int> pool = MapLootWeaponPool(0);
        CHECK(pool.size() == size_t(MapWeaponCatalogCount()));
        // Mod guns lead the pool so they show up in normal loot.
        CHECK(IsMapModWeapon(pool[0]) && IsMapModWeapon(pool[2]));
        CHECK(pool[3] < kWeaponCatalogCount);
    }
    // Viewmodel from stats: longer range = longer barrel, bigger
    // mag = deeper magazine, higher zoom = higher sight line.
    {
        game::WeaponDef shortAr;
        shortAr.cls = game::WeaponClass::AR;
        shortAr.rangeFull = 20.0f;
        shortAr.magSize = 10;
        game::WeaponDef longAr = shortAr;
        longAr.rangeFull = 120.0f;
        longAr.magSize = 60;
        longAr.adsZoom = 4.0f;
        CHECK(ViewModelMetricsForDef(longAr).muzzleX >
              ViewModelMetricsForDef(shortAr).muzzleX);
        CHECK(ViewModelMetricsForDef(longAr).sightZ >
              ViewModelMetricsForDef(shortAr).sightZ);
        auto boundsMinZ = [](const ViewModel& vm) {
            float minZ = 1e30f;
            for (const ViewModelPart& part : vm.parts)
                minZ = std::min(minZ, part.mesh.bounds.mins.z);
            return minZ;
        };
        ViewModel vmShort = BuildViewModelForDef(shortAr);
        ViewModel vmLong = BuildViewModelForDef(longAr);
        CHECK(!vmShort.parts.empty() && !vmLong.parts.empty());
        CHECK(boundsMinZ(vmLong) < boundsMinZ(vmShort));
        CHECK(vmLong.muzzleLocal.x > vmShort.muzzleLocal.x);
        // Catalog mod gun builds the same way + attachment overlay.
        ViewModel vmMod = BuildViewModel(longshotId);
        CHECK(!vmMod.parts.empty() && vmMod.muzzleLocal.x > 0.6f);
        CHECK(!BuildAttachmentModel(
                   longshotId, int(game::AttachmentId::Scope4x))
                   .parts.empty());
        CHECK(MapCatalogViewModelMetrics(longshotId).muzzleX ==
              vmMod.muzzleLocal.x);
    }
    // Match loot contains the mod guns; picking one up plays it.
    {
        MapSession session;
        session.match.botCount = 0;
        session.match.squadBotCount = 0;
        session.match.zoneEnabled = false;
        session.match.lootCount = 36;
        session.match.vehicleCount = 0;
        session.match.dropEnabled = false;
        session.match.seed = 0;
        std::string mapError;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          mapError));
        session.Spawn();
        const LootPickup* modLoot = nullptr;
        int modGunsInLoot = 0;
        for (const LootPickup& loot : session.Loot()) {
            if (loot.kind != LootKind::Weapon) continue;
            CHECK(loot.weaponId >= 0 &&
                  loot.weaponId < MapWeaponCatalogCount());
            if (IsMapModWeapon(loot.weaponId)) {
                ++modGunsInLoot;
                if (loot.weaponId == longshotId) modLoot = &loot;
            }
        }
        CHECK(modGunsInLoot >= 3);
        CHECK(modLoot != nullptr);
        if (modLoot) {
            session.player.s.position = modLoot->position;
            CHECK(session.PickupNearbyLoot());
            CHECK(session.CurrentWeaponId() == longshotId);
            CHECK(session.CurrentWeapon().def->name ==
                  "Longshot DMR");
            CHECK(session.CurrentWeapon().mag == 10);
            // Fire it: semi DMR, one press = one shot.
            MapInput idle;
            for (int i = 0; i < 60; ++i) session.Tick(idle, 1.0f / 60);
            uint32_t shotsBefore = session.ShotsFired();
            MapInput fire;
            fire.fire = true;
            session.Tick(fire, 1.0f / 60);
            CHECK(session.ShotsFired() == shotsBefore + 1);
            CHECK(session.CurrentWeapon().mag == 9);
        }
    }
    // Validation enforces the mod gun's real RPM when registered.
    {
        std::vector<float> rpms;
        for (int id = 0; id < MapWeaponCatalogCount(); ++id)
            rpms.push_back(game::EffectiveRpm(MapCatalogWeaponDef(id)));
        net::SetCatalogWeaponRpms(rpms);
        CHECK_NEAR(net::WeaponRpmForCatalogId(longshotId), 240.0f,
                   0.01f);
        net::SetCatalogWeaponRpms({});
    }
    ClearMapModWeapons();
    CHECK(MapWeaponCatalogCount() == kWeaponCatalogCount);

    // --- lobby package buttons
    {
        using namespace engine::lobby;
        ItemCatalog catalog;
        Lobby lobby(catalog, Lobby::Events{});
        // Package dropped in the mods folder imports via the UI.
        fs::copy_file(pkg, modsDir / "alpha-1.2.0.nemod",
                      fs::copy_options::overwrite_existing);
        lobby.setModsDir(modsDir.string());
        lobby.show(Screen::Mods);
        auto ui = lobby.buildUi();
        CHECK(ui->find("mods_export") != nullptr);
        CHECK(ui->find("mods_import") != nullptr);
        auto importBtn = ui->find("mods_import");
        if (importBtn && importBtn->onClick) importBtn->onClick(*importBtn);
        CHECK(lobby.modsPackageStatus().find("Imported alpha") !=
              std::string::npos);
        CHECK(lobby.mods().Find("alpha") &&
              lobby.mods().Find("alpha")->Loaded());
        lobby.selectMod(0);
        CHECK(lobby.exportSelectedMod());
        CHECK(lobby.modsPackageStatus().find("Exported") !=
              std::string::npos);
    }

    std::printf("[modpkg] loot pool + .nemod + sync checks done\n");
    // --- LAN loopback: host list, joiner warning, live update
    {
        net::NetServer server;
        server.SetServerName("Modded Host");
        server.SetModSyncList(host);
        std::string netError;
        if (!server.Start(0, 8, netError)) {
            std::printf("note: UDP loopback unavailable, LAN mod "
                        "sync checks skipped (%s)\n",
                        netError.c_str());
            return;
        }
        net::NetClient client;
        client.SetLocalMods(mods::ModSyncList{}); // joiner: no mods
        CHECK(client.Connect("127.0.0.1", server.Port(), "Guest",
                             netError));
        auto tickBoth = [&](int frames) {
            for (int i = 0; i < frames; ++i) {
                server.Tick(1.0f / 60, nullptr);
                client.Tick(1.0f / 60);
            }
        };
        for (int i = 0; i < 240 &&
                        client.State() != net::ClientState::Connected;
             ++i)
            tickBoth(1);
        if (client.State() != net::ClientState::Connected) {
            // Same sandbox UDP block the other net tests guard
            // against; wire/compare/discovery checks above ran.
            std::printf("note: UDP loopback unavailable, LAN mod "
                        "sync loopback checks skipped\n");
            client.Disconnect();
            server.Stop();
            return;
        }
        CHECK(client.HasHostMods() && client.HostMods() == host);
        CHECK(!client.LastModSyncReport().match);
        CHECK(client.LastModSyncReport().missing.size() == 2);
        mods::ModSyncList polled;
        CHECK(client.PollModList(polled) && polled == host);
        bool warned = false;
        net::NetEvent ev;
        while (client.PollEvent(ev))
            if (ev.type == net::NetEvent::Type::ModListReceived &&
                ev.text.find("MOD MISMATCH") != std::string::npos)
                warned = true;
        CHECK(warned);
        // Host drops its mods live: ModList update reaches joiner,
        // now in sync with the unmodded joiner.
        server.SetModSyncList(mods::ModSyncList{});
        tickBoth(30);
        CHECK(client.HasHostMods() && client.HostMods().empty());
        CHECK(client.LastModSyncReport().match);
        CHECK(server.Stats().modListsSent >= 1);
        client.Disconnect();
        server.Stop();
    }
}

static void TestCampaign() {
    using namespace ne::game;
    using namespace engine::lobby;
    // Catalog: valid chain, every objective kind represented.
    std::vector<std::string> errors;
    CHECK(ValidateCampaign(CampaignCatalog(), &errors));
    CHECK(CampaignCatalog().size() == 6);
    bool kinds[8] = {};
    for (const ne::game::MissionDef& m : CampaignCatalog()) {
        for (const ObjectiveDef& o : m.objectives)
            kinds[(int)o.kind] = true;
        CHECK(!m.objectives.empty());
        CHECK(m.objectives.back().kind == ObjectiveKind::Extract);
    }
    for (bool seen : kinds) CHECK(seen);
    {
        std::vector<ne::game::MissionDef> broken = CampaignCatalog();
        broken[1].unlockAfter = "no_such_mission";
        broken[2].objectives.clear();
        CHECK(!ValidateCampaign(broken, &errors));
        CHECK(errors.size() >= 2);
    }
    // Difficulty: parse, cycle, monotonic scaling.
    CHECK(ParseDifficulty("VETERAN") == Difficulty::Veteran);
    CHECK(ParseDifficulty("hard") == Difficulty::Hardened);
    CHECK(ParseDifficulty("junk") == Difficulty::Regular);
    CHECK(NextDifficulty(Difficulty::Veteran) == Difficulty::Recruit);
    CHECK(ParamsFor(Difficulty::Recruit).rewardMul <
          ParamsFor(Difficulty::Regular).rewardMul);
    CHECK(ParamsFor(Difficulty::Veteran).enemyDamageMul >
          ParamsFor(Difficulty::Hardened).enemyDamageMul);
    CHECK(ParamsFor(Difficulty::Veteran).maxRespawns == 3);
    CHECK(ParamsFor(Difficulty::Regular).maxRespawns == -1);

    auto countEvents = [](const std::vector<RunEvent>& evs,
                          RunEvent::Kind kind) {
        int n = 0;
        for (const RunEvent& e : evs) if (e.kind == kind) ++n;
        return n;
    };
    const ne::game::MissionDef& m1 = CampaignCatalog()[0];

    // Full run of mission 1: reach -> eliminate -> collect -> extract,
    // with the optional caches done along the way.
    {
        CampaignRun run;
        CHECK(run.Start(m1, Difficulty::Regular));
        CHECK(run.state() == RunState::Active);
        CHECK(run.objectiveIndex() == 0);
        auto evs = run.DrainEvents();
        CHECK(countEvents(evs, RunEvent::Kind::ObjectiveStarted) == 1);
        run.Tick(1.0f, {0, 0, 0}); // not at the tower yet
        CHECK(run.objectiveIndex() == 0);
        HudState hud = run.BuildHud({0, 0, 0});
        CHECK(hud.hasMarker && hud.markerDistance > 100.0f);
        run.Tick(1.0f, m1.objectives[0].position);
        CHECK(run.objectiveIndex() == 1);
        for (int i = 0; i < 5; ++i) run.NotifyKill(i == 0);
        CHECK(run.objectiveIndex() == 1); // 5/6 guards
        CHECK(run.BuildHud({0, 0, 0}).objectiveText == "5 / 6");
        run.NotifyKill();
        CHECK(run.objectiveIndex() == 2);
        evs = run.DrainEvents();
        // Checkpoint after Reach (before the guards) and again
        // after the guards: dying on objective 2 retries the
        // guards, never replays Reach into a fresh guard ring.
        CHECK(countEvents(evs, RunEvent::Kind::CheckpointReached) == 2);
        run.NotifyCollect(); // recorder + 1/3 optional caches
        CHECK(run.objectiveIndex() == 3);
        run.NotifyCollect();
        run.NotifyCollect(); // optional done
        CHECK(run.stats().optionalDone == 1);
        CHECK(run.optionalBonusBp() == 300);
        evs = run.DrainEvents();
        CHECK(countEvents(evs, RunEvent::Kind::OptionalCompleted) == 1);
        run.Tick(1.0f, m1.objectives[3].position);
        CHECK(run.state() == RunState::Complete);
        CHECK(run.stats().objectivesDone == 4);
        CHECK(run.stats().kills == 6);
        CHECK(run.stats().headshots == 1);
        evs = run.DrainEvents();
        CHECK(countEvents(evs, RunEvent::Kind::MissionComplete) == 1);
    }
    // Checkpoint rollback: dying on the guards restarts at the
    // guard objective (checkpoint saved when Reach completed)
    // with its progress reset, stats kept.
    {
        CampaignRun run;
        run.Start(m1, Difficulty::Regular);
        run.Tick(1.0f, m1.objectives[0].position);
        run.NotifyKill(); run.NotifyKill(); run.NotifyKill();
        run.PlayerDied();
        CHECK(run.objectiveIndex() == 1);
        CHECK(run.stats().deaths == 1);
        CHECK(run.stats().kills == 3); // stats do not roll back
        auto evs = run.DrainEvents();
        CHECK(countEvents(evs, RunEvent::Kind::PlayerRespawned) == 1);
        for (int i = 0; i < 6; ++i) run.NotifyKill();
        CHECK(run.objectiveIndex() == 2); // checkpoint saved here
        run.NotifyCollect();              // -> extract
        CHECK(run.objectiveIndex() == 3);
        run.PlayerDied();                 // back to collect objective
        CHECK(run.objectiveIndex() == 2);
        CHECK(run.stats().objectivesDone == 2); // no double-count
        run.NotifyCollect();
        run.Tick(1.0f, m1.objectives[3].position);
        CHECK(run.state() == RunState::Complete);
        CHECK(run.stats().objectivesDone == 4);
    }
    // Objective timer expiry fails; pause freezes the clock.
    {
        CampaignRun run;
        run.Start(m1, Difficulty::Regular);
        run.Pause();
        run.Tick(10.0f, m1.objectives[0].position);
        CHECK(run.objectiveIndex() == 0);
        CHECK(run.stats().timeSec == 0.0f);
        run.Resume();
        run.Tick(1.0f, m1.objectives[0].position);
        for (int i = 0; i < 6; ++i) run.NotifyKill();
        run.NotifyCollect();
        CHECK(run.BuildHud({0, 0, 0}).timerSec > 170.0f);
        run.Tick(181.0f, {0, 0, 0}); // extraction window closes
        CHECK(run.state() == RunState::Failed);
        CHECK(run.failReason() == FailReason::ObjectiveTimeout);
    }
    // Difficulty scales eliminate targets and respawn limits.
    {
        CampaignRun run;
        run.Start(m1, Difficulty::Veteran); // 6 guards -> 9
        run.Tick(1.0f, m1.objectives[0].position);
        for (int i = 0; i < 6; ++i) run.NotifyKill();
        CHECK(run.objectiveIndex() == 1);
        for (int i = 0; i < 3; ++i) run.NotifyKill();
        CHECK(run.objectiveIndex() == 2);
        CHECK(run.respawnsLeft() == 3);
        run.PlayerDied(); run.PlayerDied(); run.PlayerDied();
        CHECK(run.state() == RunState::Active);
        run.PlayerDied(); // 4th death: out of respawns
        CHECK(run.state() == RunState::Failed);
        CHECK(run.failReason() == FailReason::OutOfRespawns);
        CampaignRun easy;
        easy.Start(m1, Difficulty::Recruit);
        for (int i = 0; i < 10; ++i) easy.PlayerDied();
        CHECK(easy.state() == RunState::Active); // unlimited
        CHECK(easy.respawnsLeft() == -1);
    }
    // Waves: mission 4 survive objective spawns paced batches,
    // intermissions between waves, clears into extraction.
    {
        const ne::game::MissionDef& m4 = CampaignCatalog()[3];
        CampaignRun run;
        run.Start(m4, Difficulty::Regular);
        run.Tick(1.0f, m4.objectives[0].position);
        CHECK(run.objectiveIndex() == 1);
        int wavesStarted = 0, spawned = 0, elites = 0;
        for (int guard = 0; guard < 600 &&
                            run.objectiveIndex() == 1 &&
                            run.state() == RunState::Active; ++guard) {
            run.Tick(0.5f, m4.objectives[1].position);
            for (const RunEvent& e : run.DrainEvents()) {
                if (e.kind == RunEvent::Kind::WaveStarted) ++wavesStarted;
                if (e.kind == RunEvent::Kind::SpawnBatch) {
                    spawned += e.spawnCount;
                    elites += e.spawnElites;
                    for (int i = 0; i < e.spawnCount; ++i)
                        run.NotifyKill();
                }
            }
        }
        CHECK(run.objectiveIndex() == 2);
        CHECK(wavesStarted == 3);
        CHECK(spawned == 5 + 7 + 9);
        CHECK(elites == 0 + 1 + 2);
        run.Tick(1.0f, m4.objectives[2].position);
        CHECK(run.state() == RunState::Complete);
    }
    // Escort: waits when the player is farFollow, walks waypoints when
    // close (ambush waves spawn en route), dies = mission failed.
    {
        const ne::game::MissionDef& m3 = CampaignCatalog()[2];
        CampaignRun run;
        run.Start(m3, Difficulty::Regular);
        run.Tick(1.0f, m3.objectives[0].position);
        CHECK(run.objectiveIndex() == 1);
        ne::Vec3 start = run.BuildHud(m3.objectives[1].position).markerPos;
        run.Tick(2.0f, {1000, 1000, 0}); // player ran off
        auto evs = run.DrainEvents();
        CHECK(countEvents(evs, RunEvent::Kind::EscortWaiting) == 1);
        HudState hud = run.BuildHud({1000, 1000, 0});
        CHECK(hud.markerPos.x == start.x && hud.markerPos.y == start.y);
        CHECK(hud.escortHealthFrac == 1.0f);
        int ambushSpawns = 0;
        for (int guard = 0; guard < 400 &&
                            run.objectiveIndex() == 1 &&
                            run.state() == RunState::Active; ++guard) {
            ne::Vec3 escortPos =
                run.BuildHud(m3.objectives[1].position).markerPos;
            run.Tick(1.0f, escortPos); // stay with the truck
            for (const RunEvent& e : run.DrainEvents())
                if (e.kind == RunEvent::Kind::SpawnBatch) {
                    ambushSpawns += e.spawnCount;
                    for (int i = 0; i < e.spawnCount; ++i)
                        run.NotifyKill();
                }
        }
        CHECK(run.objectiveIndex() == 2);
        CHECK(ambushSpawns > 0);
        for (int i = 0; i < 8; ++i) run.NotifyKill();
        run.Tick(1.0f, m3.objectives[3].position);
        CHECK(run.state() == RunState::Complete);

        CampaignRun doomed;
        doomed.Start(m3, Difficulty::Regular);
        doomed.Tick(1.0f, m3.objectives[0].position);
        doomed.DamageEscort(450.0f);
        CHECK(doomed.state() == RunState::Active);
        CHECK(doomed.BuildHud({0, 0, 0}).escortHealthFrac < 0.6f);
        doomed.DamageEscort(9999.0f);
        CHECK(doomed.state() == RunState::Failed);
        CHECK(doomed.failReason() == FailReason::EscortDied);
    }
    // Interact hold (with decay) into a defend objective.
    {
        const ne::game::MissionDef& m2 = CampaignCatalog()[1];
        CampaignRun run;
        run.Start(m2, Difficulty::Regular);
        run.Tick(1.0f, m2.objectives[0].position);
        CHECK(run.objectiveIndex() == 1);
        run.AddInteractProgress(4.0f); // half of 8s hold
        CHECK(run.objectiveIndex() == 1);
        run.Tick(2.0f, m2.objectives[1].position); // decays 1s worth
        float frac = run.BuildHud({0, 0, 0}).objectiveFraction;
        CHECK(frac > 0.3f && frac < 0.45f);
        run.AddInteractProgress(10.0f);
        CHECK(run.objectiveIndex() == 2); // defend the uplink
        run.DamageDefendPoint(200.0f);
        CHECK(run.BuildHud({0, 0, 0}).defendHealthFrac < 0.8f);
        for (int guard = 0; guard < 400 &&
                            run.objectiveIndex() == 2 &&
                            run.state() == RunState::Active; ++guard) {
            run.Tick(1.0f, m2.objectives[2].position);
            for (const RunEvent& e : run.DrainEvents())
                if (e.kind == RunEvent::Kind::SpawnBatch)
                    for (int i = 0; i < e.spawnCount; ++i)
                        run.NotifyKill();
        }
        CHECK(run.objectiveIndex() == 3);
        run.Tick(1.0f, m2.objectives[3].position);
        CHECK(run.state() == RunState::Complete);

        CampaignRun doomed;
        doomed.Start(m2, Difficulty::Regular);
        doomed.Tick(1.0f, m2.objectives[0].position);
        doomed.AddInteractProgress(10.0f);
        doomed.DamageDefendPoint(99999.0f);
        CHECK(doomed.state() == RunState::Failed);
        CHECK(doomed.failReason() == FailReason::DefendDestroyed);
    }
    // Rewards: first clear pays full + item/title, repeat at the
    // same tier pays 25%, a harder tier pays full scaled again.
    {
        const ne::game::MissionDef& m6 = CampaignCatalog()[5];
        MissionStats stats;
        stats.kills = 30; stats.timeSec = 600; stats.objectivesDone = 4;
        stats.optionalDone = 1;
        MissionRecord record;
        RewardGrant first = ComputeReward(m6, Difficulty::Regular,
                                          record, stats);
        CHECK(first.firstClear && !first.repeatRate);
        CHECK(first.bp == 4000 && first.xp == 1500 && first.gcoin == 50);
        CHECK(first.itemDefId == "torso_crimson_coat");
        CHECK(first.title == "Last Light");
        CHECK(first.stars == 3); // under par, clean, optional done
        ApplyCompletion(record, Difficulty::Regular, stats, first.score);
        RewardGrant repeat = ComputeReward(m6, Difficulty::Regular,
                                           record, stats);
        CHECK(repeat.repeatRate && repeat.bp == 1000 && repeat.gcoin == 0);
        CHECK(repeat.itemDefId.empty() && repeat.title.empty());
        RewardGrant harder = ComputeReward(m6, Difficulty::Veteran,
                                           record, stats);
        CHECK(!harder.repeatRate && harder.newBestDifficulty);
        CHECK(harder.bp == 10000); // 4000 x 2.5
        MissionStats sloppy = stats;
        sloppy.timeSec = 2000; sloppy.deaths = 2; sloppy.optionalDone = 0;
        CHECK(ComputeStars(m6, sloppy) == 1);
        CHECK(ComputeScore(m6, Difficulty::Regular, sloppy) <
              ComputeScore(m6, Difficulty::Regular, stats));
    }
    // Progress chain: unlocks, continue target, sanitize.
    {
        CampaignProgress progress;
        CHECK(progress.isUnlocked(CampaignCatalog()[0]));
        CHECK(!progress.isUnlocked(CampaignCatalog()[1]));
        CHECK(progress.continueIndex() == 0);
        MissionStats stats; stats.timeSec = 300;
        ApplyCompletion(progress.recordFor("c1_first_drop"),
                        Difficulty::Regular, stats, 5000);
        CHECK(progress.isUnlocked(CampaignCatalog()[1]));
        CHECK(progress.continueIndex() == 1);
        CHECK(progress.completedCount() == 1);
        progress.recordFor("ghost_mission").completions = 3;
        progress.sanitize();
        CHECK(progress.record("ghost_mission") == nullptr);
        CHECK(progress.record("c1_first_drop")->stars(m1) >= 2);
    }
    // Lobby: mission select screen, locked start refused, START
    // fires the host event, completion pays + unlocks + persists.
    {
        ItemCatalog catalog;
        auto addDef = [&](const char* id, Slot slot) {
            engine::lobby::ItemDef def;
            def.id = id; def.name = id; def.slot = slot;
            catalog.add(def);
        };
        addDef("head_desert_hood", Slot::Head);
        Lobby::Events events;
        std::string startedId;
        Difficulty startedDiff = Difficulty::Recruit;
        events.onStartCampaignMission =
            [&](const ne::game::MissionDef& def, Difficulty diff) {
                startedId = def.id;
                startedDiff = diff;
            };
        Lobby lobby(catalog, events);
        lobby.show(Screen::Campaign);
        auto ui = lobby.buildUi();
        CHECK(ui != nullptr);
        CHECK(ui->find("campaign_start") != nullptr);
        CHECK(ui->find("campaign_mission_c2_dead_air") != nullptr);
        CHECK(ui->find("campaign_rewards") != nullptr);
        // Locked mission cannot start.
        lobby.selectCampaignMission(1);
        CHECK(!lobby.startSelectedCampaignMission());
        CHECK(startedId.empty());
        CHECK(lobby.campaignMessage().find("Locked") !=
              std::string::npos);
        // First mission starts on Regular via the START button.
        lobby.selectCampaignMission(0);
        auto start = lobby.buildUi()->find("campaign_start");
        CHECK(start != nullptr && start->enabled);
        if (start && start->onClick) start->onClick(*start);
        CHECK(startedId == "c1_first_drop");
        CHECK(startedDiff == Difficulty::Regular);
        // Difficulty cycles and is what START sends.
        lobby.cycleCampaignDifficulty();
        CHECK(lobby.campaign().selectedDifficulty ==
              Difficulty::Hardened);
        CHECK(lobby.startSelectedCampaignMission());
        CHECK(startedDiff == Difficulty::Hardened);
        // Completing pays difficulty-scaled BP/XP + optional bonus,
        // unlocks mission 2 and moves the selection along.
        MissionStats stats;
        stats.kills = 9; stats.timeSec = 360; stats.objectivesDone = 4;
        stats.optionalDone = 1;
        const int bpBefore = lobby.inventory().currency("bp");
        RewardGrant grant = lobby.completeCampaignMission(
            "c1_first_drop", Difficulty::Hardened, stats, 480);
        CHECK(grant.bp == 1280 + 480); // 800 x 1.6 + optional bonus
        CHECK(lobby.inventory().currency("bp") == bpBefore + grant.bp);
        CHECK(lobby.campaign().isUnlocked(CampaignCatalog()[1]));
        CHECK(lobby.selectedCampaignMission() == 1);
        CHECK(lobby.screen() == Screen::Campaign);
        // Mission 2 first clear grants its item; a repeat does not
        // duplicate it and pays the repeat rate.
        stats.objectivesDone = 4;
        grant = lobby.completeCampaignMission(
            "c2_dead_air", Difficulty::Regular, stats);
        CHECK(grant.itemDefId == "head_desert_hood");
        CHECK(lobby.inventory().owns("head_desert_hood"));
        const int bpMid = lobby.inventory().currency("bp");
        grant = lobby.completeCampaignMission(
            "c2_dead_air", Difficulty::Regular, stats);
        CHECK(grant.repeatRate && grant.bp == 300);
        CHECK(lobby.inventory().currency("bp") == bpMid + 300);
        int hoods = 0;
        for (const auto& item : lobby.inventory().all())
            if (item.defId == "head_desert_hood") ++hoods;
        CHECK(hoods == 1);
        CHECK(lobby.completeCampaignMission("nope", Difficulty::Regular,
                                            stats).bp == 0);
        // Profile round-trip keeps campaign progress + difficulty.
        const std::string path = "/tmp/ne_test_campaign_profile.txt";
        CHECK(ne::app::SaveProfile(path, lobby));
        Lobby loaded(catalog);
        std::string error;
        CHECK(ne::app::LoadProfile(path, loaded, &error));
        CHECK(loaded.campaign().completedCount() == 2);
        CHECK(loaded.campaign().selectedDifficulty ==
              Difficulty::Hardened);
        const MissionRecord* rec =
            loaded.campaign().record("c1_first_drop");
        CHECK(rec && rec->bestDifficulty == (int)Difficulty::Hardened);
        CHECK(rec && rec->completions == 1);
        CHECK(loaded.campaign().isUnlocked(CampaignCatalog()[2]));
        CHECK(loaded.selectedCampaignMission() == 2);
        std::remove(path.c_str());
    }
    std::printf("[campaign] missions/objectives/checkpoints/waves/"
                "escort/defend/rewards checks done\n");
}


// Campaign host wiring (app/map_app + lobby_app contract): a full
// mission in a MapSession - reach, guard bots, scoped collect
// items, hold-E interact, escort entity + ambush wave, defend
// wave with an elite, extract, one-shot outcome, lobby payout -
// plus checkpoint respawn rollback, escort failure and abandon.
static void TestCampaignHost() {
    using namespace ne::app;
    using namespace ne::game;
    auto makeSession = [](MapSession& session) {
        session.match.botCount = 0;
        session.match.squadBotCount = 0;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.aircraftCount = 0;
        session.match.dropEnabled = false;
        session.match.airdropsEnabled = false;
        session.match.editorAutoLoad = false;
        std::string error;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          error));
        session.Spawn();
    };
    auto tick = [](MapSession& s, int n, bool interact = false) {
        MapInput in;
        in.interact = interact;
        for (int i = 0; i < n; ++i) s.Tick(in, 1.0f / 60.0f);
    };
    auto teleport = [](MapSession& s, ne::Vec3 at) {
        s.player.s.position = at;
        s.player.s.velocity = {};
    };
    auto killCampaignBots = [](MapSession& s) {
        int killed = 0;
        for (size_t i = 0; i < s.Bots().size(); ++i) {
            Bot& bot = s.Bots()[i];
            if (bot.campaign && bot.alive) {
                s.DamageBot(bot, 10000.0f, 0);
                ++killed;
            }
        }
        return killed;
    };
    auto aliveCampaignBots = [](MapSession& s) {
        int n = 0;
        for (const Bot& bot : s.Bots())
            if (bot.campaign && bot.alive) ++n;
        return n;
    };
    auto findItem = [](MapSession& s, bool optional) {
        for (const LootPickup& loot : s.Loot())
            if (loot.campaignItem && !loot.taken &&
                loot.campaignOptional == optional)
                return loot.position;
        return ne::Vec3{-999, -999, 0};
    };

    // Full mission. The id is a catalog id so the outcome can be
    // paid through the lobby exactly like lobby_app does.
    {
        MapSession session;
        makeSession(session);
        MissionDef def;
        def.id = "c1_first_drop";
        def.title = "Host Test";
        def.mapId = "erangel";
        def.seed = 101;
        auto obj = [](const char* id, const char* title,
                      ObjectiveKind kind, ne::Vec3 at) {
            ObjectiveDef o;
            o.id = id; o.title = title; o.kind = kind;
            o.position = at;
            return o;
        };
        auto reach = obj("reach", "Reach the relay",
                         ObjectiveKind::Reach, {3, 0, 0});
        reach.radius = 1.5f;
        auto guards = obj("guards", "Clear the guards",
                          ObjectiveKind::Eliminate, {3, 0, 0});
        guards.targetCount = 2;
        guards.checkpointAfter = true;
        auto recorder = obj("recorder", "Recover the recorder",
                            ObjectiveKind::Collect, {4, 2, 0});
        auto interact = obj("power", "Restore power",
                            ObjectiveKind::Interact, {-3, 2, 0});
        interact.radius = 2.0f;
        interact.durationSec = 1.0f;
        auto escort = obj("escort", "Escort the medic truck",
                          ObjectiveKind::Escort, {-3, 2, 0});
        escort.waypoints = {{0, -3, 0}, {3, -3, 0}};
        escort.escortSpeed = 3.0f;
        escort.escortHealth = 900.0f;
        escort.waves = {{2, 0, 0.1f, 2, 0.0f}};
        auto defend = obj("defend", "Defend the uplink",
                          ObjectiveKind::Defend, {3, -3, 0});
        defend.durationSec = 2.0f;
        defend.defendHealth = 800.0f;
        defend.waves = {{2, 1, 0.1f, 2, 0.1f}};
        auto extract = obj("extract", "Reach extraction",
                           ObjectiveKind::Extract, {-4, -4, 0});
        extract.radius = 1.5f;
        def.objectives = {reach, guards, recorder, interact,
                          escort, defend, extract};
        auto caches = obj("caches", "Loot supply caches",
                          ObjectiveKind::Collect, {0, 0, 0});
        caches.targetCount = 2;
        caches.bonusBp = 300;
        def.optionalObjectives = {caches};

        CHECK(session.StartCampaign(def, Difficulty::Regular));
        CHECK(session.CampaignActive());
        CHECK(!session.CampaignFinished());
        CHECK(session.Campaign().objectiveIndex() == 0);
        CHECK(session.CampaignHud().hasMarker);
        CHECK(!session.CampaignBanner().empty());
        CHECK(findItem(session, true).x > -100.0f); // caches exist
        // Reach -> guards spawn.
        teleport(session, {3, 0, 0.1f});
        tick(session, 2);
        CHECK(session.Campaign().objectiveIndex() == 1);
        CHECK(aliveCampaignBots(session) == 2);
        CHECK(session.CampaignHud().objectiveText == "0 / 2");
        // Kill guards -> collect objective + recorder item.
        CHECK(killCampaignBots(session) == 2);
        tick(session, 2);
        CHECK(session.Campaign().objectiveIndex() == 2);
        CHECK(findItem(session, false).x > -100.0f);
        // Optional cache does not count as the recorder.
        teleport(session, findItem(session, true));
        tick(session, 1, true);
        tick(session, 1);
        CHECK(session.Campaign().objectiveIndex() == 2);
        CHECK(session.CampaignHud().optionalText.find("1/2") !=
              std::string::npos);
        // Recorder -> interact objective.
        teleport(session, findItem(session, false));
        tick(session, 1, true);
        tick(session, 1);
        CHECK(session.Campaign().objectiveIndex() == 3);
        // Second cache completes the optional (bonus banked).
        teleport(session, findItem(session, true));
        tick(session, 1, true);
        tick(session, 1);
        CHECK(session.Campaign().stats().optionalDone == 1);
        CHECK(session.Campaign().optionalBonusBp() == 300);
        // Hold E to interact.
        teleport(session, {-3, 2, 0.1f});
        CHECK(session.CampaignInteractPrompt());
        tick(session, 90, true);
        CHECK(session.Campaign().objectiveIndex() == 4);
        // Escort entity: truck, moves, ambush wave spawns.
        CHECK(session.CampaignEscort().active);
        CHECK(session.CampaignEscort().vehicle);
        const ne::Vec3 escortStart =
            session.CampaignEscort().position;
        bool sawAmbush = false;
        for (int i = 0; i < 900 &&
                        session.Campaign().objectiveIndex() == 4;
             ++i) {
            teleport(session,
                     session.CampaignEscort().position +
                         ne::Vec3{1.5f, 0, 0.1f});
            tick(session, 1);
            if (aliveCampaignBots(session) > 0) {
                sawAmbush = true;
                killCampaignBots(session);
            }
        }
        CHECK(sawAmbush);
        CHECK(session.Campaign().objectiveIndex() == 5);
        CHECK((session.CampaignEscort().position - escortStart)
                  .Length() > 3.0f);
        CHECK(!session.CampaignEscort().active);
        // Defend: wave with an elite, hold the timer.
        CHECK(session.CampaignDefendActive());
        bool sawElite = false;
        for (int i = 0; i < 900 &&
                        session.Campaign().objectiveIndex() == 5;
             ++i) {
            tick(session, 1);
            for (const Bot& bot : session.Bots())
                if (bot.campaign && bot.alive && bot.elite) {
                    sawElite = true;
                    CHECK(bot.maxHealth > 150.0f);
                }
            killCampaignBots(session);
        }
        CHECK(sawElite);
        CHECK(session.Campaign().objectiveIndex() == 6);
        CHECK(!session.CampaignDefendActive());
        // Extract -> finished, outcome consumed exactly once.
        teleport(session, {-4, -4, 0.1f});
        tick(session, 2);
        CHECK(session.CampaignFinished());
        MapSession::CampaignOutcome outcome;
        CHECK(session.ConsumeCampaignOutcome(outcome));
        CHECK(outcome.success);
        CHECK(outcome.missionId == "c1_first_drop");
        CHECK(outcome.stats.kills >= 6);
        CHECK(outcome.stats.objectivesDone == 7);
        CHECK(outcome.optionalBonusBp == 300);
        CHECK(!session.ConsumeCampaignOutcome(outcome));
        CHECK(!session.CampaignActive());
        // Lobby payout path (what lobby_app ExitMap runs).
        engine::lobby::ItemCatalog catalog;
        engine::lobby::Lobby lobby(catalog);
        const int bpBefore = lobby.inventory().currency("bp");
        auto grant = lobby.completeCampaignMission(
            outcome.missionId, outcome.difficulty, outcome.stats,
            outcome.optionalBonusBp);
        CHECK(grant.bp == 800 + 300);
        CHECK(lobby.inventory().currency("bp") ==
              bpBefore + grant.bp);
        CHECK(lobby.campaign().isUnlocked(CampaignCatalog()[1]));
        CHECK(lobby.screen() == engine::lobby::Screen::Campaign);
    }

    // Checkpoint respawn rollback + Veteran scaling + abandon.
    {
        MapSession session;
        makeSession(session);
        MissionDef def;
        def.id = "host_checkpoint";
        def.title = "Checkpoint Test";
        auto reach = ObjectiveDef{};
        reach.id = "reach"; reach.title = "Reach";
        reach.kind = ObjectiveKind::Reach;
        reach.position = {3, 0, 0}; reach.radius = 1.5f;
        auto guards = ObjectiveDef{};
        guards.id = "guards"; guards.title = "Guards";
        guards.kind = ObjectiveKind::Eliminate;
        guards.position = {3, 0, 0}; guards.targetCount = 2;
        guards.checkpointAfter = true;
        auto collect = ObjectiveDef{};
        collect.id = "item"; collect.title = "Get the item";
        collect.kind = ObjectiveKind::Collect;
        collect.position = {4, 2, 0};
        auto extract = ObjectiveDef{};
        extract.id = "extract"; extract.title = "Extract";
        extract.kind = ObjectiveKind::Extract;
        extract.position = {-4, -4, 0}; extract.radius = 1.5f;
        def.objectives = {reach, guards, collect, extract};
        CHECK(session.StartCampaign(def, Difficulty::Veteran));
        teleport(session, {3, 0, 0.1f});
        tick(session, 2);
        // Veteran: 2 guards x1.5 count, 180 HP, Elite skill.
        CHECK(aliveCampaignBots(session) == 3);
        for (const Bot& bot : session.Bots())
            if (bot.campaign && bot.alive) {
                CHECK_NEAR(bot.maxHealth, 180.0f, 0.1f);
                CHECK(bot.skill == BotSkill::Elite);
            }
        killCampaignBots(session);
        tick(session, 2);
        CHECK(session.Campaign().objectiveIndex() == 2);
        teleport(session, findItem(session, false));
        tick(session, 1, true);
        tick(session, 1);
        CHECK(session.Campaign().objectiveIndex() == 3);
        // Die on the way out: back to the collect checkpoint,
        // item respawned, Veteran heal frac + respawns left.
        session.DamagePlayer(10000.0f, 999, "shot");
        CHECK(!session.player.s.alive);
        tick(session, 2);
        CHECK(session.player.s.alive);
        CHECK(session.Campaign().objectiveIndex() == 2);
        CHECK(session.Campaign().stats().deaths == 1);
        CHECK(session.Campaign().respawnsLeft() == 2);
        CHECK_NEAR(session.player.s.health, 50.0f, 0.1f);
        CHECK(findItem(session, false).x > -100.0f);
        CHECK(!session.CampaignFinished());
        // ESC abandon: failed outcome, no success, lobby message.
        session.AbandonCampaign();
        CHECK(session.CampaignFinished());
        MapSession::CampaignOutcome outcome;
        CHECK(session.ConsumeCampaignOutcome(outcome));
        CHECK(!outcome.success);
        CHECK(outcome.message.find("abandoned") !=
              std::string::npos);
        engine::lobby::ItemCatalog catalog;
        engine::lobby::Lobby lobby(catalog);
        lobby.campaignMissionFailed(outcome.message +
                                    " - no rewards");
        CHECK(lobby.screen() == engine::lobby::Screen::Campaign);
        CHECK(lobby.campaignMessage().find("no rewards") !=
              std::string::npos);
    }

    // Respawn death loop (2026-12-28: 79 deaths, shot instantly
    // at the checkpoint): guards spawn un-aggroed with a grace,
    // death on the guard objective respawns at that objective
    // (not back through Reach) with 3 s spawn protection, and
    // leashed guards drop aggro outside their ground.
    {
        MapSession session;
        makeSession(session);
        MissionDef def;
        def.id = "host_death_loop";
        def.title = "Death Loop Test";
        auto reach = ObjectiveDef{};
        reach.id = "reach"; reach.title = "Reach the tower";
        reach.kind = ObjectiveKind::Reach;
        reach.position = {3, 0, 0}; reach.radius = 1.5f;
        reach.checkpointAfter = true;
        auto guards = ObjectiveDef{};
        guards.id = "guards"; guards.title = "Clear the guards";
        guards.kind = ObjectiveKind::Eliminate;
        guards.position = {3, 0, 0}; guards.targetCount = 2;
        guards.checkpointAfter = true;
        auto extract = ObjectiveDef{};
        extract.id = "extract"; extract.title = "Extract";
        extract.kind = ObjectiveKind::Extract;
        extract.position = {-4, -4, 0}; extract.radius = 1.5f;
        def.objectives = {reach, guards, extract};
        CHECK(session.StartCampaign(def, Difficulty::Regular));
        teleport(session, {3, 0, 0.1f});
        tick(session, 2);
        CHECK(session.Campaign().objectiveIndex() == 1);
        CHECK(aliveCampaignBots(session) == 2);
        for (const Bot& bot : session.Bots())
            if (bot.campaign && bot.alive) {
                CHECK(bot.state == BotState::Patrol);
                CHECK(bot.targetId == 0xFFFFFFFFu);
                CHECK(bot.spawnGraceTimer > 0.0f);
                CHECK(bot.campaignLeashed);
            }
        // Objective 2 is not instantly lethal: 1 s standing in
        // the guard ring costs no health.
        const float hp0 = session.player.s.health;
        tick(session, 60);
        CHECK(session.player.s.alive);
        CHECK_NEAR(session.player.s.health, hp0, 0.01f);
        // Die to the guards: respawn retries the guard objective
        // directly, protected, with fresh un-aggroed guards.
        session.DamagePlayer(10000.0f, 999, "shot");
        tick(session, 2);
        CHECK(session.player.s.alive);
        CHECK(session.Campaign().objectiveIndex() == 1);
        CHECK(session.Campaign().stats().deaths == 1);
        CHECK(session.CampaignSpawnProtection() > 2.5f);
        const float hp1 = session.player.s.health;
        session.DamagePlayer(50.0f, 1, "shot");
        CHECK_NEAR(session.player.s.health, hp1, 0.01f);
        for (const Bot& bot : session.Bots())
            if (bot.campaign && bot.alive) {
                CHECK(bot.state == BotState::Patrol);
                CHECK(bot.spawnGraceTimer > 0.0f);
            }
        // Protection + grace cover the respawn window; the
        // player is still alive and unhurt near its end.
        tick(session, 150);
        CHECK(session.player.s.alive);
        CHECK_NEAR(session.player.s.health, hp1, 0.01f);
        // Leash: a guard dragged far from its anchor drops aggro.
        Bot* guard = nullptr;
        for (Bot& bot : session.Bots())
            if (bot.campaign && bot.alive) guard = &bot;
        CHECK(guard != nullptr);
        if (guard) {
            guard->state = BotState::Combat;
            guard->targetId = 0;
            guard->spawnGraceTimer = 0.0f;
            guard->position =
                guard->campaignAnchor + ne::Vec3{60, 0, 0};
            tick(session, 2);
            CHECK(guard->state == BotState::Patrol);
            CHECK(guard->targetId == 0xFFFFFFFFu);
        }
    }

    // Escort death fails the mission through the host.
    {
        MapSession session;
        makeSession(session);
        MissionDef def;
        def.id = "host_escort_fail";
        def.title = "Escort Fail";
        auto escort = ObjectiveDef{};
        escort.id = "escort";
        escort.title = "Escort the signal officer";
        escort.kind = ObjectiveKind::Escort;
        escort.position = {-3, 0, 0};
        escort.waypoints = {{3, 0, 0}};
        escort.escortHealth = 100.0f;
        auto extract = ObjectiveDef{};
        extract.id = "extract"; extract.title = "Extract";
        extract.kind = ObjectiveKind::Extract;
        extract.position = {4, 4, 0};
        def.objectives = {escort, extract};
        CHECK(session.StartCampaign(def, Difficulty::Regular));
        CHECK(session.CampaignEscort().active);
        CHECK(!session.CampaignEscort().vehicle);
        session.DamageCampaignEscort(10000.0f);
        tick(session, 2);
        CHECK(session.CampaignFinished());
        MapSession::CampaignOutcome outcome;
        CHECK(session.ConsumeCampaignOutcome(outcome));
        CHECK(!outcome.success);
        CHECK(outcome.message.find("escort") != std::string::npos);
    }
    std::printf("[campaign-host] mission/guards/escort/defend/"
                "checkpoint/outcome checks done\n");
}


// ---- co-op campaign (game/coop.h) ---------------------------------
static void TestCoopCampaign() {
    using namespace ne::game;
    auto makeMission = [] {
        MissionDef def;
        def.id = "coop_test";
        def.title = "Coop Test";
        auto obj = [](const char* id, ObjectiveKind kind) {
            ObjectiveDef o;
            o.id = id;
            o.title = id;
            o.kind = kind;
            return o;
        };
        auto reach = obj("reach", ObjectiveKind::Reach);
        reach.position = {10, 0, 0};
        reach.radius = 5;
        reach.checkpointAfter = true;
        auto elim = obj("elim", ObjectiveKind::Eliminate);
        elim.position = {10, 0, 0};
        elim.targetCount = 4;
        elim.checkpointAfter = true;
        auto interact = obj("interact", ObjectiveKind::Interact);
        interact.position = {20, 0, 0};
        interact.radius = 6;
        interact.durationSec = 4.0f;
        auto extract = obj("extract", ObjectiveKind::Extract);
        extract.position = {30, 0, 0};
        extract.radius = 5;
        def.objectives = {reach, elim, interact, extract};
        return def;
    };
    auto frame = [](uint32_t id, ne::Vec3 pos, bool interact = false,
                    bool revive = false, float health = 100.0f) {
        CoopFrame f;
        f.id = id;
        f.position = pos;
        f.health = health;
        f.interactHeld = interact;
        f.reviveHeld = revive;
        return f;
    };

    CoopCampaign coop;
    CHECK(coop.Start(makeMission(), Difficulty::Regular, 1, "Host",
                     {0, 0, 0}));
    CHECK(coop.ConnectedCount() == 1);
    CHECK_NEAR(coop.EnemyScale().countMul, 1.0f, 1e-4f);
    // Joiner spawns in at the shared checkpoint, party scales.
    auto joined = coop.Join(2, "Guest");
    CHECK(joined.accepted && joined.slot == 1);
    CHECK(joined.objectiveIndex == 0);
    CHECK((joined.spawnPos - ne::Vec3{10, 0, 0}).Length() < 3.0f);
    CHECK_NEAR(coop.EnemyScale().countMul, 1.6f, 1e-4f);
    CHECK(coop.EnemyScale().healthMul > 1.0f);
    coop.DrainEvents();
    // Shared objective: the joiner reaching it counts for both.
    coop.Tick(0.1f, {frame(1, {0, 0, 0}), frame(2, {0, 5, 0})});
    CHECK(coop.run().objectiveIndex() == 0);
    coop.Tick(0.1f, {frame(1, {0, 0, 0}), frame(2, {10, 0, 0})});
    CHECK(coop.run().objectiveIndex() == 1);
    CHECK(coop.run().checkpointObjective() == 1);
    // Eliminate target scaled by party: 4 * 1.6 = 6 (rounded).
    for (int i = 0; i < 5; ++i)
        coop.NotifyKill(i % 2 ? 2 : 1);
    CHECK(coop.run().objectiveIndex() == 1);
    coop.NotifyKill(2, true);
    CHECK(coop.run().objectiveIndex() == 2);
    CHECK(coop.Player(1)->kills == 3);
    CHECK(coop.Player(2)->kills == 3);
    // Two holders interact faster than one (sqrt scaling).
    for (int i = 0; i < 10; ++i)
        coop.Tick(0.1f, {frame(1, {20, 0, 0}, true),
                         frame(2, {20, 1, 0}, true)});
    const ObjectiveState* state = coop.run().currentState();
    CHECK(state && state->progressSec > 1.3f &&
          state->progressSec < 1.6f); // 1 s * sqrt(2), not 2 s
    for (int i = 0; i < 40 && coop.run().objectiveIndex() == 2; ++i)
        coop.Tick(0.1f, {frame(1, {20, 0, 0}, true),
                         frame(2, {20, 1, 0}, true)});
    CHECK(coop.run().objectiveIndex() == 3);
    // Downed + revive channel.
    coop.PlayerLethalDamage(1);
    CHECK(coop.Player(1)->state == CoopPlayerState::Downed);
    for (int i = 0; i < 60; ++i)
        coop.Tick(0.1f,
                  {frame(1, {20, 0, 0}, false, false,
                         coop.Player(1)->health),
                   frame(2, {21, 0, 0}, false, true)});
    CHECK(coop.Player(1)->state == CoopPlayerState::Alive);
    CHECK_NEAR(coop.Player(1)->health, coop.cfg.reviveHealth, 0.1f);
    CHECK(coop.Player(2)->revives == 1);
    // Bleedout -> dead; objective completion respawns them.
    coop.PlayerLethalDamage(2);
    CHECK(coop.Player(2)->state == CoopPlayerState::Downed);
    for (int i = 0; i < 500; ++i)
        coop.Tick(0.1f, {frame(1, {20, 0, 0}), frame(2, {21, 0, 0})});
    CHECK(coop.Player(2)->state == CoopPlayerState::Dead);
    coop.Tick(0.1f, {frame(1, {30, 0, 0})});
    CHECK(coop.run().state() == RunState::Complete);
    CHECK(coop.Player(2)->state == CoopPlayerState::Alive);
    // Snapshot wire roundtrip (joiner mirror).
    std::string text = coop.SerializeSnapshot();
    CHECK(text.size() < 900);
    CoopSnapshot snap;
    CHECK(CoopCampaign::ParseSnapshot(text, snap));
    CHECK(snap.valid && snap.missionId == "coop_test");
    CHECK(snap.players.size() == 2);
    CHECK(snap.HudLine().find("CO-OP") != std::string::npos);
    CHECK(!CoopCampaign::ParseSnapshot("horde|1|junk", snap));
    CHECK(coop.ResultsText().find("COMPLETE") != std::string::npos);

    // Team wipe rolls back to the shared checkpoint; party cap;
    // leave/rejoin keeps the seat.
    {
        CoopCampaign wipe;
        CHECK(wipe.Start(makeMission(), Difficulty::Veteran, 1,
                         "Host", {0, 0, 0}));
        CHECK(wipe.Join(2, "Guest").accepted);
        wipe.Tick(0.1f, {frame(1, {10, 0, 0}), frame(2, {10, 1, 0})});
        CHECK(wipe.run().objectiveIndex() == 1);
        for (int i = 0; i < 40; ++i) // spawn protection expires
            wipe.Tick(0.1f,
                      {frame(1, {10, 0, 0}), frame(2, {10, 1, 0})});
        wipe.PlayerLethalDamage(1); // downed (teammate up)
        CHECK(wipe.Player(1)->state == CoopPlayerState::Downed);
        wipe.PlayerLethalDamage(2); // nobody up -> wipe
        CHECK(wipe.run().objectiveIndex() == 1); // checkpoint obj
        CHECK(wipe.run().stats().deaths == 1);
        CHECK(wipe.Player(1)->state == CoopPlayerState::Alive);
        CHECK(wipe.Player(2)->state == CoopPlayerState::Alive);
        CHECK((wipe.Player(1)->position - ne::Vec3{10, 0, 0})
                  .Length() < 3.0f);
        bool sawWipe = false;
        for (const CoopEvent& e : wipe.DrainEvents())
            if (e.kind == CoopEvent::Kind::TeamWiped) sawWipe = true;
        CHECK(sawWipe);
        CHECK(wipe.Join(3, "Third").accepted);
        CHECK(wipe.Join(4, "Fourth").accepted);
        auto refused = wipe.Join(5, "Fifth");
        CHECK(!refused.accepted);
        CHECK(refused.reason.find("full") != std::string::npos);
        wipe.Leave(4);
        CHECK(wipe.Join(5, "Fifth").accepted);
        auto rejoined = wipe.Join(4, "Fourth");
        CHECK(!rejoined.accepted); // party full again
        wipe.Leave(5);
        rejoined = wipe.Join(4, "Fourth");
        CHECK(rejoined.accepted && rejoined.rejoined);
        CHECK(rejoined.slot == 3);
    }
    // Join-in-progress off refuses late joiners.
    {
        CoopConfig cfg;
        cfg.joinInProgress = false;
        CoopCampaign late;
        CHECK(late.Start(makeMission(), Difficulty::Regular, 1,
                         "Host", {0, 0, 0}, cfg));
        late.Tick(0.1f, {frame(1, {10, 0, 0})});
        CHECK(late.run().objectiveIndex() == 1);
        CHECK(!late.Join(2, "Late").accepted);
    }
    // Solo party of 1 wipes on death like the solo campaign.
    {
        CoopCampaign solo;
        CHECK(solo.Start(makeMission(), Difficulty::Regular, 1,
                         "Host", {0, 0, 0}));
        for (int i = 0; i < 40; ++i)
            solo.Tick(0.1f, {frame(1, {0, 0, 0})});
        solo.PlayerLethalDamage(1);
        CHECK(solo.Player(1)->state == CoopPlayerState::Alive);
        CHECK(solo.run().stats().deaths == 1);
    }
    std::printf("[coop] shared objectives/checkpoints/revive/"
                "wipe/join checks done\n");
}

// ---- horde mode (game/horde.h) ------------------------------------
static void TestHorde() {
    using namespace ne::game;
    HordeConfig cfg;
    // Wave plans escalate, boss every 5th, party adds bodies.
    {
        HordeWavePlan w1 = HordePlanForWave(1, 1, cfg);
        HordeWavePlan w5 = HordePlanForWave(5, 1, cfg);
        HordeWavePlan w10 = HordePlanForWave(10, 1, cfg);
        HordeWavePlan w10party = HordePlanForWave(10, 4, cfg);
        HordeWavePlan w40 = HordePlanForWave(40, 4, cfg);
        CHECK(w1.total >= 6 && !w1.bossWave);
        CHECK(w5.bossWave &&
              w5.Count(HordeEnemyKind::Brute) >= 1);
        CHECK(w10.total > w1.total);
        CHECK(w10party.total > w10.total);
        CHECK(w10.Count(HordeEnemyKind::Runner) > 0);
        CHECK(w10.Count(HordeEnemyKind::Elite) > 0);
        CHECK(w40.healthMul <= 6.0f && w40.damageMul <= 2.5f);
        CHECK(w40.maxAlive <= cfg.maxAliveCap);
        int sum = 0;
        for (int c : w10.counts) sum += c;
        CHECK(sum == w10.total);
    }
    auto frame = [](uint32_t id, ne::Vec3 pos, bool revive = false) {
        HordeFrame f;
        f.id = id;
        f.position = pos;
        f.reviveHeld = revive;
        return f;
    };
    auto clearWave = [&](HordeRun& run, uint32_t killer) {
        for (int i = 0; i < 4000 &&
                        run.phase() == HordePhase::Wave;
             ++i) {
            run.Tick(0.25f, {frame(killer, {0, 0, 0})});
            while (run.enemiesAlive() > 0)
                run.NotifyKill(killer, HordeEnemyKind::Grunt,
                               run.enemiesAlive() % 3 == 0);
        }
    };

    HordeRun run;
    cfg.firstShopSec = 20.0f;
    cfg.shopSec = 30.0f;
    cfg.startCurrency = 500;
    CHECK(run.Start(1, "Host", {0, 0, 0}, cfg));
    CHECK(run.phase() == HordePhase::Shop && run.wave() == 1);
    // Shop validation: full-health heal refused, medkit buys,
    // unknown item refused, funds deducted.
    CHECK(!run.Buy(1, "heal").ok);
    auto bought = run.Buy(1, "medkit");
    CHECK(bought.ok && bought.cost == 90);
    CHECK(run.Player(1)->currency == 410);
    CHECK(!run.Buy(1, "nope").ok);
    CHECK(!run.Buy(99, "medkit").ok);
    // Ready-up starts the wave early; shop closes.
    run.SetReady(1);
    CHECK(run.phase() == HordePhase::Wave);
    CHECK(!run.Buy(1, "medkit").ok);
    run.DrainEvents();
    // Spawn batches arrive, kills pay score + currency + combo.
    run.Tick(0.1f, {frame(1, {0, 0, 0})});
    int spawned = 0;
    for (const HordeEvent& e : run.DrainEvents())
        if (e.kind == HordeEvent::Kind::SpawnBatch)
            spawned += e.SpawnTotal();
    CHECK(spawned > 0 && run.enemiesAlive() == spawned);
    int cashBefore = run.Player(1)->currency;
    run.NotifyKill(1, HordeEnemyKind::Elite, true);
    CHECK(run.Player(1)->currency > cashBefore);
    CHECK(run.teamScore() > 0);
    CHECK(run.Player(1)->combo == 1);
    clearWave(run, 1);
    CHECK(run.phase() == HordePhase::Shop && run.wave() == 2);
    CHECK(run.Player(1)->kills >= run.plan().total - 1);
    // Repeatable upgrade price inflates; stacks apply.
    int price1 = run.PriceFor(1, *FindHordeShopItem("damage"));
    CHECK(run.Buy(1, "damage").ok);
    int price2 = run.PriceFor(1, *FindHordeShopItem("damage"));
    CHECK(price2 > price1);
    CHECK(run.Player(1)->damageMul > 1.09f);
    CHECK(run.ShopLines(1).size() ==
          HordeShopCatalog().size() + 2);
    // Snapshot roundtrip + HUD.
    std::string text = run.SerializeSnapshot();
    CHECK(text.size() < 900);
    HordeSnapshot snap;
    CHECK(HordeRun::ParseSnapshot(text, snap));
    CHECK(snap.valid && snap.wave == 2 &&
          snap.phase == HordePhase::Shop);
    CHECK(snap.HudLine().find("SHOP") != std::string::npos);
    CHECK(!HordeRun::ParseSnapshot("coop|1|junk", snap));
    // Best-wave persistence line.
    int bestWave = 0, bestScore = 0;
    CHECK(run.UpdateBest(bestWave, bestScore));
    CHECK(bestWave == 2 && bestScore == run.teamScore());
    int parsedWave = 0, parsedScore = 0;
    CHECK(HordeRun::ParseBest(
        HordeRun::FormatBest(bestWave, bestScore), parsedWave,
        parsedScore));
    CHECK(parsedWave == bestWave && parsedScore == bestScore);

    // Party: downed/revive, dead returns at the shop, game over
    // only when nobody is up.
    {
        HordeRun party;
        HordeConfig pcfg;
        pcfg.firstShopSec = 0.0f; // straight into wave 1
        pcfg.startCurrency = 0;
        CHECK(party.Start(1, "Host", {0, 0, 0}, pcfg));
        std::string reason;
        CHECK(party.Join(2, "Guest", &reason));
        CHECK(party.Player(2)->state == HordePlayerState::Dead);
        clearWave(party, 1);
        CHECK(party.phase() == HordePhase::Shop);
        CHECK(party.Player(2)->state == HordePlayerState::Alive);
        CHECK_NEAR(party.Player(2)->health, 50.0f, 0.1f);
        party.SetReady(1);
        CHECK(party.phase() == HordePhase::Shop); // guest not ready
        party.SetReady(2);
        CHECK(party.phase() == HordePhase::Wave);
        // Down the guest, host revives.
        party.PlayerLethalDamage(2);
        CHECK(party.Player(2)->state == HordePlayerState::Downed);
        for (int i = 0; i < 60; ++i)
            party.Tick(0.1f, {frame(1, {0, 0, 0}, true),
                              frame(2, {1, 0, 0})});
        CHECK(party.Player(2)->state == HordePlayerState::Alive);
        CHECK(party.Player(1)->revives == 1);
        // Finish the guest: dead until shop, run continues.
        party.PlayerLethalDamage(2);
        party.PlayerLethalDamage(2);
        CHECK(party.Player(2)->state == HordePlayerState::Dead);
        CHECK(party.phase() == HordePhase::Wave);
        // Host down with nobody up = game over.
        party.PlayerLethalDamage(1);
        CHECK(party.phase() == HordePhase::GameOver);
        CHECK(party.ResultsText().find("wave") !=
              std::string::npos);
    }
    // Revive token saves a solo player once.
    {
        HordeRun solo;
        HordeConfig scfg;
        scfg.firstShopSec = 20.0f;
        scfg.startCurrency = 1000;
        CHECK(solo.Start(1, "Host", {0, 0, 0}, scfg));
        CHECK(solo.Buy(1, "revive_token").ok);
        CHECK(!solo.Buy(1, "revive_token").ok); // max 1 stack
        solo.SetReady(1);
        solo.PlayerLethalDamage(1);
        CHECK(solo.phase() == HordePhase::Wave);
        CHECK(solo.Player(1)->state == HordePlayerState::Alive);
        CHECK(solo.Player(1)->reviveTokens == 0);
        solo.PlayerLethalDamage(1);
        CHECK(solo.phase() == HordePhase::GameOver);
    }
    // Shop timer auto-starts the wave.
    {
        HordeRun timed;
        HordeConfig tcfg;
        tcfg.firstShopSec = 1.0f;
        CHECK(timed.Start(1, "Host", {0, 0, 0}, tcfg));
        timed.Tick(0.6f, {frame(1, {0, 0, 0})});
        CHECK(timed.phase() == HordePhase::Shop);
        timed.Tick(0.6f, {frame(1, {0, 0, 0})});
        CHECK(timed.phase() == HordePhase::Wave);
    }
    std::printf("[horde] waves/score/shop/revive/gameover "
                "checks done\n");
}

// ---- protocol v6 mode channel + session wiring --------------------
static void TestCoopHordeNetAndSession() {
    using namespace ne;
    CHECK(net::kProtocolVersion == 7);
    net::NetServer server;
    server.SetServerName("Mode Host");
    // Snapshot set before Start is delivered to joiners.
    server.SetModeState("horde|1|1|1|0|5|20.0|0|SHOP");
    std::string error;
    if (!server.Start(0, 8, error)) {
        std::printf("note: UDP loopback unavailable, mode "
                    "channel checks skipped (%s)\n", error.c_str());
    } else {
        auto tickBoth = [&](net::NetClient& c, int frames) {
            for (int i = 0; i < frames; ++i) {
                server.Tick(1.0f / 60, nullptr);
                c.Tick(1.0f / 60);
            }
        };
        net::NetClient client;
        bool connected = false;
        if (client.Connect("127.0.0.1", server.Port(), "Guest",
                           error)) {
            for (int i = 0; i < 240 && !connected; ++i) {
                tickBoth(client, 1);
                connected =
                    client.State() == net::ClientState::Connected;
            }
        }
        if (!connected) {
            std::printf("note: UDP loopback unavailable, mode "
                        "channel client checks skipped\n");
            server.Stop();
        } else {
            tickBoth(client, 30);
            std::string state;
            CHECK(client.PollModeState(state));
            CHECK(state.rfind("horde|", 0) == 0);
            CHECK(client.ModeState() == state);
            // 1 Hz resend of the same snapshot dedupes.
            tickBoth(client, 180);
            CHECK(!client.PollModeState(state));
            // Changed snapshot arrives.
            server.SetModeState("coop|1|c1_first_drop|1|1|0|4|0|"
                                "10.0,0.0,0.0|0|0|-1|5|First Drop|"
                                "Reach|10 m|");
            tickBoth(client, 30);
            CHECK(client.PollModeState(state));
            CHECK(state.rfind("coop|", 0) == 0);
            // Client action reaches the host, identity stamped;
            // an immediate second action is rate-limited.
            client.SendModeAction("horde_buy:heal");
            client.SendModeAction("horde_ready");
            tickBoth(client, 30);
            net::ModeAction action;
            CHECK(server.PollModeAction(action));
            CHECK(action.text == "horde_buy:heal");
            CHECK(action.playerId == client.LocalPlayerId());
            CHECK(action.name == "Guest");
            CHECK(!server.PollModeAction(action));
            tickBoth(client, 30); // > 0.15 s
            client.SendModeAction("horde_ready");
            tickBoth(client, 30);
            CHECK(server.PollModeAction(action));
            CHECK(action.text == "horde_ready");
            // Oversize state truncates to the wire cap.
            server.SetModeState(std::string(2000, 'x'));
            CHECK(server.ModeState().size() ==
                  net::kMaxModeStateBytes);
            server.Stop();
        }
    }

    // MapSession wiring: horde waves spawn hostile bots, shop
    // buys apply, kills score; co-op session joins + snapshot.
    using namespace ne::app;
    using namespace ne::game;
    auto makeSession = [](MapSession& session) {
        session.match.botCount = 0;
        session.match.squadBotCount = 0;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.aircraftCount = 0;
        session.match.dropEnabled = false;
        session.match.airdropsEnabled = false;
        session.match.editorAutoLoad = false;
        std::string err;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          err));
        session.Spawn();
    };
    {
        MapSession session;
        makeSession(session);
        session.match.mode = ModeKind::Horde;
        session.match.hordeConfig.firstShopSec = 20.0f;
        session.match.hordeConfig.startCurrency = 500;
        CHECK(session.StartHorde(0));
        CHECK(session.HordeActive());
        CHECK(session.Horde().phase() == HordePhase::Shop);
        CHECK(session.HordeBuy("medkit").ok);
        CHECK(session.HordeBuy("gun_smg").ok);
        CHECK(session.CurrentWeaponId() == 1);
        session.HordeReady();
        CHECK(session.Horde().phase() == HordePhase::Wave);
        MapInput in;
        for (int i = 0; i < 30; ++i) session.Tick(in, 1.0f / 60);
        int hordeBots = 0;
        for (const Bot& bot : session.Bots())
            if (bot.horde && bot.alive) hordeBots += 1;
        CHECK(hordeBots > 0);
        CHECK(session.Horde().enemiesAlive() == hordeBots);
        for (size_t i = 0; i < session.Bots().size(); ++i) {
            Bot& bot = session.Bots()[i];
            if (bot.horde && bot.alive)
                session.DamageBot(bot, 100000.0f, 0);
        }
        CHECK(session.Horde().teamScore() > 0);
        CHECK(session.HordeHudLines().size() > 1);
        CHECK(session.SerializeHordeSnapshot().rfind("horde|", 0) ==
              0);
        // Joiner mirror renders the same snapshot.
        MapSession mirror;
        makeSession(mirror);
        CHECK(mirror.ApplyHordeSnapshotText(
            session.SerializeHordeSnapshot()));
        CHECK(mirror.HordeMirrorActive());
        CHECK(!mirror.HordeHudLines().empty());
    }
    {
        MapSession session;
        makeSession(session);
        MissionDef def;
        def.id = "c1_first_drop";
        def.title = "Coop Session";
        ObjectiveDef reach;
        reach.id = "reach";
        reach.title = "Reach";
        reach.kind = ObjectiveKind::Reach;
        reach.position = {3, 0, 0};
        reach.radius = 2;
        reach.checkpointAfter = true;
        ObjectiveDef extract;
        extract.id = "extract";
        extract.title = "Extract";
        extract.kind = ObjectiveKind::Extract;
        extract.position = {-3, 0, 0};
        extract.radius = 2;
        def.objectives = {reach, extract};
        CHECK(session.StartCoopCampaign(def, Difficulty::Regular,
                                        7));
        CHECK(session.CoopActive() && session.CampaignActive());
        auto joined = session.CoopJoin(8, "Guest");
        CHECK(joined.accepted);
        CHECK(session.Coop().ConnectedCount() == 2);
        std::string text = session.SerializeCoopSnapshot();
        CHECK(text.rfind("coop|", 0) == 0);
        MapSession mirror;
        makeSession(mirror);
        CHECK(mirror.ApplyCoopSnapshotText(text));
        CHECK(mirror.CoopMirrorActive());
        CHECK(mirror.CoopHudLines().size() >= 3);
        // Local player reaching the objective advances the shared
        // run (mirror copy follows).
        session.player.s.position = {3, 0, 0};
        MapInput in;
        for (int i = 0; i < 10; ++i) session.Tick(in, 1.0f / 60);
        CHECK(session.Coop().run().objectiveIndex() == 1);
        CHECK(session.Campaign().objectiveIndex() == 1);
    }
    std::printf("[coop-horde-net] mode channel + session wiring "
                "checks done\n");
}


// ---- protocol v7 bot replication + horde purchase application ----
static void TestBotReplicationAndHordePurchase() {
    using namespace ne;
    CHECK(net::kProtocolVersion == 7);

    // Wire: bot entity round-trips kind/subKind/flags and a
    // brute-scale health pool; delta carries the death flip.
    {
        net::Snapshot snap;
        snap.tick = 60;
        net::EntityState bot;
        bot.id = net::kBotEntityIdBase + 5;
        bot.kind = net::EntityKind::Bot;
        bot.subKind = uint8_t(game::HordeEnemyKind::Brute);
        bot.flags = net::kEntityFlagElite |
                    net::kEntityFlagCampaign;
        bot.position = {12, -8, 0};
        bot.yawDeg = 179.0f;
        bot.health = 1800.0f;
        bot.maxHealth = 2400.0f;
        bot.alive = true;
        bot.weaponId = 2;
        bot.squadId = 9;
        bot.squadSlot = 0;
        snap.entities.push_back(bot);
        net::BitWriter w;
        net::WriteSnapshot(w, snap, nullptr);
        net::BitReader r{w.data.data(), w.data.size()};
        net::Snapshot decoded;
        CHECK(net::ReadSnapshot(r, decoded, nullptr));
        CHECK(decoded.entities.size() == 1);
        const net::EntityState& d = decoded.entities[0];
        CHECK(d.IsBot());
        CHECK(d.subKind ==
              uint8_t(game::HordeEnemyKind::Brute));
        CHECK((d.flags & net::kEntityFlagElite) != 0);
        CHECK_NEAR(d.health, 1800.0f, 2.0f);
        CHECK_NEAR(d.maxHealth, 2400.0f, 2.0f);
        CHECK_NEAR(d.HealthFrac01(), 0.75f, 0.01f);
        // Death delta against the alive baseline.
        net::Snapshot dead = snap;
        dead.tick = 63;
        dead.entities[0].alive = false;
        dead.entities[0].health = 0.0f;
        net::BitWriter w2;
        net::WriteSnapshot(w2, dead, &snap);
        net::BitReader r2{w2.data.data(), w2.data.size()};
        net::Snapshot decoded2;
        CHECK(net::ReadSnapshot(r2, decoded2, &snap));
        CHECK(!decoded2.entities[0].alive);
        CHECK_NEAR(decoded2.entities[0].health, 0.0f, 1.0f);
        CHECK(decoded2.entities[0].IsBot());

        // Interpolation: midpoint, shortest-arc yaw through
        // +/-180, health lerp, despawn stops sampling.
        net::Snapshot moved = snap;
        moved.tick = 66;
        moved.entities[0].position = {18, -8, 0};
        moved.entities[0].yawDeg = -179.0f;
        moved.entities[0].health = 1200.0f;
        net::Interpolator interp;
        interp.renderDelaySec = 0.0f;
        interp.Push(snap);
        interp.Push(moved);
        net::EntityState mid;
        CHECK(interp.Sample(bot.id, 63.0f / 60.0f, 60.0f, mid));
        CHECK_NEAR(mid.position.x, 15.0f, 0.1f);
        CHECK(std::fabs(mid.yawDeg) > 179.0f); // not spun to 0
        CHECK_NEAR(mid.health, 1500.0f, 1.0f);
        net::Snapshot gone;
        gone.tick = 69;
        interp.Push(gone);
        CHECK(!interp.Sample(bot.id, 68.0f / 60.0f, 60.0f, mid));
    }

    // Loopback: bots in snapshots for a joiner, interpolation,
    // health/death, BotHit back to the host, relevance cap.
    {
        net::NetServer server;
        std::string error;
        if (!server.Start(0, 8, error)) {
            std::printf("note: UDP loopback unavailable, bot "
                        "replication checks skipped (%s)\n",
                        error.c_str());
        } else {
            auto makeBot = [](uint32_t key, Vec3 pos, float hp,
                              float maxHp, bool alive) {
                net::EntityState e;
                e.id = key; // host key, server maps wire id
                e.kind = net::EntityKind::Bot;
                e.position = pos;
                e.yawDeg = 45.0f;
                e.health = hp;
                e.maxHealth = maxHp;
                e.alive = alive;
                e.subKind =
                    uint8_t(game::HordeEnemyKind::Grunt);
                e.flags = net::kEntityFlagCampaign;
                return e;
            };
            server.SetBotEntities(
                {makeBot(41, {5, 0, 0}, 80, 100, true),
                 makeBot(42, {9, 0, 0}, 1800, 2400, true)});
            CHECK(server.BotEntities().size() == 2);
            CHECK(server.BotEntities()[0].id >=
                  net::kBotEntityIdBase);
            uint32_t wire41 = server.BotEntities()[0].id;
            CHECK(server.BotKeyForWireId(wire41) == 41);

            net::NetClient client;
            bool connected = false;
            if (client.Connect("127.0.0.1", server.Port(),
                               "Guest", error)) {
                for (int i = 0; i < 240 && !connected; ++i) {
                    server.Tick(1.0f / 60, nullptr);
                    client.Tick(1.0f / 60);
                    connected =
                        client.State() ==
                        net::ClientState::Connected;
                }
            }
            if (!connected) {
                std::printf("note: UDP loopback unavailable, bot "
                            "replication client checks skipped\n");
                server.Stop();
            } else {
            auto tickBoth = [&](int frames) {
                for (int i = 0; i < frames; ++i) {
                    server.Tick(1.0f / 60, nullptr);
                    client.Tick(1.0f / 60);
                }
            };
            tickBoth(60);
            // Joiner sees both bots; Players() stays human-only.
            CHECK(client.BotEntities().size() == 2);
            CHECK(client.Players().size() == 1);
            CHECK(client.Players()[0].isLocal);
            net::EntityState sampled;
            CHECK(client.SampleBot(wire41, sampled));
            CHECK(sampled.IsBot() && sampled.alive);
            CHECK_NEAR(sampled.health, 80.0f, 2.0f);

            // Bot moves + takes damage host-side: snapshot
            // health/position follow on the joiner.
            server.SetBotEntities(
                {makeBot(41, {7, 0, 0}, 35, 100, true),
                 makeBot(42, {9, 0, 0}, 1800, 2400, true)});
            // Wire id is stable across updates.
            CHECK(server.BotEntities()[0].id == wire41);
            tickBoth(60);
            bool saw35 = false;
            for (const auto& b : client.BotEntities())
                if (b.id == wire41 &&
                    std::fabs(b.health - 35.0f) < 2.0f &&
                    std::fabs(b.position.x - 7.0f) < 0.1f)
                    saw35 = true;
            CHECK(saw35);

            // Joiner hit reaches the host, identity stamped;
            // unknown bot ids are dropped server-side.
            client.SendBotHit(wire41, 35.0f, true, 0);
            client.SendBotHit(net::kBotEntityIdBase + 999, 10.0f,
                              false, 0);
            tickBoth(30);
            net::BotHitEvent hit;
            CHECK(server.PollBotHit(hit));
            CHECK(hit.botId == wire41);
            CHECK(hit.playerId == client.LocalPlayerId());
            CHECK(hit.name == "Guest");
            CHECK_NEAR(hit.damage, 35.0f, 0.5f);
            CHECK(hit.headshot);
            CHECK(!server.PollBotHit(hit));
            CHECK(server.Stats().botHitsDropped >= 1);
            CHECK(server.Stats().botEntitiesSent > 0);

            // Death replicates (alive=false body), then removal
            // despawns it on the joiner.
            server.SetBotEntities(
                {makeBot(41, {7, 0, 0}, 0, 100, false),
                 makeBot(42, {9, 0, 0}, 1800, 2400, true)});
            tickBoth(60);
            bool sawDead = false;
            for (const auto& b : client.BotEntities())
                if (b.id == wire41 && !b.alive) sawDead = true;
            CHECK(sawDead);
            server.SetBotEntities(
                {makeBot(42, {9, 0, 0}, 1800, 2400, true)});
            tickBoth(60);
            CHECK(client.BotEntities().size() == 1);
            CHECK(client.BotEntities()[0].id != wire41);

            // Relevance cap: 80 bots, snapshot budget keeps the
            // nearest ones and stays in the entity cap.
            std::vector<net::EntityState> many;
            for (int i = 0; i < 80; ++i)
                many.push_back(makeBot(
                    uint32_t(100 + i),
                    {float(i) * 10.0f, 0, 0}, 100, 100, true));
            server.SetBotEntities(many);
            tickBoth(60);
            CHECK(int(client.BotEntities().size()) <=
                  net::kMaxSnapshotEntities - 1);
            bool sawNearest = false, sawFarthest = false;
            for (const auto& b : client.BotEntities()) {
                uint32_t key = server.BotKeyForWireId(b.id);
                if (key == 100) sawNearest = true;
                if (key == 179) sawFarthest = true;
            }
            CHECK(sawNearest);
            CHECK(!sawFarthest);
            // Authoritative heal + armor damage scale (horde
            // purchases landing on the joiner's server body).
            uint32_t guestId = client.LocalPlayerId();
            server.DamagePlayer(guestId, 60.0f);
            server.HealPlayer(guestId, 50.0f);
            server.SetPlayerDamageScale(guestId, 0.5f);
            server.DamagePlayer(guestId, 20.0f);
            net::EntityState guestState;
            CHECK(server.PlayerState(guestId, guestState));
            CHECK_NEAR(guestState.health, 80.0f, 0.1f);
            server.Stop();
            }
        }
    }

    // MapSession: host exports bot bodies, joiner hit applies
    // with kill credit; remote-bot set carries death state.
    using namespace ne::app;
    using namespace ne::game;
    auto makeSession = [](MapSession& session) {
        session.match.botCount = 0;
        session.match.squadBotCount = 0;
        session.match.zoneEnabled = false;
        session.match.lootCount = 0;
        session.match.vehicleCount = 0;
        session.match.aircraftCount = 0;
        session.match.dropEnabled = false;
        session.match.airdropsEnabled = false;
        session.match.editorAutoLoad = false;
        std::string err;
        CHECK(LoadMapText("test_room", MakeRoomMap(), session.map,
                          err));
        session.Spawn();
    };
    {
        MapSession host;
        makeSession(host);
        host.match.mode = ModeKind::Horde;
        host.match.hordeConfig.firstShopSec = 20.0f;
        host.match.hordeConfig.startCurrency = 2000;
        CHECK(host.StartHorde(1));
        std::string reason;
        CHECK(host.HordeJoin(7, "Guest", &reason));
        host.HordeReadyFor(1);
        host.HordeReadyFor(7);
        CHECK(host.Horde().phase() == HordePhase::Wave);
        MapInput in;
        for (int i = 0; i < 30; ++i) host.Tick(in, 1.0f / 60);
        std::vector<BotBody> bodies = host.ExportBotBodies();
        CHECK(!bodies.empty());
        CHECK(bodies[0].alive && bodies[0].maxHealth > 0.0f);
        CHECK((bodies[0].flags & 4) != 0); // campaign/horde
        // Joiner kills the first bot: horde payout to joiner.
        int cashBefore = host.Horde().Player(7)->currency;
        uint32_t key = bodies[0].key;
        Vec3 nearPos = bodies[0].position + Vec3{3, 0, 0};
        CHECK(host.DamageBotByKey(key, 999.0f, 7, nearPos,
                                  true, 0));
        CHECK(host.Horde().Player(7)->kills == 1);
        CHECK(host.Horde().Player(7)->currency > cashBefore);
        // Dead body still exported for the death window.
        bool sawDead = false;
        for (const BotBody& b : host.ExportBotBodies())
            if (b.key == key && !b.alive && b.health == 0.0f)
                sawDead = true;
        CHECK(sawDead);
        // Refusals: dead bot, absurd damage, far shooter.
        CHECK(!host.DamageBotByKey(key, 10.0f, 7, nearPos,
                                   false, 0));
        if (bodies.size() > 1) {
            CHECK(!host.DamageBotByKey(bodies[1].key, 5000.0f, 7,
                                       nearPos, false, 0));
            CHECK(!host.DamageBotByKey(
                bodies[1].key, 10.0f, 7,
                bodies[1].position + Vec3{900, 0, 0}, false, 0));
        }

        // Joiner remote-bot set: death flip starts the fall,
        // hit flash on health drop, walk phase carries over.
        MapSession joiner;
        makeSession(joiner);
        RemoteBot rb;
        rb.id = 2048;
        rb.position = {2, 0, 0};
        rb.health = 100;
        rb.maxHealth = 100;
        rb.alive = true;
        joiner.SetRemoteBots({rb});
        CHECK(joiner.RemoteBots().size() == 1);
        rb.position = {4, 0, 0};
        rb.health = 40;
        joiner.SetRemoteBots({rb});
        CHECK(joiner.RemoteBots()[0].walkPhase > 0.0f);
        CHECK(joiner.RemoteBots()[0].hitFlash > 0.0f);
        rb.alive = false;
        rb.health = 0;
        joiner.SetRemoteBots({rb});
        CHECK(!joiner.RemoteBots()[0].alive);
        CHECK_NEAR(joiner.RemoteBots()[0].deathTime, 0.0f, 0.01f);
        joiner.Tick(in, 0.05f);
        CHECK(joiner.RemoteBots()[0].deathTime > 0.0f);
    }

    // Remote horde purchase application: host validates buys
    // for joiner 7; the snapshot shop segment applies each
    // purchase to the joiner body exactly once.
    {
        MapSession host;
        makeSession(host);
        host.match.mode = ModeKind::Horde;
        host.match.hordeConfig.firstShopSec = 60.0f;
        host.match.hordeConfig.startCurrency = 3000;
        CHECK(host.StartHorde(1));
        std::string reason;
        CHECK(host.HordeJoin(7, "Guest", &reason));

        MapSession joiner;
        makeSession(joiner);
        joiner.player.s.health = 40.0f;
        int medkits0 =
            joiner.Consumables().HealCount(HealKind::Medkit);
        int frags0 = joiner.Consumables().ThrowableCount(
            ThrowableKind::Frag);
        int reserve0 = joiner.WeaponAt(1).reserve;
        // Baseline snapshot (no purchases): nothing granted.
        CHECK(joiner.ApplyHordeSnapshotText(
            host.SerializeHordeSnapshot(), 7));
        CHECK(joiner.Consumables().HealCount(HealKind::Medkit) ==
              medkits0);
        // Host buys for the joiner (validated there). Heal
        // first: feed the joiner's hurt body frame so the host
        // row health is 40, buy dressing -> row 90.
        {
            RemotePlayer guest;
            guest.id = 7;
            guest.name = "Guest";
            guest.health = 40.0f;
            guest.alive = true;
            host.SetRemotePlayers({guest});
            MapInput in;
            host.Tick(in, 1.0f / 60);
            CHECK(host.HordeBuyFor(7, "heal").ok);
        }
        CHECK(host.HordeBuyFor(7, "medkit").ok);
        CHECK(host.HordeBuyFor(7, "ammo").ok);
        CHECK(host.HordeBuyFor(7, "grenade").ok);
        CHECK(host.HordeBuyFor(7, "armor").ok);
        CHECK(host.HordeBuyFor(7, "gun_smg").ok);
        CHECK(host.HordeBuyFor(7, "damage").ok);
        CHECK(host.HordeBuyFor(7, "speed").ok);
        CHECK(host.HordeBuyFor(7, "revive_token").ok);
        // Snapshot text carries the shop segment.
        std::string text = host.SerializeHordeSnapshot();
        CHECK(text.rfind("horde|2|", 0) == 0);
        CHECK(text.find("|b:7,") != std::string::npos);
        CHECK(joiner.ApplyHordeSnapshotText(text, 7));
        CHECK_NEAR(joiner.player.s.health, 90.0f, 0.1f);
        CHECK(joiner.Consumables().HealCount(HealKind::Medkit) ==
              medkits0 + 1);
        CHECK(joiner.Consumables().ThrowableCount(
                  ThrowableKind::Frag) == frags0 + 2);
        // Ammo crate: +240 to every slot (the SMG purchase
        // then re-inits slot 0 with its catalog reserve).
        CHECK(joiner.WeaponAt(1).reserve == reserve0 + 240);
        CHECK(joiner.PlayerGear().vest.level == 1);
        CHECK(joiner.PlayerGear().helmet.level == 1);
        CHECK(joiner.CurrentWeaponId() == 1); // SMG-9
        CHECK_NEAR(joiner.HordeMirrorDamageMul(), 1.1f, 0.01f);
        CHECK_NEAR(joiner.HordeMirrorSpeedMul(), 1.05f, 0.01f);
        CHECK(joiner.HordeMirrorReviveTokens() == 1);
        // Re-applying the same snapshot grants nothing twice.
        CHECK(joiner.ApplyHordeSnapshotText(text, 7));
        CHECK(joiner.Consumables().HealCount(HealKind::Medkit) ==
              medkits0 + 1);
        CHECK(joiner.WeaponAt(1).reserve == reserve0 + 240);
        // A second purchase applies once more, and only that.
        CHECK(host.HordeBuyFor(7, "medkit").ok);
        CHECK(joiner.ApplyHordeSnapshotText(
            host.SerializeHordeSnapshot(), 7));
        CHECK(joiner.Consumables().HealCount(HealKind::Medkit) ==
              medkits0 + 2);
        // Refused buy (unknown item) changes nothing.
        CHECK(!host.HordeBuyFor(7, "nope").ok);
        CHECK(joiner.ApplyHordeSnapshotText(
            host.SerializeHordeSnapshot(), 7));
        CHECK(joiner.Consumables().HealCount(HealKind::Medkit) ==
              medkits0 + 2);
        // Wrong local id: HUD only, no grants.
        MapSession other;
        makeSession(other);
        int otherMedkits =
            other.Consumables().HealCount(HealKind::Medkit);
        CHECK(other.ApplyHordeSnapshotText(
            host.SerializeHordeSnapshot(), 99));
        CHECK(other.Consumables().HealCount(HealKind::Medkit) ==
              otherMedkits);
    }
    std::printf("[bot-replication] snapshots/interp/hits + "
                "horde purchase application checks done\n");
}

// Retail XAnimParts layout + XAnimCalcParts port (cod_xanim.h):
// packed arrays consumed exactly, all categories, delta part,
// short-mode coarse index table. KisakCOD xanim_calc.cpp:251.
static void TestCodXAnimRetailParts() {
    using namespace ne::cod;
    XAnimParts parts;
    parts.numframes = 10;
    parts.bLoop = true;
    // rot cats 0..4 = 1 each (parts 0..4), trans 5,6,7 = 1 each
    // (parts 0,1,2), cat 8 = 2 (parts 3,4). Total 5 parts... use 9
    // names so trans bone bytes can name distinct parts.
    parts.boneCount[0] = 1; parts.boneCount[1] = 1;
    parts.boneCount[2] = 1; parts.boneCount[3] = 1;
    parts.boneCount[4] = 1; parts.boneCount[5] = 1;
    parts.boneCount[6] = 1; parts.boneCount[7] = 1;
    parts.boneCount[8] = 2; parts.boneCount[9] = 9;
    parts.partNames = {"p0","p1","p2","p3","p4","p5","p6","p7","p8"};
    // dataShort: cat1 tableSize, cat2 tableSize, cat3 zw, cat4
    // xyzw, cat5 tableSize, cat6 tableSize.
    parts.dataShort = {1, 1, 0, 32767, 0, 0, 0, 32767, 1, 1};
    parts.dataShortCount = uint16_t(parts.dataShort.size());
    // dataByte: cat1 idx, cat2 idx, cat5 bone+idx, cat6 bone+idx,
    // cat7 bone, cat8 bones.
    parts.dataByte = {0,10, 0,10, 5,0,10, 6,0,10, 7, 3,4};
    parts.dataByteCount = uint16_t(parts.dataByte.size());
    // randomDataShort: cat1 2 keys zw, cat2 2 keys xyzw,
    // cat6 2 keys ushort vec3.
    parts.randomDataShort = {0,32767, 32767,0,
                             0,0,0,32767, 32767,0,0,0,
                             0,0,0, 1000,0,0};
    parts.randomDataShortCount = uint32_t(parts.randomDataShort.size());
    // randomDataByte: cat5 2 keys byte vec3.
    parts.randomDataByte = {0,0,0, 200,0,0};
    parts.randomDataByteCount = uint16_t(parts.randomDataByte.size());
    // dataInt floats: cat5 mins+size, cat6 mins+size, cat7 vec3.
    auto pushF = [&](float f) {
        int32_t bits; std::memcpy(&bits, &f, 4);
        parts.dataInt.push_back(bits);
    };
    pushF(1); pushF(2); pushF(3); pushF(0.1f); pushF(0); pushF(0);
    pushF(0); pushF(0); pushF(0); pushF(0.01f); pushF(0); pushF(0);
    pushF(4); pushF(5); pushF(6);
    parts.dataIntCount = uint16_t(parts.dataInt.size());

    uint8_t animToModel[128];
    for (int i = 0; i < 128; ++i) animToModel[i] = uint8_t(i);
    DObjAnimMat mats[128]{};
    uint32_t ignore[4] = {0, 0, 0, 0};
    XAnimAudit audit;
    XAnimCalcParts(parts, animToModel, 0.5f, 1.0f, 1.0f, mats,
                   ignore, &audit);
    CHECK(audit.Exact(parts));
    CHECK(audit.badBone == 0);
    CHECK(audit.rotCategory[2] == 2 && audit.transCategory[5] == 5);
    // cat0 identity.
    CHECK(std::fabs(mats[0].quat[3] - 1.0f) < 0.001f);
    // cat2 at t=0.5: linear Vec4MadMad halfway (0,0,0,1)->(1,0,0,0).
    CHECK(std::fabs(mats[2].quat[0] - 0.5f) < 0.001f);
    CHECK(std::fabs(mats[2].quat[3] - 0.5f) < 0.001f);
    // cat5 trans: mins + size * raw byte lerp (100 at t=0.5):
    // x = 1 + 0.1*100 = 11 (NOT normalized by 255).
    CHECK(std::fabs(mats[5].trans[0] - 11.0f) < 0.01f);
    CHECK(std::fabs(mats[5].trans[1] - 2.0f) < 0.01f);
    // cat6 trans: x = 0.01 * 500 = 5.
    CHECK(std::fabs(mats[6].trans[0] - 5.0f) < 0.01f);
    // cat7 static, cat8 transWeight only.
    CHECK(std::fabs(mats[7].trans[2] - 6.0f) < 0.01f);
    CHECK(mats[3].transWeight == 1.0f && mats[3].trans[0] == 0.0f);

    // Delta part: XAnim_CalcDeltaForTime.
    parts.hasDelta = true; parts.bDelta = true;
    parts.deltaTrans.present = true;
    parts.deltaTrans.size = 1;
    parts.deltaTrans.smallTrans = true;
    parts.deltaTrans.mins[0] = 0;
    parts.deltaTrans.sizeVec[0] = 0.1f;
    parts.deltaTrans.indicesByte = {0, 10};
    parts.deltaTrans.framesByte = {0,0,0, 200,0,0};
    parts.deltaQuat.present = true;
    parts.deltaQuat.size = 1;
    parts.deltaQuat.indicesByte = {0, 10};
    parts.deltaQuat.frames = {0, 32767, 32767, 0};
    float rotDelta[2], posDelta[3];
    XAnimCalcDeltaForTime(parts, 0.5f, rotDelta, posDelta);
    CHECK(std::fabs(posDelta[0] - 10.0f) < 0.01f);
    CHECK(std::fabs(rotDelta[0] - 16383.5f) < 1.0f);
    CHECK(std::fabs(rotDelta[1] - 16383.5f) < 1.0f);
    XAnimCalcDeltaForTime(parts, 1.0f, rotDelta, posDelta);
    CHECK(std::fabs(posDelta[0] - 20.0f) < 0.01f);
    CHECK(rotDelta[0] == 32767.0f && rotDelta[1] == 0.0f);

    // Short mode + coarse table: numframes>=256, tableSize>=64.
    XAnimParts big;
    big.numframes = 300;
    big.boneCount[2] = 1; big.boneCount[9] = 1;
    big.partNames = {"p0"};
    big.dataShort = {100, 0, 0}; // tableSize, coarse[0], pad
    big.dataShortCount = 3;
    big.indexCount = 101;
    for (int i = 0; i <= 100; ++i)
        big.indicesShort.push_back(uint16_t(i * 3));
    for (int i = 0; i <= 100; ++i) {
        big.randomDataShort.push_back(0);
        big.randomDataShort.push_back(0);
        big.randomDataShort.push_back(0);
        big.randomDataShort.push_back(32767);
    }
    big.randomDataShortCount = uint32_t(big.randomDataShort.size());
    DObjAnimMat bigMats[128]{};
    XAnimAudit bigAudit;
    XAnimCalcParts(big, animToModel, 0.5f, 1.0f, 1.0f, bigMats,
                   ignore, &bigAudit);
    CHECK(bigAudit.Exact(big));
    CHECK(std::fabs(bigMats[0].quat[3] - 1.0f) < 0.001f);
}

int main() {
    TestMath();
    TestConfig();
    TestCod4Paths();
    TestExpressions();
    TestUiLayout();
    TestLobbyFlow();
    TestMapImport();
    TestMapSession();
    TestMapWeapons();
    TestAttachmentsLootInventory();
    TestBattleRoyale();
    TestBuiltinInflate();
    TestFastFile();
    TestSoundDecode();
    TestRetailStreamLayout();
    TestCodXAnimRetailParts();
    TestCommonMpAssetWalk();
    TestScanRejectsAnimNameFalseXModel();
    TestXModelWalkAndSaneBounds();
    TestXModelBlendBoneOffset();
    TestBlockAliasResolution();
    TestInsertedNonAssetSlots();
    TestExactWalkerBlocks();
    TestFollowSlotInVirtualArray();
    TestMapZoneAssetWalk();
    TestMaterialDecode();
    TestMaterialSlotCascadeAndIwd();
    TestTextureData();
    TestSynthAudio();
    TestSettingsProfile();
    TestGraphicsQuality();
    TestCosmeticsShopEmotes();
    TestSoundEvents();
    TestNetSerialization();
    TestTerrain();
    TestBuildings();
    TestVehicles();
    TestParachuteDrop();
    TestAircraftDamageRepair();
    TestEnvironmentWeatherEditor();
    TestSquadSystem();
    TestPostMatchAirdrop();
    TestSpectateTheater();
    TestProgressionRankedMissionsPass();
    TestTrainingCustomBots();
    TestSwimmingBoatsRoads();
    TestConsumablesGear();
    TestValidationDiscovery();
    TestGameModes();
    TestMapPresetsSeedEditor();
    TestPerformance();
    TestMatrixPackingDropCamera();
    TestPerfPlan();
    TestLodVariantsAndShadow();
    TestAssetPipeline();
    TestDedicatedServer();
    TestProtocolV4();
    TestLocalizationAccessibility();
    TestA11yWiring();
    TestArabicShaping();
    TestFontRendering();
    TestMods();
    TestModWeaponsPackageSync();
    TestCampaign();
    TestCampaignHost();
    TestCoopCampaign();
    TestHorde();
    TestCoopHordeNetAndSession();
    TestBotReplicationAndHordePurchase();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

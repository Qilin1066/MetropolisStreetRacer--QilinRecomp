// Metropolis Street Racer: the builds the recompiler knows (recomp/src/bootfile.hpp) and the
// disc `qilin identify` accepts (recomp/src/identify.hpp). The shared
// recompiler is the same in each port; this file is the game's own.
#include <array>
#include <cstdint>
#include <span>

#include "bootfile.hpp"
#include "game_places.hpp"
#include "identify.hpp"

namespace qilin {

namespace {

// MSR.BIN's start-a-program (0x8C02F68A): the launcher is replaced natively, and with it the
// library that hands over to it (msr/src/launcher.cpp; docs/disc-and-boot-analysis.md). Shinobi's
// settings queries, the language (0x8C1304BC) and the sound mode (0x8C13043E, set 0x8C130408):
// answered from msr.ini (msr/src/console.cpp). The game's two frame-rate setters, a picture every
// vertical blank (0x8C02D0D0) and every second one (0x8C02D0E6), and the task that counts its
// pictures and seconds (0x8C098278): msr/src/frame_rate.cpp.
constexpr uint32_t kMsrReplaced[] = {0x8C02D0D0u, 0x8C02D0E6u, 0x8C02F68Au, 0x8C098278u, 0x8C130408u, 0x8C13043Eu, 0x8C1304BCu};
// Wait loops: 0x8C12B980, in 0x8C12B8DE, waits for a bit of 0x8C5BE3FC to clear, calling entry 7 of
// the libraries' table at 0x8C5C35D4 (an rts) each time round; only an interrupt's handler clears
// it. The menus spend their time there (docs/runtime.md, "Waiting").
constexpr uint32_t kMsrIdle[] = {0x8C12B980u};
// The race clock's step, in 0x8C07E0A8: its milliseconds a picture (up, 0x8C07E0D2) and a
// countdown's (down, 0x8C07E108), each trunc(1000 / (pictures a second / 0x8C4B1DB2's halfword)).
constexpr uint32_t kMsrFrameSteps[] = {0x8C07E0D2u, 0x8C07E108u};
// Kept at the game's own frame rate when the port draws more pictures (msr/src/frame_rate.cpp;
// docs/runtime.md, "Frame rate"): the game's task runner (0x8C02CBBC, once a picture), which moves
// a timeline of the game's pictures on; the race's world step (0x8C03BAD4, a task: every car's
// step, their collisions, velocities from how far they moved), once for each of the game's
// pictures due, the pictures between interpolated; a car's step in it (0x8C03C14E, r4 the car),
// whose cars are the ones interpolated; the task after it that works out the cars' wheel and
// corner positions from their poses (0x8C03DCBC), once after each world step, on the poses it
// left; the race's presentation (0x8C074204: its title, the camera's sweep, the countdown), which
// counts pictures; the scenery's tasks, each stepped once a picture (below); the race's setup
// (0x8C03B3E2, a task: the cars put on the grid and settled) and a car's update (0x8C0AB7B8),
// which that setup calls on its own, at the game's rate throughout. The scenery: ANIM_TEXT,
// BIRDS, BOAT, CHOPPER, CONES, FLAGS, FOGSETUP, PARTICLE, PLANE, RAINDROPS, SEAGULL, SPARKS,
// SPRAY, STOPZONES, TRAFFIC, TRAIN and LANDSCAPE, the race's tasks (by the names in its task
// table) that read none of the game's timing. Drawn between their steps: the seagulls' drawing
// (0x8C04D834), from the seconds; the intro camera's callback (0x8C074532); the raindrops' drawing
// (0x8C04C5A8), whose camera latch moves a step at a time; the birds' drawing (0x8C03EC14), their
// wings between frames; the camera's drawing (0x8C01CC20), whose easing is a picture's; the cars'
// lights' fade (0x8C036310), which the cars' drawing calls every picture. And Time Zone Select's
// set-up (0x8C05AC5C), which opens the list at the zone the game keeps (0x8C1A4110, which its
// start-up sets to -8, Pacific time): msr/src/console.cpp starts it at the computer's zone.
// Then the busiest routines, written natively: the race's points and strips (msr/src/scene.cpp),
// and the file reader's unpacking and waits (msr/src/loading.cpp).
constexpr uint32_t kMsrWrapped[] = {
    0x8C02CBBCu, 0x8C03B3E2u, 0x8C03BAD4u, 0x8C03C14Eu, 0x8C03DCBCu, 0x8C03E6F8u, 0x8C03ECDCu,
    0x8C03F818u, 0x8C03FF9Cu, 0x8C041A90u, 0x8C04334Au, 0x8C04597Eu, 0x8C04AAF2u, 0x8C04B660u,
    0x8C04C7BCu, 0x8C04DA68u, 0x8C04E8F4u, 0x8C04EBFEu, 0x8C050D18u, 0x8C0511E6u, 0x8C0516CCu,
    0x8C074204u, 0x8C07660Cu, 0x8C0AB7B8u,
    0x8C04D834u, 0x8C074532u, 0x8C04C5A8u, 0x8C03EC14u, 0x8C01CC20u, 0x8C036310u, 0x8C05AC5Cu,
    0x8C0DE088u, 0x8C0DE138u, 0x8C0DE0E0u, 0x8C0944CCu, 0x8C0DC63Eu, 0x8C0DC586u,
    0x8C097054u, 0x8C02D972u, 0x8C02E30Eu, 0x8C02E388u};

// Code the game reaches only through a pointer kept in a literal pool, which the CFG's trials
// used to reject or fold into a neighbouring function (each would stop the game with "a jump or
// call to an address with no function"). The CFG now finds each of them by itself, by splitting
// the function that holds it (Cfg::splittable, docs/recompiler-core.md); they stay listed so
// that a change there that loses one is still covered:
// - 0x8C071C54: an object's step, stored by 0x8C071C98 and called at 0x8C085B06 (Test Drive, #12).
// - 0x8C0715E0: the same kind of step, stored by 0x8C071A50 (literal at 0x8C071BFC) and called at
//   0x8C085B06 (Test Drive, #9 and #12). It sets r4 and runs into 0x8C07160A, so it was found only
//   when the order of discovery allowed it.
// - 0x8C071ED4: a third step of the set, which ends in a branch to 0x8C07160A (#9).
// - 0x8C03217E: a list node's callback, stored at +56 by 0x8C0317F2 and called by 0x8C032136 and
//   0x8C03215A (which the CFG keeps inside 0x8C032120, so the trial of 0x8C03217E fails).
// - 0x8C05A01C: inside 0x8C059E94, which also passes it in r4 to 0x8C059E3A, which keeps it in
//   the object it makes.
// - 0x8C0B7DB4: inside 0x8C0B7D34, which also passes it in r5, beside 0x8C0B8154 in r4, to
//   0x8C0BE5E0.
// - 0x8C11BAEA: the 8-byte copy entry of the copy routine at 0x8C11BAE0, called with jsr through
//   r10 at 0x8C0298D6.
constexpr uint32_t kMsrExtraEntries[] = {0x8C071C54u, 0x8C0715E0u, 0x8C071ED4u, 0x8C03217Eu,
                                          0x8C05A01Cu, 0x8C0B7DB4u, 0x8C11BAEAu};

// The North American disc, MK-51012 V1.010, dated 2000-11-30. Hashes
// recorded from the Redump image in v0.3.0; docs/disc-and-boot-analysis.md
// has what was checked.
constexpr std::array<KnownBuild, 2> kKnownBuilds{{
    {"b5515a96ba7e67dc2dfe08b6adf7d99a4d6c95e7e9fb015fe1f70dffa59af0e9", "1ST_READ.BIN", "MK-51012", "V1.010",
     "Metropolis Street Racer (USA): launcher"},
    {"7780f031bc7124dd68e2b411daf5e6fb636589ab4ea9b36427531d95517d9888", "MSR.BIN", "MK-51012", "V1.010",
     "Metropolis Street Racer (USA): game", 0x8C0EE5BCu, kMsrReplaced, kMsrIdle, kMsrFrameSteps, kMsrWrapped,
     kMsrExtraEntries},
}};

// What the port's own parts work on in each build (game_places.hpp): Shinobi's settings queries
// and their work area, the launcher's start-a-program, start-up's unhandled-exception reporter,
// the frame-rate setters (also found by their shape: msr/recomp/game_places.cpp) and the picture
// count, and the view the widescreen widens, with the camera's drawing and the game's projection
// copy and multiply.
constexpr msr::GamePlaces kGamePlaces[] = {
    {.sha256 = "7780f031bc7124dd68e2b411daf5e6fb636589ab4ea9b36427531d95517d9888",
     .settings_work_area = 0x8C151E08u, .get_language = 0x8C1304BCu, .get_sound_mode = 0x8C13043Eu, .set_sound_mode = 0x8C130408u,
     .start_program = 0x8C02F68Au, .argument_block = 0x8C1101F0u, .unhandled_exception = 0x8C122F1Cu,
     .frame_rate = {.every_blank = 0x8C02D0D0u, .every_second_blank = 0x8C02D0E6u, .blanks_per_picture = 0x8C1AC2B4u,
                    .pictures_per_second = 0x8C1BB95Cu, .refresh = 0x8C1BB960u},
     .count_pictures = 0x8C098278u, .view = 0x8C1AC3F0u, .camera_draw = 0x8C01CC20u,
     .copy_projection = 0x8C0979B0u, .multiply = 0x8C097A4Au, .time_zone_select = 0x8C05AC5Cu, .time_zone = 0x8C1A4110u,
     .scene = {.points = 0x8C0DE088u, .points_clipped = 0x8C0DE138u, .vertices = 0x8C0DE0E0u, .strips = 0x8C0944CCu,
               .indexed = 0x8C0DC63Eu, .indexed_reversed = 0x8C0DC586u, .number_records = 0x8C09424Eu, .field = 0x8C0987B8u,
               .view = 0x8C1AC3F0u, .lists = 0x8C1ADC5Cu, .facing_only = 0x8C1147E0u},
     .loading = {.unpack_byte = 0x8C097054u, .read_byte = 0x8C02E76Cu, .wait_done = 0x8C02D972u, .read_ahead = 0x8C02E30Eu,
                 .next_sector = 0x8C02E388u, .done = 0x8C1239C8u, .status = 0x8C120DFCu, .request = 0x8C120D50u,
                 .reader = 0x8C4E2268u, .reads = 0x8C4F37A4u},
     .race = {.task_runner = 0x8C02CBBCu, .run_chain = 0x8C02CF0Cu, .setup = 0x8C03B3E2u, .world_step = 0x8C03BAD4u,
              .car_step = 0x8C03C14Eu, .corners = 0x8C03DCBCu, .car_update = 0x8C0AB7B8u, .light_fade = 0x8C036310u,
              .presentation = 0x8C074204u, .animated_text = 0x8C03E6F8u, .birds = 0x8C03ECDCu, .boats = 0x8C03F818u,
              .chopper = 0x8C03FF9Cu, .cones = 0x8C041A90u, .flags = 0x8C04334Au, .fog = 0x8C04597Eu,
              .particles = 0x8C04AAF2u, .plane = 0x8C04B660u, .raindrops = 0x8C04C7BCu, .seagulls = 0x8C04DA68u,
              .sparks = 0x8C04E8F4u, .spray = 0x8C04EBFEu, .stop_zones = 0x8C050D18u, .traffic = 0x8C0511E6u,
              .train = 0x8C0516CCu, .landscape = 0x8C07660Cu,
              .seagulls_draw = 0x8C04D834u, .intro_camera = 0x8C074532u, .raindrops_draw = 0x8C04C5A8u, .birds_draw = 0x8C03EC14u,
              .paused = 0x8C53B380u, .picture_count = 0x8C54571Cu, .seconds = 0x8C545718u, .random_seed = 0x8C114888u,
              .player = 0x8C51F79Cu, .viewport = 0x8C10AD99u,
              .sky_turn = 0x8C53B50Cu, .flag_list = 0x8C528864u, .cone_list = 0x8C5287F8u,
              .plane_count = 0x8C52ACD4u, .plane_list = 0x8C52ACD8u, .train_count = 0x8C536854u, .train_list = 0x8C536858u,
              .chopper_count = 0x8C5286CCu, .chopper_list = 0x8C5286D0u, .boat_count = 0x8C5286A8u, .boat_list = 0x8C5286ACu,
              .traffic_count = 0x8C536830u, .traffic_list = 0x8C536834u, .flock_count = 0x8C528670u, .flock_list = 0x8C528674u,
              .wing_table = 0x8C528680u, .spark_list = 0x8C530DD4u, .spray_first = 0x8C5367D8u, .spray_nodes = 0x8C532094u,
              .weather = 0x8C1A3F34u, .drops = 0x8C52AFACu, .rain_camera = 0x8C52AE80u, .rain_camera_before = 0x8C52AD80u,
              .live_camera = 0x8C1AC3E8u, .intro_view = 0x8C53B3A0u, .shot_fraction = 0x8C114318u,
              .camera_scale = 0x8C10A014u, .scale_targets = 0x8C1146FCu, .scale_choice = 0x8C1146F4u,
              .sway_on = 0x8C1AC394u, .sway_angle = 0x8C10A03Cu}},
};

}  // namespace

std::span<const KnownBuild> known_builds() { return kKnownBuilds; }

namespace {

// Another region's disc, lifted unchecked: what of the port's own parts is found in it
// (game_places.hpp), replaced and wrapped as the known build's are. (Registered here, where
// qilin lift's known_build calls pull this file in.)
struct RegisterUnchecked {
    RegisterUnchecked() {
        g_find_unchecked_parts = [](std::span<const uint8_t> program, uint32_t base, std::span<const uint32_t> functions) {
            msr::UncheckedParts found = msr::find_unchecked_parts(program, base, functions);
            return UncheckedBuild{std::move(found.replaced), std::move(found.wrapped), std::move(found.idle),
                                  std::move(found.frame_steps), std::move(found.extra_entries), found.setjmp};
        };
    }
} g_register_unchecked;

}  // namespace

}  // namespace qilin

const msr::GamePlaces* msr::game_places(std::string_view sha256) {
    for (const GamePlaces& p : qilin::kGamePlaces)
        if (p.sha256 == sha256) return &p;
    return nullptr;
}

namespace qilin {

std::span<const SupportedDisc> supported_discs() {
    // The North American disc (above): MSR.BIN is the game, lifted;
    // 1ST_READ.BIN, the launcher, is replaced natively and not lifted.
    static const SupportedDisc kDiscs[] = {
        {"Metropolis Street Racer (USA)", "MK-51012", "V1.010", "MSR.BIN", known_sha256("MSR.BIN", "MK-51012"), "METROPOLIS STREET RACER",
         "https://github.com/Qilin1066/MetropolisStreetRacer--QilinRecomp/issues",
         "Your disc will do. The port looks in it for everything it adds to the game (the wide picture, higher frame rates, faster "
         "loading) and uses what it finds; msr.log says what it goes without. It may still stop where the North American disc doesn't."},
    };
    return kDiscs;
}

}  // namespace qilin

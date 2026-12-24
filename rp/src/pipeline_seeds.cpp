// Each game's pipeline seed (game.hpp's pipeline_seed): the pipelines its test runs used, so a
// first session compiles a sport's pipelines as the game starts, not as the sport begins. One file
// a game: a seed in the shared renderer had every game compile the others' pipelines too. The keys
// hold no sample count (the renderer compiles them at the MSAA setting in use), so one seed serves
// every setting.
//
// To make one again: play (or script) the game's scenes from an empty user folder, then
// python tools/make_pipeline_seed.py rp/src/pipeline_seed_<game>.inc <user folder>/pipelines.keys ...
#include "game.hpp"

namespace rp {
namespace {
namespace seed_wii_sports {
#include "pipeline_seed_wii_sports.inc"
}  // namespace seed_wii_sports
}  // namespace

std::span<const uint8_t> pipeline_seed(Family family) {
    switch (family) {
        case Family::wii_sports: return {seed_wii_sports::kPipelineSeed, sizeof seed_wii_sports::kPipelineSeed};
        case Family::wii_play:
        case Family::wii_sports_resort: break;  // (none yet)
    }
    return {};
}

}  // namespace rp

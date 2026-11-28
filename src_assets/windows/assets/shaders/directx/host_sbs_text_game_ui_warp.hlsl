// The Game 3D text-game route: the pin weight is the text coverage the game's own helper reports.
#define HOST_SBS_TEXT_GAME_PIN 1
// The rule the text plane shares with Host 3D subtitles, and the contract its times come from.
// They are included here so that the subtitle route's own sources stay as they are.
#include "include/depth_coordinate_v2_contract.generated.hlsl"
#include "include/text_plane_rule.hlsl"
#include "host_sbs_shared_ui_warp.hlsl"

/* Every override of the game's code in port/overrides/, a row each (b3 row
 * 9b): its address, the file that defines it, the game's function by what
 * it does, why it is overridden, and the bytes the game's own return pops:
 * its return address and the arguments a stdcall or thiscall function takes
 * off (4 for a cdecl one, or one with none), or 0 for one the game never
 * returns from. An override's path that returns without the game's body
 * must pop as many (tools/override_ret.py follows each path; b3 row 63 has
 * them return through one helper that reads this table).
 *
 * The bytes are the game's own `ret`s, read from a lift of every function's
 * body; tools/test_override_table.py checks the rows against the overrides
 * the files define and the pops against each override's own by hand, and,
 * where port/recomp/gen holds the game's bodies, against their `ret`s.
 *
 * OVERRIDE_TABLE(X) calls X(address, file, name, reason, pops) for each row,
 * by file and then address. */

#ifndef OVERRIDE_TABLE_H
#define OVERRIDE_TABLE_H

#define OVERRIDE_TABLE(X) \
    /* camera.c */ \
    X(0x00012C80u, "camera.c", "the frame's draw", "the game's area set back after it; the draws counted by where they come from", 12) \
    X(0x0003BCD0u, "camera.c", "an object's distance gate", "Draw distance's step (draw_distance.c)", 8) \
    X(0x000402C0u, "camera.c", "a Misc group object's draw", "Far buildings (draw_distance.c): the Misc group logged", 8) \
    X(0x00040300u, "camera.c", "a Misc group object's draw", "Far buildings (draw_distance.c): the Misc group logged", 8) \
    X(0x000435B0u, "camera.c", "an object's distance gate", "Draw distance's step (draw_distance.c)", 8) \
    X(0x00044E80u, "camera.c", "the sun flare's test for what blocks it", "the sun's glare behind walls (known bug 86, sun_flare.c)", 4) \
    X(0x00044F00u, "camera.c", "the sun flare's sprites' colours", "the blocked sprite left out (known bug 86, sun_flare.c)", 12) \
    X(0x0006A970u, "camera.c", "the area set made from an eye", "the free camera's and photo mode's eye in no area, and Far buildings (draw_distance.c)", 8) \
    X(0x0006AC10u, "camera.c", "whether an area is in the set", "your own skater drawn whole by the free camera (known bug 61)", 8) \
    X(0x0006BA80u, "camera.c", "the map's shadows", "Far buildings (draw_distance.c): the widened set's shadows", 4) \
    X(0x000A28B0u, "camera.c", "a camera's update", "the free camera's view after the game's (freecam.c); counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A2960u, "camera.c", "the follow camera's draw", "photo mode's eye (photo_mode.c) and the area set's camera; counted for the camera log (JSRF_CAM_LOG)", 8) \
    X(0x000A3A70u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A3BD0u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A3D10u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A3E50u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A4100u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A4890u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A4C30u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 12) \
    X(0x000A4D80u, "camera.c", "a camera method", "the boost's haze widened (known bug 2); counted for the camera log (JSRF_CAM_LOG)", 20) \
    X(0x000A5070u, "camera.c", "the follow camera's update", "the camera log (JSRF_CAM_LOG), the free camera and playback's camera ticks", 4) \
    X(0x000A58B0u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A58C0u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A58E0u, "camera.c", "a camera mode's switch, keeping the heading", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A59B0u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A5A00u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A5A70u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A5AC0u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A5AF0u, "camera.c", "a camera method", "counted for the camera log (JSRF_CAM_LOG)", 4) \
    X(0x000A6100u, "camera.c", "the follow camera's eye, placed", "the follow camera's walls (camera_walls.c) and the free camera (freecam.c)", 4) \
    X(0x000B9B50u, "camera.c", "an object's near, fading or far test", "Draw distance's step (draw_distance.c)", 4) \
    X(0x000B9C70u, "camera.c", "the fade's alpha from a depth", "Draw distance's step (draw_distance.c)", 4) \
    X(0x000C1340u, "camera.c", "a model's near, middle and far pick", "Draw distance's step (draw_distance.c)", 24) \
    X(0x000C29C0u, "camera.c", "a crowd person's gate", "Draw distance's step (draw_distance.c)", 8) \
    X(0x000C2FE0u, "camera.c", "a crowd person's draw", "Draw distance's step (draw_distance.c)", 4) \
    X(0x000C39E0u, "camera.c", "a crowd person's walk", "Draw distance's step (draw_distance.c)", 4) \
    X(0x000C3A20u, "camera.c", "a crowd person's step", "Draw distance's step (draw_distance.c)", 4) \
    X(0x000E3930u, "camera.c", "a part's draw on its layer", "Draw distance's step (draw_distance.c)", 8) \
    X(0x000E3BB0u, "camera.c", "a part's draw on its layer", "Draw distance's step (draw_distance.c)", 8) \
    X(0x001BA8F0u, "camera.c", "the backdrop's draw", "Far buildings (draw_distance.c): the backdrop's depth", 4) \
    X(0x001BAA50u, "camera.c", "a map piece's pass", "Far buildings (draw_distance.c): the map's passes", 4) \
    /* cutscenes.c */ \
    X(0x00023790u, "cutscenes.c", "a scene's update", "Skip cutscenes (cutscene_skip.c)", 4) \
    X(0x0003A8C0u, "cutscenes.c", "a rival preview's update", "Skip cutscenes for the previews (known bug 82, cutscene_skip.c)", 8) \
    /* events.c */ \
    X(0x000256A0u, "events.c", "the event manager's command", "the display set's held letting go done first (known bug 87); the talk log (JSRF_TALK_LOG)", 4) \
    X(0x000256C0u, "events.c", "the event manager's question", "the display set's held letting go done first (known bug 87); the talk log (JSRF_TALK_LOG)", 4) \
    X(0x00038460u, "events.c", "the event manager's start of a talk event", "the talk log (JSRF_TALK_LOG)", 8) \
    X(0x00039BE0u, "events.c", "a story flag set", "the flags' log (JSRF_FLOW_LOG)", 8) \
    X(0x0004A6F0u, "events.c", "the zone test", "the zones' log (JSRF_FLOW_LOG)", 4) \
    X(0x00052780u, "events.c", "the stage script's talk op", "the talk log (JSRF_TALK_LOG)", 4) \
    X(0x00057DE0u, "events.c", "the stage's blocking-entry list", "the triggers' log (JSRF_FLOW_LOG)", 4) \
    X(0x000585E0u, "events.c", "an event trigger's run", "the triggers' log (JSRF_FLOW_LOG)", 12) \
    X(0x0005B3F0u, "events.c", "the stage script's walk", "the mission script's log (JSRF_FLOW_LOG)", 4) \
    X(0x0006C680u, "events.c", "a character in a scene's zone, asked", "the talk log (JSRF_TALK_LOG)", 12) \
    X(0x0006D9A0u, "events.c", "the talk display made", "the talk log (JSRF_TALK_LOG)", 32) \
    X(0x00080BD0u, "events.c", "a character's update, its talk point", "the talk log (JSRF_TALK_LOG)", 4) \
    /* flow.c */ \
    X(0x000127C0u, "flow.c", "the game manager's variable set", "the player log (JSRF_PLAYER_LOG)", 12) \
    X(0x0002D8D0u, "flow.c", "the graffiti sheet 0 written", "the game's resource loads checked (resource_load.c), and random graffiti (random_graffiti.c)", 4) \
    X(0x0002D950u, "flow.c", "the graffiti sheet 1 written", "the game's resource loads checked (resource_load.c), and random graffiti (random_graffiti.c)", 4) \
    X(0x0002D9D0u, "flow.c", "a ready-made graffiti sheet copied", "the game's resource loads checked (resource_load.c)", 8) \
    X(0x0002DA70u, "flow.c", "a texture copied into the graffiti sheet", "the game's resource loads checked (resource_load.c)", 12) \
    X(0x00032C70u, "flow.c", "the character loader's step", "the game's resource loads checked (resource_load.c)", 4) \
    X(0x00046FD0u, "flow.c", "a storage device's record for the save menu", "the save menu's log ([SAVE])", 12) \
    X(0x0004AC80u, "flow.c", "the stage's load step", "the game's resource loads checked (resource_load.c), and playback's stage anchor", 4) \
    X(0x0004ACB0u, "flow.c", "the stage's load step", "the game's resource loads checked (resource_load.c)", 4) \
    X(0x00051FC0u, "flow.c", "the game flow's step", "test only: the flow's log and switches (JSRF_FLOW_LOG, JSRF_FLOW_GOTO)", 4) \
    X(0x00067E90u, "flow.c", "the save menu's update", "test only: the save menu's log", 4) \
    X(0x0007BDD0u, "flow.c", "the game flow's update", "a start at a story mission (missions.c)", 4) \
    X(0x0007E360u, "flow.c", "the opening cards' task", "Skip intro (intro.c)", 4) \
    X(0x000A6110u, "flow.c", "a player manager let go", "test only: the player log (JSRF_PLAYER_LOG)", 4) \
    X(0x000A6980u, "flow.c", "a player manager made", "test only: the player log (JSRF_PLAYER_LOG)", 20) \
    X(0x000A8370u, "flow.c", "the player spawner's update", "test only: the player log (JSRF_PLAYER_LOG)", 4) \
    X(0x0014C2B0u, "flow.c", "the game's random number drawn", "input playback's count of the draws (playback.c)", 4) \
    X(0x0014C2D0u, "flow.c", "the game's random number drawn", "input playback's count of the draws (playback.c)", 4) \
    /* gpu.c */ \
    X(0x001910E0u, "gpu.c", "how far the GPU is behind", "test only (JSRF_TEST_MAKESPACE_WAIT)", 4) \
    X(0x001912A0u, "gpu.c", "D3D's KickOff", "the GPU's thread polled without sleeping, and woken for the new put", 4) \
    X(0x00191440u, "gpu.c", "D3D's wait for the GPU", "a sleep on the fence in place of the spin (nv2a_pb_exec.c)", 12) \
    /* graffiti.c */ \
    X(0x00025310u, "graffiti.c", "the display holder's update", "random graffiti (random_graffiti.c): a soul's builds in play", 4) \
    X(0x0002D040u, "graffiti.c", "the graffiti sheet's textures let go", "random graffiti (random_graffiti.c)", 8) \
    X(0x0002D240u, "graffiti.c", "the graffiti sheet builder's start", "random graffiti (random_graffiti.c)", 8) \
    X(0x00039E80u, "graffiti.c", "a graffiti soul's design marked as got", "random graffiti (random_graffiti.c)", 8) \
    X(0x0003A7F0u, "graffiti.c", "the builder's stand-in design", "random graffiti (random_graffiti.c)", 20) \
    X(0x0003A820u, "graffiti.c", "a design's pick for the builder", "random graffiti (random_graffiti.c)", 16) \
    X(0x0003A840u, "graffiti.c", "the builder's stand-in design", "random graffiti (random_graffiti.c)", 20) \
    X(0x0003A870u, "graffiti.c", "whether a design is the player's own", "random graffiti (random_graffiti.c)", 16) \
    X(0x0003FEC0u, "graffiti.c", "a graffiti spot's update", "the spots' log (JSRF_SPOT_LOG)", 4) \
    X(0x00042EE0u, "graffiti.c", "a graffiti mesh's draw", "random graffiti (random_graffiti.c), and the graffiti log (JSRF_GRF_LOG)", 4) \
    X(0x0004AC00u, "graffiti.c", "the flow's ask for the sheet's textures", "random graffiti (random_graffiti.c)", 4) \
    X(0x000678B0u, "graffiti.c", "a save file written", "random graffiti (random_graffiti.c): the kept tags", 4) \
    X(0x000678D0u, "graffiti.c", "a save slot saved", "random graffiti (random_graffiti.c): the kept tags", 8) \
    X(0x00067940u, "graffiti.c", "a save slot loaded", "random graffiti (random_graffiti.c): the kept tags", 8) \
    /* hud.c */ \
    X(0x000FFFD0u, "hud.c", "the score and trick count's draw", "the recording's mark after the HUD (playback_mark.c), and the HUD widened", 8) \
    X(0x00101F20u, "hud.c", "the trick's name's draw", "the recording's mark after the HUD (playback_mark.c), and the HUD widened", 8) \
    X(0x00102DB0u, "hud.c", "a HUD digit and icon's draw", "the recording's mark after the HUD (playback_mark.c), and the HUD widened", 8) \
    X(0x00103AE0u, "hud.c", "a HUD two digits and icon's draw", "the recording's mark after the HUD (playback_mark.c), and the HUD widened", 8) \
    X(0x001040B0u, "hud.c", "a HUD pair of numbers' draw", "the recording's mark after the HUD (playback_mark.c), and the HUD widened", 8) \
    X(0x001045D0u, "hud.c", "a sliding message's draw", "the recording's mark after the HUD (playback_mark.c), and the HUD widened", 8) \
    X(0x00104AB0u, "hud.c", "the middle number's draw", "the recording's mark after the HUD (playback_mark.c), and the HUD widened", 8) \
    X(0x00109B70u, "hud.c", "the boost icon's draw", "the recording's mark after the HUD (playback_mark.c), and the HUD widened", 8) \
    X(0x0010A750u, "hud.c", "the rolling number's draw", "the recording's mark after the HUD (playback_mark.c), and the HUD widened", 8) \
    X(0x0010DC60u, "hud.c", "the spray cans' count's draw", "the recording's mark after the HUD (playback_mark.c), and the HUD widened", 8) \
    /* input.c */ \
    X(0x000A76E0u, "input.c", "the player manager's update", "the keys' way, the stick's angle (keyboard_move.c)", 4) \
    X(0x001BD5FFu, "input.c", "XGetDevices", "the pad answered from the host's pads (pad.c)", 8) \
    X(0x001BD621u, "input.c", "XGetDeviceChanges", "the pad answered from the host's pads (pad.c)", 16) \
    X(0x001C3BA1u, "input.c", "XInputOpen", "the pad answered from the host's pads (pad.c)", 20) \
    X(0x001C3C16u, "input.c", "XInputClose", "the pad answered from the host's pads (pad.c)", 8) \
    X(0x001C3C22u, "input.c", "XInputGetCapabilities", "the pad answered from the host's pads (pad.c)", 12) \
    X(0x001C3E14u, "input.c", "XInputGetState", "the pad answered from the host's pads (pad.c)", 12) \
    X(0x001C3E85u, "input.c", "XInputSetState", "the pad answered from the host's pads (pad.c)", 12) \
    X(0x001C3EBDu, "input.c", "XInputPoll", "the pad answered from the host's pads (pad.c)", 8) \
    /* menus.c */ \
    X(0x00025700u, "menus.c", "the display holder's get of a model", "the button prompts drawn flat (prompt_buttons.c)", 4) \
    X(0x0003D5D0u, "menus.c", "the font call", "the lines that name a control drawn with pictures (prompt_text.c), and the HUD widened", 4) \
    X(0x00047690u, "menus.c", "the models' draw", "the button prompts drawn flat (prompt_buttons.c), and the graffiti editor's parts widened", 12) \
    X(0x0005BD80u, "menus.c", "a model's node function", "the button prompts drawn flat (prompt_buttons.c)", 4) \
    X(0x0005BE50u, "menus.c", "a model's node function", "the button prompts drawn flat (prompt_buttons.c)", 4) \
    X(0x0005BF00u, "menus.c", "a model's node function", "the button prompts drawn flat (prompt_buttons.c)", 4) \
    X(0x0005C840u, "menus.c", "a model's node function", "the button prompts drawn flat (prompt_buttons.c)", 4) \
    X(0x0005C990u, "menus.c", "a model's node function", "the button prompts drawn flat (prompt_buttons.c)", 4) \
    X(0x0005CB90u, "menus.c", "a model's node function", "the button prompts drawn flat (prompt_buttons.c)", 4) \
    X(0x000689A0u, "menus.c", "the save and load menu's keys, every port", "the stick centred while the d-pad is held, so a key moves the cursor once", 4) \
    X(0x00069040u, "menus.c", "the save and load menu's keys, the active port", "the stick centred while the d-pad is held, so a key moves the cursor once", 4) \
    X(0x0006EC80u, "menus.c", "the message box's draw", "the button prompts drawn flat (prompt_buttons.c)", 8) \
    X(0x00074460u, "menus.c", "a list menu's keys", "the stick centred while the d-pad is held, so a key moves the cursor once", 4) \
    X(0x00077000u, "menus.c", "a list menu's keys", "the stick centred while the d-pad is held, so a key moves the cursor once", 4) \
    X(0x00079740u, "menus.c", "a list menu's keys", "the stick centred while the d-pad is held, so a key moves the cursor once", 4) \
    X(0x0007A170u, "menus.c", "a list menu's keys", "the stick centred while the d-pad is held, so a key moves the cursor once", 4) \
    X(0x0007DAE0u, "menus.c", "a list menu's keys", "the stick centred while the d-pad is held, so a key moves the cursor once", 4) \
    X(0x000F7F00u, "menus.c", "a header's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x000F9C40u, "menus.c", "a list menu's keys", "the stick centred while the d-pad is held, so a key moves the cursor once", 4) \
    X(0x000FA070u, "menus.c", "a list menu's keys", "the stick centred while the d-pad is held, so a key moves the cursor once", 4) \
    X(0x000FC370u, "menus.c", "the HUD signs' draw", "the HUD's signs widened (widescreen_hud.c)", 8) \
    X(0x00111320u, "menus.c", "the race preview's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x00112470u, "menus.c", "the race preview's course map's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x001129E0u, "menus.c", "the street pause menu's draw", "music info in pause (music_info.c), and the menu widened", 8) \
    X(0x001133A0u, "menus.c", "the other pause menu's draw", "music info in pause (music_info.c), and the menu widened", 8) \
    X(0x001137B0u, "menus.c", "a pause menu's 3D map's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x00114A80u, "menus.c", "a pause menu's 3D map's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x00115030u, "menus.c", "the GG notebook's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x00115A40u, "menus.c", "the graffiti save's character select's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x00115F40u, "menus.c", "the ticker's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x0011B680u, "menus.c", "a list menu's keys", "the stick centred while the d-pad is held, so a key moves the cursor once", 4) \
    /* poser.c */ \
    X(0x0005E7B0u, "poser.c", "the pose sampler", "the snapshot (JSRF_SNAP_VA)", 4) \
    X(0x0005EC20u, "poser.c", "the motion blender", "the snapshot (JSRF_SNAP_VA)", 4) \
    X(0x0005F0F0u, "poser.c", "the poser", "the snapshot (JSRF_SNAP_VA), and the camera log's counts", 4) \
    /* prompts.c */ \
    X(0x000131F0u, "prompts.c", "the frame's draw", "the skip prompt drawn at the frame's end (cutscene_skip.c)", 4) \
    X(0x00025740u, "prompts.c", "the display holder's letting go of a group", "held while the set loads for the prompt's A (known bug 87)", 4) \
    X(0x0003D610u, "prompts.c", "the font's draw of a line", "a line that names a control drawn in pieces (prompt_text.c)", 4) \
    X(0x0003D750u, "prompts.c", "the font's measure", "a line's width with its pictures (prompt_text.c)", 4) \
    X(0x00066550u, "prompts.c", "the loading screen's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x00066660u, "prompts.c", "the loading screen's draw under a message box", "the menu widened (widescreen_menus.c)", 8) \
    X(0x00071100u, "prompts.c", "VS mode's setup screen's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x0007D8B0u, "prompts.c", "the title's city draw", "the menu widened (widescreen_menus.c)", 4) \
    X(0x0007DA30u, "prompts.c", "the title's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x0010EC10u, "prompts.c", "the race time's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x0010F670u, "prompts.c", "the result screen's choice's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x0011A490u, "prompts.c", "the test run's course screen's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x0011AC50u, "prompts.c", "the garage's character select's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x0011C070u, "prompts.c", "the garage menu's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x0011C750u, "prompts.c", "the garage's test run menu's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x0011CF10u, "prompts.c", "the garage's options menu's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x0011D740u, "prompts.c", "the garage's practice menu's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x0011DD10u, "prompts.c", "the save and load menu's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x0011F7D0u, "prompts.c", "the garage's music menu's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x0011FEB0u, "prompts.c", "the garage's system menu's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x00127080u, "prompts.c", "the garage's graffiti menu's draw", "the menu widened (widescreen_menus.c)", 8) \
    X(0x001284F0u, "prompts.c", "the graffiti editor's ticker", "its pictures, and widened (prompt_text.c, widescreen_menus.c)", 8) \
    X(0x0012A640u, "prompts.c", "the graffiti editor's parts' draw", "the menu widened (widescreen_menus.c)", 4) \
    /* runtime.c */ \
    X(0x00011070u, "runtime.c", "the frame's walk of the task tree", "the task tree's dump (JSRF_TASK_DUMP)", 4) \
    X(0x00012770u, "runtime.c", "the fatal error handler", "the guest's call chain logged", 4) \
    X(0x00013A80u, "runtime.c", "a pass of the game's main loop", "the passes counted for playback and the soul indicator; the frame log (JSRF_FRAME_LOG)", 4) \
    X(0x00030490u, "runtime.c", "a mission's .bin load", "a mission's files redirected and logged (JSRF_MISSION)", 8) \
    X(0x00030690u, "runtime.c", "a mission's .dat load", "a mission's files redirected and logged (JSRF_MISSION)", 8) \
    X(0x0013B180u, "runtime.c", "the sound library's spin thread", "run outside the guest lock, as it never blocks", 0) \
    X(0x001497DCu, "runtime.c", "RtlAllocateHeap", "a block freed twice found (recomp_check.h)", 16) \
    X(0x00149F5Eu, "runtime.c", "RtlFreeHeap", "a block freed twice found (recomp_check.h)", 16) \
    X(0x0014A12Eu, "runtime.c", "RtlReAllocateHeap", "a block freed twice found (recomp_check.h)", 20) \
    X(0x0017CAB0u, "runtime.c", "_chkstk", "a frame size past reason logged", 4) \
    /* sound.c */ \
    X(0x0006F730u, "sound.c", "the disc error screen raised", "the sound's error code logged first (adx_err.c)", 4) \
    X(0x0007E830u, "sound.c", "a character's voice", "voice lines kept on the characters (voice_follow.c)", 4) \
    X(0x00116E30u, "sound.c", "the sound manager's update", "the frames counted for the sound's checks (adx_err.c)", 4) \
    X(0x001185B0u, "sound.c", "a voice line's place set", "voice lines kept on the characters (voice_follow.c)", 4) \
    X(0x00119540u, "sound.c", "a voice line played", "voice lines kept on the characters (voice_follow.c)", 4) \
    X(0x0013A6B0u, "sound.c", "ADXT_Stop", "the sound watchdog's recoveries checked (adx_err.c)", 4) \
    X(0x0013A9A0u, "sound.c", "a track's samples decoded", "the slots kept to the game's passes while playback runs (sound_keep.c)", 4) \
    X(0x0013B0A0u, "sound.c", "CRI's lock", "the guest lock's takes counted while it's held (JSRF_ADX_ERR_LOG)", 4) \
    X(0x0013B0E0u, "sound.c", "CRI's unlock", "the guest lock's takes counted while it's held (JSRF_ADX_ERR_LOG)", 4) \
    X(0x0013D250u, "sound.c", "a stream's restart from the top", "the sound watchdog's recoveries checked (adx_err.c)", 4) \
    X(0x0013D300u, "sound.c", "the sound library's watchdog check", "the watchdog's count for the [APU] line", 4) \
    X(0x00143240u, "sound.c", "CRI ADX's error report", "what it says logged", 4) \
    X(0x00144F60u, "sound.c", "ADX's block decode", "an output pointer into .data found (recomp_check.h)", 4) \
    X(0x001A1769u, "sound.c", "DirectSound's DSP doorbell", "no spin for the DSP's answer", 8) \
    X(0x001A200Du, "sound.c", "the APU's per-voice step", "a voice nobody owns passed over", 8) \
    /* widescreen.c */ \
    X(0x001060B0u, "widescreen.c", "the health bar's draw", "the HUD at the screen's edges (widescreen_hud.c)", 8) \
    X(0x0010D480u, "widescreen.c", "the gauge's draw", "the HUD at the screen's edges, and the graffiti soul indicator after it (soul_indicator.c)", 8) \
    X(0x00153A90u, "widescreen.c", "the culling planes set", "widescreen: the culling widened with the view", 4) \
    X(0x00153EC0u, "widescreen.c", "the projection set", "widescreen: the view widened", 4) \
    X(0x00154420u, "widescreen.c", "SetTransform", "widescreen: a matrix the title sets itself", 16)

#endif /* OVERRIDE_TABLE_H */

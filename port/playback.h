/* Input playback: the pad as the game read it, recorded by the game's own
 * frame and played back (Developer > Playback; docs/playing.md).
 *
 * A frame is a pass of the game's main loop (sub_00013A80): the game steps
 * once a pass, whatever the time (the shared folder's
 * input-playback/PHASE-0.md), so a press keyed to its pass, not to the
 * clock, comes at the same point of the game's play however long a load or
 * a hitch took. Phase 0 also found that the game's own state still drifts
 * with no input at all (its random numbers, and the title's scene, follow
 * the host's time somewhere), so playback doesn't count on the presses
 * alone:
 *
 * - Anchors: each mission file and stage the game asks for, each
 *   cutscene's start and end, and each change of the mission flow's step.
 *   The flow's steps are anchors because some wait on the sound: a step
 *   starts a track and the next waits until the sound manager has it ready,
 *   which it is once enough of it is decoded, on the host's time, so a play
 *   can reach the step after a pass sooner or later than its recording did.
 *   The game's random generator is kept with each, and put back on
 *   playback. Playback holds the pad as the recording had it until the
 *   game reaches the next anchor, then goes on from that anchor's frame;
 *   one the game reaches early skips to it. One the game doesn't reach
 *   within PLAYBACK_ANCHOR_WAIT, or one it reaches in another order, stops
 *   the run as off route.
 * - The sound: while a run is recorded or played, each of the sound
 *   manager's slots is ready PLAYBACK_SOUND_PASSES after it starts loading,
 *   not when enough of it is decoded (port/sound_keep.h), so what the game
 *   waits on there -- a flow's step, the course's start sign's speech line
 *   -- comes on the same pass in a play as in its recording, and its flow
 *   anchors are met on their frame. A recording made before (no sounds
 *   line) is played without it, its flow anchors lining up what they can.
 * - Checks: once a second of frames, the player's skater: where it is and
 *   which way it faces, and the camera's mode. Playback measures how far the
 *   skater is from that spot; past PLAYBACK_DRIFT_LIMIT for
 *   PLAYBACK_DRIFT_CHECKS checks in a row, the run stops as off route. Each
 *   check keeps the random generator too, and how many times it was drawn
 *   since the check before, on the game's own thread and on others
 *   (playback_drawn): playback says where it was not as recorded, and puts
 *   it back, as at an anchor. A check keeps the free camera's heading and
 *   pitch too, while it steers (freecam_angles): playback says where they
 *   were not as recorded and puts them back, and does as the free camera
 *   takes over a camera, on the recorded frame (playback_freecam_took).
 * - The trace: every frame from the first frame something is pressed while
 *   the camera follows the player to the recording's end, at most
 *   PLAYBACK_TRACE_FRAMES: the skater, the way the camera looks, the
 *   camera's eye, the free camera's angles, the pad's reads in the pass so
 *   far, and a fingerprint of the skater's object (PLAYBACK_SKATER_BYTES of
 *   it, in PLAYBACK_SKATER_PARTS parts, each hashed). Playback says at which
 *   frames of it the play was not as recorded, and what was not, the first
 *   frame each of them and each part of the fingerprint was not, and puts
 *   nothing back: it shows where a play first comes apart, and what went
 *   first.
 * - Idle moments: a second or more with nothing pressed and the skater
 *   still. Playback puts the skater back on the recorded spot there, facing
 *   the recorded way, when the camera is in the recorded mode and the skater
 *   is within the drift limit of it, and the random generator with it.
 *
 * Every pad's state is recorded on all four ports, in the game's
 * XInputGetState (port/pad.c), after the keyboard has had the left stick and
 * before the free camera takes the right one: what the game read, but with
 * the right stick as the pad gave it while the free camera steers. On
 * playback the recording's state takes its place there, and the free camera
 * takes its stick from it as it did. The
 * The settings that change how a run plays but aren't the pad's (Default
 * cam fix, No skater fade, Skip intro, Skip cutscenes and the three draw
 * distances, PLAYBACK_SETTINGS) are recorded as the run starts and as they
 * change, and a play has the recording's in place of the player's, the
 * player's back once it ends; the settings file is left as it is. Stick
 * shape and the keyboard's moves are the pad's before it is recorded, so a
 * play doesn't need them. The
 * free camera's switch and tuning are recorded too, as the game's frame takes
 * them up (port/freecam.c): at the start, and whenever F8, the pad or the
 * menu changes them. On playback the recording's are in place of the player's
 * from its first, and the player's are back once it stops; the player's own
 * are never changed by it. So is the mouse's move the free camera turns by,
 * each frame it moves: on playback the recording's is in place of the
 * player's. Anything pressed on a real pad or the keyboard,
 * the right stick too, ends playback and gives the game back, once they have
 * been let go of since it started; so does turning the free camera on or off,
 * or changing it in the menu, and a move of the mouse that would turn it,
 * once the mouse has been still since playback started. Input > Behaviour >
 * Camera's ticks for the game's shots (port/camera_scenes.c) are recorded
 * too, as the camera update reads them: at the first, and whenever the menu
 * changes them, with whether the free camera eases back after a shot. On
 * playback the recording's are in place of the player's from its first, and
 * changing them in the menu ends playback; a recording with none, made
 * before the ticks, plays the shots as the builds before them did.
 *
 * The recording is a folder, `recordings/<date>-<time>/` beside the settings
 * file (the launchers' `data/recordings/`), holding recording.txt: one
 * line each, so a run can be written by hand.
 *
 * A run's folder, as --play takes it, can hold two more beside it:
 *
 *   steps.txt   a line each, in the recording's order, # for a comment:
 *     setting <key>=<value>     into the play's copy of the settings file
 *     developer <NAME>=<value>  into its developer.cfg (port/developer.c)
 *     idle <n>: menu <path>     a row by its labels (menu.h, menu_path_run)
 *     idle <n>: mark <words>    a line in the log
 *     idle <n>: screenshot      the picture shown, as shot-<line>.bmp
 *     frame <n>: wait <k> <menu>  held until the menu's k-th appearance is up
 *     frame <n>: ...            menu, mark, screenshot or wait, at a recorded frame
 *   profile/    settings.cfg, developer.cfg, start-states.txt, saves/ and
 *               cache/, as the data folder has them
 *
 * An idle moment's steps run once playback has reached it (the skater put
 * back, or not), and hold the recording there, the pad still, until they
 * are done; a frame's run once the recording reaches it, holding nothing,
 * but a wait. A wait holds the recording at its moment, the pad as it has
 * it there, until the plain menu it names (widescreen_menus_plain's name,
 * as "Roboy's garage menu") has drawn its k-th appearance of the play for
 * PLAYBACK_WAIT_SETTLE passes, or a later one has begun; an appearance is
 * a draw of another object than its last, or after PLAYBACK_WAIT_GAP
 * passes without one (playback_menu_drew). It is for a menu the game opens
 * once a load is done, on the host's time, that a press is recorded for:
 * held there, the press comes as the menu has it, however long the load
 * took. One not up within PLAYBACK_STEP_WAIT stops the play.
 * Each line is checked as the recording is loaded, and each menu row at
 * the play's first flip (playback_flip): one that can't be stops the play.
 * With --play, a profile/ is copied for each play into plays/<date>-<time>/
 * in the run's folder before anything reads them (playback_first), its
 * setting and developer lines written into the copy, and the settings file
 * (JSRF_SETTINGS_FILE), the engine's save folder (JSRF_SAVE_DIR) and the
 * game's saves (JSRF_USER_DIR) pointed at it, so the player's are never
 * opened; the screenshots go there too. Menu rows and setting lines change
 * settings, so they need that copy: Play (Restart) leaves a profile/ out,
 * and runs marks and screenshots alone, into a plays/ folder of their own.
 *
 *   jsrf-pc-recording 1                     the format, first
 *   version <version> <linux|windows>       the build it was made on
 *   sounds <passes>                         the sound's slots kept to the passes, before any frame
 *   start mission <CCNN> <skater> <photo> <progress>
 *   start load <photo>                      where the run started, before any frame
 *   pad <frame>[.<read>] <port> <buttons> <analog> <lx> <ly> <rx> <ry>
 *   pad <frame>[.<read>] <port> none        no pad on that port
 *   freecam <frame> <on> <invert_x> <invert_y> <sensitivity_x> <sensitivity_y> <deadzone> <autocentre> <mouse> <mouse_sensitivity>
 *   mouse <frame> <x> <y>
 *   camera <frame> <graffiti> <half_pipe> <loop> <back>
 *   setting <frame> <key> <value>
 *   anchor <frame> <kind> <value> <random>
 *   follow <frame> <yaw> <pitch>
 *   check <frame> <x> <y> <z> <turn> <camera> <random> <drawn> <drawn_others> <yaw> <pitch>
 *   trace <frame> <x> <y> <z> <turn> <camera> <look_x> <look_z> <yaw> <pitch> <eye_x> <eye_y> <eye_z> <reads> <skater>
 *   idle <frame> <x> <y> <z> <turn> <camera> <random>
 *   end <frame>
 *
 * A start line says the run was started from Developer > Missions with
 * Record ticked: at mission CCNN as skater (the game's number, -1 for none,
 * New Game's), with photo mode's tick (0 or 1) and the progress the mission
 * started with (missions_started's hash, in eight hex digits, 00000000 for
 * New Game's); or at the title's Load Game. It is written with the first
 * line after the version and sounds lines, once Missions has started the run or refused it
 * (missions_paths, before the game's first pass). A play of it starts the game
 * there again, as the pick did (playback_first), and stops at its first
 * frame, off route, if this run didn't start there, as or with the same.
 * Without one, the run started as the game does, and so must a play of it.
 *
 * A pad line is a change: the state from that read of that frame on (read is
 * the port's read in the frame, from 0; left out, 0). buttons is wButtons in
 * four hex digits; analog the eight analog buttons (A B X Y Black White LT
 * RT) in two hex digits each; the sticks in decimal, up positive. A freecam
 * line is the free camera's switch and tuning from that frame on, as the
 * settings file has them (port/freecam.c), each in its range there; before
 * the first, the free camera is as the player has it. One without mouse and
 * mouse_sensitivity (a recording made before the mouse turned the free
 * camera) has Mouse look off, at 5. A mouse line is the mouse's move the free
 * camera turned by at that frame, in the mouse's counts, right and up
 * positive; on playback, the moves up to the recording's frame not yet taken
 * are taken at once, so a frame skipped to turns the view as far, and one
 * waited at turns it once. A camera line is Input > Behaviour > Camera's
 * shots' ticks from that frame on, each 0 or 1: Graffiti cam, Half pipe cam
 * and Loop cam; before the first, the ticks are as the player has them.
 * back says what the free camera did after a game's shot (port/freecam.c):
 * 4, it glided from the shot's view to its own in 24 frames, the controls
 * following the view it glided to, and cut into the graffiti shot as the
 * game's camera does; 3, as 4, but it glided into the graffiti shot from
 * its own view in 12 frames (made before that); 2, it glided in 30 and 15,
 * the controls following the view it showed (made before that); 1, it
 * eased back to its view's angle from the game's view (made before it
 * glided); one without it (made before it eased) has the free camera start
 * from the game's view then, as does a recording with no camera line,
 * which has the half pipe's and the stage's fixed shots, and the graffiti
 * shot only while the free camera is off (camscene_ticks_before). A kind is mission.bin,
 * mission.dat, stage, scene, scene-end or flow, its value and the random
 * generator in eight hex digits; a recording with no flow anchor (made
 * before them) is played without them. A sounds line says the sound's slots
 * were ready that many passes after they started loading (sound_keep.h), and
 * a play of it keeps them so. turn is the skater's turn, 0x10000 a
 * whole turn, in eight hex digits; camera the camera's mode. A check's random is the
 * generator in eight hex digits, drawn the times it was drawn since the
 * check before (or the run's start) on the game's own thread, the main
 * loop's, and drawn_others on any other, in decimal; an idle moment's is the
 * generator. A check or idle line without them (made before they were kept)
 * has its generator left as it is. A setting line is one of
 * PLAYBACK_SETTINGS' keys, as the settings file names it, and its value
 * from that frame on (frame 0: as the run started), a whole number; before
 * the first for a key, or for one with none, the player's. A follow line is
 * the free camera taking over a camera from the game's view (freecam_orbit):
 * its yaw and pitch, in radians, as many digits as read back the same. A
 * check's yaw and pitch are the free camera's, so, or - - while it steers
 * no camera; one without them (made before they were kept) leaves the free
 * camera as it is. A trace line is a frame of the trace: the skater as a
 * check has it, the way the camera looks on the ground (from its eye to
 * what it looks at, x and z, the heading the controls follow) and the free
 * camera's yaw and pitch, or - -, then the camera's eye, the pad's reads in
 * the pass when the camera updated, and the skater's fingerprint: each
 * part's hash in eight hex digits, one after another, or - for none. A trace
 * line made before the last five (by 7260528-playback5) is compared for what
 * it has. Lines starting with # are comments. */
#ifndef JSRF_PLAYBACK_H
#define JSRF_PLAYBACK_H

#include <stdint.h>
#include "freecam.h"
#include "missions.h"
#include "xinput_xbox.h"

#define PLAYBACK_PORTS        4
#define PLAYBACK_FILE         "recording.txt"
#define PLAYBACK_FOLDER       "recordings"   /* beside the settings file */
#define PLAYBACK_CHECK_EVERY  60u            /* frames between checks: a second */
#define PLAYBACK_IDLE_FRAMES  60u            /* nothing pressed and still this long */
#define PLAYBACK_STILL        1.0f           /* units the skater may move and be still */
#define PLAYBACK_DRIFT_LIMIT  50.0f          /* units off the recorded spot */
#define PLAYBACK_DRIFT_CHECKS 3              /* checks in a row past it: off route */
#define PLAYBACK_ANCHOR_WAIT  3600u          /* frames an anchor is waited for: a minute */
#define PLAYBACK_ANCHOR_AHEAD 4              /* recorded anchors an early one may skip */
#define PLAYBACK_STEPS        "steps.txt"    /* a run's steps, beside its recording */
#define PLAYBACK_PROFILE      "profile"      /* the settings and saves a run starts from */
#define PLAYBACK_PROFILE_SETTINGS "settings.cfg" /* its settings file, as the data folder has it */
#define PLAYBACK_PLAYS        "plays"        /* a folder for each play: its copy, its screenshots */
#define PLAYBACK_STEP_SETTLE  5u             /* flips after a menu row before the next step */
#define PLAYBACK_STEP_WAIT    600u           /* frames steps may hold the recording: ten seconds */
#define PLAYBACK_WAIT_SETTLE  30u            /* passes a wait's menu is up before the recording goes on */
#define PLAYBACK_WAIT_GAP     30u            /* passes a plain menu isn't drawn: its next draw a new appearance */
#define PLAYBACK_WAIT_MOST    99             /* a wait's appearance, at most */
#define PLAYBACK_TRACE_FRAMES 36000u         /* frames traced from the first press at most: ten minutes */
#define PLAYBACK_SKATER_BYTES 0x1000u        /* the skater's object the trace fingerprints */
#define PLAYBACK_SKATER_PARTS 16             /* in parts, each hashed: 0x100 bytes each */
#define PLAYBACK_SAY          5              /* differences said of each kind; the summary counts the rest */
#define PLAYBACK_SOUND_PASSES 60             /* a sound's slot ready this long after it starts loading: a second */
#define PLAYBACK_SOUND_MOST   3600           /* a recording's sounds line, at most */

/* What starts a stretch of play. */
typedef enum {
    PLAYBACK_MISSION_BIN,     /* a mission's .bin asked for (sub_00030490): its id */
    PLAYBACK_MISSION_DAT,     /* its .dat (sub_00030690): its id */
    PLAYBACK_STAGE,           /* a stage the mission's flow asks for: 0x0001000N for Stg1N */
    PLAYBACK_SCENE,           /* a cutscene starts playing (sub_00023790): 0 */
    PLAYBACK_SCENE_END,       /* and ends: 0 */
    PLAYBACK_FLOW,            /* a mission flow's step changes, seen before it runs (playback_flow):
                                 the mission's number (its id's low half) << 16 | the step */
    PLAYBACK_ANCHOR_KINDS
} PLAYBACK_ANCHOR;

/* Where a recording or a playback stands. */
typedef enum {
    PLAYBACK_OFF,             /* neither */
    PLAYBACK_RECORDING,
    PLAYBACK_PLAYING,
    PLAYBACK_WAITING,         /* playing, and holding the pad for the next anchor */
    PLAYBACK_FINISHED,        /* played to the end on route */
    PLAYBACK_OFF_ROUTE,       /* stopped: the game went another way */
    PLAYBACK_HANDED_BACK,     /* stopped: a real pad or the keyboard pressed something */
    PLAYBACK_RECORDED         /* a recording, ended */
} PLAYBACK_STATE;

/* What a trace line has, each compared on its own: the skater's place, its
 * turn, the camera's mode, the way it looks, its eye, the free camera's
 * angles and the pad's reads. */
enum {
    PLAYBACK_TRACE_PLACE, PLAYBACK_TRACE_TURN, PLAYBACK_TRACE_CAMERA, PLAYBACK_TRACE_LOOK,
    PLAYBACK_TRACE_EYE, PLAYBACK_TRACE_FREECAM, PLAYBACK_TRACE_READS, PLAYBACK_TRACE_WHATS
};

/* What a run came to, for the log's summary and tests/playback. */
typedef struct {
    PLAYBACK_STATE state;
    uint32_t frames;          /* frames played, or recorded */
    int anchors, anchors_met; /* anchors in the recording, and met */
    int anchors_skipped;      /* recorded anchors an early one skipped */
    int flow_met, flow_off;   /* of those met, the flow's steps, and those met late or early */
    int checks, idles_put_back;
    int random_checks;        /* checks with the random generator compared */
    int random_same;          /* of them, the generator as recorded */
    uint32_t random_apart_at; /* the recorded frame of the first that wasn't */
    int freecam_checks;       /* checks with the free camera's angles compared */
    int freecam_same;         /* of them, as recorded */
    uint32_t freecam_apart_at;/* the recorded frame of the first that weren't */
    int follows, follows_same;/* the free camera's takeovers compared, and as recorded */
    int trace_frames;         /* the trace's frames compared */
    int trace_same;           /* of them, as recorded */
    uint32_t trace_apart_at;  /* the recorded frame of the first that wasn't */
    uint32_t trace_first[PLAYBACK_TRACE_WHATS];        /* the recorded frame each first wasn't (0: never) */
    uint32_t trace_part_first[PLAYBACK_SKATER_PARTS];  /* so, each part of the skater's fingerprint */
    int settings_changed;     /* settings the play had as recorded, not as the player has them */
    float drift_most;         /* the largest drift at a check */
    uint32_t drift_most_at;   /* at which recorded frame */
    char why[160];            /* off route: why */
} PLAYBACK_RESULT;

/* The environment variable Record (Restart), and a pick in Developer >
 * Missions with Record ticked, carry over the restart: 1 records. */
#define PLAYBACK_RECORD_VAR "JSRF_RECORD"

/* First of all as the engine starts (port/main.c), before Missions and
 * Photo mode read their variables: a recording about to be played (JSRF_PLAY
 * or JSRF_PLAY_MENU, left for playback_start) that has a start line puts
 * its start in their place, as Developer > Missions' pick does
 * (JSRF_START_MISSION, JSRF_START_SKATER, JSRF_START_LOAD, JSRF_START_PHOTO). */
void playback_first(void);

/* As the engine starts (port/main.c), before the game: a recording or a
 * playback asked for by the environment, omitted on restart, so
 * File > Restart starts afresh: JSRF_RECORD=1 (Developer > Playback >
 * Record, or a mission picked with Developer > Missions > Record ticked),
 * JSRF_PLAY=<folder> (the launcher's --play, which closes the game at the
 * end) or JSRF_PLAY_MENU=<folder> (Developer > Playback > Play, which gives
 * it back). Then Developer > Playback's rows. */
void playback_start(void);

/* Developer > Missions > Record's tick (port/missions_menu.c adds the row),
 * and flipping it: while it is ticked, a mission or Load game picked there
 * restarts with PLAYBACK_RECORD_VAR. Ticked when a run recording from a
 * mission writes its start line, so it stays ticked from pick to pick. */
int playback_missions_ticked(void);
void playback_missions_flip(void);

/* A recording into folder, made if need be, with a start line when this run
 * was started at a mission or Load Game (missions_started), or a playback of
 * the one in it (exit_at_end: close the game at the end, or when off route).
 * 0 when it can't be: the log says why. */
int playback_record(const char *folder);
int playback_play(const char *folder, int exit_at_end);

/* The next pass of the game's main loop, at its start (sub_00013A80). */
void playback_pass(void);

/* Each successful XPP state read (port/pad.c's pad_after_state), with the host's
 * state, the keyboard's moves in it, before the free camera takes its stick,
 * and whether the port has a pad: recorded, or put in its place by the
 * recording's. Returns whether the port has a pad, as the game is to see it. */
int playback_pad(uint32_t port, XBOX_INPUT_STATE *st, int connected);

/* Once a game frame (port/freecam.c's freecam_frame), with the free camera's
 * switch and tuning as the player has them: recorded when they change, or,
 * while a recording plays, the recording's put in their place. The player
 * changing them while it plays hands the game back. Returns whether the
 * recording's are in place. */
int playback_freecam(FREECAM_SETTINGS *fc);

/* Once a game frame (freecam_frame), after playback_freecam, with the
 * mouse's move the free camera turns by this frame, in its counts, right and
 * up (0 in a frame it doesn't steer, or with Mouse look off): recorded when it
 * moved, or, while a recording plays, the recording's put in its place. The
 * player's mouse moving while it plays hands the game back. Returns whether
 * the recording's is in place. */
int playback_mouse(int *dx, int *dy);

/* For a recording with no camera line: playback_camscenes puts this in place
 * of the ticks, for camscene_ticks_before. */
#define PLAYBACK_CAMSCENES_BEFORE 0x80000000u

/* Each camera update (sub_000A5070) on a camera the pad steers, with
 * Input > Behaviour > Camera's ticks as the player has them, a bit each
 * (camera_scenes.h): recorded when they change, or, while a recording plays,
 * the recording's put in their place from its first camera line, or
 * PLAYBACK_CAMSCENES_BEFORE for a recording with none. The player changing
 * them while it plays hands the game back. Returns whether the recording's
 * are in place. */
int playback_camscenes(unsigned *ticks);

/* What the free camera does after a game's shot (port/freecam.c), as the
 * camera line's back number has it (the format, above). */
enum {
    PLAYBACK_BACK_NONE,     /* starts from the game's view */
    PLAYBACK_BACK_EASE,     /* eases its angle back from the game's view */
    PLAYBACK_BACK_GLIDE,    /* glides from the shot's view, and into the graffiti shot */
    PLAYBACK_BACK_STEADY,   /* glides quicker, the controls following the view it glides to */
    PLAYBACK_BACK_OUT       /* as STEADY, but cuts into the graffiti shot, as the game's camera does */
};
/* PLAYBACK_BACK_OUT, unless a recording plays: then its camera lines'
 * back, or PLAYBACK_BACK_NONE for one whose camera lines say nothing of it,
 * or that has none. */
int playback_freecam_back(void);

/* At a cutscene A press, 1 on its recorded end frame, 0 before it,
 * -1 outside a matched scene with a recorded end. */
int playback_scene_end(void);

/* An anchor, as the game reaches it, with its random generator: kept, or
 * put back. */
void playback_anchor(PLAYBACK_ANCHOR kind, uint32_t value, uint32_t *random);

/* A plain menu drawing (port/widescreen_menus.h, widescreen_menus_plain),
 * by its name, which is kept, and its object, each time it draws: while
 * playing, for the steps' waits, and while recording or playing, the log
 * says each menu's first appearances and their recorded frames, for a
 * wait's number. */
void playback_menu_drew(const char *name, uint32_t self);

/* The mission flow at flow (its object's address), of mission (its id),
 * about to run its step (sub_00051FC0), each pass: an anchor (PLAYBACK_FLOW)
 * when the step isn't the one that flow was last about to run, or the flow
 * is new. Each flow is followed on its own, as two run at once while one
 * hands over to the next; a recording or a play starts with none. */
void playback_flow(uint32_t flow, uint32_t mission, uint32_t step, uint32_t *random);

/* The passes the sound's slots are kept to (sound_keep.h): while recording,
 * PLAYBACK_SOUND_PASSES; while playing, the recording's sounds line's, or 0
 * for one made before; otherwise 0. Asked once a pass, before the sound
 * manager's slot step. */
int playback_sound_kept(void);

/* Each update of the camera that follows the main player's skater: its
 * position (x, y, z) and turn, which playback may put back at an idle
 * moment, the camera's mode, the way it looks on the ground (x and z, from
 * its eye to what it looks at), its eye and the skater's object
 * (PLAYBACK_SKATER_BYTES of it from its start, or NULL), for the trace, and
 * the game's random generator, which it keeps at each check and idle moment
 * and puts back there. */
void playback_view(float position[3], uint32_t *turn, uint32_t camera, const float look[2], const float eye[3],
                   const uint8_t *skater, uint32_t *random);

/* The free camera taking over a camera from the game's view (freecam_orbit),
 * with its yaw and pitch: recorded, or, while a recording plays, compared
 * with the recording's follow line for this frame and put back as it has
 * them. */
void playback_freecam_took(double *yaw, double *pitch);

/* The settings a recording keeps (the format, above), by their keys in the
 * settings file and their names in the log, with their modules' reading and
 * setting of them now (port/playback.c). */
#define PLAYBACK_SETTINGS 7

/* The mark at the middle of the HUD's left edge while a recording plays
 * (port/playback_mark.h): what a play came to, for its colour. */
enum { PLAYBACK_MARK_FINISHED, PLAYBACK_MARK_OFF_ROUTE, PLAYBACK_MARK_TAKEN };

/* Each draw from the game's random generator (port/overrides/flow.c, as
 * sub_0014C2B0 and sub_0014C2D0 are called): on the game's own thread, the
 * main loop's, or not, and the address it returns to. Counted for the next
 * check, on any thread. */
void playback_drawn(int game_thread, uint32_t from);

/* At each flip, on the window's thread (src/nv2a_gl/nv2a_gl.c's present),
 * while a run with steps plays: at its first, every menu row its steps name
 * looked for; then each step whose moment has come, one a flip, in the
 * file's order: a menu row chosen by its labels as a click chooses it
 * (menu_path_run), then PLAYBACK_STEP_SETTLE flips for it to show; a mark
 * in the log; or the picture this flip shows written by shot as a BMP
 * (1 when written), shot-<line>.bmp in the play's folder. */
void playback_flip(int (*shot)(const char *path));

/* Ends a recording, from the menu's thread: at the next pass, or now when
 * the game has stopped passing. Nothing while not recording, but a line
 * that says so, for whoever chose Stop recording. */
void playback_stop(void);

/* The game restarting (port/restart.c, File > Restart and every
 * (Restart) row), which doesn't run this run's exit: a recording ends, its
 * reason "the game restarted", and a play stops, with its summary. Nothing,
 * and nothing said, while neither runs. */
void playback_restart(void);

/* The run so far. */
PLAYBACK_STATE playback_state(void);
const PLAYBACK_RESULT *playback_result(void);

#endif

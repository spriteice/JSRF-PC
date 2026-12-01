/* Overrides of the sound library's: CRI ADX's errors and the disc error
 * screen, the watchdog and its recoveries, ADX's block decode, the
 * characters' voice lines, the sound manager's update and a track's samples,
 * DirectSound's DSP doorbell, and a voice-done notification for a voice
 * nobody owns. Moved from port/recomp_manual.c as it was. */

#include "overrides.h"
#include "freecam.h"
#include "playback.h"
#include "sound_keep.h"
#include "pad.h"
#include "adx_err.h"
#include "voice_follow.h"

/* ---- sub_00143240: CRI ADX error reporter (ADXERR) -- print what it says */
#define ADXERR_MESSAGE 0x0026A280u   /* the message the reporter writes */
extern void sub_00143240_gen(void);
void sub_00143240(void)
{
    const char *fmt = (const char *)((uint8_t *)g_xbox_mem_offset + GARG(1));
    recomp_log("[ADXERR] fmt=\"%s\"\n", fmt);
    sub_00143240_gen();
    recomp_log("[ADXERR] msg=\"%s\"\n", (const char *)((uint8_t *)g_xbox_mem_offset + ADXERR_MESSAGE));
}

/* ---- sub_0006F730: raise the "disc error" screen; eax = ADXT error code */
extern void sub_0006F730_gen(void);
void sub_0006F730(void)
{
    recomp_log("[ADXTRAP] sub_0006F730: ADXT error code %d (eax=%08X), raised from %08X (255AD: save writer, 664C3: sub_000257B0 state, 116EA8: ADX handle status)\n",
            (int)(int16_t)g_eax, g_eax, MEM32(g_esp));
    if (adx_err_on()) adx_err_raised(jsrf_now(), (int)(int16_t)g_eax);
    sub_0006F730_gen();
}

/* ---- sub_0013D300: the sound library's watchdog check -----------------------
 * The watchdog's count at +0x68 of the stream handle, for the always-on
 * [APU] line's highest in the last ten seconds (src/apu/apu_core.c). */
#define ADXT_WATCHDOG    0x68u   /* int16: the watchdog's count */
#define ADXT_HANDLE_SIZE 0x80u
extern void sub_0013D300_gen(void);
extern void mcpx_apu_music_watchdog(int count);
void sub_0013D300(void)
{
    uint32_t h = GARG(1);
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    if (xbox_guest_span(h, ADXT_HANDLE_SIZE))
        mcpx_apu_music_watchdog(*(int16_t *)(m + h + ADXT_WATCHDOG));
    sub_0013D300_gen();
}

/* ---- the watchdog's recoveries (port/adx_err.c) ---------------------------
 * The watchdog above writes a handle's error code, runs the recovery the
 * handle was given -- ADXT_Stop (sub_0013A6B0) or a restart from the top
 * (sub_0013D250) -- and writes 0 back. So a recovery that finds the code set
 * is the watchdog's: the game's own stops and restarts find it 0.
 * JSRF_ADX_ERR_LOG=1 logs each of the watchdog's, and which threads took the
 * guest lock while it ran. */
#define ADXT_ERR_CODE    0x60u         /* int16: -1 no input, -2 decoding stuck */
#define ADXT_STREAM      0x08u         /* the handle's file stream (ADXSTM) */
#define ADXSTM_CVFS      0x08u         /* the stream's cvFs handle */
#define CVFS_DEVICE      0x04u         /* the cvFs handle's device handle */
#define CVFS_DEV_SECTORS 0x14u         /* the device handle's file size, in sectors */
#define ADXCRS_DEPTH     0x0025EFECu   /* how deep CRI's lock is held (sub_0013C460 counts it) */
uint32_t adx_word(uint32_t va)
{
    return xbox_guest_span(va, 4) ? MEM32(va) : 0;
}
static void adx_recovery(int restart, void (*gen)(void))
{
    uint32_t h = GARG(1);
    int code = 0;
    if (adx_err_on() && xbox_guest_span(h, ADXT_ERR_CODE + 2))
        code = *(int16_t *)((uint8_t *)g_xbox_mem_offset + h + ADXT_ERR_CODE);
    if (code) {
        uint32_t dev = adx_word(adx_word(adx_word(h + ADXT_STREAM) + ADXSTM_CVFS) + CVFS_DEVICE);
        adx_err_recovery_begin(jsrf_now(), h, code, restart, MEM32(g_esp), dev,
                               adx_word(dev + CVFS_DEV_SECTORS), (int)adx_word(ADXCRS_DEPTH));
    }
    gen();
    if (code) adx_err_recovery_end(h);
}
extern void sub_0013A6B0_gen(void);
void sub_0013A6B0(void)
{
    adx_recovery(0, sub_0013A6B0_gen);
}
extern void sub_0013D250_gen(void);
void sub_0013D250(void)
{
    adx_recovery(1, sub_0013D250_gen);
}
/* CRI's lock and unlock, at the layer under sub_0013C460 that raises its
 * holder to time-critical and resumes the spinner (sub_0013B180), and puts
 * both back. CRI's thread setup installs them as its lock functions
 * (0x13B377), so they're reached through a pointer. JSRF_ADX_ERR_LOG=1
 * counts the takes of the guest lock by other threads while it's held. */
#define ADXM_LOCK_DEPTH  0x0025EFA0u   /* how deep this layer is held (sub_0013B0A0 counts it) */
extern void sub_0013B0A0_gen(void);
void sub_0013B0A0(void)
{
    int on = adx_err_on();
    if (on) adx_err_crs_lock(jsrf_now(), (int)adx_word(ADXM_LOCK_DEPTH));
    sub_0013B0A0_gen();
    if (on) adx_err_crs_lock_end();
}
extern void sub_0013B0E0_gen(void);
void sub_0013B0E0(void)
{
    int on = adx_err_on();
    if (on) adx_err_crs_unlock((int)adx_word(ADXM_LOCK_DEPTH));
    sub_0013B0E0_gen();
    if (on) adx_err_crs_unlock_end(jsrf_now(), (int)adx_word(ADXM_LOCK_DEPTH));
}

/* ---- sub_00144F60: ADX block decode core, its outputs checked
 *
 * An output pointer in the title's .data (port/xbe_check.c's section, from
 * JSRF_DATA_START to JSRF_DATA_END) is never a sound buffer: it is a pointer
 * gone wrong before this call. Said once, with the caller, and the decode
 * then runs, as it would on the console. A check, not a stop. */
#define JSRF_DATA_START 0x001EB760u
#define JSRF_DATA_END   0x0027E074u
extern void sub_00144F60_gen(void);
void sub_00144F60(void)
{
    uint32_t a3 = GARG(3), a5 = GARG(5);
    int in_data = (a3 >= JSRF_DATA_START && a3 < JSRF_DATA_END) ||
                  (a5 >= JSRF_DATA_START && a5 < JSRF_DATA_END);
    RECOMP_CHECK(!in_data, "an output in .data, outL=%08X outR=%08X, from %08X", a3, a5, GARG(0));
    sub_00144F60_gen();
}

/* ---- the characters' voice lines kept on them (voice_follow.c) -----------
 *
 * sub_00119540(bank, sound, where) plays a sound and returns its handle; the
 * sound manager's update ends in sub_001185B0, which hands the frame's
 * settings to the sound engine. Before it, voice_follow.c moves each voice
 * line it keeps as the character update moves its own looped one
 * (sub_00080340): sub_00118710(handle), whether it still plays, then
 * sub_00118BD0(handle, where), both cdecl. sub_0007E830 is the characters'
 * destructor (thiscall), which their deleting destructor, sub_00080320,
 * runs before it frees one: voice_follow.c lets that character's lines go. */
#define VOICE_PLAYING_RET  0x0008039Du /* where sub_00080340's sub_00118710 returns to */
#define VOICE_MOVE_RET     0x000803B7u /* and its sub_00118BD0 */
extern size_t xbox_GetMappedSize(void);   /* the heap runs to its end */
extern void sub_00119540_gen(void);
extern void sub_001185B0_gen(void);
extern void sub_0007E830_gen(void);
extern void sub_00118710(void);
extern void sub_00118BD0(void);
static int voice_playing(uint32_t handle)
{
    return guest_call_cdecl(sub_00118710, VOICE_PLAYING_RET, 1, &handle) != 0;
}
static void voice_move(uint32_t handle, uint32_t where)
{
    uint32_t a[2] = { handle, where };
    guest_call_cdecl(sub_00118BD0, VOICE_MOVE_RET, 2, a);
}
void sub_00119540(void)
{
    uint32_t bank = GARG(1), where = GARG(3);
    sub_00119540_gen();
    voice_follow_played((const uint8_t *)g_xbox_mem_offset, (uint32_t)xbox_GetMappedSize(), g_eax,
                        bank, where, g_esp);
}
void sub_001185B0(void)
{
    voice_follow_frame((const uint8_t *)g_xbox_mem_offset, voice_playing, voice_move);
    sub_001185B0_gen();
}
void sub_0007E830(void)
{
    uint32_t chr = g_ecx;
    sub_0007E830_gen();
    voice_follow_gone(chr);
}

/* ---- sub_00116E30: the sound manager's per-frame update; counts frames,
 * and hands its slots to sound_keep.h before its slot step (sub_00116C30,
 * its first call) runs. */
extern void sub_0013A9A0_gen(void);

/* The sound manager's words that sound_slots reads. A slot's state is 1
 * while it loads. */
#define SNDMGR_READ           0x200u  /* as far into it as they reach, for the bounds check */
#define SNDMGR_ADXT_MUSIC     0x68u   /* the music's two ADXTs: this word and the next */
#define SNDMGR_ADXT_SPEECH_2  0x6Cu   /* the ADXT of speech's second slot and of the other two's second: the music's second */
#define SNDMGR_ADXT_SPEECH    0x70u   /* the ADXT of speech's first slot */
#define SNDMGR_ADXT_OTHER     0x74u   /* the ADXT of the other two slots' first */
#define SNDMGR_MUSIC_PLAYING  0x78u   /* bit 0: which of the music's two ADXTs plays */
#define SNDMGR_MUSIC_NEXT     0xA4u   /* set while the music's next track loads */
#define SNDMGR_STATE_MUSIC    0xBCu   /* the music's state */
#define SNDMGR_STATE_SPEECH   0xC0u   /* speech's first slot's state */
#define SNDMGR_STATE_SPEECH_2 0xC4u   /* speech's second slot's */
#define SNDMGR_STATE_OTHER    0xC8u   /* the other two slots' states */
#define SNDMGR_STATE_OTHER_2  0xCCu

/* The sound manager at o's slots as its slot step will find them, for
 * sound_keep_pass, while playback keeps the sound to the passes: loading,
 * in sound_keep_site's order, and the ADXT each loads. Of the music's two
 * ADXTs, SNDMGR_MUSIC_PLAYING says which plays; while SNDMGR_MUSIC_NEXT is
 * set, the next track loads in the other, and the music's own state isn't
 * looked at. */
static void sound_slots(uint32_t o)
{
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    int loading[SOUND_KEEP_SLOTS] = { 0 };
    uint32_t track[SOUND_KEEP_SLOTS] = { 0 };
    int passes = playback_sound_kept();
#define SND(off) (*(const uint32_t *)(m + o + (off)))
    if (passes && xbox_guest_span(o, SNDMGR_READ)) {
        uint32_t next = SND(SNDMGR_MUSIC_NEXT), cur = SND(SNDMGR_MUSIC_PLAYING) & 1u;
        loading[0] = next != 0;
        track[0] = SND(SNDMGR_ADXT_MUSIC + 4 * (cur ^ 1u));
        loading[1] = !next && SND(SNDMGR_STATE_MUSIC) == 1;
        track[1] = SND(SNDMGR_ADXT_MUSIC + 4 * cur);
        loading[2] = SND(SNDMGR_STATE_SPEECH) == 1;   track[2] = SND(SNDMGR_ADXT_SPEECH);
        loading[3] = SND(SNDMGR_STATE_OTHER) == 1;    track[3] = SND(SNDMGR_ADXT_OTHER);
        loading[4] = SND(SNDMGR_STATE_OTHER_2) == 1;  track[4] = SND(SNDMGR_ADXT_SPEECH_2);
        loading[5] = SND(SNDMGR_STATE_SPEECH_2) == 1; track[5] = SND(SNDMGR_ADXT_SPEECH_2);
    }
#undef SND
    sound_keep_pass(passes, loading, track);
}

extern void sub_00116E30_gen(void);
void sub_00116E30(void)
{
    s_game_frames++;
    freecam_frame();
    if (adx_err_on()) adx_err_sound_update();
    sound_slots(g_ecx);
    sub_00116E30_gen();
}

/* ---- sub_0013A9A0: a track's samples decoded (its ADXT's), which only the
 * sound manager's slot step asks, a slot ready at 0x2000: the count it sees
 * kept to the game's passes while playback keeps the sound (sound_keep.h).
 * The slot step's own call runs first; any more, while a slot's data is
 * waited for at its pass, run as the game's would, between naps in which
 * the game's thread gives up the guest lock, so the file system's and the
 * sound's threads, which bring the data, can run. */
#define SOUND_NAP_NS 1000000L  /* a nap while a slot's data is waited for: a millisecond */
typedef struct { uint32_t a[2], ra, first; int asked; } SoundCall;
static uint32_t sound_count(void *ctx)
{
    SoundCall *c = (SoundCall *)ctx;
    if (!c->asked++) return c->first;
    return guest_call_cdecl(sub_0013A9A0_gen, c->ra, 2, c->a);
}
static void sound_nap(void *ctx)
{
    extern int xbox_guest_lock_drop(void);
    extern void xbox_guest_lock_retake(int held);
    struct timespec ts = { 0, SOUND_NAP_NS };
    int held = xbox_guest_lock_drop();
    (void)ctx;
    nanosleep(&ts, NULL);
    xbox_guest_lock_retake(held);
}
void sub_0013A9A0(void)
{
    SoundCall c;
    int slot = sound_keep_site(GARG(0));
    c.ra = GARG(0);
    c.a[0] = GARG(1);
    c.a[1] = GARG(2);
    c.asked = 0;
    sub_0013A9A0_gen();
    if (slot < 0) return;
    c.first = g_eax;
    {
        SOUND_KEEP_IO io;
        io.count = sound_count;
        io.nap = sound_nap;
        io.now = pad_now;
        io.ctx = &c;
        g_eax = sound_keep_count(slot, &io);
    }
}

/* ---- DirectSound DSP doorbell (sub_001A1769) ----------------------------
 * The XDK's DirectSound sends a command to the APU's GP DSP and then spins:
 *
 *     add  ebx, 0x810
 *     rep  movsb                  ; the command block
 *     mov  dword ptr [ebx], eax   ; ring the doorbell
 *     cmp  dword ptr [ebx], 0
 *     jne  0x1A18D0               ; ... until the DSP clears it
 *
 * Nothing here runs DSP56300 code, so the word never clears and the title's
 * audio thread spins for ever -- and in JSRF that thread is the one the whole
 * engine is created on, so the title never reaches its first frame.
 *
 * The APU can clear it (that is what RECOMP_APU_DSP_ACK does), but the address
 * is a DirectSound heap allocation: it moves whenever the heap layout changes,
 * and hunting for it again with a debugger after every build is not a fix. It
 * is derivable from the object this method is called on, so derive it, and
 * hand it to the APU the first time through.
 *
 *     doorbell = *(*(*(this + 8) + 0x10)) + 0x810
 */
#define DSOUND_APU       0x08u   /* this's APU object, */
#define APU_DSP          0x10u   /*   -> the pointer to the DSP's memory, */
#define DSP_DOORBELL     0x810u  /*   and the doorbell in it */
extern void sub_001A1769_gen(void);
extern void mcpx_apu_dsp_ack_add(uint32_t addr);
void sub_001A1769(void)
{
    static uint32_t registered;
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t p = g_ecx;

    if (p) p = *(const uint32_t *)(m + p + DSOUND_APU);
    if (p) p = *(const uint32_t *)(m + p + APU_DSP);
    if (p) p = *(const uint32_t *)(m + p);
    if (p && p != registered) {
        registered = p;
        mcpx_apu_dsp_ack_add(p + DSP_DOORBELL);
    }
    sub_001A1769_gen();
}

/* ---- DirectSound: a voice-done notification for a voice nobody owns ---------
 *
 * sub_001A200D is the APU interrupt handler's per-voice step: it looks the
 * hardware voice up in DirectSound's owner table (dsound+0x2C4, 256 entries)
 * and, if that voice is still on its list, retires it (sub_001A2E2E). It
 * never checks the table entry for NULL -- on the console a notification
 * only ever arrives for a voice that is playing, so the entry is always set.
 *
 * Here one arrives for hardware voice 0 while no DirectSound voice owns it.
 * With a NULL entry the handler reads the "voice" at address 0; the
 * console's page 0 is unmapped and that would fault, ours reads zeros, so
 * the checks pass and sub_001A2E2E retires a voice at address 0. Its list
 * link reads as NULL, CONTAINING_RECORD turns that into 0xFFFFFFB4, and the
 * next load lands at guest 0xFFFFFFBE: "[CRASH] signal 10 ... fault
 * addr=0x3FFFFFFBE in sub_001A2E2E" -- the black screen on New Game (23 Sep,
 * a player's run and 1 of 2 reproductions with those settings).
 *
 * There is nothing to retire when nobody owns the voice, so the notification
 * is dropped. Why the voice processor reports voice 0 at all is an APU
 * emulation question and is logged so it can be followed up. */
#define DSOUND_VOICE_OWNERS 0x2C4u  /* DirectSound's owner table, a voice for each hardware voice */
extern void sub_001A200D_gen(void);
void sub_001A200D(void)
{
    /* Only a NULL entry is caught. Owners live wherever DirectSound put them
     * -- in practice the contiguous window at 0x80000000 -- so anything that
     * is not page 0 is left to the original code, exactly as before. (The
     * first version of this guard also rejected pointers above 64 MB, which
     * threw away every legitimate notification and stalled the audio thread:
     * 23 Sep, run g2.) The address is computed exactly as the original does,
     * so this read is no riskier than the one it guards. */
    static unsigned drops;
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t hw = GARG(1);
    uint32_t owner = *(const uint32_t *)(m + (uint32_t)(g_ecx + DSOUND_VOICE_OWNERS + hw * 4u));
    if (owner < XBOX_GUEST_LOW) {
        unsigned n = ++drops;
        if (n <= 8 || (n & (n - 1)) == 0) {
            recomp_log("[DSOUND] voice-done notification for hardware voice %u,"
                    " which no DirectSound voice owns (entry %08X) -- dropped (%u so far)\n",
                    hw, owner, n);
        }
        g_esp += 8;          /* ret 4: return address and the one argument */
        return;
    }
    sub_001A200D_gen();
}



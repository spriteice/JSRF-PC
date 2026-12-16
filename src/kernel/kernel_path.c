/*
 * kernel_path.c - Xbox device-path translation
 *
 * Translates Xbox device-style paths to host filesystem paths:
 *   \Device\CdRom0\  -> <game_dir>/
 *   D:\               -> <game_dir>/
 *   T:\               -> <save_dir>/TitleData/
 *   U:\               -> <save_dir>/UserData/
 *   Z:\               -> <save_dir>/Cache/
 *
 * The Win32 build emits UTF-16 paths (for CreateFileW); the Linux build
 * emits UTF-8 paths with '/' separators (for open()).
 */

#include "kernel.h"
#include "platform/switches.h"
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include "platform/recomp_log.h"

/*
 * Helper: check if an ANSI string starts with a prefix (case-insensitive).
 * Returns the number of chars consumed from the prefix, or 0 if no match.
 * Platform-independent.
 */
static int match_prefix(const char* path, const char* prefix)
{
    int i = 0;
    while (prefix[i]) {
        if (tolower((unsigned char)path[i]) != tolower((unsigned char)prefix[i]))
            return 0;
        i++;
    }
    return i;
}

/* The folder a rule's paths go to: game_dir, save_dir or user_dir. */
enum { PATH_GAME_DIR, PATH_SAVE_DIR, PATH_USER_DIR };

/* A device-path translation rule, shared by both backends. */
typedef struct {
    const char* prefix;     /* Xbox path prefix (backslash form)         */
    int         base;       /* PATH_GAME_DIR, _SAVE_DIR or _USER_DIR     */
    const char* sub_win;    /* sub-directory, Win32 backslash form       */
    const char* sub_posix;  /* sub-directory, POSIX slash form           */
} path_rule;

static const path_rule s_rules[] = {
    { "\\Device\\CdRom0\\",                   PATH_GAME_DIR, NULL,         NULL          },
    /* E:\UDATA and E:\TDATA, where XAPI keeps a title's saves (it links U:
     * and T: there). In the player's own folder when there is one -- see
     * xbox_path_init -- and otherwise left to the Partition1 rule below,
     * which keeps them in the game dir. */
    { "\\Device\\Harddisk0\\Partition1\\UDATA", PATH_USER_DIR, "\\UDATA",    "/UDATA"      },
    { "\\Device\\Harddisk0\\Partition1\\TDATA", PATH_USER_DIR, "\\TDATA",    "/TDATA"      },
    { "\\Device\\Harddisk0\\Partition1\\",    PATH_GAME_DIR, NULL,         NULL          },
    /* The rest of the disk. Partition 0 is the whole raw device, 2 holds
     * system data, and 3-5 are the per-title caches behind X:, Y: and Z:.
     * Without these the path layer reported "Unrecognized Xbox path" and
     * NtOpenFile returned STATUS_OBJECT_PATH_NOT_FOUND; DSTEAL_JP probes
     * partition0 at startup and treats the failure as fatal.
     *
     * No trailing separator: the probe opens the device itself, with nothing
     * after it. Listed after Partition1 so that keeps its own mapping. */
    /* Partition2 is C:, the system partition. On a console that is where the
     * dashboard and its own assets live, and the dashboard opens them by
     * device path as well as through Y:, so a path *under* partition2 is an
     * ordinary asset read and belongs in the game dir -- the same place Y:
     * already goes. Only the bare device keeps the system-data image, which
     * is why this rule carries the trailing separator and is listed first. */
    { "\\Device\\Harddisk0\\Partition2\\",    PATH_GAME_DIR, NULL,         NULL          },
    { "C:\\",                                 PATH_GAME_DIR, NULL,         NULL          },
    { "\\??\\C:\\",                           PATH_GAME_DIR, NULL,         NULL          },
    { "\\Device\\Harddisk0\\Partition2",     PATH_SAVE_DIR, "\\SystemData", "/SystemData" },
    { "\\Device\\Harddisk0\\Partition3",     PATH_SAVE_DIR, "\\Cache",   "/Cache"      },
    { "\\Device\\Harddisk0\\Partition4",     PATH_SAVE_DIR, "\\Cache",   "/Cache"      },
    { "\\Device\\Harddisk0\\Partition5",     PATH_SAVE_DIR, "\\Cache",   "/Cache"      },
    { "D:\\",                                 PATH_GAME_DIR, NULL,         NULL          },
    { "d:\\",                                 PATH_GAME_DIR, NULL,         NULL          },
    /* Y: is the Xbox dashboard partition; the dashboard opens its assets
     * (e.g. "Y:\default.xip") from there. Map it to the game dir. */
    { "Y:\\",                                 PATH_GAME_DIR, NULL,         NULL          },
    { "y:\\",                                 PATH_GAME_DIR, NULL,         NULL          },
    { "T:\\",                                 PATH_SAVE_DIR, "\\TitleData","/TitleData"  },
    { "U:\\",                                 PATH_SAVE_DIR, "\\UserData", "/UserData"   },
    { "Z:\\",                                 PATH_SAVE_DIR, "\\Cache",    "/Cache"      },
    { "\\??\\D:\\",                           PATH_GAME_DIR, NULL,         NULL          },
    { "\\??\\Y:\\",                           PATH_GAME_DIR, NULL,         NULL          },
    { "\\??\\y:\\",                           PATH_GAME_DIR, NULL,         NULL          },
    { "\\??\\T:\\",                           PATH_SAVE_DIR, "\\TitleData","/TitleData"  },
};
#define PATH_RULE_COUNT ((int)(sizeof(s_rules) / sizeof(s_rules[0])))

/* How much of `path` rule i matches, or 0. A user_dir rule applies only when
 * there is a user dir, and only to a whole name: UDATA, not UDATAX. */
static int match_rule(int i, const char* path, int have_user_dir)
{
    int skip;

    if (s_rules[i].base == PATH_USER_DIR && !have_user_dir)
        return 0;
    skip = match_prefix(path, s_rules[i].prefix);
    if (skip && s_rules[i].base == PATH_USER_DIR
        && path[skip] && path[skip] != '\\' && path[skip] != '/')
        return 0;
    return skip;
}

/*
 * Rewrite a path through a drive letter the title mapped for itself.
 *
 * Titles do their own mounting. Wreckless calls IoCreateSymbolicLink at guest
 * 0x000E9B1D to link "\??\Z:" to "\Device\Harddisk0\Partition1\", then loads
 * every asset through z:\. kernel_io.c has recorded that link since it was
 * written, but nothing ever read the table back, so the static rule below --
 * Z: is the cache partition, which is true of the console in general and wrong
 * for this title -- sent every asset open to the save directory and it failed
 * with ERROR_FILE_NOT_FOUND.
 *
 * Accepts "Z:\rest" and "\??\Z:\rest"; the table is keyed on the "\??\Z:" form
 * the kernel actually registers.
 *
 * Deliberately conservative: the rewritten path is returned only when it
 * matches a static rule. A link whose target this layer has no rule for would
 * otherwise turn a path that translated adequately into one that does not
 * translate at all.
 *
 * Returns 1 and fills `out` on success, 0 to leave the path alone.
 */
static int resolve_symlink(const char* xbox_path, char* out, size_t out_size)
{
    char        link[8];
    const char* rest;
    const char* target;
    size_t      tlen, rlen;
    int         i;

    if (!xbox_path || !out || out_size == 0)
        return 0;

    if (match_prefix(xbox_path, "\\??\\") && xbox_path[4] && xbox_path[5] == ':')
        xbox_path += 4;
    if (!xbox_path[0] || xbox_path[1] != ':')
        return 0;
    rest = xbox_path + 2;

    link[0] = '\\';
    link[1] = '?';
    link[2] = '?';
    link[3] = '\\';
    link[4] = (char)toupper((unsigned char)xbox_path[0]);
    link[5] = ':';
    link[6] = '\0';

    target = xbox_LookupSymbolicLink(link);
    if (!target || !target[0])
        return 0;

    while (*rest == '\\' || *rest == '/')
        rest++;

    tlen = strlen(target);
    rlen = strlen(rest);
    if (tlen + rlen + 2 > out_size)
        return 0;

    memcpy(out, target, tlen);
    if (tlen && target[tlen - 1] != '\\' && target[tlen - 1] != '/')
        out[tlen++] = '\\';
    memcpy(out + tlen, rest, rlen);
    out[tlen + rlen] = '\0';

    for (i = 0; i < PATH_RULE_COUNT; i++) {
        if (match_prefix(out, s_rules[i].prefix))
            return 1;           /* the target is somewhere we can place */
    }
    return 0;
}

/* Set by NtCreateFile while it translates a FILE_DIRECTORY_FILE open: a
 * partition device opened as a directory is its filesystem, not the device
 * image. */
int g_xbox_translate_want_dir;

/* Each partition device's length in sectors, as the partition table both
 * backends write describes it; 0 is the whole disk. The image file behind a
 * device holds only what has been written to it, so this -- not the file's
 * size -- is how long the device is. Sizing the images instead put close to
 * 10 GB of apparent size in the save folder, which a file manager reports and
 * a copy that does not keep holes writes out in full. */
static const ULONGLONG s_part_sectors[] = {
    0x009C4400ull, /* 0: whole disk, the retail 5 GB */
    0x00465400ull, /* 1: E: game and saves           */
    0x000FA000ull, /* 2: C: system                   */
    0x00177000ull, /* 3: X: cache                    */
    0x00177000ull, /* 4: Y: cache                    */
    0x00177000ull, /* 5: Z: cache                    */
};
#define XBOX_PART_COUNT ((int)(sizeof(s_part_sectors) / sizeof(s_part_sectors[0])))

/* ======================================================================== */
#if defined(_WIN32)
/* ======================================================================== */

/* kernel.h's KernelMode is a macro, and the RPC headers shlobj.h pulls in
 * have a structure field of that name. */
#pragma push_macro("KernelMode")
#undef KernelMode
#include <shlobj.h>
#include <winioctl.h>
#pragma pop_macro("KernelMode")
#include <stdlib.h>

static WCHAR s_game_dir[MAX_PATH];
static WCHAR s_save_dir[MAX_PATH];
static WCHAR s_user_dir[MAX_PATH];
static BOOL  s_initialized = FALSE;
/* Each partition image's identity -- its volume's serial number and its file
 * index -- so a handle can be matched to its device however the title opened
 * it. An identity, not a path: a path read back from a handle depends on the
 * volume answering FILE_NAME_NORMALIZED, which a RAM disk or a virtual
 * volume need not, and an image that went unmatched would tell the title its
 * partition holds nothing. */
static struct { DWORD vol, hi, lo; BOOL set; } s_part_image[XBOX_PART_COUNT];

static BOOL part_identity(HANDLE h, DWORD *vol, DWORD *hi, DWORD *lo)
{
    BY_HANDLE_FILE_INFORMATION fi;
    if (!GetFileInformationByHandle(h, &fi))
        return FALSE;
    *vol = fi.dwVolumeSerialNumber;
    *hi = fi.nFileIndexHigh;
    *lo = fi.nFileIndexLow;
    return (*hi | *lo) != 0;   /* a volume that numbers no files names none */
}

/*
 * The raw disk device, \Device\Harddisk0\Partition0.
 *
 * A title opens it to read the Xbox partition table at sector 4 (offset 0x800)
 * and find the cache partitions behind X:, Y: and Z: -- XAPI's utility-drive
 * mount does exactly that, and DSTEAL_JP calls HalReturnToFirmware when the
 * read fails. A directory cannot answer a 512-byte read at a file offset, so
 * the device is backed by an image file instead.
 *
 * The table is the standard retail geometry. This is emulating a device that
 * has to be there, not fabricating anything the title owns.
 */
#define XBOX_DISK_IMAGE_NAME   L"Partition0.img"
#define XBOX_PART_TABLE_OFFSET 0x800
#define XBOX_PART_IN_USE       0x80000000u

static void xbox_write_partition_table(const WCHAR *path)
{
    /* name[16], flags, lba_start, lba_size, reserved -- 32 bytes each */
    static const struct { const char *name; ULONG start, size; } parts[] = {
        { "XBOX_PART_X",  0x00000400, 0x00177000 },  /* X: cache      */
        { "XBOX_PART_Y",  0x00177400, 0x00177000 },  /* Y: cache      */
        { "XBOX_PART_Z",  0x002EE400, 0x00177000 },  /* Z: cache      */
        { "XBOX_PART_C",  0x00465400, 0x000FA000 },  /* C: system     */
        { "XBOX_PART_E",  0x0055F400, 0x00465400 },  /* E: game/save  */
    };
    unsigned char sector[512];
    HANDLE h;
    DWORD written;
    LARGE_INTEGER off;
    size_t i;

    h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                    OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return;

    memset(sector, 0, sizeof(sector));
    memcpy(sector, "****PARTINFO****", 16);
    for (i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
        unsigned char *e = sector + 48 + i * 32;   /* 16 magic + 32 reserved */
        size_t n = strlen(parts[i].name);
        memset(e, ' ', 16);
        memcpy(e, parts[i].name, n < 16 ? n : 16);
        *(ULONG *)(e + 16) = XBOX_PART_IN_USE;
        *(ULONG *)(e + 20) = parts[i].start;
        *(ULONG *)(e + 24) = parts[i].size;
        *(ULONG *)(e + 28) = 0;
    }

    off.QuadPart = XBOX_PART_TABLE_OFFSET;
    if (SetFilePointerEx(h, off, NULL, FILE_BEGIN))
        WriteFile(h, sector, sizeof(sector), &written, NULL);
    CloseHandle(h);
}

/*
 * Map a partition device onto an image file.
 *
 * Matches "\Device\Harddisk0\PartitionN" with nothing below it, which is how a
 * device is opened. Anything with a path under it -- Partition1\TDATA and the
 * like -- is an ordinary filesystem access and falls through to the rules
 * table, which puts it in a directory.
 *
 * Partition0 is the whole disk and carries the partition table written above.
 * The rest start empty, which is what an unformatted partition looks like, so
 * a title that wants a filesystem there formats one.
 */
static BOOL xbox_partition_device_path(const char *xbox_path, WCHAR *out, DWORD n)
{
    static const char *prefix = "\\Device\\Harddisk0\\Partition";
    int len = match_prefix(xbox_path, prefix);
    int digit;
    const char *rest;

    if (g_xbox_translate_want_dir)
        return FALSE;               /* a directory open: the filesystem view */
    if (!len)
        return FALSE;
    digit = xbox_path[len];
    if (digit < '0' || digit > '9')
        return FALSE;

    rest = xbox_path + len + 1;
    /* Nothing below it, allowing for a single trailing separator -- except
     * that "Partition1\" and "Partition2\" are the root directories of the
     * game/save and system filesystems, which the rules table places (as the
     * POSIX branch does). */
    if (*rest == '\\' || *rest == '/') {
        if (digit == '1' || digit == '2')
            return FALSE;
        rest++;
    }
    if (*rest != '\0')
        return FALSE;

    swprintf_s(out, n, L"%s\\Partition%c.img", s_save_dir, (WCHAR)digit);
    return TRUE;
}

ULONGLONG xbox_partition_length(HANDLE h)
{
    DWORD vol, hi, lo;

    if (!part_identity(h, &vol, &hi, &lo))
        return 0;
    for (int p = 0; p < XBOX_PART_COUNT; p++) {
        if (s_part_image[p].set && s_part_image[p].vol == vol
         && s_part_image[p].hi == hi && s_part_image[p].lo == lo)
            return s_part_sectors[p] * 512ull;
    }
    return 0;
}

void xbox_path_init(const char* game_dir, const char* save_dir)
{
    WCHAR save_base[MAX_PATH];

    /* The fallbacks used to name Burnout 3 specifically, so any other title
     * that passed NULL silently pointed its game dir and its saves at another
     * game's folders. Generic now -- a caller that wants a title-specific
     * location should pass one. */
    /* UTF-8 when the process runs with the UTF-8 code page (the engine's
     * manifest asks for it), the ANSI page where that is not honoured. */
    if (game_dir) {
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, game_dir, -1, s_game_dir, MAX_PATH))
            MultiByteToWideChar(CP_ACP, 0, game_dir, -1, s_game_dir, MAX_PATH);
    } else {
        /* Neutral default: the CWD's "game" subdirectory, which is the
         * layout the toolkit's game projects use (see templates/new-game
         * in sp00nznet/xboxrecomp). */
        GetCurrentDirectoryW(MAX_PATH, s_game_dir);
    }

    if (save_dir) {
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, save_dir, -1, s_save_dir, MAX_PATH))
            MultiByteToWideChar(CP_ACP, 0, save_dir, -1, s_save_dir, MAX_PATH);
    } else {
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, save_base))) {
            swprintf_s(s_save_dir, MAX_PATH, L"%s\\xboxrecomp", save_base);
        } else {
            GetCurrentDirectoryW(MAX_PATH, s_save_dir);
            wcscat_s(s_save_dir, MAX_PATH, L"\\SaveData");
        }
    }

    /* The player's own folder for E:\UDATA and E:\TDATA, when the launcher
     * gives one (JSRF_USER_DIR: both launchers' data folder's saves);
     * without it they stay in the game dir. */
    {
        const char* user_dir = sw_text(SW_JSRF_USER_DIR);
        s_user_dir[0] = L'\0';
        if (user_dir && user_dir[0]
            && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, user_dir, -1, s_user_dir, MAX_PATH))
            MultiByteToWideChar(CP_ACP, 0, user_dir, -1, s_user_dir, MAX_PATH);
    }

    size_t len = wcslen(s_game_dir);
    if (len > 0 && s_game_dir[len - 1] == L'\\')
        s_game_dir[len - 1] = L'\0';

    len = wcslen(s_save_dir);
    if (len > 0 && s_save_dir[len - 1] == L'\\')
        s_save_dir[len - 1] = L'\0';

    len = wcslen(s_user_dir);
    if (len > 0 && s_user_dir[len - 1] == L'\\')
        s_user_dir[len - 1] = L'\0';

    /* Create the save-side directories. T:/U:/Z: map into subdirectories of
     * save_dir, and a title that opens a file there with a create disposition
     * fails if the parent does not exist -- which reads as "cannot create save
     * file" and sends the title down its init-failure path. Halo asserts
     * exactly that at saved games/game_state_xbox.c:97 and then unwinds,
     * clearing global_d3d_device on the way out, so a missing directory
     * surfaces as a graphics failure.
     *
     * Cheap and idempotent: SHCreateDirectoryExW builds intermediates and is
     * happy if they already exist. */
    {
        static const WCHAR *subs[] = { L"TitleData", L"UserData", L"Cache",
                                       L"SystemData" };
        WCHAR image[MAX_PATH];
        WCHAR dir[MAX_PATH];
        SHCreateDirectoryExW(NULL, s_save_dir, NULL);
        if (s_user_dir[0])
            SHCreateDirectoryExW(NULL, s_user_dir, NULL);
        for (int i = 0; i < (int)(sizeof(subs) / sizeof(subs[0])); i++) {
            swprintf_s(dir, MAX_PATH, L"%s\\%s", s_save_dir, subs[i]);
            SHCreateDirectoryExW(NULL, dir, NULL);
        }
        /* The partition devices' images, recreated empty each start: a
         * device's length comes from s_part_sectors, and its image holds only
         * what has been written. Nothing in them outlives a run anyway -- the
         * table written below goes over sector 4, where XAPI reads and writes
         * its cache-partition table, so a title formats its cache partition
         * again every start. Marked sparse, so a write far into a partition
         * does not allocate the gap before it. */
        for (int p = 0; p < XBOX_PART_COUNT; p++) {
            HANDLE h;
            DWORD ret;

            swprintf_s(image, MAX_PATH, L"%s\\Partition%d.img", s_save_dir, p);
            h = CreateFileW(image, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h == INVALID_HANDLE_VALUE)
                continue;
            DeviceIoControl(h, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &ret, NULL);
            s_part_image[p].set = part_identity(h, &s_part_image[p].vol,
                                                &s_part_image[p].hi,
                                                &s_part_image[p].lo);
            CloseHandle(h);
        }
        swprintf_s(image, MAX_PATH, L"%s\\%s", s_save_dir, XBOX_DISK_IMAGE_NAME);
        xbox_write_partition_table(image);
    }

    s_initialized = TRUE;
    xbox_log(XBOX_LOG_INFO, XBOX_LOG_PATH, "Path init: game=%S, save=%S, user=%S",
             s_game_dir, s_save_dir, s_user_dir);
}

void xbox_path_set_user_dir(const char* user_dir)
{
    WCHAR given[MAX_PATH];
    size_t len;

    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, user_dir, -1, given, MAX_PATH))
        MultiByteToWideChar(CP_ACP, 0, user_dir, -1, given, MAX_PATH);
    /* A whole path, with backslashes: SHCreateDirectoryExW takes no other. */
    if (!GetFullPathNameW(given, MAX_PATH, s_user_dir, NULL))
        wcscpy_s(s_user_dir, MAX_PATH, given);
    len = wcslen(s_user_dir);
    if (len > 0 && s_user_dir[len - 1] == L'\\')
        s_user_dir[len - 1] = L'\0';
    SHCreateDirectoryExW(NULL, s_user_dir, NULL);
    xbox_log(XBOX_LOG_INFO, XBOX_LOG_PATH, "Path: user=%S", s_user_dir);
}

/* The host path the last translation produced.
 *
 * A caller that wants to act on the file a title just opened -- playing an FMV
 * the host can decode itself, say -- has the guest path but not the host one,
 * and re-deriving it would duplicate every rule above. */
/* Thread-local: several threads open files at once, and a plain static let one
 * thread's translation overwrite another's between the translate and the read.
 * That showed up as the FMV trigger firing on roughly two runs in three. */
static XBOX_THREAD_LOCAL wchar_t s_last_host_path[MAX_PATH];

static void xbox_remember_host_path(const wchar_t *p)
{
    if (p) wcsncpy_s(s_last_host_path, MAX_PATH, p, _TRUNCATE);
}

const wchar_t *xbox_LastHostPath(void)
{
    return s_last_host_path;
}


BOOL xbox_translate_path(const char* xbox_path, xbox_host_char* host_path_buf, DWORD buf_size)
{
    const char*  remainder = NULL;
    const WCHAR* base_dir  = NULL;
    const char*  sub_dir   = NULL;
    int          skip;

    if (!xbox_path || !host_path_buf || buf_size == 0)
        return FALSE;

    if (!s_initialized)
        xbox_path_init(NULL, NULL);

    {
        char linked[512];
        if (resolve_symlink(xbox_path, linked, sizeof(linked)))
            return xbox_translate_path(linked, host_path_buf, buf_size);
    }

    if (xbox_partition_device_path(xbox_path, host_path_buf, buf_size)) {
        recomp_log_i(RL_INFO, PATH, " %s -> partition image\n", xbox_path);
        return TRUE;
    }

    for (int i = 0; i < PATH_RULE_COUNT; i++) {
        skip = match_rule(i, xbox_path, s_user_dir[0] != L'\0');
        if (skip) {
            remainder = xbox_path + skip;
            base_dir  = s_rules[i].base == PATH_USER_DIR ? s_user_dir
                      : s_rules[i].base == PATH_SAVE_DIR ? s_save_dir : s_game_dir;
            sub_dir   = s_rules[i].sub_win;
            goto translate;
        }
    }

    xbox_log(XBOX_LOG_WARN, XBOX_LOG_PATH, "Unrecognized Xbox path: %s", xbox_path);
    MultiByteToWideChar(CP_ACP, 0, xbox_path, -1, host_path_buf, buf_size);
    return TRUE;

translate:
    recomp_log_i(RL_INFO, PATH, " %s\n", xbox_path);
    {
        WCHAR remainder_wide[MAX_PATH];
        MultiByteToWideChar(CP_ACP, 0, remainder, -1, remainder_wide, MAX_PATH);

        for (WCHAR* p = remainder_wide; *p; p++) {
            if (*p == L'/') *p = L'\\';
        }

        if (sub_dir) {
            WCHAR sub_wide[MAX_PATH];
            MultiByteToWideChar(CP_ACP, 0, sub_dir, -1, sub_wide, MAX_PATH);
            swprintf_s(host_path_buf, buf_size, L"%s%s\\%s", base_dir, sub_wide, remainder_wide);

            WCHAR dir_path[MAX_PATH];
            swprintf_s(dir_path, MAX_PATH, L"%s%s", base_dir, sub_wide);
            CreateDirectoryW(s_save_dir, NULL);
            CreateDirectoryW(dir_path, NULL);
        } else {
            swprintf_s(host_path_buf, buf_size, L"%s\\%s", base_dir, remainder_wide);
        }

        /* An empty remainder means the title opened the device itself, so
         * the join above leaves a trailing separator -- which CreateFileW
         * rejects even with FILE_FLAG_BACKUP_SEMANTICS, turning an existing
         * directory into STATUS_OBJECT_PATH_NOT_FOUND. */
        {
            size_t n = wcslen(host_path_buf);
            while (n > 1 && (host_path_buf[n - 1] == L'\\'
                             || host_path_buf[n - 1] == L'/'))
                host_path_buf[--n] = L'\0';
        }

        XBOX_TRACE(XBOX_LOG_PATH, "%s -> %S", xbox_path, host_path_buf);
        xbox_remember_host_path(host_path_buf);
        return TRUE;
    }
}

/* ======================================================================== */
#else /* !_WIN32  -- POSIX / Linux */
/* ======================================================================== */

static __thread wchar_t s_last_host_path_posix[MAX_PATH];
const wchar_t *xbox_LastHostPath(void) { return s_last_host_path_posix; }

#include <unistd.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>

static char s_game_dir[MAX_PATH];
static char s_save_dir[MAX_PATH];
static char s_user_dir[MAX_PATH];
static BOOL s_initialized = FALSE;

/* Partition devices on POSIX -- same scheme as the Win32 build above: the raw
 * disk (Partition0) is an image file carrying the retail partition table at
 * sector 4, and every partition is an image file that starts empty, its
 * length taken from s_part_sectors, so XAPI's utility-drive mount finds the
 * cache partitions it expects. See the Win32 block for the reasoning. */
#include <fcntl.h>
#define XBOX_PART_TABLE_OFFSET 0x800
#define XBOX_PART_IN_USE       0x80000000u

static void posix_write_partition_table(const char *path)
{
    static const struct { const char *name; uint32_t start, size; } parts[] = {
        { "XBOX_PART_X",  0x00000400, 0x00177000 },
        { "XBOX_PART_Y",  0x00177400, 0x00177000 },
        { "XBOX_PART_Z",  0x002EE400, 0x00177000 },
        { "XBOX_PART_C",  0x00465400, 0x000FA000 },
        { "XBOX_PART_E",  0x0055F400, 0x00465400 },
    };
    unsigned char sector[512];
    int fd = open(path, O_RDWR | O_CREAT, 0644);
    if (fd < 0) return;
    memset(sector, 0, sizeof(sector));
    memcpy(sector, "****PARTINFO****", 16);
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
        unsigned char *e = sector + 48 + i * 32;
        size_t n = strlen(parts[i].name);
        memset(e, ' ', 16);
        memcpy(e, parts[i].name, n < 16 ? n : 16);
        uint32_t v = XBOX_PART_IN_USE; memcpy(e + 16, &v, 4);
        memcpy(e + 20, &parts[i].start, 4);
        memcpy(e + 24, &parts[i].size, 4);
    }
    pwrite(fd, sector, sizeof(sector), XBOX_PART_TABLE_OFFSET);
    close(fd);
}

/* Recreated empty each start, as in the Win32 block (see there for why
 * nothing in them needs to outlive a run). */
static void posix_create_partition_images(void)
{
    char image[MAX_PATH];
    for (int p = 0; p < XBOX_PART_COUNT; p++) {
        snprintf(image, sizeof(image), "%s/Partition%d.img", s_save_dir, p);
        int fd = open(image, O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
    }
    snprintf(image, sizeof(image), "%s/Partition0.img", s_save_dir);
    posix_write_partition_table(image);
}

static BOOL posix_partition_device_path(const char *xbox_path, char *out, DWORD n)
{
    if (g_xbox_translate_want_dir) return FALSE;   /* directory open -> filesystem view */
    static const char *prefix = "\\Device\\Harddisk0\\Partition";
    int len = match_prefix(xbox_path, prefix);
    if (!len) return FALSE;
    int digit = xbox_path[len];
    if (digit < '0' || digit > '9') return FALSE;
    const char *rest = xbox_path + len + 1;
    /* "partition1\" is the root directory of the game/save filesystem, not
     * the device -- leave it to the rules table. */
    if (*rest == '\\' || *rest == '/') { if (digit == '1' || digit == '2') return FALSE; rest++; }
    if (*rest != '\0') return FALSE;
    snprintf(out, n, "%s/Partition%c.img", s_save_dir, digit);
    return TRUE;
}

ULONGLONG xbox_partition_length(HANDLE h)
{
    const char *path = w32_handle_path(h);
    char image[MAX_PATH];

    if (!path)
        return 0;
    for (int p = 0; p < XBOX_PART_COUNT; p++) {
        snprintf(image, sizeof(image), "%s/Partition%d.img", s_save_dir, p);
        if (!strcmp(path, image))
            return s_part_sectors[p] * 512ull;
    }
    return 0;
}

/* Strip a single trailing '/' (but never the root '/'). */
/* The disc's file names are case-insensitive, as they are on the console
 * and on a Mac's default filesystem -- the title asks for
 * Media\\Player\\TypeA.bin and the disc has typea.bin. On a case-sensitive
 * filesystem (Linux) that open fails, and the title's loader retries it
 * forever on the "Now Loading" screen. So when a translated path does not
 * exist as spelled, each component under the game or save directory that
 * does not is looked up in its parent ignoring case. A component with no
 * match ends the walk and the rest is left as asked, which is what creating
 * a new file wants. */
#include <dirent.h>
#include <strings.h>
static void resolve_case(char *path, const char *base)
{
    struct stat st;
    size_t blen;
    char *p;
    if (!base || !*base || lstat(path, &st) == 0) return;
    if (errno != ENOENT && errno != ENOTDIR) return;
    blen = strlen(base);
    if (strncmp(path, base, blen) != 0) return;
    p = path + blen;
    while (*p == '/') p++;
    while (*p) {
        char *slash = strchr(p, '/');
        if (slash) *slash = '\0';
        if (lstat(path, &st) != 0) {
            char *sep = p - 1;            /* the '/' this component follows */
            DIR *d;
            struct dirent *e;
            int found = 0;
            *sep = '\0';
            d = opendir(path[0] ? path : "/");
            *sep = '/';
            if (d) {
                while ((e = readdir(d)) != NULL)
                    if (!strcasecmp(e->d_name, p)) {
                        memcpy(p, e->d_name, strlen(p));
                        found = 1;
                        break;
                    }
                closedir(d);
            }
            if (!found) { if (slash) *slash = '/'; return; }
        }
        if (!slash) return;
        *slash = '/';
        p = slash + 1;
        while (*p == '/') p++;
    }
}

static void strip_trailing_slash(char* s)
{
    size_t len = strlen(s);
    if (len > 1 && s[len - 1] == '/')
        s[len - 1] = '\0';
}

/* Recursively create a directory and all missing parents. */
static void mkdir_p(const char* path)
{
    char tmp[MAX_PATH];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp))
        return;
    memcpy(tmp, path, len + 1);

    for (char* p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
                xbox_log(XBOX_LOG_WARN, XBOX_LOG_PATH, "mkdir %s: %s", tmp, strerror(errno));
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
        xbox_log(XBOX_LOG_WARN, XBOX_LOG_PATH, "mkdir %s: %s", tmp, strerror(errno));
}

void xbox_path_init(const char* game_dir, const char* save_dir)
{
    if (game_dir) {
        snprintf(s_game_dir, sizeof(s_game_dir), "%s", game_dir);
    } else {
        /* Neutral default: CWD/"game", the layout game projects use. */
        char cwd[MAX_PATH];
        if (!getcwd(cwd, sizeof(cwd)))
            snprintf(cwd, sizeof(cwd), ".");
        snprintf(s_game_dir, sizeof(s_game_dir), "%s/game", cwd);
    }

    if (save_dir) {
        snprintf(s_save_dir, sizeof(s_save_dir), "%s", save_dir);
    } else {
        /* XDG base-directory spec: $XDG_DATA_HOME or ~/.local/share */
        const char* xdg = sw_text(SW_XDG_DATA_HOME);
        if (xdg && xdg[0]) {
            snprintf(s_save_dir, sizeof(s_save_dir), "%s/xboxrecomp", xdg);
        } else {
            const char* home = sw_text(SW_HOME);
            snprintf(s_save_dir, sizeof(s_save_dir), "%s/.local/share/xboxrecomp",
                     (home && home[0]) ? home : ".");
        }
    }

    /* The player's own folder for E:\UDATA and E:\TDATA, when the launcher
     * gives one (JSRF_USER_DIR: both launchers' data folder's saves);
     * without it they stay in the game dir. */
    {
        const char* user_dir = sw_text(SW_JSRF_USER_DIR);
        snprintf(s_user_dir, sizeof(s_user_dir), "%s", user_dir ? user_dir : "");
    }

    strip_trailing_slash(s_game_dir);
    strip_trailing_slash(s_save_dir);
    strip_trailing_slash(s_user_dir);

    s_initialized = TRUE;
    {
        static const char *subs[] = { "TitleData", "UserData", "Cache", "SystemData" };
        char dir[MAX_PATH];
        mkdir_p(s_save_dir);
        if (s_user_dir[0])
            mkdir_p(s_user_dir);
        for (int i = 0; i < 4; i++) {
            snprintf(dir, sizeof(dir), "%s/%s", s_save_dir, subs[i]);
            mkdir_p(dir);
        }
        posix_create_partition_images();
    }
    xbox_log(XBOX_LOG_INFO, XBOX_LOG_PATH, "Path init: game=%s, save=%s, user=%s",
             s_game_dir, s_save_dir, s_user_dir);
}

void xbox_path_set_user_dir(const char* user_dir)
{
    snprintf(s_user_dir, sizeof(s_user_dir), "%s", user_dir);
    strip_trailing_slash(s_user_dir);
    mkdir_p(s_user_dir);
    xbox_log(XBOX_LOG_INFO, XBOX_LOG_PATH, "Path: user=%s", s_user_dir);
}

BOOL xbox_translate_path(const char* xbox_path, xbox_host_char* host_path_buf, DWORD buf_size)
{
    const char* remainder = NULL;
    const char* base_dir  = NULL;
    const char* sub_dir   = NULL;
    int         skip;

    if (!xbox_path || !host_path_buf || buf_size == 0)
        return FALSE;

    if (!s_initialized)
        xbox_path_init(NULL, NULL);

    {
        char linked[512];
        if (resolve_symlink(xbox_path, linked, sizeof(linked)))
            return xbox_translate_path(linked, host_path_buf, buf_size);
    }

    if (posix_partition_device_path(xbox_path, host_path_buf, buf_size)) {
        recomp_log_i(RL_INFO, PATH, " %s -> partition image %s\n", xbox_path, host_path_buf);
        return TRUE;
    }

    for (int i = 0; i < PATH_RULE_COUNT; i++) {
        skip = match_rule(i, xbox_path, s_user_dir[0] != '\0');
        if (skip) {
            remainder = xbox_path + skip;
            base_dir  = s_rules[i].base == PATH_USER_DIR ? s_user_dir
                      : s_rules[i].base == PATH_SAVE_DIR ? s_save_dir : s_game_dir;
            sub_dir   = s_rules[i].sub_posix;
            goto translate;
        }
    }

    /* Unrecognized path: pass through, just normalize separators. */
    xbox_log(XBOX_LOG_WARN, XBOX_LOG_PATH, "Unrecognized Xbox path: %s", xbox_path);
    snprintf(host_path_buf, buf_size, "%s", xbox_path);
    for (char* p = host_path_buf; *p; p++)
        if (*p == '\\') *p = '/';
    return TRUE;

translate:
    {
        char remainder_posix[MAX_PATH];
        snprintf(remainder_posix, sizeof(remainder_posix), "%s", remainder);

        /* Xbox paths use backslashes -> POSIX slashes. */
        for (char* p = remainder_posix; *p; p++)
            if (*p == '\\') *p = '/';

        if (sub_dir) {
            snprintf(host_path_buf, buf_size, "%s%s/%s",
                     base_dir, sub_dir, remainder_posix);

            /* Ensure the save directory tree exists. */
            char dir_path[MAX_PATH];
            snprintf(dir_path, sizeof(dir_path), "%s%s", base_dir, sub_dir);
            mkdir_p(dir_path);
        } else {
            snprintf(host_path_buf, buf_size, "%s/%s", base_dir, remainder_posix);
        }

        {
            size_t n = strlen(host_path_buf);
            while (n > 1 && host_path_buf[n - 1] == '/')
                host_path_buf[--n] = '\0';
        }
        resolve_case(host_path_buf, base_dir);

        XBOX_TRACE(XBOX_LOG_PATH, "%s -> %s", xbox_path, host_path_buf);
        return TRUE;
    }
}

#endif /* _WIN32 */

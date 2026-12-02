#define __SYLIXOS_KERNEL
#include "shell_enhance.h"

/*
 * enmode: per-shell enhanced-mode switch and prompt marker.
 *
 * A shell keyword runs in the calling shell thread, so thread notepads are a
 * natural per-shell storage:
 *
 *   notepad 0  : owned by ttinyShell, holds __TSHELL_PROMPT_CTX *
 *   notepad 1  : SE_MODE_MAGIC while enhanced mode is ON
 *   notepad 2  : first  8 bytes of the original prompt ps_color
 *   notepad 3  : last   4 bytes of the original prompt ps_color
 *
 * The prompt prints ctx->ps_color immediately before "user@host".  Replacing
 * it with the ANSI sequence "\033[33mENH " turns
 *
 *   [root@sylixos:/root]#
 *
 * into
 *
 *   [ENH root@sylixos:/root]#
 *
 * Notepads are zeroed when a thread is initialised or restarted, so a new
 * shell starts with enhanced mode OFF and no stale marker.
 *
 * The prompt context is a private Base structure.  Its layout is mirrored by
 * SE_TSHELL_PROMPT_CTX from shell_enhance.h.  Before writing through the
 * pointer we validate it strictly (non-NULL, current uid/gid, NUL-terminated
 * user and ps_color); on any doubt the struct is left untouched and only the
 * mode flag is set, so the command still works even when the prompt cannot be
 * decorated.
 */

#define SE_ENH_MARKER          "\033[33mENH "
#define SE_ENH_MARKER_SIZE     (sizeof(SE_ENH_MARKER))   /* 10 bytes incl NUL */

/*
 * The notepad payload is a ULONG.  This Base is LP64 (aarch64), so 8 + 4
 * bytes of ps_color fit exactly into notepads 2 and 3.
 */
#define SE_PS_LO_BYTES         (sizeof(ULONG))
#define SE_PS_HI_BYTES         (SE_PS_COLOR_SIZE - sizeof(ULONG))

typedef char se_ps_ulong_size_check[(sizeof(ULONG) == 8) ? 1 : -1];
typedef char se_marker_size_check[(SE_ENH_MARKER_SIZE <= SE_PS_COLOR_SIZE) ? 1 : -1];

/*
 * Notepad 0 holds the shell's private prompt context as an integer.  The
 * reverse cast is the standard SylixOS idiom for pointer-valued notepads.
 */
static SE_TSHELL_PROMPT_CTX *se_prompt_ctx(VOID)
{
    return (SE_TSHELL_PROMPT_CTX *)(PVOID)(ULONG)API_ThreadCurNotePad(0);
}

/*
 * Strict sanity check.  Reading through a stale pointer cannot be made safe,
 * but a NULL pointer, a context belonging to another user, or unterminated
 * strings are rejected before any write.
 */
static BOOL se_prompt_ctx_valid(SE_TSHELL_PROMPT_CTX *ctx)
{
    if (ctx == LW_NULL) {
        return LW_FALSE;
    }
    if (ctx->uid != getuid()) {
        return LW_FALSE;
    }
    if (ctx->gid != getgid()) {
        return LW_FALSE;
    }
    if (memchr(ctx->user, '\0', MAX_FILENAME_LENGTH) == LW_NULL) {
        return LW_FALSE;
    }
    if (memchr(ctx->ps_color, '\0', SE_PS_COLOR_SIZE) == LW_NULL) {
        return LW_FALSE;
    }
    return LW_TRUE;
}

/*
 * Pack ps_color into the two ULONG notepad values.  Only the low four bytes
 * of the "hi" word are meaningful; the upper bytes stay zero.
 */
static VOID se_prompt_pack(SE_TSHELL_PROMPT_CTX *ctx, ULONG *lo, ULONG *hi)
{
    *lo = 0;
    *hi = 0;
    memcpy(lo, ctx->ps_color, SE_PS_LO_BYTES);
    memcpy(hi, ctx->ps_color + SE_PS_LO_BYTES, SE_PS_HI_BYTES);
}

static VOID se_prompt_unpack(SE_TSHELL_PROMPT_CTX *ctx, ULONG lo, ULONG hi)
{
    memcpy(ctx->ps_color, &lo, SE_PS_LO_BYTES);
    memcpy(ctx->ps_color + SE_PS_LO_BYTES, &hi, SE_PS_HI_BYTES);
}

static BOOL se_prompt_save(SE_TSHELL_PROMPT_CTX *ctx, ULONG *lo, ULONG *hi)
{
    se_prompt_pack(ctx, lo, hi);

    if ((API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_PS_LO, *lo) != ERROR_NONE) ||
        (API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_PS_HI, *hi) != ERROR_NONE)) {
        /* Do not leave a half-saved marker that off could mistake for real state. */
        (VOID)API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_PS_LO, 0);
        (VOID)API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_PS_HI, 0);
        return LW_FALSE;
    }

    return LW_TRUE;
}

static VOID se_prompt_restore(SE_TSHELL_PROMPT_CTX *ctx)
{
    ULONG lo = API_ThreadCurNotePad(SE_NOTE_PS_LO);
    ULONG hi = API_ThreadCurNotePad(SE_NOTE_PS_HI);

    se_prompt_unpack(ctx, lo, hi);
}

static VOID se_prompt_write_marker(SE_TSHELL_PROMPT_CTX *ctx)
{
    memset(ctx->ps_color, 0, SE_PS_COLOR_SIZE);
    memcpy(ctx->ps_color, SE_ENH_MARKER, SE_ENH_MARKER_SIZE);
}

static VOID se_prompt_notes_clear(VOID)
{
    (VOID)API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_PS_LO, 0);
    (VOID)API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_PS_HI, 0);
}

/*
 * Status helper: saved color words or the literal marker in a valid context
 * both count as "the prompt is decorated".
 */
static BOOL se_prompt_marker_active(VOID)
{
    SE_TSHELL_PROMPT_CTX *ctx;

    if (API_ThreadCurNotePad(SE_NOTE_PS_LO) != 0) {
        return LW_TRUE;
    }
    if (API_ThreadCurNotePad(SE_NOTE_PS_HI) != 0) {
        return LW_TRUE;
    }

    ctx = se_prompt_ctx();
    if (se_prompt_ctx_valid(ctx)) {
        if (memcmp(ctx->ps_color, SE_ENH_MARKER, SE_ENH_MARKER_SIZE) == 0) {
            return LW_TRUE;
        }
    }
    return LW_FALSE;
}

BOOL se_mode_on(VOID)
{
    return (API_ThreadCurNotePad(SE_NOTE_MODE) == SE_MODE_MAGIC) ? LW_TRUE : LW_FALSE;
}

static VOID se_banner_on(BOOL marker_active)
{
    printf("shell_enhance: enhanced mode ON\n");
    printf("cd -> enhanced cd (cd - supported)\n");
    printf("rm -> enhanced rm (-r/-f/-v/--allow-top)\n");
    if (marker_active) {
        printf("prompt: [ENH ...]\n");
    } else {
        printf("prompt marker unavailable; mode is active but not shown in prompt\n");
    }
    printf("type 'enmode off' to exit\n");
}

static VOID se_banner_off(VOID)
{
    printf("shell_enhance: enhanced mode OFF\n");
    printf("cd/rm restored to builtin behavior\n");
}

/*
 * Turn enhanced mode on.  The prompt is decorated only after validation; if
 * the mode notepad cannot be written, the prompt is rolled back to its saved
 * value and the command reports failure.
 */
static INT se_enmode_activate(VOID)
{
    SE_TSHELL_PROMPT_CTX *ctx;
    BOOL                  marker_active = LW_FALSE;
    ULONG                 saved_lo      = 0;
    ULONG                 saved_hi      = 0;

    ctx = se_prompt_ctx();
    if (se_prompt_ctx_valid(ctx) && se_prompt_save(ctx, &saved_lo, &saved_hi)) {
        se_prompt_write_marker(ctx);
        marker_active = LW_TRUE;
    }

    if (API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_MODE, SE_MODE_MAGIC) != ERROR_NONE) {
        if (marker_active) {
            se_prompt_unpack(ctx, saved_lo, saved_hi);
        }
        se_prompt_notes_clear();
        fprintf(stderr, "shell_enhance: cannot enable enhanced mode (notepad update failed)\n");
        return 1;
    }

    se_banner_on(marker_active);
    return 0;
}

/*
 * Turn enhanced mode off.  The flag is cleared first, then the prompt color
 * is restored if the current context is still usable.
 */
static INT se_enmode_deactivate(VOID)
{
    SE_TSHELL_PROMPT_CTX *ctx;

    if (API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_MODE, 0) != ERROR_NONE) {
        fprintf(stderr, "shell_enhance: cannot disable enhanced mode (notepad update failed)\n");
        return 1;
    }

    ctx = se_prompt_ctx();
    if (se_prompt_ctx_valid(ctx) && se_prompt_marker_active()) {
        se_prompt_restore(ctx);
    }
    se_prompt_notes_clear();

    se_banner_off();
    return 0;
}

static INT se_enmode_usage(VOID)
{
    fprintf(stderr, "Usage: enmode [on | off | status]\n");
    return 2;
}

static INT se_enmode_status(VOID)
{
    if (se_mode_on()) {
        printf("enhanced mode: ON\n");
        printf("prompt marker: %s\n",
               se_prompt_marker_active() ? "active" : "unavailable");
    } else {
        printf("enhanced mode: OFF\n");
    }
    return 0;
}

INT se_enmode(INT argc, PCHAR argv[])
{
    if (argc > 2) {
        return se_enmode_usage();
    }

    if (argc == 2) {
        if (argv == LW_NULL) {
            return se_enmode_usage();
        }
        if (strcmp(argv[1], "on") == 0) {
            if (se_mode_on()) {
                printf("enhanced mode: already ON\n");
                return 0;
            }
            return se_enmode_activate();
        }
        if (strcmp(argv[1], "off") == 0) {
            if (!se_mode_on()) {
                printf("enhanced mode: already OFF\n");
                se_prompt_notes_clear();
                return 0;
            }
            return se_enmode_deactivate();
        }
        if (strcmp(argv[1], "status") == 0) {
            return se_enmode_status();
        }
        return se_enmode_usage();
    }

    /* No argument: toggle the current state. */
    if (se_mode_on()) {
        return se_enmode_deactivate();
    }
    return se_enmode_activate();
}

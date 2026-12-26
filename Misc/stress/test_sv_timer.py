"""Check sv_settimer main-thread deadline scheduling under sanitizers.

Run with: python3 Misc/stress/test_sv_timer.py (requires cc with address and
undefined-behavior sanitizers). Compiles the production timer state and
functions directly from Quake/sv_main.c against a fake 64-bit SDL_GetTicks()
clock and command buffer.
"""

from pathlib import Path
import os
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
sv_main = (ROOT / "Quake/sv_main.c").read_text()
start = sv_main.index("// sv_timer -- woods #svtimer")
timer_src = sv_main[start:]

HARNESS_PREFIX = r'''
#include <assert.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { false, true } qboolean;
typedef uint64_t Uint64;

static Uint64 fake_ticks;
static Uint64 SDL_GetTicks(void) { return fake_ticks; }

static int fake_argc;
static const char *fake_argv[16];
static int Cmd_Argc(void) { return fake_argc; }
static const char *Cmd_Argv(int i) { return (i >= 0 && i < fake_argc) ? fake_argv[i] : ""; }

static void Con_Printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_end(ap);
    (void)fmt;
}

static char *va(const char *fmt, ...)
{
    static char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return buf;
}

static size_t q_strlcpy(char *dst, const char *src, size_t size)
{
    size_t len = strlen(src);
    if (size > 0)
    {
        size_t copy = len < size - 1 ? len : size - 1;
        memcpy(dst, src, copy);
        dst[copy] = '\0';
    }
    return len;
}

static size_t q_strlcat(char *dst, const char *src, size_t size)
{
    size_t dlen = strlen(dst);
    size_t slen = strlen(src);
    if (dlen >= size)
        return size + slen;
    return dlen + q_strlcpy(dst + dlen, src, size - dlen);
}

static char cbuf_log[4096];
static int cbuf_exec_count;
static void Cbuf_AddText(const char *text)
{
    if (!strcmp(text, "\n"))
        cbuf_exec_count++;
    q_strlcat(cbuf_log, text, sizeof(cbuf_log));
}

void SV_CleanupTimer(void);
'''

HARNESS_TESTS = r'''
static void run_cmd(int argc, ...)
{
    va_list ap;
    int i;
    fake_argc = argc;
    va_start(ap, argc);
    for (i = 0; i < argc; i++)
        fake_argv[i] = va_arg(ap, const char *);
    va_end(ap);
    SV_SetTimer_f();
}

static void reset_log(void)
{
    cbuf_log[0] = '\0';
    cbuf_exec_count = 0;
}

int main(void)
{
    /* Finite timer preserves exact execution count even across a long stall,
     * and fires at most once per frame (no burst). */
    fake_ticks = 1000;
    reset_log();
    run_cmd(4, "sv_settimer", "3", "1.0", "say ping");
    assert(sv_timer_active && sv_timer_remaining == 3 && sv_timer_interval_ms == 1000);

    fake_ticks = 1999;
    SV_ProcessTimerExecution();
    assert(cbuf_exec_count == 0);

    /* 5-second stall: fires once, does not burst or lose remaining executions. */
    fake_ticks = 6000;
    SV_ProcessTimerExecution();
    assert(cbuf_exec_count == 1 && sv_timer_remaining == 2 && sv_timer_active);
    assert(sv_timer_next_tick == 7000);

    /* Calling again on the same tick does not burst. */
    SV_ProcessTimerExecution();
    assert(cbuf_exec_count == 1);

    /* Remaining two executions fire on schedule, then timer disarms. */
    fake_ticks = 7005; /* slight frame jitter */
    SV_ProcessTimerExecution();
    assert(cbuf_exec_count == 2 && sv_timer_remaining == 1 && sv_timer_active);
    assert(sv_timer_next_tick == 8000); /* no drift under small jitter */

    fake_ticks = 8000;
    SV_ProcessTimerExecution();
    assert(cbuf_exec_count == 3 && sv_timer_remaining == 0 && !sv_timer_active);
    assert(strcmp(cbuf_log, "say ping\nsay ping\nsay ping\n") == 0);

    fake_ticks = 20000;
    SV_ProcessTimerExecution();
    assert(cbuf_exec_count == 3);

    /* Infinite timer (-1) never mutates sv_timer_remaining and works past UINT32_MAX. */
    fake_ticks = (Uint64)UINT32_MAX - 50;
    reset_log();
    run_cmd(4, "sv_settimer", "-1", "0.1", "echo tick");
    assert(sv_timer_active && sv_timer_remaining == -1 && sv_timer_interval_ms == 100);

    for (int i = 0; i < 5; i++)
    {
        fake_ticks += 100;
        SV_ProcessTimerExecution();
        assert(sv_timer_remaining == -1 && sv_timer_active);
    }
    assert(cbuf_exec_count == 5);

    /* Disable with "sv_settimer 0". */
    run_cmd(2, "sv_settimer", "0");
    assert(!sv_timer_active && sv_timer_remaining == 0);
    fake_ticks += 1000;
    SV_ProcessTimerExecution();
    assert(cbuf_exec_count == 5);

    /* Reject invalid counts/intervals (including NaN) and clamp huge/tiny intervals without UB. */
    run_cmd(4, "sv_settimer", "1", "nan", "echo bad");
    assert(!sv_timer_active);
    run_cmd(4, "sv_settimer", "1", "0", "echo bad");
    assert(!sv_timer_active);
    run_cmd(4, "sv_settimer", "0", "1", "echo bad");
    assert(!sv_timer_active);
    run_cmd(4, "sv_settimer", "1", "1e30", "echo huge");
    assert(sv_timer_active && sv_timer_interval_ms == UINT32_MAX);
    run_cmd(4, "sv_settimer", "1", "0.0001", "echo tiny");
    assert(sv_timer_active && sv_timer_interval_ms == 1);

    SV_CleanupTimer();
    assert(!sv_timer_active);

    printf("sv_timer: PASS (stall count preservation, no burst, no drift, infinite -1, 64-bit ticks, bounds)\n");
    return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory(prefix="qssm-sv-timer-") as tmp:
        path = Path(tmp)
        source = path / "test_sv_timer.c"
        binary = path / "test_sv_timer"
        source.write_text(HARNESS_PREFIX + timer_src + HARNESS_TESTS)
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-function", "-Wno-unused-parameter", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", str(source), "-o", str(binary)], check=True)
        result = subprocess.run([str(binary)], capture_output=True, text=True)
        print(result.stdout, end="")
        if result.returncode:
            print(result.stderr)
            raise SystemExit("sv_timer test failed")


if __name__ == "__main__":
    main()

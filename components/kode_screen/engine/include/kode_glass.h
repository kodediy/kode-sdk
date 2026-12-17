/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_glass.h
 * @brief The glass: the screen's frames into the panel's back framebuffer,
 *        through AO_Display. Private; never installed.
 *
 * The screen's Active Object holds one kode_glass_t and calls it from its own
 * thread alone. It draws only on a panel that is up with two framebuffers,
 * while the glass is not parked, and never again after a frame that did not
 * end.
 *
 * A frame is two blocking calls of one step. kode_glass_frame_build() waits
 * for the flip posted before it and builds the frame of up to three stages
 * into the glass's frame block; kode_glass_frame_run() lends the block to
 * AO_Display, which runs its passes into the back framebuffer and flips it.
 * Between the two the step answers the frame's waiters, so an app's own step
 * runs while the accelerator draws. This is design rule 3's renderer
 * exception (kaos.h, AO_Display): the step that draws waits for the frame's
 * answer, at most KODE_GLASS_WORST_MS, and AO_Display never waits for it.
 * Everything the passes read - the frame block, the engine's blocks and
 * textures, the shared masks - is freed by the screen's AO alone, which is
 * blocked in the run.
 *
 * The frame block is the glass's: AO_Display reads it only inside
 * display_compose_run(), and it is the glass's again on every answer but
 * KODE_IO_ERROR. After that one it is abandoned, never freed nor lent again,
 * with the pictures its passes write (kode_stage_abandon()), and the glass
 * draws nothing for the rest of the boot: the panel keeps its last frame.
 *
 * Two halves: kode_glass_rule.c decides, with no call into AO_Display, the
 * panel or the framework, and is host-tested; kode_glass.c makes those calls,
 * on the target alone.
 */
#ifndef KODE_GLASS_H_
#define KODE_GLASS_H_

#include <stdbool.h>
#include <stdint.h>

#include "kaos.h"
#include "kdrv_compose_frame.h"
#include "kode_defs.h"
#include "kode_stage.h"
#include "kode_time_us.h"
#include "kqp.h"
#include "kqp_signals.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KODE_GLASS_SETTLE_MS 500U  /**< The wait for the last flip: kdrv_display_flush_wait()'s bound. */
#define KODE_GLASS_TAKE_MS   500U  /**< The wait for AO_Display to take the frame. */
#define KODE_GLASS_RUN_MS    2000U /**< The wait for its passes: DISPLAY_COMPOSE_RUN_MAX_MS. */
#define KODE_GLASS_WORST_MS  (KODE_GLASS_SETTLE_MS + KODE_GLASS_TAKE_MS + KODE_GLASS_RUN_MS) /**< 3000. */
#define KODE_GLASS_MS_PER_S  1000U /**< Milliseconds in a second. */
#define KODE_GLASS_US_PER_MS 1000U /**< Microseconds in a millisecond. */

_Static_assert(KODE_GLASS_RUN_MS == DISPLAY_COMPOSE_RUN_MAX_MS, "a frame runs within AO_Display's own bound");
#ifdef CONFIG_ESP_TASK_WDT_TIMEOUT_S
_Static_assert(KODE_GLASS_WORST_MS < ((uint32_t)CONFIG_ESP_TASK_WDT_TIMEOUT_S * KODE_GLASS_MS_PER_S),
               "a frame blocks the screen's AO for less than the task watchdog's period");
#endif

#define KODE_GLASS_ROOM_PASSES 64U   /**< The backgrounds, a smaller stage's present and one bake. */
#define KODE_GLASS_COST_LOG_MS 1000U /**< How often the frame's cost is said: at NOTICE with
                                          CONFIG_KODE_SCREEN_COST_LOG, else at DEBUG. */
#define KODE_GLASS_RETRY_MS    1000U /**< The back-off after the display took no frame in time, or PSRAM gave none. */
#define KODE_GLASS_RETRY_US    (KODE_GLASS_RETRY_MS * KODE_GLASS_US_PER_MS) /**< The back-off, in the clock's us. */

/** @brief The system part's passes: the notice's sheet, disc, glyph and five
 *         lines; the page's title, line, number and unit. */
#define KODE_GLASS_SYSTEM_PASSES 12U
/** @brief The widgets' part's passes: what the frame leaves past the app's, the system's and the room. */
#define KODE_GLASS_WIDGET_PASSES \
    (((KDRV_COMPOSE_FRAME_MAX - KODE_STAGE_APP_PASSES) - KODE_GLASS_SYSTEM_PASSES) - KODE_GLASS_ROOM_PASSES)
_Static_assert((KODE_STAGE_APP_PASSES + KODE_GLASS_SYSTEM_PASSES + KODE_GLASS_ROOM_PASSES) < KDRV_COMPOSE_FRAME_MAX,
               "the widgets' part has passes of its own");

/** @brief A frame's passes and the pixels they write, by kind (KDRV_COMPOSE_PASS_*). */
typedef struct {
    uint32_t passes[KDRV_COMPOSE_PASS_KINDS]; /**< Passes of each kind. */
    uint32_t px[KDRV_COMPOSE_PASS_KINDS];     /**< Pixels they write, cut to their clips. */
    uint32_t scratch;                         /**< Passes that write a scratch picture. */
} kode_glass_tally_t;

/** @brief The frames' cost since the last line that said it. */
typedef struct {
    uint32_t           since;  /**< When the window began, khal_time_us() cut to 32 bits. */
    uint32_t           frames; /**< Frames run in it. */
    uint32_t           build;  /**< Microseconds spent building them, summed. */
    uint32_t           run;    /**< Microseconds AO_Display spent in their passes, summed. */
    uint32_t           most;   /**< The dearest frame's build and run, us. */
    uint32_t           late;   /**< The longest from a frame's due time to its build's start, us. */
    uint32_t           asks;   /**< Microseconds the screen's steps spent outside the frames, summed. */
    uint32_t           flip;   /**< Microseconds the builds waited for the flip before them, summed. */
    uint32_t           app;    /**< Microseconds from an answer to the next frame asked for, summed. */
    uint32_t           waits;  /**< The frames asked for that @c app sums. */
    uint32_t           queue;  /**< Microseconds those asks waited for the screen to take them, summed. */
    uint32_t           pace;   /**< Refreshes a frame took at the window's last frame. */
    uint32_t           motion; /**< Microseconds the steps of the bodies, sparks and shake took, summed. */
    kode_glass_tally_t tally;  /**< Their passes and pixels, summed. */
} kode_glass_cost_t;

/** @brief What one frame cost, as kode_glass_cost_add() takes it. */
typedef struct {
    kode_glass_tally_t tally; /**< Its passes and pixels. */
    uint32_t           build; /**< Its build, us. */
    uint32_t           run;   /**< AO_Display's time in its passes, us. */
    uint32_t           late;  /**< From its due time to its build's start, us. */
    uint32_t           asks;  /**< The screen's steps outside the frames since the last, us. */
    uint32_t           flip;  /**< Its build's wait for the flip before it, us. */
    uint32_t           app;   /**< Since the last, from an answer to the next frame asked for, us, summed. */
    uint32_t           waits; /**< The frames asked for that @c app sums. */
    uint32_t           queue; /**< Their wait for the screen to take them, us, summed. */
    uint32_t           pace;  /**< Refreshes a frame takes. */
    uint32_t           motion; /**< The step of the bodies, sparks and shake before its build, us. */
} kode_glass_sample_t;

/** @brief The glass's state: a field of the screen's own PSRAM block, zeroed before the first call. */
typedef struct {
    bool                  open;           /**< The panel is up. */
    bool                  parked;         /**< DISPLAY_PARK_SIG stopped the frames until DISPLAY_REPAINT_SIG. */
    bool                  direct;         /**< The panel offers a back and a front framebuffer. */
    bool                  lost;           /**< A frame never ended (KODE_IO_ERROR): none is drawn this boot. */
    bool                  posted;         /**< A flip is with the panel and its completion not yet waited for. */
    bool                  said_no_direct; /**< The glass said once why it cannot draw. */
    bool                  said_no_memory; /**< The glass said once that PSRAM gave no frame block. */
    bool                  whole;          /**< The next frame is drawn whole: a repaint, or a frame not shown. */
    bool                  held;           /**< A back-off holds the frames until @c until. */
    bool                  refused;        /**< The back-off is a build refusal's: a change to the screen lifts it. */
    bool                  shed;           /**< The last frame built left the widgets out: their part
                                           *   passed its budget, and the system's was drawn without it. */
    uint32_t              until;          /**< When it ends, khal_time_us() cut to 32 bits. */
    const kode_stage_t   *framed;         /**< The app's stage of the last frame built; NULL for none. */
    const kode_stage_t   *framed_widgets; /**< The widgets' stage it was offered; NULL for none. */
    const kode_stage_t   *framed_system;  /**< The system's stage it was offered; NULL for none. */
    kdrv_compose_frame_t *fr;             /**< The frame block, PSRAM; NULL before the first frame
                                           *   and after one that never ended. */
    bool                  built;          /**< A frame is built and waits for kode_glass_frame_run(). */
    uint32_t              late_us;        /**< The last frame built: from its due time to its build's start, us. */
    uint32_t              build_us;       /**< The last frame's build alone, after the wait for the flip, us. */
    uint32_t              run_us;         /**< AO_Display's time in its passes, us. */
    uint32_t              asks_us;        /**< The screen's steps outside the frames since the last frame run: its
                                           *   requests, their layout and what it owes, us; added by the screen. */
    uint32_t              flip_us;        /**< The last frame's wait for the flip before it, us. */
    uint32_t              app_us;         /**< Since the last frame run, from an answer to the next frame asked
                                           *   for, us, summed; added by the screen. */
    uint32_t              app_waits;      /**< The frames asked for that @c app_us sums; added by the screen. */
    uint32_t              queue_us;       /**< Their wait for the screen to take them, us, summed; added by the screen. */
    uint32_t              pace;           /**< Refreshes a frame takes; set by the screen. */
    uint32_t              motion_us;      /**< The step of the bodies, sparks and shake before the last frame
                                           *   built, us; set by the screen. */
    kode_glass_cost_t     cost;           /**< The cost window. */
} kode_glass_t;

/* ---- kode_glass_rule.c: the decisions, with no call into AO_Display ---- */

/**
 * @brief Whether the glass may draw a frame: open, not parked, with both
 *        framebuffers, and no frame lost.
 * @param g The glass.
 * @return true when it may; a back-off is kode_glass_waits()'s.
 */
bool kode_glass_can_draw(const kode_glass_t *g);

/**
 * @brief Whether a back-off holds the frames; one that ended is let go.
 * @param g      The glass.
 * @param now_us Now, khal_time_us() cut to 32 bits.
 * @return true while it holds; wraps as the clock does.
 */
bool kode_glass_waits(kode_glass_t *g, uint32_t now_us);

/**
 * @brief Take the panel's announcement: up or not, and its two framebuffers.
 *
 * A panel up again after it was down owes a whole frame.
 *
 * @param g     The glass.
 * @param up    The panel came up.
 * @param back  It offers a back framebuffer.
 * @param front It offers a front framebuffer.
 * @return true when the glass is to say, once for the boot, why it cannot
 *         draw: no panel, or not both framebuffers.
 */
bool kode_glass_offer(kode_glass_t *g, bool up, bool back, bool front);

/**
 * @brief DISPLAY_PARK_SIG: no frame is drawn until the repaint.
 * @param g The glass.
 */
void kode_glass_park(kode_glass_t *g);

/**
 * @brief DISPLAY_REPAINT_SIG: the glass draws again at once, a back-off let
 *        go, and the next frame whole (the link may have brought the
 *        framebuffers back new and black).
 * @param g The glass.
 */
void kode_glass_repaint(kode_glass_t *g);

/**
 * @brief Whether a frame is owed: the next is to be drawn whole, a stage
 *        offered is another than the last frame's, or one of them changed.
 * @param g       The glass.
 * @param app     The app's stage; NULL owes nothing.
 * @param widgets The widgets' stage; NULL for none.
 * @param system  The system's stage; NULL for none.
 * @return true when a frame is owed.
 */
bool kode_glass_owed(const kode_glass_t *g, const kode_stage_t *app, const kode_stage_t *widgets,
                     const kode_stage_t *system);

/**
 * @brief A stage is about to be freed: the glass forgets it framed it and
 *        owes a whole frame, so the glass stops showing it and a stage made
 *        later at the same address is drawn whole.
 * @param g The glass.
 * @param s The stage; NULL does nothing.
 */
void kode_glass_forget(kode_glass_t *g, const kode_stage_t *s);

/**
 * @brief The parts of a frame: the app's stage, the widgets' over it, the
 *        system's over both, each with its budget (KODE_STAGE_APP_PASSES,
 *        KODE_GLASS_WIDGET_PASSES, KODE_GLASS_SYSTEM_PASSES).
 * @param app     The app's stage, first; NULL makes no part at all.
 * @param widgets The widgets' stage; NULL while the compass page shows.
 * @param system  The system's stage; NULL for none.
 * @param parts   Filled in, in that order.
 * @return The parts filled in: 0 to KODE_STAGE_FRAME_PARTS.
 */
uint32_t kode_glass_parts(kode_stage_t *app, kode_stage_t *widgets, kode_stage_t *system,
                          kode_stage_part_t parts[KODE_STAGE_FRAME_PARTS]);

/**
 * @brief Build a frame of the three stages into the glass's frame block:
 *        into the back framebuffer, with its flip. The whole of it when a
 *        repaint or a frame not shown asked, or when a stage offered is not
 *        the one the last frame built was offered.
 *
 * The builder refuses the whole frame when one part passes its budget. When
 * the widgets' part is the one and a system stage is given, the frame is
 * built again without the widgets, so the system's notice or page still
 * reaches the glass; @c shed says so, also while nothing changed since.
 *
 * @param g       The glass, with its frame block.
 * @param app     The app's stage.
 * @param widgets The widgets' stage; NULL for none.
 * @param system  The system's stage; NULL for none.
 * @param why     Receives kode_stage_frame()'s reason; KODE_STAGE_WHY_MEMORY with no frame block.
 * @return kode_stage_frame()'s status; KODE_NO_RESOURCES with no frame block.
 */
kode_status_t kode_glass_build(kode_glass_t *g, kode_stage_t *app, kode_stage_t *widgets, kode_stage_t *system,
                               kode_stage_why_t *why);

/**
 * @brief Take a frame's answer from AO_Display, or a frame block PSRAM did not give.
 *
 * KODE_OK ends a back-off. KODE_IO_ERROR latches @c lost and abandons the
 * frame block, never freed, with the engine's pictures the passes write
 * (kode_stage_abandon()). Any other status backs off for
 * KODE_GLASS_RETRY_MS and has the next frame drawn whole. A flip owed sets
 * @c posted, on every answer but KODE_IO_ERROR.
 *
 * @param g      The glass.
 * @param app    The app's stage the frame drew: its engine's pictures are
 *               the ones abandoned; NULL abandons none.
 * @param rc     The answer.
 * @param owed   The frame's @c owed: a flip whose completion is to be waited for.
 * @param now_us Now, khal_time_us() cut to 32 bits.
 */
void kode_glass_after(kode_glass_t *g, const kode_stage_t *app, kode_status_t rc, bool owed, uint32_t now_us);

/**
 * @brief A frame's build was refused (its passes, a side or memory): the
 *        frames back off for KODE_GLASS_RETRY_MS, as after a refused display,
 *        and the next is drawn whole; a change to the screen lifts it
 *        (kode_glass_changed()).
 * @param g      The glass.
 * @param now_us Now, khal_time_us() cut to 32 bits.
 */
void kode_glass_refused(kode_glass_t *g, uint32_t now_us);

/**
 * @brief The screen changed: a build refusal's back-off is lifted, so the
 *        change is tried at the next refresh. A refused display's stays.
 * @param g The glass.
 */
void kode_glass_changed(kode_glass_t *g);

/**
 * @brief Count a frame's passes and the pixels they write, by kind.
 *
 * A pass's pixels are those kdrv_compose_cut() says it writes; a pass that
 * writes none, a blend at opacity 0 included, counts with no pixel.
 *
 * @param f The frame, its passes checked by its build.
 * @param t Receives the count, zeroed first.
 */
void kode_glass_tally(const kdrv_compose_frame_t *f, kode_glass_tally_t *t);

/**
 * @brief Add a frame run to the cost window, its first frame starting it.
 * @param c   The window.
 * @param s   What the frame cost.
 * @param now When it ended, us.
 * @return true once the window is KODE_GLASS_COST_LOG_MS long: the caller
 *         says it, then zeroes it.
 */
bool kode_glass_cost_add(kode_glass_cost_t *c, const kode_glass_sample_t *s, uint32_t now);

/** @brief What a step changed, as kode_glass_lifts() weighs it. */
typedef enum {
    KODE_GLASS_CHANGE_SCREEN = 0, /**< A kept screen's widgets, nodes or background. */
    KODE_GLASS_CHANGE_GLASS     /**< What the glass shows whatever the screen: a screen shown, a scroll, a press's
                                 *   look, the power notice, the compass page. */
} kode_glass_change_t;

/**
 * @brief Whether a change lifts a build refusal's back-off: one to what is
 *        drawn does, one to a screen not on the glass does not.
 * @param what  What changed.
 * @param slot  The screen's slot, for KODE_GLASS_CHANGE_SCREEN.
 * @param shown The slot on the glass.
 * @return true when the change is drawn at the next frame.
 */
bool kode_glass_lifts(kode_glass_change_t what, uint32_t slot, uint32_t shown);

/**
 * @brief Whether the critical battery notice is asked of the system stage:
 *        owed and the panel up. A notice owed while the panel is down is
 *        asked when it comes up.
 * @param g    The glass.
 * @param owed The cell said critical and no tap closed the notice since.
 * @return true when the notice is asked.
 */
bool kode_glass_notice(const kode_glass_t *g, bool owed);

/* ---- kode_glass.c: the calls, on the target ---- */

/**
 * @brief Whether a frame's build will wait for a flip: one posted, and the
 *        panel not yet on it (kdrv_display_flip_pending()).
 * @param g The glass.
 * @return true while that flip waits for its refresh.
 */
bool kode_glass_flip_on_way(const kode_glass_t *g);

/**
 * @brief Subscribe the screen's AO to the panel (DISPLAY_STATE_SIG,
 *        DISPLAY_REPAINT_SIG, DISPLAY_PARK_SIG), to POWER_CRITICAL_SIG and to
 *        the touch feed, then ask for the panel's state.
 *
 * Call it only once kode_init() has returned: before, AO_Display has no
 * queue and the ask asserts.
 *
 * @param ao The screen's Active Object.
 */
void kode_glass_start(QActive const *ao);

/**
 * @brief Take DISPLAY_STATE_SIG: read the panel's two framebuffers
 *        (kdrv_display_back_buffer(), kdrv_display_front_buffer()). Without a
 *        panel or both buffers the glass draws nothing, and says why once.
 * @param g The glass.
 * @param d The panel's state.
 * @return true when the glass is open with both framebuffers.
 */
bool kode_glass_open(kode_glass_t *g, DisplayStateEvt const *d);

/**
 * @brief When the panel ended the last refresh (kdrv_display_refresh_us()):
 *        the frames' grid stands on it.
 * @param at_us Out: khal_time_us() at that moment, cut to 32 bits; left alone
 *              when the panel has ended none since the boot.
 * @return true once the panel has ended a refresh.
 */
bool kode_glass_refresh(uint32_t *at_us);

/**
 * @brief Build one frame, while the step waits: the flip posted before it
 *        waited for (KODE_GLASS_SETTLE_MS), then the frame built
 *        (kode_glass_build()). A frame built waits for kode_glass_frame_run()
 *        in the same step.
 *
 * The frame block is taken from PSRAM at the first frame. Call it only when
 * kode_glass_can_draw() holds and kode_glass_waits() does not.
 *
 * @param g       The glass.
 * @param due_us  When the frame was due, khal_time_us() cut to 32 bits: the
 *                cost line's longest lateness counts from it.
 * @param app     The app's stage; its engine is the three stages'.
 * @param widgets The widgets' stage; NULL while the compass page shows.
 * @param system  The system's stage; NULL for none.
 * @param why     Receives the stage's reason: KODE_STAGE_WHY_NONE for a frame
 *                built, and when none was asked for; KODE_STAGE_WHY_SAME when
 *                nothing changed; KODE_STAGE_WHY_MEMORY with no frame block.
 * @return KODE_OK with a frame built, or with KODE_STAGE_WHY_SAME;
 *         KODE_DENIED with KODE_STAGE_WHY_NONE when the glass may not draw
 *         now or a back-off holds: no frame was asked for; the stage's
 *         refusal, which backs off until a change or KODE_GLASS_RETRY_MS
 *         (kode_glass_refused());
 *         KODE_NO_RESOURCES with no frame block.
 */
kode_status_t kode_glass_frame_build(kode_glass_t *g, uint32_t due_us, kode_stage_t *app, kode_stage_t *widgets,
                                     kode_stage_t *system, kode_stage_why_t *why);

/**
 * @brief Have AO_Display run the frame built and flip it, while the step
 *        waits (display_compose_run(), KODE_GLASS_TAKE_MS to take it), then
 *        take its answer (kode_glass_after()). Once a second
 *        (KODE_GLASS_COST_LOG_MS) the frames' cost is said under
 *        `kode.glass`, at NOTICE with CONFIG_KODE_SCREEN_COST_LOG, else at
 *        DEBUG: per frame, the build's wait for the flip, the build, the run,
 *        the steps' time outside the frames (@c asks_us), the passes and the
 *        pixels by kind (kode_glass_tally()); the longest frame and lateness;
 *        and per frame asked for, the app's step and the ask's wait (@c app_us,
 *        @c queue_us). The sums the screen adds are taken here.
 *
 * @param g   The glass.
 * @param app The app's stage the frame was built of.
 * @return AO_Display's answer: KODE_OK once the flip is posted;
 *         KODE_DENIED when no frame is built.
 */
kode_status_t kode_glass_frame_run(kode_glass_t *g, const kode_stage_t *app);

#ifdef __cplusplus
}
#endif

#endif /* KODE_GLASS_H_ */

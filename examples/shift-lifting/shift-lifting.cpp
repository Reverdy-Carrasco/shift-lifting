// shift-lifting — snapshot stable 18 déc 2026 (v19).
//
// SHIFT+LIFT préserve la structure des clips de la section LOOP (positions
// relatives + gaps + silences début/fin). DROP la restitue à l'identique où
// que soit le playhead, autant de fois que l'utilisateur veut.
//
// Pack level 2, 0 modif firmware. Détection via diff bitmap m_has_clip à
// chaque frame + input function pour capter SHIFT+LIFT et DROP.
//
// Mécaniques :
//   - lift_count (bumpé par input SHIFT+LIFT) marque la prochaine session
//     "gone" comme SHIFT+LIFT → stash armé
//   - loop_in firmware capturé à LIFT depuis *(0x84c62220) [v19]
//     (v18i lisait *(0x84bdd8bc) = start du dernier do_lift, écrasé à chaque
//     tape op ; v19 utilise la vraie variable loop_in trouvée via reco du
//     log "[invalid tape rec pos]" confirmée hw 18 déc 22h27)
//   - silence_prefix = sec_start_bbox - loop_in (exact, pas d'heuristique)
//   - drop_count (bumpé par input plain DROP) force flush_lift pending +
//     re-arme stash_ch_pending
//   - drop_hot = 1800 frames (30s), reset à chaque EDIT → fenêtre glisse
//     avec les do_drop firmware espacés jusqu'à 13s par piste
//   - Length guard c.stop-c.start >= sec_len filtre plain DROP single clip
//   - Pour piste avec N clips : premier EDIT in-place, (N-1) CREATE via
//     clone_clip (préserve metadata/fades)
//
// Limites connues v18i :
//   - DROP sur enregistrement efface l'audio tape sur toute la longueur de
//     section (comportement firmware natif). À résoudre hors session :
//     hooker do_drop firmware pour ne droper que les zones avec clip,
//     laisser les silences intacts.
//   - Ne distingue pas DROP sur une position avec et sans enregistrement

#include "build_m1_card.h"

static const char LOG_FILE[] = "op1f/shift-lifting.cpp";

enum { MAX_CLIPS = 512 };
enum { SESSION_MAX = 128 };
enum { LIFT_GAP_FRAMES = 300 };
enum { DROP_GAP_FRAMES = 60 };
enum { LOG_EVENTS_MAX = 500 };
enum { LIFT_LOG_MAX = 6 };

typedef struct { unsigned int ch, start, stop, slot; } ClipSnap;

// Signaux depuis l'input function (shift-lifting-input.cpp)
extern "C" volatile unsigned int shift_lifting_lift_hot;
extern "C" volatile unsigned int shift_lifting_lift_count;
extern "C" volatile unsigned int shift_lifting_drop_hot;
extern "C" volatile unsigned int shift_lifting_drop_count;

static struct {
    unsigned short bitmap_prev[32];
    ClipSnap cache[MAX_CLIPS];
    unsigned int frames;
    unsigned int events;
    int initialised;

    ClipSnap lift_buf[SESSION_MAX];
    int lift_n;
    int lift_is_shift;
    unsigned int lift_first_frame;
    unsigned int lift_last_frame;

    ClipSnap drop_buf[SESSION_MAX];
    int drop_n;
    unsigned int drop_first_frame;
    unsigned int drop_last_frame;

    ClipSnap stash[SESSION_MAX];
    int stash_n;
    unsigned int stash_sec_start;
    unsigned int stash_sec_len;
    unsigned int stash_ch_mask;
    unsigned int stash_ch_pending;
    unsigned int stash_loop_in;  // v18i : loop_in firmware capturé à LIFT

    unsigned int lift_count_seen;
    unsigned int drop_count_seen;
    int pending_shift_lift;
} dbg;

static inline void read_clip(void* obj, int i, ClipSnap* out) {
    const char* base = (const char*)obj + (unsigned)i * 28u;
    out->ch    = *(const volatile unsigned int*)(base + 0x00);
    out->start = *(const volatile unsigned int*)(base + 0x14);
    out->stop  = *(const volatile unsigned int*)(base + 0x18);
    out->slot  = (unsigned int)i;
}

static inline void write_clip_bounds(void* obj, unsigned int slot,
                                      unsigned int new_start,
                                      unsigned int new_stop) {
    char* base = (char*)obj + slot * 28u;
    *(volatile unsigned int*)(base + 0x14) = new_start;
    *(volatile unsigned int*)(base + 0x18) = new_stop;
}

static inline void clone_clip(void* obj, unsigned int src_slot,
                               unsigned int dst_slot,
                               unsigned int new_start,
                               unsigned int new_stop) {
    const volatile unsigned int* src =
        (const volatile unsigned int*)((char*)obj + src_slot * 28u);
    volatile unsigned int* dst =
        (volatile unsigned int*)((char*)obj + dst_slot * 28u);
    for (int i = 0; i < 7; ++i) dst[i] = src[i];
    dst[5] = new_start;
    dst[6] = new_stop;
}

static inline void set_clip_bit(void* obj, unsigned int slot) {
    volatile unsigned short* bm = (volatile unsigned short*)((char*)obj + 0x3800);
    unsigned int w = slot >> 4;
    unsigned short mask = (unsigned short)(1u << (slot & 15u));
    bm[w] = (unsigned short)(bm[w] | mask);
    dbg.bitmap_prev[w] = (unsigned short)(dbg.bitmap_prev[w] | mask);
}

static int find_free_slot(void* obj) {
    const volatile unsigned short* bm =
        (const volatile unsigned short*)((char*)obj + 0x3800);
    for (int w = 0; w < 32; ++w) {
        unsigned short word = bm[w];
        if (word == 0xffff) continue;
        for (int b = 0; b < 16; ++b) {
            if (!(word & (1u << b))) return w * 16 + b;
        }
    }
    return -1;
}

static int logline() {
    if (dbg.events >= (unsigned)LOG_EVENTS_MAX) return 0;
    ++dbg.events;
    return 1;
}

static void flush_lift() {
    if (dbg.lift_n == 0) return;

    unsigned int sec_start = dbg.lift_buf[0].start;
    unsigned int sec_end   = dbg.lift_buf[0].stop;
    for (int k = 1; k < dbg.lift_n; ++k) {
        if (dbg.lift_buf[k].start < sec_start) sec_start = dbg.lift_buf[k].start;
        if (dbg.lift_buf[k].stop  > sec_end)   sec_end   = dbg.lift_buf[k].stop;
    }

    if (logline()) {
        op1f_log(3, LOG_FILE, 1,
                 "LIFT-SESSION f%u..%u e%u : %d clips, section [%u..%u] %s",
                 dbg.lift_first_frame, dbg.lift_last_frame, dbg.events,
                 dbg.lift_n, sec_start, sec_end,
                 dbg.lift_is_shift ? "SHIFT" : "plain");
    }
    for (int k = 0; k < dbg.lift_n && k < LIFT_LOG_MAX; ++k) {
        if (!logline()) break;
        op1f_log(3, LOG_FILE, 1,
                 "  slot %u ch=%u [%u..%u] rel [%u..%u]",
                 dbg.lift_buf[k].slot, dbg.lift_buf[k].ch,
                 dbg.lift_buf[k].start, dbg.lift_buf[k].stop,
                 dbg.lift_buf[k].start - sec_start,
                 dbg.lift_buf[k].stop  - sec_start);
    }
    if (dbg.lift_n > LIFT_LOG_MAX && logline()) {
        op1f_log(3, LOG_FILE, 1, "  (+%d more lift clips)", dbg.lift_n - LIFT_LOG_MAX);
    }

    // (v18h SCAN retiré ; v19 : vraie loop_in @ 0x84c62220 au lieu de
    // 0x84bdd8bc qui était le start du dernier do_lift)

    if (dbg.lift_is_shift) {
        if (dbg.lift_n >= 2) {
            int n = dbg.lift_n;
            if (n > SESSION_MAX) n = SESSION_MAX;
            for (int k = 0; k < n; ++k) dbg.stash[k] = dbg.lift_buf[k];
            dbg.stash_n = n;
            dbg.stash_sec_start = sec_start;
            dbg.stash_sec_len   = sec_end - sec_start;

            unsigned int mask = 0;
            for (int k = 0; k < n; ++k) {
                mask |= 1u << (dbg.lift_buf[k].ch & 31);
            }
            dbg.stash_ch_mask = mask;
            dbg.stash_ch_pending = mask;

            // v18i : capture loop_in firmware au moment du LIFT (sinon il
            // bouge quand user déplace la loop ensuite).
            dbg.stash_loop_in = *(const volatile unsigned int*)0x84c62220;

            if (logline()) {
                op1f_log(3, LOG_FILE, 1,
                         "v19 LOOP_IN=%u (silence_prefix=%u)",
                         dbg.stash_loop_in,
                         (dbg.stash_loop_in <= sec_start) ? (sec_start - dbg.stash_loop_in) : 0);
            }
            if (logline()) {
                op1f_log(3, LOG_FILE, 1,
                         "  -> STASH armed n=%d sec_start=%u sec_len=%u ch_mask=0x%x",
                         dbg.stash_n, dbg.stash_sec_start,
                         dbg.stash_sec_len, dbg.stash_ch_mask);
            }
        } else {
            // SHIFT+LIFT d'un clip unique : clipboard section devient
            // degenere (1 clip), on invalide notre stash multi-clips.
            if (dbg.stash_n > 0 && logline()) {
                op1f_log(3, LOG_FILE, 1, "  -> SHIFT+LIFT 1 clip : STASH invalidated");
            }
            dbg.stash_n = 0;
            dbg.stash_ch_pending = 0;
        }
    }
    // plain LIFT : on ne touche PAS au stash (le clipboard section
    // firmware est intact, notre stash reste valide pour SHIFT+DROP futur).

    dbg.lift_n = 0;
    dbg.lift_is_shift = 0;
}

static void flush_drop() {
    if (dbg.drop_n == 0) return;

    unsigned int drop_start = dbg.drop_buf[0].start;
    unsigned int common_len = dbg.drop_buf[0].stop - dbg.drop_buf[0].start;
    int same_start = 1, same_len = 1;
    for (int k = 1; k < dbg.drop_n; ++k) {
        if (dbg.drop_buf[k].start != drop_start) same_start = 0;
        if ((dbg.drop_buf[k].stop - dbg.drop_buf[k].start) != common_len) same_len = 0;
    }

    if (logline()) {
        op1f_log(3, LOG_FILE, 1,
                 "DROP-SESSION f%u..%u e%u : %d clips, drop_start=%u same_s=%d same_l=%d len=%u",
                 dbg.drop_first_frame, dbg.drop_last_frame, dbg.events,
                 dbg.drop_n, drop_start, same_start, same_len, common_len);
    }
    dbg.drop_n = 0;
}

extern "C" void shift_lifting_frame(const Op1fFrame* now) OP1F_NAMED("shift_lifting_frame");
extern "C" void shift_lifting_frame(const Op1fFrame* now) {
    if (!now || now->bytes < (unsigned)sizeof(Op1fFrame)) return;
    ++dbg.frames;

    if (shift_lifting_lift_hot > 0) --shift_lifting_lift_hot;
    if (shift_lifting_drop_hot > 0) --shift_lifting_drop_hot;

    // Fresh SHIFT+LIFT press : flush la session precedente, marquer la
    // prochaine capture comme SHIFT+LIFT.
    if (shift_lifting_lift_count != dbg.lift_count_seen) {
        if (dbg.lift_n > 0) flush_lift();
        dbg.lift_count_seen = shift_lifting_lift_count;
        dbg.pending_shift_lift = 1;
    }

    // Fresh DROP press : re-arme stash_ch_pending + force flush_lift pour
    // armer le stash AVANT que les do_drop firmware n'arrivent (fix race).
    if (shift_lifting_drop_count != dbg.drop_count_seen) {
        dbg.drop_count_seen = shift_lifting_drop_count;
        if (dbg.lift_n > 0) flush_lift();  // force stash armé maintenant
        if (dbg.stash_n >= 2) {
            dbg.stash_ch_pending = dbg.stash_ch_mask;
        }
    }

    if (dbg.lift_n > 0 && dbg.frames - dbg.lift_last_frame > (unsigned)LIFT_GAP_FRAMES) flush_lift();
    if (dbg.drop_n > 0 && dbg.frames - dbg.drop_last_frame > (unsigned)DROP_GAP_FRAMES) flush_drop();

    void** p = (void**)0x8401ebe4;
    void* clips = *p;
    if (!clips) return;
    const unsigned short* bm = (const unsigned short*)((const char*)clips + 0x3800);

    if (!dbg.initialised) {
        for (int w = 0; w < 32; ++w) {
            unsigned short word = bm[w];
            dbg.bitmap_prev[w] = word;
            for (int b = 0; b < 16; ++b) {
                if (word & (1u << b)) read_clip(clips, w*16 + b, &dbg.cache[w*16 + b]);
            }
        }
        dbg.initialised = 1;
        return;
    }

    // Refresh cache pour tous les slots occupes (capture resize in-place)
    for (int w = 0; w < 32; ++w) {
        unsigned short word = bm[w];
        for (int b = 0; b < 16 && word; ++b) {
            if (word & (1u << b)) {
                read_clip(clips, w*16 + b, &dbg.cache[w*16 + b]);
                word &= (unsigned short)~(1u << b);
            }
        }
    }

    for (int w = 0; w < 32; ++w) {
        unsigned short cur  = bm[w];
        unsigned short prev = dbg.bitmap_prev[w];
        unsigned short gone = prev & ~cur;
        unsigned short newb = ~prev & cur;

        for (int b = 0; b < 16 && (gone || newb); ++b) {
            unsigned short mask = (unsigned short)(1u << b);
            int i = w*16 + b;
            if (gone & mask) {
                if (dbg.lift_n == 0) {
                    dbg.lift_is_shift = dbg.pending_shift_lift;
                    dbg.pending_shift_lift = 0;
                    dbg.lift_first_frame = dbg.frames;
                }
                if (dbg.lift_n < SESSION_MAX) {
                    dbg.lift_buf[dbg.lift_n++] = dbg.cache[i];
                    dbg.lift_last_frame = dbg.frames;
                } else {
                    // Overflow : on l'ignore pour buf mais on garde last_frame
                    // a jour pour ne pas flush premature.
                    dbg.lift_last_frame = dbg.frames;
                }
                gone &= (unsigned short)~mask;
            }
            if (newb & mask) {
                ClipSnap c;
                read_clip(clips, i, &c);

                // v18g : réinstaure check length pour filtrer plain DROPs
                // (clipboard classique) qui tombent plus courts que sec_len.
                if (shift_lifting_drop_hot > 0
                    && dbg.stash_n >= 2
                    && (dbg.stash_ch_pending & (1u << (c.ch & 31)))
                    && (c.stop - c.start) >= dbg.stash_sec_len) {

                    // v18i : silence_prefix EXACT depuis loop_in capturé à LIFT.
                    // sec_start = premier clip, loop_in = début vrai de la section.
                    // silence_prefix = sec_start - loop_in (frames de blanc avant
                    // le premier clip dans la section originale).
                    unsigned int silence_prefix =
                        (dbg.stash_loop_in <= dbg.stash_sec_start)
                        ? (dbg.stash_sec_start - dbg.stash_loop_in) : 0;
                    unsigned int drop_start = c.start + silence_prefix;

                    int first_j = -1;
                    int count_ch = 0;
                    for (int j = 0; j < dbg.stash_n; ++j) {
                        if (dbg.stash[j].ch == c.ch) {
                            if (first_j < 0) first_j = j;
                            ++count_ch;
                        }
                    }

                    if (first_j >= 0) {
                        unsigned int rs = dbg.stash[first_j].start - dbg.stash_sec_start;
                        unsigned int re = dbg.stash[first_j].stop  - dbg.stash_sec_start;
                        unsigned int new_start = drop_start + rs;
                        unsigned int new_stop  = drop_start + re;
                        write_clip_bounds(clips, (unsigned)i, new_start, new_stop);
                        c.start = new_start;
                        c.stop  = new_stop;
                        // Reset drop_hot : prolonge la fenetre pour couvrir
                        // les do_drop tardifs de cette meme sequence.
                        shift_lifting_drop_hot = 1800;
                        if (logline()) {
                            op1f_log(3, LOG_FILE, 1,
                                     "v18 EDIT slot %d ch=%u [%u..%u] (rel %u..%u) 1/%d",
                                     i, c.ch, new_start, new_stop, rs, re, count_ch);
                        }

                        int created = 1;
                        for (int j = first_j + 1; j < dbg.stash_n; ++j) {
                            if (dbg.stash[j].ch != c.ch) continue;
                            int free_slot = find_free_slot(clips);
                            if (free_slot < 0) {
                                if (logline()) {
                                    op1f_log(3, LOG_FILE, 1,
                                             "v18 WARN ch=%u : no free slot for stash[%d]",
                                             c.ch, j);
                                }
                                break;
                            }
                            unsigned int rs2 = dbg.stash[j].start - dbg.stash_sec_start;
                            unsigned int re2 = dbg.stash[j].stop  - dbg.stash_sec_start;
                            unsigned int ns2 = drop_start + rs2;
                            unsigned int ne2 = drop_start + re2;
                            clone_clip(clips, (unsigned)i, (unsigned)free_slot, ns2, ne2);
                            set_clip_bit(clips, (unsigned)free_slot);
                            dbg.cache[free_slot].ch    = c.ch;
                            dbg.cache[free_slot].start = ns2;
                            dbg.cache[free_slot].stop  = ne2;
                            dbg.cache[free_slot].slot  = (unsigned int)free_slot;
                            ++created;
                            if (logline()) {
                                op1f_log(3, LOG_FILE, 1,
                                         "v18 CREATE slot %d ch=%u [%u..%u] (rel %u..%u) %d/%d",
                                         free_slot, c.ch, ns2, ne2, rs2, re2, created, count_ch);
                            }
                        }

                        dbg.stash_ch_pending &= ~(1u << (c.ch & 31));
                        // v18 : plus de re-arm CYCLE done. Chaque SHIFT+DROP
                        // re-arme stash_ch_pending explicitement.
                    }
                }

                if (dbg.drop_n < SESSION_MAX) {
                    dbg.drop_buf[dbg.drop_n++] = c;
                    if (dbg.drop_n == 1) dbg.drop_first_frame = dbg.frames;
                    dbg.drop_last_frame = dbg.frames;
                }
                dbg.cache[i] = c;
                newb &= (unsigned short)~mask;
            }
        }
    }

    for (int w = 0; w < 32; ++w) dbg.bitmap_prev[w] = bm[w];
}

// shift-lifting — pack open-field (OP-1 Field, OS 1.7.3), niveau 2.
//
// SHIFT+LIFT garde la structure des clips de la section LOOP (positions
// relatives, gaps, silences de début et de fin). DROP la restitue à
// l'identique où que soit la tête, autant de fois que voulu. La structure
// est écrite dans tape.json : elle survit au changement de cassette et au
// redémarrage, et reste en place si le pack est retiré.
//
// Aucune modification du firmware. Fonctionnement :
//   1. Détection : à chaque frame, diff de la bitmap m_has_clip de l'objet
//      Clips (*0x8401ebe4, = enregistrement d'undo live de la cassette).
//      Bits disparus = clips liftés, bits apparus = clips droppés.
//   2. Touches (shift-lifting-input.cpp) : SHIFT+LIFT marque la prochaine
//      session de lift comme structurée (stash armé) ; DROP force le flush
//      du lift en cours et réarme le stash (multi-paste).
//   3. loop_in firmware (*0x84c62220) capturé au lift : silence_prefix =
//      début du 1er clip - loop_in, exact.
//   4. Au drop, chaque clip pleine-section posé par le firmware est réécrit
//      en RAM (EDIT) aux bornes d'origine ; les clips suivants d'une même
//      piste sont clonés dans des slots libres (CREATE, fades conservés).
//      drop_hot (30 s, glissant) couvre les do_drop espacés jusqu'à 13 s.
//   5. Persistance : le firmware écrit tape.json depuis un document JSON en
//      mémoire qu'il met à jour avec les arguments du do_drop, pas depuis la
//      RAM des clips. 2 s après le dernier EDIT/CREATE, le pack reporte les
//      bornes RAM dans la liste "clips" de ce document (lib JSON firmware,
//      comme le base d'open-field), puis demande la sauvegarde cassette.
//
// Limites connues :
//   - DROP sur un enregistrement existant efface la piste sur toute la
//     longueur de la section (comportement firmware natif de do_drop).
//   - Les clips droppés avant la persistance (version 26 du pack) restent
//     en blocs pleins.
//   - Report d'un CREATE dans tape.json (plusieurs clips sur une piste) pas
//     encore vérifié sur device.

#include "build_m1_card.h"

static const char LOG_FILE[] = "op1f/shift-lifting.cpp";

enum { MAX_CLIPS = 512 };
enum { SESSION_MAX = 128 };
enum { LIFT_GAP_FRAMES = 300 };
enum { DROP_GAP_FRAMES = 60 };
enum { LOG_EVENTS_MAX = 500 };
enum { LIFT_LOG_MAX = 6 };

typedef struct { unsigned int ch, start, stop, slot; } ClipSnap;

// Sauvegarde de la cassette par le firmware (cf. module/build_r6b_keeps.cpp)
typedef void* (*SaverFn)();
typedef void (*NotifyFn)(void* saver);
#define STOCK_TAPE_SAVER ((SaverFn)0x8c0c1dd0u)   // le saver de la cassette
#define STOCK_NOTIFY     ((NotifyFn)0x8fca1ed2u)  // saver marqué, worker réveillé
#define TAPE_INDEX  (*(const volatile int*)0x848cfcecu)          // cassette chargée (-1 : aucune)
#define DISK_MODE   (*(const volatile unsigned int*)0x84d25bccu) // 0 tant que disk mode fermé
enum { SAVE_DELAY_FRAMES = 120 };  // ~2 s après le dernier edit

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
    unsigned int stash_loop_in;  // loop_in firmware capturé au LIFT

    unsigned int lift_count_seen;
    unsigned int drop_count_seen;
    int pending_shift_lift;

    unsigned int save_due;   // : frame du save demandé (0 = aucun)
    int save_tape;           // : cassette des edits
    unsigned int saves;      // : saves demandés depuis le boot
} dbg;

// (Re)programme une sauvegarde cassette SAVE_DELAY_FRAMES après maintenant.
static inline void schedule_save() {
    dbg.save_due = dbg.frames + (unsigned)SAVE_DELAY_FRAMES;
    if (dbg.save_due == 0) dbg.save_due = 1;
    dbg.save_tape = TAPE_INDEX;
}

// Le document JSON de la cassette (ce que le firmware écrit dans tape.json)
// garde les bornes du do_drop : le saver ne le reconstruit pas depuis la RAM
// (constaté le 20 déc 2026 : bornes pleines avant ET après une sauvegarde
// réelle, alors que la RAM avait les bornes éditées). On corrige donc ce
// document nous-mêmes,
// avec la lib JSON du firmware, comme le base d'open-field (build_r6b_keeps) :
// copie de "clips", start/stop corrigés (EDIT) ou élément cloné (CREATE),
// remise sous le verrou du document (STOCK_TAPE_SET), puis save.
// Aucune section propre au pack : seuls les champs standard sont modifiés.
struct Json { unsigned int words[4]; };   // valeur JSON firmware (12 o ; 16 ici)
typedef void* (*TapeRootFn)();
typedef int (*TapeSetFn)(int db, const char* key, const void* value);
typedef const void* (*JsonMemberFn)(const void* value, const char* key);
typedef void* (*JsonPlaceFn)(void* value, const char* key);
typedef unsigned (*JsonAssignFn)(void* to, const void* from);
typedef void (*JsonMakeFn)(void* value, int kind);
typedef void (*JsonNumberFn)(void* value, int number);
typedef void* (*JsonAppendFn)(void* list, const void* value);
typedef void (*JsonDestroyFn)(void* value);
typedef unsigned (*JsonSizeFn)(const void* value);
typedef const void* (*JsonElementFn)(const void* value, unsigned index);
#define STOCK_TAPE_ROOT    ((TapeRootFn)0x8d4f2b80u)
#define STOCK_TAPE_SET     ((TapeSetFn)0x8d4f24dcu)
#define STOCK_JSON_MEMBER  ((JsonMemberFn)0x8c084f74u)
#define STOCK_JSON_PLACE   ((JsonPlaceFn)0x8c085e84u)
#define STOCK_JSON_ASSIGN  ((JsonAssignFn)0x8c0845b8u)
#define STOCK_JSON_MAKE    ((JsonMakeFn)0x8c085ba8u)
#define STOCK_JSON_NUMBER  ((JsonNumberFn)0x8c083b1cu)
#define STOCK_JSON_APPEND  ((JsonAppendFn)0x8c085d54u)
#define STOCK_JSON_DESTROY ((JsonDestroyFn)0x8c0844e0u)
#define STOCK_JSON_SIZE    ((JsonSizeFn)0x8c084c22u)
#define STOCK_JSON_ELEMENT ((JsonElementFn)0x8c084ee0u)
enum { TAPE_DB = 2, KIND_LIST = 6, KIND_OBJECT = 7 };
static int logline();

static unsigned kind_of(const void* v) { return v ? ((const volatile unsigned char*)v)[4] : 0xffu; }
static int json_int(const void* v) {   // entier : kind 1 ou 2, valeur à +0
    unsigned k = kind_of(v);
    if (k != 1 && k != 2) return -1;
    return *(const volatile int*)v;
}
static void json_set_int(void* obj, const char* key, int n) {
    Json num;
    STOCK_JSON_NUMBER(&num, n);
    void* place = STOCK_JSON_PLACE(obj, key);
    if (place) STOCK_JSON_ASSIGN(place, &num);
    STOCK_JSON_DESTROY(&num);
}
static void* find_by_id(void* list, int id) {
    unsigned n = STOCK_JSON_SIZE(list);
    for (unsigned k = 0; k < n; ++k) {
        const void* e = STOCK_JSON_ELEMENT(list, k);
        if (kind_of(e) == (unsigned)KIND_OBJECT && json_int(STOCK_JSON_MEMBER(e, "id")) == id)
            return (void*)e;
    }
    return 0;
}

// Edits en attente de report dans le document : slot édité/créé, et slot
// source (le clip droppé dont un CREATE est cloné ; = slot pour un EDIT).
typedef struct { unsigned short slot, src; } DocFix;
static DocFix doc_fix[SESSION_MAX];
static unsigned doc_fix_n;
static void doc_fix_add(unsigned slot, unsigned src) {
    for (unsigned k = 0; k < doc_fix_n; ++k)
        if (doc_fix[k].slot == slot) { doc_fix[k].src = (unsigned short)src; return; }
    if (doc_fix_n < (unsigned)SESSION_MAX) {
        doc_fix[doc_fix_n].slot = (unsigned short)slot;
        doc_fix[doc_fix_n].src = (unsigned short)src;
        ++doc_fix_n;
    }
}

// Reporte les bornes RAM (source de vérité, relue maintenant : un undo entre
// l'edit et le report est respecté) dans "clips" du document.
static void apply_doc_fix(void* clips) {
    const volatile unsigned short* bm =
        (const volatile unsigned short*)((const char*)clips + 0x3800);
    Json list;
    STOCK_JSON_MAKE(&list, 0);
    STOCK_JSON_ASSIGN(&list, STOCK_JSON_MEMBER(STOCK_TAPE_ROOT(), "clips"));
    if (kind_of(&list) != (unsigned)KIND_LIST) {
        op1f_log(3, LOG_FILE, 1, "DOC : no clips list (kind %u), nothing done", kind_of(&list));
        STOCK_JSON_DESTROY(&list);
        doc_fix_n = 0;
        return;
    }
    unsigned fixed = 0, made = 0, skipped = 0;
    for (unsigned k = 0; k < doc_fix_n; ++k) {
        unsigned slot = doc_fix[k].slot;
        if (!(bm[slot >> 4] & (1u << (slot & 15u)))) { ++skipped; continue; }  // plus en RAM
        const char* r = (const char*)clips + slot * 28u;
        int ch = (int)*(const volatile unsigned*)(r + 0x00);
        int st = (int)*(const volatile unsigned*)(r + 0x14);
        int sp = (int)*(const volatile unsigned*)(r + 0x18);
        void* e = find_by_id(&list, (int)slot);
        if (e) {
            json_set_int(e, "start", st);
            json_set_int(e, "stop", sp);
            ++fixed;
            continue;
        }
        const void* src = find_by_id(&list, (int)doc_fix[k].src);
        if (!src) { ++skipped; continue; }
        Json one;
        STOCK_JSON_MAKE(&one, 0);
        STOCK_JSON_ASSIGN(&one, src);        // garde padding/fades du clip source
        json_set_int(&one, "id", (int)slot);
        json_set_int(&one, "ch", ch);
        json_set_int(&one, "start", st);
        json_set_int(&one, "stop", sp);
        STOCK_JSON_APPEND(&list, &one);
        STOCK_JSON_DESTROY(&one);
        ++made;
    }
    STOCK_TAPE_SET(TAPE_DB, "clips", &list);
    unsigned n = STOCK_JSON_SIZE(&list);
    STOCK_JSON_DESTROY(&list);
    op1f_log(3, LOG_FILE, 1, "DOC : %u fixed, %u added, %u skipped (doc %u clips)",
             fixed, made, skipped, n);
    doc_fix_n = 0;
}

static void run_save_if_due() {
    if (!dbg.save_due || (int)(dbg.frames - dbg.save_due) < 0) return;
    if (TAPE_INDEX != dbg.save_tape) {
        op1f_log(3, LOG_FILE, 1, "SAVE dropped : tape %d -> %d", dbg.save_tape, TAPE_INDEX);
        dbg.save_due = 0;
        doc_fix_n = 0;
        return;
    }
    if (DISK_MODE) {  // disk mode ouvert : on repousse d'1 s
        dbg.save_due = dbg.frames + 60;
        return;
    }
    apply_doc_fix(*(void**)0x8401ebe4);
    STOCK_NOTIFY(STOCK_TAPE_SAVER());
    ++dbg.saves;
    op1f_log(3, LOG_FILE, 1, "SAVE asked : tape %d (#%u)", dbg.save_tape, dbg.saves);
    dbg.save_due = 0;
}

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

            // Capture loop_in firmware au moment du LIFT (sinon il
            // bouge quand user déplace la loop ensuite).
            dbg.stash_loop_in = *(const volatile unsigned int*)0x84c62220;

            if (logline()) {
                op1f_log(3, LOG_FILE, 1,
                         "LOOP_IN=%u (silence_prefix=%u)",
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

    run_save_if_due();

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

                // Garde de longueur : filtre les DROP simples
                // (clipboard classique) qui tombent plus courts que sec_len.
                if (shift_lifting_drop_hot > 0
                    && dbg.stash_n >= 2
                    && (dbg.stash_ch_pending & (1u << (c.ch & 31)))
                    && (c.stop - c.start) >= dbg.stash_sec_len) {

                    // silence_prefix exact depuis loop_in capturé au LIFT.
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
                        schedule_save();
                        doc_fix_add((unsigned)i, (unsigned)i);
                        if (logline()) {
                            op1f_log(3, LOG_FILE, 1,
                                     "EDIT slot %d ch=%u [%u..%u] (rel %u..%u) 1/%d",
                                     i, c.ch, new_start, new_stop, rs, re, count_ch);
                        }

                        int created = 1;
                        for (int j = first_j + 1; j < dbg.stash_n; ++j) {
                            if (dbg.stash[j].ch != c.ch) continue;
                            int free_slot = find_free_slot(clips);
                            if (free_slot < 0) {
                                if (logline()) {
                                    op1f_log(3, LOG_FILE, 1,
                                             "WARN ch=%u : no free slot for stash[%d]",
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
                            schedule_save();
                            doc_fix_add((unsigned)free_slot, (unsigned)i);
                            if (logline()) {
                                op1f_log(3, LOG_FILE, 1,
                                         "CREATE slot %d ch=%u [%u..%u] (rel %u..%u) %d/%d",
                                         free_slot, c.ch, ns2, ne2, rs2, re2, created, count_ch);
                            }
                        }

                        dbg.stash_ch_pending &= ~(1u << (c.ch & 31));
                        // Chaque nouvel appui DROP réarme stash_ch_pending.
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

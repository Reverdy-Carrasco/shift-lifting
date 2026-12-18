// shift-lifting — input function (level 2).
//
// SHIFT+LIFT (key=10, OP1F_DOWN_SHIFT) → arme lift_hot + bump lift_count.
//   Le frame callback distingue SHIFT+LIFT d'un plain LIFT via lift_count
//   et ne touche au stash que sur SHIFT+LIFT.
//
// DROP plain (key=11, OP1F_DOWN) → arme drop_hot + bump drop_count.
//   C'est le DROP plain qui colle la section apres un SHIFT+LIFT.
// SHIFT+DROP (OP1F_DOWN_SHIFT) → fonction native merge pistes/clips en
//   un seul clip, on n'y touche PAS : pas d'armement, pas de bump.
//
// Fenetre HOT_FRAMES = 1800 (~30 s), le frame callback la RESET a chaque
// edit pour couvrir les sequences de do_drop firmware espacees jusqu'a
// ~13 s par piste (section de 34 clips observee sur 36 s de drops).

#include "build_m2_card.h"

enum { KEY_LIFT = 10 };
enum { KEY_DROP = 11 };
enum { HOT_FRAMES = 1800 };

extern "C" volatile unsigned int shift_lifting_lift_hot;
extern "C" volatile unsigned int shift_lifting_lift_count;
extern "C" volatile unsigned int shift_lifting_drop_hot;
extern "C" volatile unsigned int shift_lifting_drop_count;
volatile unsigned int shift_lifting_lift_hot   = 0;
volatile unsigned int shift_lifting_lift_count = 0;
volatile unsigned int shift_lifting_drop_hot   = 0;
volatile unsigned int shift_lifting_drop_count = 0;

extern "C" int shift_lifting_input(const Op1fInput* e) OP1F_NAMED("shift_lifting_input");

extern "C" int shift_lifting_input(const Op1fInput* e) {
    if (!e) return 0;

    if (e->key == (unsigned)KEY_LIFT) {
        if (e->what == (unsigned)OP1F_DOWN_SHIFT) {
            shift_lifting_lift_hot = (unsigned)HOT_FRAMES;
            ++shift_lifting_lift_count;
        }
        // plain LIFT : pas de signal arme ; flush_lift verra lift_count
        // inchange → session marquee "plain" → stash intact.
    } else if (e->key == (unsigned)KEY_DROP) {
        if (e->what == (unsigned)OP1F_DOWN) {
            shift_lifting_drop_hot = (unsigned)HOT_FRAMES;
            ++shift_lifting_drop_count;
        }
        // SHIFT+DROP (DOWN_SHIFT) : fonction native merge, on ne fait rien.
    }
    return 0;
}

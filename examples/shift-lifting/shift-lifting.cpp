// shift-lifting — sonde v1.
// Made for OS 1.7.3+0 (open-field compatible).
//
// Detects the moment SHIFT+LIFT is pressed on a tape with clips, and logs how many
// clips the Clips instance holds at that time. Does not change any place of the firmware:
// the frame callback polls the s_slite_status byte at every display frame (~60 Hz) and
// reports the first frame where it transitions to CSSLift (= 1).
//
// This is the first step of the shift-lifting pack project: confirm the hook signal is
// right before adding the structure-capture logic. The real pack (v2+) will instead use
// a firmware place to hook the CALL slite_lift at 0x8c0c305e and capture the clip table
// into a RAM buffer, then replace the drop() audio loop with a clip-by-clip boucle.
//
// Addresses used (all for firmware OS 1.7.3+0 stock, hash d134eb1a…, confirmed by
// cross-referenced disassembly with bfin-elf objdump reconstructed from the deanm1278
// Blackfin+ fork):
//
//   0x8401ebe0  s_slite_status   byte global in Clips.cpp. Enum values confirmed by
//                                in-situ immediate compares in objdump:
//                                  CSSIdle = 0  (slite_commit writes 0)
//                                  CSSLift = 1  (slite_lift writes 1)
//                                  CSSDrop = 2  (slite_drop writes 2)
//   0x8401ebe4  s_clips_instance pointer to Clips object (28-byte entries, 512 max,
//                                bitmap m_has_clip at instance + 0x3800).
//
// No firmware place, no trampoline, no byte of the LDR touched. Remove the .pack to
// uninstall; nothing persists.

#include "build_m1_card.h"

static const char LOG_FILE[] = "op1f/shift-lifting.cpp";

enum { CSSIdle = 0, CSSLift = 1, CSSDrop = 2 };

static struct {
    unsigned char last_status;    // s_slite_status seen at the previous frame
    unsigned int  lifts_all;      // how many transitions Idle→Lift since boot
} shift_lifting;

// Count the clips held by the firmware's Clips instance. Walks the m_has_clip bitmap
// (512 bits = 32 u16 words at instance + 0x3800). Zero if the instance is not yet
// constructed. Called only from the frame thread, so a torn read is harmless: if the
// firmware is mid-update we get a one-off wrong count, no crash.
static int count_clips_in_instance() {
    void** p = (void**)0x8401ebe4;
    void* clips = *p;
    if (!clips) return 0;
    const unsigned short* has = (const unsigned short*)((const char*)clips + 0x3800);
    int n = 0;
    for (int i = 0; i < 512; i += 16) {
        unsigned short word = has[i >> 4];
        while (word) { word &= word - 1; ++n; }     // popcount
    }
    return n;
}

extern "C" void shift_lifting_frame(const Op1fFrame* now) OP1F_NAMED("shift_lifting_frame");
extern "C" void shift_lifting_frame(const Op1fFrame* now) {
    if (!now || now->bytes < (unsigned)sizeof(Op1fFrame)) return;

    unsigned char cur = *(const volatile unsigned char*)0x8401ebe0;

    // Report on the first frame where the status becomes CSSLift. The firmware stays
    // in CSSLift until the user presses DROP (then CSSDrop, then slite_commit resets
    // to CSSIdle). So the transition is a single edge each full lift/drop cycle.
    if (cur == CSSLift && shift_lifting.last_status != CSSLift) {
        int n = count_clips_in_instance();
        ++shift_lifting.lifts_all;
        op1f_log(3, LOG_FILE, 1,
                 "shift-lifting: slite_lift fired, instance has %d clips (lift #%u since boot)",
                 n, shift_lifting.lifts_all);
    }
    shift_lifting.last_status = cur;
}

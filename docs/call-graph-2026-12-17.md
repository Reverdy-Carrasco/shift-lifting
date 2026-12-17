# Call graph complet — pack `shift-lifting` (17 déc 2026, soir)

Session 2 : chasse pcrel/abs32 des callers des fonctions principales. Affine la cartographie de `reconnaissance-2026-12-17.md`.

---

## Chaîne d'appel SHIFT+LIFT

```
input handler SHIFT+LIFT  @ 0x8c0c???? (prologue en remontée depuis 0x8c0c305e)
    │
    └── CALL abs32 0x8d4ede64  @ 0x8c0c305e
            │
            └── Clips::slite_lift()  @ 0x8d4ede64
                    │  assert s_slite_status == CSSIdle (= 0)
                    │  s_slite_status = CSSLift
                    │  CALL pcrel 0x8d4ed944 (Clips::instance)
                    │  CALL pcrel 0x8d4ed984 (Clips::clip)
                    │  init struct L1 @ 0x0802323c (loop_in, loop_out, ...)
                    │
                    └── (probablement CALL audio_clipboard::lift() @ 0x8f00aaf0)
                            │  LDP32 P4 = 0x84bdd974 (s_state)
                            │  CALL pcrel 0x8fc23128 (snapshot tape, undo)
                            │  CALL pcrel 0x8f00aa7c (helper voisin)
                            │  CALL pcrel 0x8fcc5034 (MTP ?)
                            │  CALL abs32 0x8c053a20 (error logger, non-fatal)
                            │
                            └── (itère 4 pistes, appelle do_lift par piste)
                                    │
                                    └── do_lift(ch, start, end)  @ 0x8f0209f0
                                            │  LINK 0x16  (22 o frame, 816 o code)
                                            │  log "do_lift: ch=%d, start=%d, end=%d (lifting %d frames)"
                                            │  (écrit dans clipboard_file @ 0x84bdd8a8)
```

## Chaîne d'appel DROP

```
input handler DROP  @ 0x8c0c???? (prologue en remontée depuis 0x8c0cd4f8)
    │
    └── CALL abs32 0x8d4edef8  @ 0x8c0cd4f8
            │
            └── Clips::slite_drop()  @ 0x8d4edef8
                    │  assert s_slite_status == CSSLift
                    │  s_slite_status = CSSDrop
                    │
                    └── (probablement CALL audio_clipboard::drop() @ 0x8f00ac78)
                            │  LDP32 P0/P1 = 0x84bdd974 (s_state)
                            │  CALL pcrel 0x8fc23128 (snapshot tape)
                            │  …
                            │  CALL abs32 0x8d4edf60 (slite_commit) @ 0x8f00ac0c
                            │  CALL pcrel 0x8f00a870 (helper)
                            │  CALL pcrel 0x8fc809cc (?)
                            │
                            └── (itère 4 pistes, appelle do_drop par piste)
                                    │
                                    └── do_drop(src_ch, dst_ch, start, framecount)  @ 0x8f021038
                                            │  LINK 0x09  (9 o frame, 336 o code)
                                            │  log "do_drop: src_ch=%d, dst_ch=%d, start=%d, framecount=%d"
                                            │  (lit depuis clipboard_file @ 0x84bdd8a8)

Clips::slite_commit()  @ 0x8d4edf60   (appelée par audio_clipboard::drop internal @ 0x8f00ac0c)
    │  assert s_slite_status == CSSDrop
    │  s_slite_status = CSSIdle (= 0 confirmé)
    │  RTS
```

---

## Points de hook possibles pour le pack

### Option 1 — Hook sur input handlers (plus bas niveau)

- **Capture au lift** : trampoline à **`0x8c0c3066`** (= 0x8c0c305e + 8, juste après le CALL abs32 vers slite_lift). À ce moment la transition Idle→Lift est effectuée, les clips sont intacts dans `s_clips_instance`, et loop_in/loop_out sont dans la struct L1 à 0x0802323c.
- **Reconstruction au drop** : trampoline à **`0x8c0cd4f8`** (REMPLACE le CALL slite_drop par notre payload qui fait le drop clip-par-clip puis appelle slite_drop lui-même).

### Option 2 — Hook sur `audio_clipboard::drop` top-level

- Trampoline au début de **`0x8f00ac78`** : si notre buffer est valide (lift structuré précédent), on remplace la boucle 4-pistes stock par notre boucle clip-par-clip puis on finalise avec slite_commit.

### Option 3 — Hook sur les primitives (le plus bas)

- Hook `do_lift` @ **`0x8f0209f0`** et `do_drop` @ **`0x8f021038`**. Risque : ces primitives sont aussi utilisées par des contextes non-tape (clipboard synth/drum/sampler), donc on casserait des choses hors scope.

**Recommandation** : Option 1 (input handlers), la plus propre : scope bien délimité au tape lift/drop, pas de casse ailleurs.

---

## Design sonde flashable (phase 2)

Objectif : confirmer que le hook post-`slite_lift` voit bien les clips de la section [loop_in, loop_out].

**Trampoline** : 8 octets à `0x8c0c3066` (après le CALL abs32 slite_lift) → CALL abs32 vers payload en zone libre `0x8491c7d4` (FILL→DATA).

**Payload** (pseudo-code) :
```c
void sonde_post_slite_lift() {
    // s_clips_instance
    void* clips = *(void**)0x8401ebe4;
    if (!clips) return;  // safety
    uint16_t* has = (uint16_t*)((char*)clips + 0x3800);
    
    // loop_in / loop_out : à lire depuis la struct L1 0x0802323c, offsets à déterminer
    // (pour la sonde simple, on peut compter TOUS les clips, pas filtrer)
    int n = 0;
    for (int id = 0; id < 512; id++) {
        if (has[id >> 4] & (1 << (id & 15))) n++;
    }
    
    // log via log(level, tag, format, ...)
    // VMA log probable : 0x8c0539f0 (à vérifier pour 1.7.3)
    log(3, "slite", "lift: %d clips total", n);
    
    // préserver le flux : simuler les 8 octets d'instructions qu'on a écrasés
    // (à décoder précisément du site 0x8c0c3066)
}
```

**Vérifiable** : flasher la sonde, faire un LIFT, inspecter les logs via MTP ou `cat /var/log/`.

---

## Reste à faire

1. **Désasm input handler SHIFT+LIFT** (prologue en remontée depuis 0x8c0c305e) : voir la séquence complète avant/après le CALL slite_lift, comprendre où est stocké loop_in/loop_out visible au handler, et où écrit la post-séquence.
2. **Confirmer VMA `log()`** pour OS 1.7.3 (profile open-field dit `0x8c0539f0` pour 1.7.0 — à re-vérifier via CRC profile).
3. **Décoder struct L1 @ 0x0802323c** (produit par `slite_lift`) : offsets loop_in, loop_out, mask des pistes avec clips.
4. **Écrire + flasher la sonde**.
5. Une fois sonde validée → écrire le payload de reconstruction clip-par-clip.

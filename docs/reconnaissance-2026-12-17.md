# Reconnaissance — pack `shift-lifting` (17 déc 2026)

**Base firmware** : `os.ldr` stock OS `1.7.3+0`, SHA256 `d134eb1ac7ad88e8370d988329cd5d7419f016005b1d269034f9cf7166fad0ec`, 2 079 016 octets.
**Objectif du pack** : SHIFT+LIFT préserve la structure des clips de la section [LOOP-IN, LOOP-OUT] ; DROP la restitue sans toucher aux gaps entre clips.

---

## 1. Architecture révélée par les strings

Deux systèmes **séparés** collaborent :

### 1.a Audio clipboard — `../src/dsp/audio_clipboard.cpp`

Primitives et asserts (strings localisées par scan + parse LDR) :

| VMA string | fichier:ligne | assert / log |
|---|---|---|
| `0x848c5d24` | audio_clipboard.cpp:563 | `s_state.content != ClipboardContent::Empty` (lift path) |
| `0x848c5d90` | audio_clipboard.cpp:615 | idem (drop path) |
| `0x848c5eac` | audio_clipboard.cpp:1055 | `track >= 0 && track < 4` |
| `0x848c5ee8` | audio_clipboard.cpp:1060 | idem |
| `0x848c5f24` | audio_clipboard.cpp:827 | `ch >= 0 && ch < 4` (do_lift) |
| `0x848c5f5c` | audio_clipboard.cpp:828 | `start < stop` (do_lift) |
| `0x848c5fa8` | audio_clipboard.cpp:859 | `start < stop` (do_drop) |
| `0x848ceb8c` | — (tape_c.cpp log) | `do_lift: ch=%d, start=%d, end=%d (lifting %d frames)` |
| `0x848ced20` | — (tape_c.cpp log) | `do_drop: src_ch=%d, dst_ch=%d, start=%d, framecount=%d` |
| `0x848c5f8c` | — | `invalid lift range: %d - %d` |
| `0x848c5d74` | — | `invalid drop range: %d - %d` |
| `0x848c5cf8` | — | `no clip to lift?` |

**Persistance disque** :
- `user/clipboard.json` (string @ `0x848c5c48`) — métadonnées catégorisées (tape/drum/sampler/synth)
- `clipboard/track_1..4.raw` (strings à `0x84020e2c` etc.) — audio raw par piste

### 1.b Clips — `../src/db2/Clips.cpp`

Machine à états `s_slite_status` avec 3 valeurs :

| VMA string | fichier:ligne | assert |
|---|---|---|
| `0x8401ed5c` | Clips.cpp:507 | `s_slite_status == CSSIdle` |
| `0x8401ed90` | Clips.cpp:514 | `s_slite_status == CSSLift` |
| `0x8401edc4` | Clips.cpp:520 | `s_slite_status == CSSDrop` |

Voisin de `s_clips_instance` @ `0x8401ebe4` (ancre B du pack cliplookup, déjà cartographiée).

**Chaîne d'appel inférée** :
```
input handler (SHIFT+LIFT) → Clips::slite_lift() → audio_clipboard::lift() → do_lift(ch, s, e)
input handler (DROP)       → Clips::slite_drop() → audio_clipboard::drop() → do_drop(sch, dch, s, fc)
```

---

## 2. Conséquence majeure sur le design

Les primitives `do_lift(ch, start, end)` et `do_drop(src_ch, dst_ch, start, framecount)` ne portent **aucune information de clip** — elles opèrent sur de l'audio brut par piste. La préservation de structure doit se faire **plus haut**, au niveau de la machine à états Clips.

### Voie A (v1) — RAM-only

- Hook `Clips::slite_lift()` (transition CSSIdle→CSSLift) : parcours de `s_clips_instance`, filtrage des clips chevauchant [loop_in, loop_out], sauvegarde dans un buffer en zone libre `0x8491c7d4` (FILL→DATA).
- Hook `Clips::slite_drop()` (transition CSSLift→CSSDrop) : si buffer valide, remplace la boucle 4-pistes stock dans `audio_clipboard::drop()` par une boucle clip-par-clip qui appelle **`do_drop` N fois** avec `(ch, ch, playhead + start_rel, stop_rel - start_rel)`.
- Fail-safe : flag unset → comportement stock intégral.

### Voie B (v2 éventuelle) — JSON extended (survit au reboot)

Hook en plus l'écriture/lecture de `user/clipboard.json` pour y ajouter un array `clips` persistant. Permet "copier une section, rebooter, coller". Plus risqué (plus d'ancres à patcher).

---

## 3. Cartographie code (toutes VMAs vérifiées sur stock)

**Encodings Blackfin+ débloqués cette session** :

| Instruction | Octets | Format |
|---|---|---|
| `LDP32 Rx = imm32` | 6 | `[reg 0xD8|0xD9 H_lo H_hi L_lo L_hi]` |
| `LDP32 Px = imm32` | 6 | `[reg 0xDA|0xDB H_lo H_hi L_lo L_hi]` |
| `CALL abs32` | 8 | `[00 de H_lo H_hi L_lo L_hi 00 00]` |
| `LINK imm` | 4 | `[imm_lo 0xE8 imm_hi 0x00]` |
| `UNLINK` | 2+2 | `[01 E8 00 00]` |
| `RTS` | 2 | `[10 00]` |
| `Rn = imm7` (LDI short) | 2 | `[imm7, 0x60|n]` sign-ext |
| `CALL/JUMP.L pcrel` | 4 | `[hw1 0xE2|0xE3]` 25-bit signed * 2 |

Pour toutes les VMAs ci-dessous : 1 caller unique par assert (chasse LDP32 Px via prefix `0xDA`).

### 3.a Clips.cpp — machine à états SLite

| Fonction | VMA | LINK | Taille | Pré-condition | Transition |
|---|---|---|---|---|---|
| **`slite_lift()`** | **`0x8d4ede64`** | 0x0000 | 124 o | `s_slite_status == CSSIdle` | Idle → Lift |
| **`slite_drop()`** | **`0x8d4edef8`** | 0x0004 | 56 o | `== CSSLift` | Lift → Drop |
| **`slite_commit()`** | **`0x8d4edf60`** | 0x0003 | 32 o | `== CSSDrop` | Drop → Idle |

**`s_slite_status`** confirmé à **`0x8401ebe0`** (byte-sized global, voisin immédiat de `s_clips_instance` à `0x8401ebe4`).

**Valeurs enum** : **`CSSIdle = 0`** confirmé (slite_commit charge `R0 = 0` juste avant d'écrire à `s_slite_status`). `CSSLift = 1`, `CSSDrop = 2` par convention et ordre déclaratif (à vérifier dynamiquement par sonde).

**Observation importante dans `slite_lift()`** : juste après le pré-check CSSIdle, elle appelle **`Clips::instance()`** (CALL pcrel vers `0x8d4ed944` à `0x8d4ede84`) et **`Clips::clip(id)`** (CALL pcrel vers `0x8d4ed984` à `0x8d4ede8a`). Elle lit déjà la table des clips (pour vérifier qu'il y en a au moins 1 à lifter, cf. assert `no clip to lift?`). **Le hook post-call peut récupérer le pointeur Clips déjà en main**.

### 3.b audio_clipboard.cpp — primitives tape

| Fonction | VMA | LINK | Taille | Rôle |
|---|---|---|---|---|
| **`lift()` top-level** | **`0x8f00aaf0`** | 0x0000 | 384 o | orchestrateur (gère `s_state`, appelle slite_commit + helpers, itère 4 pistes) |
| **`drop()` top-level** | **`0x8f00ac78`** | 0x0000 | 248 o | orchestrateur drop (lit `s_state`, boucle 4 pistes vers `do_drop`) |
| helper track A | `0x8f00bef8` | 0x0004 | 56 o | getter/setter per-track |
| helper track B | `0x8f00bf5c` | 0x0004 | 52 o | autre per-track |
| **`do_lift(ch, start, end)`** | **`0x8f00c00c`** | 0x0015 | 388 o | primitive LIFT par piste (écrit dans `clipboard_file`) |
| **`do_drop(src_ch, dst_ch, start, framecount)`** | **`0x8f00c1a8`** | 0x0011 | 152 o | primitive DROP par piste (lit `clipboard_file`) |

**Globals audio_clipboard** (bloc BSS, zone FILL `0x8491c7d4+` à l'init) :
- **`s_state`** = **`0x84bdd974`** — struct (contenu à découvrir ; champ `content` = ClipboardContent enum). 8 loads total depuis `0x8f00aaf8..0x8f00ad80` uniquement.
- **`clipboard_file`** (file handle Yaffs) ≈ **`0x84bdd8a8`** — chargé par les `do_lift/do_drop` juste avant les appels aux helpers FS `0x8f009754` / `0x8c051478`. Match avec assert `tape_c.cpp:1575 clipboard_file != TE_NO_FILE`.

### 3.c Helpers appelés par do_lift / do_drop

| VMA | Rôle probable |
|---|---|
| `0x8f00bfbc` | calcul ptr clipboard par piste (appelé en tête de do_lift ET do_drop) |
| `0x8f009754` | helper FS read/write |
| `0x8f009af8` | helper audio (pré/post do_lift/do_drop) |
| `0x8f009908` | helper audio (uniquement do_drop) |
| `0x8f0099a4` | helper audio (uniquement do_lift) |
| `0x8f009c94` | helper audio (uniquement do_lift) |
| `0x8c051478` | API FS SysCore (write/flush) |
| `0x8d4e63cc` | DB system call (allocation fichier ?) |
| `0x8fc23128` | snapshot tape (push undo), appelé par lift() ET drop() top-level |
| `0x8c053a50` | **assert handler commun** (fatal) |
| `0x8c053a20` | error logger (non-fatal) |

### 3.d Ancres précédemment connues (réutilisables)

- **`s_clips_instance`** @ `0x8401ebe4` — struct Clips, MAX_CLIPS=512
- **`Clips::instance()`** @ `0x8d4ed944`, **`Clips::clip(id)`** @ `0x8d4ed984`
- **struct Clip** : 28 octets (`ch`@0, `padding[4]`@4..10, `start`@14, `stop`@18) ; bitmap `m_has_clip` à `instance + 0x3800`
- Zone libre payload : **`0x8491c7d4`** (bloc FILL 4,2 Mo, convertible via `fill_to_data.py`)

---

## 4. Points restants pour attaquer le patch

1. **Désasm `audio_clipboard::lift/drop` top-level** (0x8f00aaf0, 0x8f00ac78) complet pour identifier :
   - où `loop_in`/`loop_out` est lu
   - la boucle 4-pistes (à remplacer par boucle clip-par-clip côté drop)
   - les champs de `s_state` écrits/lus → structure complète
2. **Désasm `do_drop`** complet : sémantique exacte de `start` (offset dans la source ou dans le tape cible ?) + comportement sur sous-segments non-contigus.
3. **Writer `Clip`** : qui écrit sur `s_clips_instance + id*28` ET flippe `m_has_clip[id]` ? Chasse via LDP32 R0 = 0x8401ebe4 dans la zone 0x8d4ed* (3 accesseurs déjà connus, chercher les 2-3 autres callers).
4. **Confirmer `CSSLift=1, CSSDrop=2`** dynamiquement par sonde flashable.
5. **Produire la sonde** : hook au retour de `slite_lift()` qui itère `s_clips_instance`, compte les clips dans [loop_in, loop_out] et log via `log(1, tag, fmt, N)`. Zéro risque comportemental, auto-vérifiable.

---

## 5. Hash & garde-fous

- Entrée : `d134eb1ac7ad88e8370d988329cd5d7419f016005b1d269034f9cf7166fad0ec` (2 079 016 o).
- **Aucun binaire produit cette session** (reconnaissance uniquement).
- Toutes VMAs vérifiées par parse LDR direct (`tools/ldrmem.py`, format XOR=0 identique à `fill_to_data.py` du projet).
- Prologues confirmés par scan LINK (bytes `[XX 0xE8]`, `XX != 0x01` qui distingue de UNLINK).
- Mapping fonction → assert via 1 caller unique par assert (chasse LDP32 Px, prefix `0xDA/0xDB`).

---

## Reproduction

```sh
# chasse d'une string
python3 -I tools/hunt.py os.ldr --string 'do_lift: ch'

# chasse de tous les callers LDP32 d'une VMA
python3 -I tools/hunt.py os.ldr 0x8401ebe4

# désasm d'une fonction
python3 -I tools/dis.py os.ldr 0x8d4ede64 124
```

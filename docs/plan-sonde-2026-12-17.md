# Plan sonde — pack `shift-lifting` (17 déc 2026, soir tard)

Objectif : hook non-invasif qui compte les clips après `slite_lift()` et log le résultat, sans changer le comportement stock.

---

## Ancres complémentaires trouvées cette session

### `log()` — VMA **`0x8c053a20`** (OS 1.7.3+0)

- **489 callers abs32** dans tout le binaire — massivement utilisée.
- Prologue : `LINK 0x0000` + push regs + opérations sur R0 + varargs.
- Signature inférée (confirmée via caller `audio_clipboard::lift` @ `0x8f00ab70`) :
  ```
  R0 = <line_or_level>              ; (ex: 24, 3, …)
  LDP32 P0 = <path/tag>             ; (ex: "../src/dsp/audio_clipboard.cpp")
  LDP32 P1 = <fmt>                  ; (ex: "invalid drop range: %d - %d")
  CALL abs32 0x8c053a20
  ```
- Note : `0x8c053a50` (assert handler fatal, 726 callers) est différent — il appelle lui-même `0x8c053a20` puis panique via `0x8fcc5034` et compare à `0xdeadf00d`.

### Fonctions parent des callers slite_*

- **Handler SHIFT+LIFT** : prologue @ **`0x8c0c2e54`** (= `tape knob handler`, LINK 0x0005, 522+ o de dispatch). Cohérent : fonction polyvalente qui gère les inputs tape incluant boutons.
- **Handler DROP** : prologue @ **`0x8c0cd4d0`** (LINK 0x0000, 40 o avant le CALL slite_drop — fonction très courte, probablement `drop_action()` dédiée).

### Attention — contexte post-CALL slite_lift

Les 8 octets à `0x8c0c3068` qui suivent le CALL slite_lift sont **le chemin d'assert "end > start"** :
```
0x8c0c305e  CALL slite_lift (0x8d4ede64)
0x8c0c3066  93 2f                     ← instruction 16-bit (probable JUMP/branch)
0x8c0c3068  LDP32 P0 = 0x84010470    ← "TapeController.cpp:1041 end > start"
0x8c0c3070  CALL.pcrel 0x8c053a50    ← assert handler fatal
```

Donc `0x3068..0x306f` est **code assert** (pas de code à sacrifier là sans analyse approfondie).

---

## Site de hook retenu — remplacement in-place du CALL slite_lift

Approche la plus sûre : **remplacer les 8 octets du CALL abs32 vers `slite_lift`** à `0x8c0c305e` par un CALL abs32 vers notre payload, qui :
1. Appelle le vrai `slite_lift()` (0x8d4ede64) pour préserver le flux stock
2. Compte les clips de l'instance
3. Log via `log()` à `0x8c053a20`
4. Retourne au caller (comme si `slite_lift` avait été appelée directement)

**Avantages** :
- Pas de modification du code autour (branches, asserts intactes)
- Pas de collision avec les 2 octets `93 2f` qui suivent
- Préserve exactement le timing et l'état des registres post-slite_lift (le caller voit la même chose)

**Taille écrasée** : 8 octets (format CALL abs32). Même taille → remplacement bit-pour-bit.

---

## Pseudo-code payload (zone libre `0x8491c7d4` via `fill_to_data.py`)

```c
// Payload @ VMA 0x8491c7d4
void sonde_hook() {
    // --- 1. appel vrai slite_lift ---
    // (la seule chose qu'on doit préserver absolument)
    // Tous les registres R0..R3/P0..P5 au moment de l'entrée doivent être passés inchangés
    // (slite_lift() est void(void) ou void(void*), à confirmer par désasm des 8 octets avant le CALL)
    CALL_abs32(0x8d4ede64);
    
    // --- 2. compter clips dans s_clips_instance ---
    void* clips = *(void**)0x8401ebe4;
    int n = 0;
    if (clips != NULL) {
        uint16_t* has = (uint16_t*)((uint8_t*)clips + 0x3800);
        for (int id = 0; id < 512; id++) {
            if (has[id >> 4] & (1 << (id & 15))) n++;
        }
    }
    
    // --- 3. log("shift-lifting", "slite_lift: %d clips present", n) ---
    // signature log(line, path_tag, fmt, ...)
    R0 = __LINE__;              // ou 1 (level minimal)
    P0 = "shift-lifting";       // string placée en fin de payload
    P1 = "slite_lift: %d clips present";
    R1 = n;                     // arg varargs
    CALL_abs32(0x8c053a20);
    
    // --- 4. retour ---
    RTS;
}
```

---

## Encodings Blackfin+ nécessaires

| Instruction | Octets | Exemple |
|---|---|---|
| `LINK 0x0` | `00 e8 00 00` | prologue |
| `LDP32 R0 = imm32` | `00 d8 Hlo Hhi Llo Lhi` | `00 d8 01 84 e4 eb` = R0 = 0x8401ebe4 |
| `LDP32 P0 = imm32` | `00 da Hlo Hhi Llo Lhi` | |
| `CALL abs32 target` | `00 de Hlo Hhi Llo Lhi 00 00` | 8 octets, target LE |
| `R0 = imm7` | `imm 60` | `03 60` = R0 = 3 |
| `R0 = [P0]` (word load) | `00 90` (approx) | à vérifier |
| `R0 = B[P0] (Z)` | `00 98` (approx) | zero-ext byte load |
| `UNLINK` | `01 e8 00 00` | |
| `RTS` | `10 00` | |

**Attention** : les loads/stores et les ops arithmétiques en Blackfin ne sont pas encore validés par cette session. Pour écrire le payload binaire en toute sécurité, utiliser la toolchain Blackfin+ (clone `deanm1278/blackfin-plus-gnu` + patches passes 4+5 comme fait par le pack cliplookup) ou un assembleur maison vérifié.

---

## Déploiement de la sonde

1. `fill_to_data.py` : convertir une tranche du bloc FILL `0x8491c7d4` en bloc DATA pour loger le payload.
2. Écraser les 8 octets de `0x8c0c305e` par `00 de Hlo Hhi Llo Lhi 00 00` où `(Hhi,Hlo,Lhi,Llo)` encode l'adresse du payload en LE.
3. SHA256 du binaire final noté, garde-fou sur l'entrée stock.
4. Flasher `os_sonde.ldr` via la procédure open-field standard.
5. Faire un LIFT (SHIFT + bouton LIFT dans une section avec quelques clips).
6. Dump `/logs/log_*.txt` via MTP → chercher la ligne `"slite_lift: N clips present"`.

---

## Reste à verrouiller avant assembly

1. **Signature exacte de `slite_lift()`** : void(void) ou prend des args ? Désasm des 8 octets AVANT le CALL `0x8c0c3058..0x8c0c305e` donne : `30 a3 71 a3 4c 50 04 50` → probablement push R3/R7 vers stack + `R0 = R1 = ...`. Si args passés, notre payload doit les transmettre sans toucher.
2. **Ordre exact des args de `log()`** (R0/P0/P1 vs autre). Utiliser un autre caller connu pour recouper (ex: `0x8f00c160 → CALL 0x8c053a20` dans `do_lift` interne).
3. **Encodings load/store et arithmétiques Blackfin+** pour la boucle popcount sur `m_has_clip[]`.
4. **Confirmer que `slite_lift` ne modifie pas R0/R1 à sa sortie** d'une façon critique pour le caller (sinon notre payload doit sauvegarder et restaurer).

---

## Alternative plus rapide à produire (non-sonde, mais vérif)

Si on veut juste **confirmer que le hook se déclenche** sans implémenter le popcount + log : écrire à un emplacement RAM libre (ex: `0x8491c7f0` = 1er octet après le payload) une valeur magique (ex: `0x42`) à chaque exécution. Ensuite cherche cette valeur via MTP sur une extraction de map tape ou similaire.

Mais le chemin `log()` reste le plus visible et interprétable.

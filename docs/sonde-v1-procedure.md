# Sonde v1 — procédure de test

**Binaire** : `os_sonde_shift_lifting.ldr`
**SHA256** : `ca9012ed4d603b52409ed175c974782aadda03aa8cb50c7a8718877d34a83695`
**Taille** : 2 079 112 octets (stock 2 079 016 + 96 pour header bloc DATA + payload 80o)

Construit par `tools/build_sonde.py` à partir du `os.ldr` stock 1.7.3+0 (SHA `d134eb1a…`).

## Ce que fait la sonde

Remplace le `CALL slite_lift` à VMA `0x8c0c305e` par un CALL vers un payload en zone libre `0x8491c7d4` qui :
1. Appelle le **vrai** `slite_lift(R0, R1)` (0x8d4ede64) — préserve args + flux stock
2. Appelle `log(level=3, path="shift-lifting", line=1, fmt="slite_lift fired")` → log OS (0x8c053a20)
3. Retourne au caller (via UNLINK/RTS qui restaure RETS automatiquement grâce à la sémantique LINK)

Aucun autre octet du firmware modifié. Taille code préservée en-dehors de l'insertion du bloc payload.

## Encodage du payload (46 octets code + 14+17+3 strings/padding = 80 octets)

```
VMA 0x8491c7d4 — début payload
  0x00  00 e8 00 00                   LINK 0x0
  0x04  00 de 4e 8d 64 de 00 00       CALL abs32 0x8d4ede64    ; slite_lift
  0x0c  18 60                         R0 = 3                    ; log level
  0x0e  01 d8 91 84 02 c8             LDP32 R1 = 0x8491c802     ; → "shift-lifting"
  0x14  02 d8 00 00 01 00             LDP32 R2 = 0x00000001     ; log line
  0x1a  01 da 91 84 10 c8             LDP32 P1 = 0x8491c810     ; → "slite_lift fired"
  0x20  00 de 05 8c 20 3a 00 00       CALL abs32 0x8c053a20    ; log()
  0x28  01 e8 00 00                   UNLINK
  0x2c  10 00                         RTS
  0x2e  'shift-lifting\0'             14 octets (tag)
  0x3c  'slite_lift fired\0'          17 octets (fmt)
  0x4d  00 00 00                      padding alignement 4
```

## Flash

1. Transférer `os_sonde_shift_lifting.ldr` sur l'OP-1 Field (procédure open-field standard : via `placement.mjs` ou l'installeur habituel).
2. Flasher via option firmware (option 4 habituelle).
3. Après boot, vérifier qu'il n'y a pas de crash au démarrage (si crash à `0x8c0c305e`, c'est que la sémantique LINK/RETS est différente de l'hypothèse — dans ce cas revert au stock).

## Test de la sonde

1. Charger une cassette avec **quelques clips audio** sur une ou plusieurs pistes.
2. Positionner LOOP-IN et LOOP-OUT autour de la section contenant des clips.
3. Faire **SHIFT + LIFT** (bouton LIFT physique).
4. Dumper `/logs/log_*.txt` de l'OP-1 Field via MTP :
   - On doit voir une ligne du type `I shift-lifting[1]: slite_lift fired` (ou format similaire selon le wrapper log).
   - La présence du log = confirmation que le hook se déclenche au bon moment.

## Revert

Reflasher le `os.ldr` stock (SHA `d134eb1a…`). Aucun side-effect persistant.

## Comportement attendu

- **Fonctionnalité stock identique** : SHIFT+LIFT copie la section comme d'habitude (audio brut sans structure).
- **Nouveau** : une ligne de log par appel SHIFT+LIFT.

Si la sonde fonctionne, phase 3 : écrire un payload qui :
1. Compte les clips présents dans la section via `s_clips_instance`
2. Log le compte (`"lift: N clips in section"`)
3. Puis plus tard : capture structure + reconstruction au drop

## Garde-fous

- SHA stock vérifié par `build_sonde.py` avant toute modification.
- Pattern des 8 octets écrasés (`00 de 4e 8d 64 de 00 00`) vérifié avant trampoline.
- Image mémoire différente du stock SEULEMENT sur le payload (80o @ 0x8491c7d4) et sur le trampoline (8o @ 0x8c0c305e).
- Taille payload (80o) largement en-dessous du bloc FILL disponible (4,2 Mo).
- Encodings : CALL abs32 et LDP32 Rx/Px validés par cross-check avec le firmware stock (patterns observés dans les mêmes blocs code). LINK/UNLINK sémantique Blackfin standard (préserve RETS).

## Risques résiduels

- **Signature de `slite_lift`** : on suppose qu'elle prend R0/R1 comme args et préserve les autres registres. Si elle en prend plus (ex: R2, R3), notre hook ne les transmet pas (mais ils restent inchangés dans leurs registres).
- **Signature exacte de `log()`** : inférée via un caller unique. Si les varargs sont lues sur stack avec un offset différent, le format sans `%d` ne devrait pas causer de problème (pas de lecture de varargs).
- **Interaction avec snapshot tape (`0x8fc23128`)** : le CALL slite_lift est suivi par 0x8c0c3066+ qui fait un test et peut déclencher l'assert `end > start`. Notre payload ne touche pas ce flow, donc l'assert se déclenche normalement si la condition échoue — logique stock préservée.

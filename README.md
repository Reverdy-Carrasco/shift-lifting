# shift-lifting

Pack open-field pour OP-1 Field — **préserve la structure des clips lors d'un SHIFT+LIFT**, et la restitue à l'identique au DROP, sans écraser les gaps entre clips.

## Problème

Comportement stock de l'OP-1 Field :
- **SHIFT+LIFT** copie l'audio brut de LOOP-IN à LOOP-OUT, pour toutes les pistes qui contiennent des clips. La structure clip (quels segments sont des clips, lesquels sont des gaps) est **perdue** à la copie.
- **DROP** colle ensuite l'audio en bloc contigu par piste, d'une longueur = celle de la section copiée, en mode overwrite. Tout ce qui existait dans la zone cible est écrasé, gaps inclus.

Résultat : impossible d'utiliser le couple LIFT/DROP comme un "copier-coller de section" fidèle.

## Comportement visé

- SHIFT+LIFT copie l'audio ET la table de clips de la section [LOOP-IN, LOOP-OUT].
- DROP recrée exactement les clips à leurs positions relatives, depuis le playhead. Les gaps de la section source restent des gaps dans la section cible — rien d'autre n'est touché.

## Architecture ciblée

Framework : [LaP0573/open-field](https://github.com/LaP0573/open-field) (branche `green-field` côté user).
Base firmware : OP-1 Field OS `1.7.3+0`.

Point de hook identifié :
- **`Clips::slite_lift()`** (0x8d4ede64) — capture la table des clips de la section au moment de la transition `CSSIdle → CSSLift`.
- **`audio_clipboard::drop()` top-level** (0x8f00ac78) — remplacement de la boucle 4-pistes stock par une boucle clip-par-clip qui appelle `do_drop(src_ch, dst_ch, start, framecount)` N fois avec les offsets relatifs capturés au lift.

## État du projet

**Phase 1 — Reconnaissance : complète (17 déc 2026).**

Cartographie code intégrale dans [`docs/reconnaissance-2026-12-17.md`](docs/reconnaissance-2026-12-17.md) + [`docs/call-graph-2026-12-17.md`](docs/call-graph-2026-12-17.md) + [`docs/plan-sonde-2026-12-17.md`](docs/plan-sonde-2026-12-17.md) : VMAs, signatures, encodings Blackfin+ débloqués, design du hook.

**Phase 2 — Sonde v1 : sources prêtes, à builder (17 déc 2026, soir).**

Sonde version **pack open-field** dans [`examples/shift-lifting/`](examples/shift-lifting/) — zéro modif firmware, cohabite avec tous les autres packs. Procédure build Bootcamp dans [`examples/shift-lifting/README.md`](examples/shift-lifting/README.md).

**Phase 3 — Pack comportemental** : design validé par la sonde, soit via `op1f_log` depuis une frame callback (suffit si polling à 60 Hz capte bien la transition), soit via une place firmware (`CALL` kind 2 au site `0x8c0c305e`) si on veut capture synchrone + reconstruction au drop.

## Note sur `tools/build_sonde.py` (sonde-LDR, obsolète)

Le script `tools/build_sonde.py` produit un `os.ldr` patché (sonde intégrée directement au firmware stock). **À NE PAS flasher sur un Field avec open-field installé** — il écraserait la configuration open-field (le loader patché, base.pack, master mod, save mod, etc.) et laisserait seulement la sonde + firmware stock. Conservé pour référence historique (le reverse engineering valide) ; pour l'usage réel, utiliser la version pack dans `examples/`.

## Outils

- `tools/ldrmem.py` — parser LDR Blackfin+ maison (format XOR=0, FILL/DATA/FINAL bits) → image mémoire sparse + mapping VMA↔file offset.
- `tools/dis.py` — mini-désassembleur Blackfin+ ciblé : LDP32 Rx (prefix D8/D9) et Px (prefix DA/DB), CALL abs32 (prefix 0x00de), LINK/UNLINK/RTS, LDI short imm7, JUMP.L/CALL pcrel. Suffisant pour chasser les callers d'adresses connues sans objdump complet.
- `tools/hunt.py` — chasse callers LDP32 par string / VMA / zone.
- `tools/build_sonde.py` — [OBSOLÈTE, cf. note ci-dessus] construction d'une sonde en patch LDR direct.

Pas de binaire firmware dans le repo (`.gitignore`) — travailler avec son propre `os.ldr` stock SHA `d134eb1ac7ad88e8370d988329cd5d7419f016005b1d269034f9cf7166fad0ec`.

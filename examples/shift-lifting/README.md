# shift-lifting — pack open-field

Pack pour OP-1 Field (OS 1.7.3, open-field 0.54), niveau 2, **aucune modification du firmware**.

**SHIFT+LIFT** garde la structure des clips de la section LOOP : positions relatives, gaps, silences de début et de fin. **DROP** la restitue à l'identique où que soit la tête, autant de fois que voulu.

La structure est écrite dans `tape.json`. Elle survit au changement de cassette et au redémarrage, et reste en place si le pack est retiré : seuls les champs standard `start`/`stop` des clips sont modifiés, sans section propre au pack.

## Utilisation

1. Placer LOOP-IN / LOOP-OUT autour de la section.
2. **SHIFT+LIFT** : la section est liftée avec sa structure.
3. Déplacer la tête, **DROP** : la section est posée avec les clips aux bonnes positions. On peut redropper ailleurs.

SHIFT+DROP (fusion native des pistes en un seul clip) n'est pas modifié.

## Fonctionnement

- **Détection** : à chaque frame, comparaison de la bitmap `m_has_clip` de l'objet Clips (`*0x8401ebe4`, qui est l'enregistrement d'undo live de la cassette). Bits disparus = clips liftés, bits apparus = clips droppés.
- **Touches** (`shift-lifting-input.cpp`) : SHIFT+LIFT (key 10) arme la capture ; DROP (key 11) arme la réécriture.
- **Position** : `loop_in` firmware (`*0x84c62220`) capturé au lift, pour un calage exact des silences de début.
- **Au drop** : le firmware pose un bloc pleine-section par piste ; le pack le réécrit aux bornes d'origine (EDIT) et clone les clips suivants de la même piste (CREATE, fades conservés).
- **Persistance** : `tape.json` est écrit depuis un document JSON en mémoire que le firmware remplit avec les arguments de `do_drop`, pas depuis la RAM des clips. 2 s après le dernier edit, le pack reporte les bornes RAM dans la liste `clips` de ce document (lib JSON du firmware, comme le base d'open-field), puis demande la sauvegarde cassette.

## Logs

Dans `logs/log_*.txt`, préfixe `shift-lifting[1]` :

- `LIFT-SESSION … SHIFT` puis `LOOP_IN=…` et `-> STASH armed` : capture réussie.
- `EDIT slot … (rel …)` / `CREATE slot …` : clips réécrits au drop.
- `DOC : N fixed, M added, K skipped` puis `SAVE asked` : report dans `tape.json`.

## Build

Depuis la racine de `green-field` :

```
python3 -I tools/pack_build.py card --recipe examples/shift-lifting/recipe.json --out examples/shift-lifting/shift-lifting_card.s
python3 -I tools/pack_build.py build3 --recipe examples/shift-lifting/recipe.json --profile profiles/op1f-1.7.3.json --out out/shift-lifting.pack
```

Copier `out/shift-lifting.pack` dans `user/pk/` (COM → MTP), puis redémarrer.

## Limites connues

- DROP sur un enregistrement existant efface la piste sur toute la longueur de la section (comportement natif de `do_drop`).
- Les clips droppés avec une version antérieure à la 26 restent en blocs pleins.
- Le report d'un CREATE dans `tape.json` (plusieurs clips sur une même piste) n'est pas encore vérifié sur device.

## Historique

- **27** (20 déc 2026) : code et logs nettoyés, aucun changement de comportement.
- **26** (20 déc 2026) : persistance dans `tape.json`, validée après changement d'opération cassette et redémarrage.
- **22** (18 déc 2026) : `loop_in` réel (`0x84c62220`), positionnement exact.
- **13–21** (18 déc 2026) : édition en ligne, multi-clips par piste, multi-paste, garde par touches (niveau 2), silences de début.
- **1–12** (17–18 déc 2026) : reconnaissance firmware, sonde, détection par bitmap.

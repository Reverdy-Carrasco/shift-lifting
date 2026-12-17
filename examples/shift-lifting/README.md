# shift-lifting — pack open-field (sonde v1)

Pack niveau 1, **zéro modif firmware** — compatible open-field 0.25+, cohabite avec tous les autres packs (master mod, save mod, fx train, etc.). Supprimer `user/pk/shift-lifting.pack` suffit à désinstaller.

## Ce que fait la sonde v1

Polling à ~60 Hz de la variable `s_slite_status` (0x8401ebe0, byte, globale de Clips.cpp). À la 1ère frame où elle devient CSSLift (= 1), log :

```
I shift-lifting[1]: shift-lifting: slite_lift fired, instance has N clips (lift #M since boot)
```

Où `N` = nombre total de clips présents dans `s_clips_instance` (lus via le bitmap `m_has_clip` à `instance + 0x3800`, popcount sur 512 bits). `M` = compteur de transitions Idle→Lift depuis boot.

C'est la validation que notre identification `s_slite_status @ 0x8401ebe0` + enum `CSSLift = 1` est correcte en runtime. Si la ligne apparaît dans `/logs/log_*.txt` au bon moment (= juste après un SHIFT+LIFT), la reconnaissance firmware est confirmée et on peut passer à la v2 (capture structurée + reconstruction au drop).

## Build sur Bootcamp Windows (pattern save mod / master mod)

Dans un clone fresh de LaP0573/open-field 0.25+ :

```powershell
cd C:\openfield-0.25\open-field
# si pas déjà fait :
git clone https://github.com/etcetc000/open-xy.git
python open-xy/sdk.py toolchain fetch

# copier les sources de notre pack
mkdir examples\shift-lifting
copy <chemin>\recipe.json         examples\shift-lifting\
copy <chemin>\shift-lifting.cpp   examples\shift-lifting\

# générer le card (frame stub)
python -I tools/pack_build.py card --recipe examples/shift-lifting/recipe.json --out examples/shift-lifting/shift-lifting_card.s

# builder
del out\shift-lifting.pack 2>NUL
python -I tools/pack_build.py build3 --recipe examples/shift-lifting/recipe.json --profile profiles/op1f-1.7.3.json --out out/shift-lifting.pack

# vérifier
python -I tools/pack_build.py check --pack out/shift-lifting.pack
```

Check attendu : `format 3`, `name shift-lifting`, `version 1`, `interface 1`, `0 stock changes`, card niveau 1 avec frame `shift_lifting_frame`, wants `op1f_level_1 + op1f_log + op1f_frame_1`.

## Install sur le Field

- Field en mode MTP (Shift+COM → T4)
- Copier `shift-lifting.pack` dans `user/pk/`
- Reboot
- Vérifier au boot : `I pack_loader: loaded shift-lifting`

## Test

1. Charger une cassette avec clips audio
2. Appuyer **SHIFT + LIFT**
3. Via MTP, lire `/logs/log_*.txt` (fichier le plus récent)
4. Chercher la ligne `shift-lifting: slite_lift fired, instance has N clips`

Si la ligne apparaît avec un `N > 0` cohérent avec le nombre de clips visibles à l'écran : **sonde validée**. On passe à la v2 (capture structure + reconstruction clip-par-clip au drop).

## Désinstallation

Supprimer `user/pk/shift-lifting.pack`. Reboot. C'est tout.

## Risques

- **Thread d'affichage** : le code tourne 60 fois par seconde. La popcount sur 32 u16 (boucle unrollée par Brian Kernighan) prend ~1 µs, négligeable.
- **Lecture de `s_clips_instance`** : atomic read d'un pointeur 32-bit aligné, pas de race.
- **Lecture du bitmap `m_has_clip`** : non-atomic, mais une lecture incorrecte ne donnera qu'un count erroné d'une frame (prochaine frame corrigée).
- Aucune écriture mémoire, aucun patch firmware, aucun side-effect persistant.

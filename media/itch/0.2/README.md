# Key art for 0.2 "Beacon"

Cover, banner, social preview and devlog header, each in a few variants to choose from.
`sheet.png` shows them all side by side. The 0.1 art in `media/itch/` is untouched.

| File | Size | Use | Shows |
|---|---|---|---|
| `cover-a.png` | 630x500 | itch.io cover | The oceanic planet, lit by its yellow star, over the wordmark, "0.2 BEACON" and a one-line tagline. |
| `cover-b.png` | 630x500 | itch.io cover | The gas giant filling the right of the frame, its moons and a belt at the left, the wordmark and tagline on the shaded left. |
| `cover-c.png` | 630x500 | itch.io cover | The trade hub in front of the oceanic planet, over the wordmark. |
| `cover-comet.png` | 630x500 | itch.io cover | A comet with both tails falling past the star. |
| `banner-a.png` | 960x200 | itch.io banner | The oceanic planet and its moon at the right, wordmark, release name and what the game is. |
| `banner-b.png` | 960x200 | itch.io banner | The gas giant with a moon and its belt at the right, same text. |
| `banner-comet.png` | 960x200 | itch.io banner | A comet crossing the banner behind the text. |
| `social-a.png` | 1280x640 | GitHub social preview | The oceanic planet, wordmark, release name, tagline. |
| `social-b.png` | 1280x640 | GitHub social preview | The gas giant with moons and a belt, same text. |
| `social-comet.png` | 1280x640 | GitHub social preview | The comet and its tails, same text. |
| `header-a.png` | 1920x1080 | 0.2 devlog header | "DEVLOG / ECONSPACE / 0.2 BEACON" over the oceanic planet. |
| `header-b.png` | 1920x1080 | 0.2 devlog header | The same text over the gas giant. |
| `header-comet.png` | 1920x1080 | 0.2 devlog header | The same text over the comet. |
| `sheet.png` | | review | Every variant, grouped by format. |

## How it was made

The planets, the station and the comet are the game's own rendering: the Release client, HUD off,
through the screen treatment (`--treated --nohud`), one pilot warped to each subject in a seed-7
world (`tools/promo/capture_scenes.py`). Nothing is painted by hand.

`tools/promo/make_key_art.py` lays those frames on a fresh canvas. A subject frame is a body on
black space, so it is blended with *screen* (black adds nothing) over a dark gradient and a seeded
starfield; planets and the station hide the stars behind them. The frames are graded a little
(gamma, gain, saturation) because the treated frames are dark. The text is the game's own fonts
from `data/fonts/` -- Oxanium SemiBold for the wordmark, Barlow Semi Condensed SemiBold for the rest --
with a soft shade behind it instead of a box. Everything is drawn at twice the final size and
reduced once.

To remake the set for a release:

```sh
cmake --build build-release -j 4 --target econspace econserver
python tools/promo/capture_scenes.py --build build-release --out scenes
python tools/promo/make_key_art.py --scenes scenes --out media/itch/<version>
```

The comet cannot be scripted from the start: the console's `event comet <system>` gives it a
30-minute omen before it arrives, so it is taken by hand once it is up (`--warp` to its place,
`--zoom 0.03`), and saved as `COMET.png` with the other scenes.

**Chosen by the owner for 0.2:** cover `cover-c.png`, banner `banner-a.png`, devlog header `header-a.png`, social preview `social-a.png`.

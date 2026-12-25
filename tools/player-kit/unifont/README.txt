GNU Unifont, in the game's program
==================================

The game asks the Dreamcast's boot ROM for its font (the system's own
characters, drawn on some of its screens). The port answers with glyphs
from GNU Unifont 18.0.01 (the Japanese variant, unifont_jp-18.0.01.hex.gz,
https://unifoundry.com/unifont/), laid out in the boot ROM font's order by
the project's tools/make_romfont.py. They are compiled into the kit's
library (kit/lib), and so into the game the launcher builds.

Unifont's glyphs are dual-licensed, at the recipient's choice (Unifont's
README and NEWS, release 13.0.04 and later). This project takes them under
the SIL Open Font License, version 1.1: OFL-1.1.txt here (the file of that
name in Unifont 18.0.01). The glyphs as converted stay under that licence;
they are in the project's source (shinobi/src/romfont_glyphs.inc), which
says so at its top. The licence covers the glyphs only, not the game's port
around them. Unifont is by Roman Czyborra, Paul Hardy and its other
contributors (Unifont's README names them).

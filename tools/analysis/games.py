"""The three games this project lifts (and their other supported builds), for the scripts in tools/analysis.

Each entry: the build (disc ID, revision, title, main.dol's SHA-256, as in
recomp/src/dol.cpp), where the decompilation's symbols and splits for exactly
that build are in third_party/ (None: no decomp), the plan file, and the name
of the game's own code in the library tables. Disc paths are the player's:
pass --dol to the scripts.
"""
import os

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

GAMES = {
    "sports": dict(id="RSPE01", revision=1, title="Wii Sports (USA)",
                   sha256="dd68fe55d6c3d558ecb5a648457ca050dda9c1f6e403c02626017c729a575354",
                   decomp=os.path.join(ROOT, "third_party", "ogws", "RSPE01_01"), game="Game: Wii Sports (RPSports)",
                   text_data=((0x80006420, 0x800064A4), (0x800064B0, 0x800064C8))),
    "play": dict(id="RHAE01", revision=1, title="Wii Play (USA)",
                 sha256="ef8a9e3069168ac2f6f664ab5258a320dd4b748ff46d0f6142435801c1d49447",
                 decomp=os.path.join(ROOT, "third_party", "rhae", "RHAE01_01"), game="Game: Wii Play (RPParty)",
                 text_data=((0x80006420, 0x800064A4), (0x800064B0, 0x800064C8))),
    "resort": dict(id="RZTE01", revision=1, title="Wii Sports Resort (USA)",
                   sha256="95d273a31ebe1ef50fd1a1b847f75082525db970195126305dc967c119d8890e",
                   decomp=None, game="Game: Wii Sports Resort",
                   text_data=((0x80004380, 0x800043B0), (0x80006624, 0x800066A8), (0x800066B4, 0x800066CC))),
    # Wii Sports (Europe, Australia), revision 1: no decomp of its own; its functions are aligned with
    # the USA revision 1's (`like`, identify_libraries.py --like-dol), which the ogws decomp describes.
    "sports_eur": dict(id="RSPP01", revision=1, title="Wii Sports (Europe)",
                       sha256="8c07719eda7765dafbd04c0a289b46e01eb89ca1abf0b7b88ee611ebfc9fc15b",
                       decomp=None, like="sports", game="Game: Wii Sports (RPSports)",
                       text_data=((0x80006420, 0x800064A4), (0x800064B0, 0x800064C8))),
    # Wii Sports Resort (Europe), revision 1: the USA revision 1's program with a few functions more (rp/games/RZTP01.cpp);
    # its plan is the USA build's, carried over.
    "resort_eur": dict(id="RZTP01", revision=1, title="Wii Sports Resort (Europe)",
                       sha256="855e4ffe4f8d69d172c44b05ec3a4ddb89645bebfadca41c98effab69111d448",
                       decomp=None, like="resort", game="Game: Wii Sports Resort",
                       text_data=((0x80004380, 0x800043B0), (0x80006624, 0x800066A8), (0x800066B4, 0x800066CC))),
}
for key, g in GAMES.items():
    g["key"] = key
    g["plan"] = os.path.join(ROOT, "data", g["id"], "plan.tsv")


def game(key):
    if key not in GAMES:
        raise SystemExit(f"unknown game {key!r}: one of {', '.join(GAMES)}")
    return GAMES[key]

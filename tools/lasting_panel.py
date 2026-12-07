#!/usr/bin/env python3
"""Stage 6 panel: which rumours a decision model would keep as world knowledge.

Asks a System One endpoint the question the DLL's `decisions/rumourengine/lasting` template asks
(will people across Skyrim still bring it up a year from now?) of every rumour in a save's
RumourEngine database, read-only, and prints them by the answer beside their notability, so
`promote.lasting` can be set for another model. A few made-up events of known weight are asked too,
as a yardstick.

    python lasting_panel.py --db <overwrite>/SKSE/Plugins/RumourEngine/data/RumourEngine-<save>.db
    python lasting_panel.py --db ... --setting <overlay>/prompts/submodules/system_head/0010_setting.prompt
    python lasting_panel.py --db ... --openrouter            # typesafe/jev-1.14, as SkyrimNet sends it
    python lasting_panel.py --db ... --model d3 --url http://host:11434/v1/systemone --keep 0.75
    python lasting_panel.py --db ... --model kev:4b-q8_0 --keep 0.6    # Ollama wants the full tag
    python lasting_panel.py --db ... --openrouter --setting ... --local --keep 0.3   # promote.local_lasting

--local asks the second question, `lasting_here`, of each rumour that was famous in a few towns only
(the town mills where it stayed at 0.85 of its peak strength, as Rumours.cpp FamousMills has it), with
those towns named, plus a yardstick of made-up local events. Town names come from the mills dump
(RumourEngine_Mills.json, --mills), so they read "Dragonbridge" where the game says "Dragon Bridge".
Pass --setting: without the player's setting Jev reads about 0.2 lower than the template does.

--openrouter uses OpenRouter's decisions endpoint with the key in OPENROUTER_API_KEY.

Nothing here is read by the DLL.
"""
import argparse
import json
import os
import re
import sqlite3
import urllib.request

# Keep in step with prompts/decisions/rumourengine/lasting.prompt.
QUESTION = ("`rumour` went round Skyrim by word of mouth. A year from now, will ordinary people across Skyrim still "
            "remember it and bring it up, the way people remember a war breaking out, a Jarl killed or a dragon slain? "
            "Judge the matter itself, not how juicy the telling is.")
CRITERIA = {"true": "Yes: it will be remembered and talked of across Skyrim for a year or more.",
            "false": "No: within a season it will be old talk, remembered only by those it touched."}

YARDSTICK = [
    ("keep", "Someone murdered Jarl Siddgeir in his own longhouse in Falkreath, and the steward has taken his seat until the Legion names another."),
    ("keep", "A Breton named Rennard killed a dragon outside Whiterun's walls while the guards watched, and the dragon's soul went into him."),
    ("keep", "The Companions' Harbinger Kodlak Whitemane was killed by the Silver Hand in Jorrvaskr, and the Companions have sworn revenge."),
    ("drop", "Rennard and his companions cleared the bandits out of Halted Stream Camp near Whiterun."),
    ("drop", "Ysolda was seen kissing a Khajiit caravan trader behind the Bannered Mare."),
]

# Keep in step with the template's lasting_here question.
LOCAL_QUESTION = ("`rumour` went round {where} by word of mouth. A year from now, will ordinary people in {where} still "
                  "remember it and bring it up, the way a town remembers a murder, a fire, a feud or a fall from grace? "
                  "Judge the matter itself, not how juicy the telling is.")
LOCAL_CRITERIA = {"true": "Yes: people there will still remember it and talk of it a year from now.",
                  "false": "No: within a season it will be old talk there, remembered only by those it touched."}
LOCAL_YARDSTICK = [
    ("keep", "Falkreath", "A dragon came down on Falkreath and burned the houses along the road. The guards brought it down in the end, but it killed four of them before it fell."),
    ("keep", "Riverwood", "Fire took the Riverwood mill in the night. Hod got Gerdur's children out through the smoke, and the whole village turned out with buckets; it's being rebuilt."),
    ("keep", "Riften", "Bandits poisoned Riften's well, and a dozen people died of it before the priests found out what it was."),
    ("keep", "Whiterun", "A Battle-Born son killed a Gray-Mane in a brawl outside the Bannered Mare, and the two families have drawn steel in the market twice since."),
    ("?", "Solitude", "A ship went down in the harbour mouth in a storm with all hands, eleven Solitude men among them, and the bodies washed up for a week."),
    ("?", "Whiterun", "Ysolda took the Jarl as a paying client in the Breezehome kitchen."),
    ("drop", "Whiterun", "Ysolda was seen kissing a Khajiit caravan trader behind the Bannered Mare."),
    ("drop", "Whiterun", "Arcadia paid two adventurers nearly five thousand gold for a big haul of nirnroot and alchemy goods."),
    ("drop", "Whiterun", "Belethor put his prices up again, and Ysolda says she'll buy elsewhere."),
]
FAMOUS = 0.85  # Rumours.cpp kFamous
MOST_PLACES = 4  # Promote.cpp kMostPlaces


OPENROUTER = "https://openrouter.ai/api/alpha/decisions"


def ask(url, model, setting, text, key=None, where=None):
    state = {"rumour": text}
    if setting:
        state = {"setting": setting, "rumour": text}
    q = {"type": "noul", "instructions": QUESTION, "criteria": CRITERIA}
    if where:
        q = {"type": "noul", "instructions": LOCAL_QUESTION.format(where=where), "criteria": LOCAL_CRITERIA}
    body = {"model": model, "state": state, "questions": {"lasting": q}}
    headers = {"Content-Type": "application/json"}
    if key:
        headers["Authorization"] = "Bearer " + key
    req = urllib.request.Request(url, json.dumps(body).encode(), headers)
    with urllib.request.urlopen(req, timeout=120) as r:
        return json.load(r)["answers"]["lasting"]["noul"]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--db", required=True, help="a save's RumourEngine database (opened read-only)")
    ap.add_argument("--setting", help="the player's 0010_setting.prompt, as the template includes it")
    ap.add_argument("--openrouter", action="store_true", help="ask typesafe/jev-1.14 on OpenRouter's decisions endpoint")
    ap.add_argument("--url", default="http://192.168.1.2:11434/v1/systemone")
    ap.add_argument("--model", help="default d3, or typesafe/jev-1.14 with --openrouter")
    ap.add_argument("--keep", type=float, default=0.4, help="promote.lasting, to count what would be kept")
    ap.add_argument("--min-notability", type=float, default=0.0, help="skip rumours below this")
    ap.add_argument("--local", action="store_true", help="ask lasting_here of rumours famous in a few towns only")
    ap.add_argument("--mills", default=os.path.expanduser(r"~\Documents\My Games\Skyrim Special Edition\SKSE\RumourEngine_Mills.json"),
                    help="the DLL's mills dump, for --local's towns")
    a = ap.parse_args()
    key = None
    if a.openrouter:
        key = os.environ.get("OPENROUTER_API_KEY")
        if not key:
            ap.error("--openrouter needs OPENROUTER_API_KEY")
        a.url = OPENROUTER
    a.model = a.model or ("typesafe/jev-1.14" if a.openrouter else "d3")

    setting = ""
    if a.setting:
        setting = re.sub(r"\{#.*?#\}", "", open(a.setting, encoding="utf-8").read(), flags=re.S).strip()
    c = sqlite3.connect("file:" + a.db + "?mode=ro", uri=True)
    if a.local:
        return local_panel(a, c, setting, key)
    rows = c.execute("SELECT id, source, notability, game_time, text FROM rumours WHERE notability >= ? ORDER BY id",
                     (a.min_notability,)).fetchall()
    out = []
    for rid, source, n, day, text in rows:
        p = ask(a.url, a.model, setting, text, key)
        out.append((p, f"#{rid}", source, n, text))
        print(f"{p:.2f}  #{rid:<4} {source[:12]:12} n {n:.2f}  {text[:100]}", flush=True)
    for want, text in YARDSTICK:
        p = ask(a.url, a.model, setting, text, key)
        out.append((p, f"({want})", "yardstick", -1.0, text))

    print(f"\nBy the answer ({a.model}):")
    for p, tag, source, n, text in sorted(out, reverse=True):
        mark = "*" if p >= a.keep else " "
        ns = f"n {n:.2f}" if n >= 0 else "      "
        print(f"{mark} {p:.2f}  {tag:7} {source[:12]:12} {ns}  {text[:110]}")
    real = [o for o in out if o[2] != "yardstick"]
    if real:
        days = [d for _, _, _, d, _ in rows]
        span = max(days) - min(days) if days else 0.0
        kept = sum(1 for o in real if o[0] >= a.keep)
        rate = f", about {kept / span * 30:.1f} a game month" if span > 1 else ""
        print(f"\n{kept} of {len(real)} rumours at {a.keep}{rate} (* marks them).")


def local_panel(a, c, setting, key):
    """The town question, of the retired rumours famous in a few towns only, and the local yardstick."""
    mills = json.load(open(a.mills, encoding="utf-8"))["mills"]

    def town(m):
        x = mills.get(m, {})
        return None if x.get("kind") == "institution" else (x.get("settlement") or m.split(".")[0]).replace("_", " ").title()

    out = []
    for rid, n, text in c.execute("SELECT id, notability, text FROM rumours WHERE retired_time IS NOT NULL AND notability >= ? ORDER BY id",
                                  (a.min_notability,)).fetchall():
        rows = c.execute("SELECT mill, notability FROM rumour_mills WHERE rumour_id = ?", (rid,)).fetchall()
        if not rows:
            continue
        peak = max(x[1] for x in rows)
        places = sorted({t for m, nn in rows if nn >= FAMOUS * peak - 1e-9 for t in [town(m)] if t})
        if not places or len(places) > MOST_PLACES:
            continue
        where = places[0] if len(places) == 1 else ", ".join(places[:-1]) + " and " + places[-1]
        p = ask(a.url, a.model, setting, text, key, where)
        out.append((p, f"#{rid}", where, n, text))
        print(f"{p:.2f}  #{rid:<4} {where[:28]:28} n {n:.2f}  {text[:90]}", flush=True)
    for want, where, text in LOCAL_YARDSTICK:
        p = ask(a.url, a.model, setting, text, key, where)
        out.append((p, f"({want})", where, -1.0, text))
    print(f"\nBy the answer, in the towns where each was famous ({a.model}):")
    for p, tag, where, n, text in sorted(out, reverse=True):
        mark = "*" if p >= a.keep else " "
        print(f"{mark} {p:.2f}  {tag:7} {where[:24]:24} {text[:110]}")
    real = [o for o in out if o[3] >= 0]
    print(f"\n{sum(1 for o in real if o[0] >= a.keep)} of {len(real)} local rumours at {a.keep} (* marks them).")


if __name__ == "__main__":
    main()

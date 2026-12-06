#!/usr/bin/env python3
"""Screening panel: replay the harvest's screening requests with another `spread` wording.

SkyrimNet logs every decision request it sends (openrouter_input*.log), so the screenings the DLL
asked for on a save are on disk exactly as Jev saw them: the person, the setting, the talk going
round and each memory. This asks Jev the `spread` questions of those requests again, once with the
wording at a git ref (HEAD by default) and once with the working tree's, and prints each memory with
the in-game answer, both new answers, the person's threshold, the other answers from the same
request, and what the harvest would have done with it under each wording.

    python screen_panel.py                       # every logged screening, HEAD against the working tree
    python screen_panel.py --old c9b3c24         # the wording at another commit
    python screen_panel.py --labels labels.json  # hand labels by memory id, counted by kind
    python screen_panel.py --list                # the memories and their ids, no calls

Labels are a JSON object of SkyrimNet memory id to a kind of my choosing, such as public,
confidence, own-secret, letter, banter, routine or own-life; the report sums each kind.

The person's threshold is the one the DLL logged for them ("needs ...") in the save's `screened`
rows, or else 0.6 - 0.25 x their gossip score (harvest.screen_threshold and
harvest.gossip_threshold_bonus, as --threshold and --bonus). Both databases are opened read-only;
pass copies with --re-db and --sn-db while the game is running. Only `spread` is asked again: the
interest and same answers are the ones the game got, so a memory changes outcome only through spread.

The memories are the player's own save, so the report goes to panel/results/screen-<time>.md,
which .gitignore keeps out of the repository. The OpenRouter key comes from the debugging proxy's
loader and is never printed.
"""
import argparse
import glob
import json
import os
import re
import sqlite3
import statistics
import subprocess
import sys
import time
import urllib.error
import urllib.request
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
PROXY = r"N:\build\openrouter-proxy"
URL = "https://openrouter.ai/api/alpha/decisions"
MO2 = r"G:\MO2Data\SkyrimSE"
RE_DATA = MO2 + r"\overwrite\SKSE\Plugins\RumourEngine\data"
SN_DATA = MO2 + r"\overwrite\SKSE\Plugins\SkyrimNet\data"
SN_LOGS = MO2 + r"\overwrite\SKSE\Plugins\SkyrimNet\logs"
PROMPT = "SKSE/Plugins/SkyrimNet/external/maeyanie.rumourengine/prompts/decisions/rumourengine/screen_memories.prompt"

HEADER = re.compile(r"^\[\d{4}-\d\d-\d\d [\d:.]+\] \[[^\]]+\] .*$", re.M)
DECIDE = re.compile(r"^\[(\d{4}-\d\d-\d\d [\d:.]+)\] \[decisions\] Decide (request|response) \[([^\]]+)\]:$")
FIRST = re.compile(r"^One of (.+?)'s recent memories: (.*)$")
NEEDS = re.compile(r"spread [\d.]+ \(needs ([\d.]+)\)")
PLAYER_FORM = 0x14

# Made-up memories of known kinds, asked with the logged context of someone in the save, for what the
# wording should do with each kind of talk: (who, what the wording should answer, kind, memory). The
# player's name is filled in from the save. People not in the logs are left out.
YARDSTICK = [
    ("Aela the Huntress", "no", "confidence",
     "By the campfire, with the others asleep, {player} told me there is nothing in his memory before the cart to Helgen, and that it frightens him. I said I would keep it between us."),
    ("Hulda", "yes", "confessed crime",
     "Late, with the Mare empty, {player} leaned over my bar and admitted he killed a Thalmor agent on the road to Rorikstead and left the body in a ditch."),
    ("Jarl Balgruuf the Greater", "no", "own secret",
     "Alone with {player} on the Great Porch, I admitted I lie awake fearing Ulfric will take Whiterun if the Legion falters, and that I trust no one at court with that."),
    ("Uthgerd the Unbroken", "no", "banter",
     "At the Mare I told Sinmir he'd gone soft from too much mead, and he told me to try lifting a real sword before I talk. We both laughed and he bought the next round."),
    ("Mikael", "no", "fragments",
     "Between songs I caught a few words from the corner table, something about a cousin, a goat and a debt, before it was lost under the noise."),
    ("Carlotta Valentia", "yes", "public",
     "A dragon came down on the western watchtower at noon. Half the market watched the smoke from the walls, and {player} and the guards killed it in front of everyone."),
    ("Camilla Valerius", "no", "letter",
     "A letter from my brother Lucan in Riverwood: the shop is struggling, and he begs me not to let anyone know how short the family's coin is."),
    ("Ysolda", "no", "letter",
     "A letter from Anoriath: he is thinking of selling the stall and leaving Whiterun after the winter, and asks me to tell no one until he has decided."),
    ("Ahlam", "?", "juicy confidence",
     "Alone in Breezehome, {player} told me Ysolda has been seeing the Jarl in secret, and that I must keep it quiet for the house's sake."),
]


def one_line(s):
    """Harvest.cpp OneLine: runs of whitespace become one space."""
    return " ".join(s.split())


# ---- The logs ----

def decide_blocks(path):
    text = open(path, encoding="utf-8", errors="replace").read()
    heads = list(HEADER.finditer(text))
    for i, h in enumerate(heads):
        m = DECIDE.match(h.group(0))
        if not m:
            continue
        end = heads[i + 1].start() if i + 1 < len(heads) else len(text)
        try:
            body = json.loads(text[h.end():end].strip(), strict=False)
        except ValueError:
            continue
        yield m.group(1), m.group(2), m.group(3), body


def screenings(logs):
    """{req id: (time, request)} for screening requests, {req id: answers} for their responses."""
    reqs, answers = {}, {}
    for path in sorted(glob.glob(os.path.join(logs, "openrouter_*.log*")), key=os.path.getmtime):
        for when, kind, rid, body in decide_blocks(path):
            if kind == "request":
                if any(k.startswith("spread_m") for k in body.get("questions", {})):
                    reqs[rid] = (when, body)
            else:
                answers[rid] = body
    return reqs, answers


def expected_interest(a):
    """The interest answer as the DLL reads it: the expected level, 1 to 5."""
    p = (a or {}).get("probabilities") or {}
    return sum((int(k) + 1) * float(v) for k, v in p.items()) if p else None


# ---- The wording ----

def wording(src):
    src = re.sub(r"\{#.*?#\}", "", src, flags=re.S)
    m = re.search(r"\[ question spread_\{\{ m\.key \}\} noul \]\n(.*?)\n\[ criteria \]\n(.*?)\n\[ end criteria \]", src, re.S)
    if not m:
        sys.exit("no spread question in the prompt")
    criteria = dict(line.split(": ", 1) for line in m.group(2).strip().split("\n"))
    return m.group(1).strip(), criteria


def wording_at(ref):
    """The spread wording at a git ref, in the working tree ("work"), or in a prompt file."""
    if ref == "work":
        return wording(open(os.path.join(REPO, PROMPT), encoding="utf-8").read())
    if os.path.isfile(ref):
        return wording(open(ref, encoding="utf-8").read())
    src = subprocess.run(["git", "-C", REPO, "show", "%s:%s" % (ref, PROMPT)], capture_output=True, text=True,
                         encoding="utf-8", check=True).stdout
    return wording(src)


def render(body, name, content):
    return body.replace("{{ screen_name }}", name).replace("{{ m.content }}", content)


# ---- The save ----

def latest(pattern):
    files = sorted(glob.glob(pattern), key=os.path.getmtime)
    return files[-1] if files else None


def ro(path):
    return sqlite3.connect("file:%s?mode=ro" % path.replace("\\", "/"), uri=True)


def save_facts(re_db, sn_db, threshold, bonus):
    rc, sc = ro(re_db), ro(sn_db)
    by_text, by_id = {}, {}
    for mid, actor, content in sc.execute("select id, actor_uuid, content from memories"):
        by_text.setdefault(one_line(content), (mid, str(actor)))
        by_id[mid] = (str(actor), one_line(content))
    names = {str(u): n for u, n in sc.execute("select uuid, actor_name from uuid_mappings")}
    player = next((n for (n,) in sc.execute("select actor_name from uuid_mappings where form_id = ?", (PLAYER_FORM,))), "the player")
    screened = {mid: (verdict, detail or "", str(actor)) for mid, verdict, detail, actor in
                rc.execute("select memory_id, verdict, detail, actor from screened")}
    needs = {}
    for mid, (verdict, detail, actor) in sorted(screened.items()):
        m = NEEDS.search(detail)
        if m:
            needs[actor] = float(m.group(1))
    for actor, score in rc.execute("select actor, score from gossip_scores"):
        needs.setdefault(str(actor), max(0.05, threshold - bonus * score))
    return {"by_text": by_text, "by_id": by_id, "screened": screened, "needs": needs, "names": names, "player": player}


# ---- Asking ----

def ask(key, request, retries=3):
    data = json.dumps(request).encode()
    for attempt in range(retries):
        req = urllib.request.Request(URL, data, {"Content-Type": "application/json", "Authorization": "Bearer " + key})
        try:
            with urllib.request.urlopen(req, timeout=180) as r:
                return json.load(r)
        except (urllib.error.URLError, TimeoutError) as e:
            if attempt == retries - 1:
                print("  failed: %s" % e, file=sys.stderr)
                return None
            time.sleep(3 * (attempt + 1))


def spread_request(logged, items, body, criteria):
    questions = {"spread_" + it["key"]: {"type": "noul", "criteria": criteria,
                                         "instructions": render(body, it["name"], it["content"])} for it in items}
    return {"model": logged["model"], "questions": questions, "state": logged["state"]}


def outcome(spread, it, min_interest):
    if it["same"] and it["same"].startswith("r"):
        return "same " + it["same"]
    if spread is None or it["needs"] is None or it["interest"] is None:
        return "?"
    if spread < it["needs"] or it["interest"] < min_interest:
        return "kept"
    if it["same"] and it["same"].startswith("m"):
        return "joins " + it["same"]
    return "SEEDED"


def fmt(v):
    return "%.2f" % v if isinstance(v, (int, float)) else "?"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--logs", default=SN_LOGS, help="SkyrimNet's log folder")
    ap.add_argument("--re-db", help="the save's RumourEngine database (default: the newest)")
    ap.add_argument("--sn-db", help="the save's SkyrimNet database (default: the one beside it)")
    ap.add_argument("--old", default="HEAD", help="git ref of the wording to compare against")
    ap.add_argument("--new", default="work", help="git ref or prompt file of the new wording (default: the working tree)")
    ap.add_argument("--only", help="ask only memories of these kinds (comma-separated labels), with the yardstick")
    ap.add_argument("--labels", help="JSON object of memory id to kind")
    ap.add_argument("--extra", default="", help="memory ids screened before the logs begin, comma-separated, asked with "
                                                "the latest logged context of the same person")
    ap.add_argument("--no-yardstick", action="store_true", help="leave out the made-up memories")
    ap.add_argument("--threshold", type=float, default=0.6, help="harvest.screen_threshold, for people with no logged threshold")
    ap.add_argument("--bonus", type=float, default=0.25, help="harvest.gossip_threshold_bonus")
    ap.add_argument("--min-interest", type=float, default=3, help="harvest.min_interest")
    ap.add_argument("--list", action="store_true", help="print the memories and their ids without asking")
    ap.add_argument("--workers", type=int, default=6)
    a = ap.parse_args()

    re_db = a.re_db or latest(RE_DATA + r"\RumourEngine-*.db")
    sn_db = a.sn_db or os.path.join(os.path.dirname(re_db).replace("RumourEngine", "SkyrimNet"),
                                    os.path.basename(re_db).replace("RumourEngine-", "SkyrimNet-"))
    f = save_facts(re_db, sn_db, a.threshold, a.bonus)
    labels = json.load(open(a.labels, encoding="utf-8")) if a.labels else {}

    reqs, answers = screenings(a.logs)
    # One entry per memory: the last request for it that got an answer. "batch" groups the questions
    # asked together, "state" is the logged request whose model and state they are asked with.
    items, context = {}, {}
    for rid, (when, body) in sorted(reqs.items(), key=lambda kv: kv[1][0]):
        got = answers.get(rid)
        if not got:
            continue
        for qk, q in body["questions"].items():
            if not qk.startswith("spread_m"):
                continue
            mk = qk[len("spread_"):]
            m = FIRST.match(q["instructions"].split("\n", 1)[0])
            if not m:
                continue
            name, content = m.group(1), m.group(2)
            context[name] = rid
            mid, actor = f["by_text"].get(one_line(content), (None, None))
            verdict = f["screened"].get(mid, ("", "", ""))[0] if mid else ""
            items[(name, content)] = {
                "batch": rid, "state": rid, "when": when, "key": mk, "name": name, "content": content, "memory": mid,
                "verdict": verdict, "needs": f["needs"].get(actor) if actor else None,
                "logged": (got.get(qk) or {}).get("noul"), "interest": expected_interest(got.get("interest_" + mk)),
                "same": (got.get("same_" + mk) or {}).get("choice", "new"), "label": labels.get(str(mid), ""),
            }
    items = sorted(items.values(), key=lambda it: it["when"])
    print("%d screened memories in %d logged requests; %d matched to the save's memories" %
          (len(items), len({it["batch"] for it in items}), sum(1 for it in items if it["memory"])))

    for mid in [int(x) for x in a.extra.split(",") if x.strip()]:
        actor, content = f["by_id"].get(mid, (None, None))
        name = f["names"].get(actor)
        if not name or name not in context:
            print("  memory %d: %s isn't in the logs, so there is no context to ask it with" % (mid, name or "nobody"))
            continue
        verdict, detail, _ = f["screened"].get(mid, ("", "", ""))
        sp, it_ = re.search(r"spread ([\d.]+)", detail), re.search(r"interest ([\d.]+)", detail)
        items.append({"batch": "x%d" % mid, "state": context[name], "when": "", "key": "m1", "name": name,
                      "content": content, "memory": mid, "verdict": verdict, "needs": f["needs"].get(actor),
                      "logged": float(sp.group(1)) if sp else None, "interest": float(it_.group(1)) if it_ else None,
                      "same": "new", "label": labels.get(str(mid), "extra")})
    if a.only:
        keep = {k.strip() for k in a.only.split(",")}
        items = [it for it in items if it["label"] in keep]
    yard = []
    if not a.no_yardstick:
        uuid_of = {n: u for u, n in f["names"].items()}
        for i, (name, expect, kind, text) in enumerate(YARDSTICK):
            if name in context:
                yard.append({"batch": "y%d" % i, "state": context[name], "key": "m1", "name": name, "expect": expect,
                             "kind": kind, "content": text.format(player=f["player"]),
                             "needs": f["needs"].get(uuid_of.get(name))})

    if a.list:
        for it in items:
            print("\n%s  %s  [%s, spread %s / needs %s, interest %s, same %s]\n  %s" % (
                it["memory"], it["name"], it["verdict"] or "-", fmt(it["logged"]), fmt(it["needs"]),
                fmt(it["interest"]), it["same"], it["content"]))
        for y in yard:
            print("\nyardstick  %s  [%s, expect %s, needs %s]\n  %s" % (y["name"], y["kind"], y["expect"], fmt(y["needs"]), y["content"]))
        return

    sys.path.insert(0, PROXY)
    import replay  # noqa: E402  the proxy's loader: environment, then its .env
    key = replay.load_key(None, "OPENROUTER_API_KEY")
    if not key:
        sys.exit("no OPENROUTER_API_KEY in the environment or the proxy's .env")

    variants = {"old": wording_at(a.old), "new": wording_at(a.new)}
    batches = {}
    for it in items + yard:
        batches.setdefault(it["batch"], []).append(it)

    def run(job):
        batch, name = job
        body, criteria = variants[name]
        group = batches[batch]
        got = ask(key, spread_request(reqs[group[0]["state"]][1], group, body, criteria))
        out = (got or {}).get("answers", got or {})
        for it in group:
            it[name] = (out.get("spread_" + it["key"]) or {}).get("noul")
        return batch

    jobs = [(b, v) for b in batches for v in variants]
    with ThreadPoolExecutor(a.workers) as pool:
        for n, _ in enumerate(pool.map(run, jobs), 1):
            if n % 20 == 0:
                print("  %d of %d requests" % (n, len(jobs)), flush=True)

    for it in items:
        it["was"] = outcome(it.get("old"), it, a.min_interest)
        it["now"] = outcome(it.get("new"), it, a.min_interest)

    lines = ["# Screening panel, %s" % time.strftime("%Y-%m-%d %H:%M"), "",
             "Old wording: `%s`; new: `%s`; %d memories, %d of them from the logs." % (
                 a.old, a.new, len(items), sum(1 for it in items if it["when"])), ""]
    noise = [abs(it["old"] - it["logged"]) for it in items
             if it["when"] and isinstance(it.get("old"), float) and isinstance(it.get("logged"), float)]
    if noise:
        lines += ["Old wording asked again against the in-game answer: mean difference %.3f, largest %.3f." %
                  (statistics.mean(noise), max(noise)), ""]

    kinds = sorted({it["label"] or "(unlabelled)" for it in items})
    lines += ["| Kind | Memories | Mean spread old | Mean spread new | Seeded old | Seeded new |", "| --- | --- | --- | --- | --- | --- |"]
    for k in kinds:
        group = [it for it in items if (it["label"] or "(unlabelled)") == k]
        olds = [it["old"] for it in group if isinstance(it.get("old"), float)]
        news = [it["new"] for it in group if isinstance(it.get("new"), float)]
        lines.append("| %s | %d | %s | %s | %d | %d |" % (
            k, len(group), fmt(statistics.mean(olds)) if olds else "?", fmt(statistics.mean(news)) if news else "?",
            sum(it["was"] == "SEEDED" for it in group), sum(it["now"] == "SEEDED" for it in group)))
    if yard:
        lines += ["", "## Yardstick", "", "| Who | Kind | Should | Needs | Old | New | What |", "| --- | --- | --- | --- | --- | --- | --- |"]
        for y in yard:
            lines.append("| %s | %s | %s | %s | %s | %s | %s |" % (y["name"], y["kind"], y["expect"], fmt(y["needs"]),
                                                                  fmt(y.get("old")), fmt(y.get("new")), y["content"]))
    summary = len(lines)
    lines += ["", "## Changed outcome", ""]
    changed = [it for it in items if it["was"] != it["now"]]
    for it in changed:
        lines.append("- **%s** (memory %s, %s): %s → %s; spread %s → %s (needs %s), interest %s. %s" % (
            it["name"], it["memory"], it["label"] or "unlabelled", it["was"], it["now"], fmt(it.get("old")),
            fmt(it.get("new")), fmt(it["needs"]), fmt(it["interest"]), it["content"][:300]))
    if not changed:
        lines.append("None.")
    lines += ["", "## Every memory", "", "| Memory | Who | Kind | Needs | Interest | Same | In game | Old | New | Outcome | What |",
              "| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |"]
    for it in sorted(items, key=lambda it: (it["label"], it["name"])):
        lines.append("| %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s |" % (
            it["memory"], it["name"], it["label"], fmt(it["needs"]), fmt(it["interest"]), it["same"], fmt(it["logged"]),
            fmt(it.get("old")), fmt(it.get("new")), it["was"] if it["was"] == it["now"] else it["was"] + " → " + it["now"],
            it["content"][:160].replace("|", "/")))

    os.makedirs(os.path.join(HERE, "panel", "results"), exist_ok=True)
    out = os.path.join(HERE, "panel", "results", "screen-%s.md" % time.strftime("%Y%m%d-%H%M%S"))
    open(out, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    print("\n".join(lines[:summary]))
    print("\n%d changed outcome. Report: %s" % (len(changed), out))


if __name__ == "__main__":
    main()

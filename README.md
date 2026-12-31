# RumourEngine

A SkyrimNet plugin that gives Skyrim's people rumours to pass around.

When something worth telling happens to someone, it gets around: what they
saw, what was done to them, what the player got up to in front of them. It
reaches their neighbours first, then the next town, changing a little with
each retelling. A week later an innkeeper three holds away has heard a
garbled version, and passes it on to the player.

- **Mills.** People are grouped into *mills*, the groups that talk to each
  other daily: a town's commons, its court, its garrison, its underworld, a
  guild. Rumours live in mills, not in each person, so a whole town can know
  something without a memory being written into everyone.
- **Harvesting.** Every couple of game hours, RumourEngine looks at the
  SkyrimNet memories people have formed lately. SkyrimNet's decision model
  judges whether the owner would pass each one on, and how much they would
  tell, by who they are. What they would becomes a rumour in their mills, in
  their own words: they tell it themselves, and everyone else retells it as
  talk about what they said. Those who were there go by their own memories
  of it, so it never comes back to them as talk.
- **Quest endings.** When one of your quests ends, the decision model reads
  its journal and judges whether word of how it ended would get out, and how
  far: Dawnstar freed of its nightmares is talk in the Pale, the Emperor
  assassinated is news everywhere, a Thieves Guild job stays with the guild.
  What would get out becomes a rumour where you are. Quests you had finished
  before installing RumourEngine aren't told as fresh talk, but with
  `quests.old_news` on, the ones that were news across Skyrim become old news
  everyone knows, and people talk them over: dragons back, the war won.
- **Spreading.** Rumours hop between mills along roads, carriage routes,
  ships and shared members, faster the more notable they are. Each mill's
  version is retold from the one it came from, by a cheap model, when someone
  there first needs it: names blur, numbers grow, and each group adds its own
  slant.
- **Who has heard it.** Not everyone in a mill has heard everything. Gossips
  hear first, and trivia never reaches the tight-lipped. How much of a gossip
  someone is comes from their job and a reading of their SkyrimNet bio.
- **Telling.** NPCs have the talk going round their mills in their bio, as
  talk, not fact. Gossips bring it up, to each other and to the player (in
  taverns, by default), once the room has been quiet for a while. Nobody
  turns away from a conversation with you to gossip, or gossips in the middle
  of an OStim or SexLab scene.
- **Going stale.** Talk fades after a few days, longer the more notable it
  is. The biggest news, the kind people still bring up a year later, is kept
  as SkyrimNet world knowledge for those it reached: a war breaking out, a
  Jarl murdered, a dragon slain at a city's gates. What only a town would
  remember, a fire or a feud, is kept for that town's people.
- **Old talk.** Once everyone nearby has told what they had, gossips now and
  then talk over that old news instead, as something everyone already knows.
- **Followers and moves.** The party belongs to no mill while it travels. A
  dismissed follower joins the mills of wherever they settle, and their
  stories from the road get told there. Those who were with you when a quest
  ended never hear it back as talk, since they were there. NPCs that other
  mods move to a new home are noticed the same way.

Other mods can add and read rumours through a C++ API, a Papyrus API and a
ModEvent; FactionEngine uses it for faction news. See
[docs/API.md](docs/API.md).

## Requirements

- Skyrim with SKSE and the Address Library for SKSE Plugins:
  - AE 1.6.x (tested on 1.6.1170) or SE 1.5.97.
  - 1.7.99 and 1.7.104 are supported but haven't been played on yet, so
    treat them as experimental. A later 1.7 is refused until it's been
    checked.
  - Skyrim VR, with SKSE VR and the VR Address Library for SKSEVR, and Skyrim
    VR ESL Support as SkyrimNet asks. One player has run 1.0.0 on it without
    trouble, but it's still experimental.
- SkyrimNet 1.0 or later (or beta 26 or later), with an LLM set up.
- A decision provider in SkyrimNet, for screening memories, reading bios,
  judging quest endings and deciding what is kept as world knowledge. Without
  one, screening falls back to a chat prompt (the `rumour_screen` variant),
  gossip scores come from jobs alone, only the quests `quests.ini` lists are
  told, and only rumours of notability 0.8 or more are kept.

There is no ESP, and nothing is stored in your saves, so RumourEngine can be
added to or removed from a playthrough at any time.

## Installing

Install it with your mod manager. Then:

1. Load a save. RumourEngine builds the mills when the game starts, and opens
   the save's rumours once SkyrimNet's keep/clear prompt is answered.
2. Its settings are on SkyrimNet's dashboard, under the RumourEngine plugin.
   The defaults are meant to be played with. The ones most worth a look are
   who may tell the player and the party (taverns, by default), how readily
   memories become rumours, and the models for the `rumour_seed`,
   `rumour_retell`, `rumour_quest` and `rumour_settle` variants.
3. `SKSE/Plugins/RumourEngine/mills.ini` and `gossips.ini` describe the mills
   and the gossips, and `quests.ini` says which quests are always or never
   told. Other mods can patch them with `<Name>_mills.ini`,
   `<Name>_gossips.ini` and `<Name>_quests.ini` files beside them.
   To leave someone out of the talk, add a line to `[Never]` in `gossips.ini`:
   it takes people, factions and SkyrimNet's NPC groups, and keeps them from
   starting rumours, knowing any, or telling them.
   `oldnews.ini` takes old news, what people knew before the game began, from
   `<Name>_oldnews.ini` files: the "Old Lore" download is one, from the
   game's own books, and the file says how to write your own.
   Followers are recognised by the game's own follower markers. A follower
   mod that keeps its own faction instead, as Sofia does, needs a line in
   `mills.ini`'s `[Party]` section; Sofia's is there already.

## Changing the wording

Everything RumourEngine says to a model is in text files. You need no tools to
change it, only a text editor.

- **The prompts** (what makes a memory worth telling, how a rumour is written
  and retold) are `.prompt` files in SkyrimNet's format, in
  `SKSE/Plugins/SkyrimNet/external/maeyanie.rumourengine/prompts`. Copy the one
  you want to change to the same place under
  `SKSE/Plugins/SkyrimNet/overlay/prompts`, and change the copy:
  `prompts/rumour_seed.prompt` becomes `overlay/prompts/rumour_seed.prompt`.
  SkyrimNet uses yours, and updates leave it alone. The note at the top of each
  says what its answer must look like, as the DLL has to read it.
- **RumourEngine's own lines** (what a gossip is told to say to whom, and what it
  adds to bios and memories) are in `SKSE/Plugins/RumourEngine/wording.ini`. Put
  those you change in a file of your own beside it, such as `My_wording.ini`. The
  game reads it at startup. A line that can't work is left out, and the log says
  why.
- **The groups' descriptions**, which give each its slant in the retelling, are
  in `mills.ini`'s `[Lines]`.

After an update, compare your copies with the new ones: a prompt you've copied
doesn't get our later fixes. `RumourEngine.log` lists what you've changed when
the game starts, with the whole text of a changed prompt, so it's all there if
you report a problem.

## What it costs

- **The decision model:** one screening request per person with new
  memories at each harvest, one bio reading per named NPC (and again when
  their bio changes), one question per quest that ends, and one per rumour
  that might be kept as world knowledge. With old news on, one question per
  quest finished before RumourEngine, once.
- **`rumour_screen`:** if no Decision model is configured in SkyrimNet's settings,
  this model is used instead. If you have a Decision model (highly recommended)
  this never gets used.
- **`rumour_seed`:** one call per harvest that accepted anything, a few times
  a game day at most.
- **`rumour_quest`:** one call per quest ending that word of would get out, a
  few times a game week at most, and with old news on, one per quest told as
  old news (5 at most, once).
- **`rumour_retell`:** one call per rumour and town, when the player arrives
  somewhere the talk has got to. It is meant for a small, cheap model; GLM 5.3
  Flash is the tested default.
- **`rumour_settle`:** one call per rumour kept as world knowledge, which is
  rare: on a 57-day test save, only the declaration of war.

## Models we've tried

RumourEngine's calls go to whatever model each SkyrimNet variant is set to.
These are the ones tried so far on OpenRouter, in November and December 2026.
Names that start with `~` are OpenRouter's aliases for a family's latest model.

**Keep reasoning low or off.** SkyrimNet gives each call 4,096 tokens by
default, and thinking comes out of the same budget. A model that spends it all
sends back nothing, or stops partway through a call with several memories. A
memory left without a telling is tried again at later harvests, and dropped
after three tries. Some models can't turn reasoning off, the Muse ones among
them, and think hard unless told otherwise: set those to `low` yourself.

### `rumour_seed`

This call writes a rumour's first telling: the account of the person who
remembers it, in their own words, which they tell themselves and every
retelling starts from. Accuracy matters more than style here: the telling
should say what happened, keep to the memory, and leave out what "only the
gist" holds back. NPCs put it in their own words when they bring it up anyway.

- **The pick: Muse Ember 1.1 (`meta/muse-ember-1.1`) at low reasoning.** The
  closest to Spark of those tried, for about a twentieth of the price.
- **The premium pick: Muse Spark 1.3 (`meta/muse-spark-1.3`, or
  `meta/muse-spark-open`, the same model) at low.** Still the best at
  holding back, but $1.25 in and $4.25 out per million tokens now that the
  cheaper Contributor version is gone.

[`tools/panel/seed_panel.py`](tools/panel/seed_panel.py) gave each model 18
memories from a play save, three to a call. "Secrets" is how often it gave one
away when someone who'd sworn to keep it was to tell only the gist of that
evening; "six at once" is how many of 36 memories came back answered in calls
of six, the most a harvest sends, within 4,096 tokens. The price is for a call
with three.

| Model | Reasoning | How it did | Secrets | Six at once | $/call |
| --- | --- | --- | --- | --- | --- |
| Muse Spark 1.3 (`meta/muse-spark-1.3`) | low | The most faithful, and the best at holding back what "only the gist" hides. Plain, a little dry. | 0 of 17 | not tried | 0.0124 |
| **Muse Ember 1.1** (`meta/muse-ember-1.1`) | low | Accurate and compact, and drops most of what should stay private. Keeps close to the memory's own words. | 2 of 29 | 36 | 0.0007 |
| Muse Ember 1.1 | minimal | As accurate, but nearly the whole memory comes along, some private details included. | 0 of 29 | 36 | 0.0003 |
| Kimi K3.2 Flash (`moonshotai/kimi-k3.2-flash`) | low | The runner-up: the best at cutting a memory down to what someone would really say, and it thinks briefly. Cutting costs it a detail now and then, such as who did what. | 3 of 29 | 36 | 0.0009 |
| Claude Haiku 5.5 (`anthropic/claude-haiku-5.5`) | low | The most natural voice. Once it told someone's own story as if about someone else, and it puts song titles in quotes. Needs more tokens for big harvests. | 3 of 29 | 24 | 0.0013 |
| GLM 5.3 Flash (`z-ai/glm-5.3-flash`) | low | Lively, but tells feelings and motives that "only the gist" leaves out. | 9 of 29 | 36 | 0.0004 |
| DeepSeek V4.1 Flash (`deepseek/deepseek-v4.1-flash-1214`) | off | Faithful, and tells everything, gist or not. At low it often thought until nothing was left to answer with. | 28 of 29 | 36 | 0.0002 |
| Muse Glimmer 1.5 (`meta/muse-glimmer-1.5`) | low | Writes much like Spark when it gets that far, but thinks past the limit. Worth another look with more tokens. | 1 of 21 | 12 | 0.0015 |
| Qwen4 35B A3B (`qwen/qwen4-35b-a3b`) | any | Invents: who heard what from whom, how long things took, where they happened. | 14 of 15 | not tried | 0.0001 |

In November, before tellings were in the first person, GLM 5.3
(`~z-ai/glm-latest`, low) was the liveliest of those that stay mostly true, GPT
Luna (`~openai/gpt-luna-latest`, low) accurate but thin, Gemma 4 31B
(`google/gemma-4-31b-it`) terse to the point of dull, and Qwen3 235B
(`qwen/qwen3-235b-a22b-2507`) an inventor.

Up to 1.5.0, Claude Haiku with reasoning off often told someone's own story as
something they'd heard ([#7](https://github.com/Maeyanie/RumourEngine/issues/7)).
With the prompt since then it's rare: 1 of the 273 tellings we checked for it,
across all of these.

### `rumour_quest`

The models were compared on one quest ending, Waking Nightmare, from its
journal's opening and ending.

- **GLM 5.3 Flash** (`~z-ai/glm-flash-latest`) wrote the best tellings, in
  about 4 s, and is the pick. It sometimes fills gaps from what it knows of
  the game, naming Dawnstar or adding the temple's cultists. That isn't out
  of place in a rumour, but it may make things up for a modded quest it
  doesn't know.
- **Muse Spark** stayed true, but gave one bare sentence that left out what
  came of it.
- **Doubao Seed Character** (`bytedance/doubao-seed-character`, through
  NanoGPT) fell between the two.

### `rumour_retell` and `rumour_settle`

A retelling should change a little at every step, and still be about the same
thing at the end.

- **Deluxe: Kimi K3.2 Flash (`moonshotai/kimi-k3.2-flash`) at low reasoning.**
  Names go vague, numbers grow, each group adds its own angle, and the story
  comes through. Short, too. $0.30 in and $1.20 out per million tokens.
- **Budget: GLM 5.3 Flash (`z-ai/glm-5.3-flash`) at low.** The liveliest voices,
  for well under half as much a call. It wanders further, and now and then the
  story is lost on the way. $0.075 in and $0.25 out.

[`tools/panel/retell_panel.py`](tools/panel/retell_panel.py) sent six rumours
through six groups each, three times per model
([results](tools/panel/results/panel-20261230-201253.md)). "Lost" is how many
steps had next to nothing in common with the telling before, and "copied" how
many mostly repeated it.

| Model | Reasoning | Lost | Copied | Words | $/call |
| --- | --- | --- | --- | --- | --- |
| **Kimi K3.2 Flash** | low | 2% | 1% | 43 | 0.0003 |
| **GLM 5.3 Flash** | low | 7% | 0% | 67 | 0.0001 |
| Muse Ember 1.1 (`meta/muse-ember-1.1`) | low | 1% | 9% | 51 | 0.0004 |
| DeepSeek V4.1 Flash (`deepseek/deepseek-v4.1-flash-1214`) | off | 2% | 8% | 50 | 0.0001 |

Ember does well too, and keeps closer to what it was told. DeepSeek is flat,
and drops what made the story worth telling. None of the four refused an
explicit rumour, in 15 tries each. Gemma 4 31B and Claude Haiku 5.5 did well in
an earlier round ([stage0-results.md](docs/stage0-results.md)).

GLM 5.3 Flash also did well writing settled accounts, for `rumour_settle`.

### `rumour_screen`

Models for this haven't been extensively compared as it's only used in a
fallback role. A model which is good at analysis is recommended; whatever
you use for `meta` is likely a good pick.
This should be set to a regular LLM; don't use `typesafe/jev-1.14` or
another Decision model, as the calling conventions are different.
You only need to set up the SkyrimNet Decisions model, and RumourEngine 
will use whatever you have configured there.

### Decisions

What is kept as world knowledge (`promote.lasting`) is calibrated on Jev
(`typesafe/jev-1.14`), which most players will use. The setting's
description gives the equivalents for d3 and Kev.

## Removing it

1. On SkyrimNet's dashboard, turn off **Keep the biggest news as world
   knowledge**, and load your save. The log says how many world-knowledge
   entries were taken out. Left in, they would stay in SkyrimNet known to
   nobody, with a warning in SkyrimNet's log each time one is checked.
2. Remove the mod. Its per-save databases are in
   `SKSE/Plugins/RumourEngine/data/` (MO2's overwrite folder), and can be
   deleted.

## Logs

`RumourEngine.log` is beside SKSE's own logs, in
`Documents/My Games/Skyrim Special Edition/SKSE/` (`Skyrim Special Edition
GOG` for the GOG edition, `Skyrim VR` for VR). It records every rumour
added, every hop, retelling, telling and retirement, and what is kept as
world knowledge. With **Log what NPCs are shown** on, it also shows what each
NPC's bio is given.

## Building

- `SKSE/BuildDLL.ps1` builds the DLL with MSVC, Ninja and vcpkg
  (CommonLibSSE-NG).
- `BuildScripts.ps1` compiles the Papyrus scripts.
- `Deploy.ps1` copies the build into the MO2 mod folder, and `Package.ps1`
  builds the release zip from the same files, staged on their own.

## Documentation

- [ADR-001](docs/ADR-001-rumour-mills.md): the design and its decisions. That
  covers mills, hops, harvest and screening, retelling, delivery, promotion
  and persistence.
- [API.md](docs/API.md): the API for other mods. It is frozen at version 1:
  later versions only add to it.
- [stage0-results.md](docs/stage0-results.md) and [tools/](tools/README.md):
  the offline prototypes the design was tested with.

## Credits

- **[NarrativeEngine](https://github.com/pdusen/skyrimnet-plugin-narrative-engine)**
  by pdusen (Apache-2.0). Its gossip-propagation work came
  first, and we read its code to see how it did things. RumourEngine uses none
  of its code, but it borrows many of its ideas and findings:
  - location tiers from parent-location walks and keywords;
  - faction filtering and its size-band rules;
  - the screening questions (would they tell it, is it already going round,
    would anyone listen);
  - "drift, not replacement" for retelling;
  - an SIR model, applied here to mills;
  - what it learned about harvesting SkyrimNet memories.
- **FactionEngine**, for the prompt-side delivery: the bio block, the
  GameMaster line and the gossip starter.
- **SkyrimNet**, whose memories, decisions and prompts all of this runs on.

## Licence

Apache-2.0. See [LICENSE](LICENSE).

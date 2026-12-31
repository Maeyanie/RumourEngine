# Changelog

## 1.6.0

- **Nobody tells their own story as something they heard.** With some models, such
  as Claude Haiku with reasoning off, more than half the stories told by someone
  who had been there still came out as "I heard...". The writer now notes how
  the teller knows of it before telling it
  ([#7](https://github.com/Maeyanie/RumourEngine/issues/7)).
- **Change the wording without building anything.** The prompts were text files
  already; now the lines that were inside the DLL are too. `wording.ini` has what
  a gossip is told to say to whom, and what RumourEngine adds to bios and
  memories. Put the lines you change in a file of your own beside it, such as
  `My_wording.ini`, and updates won't touch them. The README has a new section on
  it, prompts included.
- **The log says what you've changed.** At startup it lists every prompt and
  line of wording that isn't as shipped, with changed prompts in full and the
  changes marked, and every setting that isn't at its default.
- **New advice on models.** The one we recommended for `rumour_seed`, Muse Spark
  1.3 Contributor, is gone from OpenRouter. Muse Ember 1.1 at low reasoning is
  the new pick, and the README compares it with seven others. For
  `rumour_retell` there are two: Kimi K3.2 Flash, and GLM 5.3 Flash on a budget.

## 1.5.0

- **One gossip doesn't tell story after story.** After starting a telling,
  the same person now waits 5 minutes before starting another, while others
  can still talk ("Minutes before the same gossip starts again",
  `starter.teller_cooldown_minutes`; 0 turns it off). Someone with several
  stories of their own, alone near you, went on every 3 minutes, as
  "Seconds between tellings" was the only wait
  ([#5](https://github.com/Maeyanie/RumourEngine/issues/5)).
- **People tell the story they set out to tell.** When a gossip started on
  something, what they were told to say often didn't name the story, only that
  they had one. About a third of the time, someone with a story of their own
  told another of their memories instead, and now and then talk going round
  came out as a different rumour. It always says which now
  ([#6](https://github.com/Maeyanie/RumourEngine/issues/6)).
- **Reloading doesn't strip older rumours.** With another mod updating its
  rumours (FactionEngine does), clearing the history on an earlier save took
  away who a rumour was about and the ways it was told, though the rumour
  itself was older and stayed. Without the people, nobody could ask them
  whether it was true, or keep it from their ears.
- **Your own adventures aren't news to you.** Someone who had fought beside
  you could tell you all about it as if you'd never heard, when the story said
  "we" rather than your name. RumourEngine now keeps who was around when it
  happened, and the teller talks it over with them as something they shared:
  once, and only when there's nobody else to tell. That goes for you and for
  bystanders, and for stories from now on. Their bio says when you were there,
  too, so it needn't come up as news in conversation either (#6).
- **Those who were there tell what happened, not what people say.** Someone
  who saw it but whose story it wasn't, such as a companion at the end of one
  of your quests, was given their town's retelling to pass on: "They're saying
  some bold Breton, or something of that name..." about you, from someone who
  had stood beside you. They go by the first telling now, and say whose words
  they are when it's someone else's own account.
- **A room is told once, not once per person in it.** A gossip could tell one
  person a story with another standing by, then turn round and tell that one
  too. Everyone at a telling, you and your followers included, now knows the
  others there have heard it, and doesn't tell it to them again. Someone who
  wasn't there doesn't know, and may still tell them, in their own words. When
  you've heard a story together with someone, their bio says so, so it needn't
  come up as news in conversation either.
- **Nobody tells the same person the same thing twice.** Who had told whom was
  forgotten at every load, though the save's records had it, so a gossip could
  start the same story again on the same listener after a reload, you included,
  and say themselves that they'd told it already
  ([#8](https://github.com/Maeyanie/RumourEngine/issues/8)). How often a story
  has been told is counted from those records too, so tellings a reload took
  back no longer wear it out.
- **Memories aren't filed under stories they have nothing to do with.** A
  memory that overlapped one a rumour came from was counted as being of the
  same event, and then so was any that overlapped that one, and so on through
  the day. A morning at home could take in the whole tavern by the evening:
  people who had only heard the story were taken for witnesses and told it as
  their own, and none of those memories was ever looked at for a rumour of its
  own. Now only the memories a rumour was written from count. When a save
  loads, wrong marks are taken off, and memories of the last two days that were
  passed over this way are looked at after all, so expect a few more rumours.
- **A plan stops being news once its day has come.** "We're going to march on
  the castle" was still told as news after the battle, for as long as any other
  story. When someone's story is only of a plan with a day to it, it now goes
  stale at midday of that day, everywhere at once, and isn't kept as world
  knowledge. Stories no longer say "tomorrow" or "tonight" either, since they
  are told for days. Plans with no day given are talked about as before, as are
  those from before this version
  ([#7](https://github.com/Maeyanie/RumourEngine/issues/7)).
- **First-hand stories sound more like it.** The writer is told to keep "I
  heard" for what someone was told, and to have people who were there say so,
  even when they only give the gist (#7).
- **For mods:** a request can give the day its news is to happen (`due`), and
  the rumour is stale everywhere from then.
- **Names you go by.** "Your other names" (`general.player_names`) takes the
  names people know you by when they aren't your character's, so a story that
  uses one is known to be about you (#6).
- **The log has the whole story.** Memories the harvest looks at, new rumours and
  tellings are written out in full, where they were cut off after a line or so.

## 1.4.0

- **Leave people out of the talk.** A new `[Never]` section in `gossips.ini`
  keeps someone from starting rumours, from knowing any, or from telling them,
  in any mix: `Nazeem = tell`. A line can name a person, a faction
  (`faction:IsGuardFaction`), or one of the NPC groups you've made in
  SkyrimNet (`group:My Family`; needs SkyrimNet 1.4.2 or later). A score of 0
  never did this: it only made them quiet. Other mods can add lines with a
  `<Name>_gossips.ini`.
- **Fixed a crash as a save loads or closes.** Dying, reloading or quitting
  to the main menu could crash the game in RumourEngine.dll. Whether someone
  is following the player was read from the game's faction lists on
  background threads, by the memory harvest and whenever SkyrimNet wrote a
  bio, and the game rebuilds those lists as a save loads. They are now read
  on the game's main thread only, and the harvest and the bios stop as soon as
  a save starts to close.
- **Nobody tells someone else's memories as their own.** SkyrimNet's identity
  links let two selves share their memories: an NPC and a virtual NPC (a god,
  a talking sword, a voice in their head), or several NPCs through one. The
  harvest took all of them for the NPC's own, so a sword's memories could go
  round town as gossip, or one NPC could tell what happened to another. Only
  someone's own memories count now, those from before they were renamed
  included. A virtual NPC's start no talk at all.
- **"Your followers can be told" says what it does.** Where a follower may not
  be told something, they can still overhear a telling to someone else and join
  in; the setting's description said they couldn't.

## 1.3.0

- **Old news of what you'd done before.** Added to a playthrough under way,
  RumourEngine never told the quests you'd already finished, so nobody spoke
  of dragons being back while yesterday's errands went round
  ([#1](https://github.com/Maeyanie/RumourEngine/issues/1)). With "Old news of
  quests finished before" on (`quests.old_news`, off by default), the decision
  model judges how far word of each went, and the ones that were news across
  Skyrim become world knowledge everyone has: "Old news, talked about across
  Skyrim", with no date, since when isn't known, and old talk for gossips with
  nothing fresher. Deeds done in secret are told by what came of them, not by
  who did it. At most 5 (`quests.old_news_max`), the biggest first;
  `quests.old_news_far` (0.5) sets how wide the news must have gone.
- **Local old news of earlier quests.** With old news on, quests you'd
  finished before RumourEngine that word got out of, but not to other holds
  (the Companions' first jobs, Rise in the East), are told as old news in the
  town their journal names, or the home town of someone it names, and kept for
  that town if it'll remember them. At most 10 (`quests.old_news_local_max`).
  Moving "How sure that other holds heard" or "How sure that word gets out"
  later applies to the earlier quests not yet told, without asking about them
  again.
- **What a town remembers.** News that isn't remembered across Skyrim can now
  be kept for the towns where it was famous, if their people will still bring
  it up a year from now: a dragon at Falkreath's gates, a mill burned down, a
  killing that starts a feud. Only the people there know it as world knowledge
  or talk it over as old talk ("talked about in Falkreath"). "How lasting it
  must be where it was famous" (`promote.local_lasting`) is 0.3, which keeps a
  town's own scandals and doings as well as its landmarks; turn it up to 0.35
  or 0.4 for quieter news. It goes by town, not faction. Once, at the first
  load, the talk already turned down for all of Skyrim is asked the town
  question too. The answers are kept, so moving the slider later, in game or
  from the main menu, keeps more or fewer at once without asking again.
- **Old talk.** Once nobody free nearby has anything left to tell (they've
  told it, it's talked to death, or it's about them), gossips now and then
  talk over old news instead: something kept as world knowledge, the war
  breaking out or a dragon slain at the gates, told as what everyone already
  knows rather than as news. Someone busy, like a bard mid-song, doesn't hold
  the room back. It shows most in quiet places; a busy town nearly always has
  something fresher. "Chance of old talk, a minute"
  (`starter.old_talk_chance`, 0.1) and "Game hours before old news comes up
  again" (`starter.old_talk_hours`, 48) are under Gossip.
- **Old news from files, and "Old Lore".** What people already knew when the
  game began can now be written in `<Name>_oldnews.ini` files, by place: each
  is old news there from the start, kept as world knowledge for the people
  there and talked over in their old talk. "RumourEngine - Old Lore", a
  separate download, has thirteen from the game's own books: the Great War,
  the Talos ban, the Markarth Incident, Torygg's death, the Red Year, the
  Oblivion Crisis, and for their places the Gray Quarter, the Great Collapse,
  the Wolf Queen, the Burning of King Olaf, Dragonsreach, Madanach and the
  Thieves Guild's hard times. Taking a file away takes its old news back out
  of the save.
- **A little more is kept as world knowledge.** `promote.lasting` is 0.35 now
  (was 0.4): read again on Jev, a murdered Jarl came out at 0.39, and 0.4
  would have forgotten it. A slider you've set yourself keeps its value.
- **The last to hear the gossip about you.** People don't gossip about
  someone to their face, so the talk about you goes round everyone else first
  ([#3](https://github.com/Maeyanie/RumourEngine/issues/3)).
  - **Who was there.** Those a rumour from memories is about were there:
    SkyrimNet had them nearby when the memory formed. They know what happened,
    and don't hear it as talk.
  - **Who wasn't.** Someone the telling names who wasn't there (the one a
    potion-seller confides she's sweet on) used to hear it like anyone, and
    could pass it on. The writer of the first telling, who reads the whole
    memory, says who wasn't there. Now they're the last to hear it: once most people who'll
    hear it have (`reach.subject_share`, about 3 game days), or sooner if
    they're asked about it or overhear it.
  - **Not told, except "is it true?"** Nobody tells someone talk about
    themselves, except that a big gossip (`starter.ask_subject_score`, 0.7) may
    ask them whether it's true, once. A witness the rumour names leaves the
    telling to the one whose story it is.
  - **Not your own story back, either.** A gossip told a woman her own story,
    which she had told the gossip the day before, as talk about "some outlander
    woman": only those the telling named were kept from hearing it. Now nobody
    who was there is told it as talk, named or not.
  - **Mostly not to their face.** A gossip may hold back from passing on talk
    about someone who could overhear: a careful one always with them close by,
    Viola Giordano about half the time, a born gossip never
    (`starter.same_table_score`, 0.9). Talk about you is never held back.
  - **API: `absent`** lists people a rumour is about who weren't there.
- **What was said in private stays mostly private.** Half the talk going round
  could be people repeating what you'd said to them alone, which made even
  housecarls and Jarls sound like gossips
  ([#2](https://github.com/Maeyanie/RumourEngine/issues/2)). Screening now
  weighs it: what someone was told alone or in confidence, by you or anyone,
  face to face or in a letter, only the indiscreet pass on, and only when it's
  juicy. People keep their own secrets and their family's troubles, and banter
  and scraps of overheard talk never start a rumour. What many people saw goes
  round as before.
- **Time to tell it around.** You left the apothecary's, stopped at Jorrvaskr,
  and at the Bannered Mare the innkeeper was already passing on what the two
  of you had been doing, about three game hours later. A rumour from someone's
  memories now goes round their people 6 game hours after it's written
  (`harvest.delay_hours`), and spreads further from then. They can tell it
  themselves from the start.
- **Gossip with a chatty party.** The gossip starter waits for 30 seconds of
  quiet, and a party that chats among itself kept that from ever coming: on
  one player's save nothing was told for six sessions. The party's own chatter
  no longer counts: a line to nobody, to one another, or a remark to the
  player that isn't an answer. A party member's line counts if the player
  spoke in the minute before it, so a conversation with the player still holds
  the starter off. Any line at all, the party's included, still holds it off
  for 15 seconds, and nobody starts while the game says someone near the
  player is speaking, so a telling isn't said over anyone. A bard's song
  counts; setting the 15 seconds to 0 turns both off, and the log names who
  was speaking.
- **The quiet is yours to set.** The three waits are settings now, under
  Gossip: seconds of quiet before a telling (`starter.quiet_seconds`, 30),
  seconds after any line (`starter.speaking_seconds`, 15) and seconds after
  you speak (`starter.player_quiet_seconds`, 60).
- **Something else to tell.** A gossip whose first item had already been told,
  or had nobody close it could go to, said nothing until that item went stale.
  Now they try their next, which the narration names.
- **Older talk isn't skipped.** A gossip only looked at their eight freshest
  rumours, so in a busy town, once those had been told until people stopped
  raising them, they went quiet with fresh, untold talk still behind them.
  They look further now.
- **Why nothing was told.** Every ten minutes the log tallies the starter's
  checks and why each told nothing: paused, combat, someone spoke, the
  player's conversation, nobody near, or, for the gossips in earshot, not a
  gossip, nothing fresh, told already, or nobody close to tell.
- **The dead start no talk.** A memory from before someone died started talk
  days later. `harvest.skip_dead` (on) leaves out the memories of the dead,
  and a settled follower's time away once they've died.
- **One happening, one rumour.** SkyrimNet doesn't always link two people's
  memories of one happening: seven witnesses of one fight became seven
  rumours, and two followers' evening at an inn two. Memories formed within
  `harvest.same_happening_hours` (half an hour) of each other, by people with
  a group in common, now become one rumour when they were together: either
  memory names the other person, or both name someone besides the player.

The starter changes, skipping the dead and the first version of the fold are
from WingedGuardian's [#4](https://github.com/Maeyanie/RumourEngine/pull/4).

## 1.2.0

- **Followers with a faction of their own.** Sofia, travelling with the
  player, told a caged prisoner that "people in Whiterun are saying" the
  player had killed Sinding, which she had done with them. Her mod keeps her
  in its own faction rather than `CurrentFollowerFaction`, and clears her
  teammate flag while she idles near a player who has stopped. So whenever the
  player stood still she counted as a Whiterun local: given Whiterun's talk,
  free to gossip, and her memories open to the harvest. `mills.ini` has a new
  `[Party]` section for follower mods' own factions, with Sofia's in it, and
  patches can add more. Someone seen following also stays in the party while
  they're close to the player and not dismissed, whatever their mod does with
  the flag.
- **The party at a quest's ending.** Whoever was with the player when a quest
  ended is left out of that rumour's talk, then and once they're dismissed.
  They were there, and have their own memories of it.
- **Your own story, told by you.** When someone's memory became a rumour, it
  went back into their own bio as the talk going round, in its third-person
  telling, and they could be picked to pass it on, so they could tell their
  own story back as something they'd heard. A dismissed follower's adventures
  came back to them the same way. Now the first telling is theirs, in their
  own words, and they're the one who tells it, to the people around them,
  gossip or not. Everyone else, their own town included, has it retold as
  talk about what they told. Witnesses, and those who were with the player
  when a quest ended, tell it as people who were there, not as hearsay.
  Rumours already going round in a save are put right when it's loaded.
- **No turning away mid-conversation.** A bard talking with the player turned
  to someone else to pass on some gossip. The gossip starter waited only for
  20 seconds of quiet, which a player typing a reply can leave. Now it waits
  for 30 seconds of quiet, and a minute after the player last spoke or was
  spoken to. Whoever the player has talked with in the last three minutes is
  left out, neither telling nor told. The "most on their mind" line in bios
  now says to wait for a natural pause, not to cut into another subject, and
  the line the GameMaster reads says to wait until nobody's mid-conversation.
- **API: `origin.teller`.** Names whose own first-person account a rumour's
  `text` is: they tell it themselves, and every mill has it retold. Rumours
  with one show `teller` in `GetRumour`.

## 1.1.0

- **Skyrim 1.7.99 and 1.7.104.** RumourEngine now loads on them: it reads
  their Address Library (format 5) itself and declares that it can, as SKSE
  for 1.7 requires. Experimental until someone has played on them. Any other
  1.7 version is refused, with the reason in the log, until it's been
  checked.
- **Skyrim VR.** Checked against the VR Address Library, and one player has
  run 1.0.0 on it without trouble; still experimental. Light plugins (with
  Skyrim VR ESL Support) are now numbered correctly there, both for forms named by plugin
  in API requests and when the plugins are read for where NPCs live. The
  CommonLib RumourEngine is built on numbered them as full plugins on VR.
- **Names with accents.** Text from the game is in its code page, not
  UTF-8, so a name like "Jónsi" in a plugin couldn't go into JSON: the mills
  dump wasn't written ("invalid UTF-8 byte" in the log), and when someone
  with such a name had memories to screen, the error went uncaught and would
  most likely have crashed the game. Names, place names, editor IDs, ini
  files and the strings other mods pass in are now made UTF-8 as they're
  read, in Windows-1252, or Windows-1250 and 1251 for Polish, Czech and
  Russian games. Quest journals already were. An error RumourEngine's own
  thread doesn't expect is now logged and skipped rather than ending the
  game.
- **Log folder.** On 1.6.1130 and later, `RumourEngine.log`, the debug inbox
  and the mills dump went to `My Games/Skyrim.INI/SKSE/`, because of a
  CommonLib lookup that no longer matches the game. They are now beside
  SKSE's own logs in `My Games/Skyrim Special Edition/SKSE/`.

## 1.0.0

The first release.

- **Mills.** People are grouped into the groups that talk to each other daily
  (a town's commons, court, garrison and underworld; guilds; factions), built
  from the load order at each game start. `mills.ini` and `*_mills.ini`
  patches add faction mills, links, secrecy and mill descriptions.
- **Harvesting.** People's recent SkyrimNet memories are screened by the
  decision model: would they tell it, how much of it, and how interesting is
  it. What passes becomes a rumour in their mills, and the teller remembers
  telling it. A long fight split over several memories is one rumour.
  Dismissed followers' stories from the road are told where they settle.
- **Spreading.** Rumours hop between mills along roads, carriage routes,
  ships, shared members and informants, faster the more notable they are.
  Each mill's version is retold from the one before by a cheap model, when
  someone there first needs it.
- **Who has heard it.** Each person's gossip score comes from their job
  (`gossips.ini`), a decision-model reading of their bio, re-read when the
  bio changes, and overrides. A rumour reaches a mill's gossips first, and
  trivia never reaches the tight-lipped.
- **Telling.** The talk is in NPCs' bios as talk, not fact, and gossips bring
  it up, to each other and, by the settings, to the player and the party.
  Nobody gossips mid-scene in OStim or SexLab. Anyone overhearing a telling
  carries it home.
- **World knowledge.** When the biggest news has run its course, the
  decision model is asked whether people will still talk of it in a year. If
  so, what people came to know of it becomes a SkyrimNet world-knowledge
  entry, for those it had reached only.
- **Quest endings.** When one of the player's quests ends, the decision
  model reads its journal: will word of how it ended get out, and how far?
  If it would, it becomes a rumour where the player is, told as the people
  there would tell it: Dawnstar freed of its nightmares, the Butcher of
  Windhelm caught, the Emperor assassinated. `quests.ini` says always or
  never for a quest or one of its endings. Quests a save had finished before
  are never told.
- **The player's setting.** SkyrimNet's setting text goes to every prompt
  that judges or writes rumours, so what counts as scandal follows your
  Skyrim.
- **History.** Each playthrough has its own database, and nothing is stored
  in saves. When SkyrimNet clears its history after loading an earlier save,
  RumourEngine takes back the same stretch.
- **API v1** for other mods: C++ (`RumourEngineAPI.h`), Papyrus
  (`RumourEngine.psc`) and ModEvents. Add, update, patch and retire rumours,
  with per-hold or per-mill versions, delays, witnesses, secrecy and
  proclamations; ask what an NPC has heard; listen for events. Frozen: later
  versions only add to it.

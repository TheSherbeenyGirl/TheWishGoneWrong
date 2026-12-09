# Audio manifest - The Wish Gone Wrong

This file is generated from the cue table in `src/audio.cpp` (`./build/model_viewer --write-audio-manifest`), so it always matches the game.

## Where to put the files

Put every file directly in **`assets/audio/`** with **exactly** the file name below. The game loads them automatically at start-up; no code changes are needed. Names are not case-sensitive.

## Formats

* **`.ogg` (Ogg Vorbis)** - recommended for music (streamed while playing, small files).
* **`.wav`** - recommended for sound effects: PCM 8/16/24/32-bit or 32-bit float, mono or stereo, any sample rate (resampled to 44.1 kHz on load).
* Every sound accepts either extension: `snap.wav` or `snap.ogg`. If both exist, `.ogg` is used.
* **M4A / MP3 / AAC / FLAC** are converted automatically: every build runs `tools/convert_audio.sh`, which writes `name.ogg` next to `name.m4a` (the original is kept and never modified). Run the script by hand after adding a file without rebuilding. An unconverted file is reported at start-up, never silently ignored.
* Music and anything longer than 12 s are streamed from disk (WAV or Ogg); short effects are decoded once.
* **Music offset**: every music track starts at **10 s** (`startAt` in the cue table, per track; loops return there too). A track shorter than its offset + 5 s plays from 0 s. Effects, voice lines and portal clips always play from the start.
* Placeholder effects were synthesised by `tools/make_placeholder_sfx.py` (listed in `.placeholder_sfx`); put your own file with the same name over any of them.

## Missing files

Nothing crashes when a file is missing: that moment is silent and the terminal lists every missing file at start-up (essential first). Run `./build/model_viewer --audio-check` to see the list without starting the game.

**Essential** = the experience feels incomplete without it. **Optional** = extra polish.

## Volume (while the game runs)

F5 / F6 music down / up, F7 / F8 sound effects down / up, F9 mute. Start-up defaults: `TWGW_MUSIC_VOLUME`, `TWGW_SFX_VOLUME`, `TWGW_VOICE_VOLUME` (0..1). `TWGW_AUDIO_VERBOSE=1` lists which file each sound uses and logs every sound as it plays.

## Portal clips

Each portal has its own clip. A hand on a portal plays a soft chime at once and, after 0.3 s, the clip. Locked and COMING SOON portals play it while the hand stays and stop when it leaves; they never open. An open portal opens when its clip has finished (its ring fills with the clip); leaving earlier stops the clip and cancels. ENTER while a hand is on an open portal enters it at once and skips the clip. The music is lowered while a clip plays.

## About the film clips

The game never generates or imitates a voice: the portal clips are your own recordings. There is no narrator. While a portal clip plays, the music is lowered automatically.

## 1. Main flow

| Filename | Type | What it should sound like | Trigger | Loop? | Suggested duration | Priority |
|---|---|---|---|---|---|---|
| `snap.wav` | Sound effect | A crisp magical finger-snap accent: a click with a short sparkle tail. | The player's snap is recognised on the opening screen. | No | 0.3-0.8 s | Optional |
| `smoke_appear.wav` | Sound effect | A soft 'poof' that swells into a swirling airy whoosh of smoke. | Right after the snap, as the smoke bursts out. | No | 1.5-2.5 s | **Essential** |
| `lamp_materialize.wav` | Sound effect | A rising crystalline shimmer, like gold forming out of thin air. | As the lamp dissolves into view inside the smoke. | No | 1.5-2.5 s | **Essential** |
| `lamp_touch.wav` | Sound effect | A soft warm chime / metallic hum that starts when a hand touches the lamp. | When the player's hand first touches the lamp (lamp becomes selectable / responds). | No | 0.5-1.0 s | Optional |
| `lamp_shake.wav` | Sound effect | Brass rattling and trembling, as if something inside the lamp is waking. | When the lamp starts to tremble during the awakening. | No | 1.0-1.8 s | Optional |
| `lamp_awaken.wav` | Sound effect | A big magical swell ending in a bright golden 'boom' / energy pulse. | The golden energy pulse at the peak of the awakening. | No | 2.0-3.0 s | **Essential** |
| `portals_emerge.wav` | Sound effect | Several magical whooshes rising and spreading out, ending in a shimmer. | When the portals fly out of the lamp. | No | 1.5-2.5 s | **Essential** |
| `lamp_hum.wav` | Sound effect | A low, warm magical hum with a slow shimmer. Must loop seamlessly; very quiet. | Loops softly while the lamp is visible (from its reveal until a portal is entered). | Yes | 4-10 s (loop) | Optional |
| `lamp_rub.wav` | Sound effect | Soft brass being rubbed: a gentle airy friction with a rising warm tone. Must loop. | Loops while a hand rests on / rubs the lamp to wake it; stops when the hand leaves. | Yes | 1-3 s (loop) | Optional |

## 2. Portals and transitions

| Filename | Type | What it should sound like | Trigger | Loop? | Suggested duration | Priority |
|---|---|---|---|---|---|---|
| `portal_hover.wav` | Sound effect | A short soft magical hum / chime: the portal notices your hand (played at a different pitch per portal). | A hand moves onto any portal. | No | 0.3-0.7 s | **Essential** |
| `portal_select.wav` | Sound effect | A confident confirmation chime with a rising sparkle. | The hand has rested long enough: the portal is chosen. | No | 0.6-1.2 s | **Essential** |
| `portal_locked.wav` | Sound effect | A low 'denied' thunk with a rattle of chains. | A hand touches THE FINAL TREAT while it is still locked. | No | 0.4-0.9 s | **Essential** |
| `portal_coming_soon.wav` | Sound effect | A muted, slightly playful shimmer that fades out ('not yet'). | A hand touches one of the COMING SOON portals. | No | 0.4-0.9 s | **Essential** |
| `portal_unlock.wav` | Sound effect | Chains breaking and a lock bursting open into a triumphant magical chord. | THE FINAL TREAT unlocks after both first games are completed. | No | 2.0-3.5 s | **Essential** |
| `transition_whoosh.wav` | Sound effect | A cinematic whoosh / riser: the camera pulls into the story. | The cinematic intro begins after a portal is chosen. | No | 1.0-1.8 s | **Essential** |
| `portal_enter.wav` | Sound effect | A swirling vortex rush that ends with a soft 'pop' into a new world. | The portal opens and swallows the view; the mini-game starts. | No | 1.0-1.6 s | **Essential** |
| `swipe_home.wav` (also accepted: `swipeup.wav`) | Sound effect | A quick upward swish. | The swipe-up gesture is recognised in a game. | No | 0.3-0.7 s | **Essential** |
| `game_exit.wav` | Sound effect | A rising airy transition, like being lifted out of the scene. | The rising veil that leaves a mini-game. | No | 0.8-1.3 s | **Essential** |
| `return_portals.wav` | Sound effect | A gentle magical shimmer: back in the portal world. | The portal world is revealed again after a game. | No | 0.8-1.5 s | **Essential** |
| `game_complete.wav` | Sound effect | A satisfying 'stamp + chime': a wish ticked off. | Back at the portals after finishing a game, as its portal is marked COMPLETED. | No | 1.0-2.0 s | **Essential** |
| `ui_hover.wav` | Sound effect | A tiny soft tick. | A hand starts resting on a START / AGAIN / ending button. | No | 0.1-0.3 s | Optional |
| `ui_confirm.wav` | Sound effect | A clean confirmation click/chime. | A button's dwell completes (START, AGAIN, PORTALS, RESTART). | No | 0.3-0.6 s | **Essential** |
| `ui_invalid.wav` | Sound effect | A soft, friendly 'nope' buzz. | A gesture that cannot be done right now (e.g. swiping up while pulling money). | No | 0.3-0.6 s | Optional |

## 3. RICH RICH

| Filename | Type | What it should sound like | Trigger | Loop? | Suggested duration | Priority |
|---|---|---|---|---|---|---|
| `rich_serve.wav` | Sound effect | A cash-register 'ka-ching' / drawer opening. | The cashier serves the next coin or note. | No | 0.5-1.0 s | **Essential** |
| `rich_coin.wav` | Sound effect | Coins clinking into a treasure chest. | A coin goes into the treasure chest (correct). | No | 0.3-0.8 s | **Essential** |
| `rich_cash.wav` | Sound effect | Paper money rustle + a small cash 'cha-ching'. | A note goes into the wallet (correct). | No | 0.4-0.9 s | **Essential** |
| `rich_wrong.wav` | Sound effect | A comic 'bonk' / short buzzer. | Money hits the wrong place and bounces back. | No | 0.3-0.7 s | **Essential** |
| `rich_halfway.wav` | Sound effect | A short rising 'cash' arpeggio: progress! | Half of the money has been deposited. | No | 0.6-1.2 s | Optional |
| `rich_victory.wav` | Sound effect | A flashy, comic 'big money' fanfare with coins raining. | All money deposited: Rich Rich is complete. | No | 2.5-5.0 s | **Essential** |

## 4. CUTIE PATPOTI

| Filename | Type | What it should sound like | Trigger | Loop? | Suggested duration | Priority |
|---|---|---|---|---|---|---|
| `cutie_ambience.wav` | Sound effect | Soft romantic ambience: airy pads, gentle wind chimes, distant sparkles. Must loop seamlessly. | Loops quietly under the music during CUTIE PATPOTI. | Yes | 20-60 s (loop) | Optional |
| `cutie_heart.wav` | Sound effect | A soft bubbly 'pop' with a sweet sparkle. | A pink heart is caught. | No | 0.3-0.6 s | **Essential** |
| `cutie_golden.wav` | Sound effect | A brighter, magical version of the heart pop (harp gliss). | A rare golden heart is caught. | No | 0.6-1.0 s | Optional |
| `cutie_wrong.wav` | Sound effect | A small glassy crack with a sad 'aww' tone. | A broken heart is touched. | No | 0.4-0.8 s | **Essential** |
| `cutie_milestone.wav` | Sound effect | A warm little harp phrase. | The love meter passes a quarter mark. | No | 0.6-1.2 s | Optional |
| `cutie_victory.wav` | Sound effect | A romantic, sweet victory phrase (strings / harp, a little comic). | The love meter is full. | No | 3.0-5.0 s | **Essential** |

## 5. THE FINAL TREAT and ending

| Filename | Type | What it should sound like | Trigger | Loop? | Suggested duration | Priority |
|---|---|---|---|---|---|---|
| `treat_pickup.wav` | Sound effect | A light magical pluck, like lifting a glowing letter. | A seal (rune) is picked up with a pinch. | No | 0.2-0.4 s | **Essential** |
| `treat_place.wav` | Sound effect | A pen-scratch + bright chime: written onto the certificate. | A seal is placed in its correct slot. | No | 0.4-0.8 s | **Essential** |
| `treat_wrong.wav` | Sound effect | A soft paper 'fwip' with a low dissonant tone. | A seal is placed in the wrong slot and bounces off. | No | 0.4-0.8 s | **Essential** |
| `treat_stamp.wav` | Sound effect | A heavy official rubber-stamp thud followed by a magical shimmer. | One part of Mared's certificate is completed (end of each round). | No | 0.8-1.5 s | **Essential** |
| `treat_victory.wav` | Sound effect | An emotional, warm resolving chord. | The whole certificate is completed. | No | 2.5-4.0 s | **Essential** |
| `final_cinematic.wav` | Sound effect | A deep cinematic boom / riser that opens the finale. | The final cinematic begins. | No | 2.0-4.0 s | **Essential** |
| `certificate_stamp.wav` | Sound effect | A big satisfying stamp 'THUNK' on paper with a sparkle. | The final seal lands on the certificate in the ending. | No | 0.6-1.2 s | **Essential** |
| `confetti.wav` | Sound effect | A soft celebratory flutter of paper confetti with a gentle sparkle. | Right after the certificate stamp, as the gold confetti starts to fall. | No | 1.5-3.0 s | Optional |

## 6. Music

| Filename | Type | What it should sound like | Trigger | Loop? | Suggested duration | Priority |
|---|---|---|---|---|---|---|
| `music_portal_world.ogg` (also accepted: `main_theme.ogg`, `Background_no_lyrics.ogg`) | Music | Main theme for the portal world: magical, a little comic, oriental colour. Loops seamlessly. | From the awakened lamp through the portal world (fades under cinematics); resumes where it left off. | Yes | 1-3 min (loop) | **Essential** |
| `music_rich.ogg` (also accepted: `rich_music.ogg`, `Background_no_lyrics.ogg`) | Music | Flashy, comic 'money' groove. Leave room for the coin sounds. | During RICH RICH. | Yes | 1-3 min (loop) | **Essential** |
| `music_cutie.ogg` (also accepted: `cutie_music.ogg`, `Background_no_lyrics.ogg`) | Music | Dreamy romantic theme. | During CUTIE PATPOTI. | Yes | 1-3 min (loop) | **Essential** |
| `music_final_treat.ogg` (also accepted: `final_treat_music.ogg`, `Background_no_lyrics.ogg`) | Music | Warm, emotional, building theme: the journey's conclusion. | During THE FINAL TREAT. | Yes | 1-3 min (loop) | **Essential** |
| `music_ending.ogg` (also accepted: `final_ending_song.ogg`, `background_with_lyrics.ogg`) | Music | The film's ending song with vocals (your file). Plays once and is never cut by scene changes. | Mared receives his certificate: the final cinematic after THE FINAL TREAT. | No | full song | **Essential** |

## 7. Portal clips

| Filename | Type | What it should sound like | Trigger | Loop? | Suggested duration | Priority |
|---|---|---|---|---|---|---|
| `richguy.wav` (also accepted: `portal_rich_rich.wav`) | Voice clip | Film clip for RICH RICH. | A hand hovers RICH RICH; when it finishes, the wish opens. | No | 5-30 s | **Essential** |
| `soma.wav` (also accepted: `portal_cutie_patpoti.wav`) | Voice clip | Film clip for CUTIE PATPOTI. | A hand hovers CUTIE PATPOTI; when it finishes, the wish opens. | No | 5-30 s | **Essential** |
| `final treat.wav` (also accepted: `portal_final_treat.wav`) | Voice clip | Film clip for THE FINAL TREAT. | A hand hovers THE FINAL TREAT (locked: plays while hovered; unlocked: the wish opens when it finishes). | No | 5-40 s | **Essential** |
| `captain_misho.wav` (also accepted: `portal_so_what.wav`) | Voice clip | Film clip for SO WHAT? (gym). | A hand hovers SO WHAT? (coming soon: plays while hovered). | No | 5-30 s | **Essential** |
| `Elkbeer_awy.wav` (also accepted: `portal_toxic_masculinity.wav`) | Voice clip | Film clip for TOXIC MASCULINITY. | A hand hovers TOXIC MASCULINITY (coming soon: plays while hovered). | No | 5-30 s | **Essential** |
| `h_dabour.wav` (also accepted: `portal_g_and_d.wav`) | Voice clip | Film clip for G&D. | A hand hovers G&D (coming soon: plays while hovered). | No | 5-30 s | **Essential** |
| `indianguy.wav` (also accepted: `portal_indian_broder.wav`) | Voice clip | Film clip for INDIAN BRODER. | A hand hovers INDIAN BRODER (coming soon: plays while hovered). | No | 5-30 s | **Essential** |
| `shehata.wav` (also accepted: `portal_leh.wav`) | Voice clip | Film clip for LEH? (Hasan Shehata). | A hand hovers LEH? (coming soon: plays while hovered). | No | 5-30 s | **Essential** |

## Checklist

### Essential

- [ ] `assets/audio/smoke_appear.wav`
- [ ] `assets/audio/lamp_materialize.wav`
- [ ] `assets/audio/lamp_awaken.wav`
- [ ] `assets/audio/portals_emerge.wav`
- [ ] `assets/audio/portal_hover.wav`
- [ ] `assets/audio/portal_select.wav`
- [ ] `assets/audio/portal_locked.wav`
- [ ] `assets/audio/portal_coming_soon.wav`
- [ ] `assets/audio/portal_unlock.wav`
- [ ] `assets/audio/transition_whoosh.wav`
- [ ] `assets/audio/portal_enter.wav`
- [ ] `assets/audio/swipe_home.wav`
- [ ] `assets/audio/game_exit.wav`
- [ ] `assets/audio/return_portals.wav`
- [ ] `assets/audio/game_complete.wav`
- [ ] `assets/audio/ui_confirm.wav`
- [ ] `assets/audio/rich_serve.wav`
- [ ] `assets/audio/rich_coin.wav`
- [ ] `assets/audio/rich_cash.wav`
- [ ] `assets/audio/rich_wrong.wav`
- [ ] `assets/audio/rich_victory.wav`
- [ ] `assets/audio/cutie_heart.wav`
- [ ] `assets/audio/cutie_wrong.wav`
- [ ] `assets/audio/cutie_victory.wav`
- [ ] `assets/audio/treat_pickup.wav`
- [ ] `assets/audio/treat_place.wav`
- [ ] `assets/audio/treat_wrong.wav`
- [ ] `assets/audio/treat_stamp.wav`
- [ ] `assets/audio/treat_victory.wav`
- [ ] `assets/audio/final_cinematic.wav`
- [ ] `assets/audio/certificate_stamp.wav`
- [ ] `assets/audio/music_portal_world.ogg`
- [ ] `assets/audio/music_rich.ogg`
- [ ] `assets/audio/music_cutie.ogg`
- [ ] `assets/audio/music_final_treat.ogg`
- [ ] `assets/audio/music_ending.ogg`
- [ ] `assets/audio/richguy.wav`
- [ ] `assets/audio/soma.wav`
- [ ] `assets/audio/final treat.wav`
- [ ] `assets/audio/captain_misho.wav`
- [ ] `assets/audio/Elkbeer_awy.wav`
- [ ] `assets/audio/h_dabour.wav`
- [ ] `assets/audio/indianguy.wav`
- [ ] `assets/audio/shehata.wav`

### Optional

- [ ] `assets/audio/snap.wav`
- [ ] `assets/audio/lamp_touch.wav`
- [ ] `assets/audio/lamp_shake.wav`
- [ ] `assets/audio/lamp_hum.wav`
- [ ] `assets/audio/lamp_rub.wav`
- [ ] `assets/audio/ui_hover.wav`
- [ ] `assets/audio/ui_invalid.wav`
- [ ] `assets/audio/rich_halfway.wav`
- [ ] `assets/audio/cutie_ambience.wav`
- [ ] `assets/audio/cutie_golden.wav`
- [ ] `assets/audio/cutie_milestone.wav`
- [ ] `assets/audio/confetti.wav`

# Testing the browser version on an iPhone

A checklist for a person testing the game on a real iPhone (or iPad). It covers what the automated WebKit check
(`tools/browser_mp_test/webkit_check.mjs`) cannot see: the phone's memory limit, touch feel, sound, the frame rate and heat.

## What you need

- An iPhone 11 or newer with **iOS 27 or newer** (Settings, General, About, iOS Version). iOS 26 and older can't run the game; the page
  says so.
- Safari (any other iPhone browser works the same way underneath, but test Safari first).
- Wi-Fi: the first start downloads about 30 MB.
- Turn the **ring/silent switch off** (or the Action button's Silent mode off) and the volume up: Safari plays a page's sound only then.

## Where to go

Open this address in Safari: **{PREVIEW_URL}** (a preview of the next version; Lane sends the exact address with this list). Type the
same name in the name box every time (for example your first name): it is how your reports are found.

## Steps

1. **Front page.** Hold the phone upright. The page should show the War of the Monsters panel with a name box, a monster choice and
   **Single player**, **Host**, **Join**. If instead it shows a message (for example "needs iOS 27"), screenshot it and stop there.
2. **Single player.** Tap **Single player**. Turn the phone sideways (landscape). Note how long the loading takes until the game's menus
   show.
3. **Sound.** Tap the screen once in the menus. You should hear the menu music within a second or two. Note whether sound plays, and
   whether it crackles or stutters.
4. **Controls.** The touch buttons sit over the game: a stick anywhere on the left half, buttons on the right (✕ □ △ ○), L1 L2 R1 R2 at the
   top, START and SEL at the top middle. Use them to pick a monster and a stage and start a fight. Note any button that doesn't answer,
   is hard to reach, or makes the page zoom, scroll or select text.
5. **Fight for 3 minutes.** Play one full fight if you can. Note whether the game stays smooth, stutters, or slows down, and whether
   the phone gets hot.
6. **Full screen.** Tap the ⚙ (gear) at the top middle, then **Fullscreen**. On an iPhone a tip should appear: "tap Share, then Add to
   Home Screen". Try it: Share, **Add to Home Screen**, open the game from the new icon, and repeat steps 2 to 5 there (does it fill the
   screen? do sound and controls still work?).
7. **Save.** In the game's options or after a fight, let the game save (it writes to its memory card), close the tab, open the
   address again and check that the save is still there.
8. **Leave and come back.** During a fight, switch to another app for 10 seconds and come back. Note whether the game continues, and
   whether the sound comes back.
9. **Online.** Reload the page and tap **Join global world (beta)** (or **Host**, if someone can join you) and play for 2 minutes. This
   is the test whose report carries the game's frame rate.

## What to report

For each step: worked, didn't work, or worked with a problem (what you saw). Also:

- **iPhone model and iOS version** (Settings, General, About).
- **Screenshots** of anything that looks wrong (press the side button and volume up together).
- **The page reloading by itself** or Safari saying "A problem repeatedly occurred": the phone ran out of memory. Say at which step.
- **The log:** after a problem, tap **L** in the bar under the game (or rotate upright to see the bar) and screenshot the last lines.
- **Send report** after every test: reload the page, then tap **Send report** (on the front page after an online match; otherwise in
  **Settings**, **Online** tab), write "iPhone test", the step number and what happened, and tap Send. It reaches the game server's log
  with your name and the phone's details; after an online match it also carries the match's frame rate (fps). Write down the time you
  sent each one.

## How to send results

Text Lane the screenshots and a short note: your iPhone model and iOS version, the name you typed in the name box, the times you sent
each report, and for each step: worked, didn't work, or what went wrong.

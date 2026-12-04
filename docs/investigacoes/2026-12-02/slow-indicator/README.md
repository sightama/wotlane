Headless local e2e of the "who holds the match back" note (`node tools/browser_mp_test/slow_note.mjs`, 2 tabs, muted, one server per case).

- fair match, 75 s: no note on either page.
- slow device (`WOTM_FRAMESPIN=25` on P2): P1 shows "P2 holds the match back, looks like their device" from 15 s, P2 shows "You hold the match back" from 16.3 s, and the cause never flipped. `device.png` is P1's screen.
- spiking connection (P2's link +1500 ms for 2500 ms every 6 s): the note shows with each stall and hides between them, cause "connection" every time. `connection.png` is P1's screen. A link with shorter, frequent spikes (+400 ms for 1200 ms every 2 s) shows nothing: the server's delay absorbs it and nobody is slowed.

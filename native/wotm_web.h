// ABOUTME: Browser build only: the calls the runtime makes into the web layer (wotm_webfs.cpp): the file system, each finished frame,
// ABOUTME: whether the tab is hidden, and a long network wait the page offers to leave.
#pragma once

#include <cstddef>
#include <cstdint>

// /disc streams the disc from the page's data/ folder (HTTP range requests, fetched as the game reads), /save keeps settings and saves
// in the browser's private file system (OPFS) and becomes the current folder, where the native layer writes them
void wotmWebMount();

// /disc read in byte ranges without blocking the main thread (wotm_webdisc.cpp): `names` under the page's data/, with their sizes
bool wotmWebMountRangeDisc(const char *dir, const char *const *names, const uint64_t *sizes, int count);

// bytes [offset, offset + len) of a file mounted by wotmWebMountRangeDisc (`path` as mounted), read by a thread other than the main one
// outside the file system's lock: the main thread's own reads never wait on a worker's request (Firefox serves none while it waits).
// False on the main thread or for a file that is not range-mounted; otherwise true, with `ok` saying whether bytes arrived (fewer than
// `len` at the end of the file). A failed read never goes on through the file system, whose lock would bring the deadlock back
bool wotmWebRangeDiscRead(const char *path, uint64_t offset, size_t len, uint8_t *dst, bool &ok);

// the save folder in memory, loaded from OPFS without blocking the main thread (wotm_websave.cpp); wotmWebSaveSync writes what changed
// in it since the last call back to OPFS, in the background (main thread; a no-op when the folder isn't this one)
bool wotmWebMountSaveMemory(const char *dir);
void wotmWebSaveSync();

// waits for the browser's next animation frame, so the page stays responsive and the frame reaches the screen
void wotmWebPresent();

// whether this browser can play the game's sound from an AudioWorklet reading the wasm memory (native/wotm_snd_web.hpp); when it can,
// raylib's audio device is not opened at startup (ensureAudioDevice opens it if something needs it)
bool wotmWebAudioWorkletUsable();

// the display's frames as the present saw them: the last animation frame's time (emscripten_get_now's clock) and the display's period
// (ms; 0 until a few frames were seen), for aiming the game's frame capture just before one (native/wotm_framephase.hpp); any thread
void wotmWebDisplayPhase(double &lastRafMs, double &periodMs);

// the page's tab is hidden (boot.js passes visibilitychange to wotm_web_set_hidden); any thread
bool wotmWebHidden();

// the online match has been waiting `ms` for the others (0: not waiting; negative: the match stopped), with the on-screen text; after a
// long wait the page offers to keep waiting or leave the match, and a stopped match gets a way back to the front page (web/stall.js)
void wotmWebNetStall(double ms, const char *text);

// the online match's counters, for the page's diagnostics report (web/diag.js reads them through wotm_web_net_stat; read only, they
// never reach the game): the game frame, how many times the game waited for the other players and the ms it waited in all, the input
// delay in frames, the ping in ms, the ms the game thread has spent idle (waiting for a vblank or an event), its frames by length (4
// counts: up to 1.25, 1.75, 2.25 and over that many frame periods, without the network waits) and the vblank clock's wakes (ms
// late in all, how many, how many over half a vblank late); any thread
void wotmWebNetStats(uint32_t frame, uint32_t waits, double waitMs, uint32_t delay, uint32_t pingMs, double idleMs, const uint32_t periods[4],
                     double vblankLateMs, double vblankWakes, double vblankSlowWakes);
// rollback (WOTM_ROLLBACK) for the page's diagnostics: the window this PC runs with, and since the match began the rollbacks, the frames
// redone and their ms, the states kept and their ms
void wotmWebRollbackStats(uint32_t window, uint32_t rollbacks, uint32_t redone, double redoMs, uint32_t saves, double saveMs);

// the earliest key or button the page saw go down since the last call (ms, emscripten_get_now's clock; 0: none), and forgets it: the
// input latency probe takes it at every sample (wotm_latency.hpp; boot.js and touch.js report through wotm_web_input_at); any thread
double wotmWebTakeInputAt();

// the game quit (its menu's quit game): the page goes back to its front panel (boot.js wotmQuit); any thread
void wotmWebQuit();

// the page's size in device pixels (window.innerWidth and innerHeight times devicePixelRatio, web/display.js); any thread
void wotmWebPageSize(int &w, int &h);

// device pixels per CSS pixel (window.devicePixelRatio, 1 when the page has none); any thread
double wotmWebPixelRatio();

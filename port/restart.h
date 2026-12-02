/* The engine starting itself again, as it was started: File > Restart in
 * the in-game menu (src/menu/menu_window.cpp), and the settings that take a
 * restart. port/restart.c. */
#ifndef JSRF_RESTART_H
#define JSRF_RESTART_H

/* Keeps main()'s arguments, which a restart starts the engine with again
 * (port/main.c, as it starts). Until then a restart does nothing. */
void restart_init(char **argv);

/* Starts the engine again, on this run's standard handles and nothing else
 * it has open, and ends this run. Returns only if the new run couldn't
 * start, which it logs. */
void recomp_restart_self(void);

#endif

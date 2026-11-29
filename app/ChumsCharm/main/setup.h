/*
 * Setup over the board's own Wi-Fi hotspot (setup.c): the Wi-Fi, the hub's address, the watch's token and the agent.
 */
#pragma once

/* Starts the hotspot and the form, and shows how to reach them. Call instead of the normal start; it returns at once
 * (the form's server runs on), and saving restarts the board. */
void setup_start(void);

// Games for The Shelf (Apps > Games): Snake, Breakout, 2048, Minesweeper,
// Memory Pairs and Callsign Copy (hear a callsign in Morse, tap the match).
// Self-contained: the touch UI routes taps here as small action codes and
// calls gameTick() from its loop; all state is static (no heap churn) and
// high scores live in NVS "games".
#pragma once
#if defined(SHELF_P4)
#include <Arduino.h>

enum GameKind { GAME_SNAKE = 0, GAME_BREAKOUT, GAME_2048, GAME_MINES, GAME_MEMORY, GAME_CALLSIGN,
  GAME_MAZE, GAME_ASTEROIDS, GAME_DELVE, GAME_INVADERS, GAME_PONG, GAME_SIMON, GAME_TETRIS,
  GAME_FROGGER, GAME_MISSILE, GAME_BLACKJACK, GAME_LANDER, GAME_LIGHTS, GAME_CONNECT4,
  GAME_WHACK, GAME_CENTIPEDE, GAME_GALAGA, GAME_SOKOBAN, GAME_REVERSI, GAME_TICTAC,
  GAME_YAHTZEE, GAME_HANGMAN, GAME_FLAPPY, GAME_BOMBER, GAME_DOODLE, GAME_PIGHOP, GAME_TRUCK, GAME_KINDS };

// Touch action codes returned by gameHit(): 1 Close, 2 Restart, 3 Aux
// (Pause / Flag mode / Play again), 10..13 direction pad (up/left/right/
// down), 100+cell for board taps. -1 = not a control (play area drag etc).
void gameOpen(int kind);
void gameClose();              // stops any game audio, frees nothing (static state)
bool gameIsOpen();
void gameDraw();
void gameTick();               // timers/physics; redraws only when something moved
int  gameHit(int x, int y);
void gameAct(int code);
#endif

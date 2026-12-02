#pragma once
#include "Common.h"
void beginBirdCarry();

GameSeason getSeasonByZ(int z);
bool isTreeAt(int x, int z);
void generateLane(int z);
bool spawnItem(int x, int z, ItemType type);
void showItemFeedback(const char* message);
void resetGame();
void returnToTitle();
void spawnParticles(glm::vec3 pos, glm::vec3 color, int count, float speedScale);
void timer(int value);
void initGame();

//관전
bool isOnlineSpectating();
void updateSpectator();
void cycleSpectatorTarget();
bool hasSpectatorTarget();
glm::vec3 getViewFocus();
std::string getSpectatorStatusText();

#pragma once
#include "Common.h"

void initFont(const char* filename, float pixelHeight);
void drawScene(GLvoid);
void renderTextTTF(float x, float y, const char* text, float r, float g, float b, float scale = 1.0f);
void renderTextWithOutline(float x, float y, const char* text, float scale = 1.0f);
void drawTree(int x, int z, GLuint shader);
void drawCar(const Car& car, GLuint shader);
void drawLog(const Log& logObj, GLuint shader);
void drawLilyPad(const LilyPad& pad, GLuint shader);
void drawRail(int z, bool isWarning, bool isLightOn, GLuint shader);
void drawTrain(const Train& train, GLuint shader);
void drawItem(const Item& item, GLuint shader);
void drawParticles(GLuint shader);
void drawLogo();

void drawPart(
    GLuint shader,
    glm::mat4 parentModel,
    glm::vec3 offset,
    glm::vec3 scale,
    glm::vec3 color
);

void drawChicken(
    GLuint shader,
    glm::mat4 baseModel
);
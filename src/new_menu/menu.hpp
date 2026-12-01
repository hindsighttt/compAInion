#pragma once

#include <imgui.h>

namespace waifu::menu {

void initialize();
void setScale(float scale);
float px(float units);
float buttonWidth(const char* label);
void titleBar(const char* title, bool* open = nullptr);
bool section(const char* label, bool selected, float width);
float fade(float current, float target, float speed);

bool button(const char* label, ImVec2 size = {});
bool checkbox(const char* label, bool* value, bool compact = false);
bool header(const char* label, bool defaultOpen);
void heading(const char* label);
bool beginCombo(const char* label, const char* preview, float width = 0.0f);
void endCombo();
bool selectable(const char* label, bool selected = false);
bool combo(const char* label, int* value, const char* const* names, int count);
bool sliderInt(const char* label, int* value, int min, int max, const char* format, ImGuiSliderFlags flags);
bool sliderFloat(const char* label, float* value, float min, float max, const char* format, ImGuiSliderFlags flags);
bool dragFloat(const char* label, float* value, float speed, float min, float max, const char* format,
               ImGuiSliderFlags flags);
bool direction(const char* label, float* value, float speed, float min, float max);
bool colorEdit(const char* label, float* rgb);
bool inputDouble(const char* label, double* value, double step, double fastStep, const char* format);
bool textField(const char* label, const char* hint, char* buffer, size_t capacity, ImGuiInputTextFlags flags);
bool textEditor(const char* label, char* buffer, size_t capacity, ImVec2 size, ImGuiInputTextFlags flags);

} // namespace waifu::menu

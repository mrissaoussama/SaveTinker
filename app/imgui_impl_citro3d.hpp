#pragma once

#include <imgui.h>

// Dear ImGui renderer for the 3DS GPU through citro3d. Screens are drawn tilted, as the 3DS framebuffers are
// rotated.
bool ImGui_ImplCitro3D_Init();
void ImGui_ImplCitro3D_Shutdown();
// Once per frame, after C3D_FrameBegin: both screens draw from one vertex buffer until then.
void ImGui_ImplCitro3D_NewFrame();
void ImGui_ImplCitro3D_RenderDrawData(ImDrawData* drawData, float screenWidth, float screenHeight);

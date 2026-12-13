#pragma once

// The UI driver (debug and profile builds only): plays a script of clicks, keys and checks
// against the real GUI, through Dear ImGui's input queue, so it works while the PC is locked
// and never touches the real mouse. See docs/ARCHITECTURE.md, Testing.

#ifdef SURUME_TOOLS

#include "model.hpp"

#include <string>

// Load script_path; the report goes to report_path. Returns false if the script can't be read.
bool driver_start(const std::string& script_path, const std::string& report_path);

bool driver_is_running();

// Play the script for this frame: queue its input and run its checks. Call after the
// platform backend's NewFrame and before ImGui::NewFrame. hwnd is the main window.
void driver_before_frame(AppState& state, void* hwnd);

// A screenshot the script asked for this frame, or empty. Take it after render.
std::string driver_take_screenshot_path();

// The folder to answer the next folder picker with, instead of showing it. Returns false
// when the script gave none (the picker is then cancelled: a real one would block the run).
bool driver_take_folder_answer(std::string& folder);

// The script ended (passed or failed) and its report is written: quit.
bool driver_is_finished();

// The app is quitting (a script may close it on purpose): write the report. Commands not
// played yet fail.
void driver_on_quit();

#endif

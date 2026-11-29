/**
 * @file   StartMenu.cpp
 * @brief  合成 Win 键打开开始菜单的实现。
 */
#include <windows.h>

#include "win/input/StartMenu.hpp"

namespace my_dock::win
{
bool activateStartMenu()
{
    INPUT inputs[2]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_LWIN;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = VK_LWIN;
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    return ::SendInput(2, inputs, sizeof(INPUT)) == 2;
}
}  // namespace my_dock::win
